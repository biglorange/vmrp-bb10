/*
 * libretro frontend for VMRP / Mythroad MRP games.
 *
 * This frontend replaces the SDL2 window and SDL2_mixer audio path.  It keeps
 * the emulator core untouched and drives it from retro_run().
 */

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "libretro.h"

#include "../../header/audio.h"
#include "../../header/bridge.h"
#include "../../header/vmrp.h"

#ifndef VMRP_ENABLE_MIDI
#define VMRP_ENABLE_MIDI 1
#endif
#ifndef VMRP_AUDIO_DEBUG
#define VMRP_AUDIO_DEBUG 0
#endif
#ifndef VMRP_DIAG
#define VMRP_DIAG 0
#endif

#if VMRP_DIAG
static void vmrp_diag(const char *fmt, ...) {
    FILE *f = fopen("/accounts/1000/shared/misc/retroarch/saves/vmrp/vmrp-diag.log", "a");
    va_list ap;
    if (!f)
        return;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}
#else
#define vmrp_diag(...) ((void)0)
#endif

#if VMRP_ENABLE_MIDI
#include "../../../midi-synth/include/midi_player.h"
#endif

#define VMRP_FPS 60
#define VMRP_SAMPLE_RATE 44100
#define VMRP_FRAMES_PER_RUN (VMRP_SAMPLE_RATE / VMRP_FPS)

/* The guest screen is 240x320.  On the square Q10 panel the 1.3.6 frontend
 * does not reliably apply the 0.75 aspect ratio, so letterbox inside the core:
 * output 320x320 with 40px black bars on each side.  The frontend can then
 * present a plain square image and still show the correct 540x720 game area. */
#define OUT_WIDTH 320
#define OUT_HEIGHT 320
#define OUT_XOFF ((OUT_WIDTH - SCREEN_WIDTH) / 2)

static retro_environment_t env_cb;
static retro_video_refresh_t video_cb;
static retro_audio_sample_batch_t audio_batch_cb;
static retro_input_poll_t input_poll_cb;
static retro_input_state_t input_state_cb;
static retro_log_printf_t log_cb;

static uint16_t video_buffer[OUT_WIDTH * OUT_HEIGHT];

static char runtime_dir[4096];
static char original_cwd[4096];
static bool game_loaded;
static bool game_exit_requested;
static bool game_exit_message_sent;

#if VMRP_ENABLE_MIDI
static mj_player *midi_player;
static int16_t midi_scratch[VMRP_FRAMES_PER_RUN * 2];
#endif
static uint64_t audio_frame;

/* ------------------------------------------------------------------ */
/* basic helpers                                                       */
/* ------------------------------------------------------------------ */

static void log_msg(enum retro_log_level level, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (log_cb)
        log_cb(level, fmt, ap);
    else {
        vfprintf(stderr, fmt, ap);
    }
    va_end(ap);
}

static void request_game_exit(void) {
    game_exit_requested = true;
    log_msg(RETRO_LOG_INFO, "VMRP: game exit requested\n");
}

/*
 * Mythroad derives application-internal paths from the MRP filename and
 * converts every path from GB2312/GBK to UTF-8 itself (dsm.c
 * get_filename(), FLAG_USE_UTF8_FS).  Passing a UTF-8 filename from the
 * libretro frontend therefore transcodes it twice and the file cannot be
 * opened.  Keep plain ASCII names untouched (no behavioural change for the
 * existing games) and map every non-ASCII name to a stable ASCII id.
 */
static uint32_t ascii_id_hash(const char *s) {
    uint32_t h = 2166136261u; /* FNV-1a 32-bit */
    while (*s) {
        h ^= (uint8_t)*s++;
        h *= 16777619u;
    }
    return h;
}

static bool ascii_name_is_safe(const char *s) {
    if (!s || !*s)
        return false;
    for (; *s; ++s) {
        unsigned char c = (unsigned char)*s;
        if (c < 0x20 || c >= 0x7f)
            return false;
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|')
            return false;
    }
    return true;
}

static void make_app_name(const char *base, char *out, size_t out_size) {
    const char *ext;

    if (ascii_name_is_safe(base) && base[0] != '*' && base[0] != '%' &&
        base[0] != '#' && strlen(base) + 1 < out_size) {
        snprintf(out, out_size, "%s", base);
        return;
    }

    /* Keep a plain ASCII extension when the source has one, otherwise use
     * .mrp.  The hash only depends on the original name, so the generated
     * application id (and therefore its saves) is stable across runs. */
    ext = strrchr(base, '.');
    if (!ext || ext == base || strlen(ext) > 8 || !ascii_name_is_safe(ext + 1))
        ext = ".mrp";
    snprintf(out, out_size, "game_%08x%s",
             (unsigned)ascii_id_hash(base), ext);
}

#if VMRP_AUDIO_DEBUG
static void audio_trace(const char *fmt, ...) {
    char path[4096];
    FILE *f;
    va_list ap;
    if (!runtime_dir[0])
        return;
    snprintf(path, sizeof(path), "%s/vmrp_audio.log", runtime_dir);
    f = fopen(path, "a");
    if (!f)
        return;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fclose(f);
}
#else
#define audio_trace(...) ((void)0)
#endif

static bool copy_file(const char *src, const char *dst) {
    FILE *in = fopen(src, "rb");
    if (!in)
        return false;
    FILE *out = fopen(dst, "wb");
    if (!out) {
        fclose(in);
        return false;
    }
    uint8_t buf[64 * 1024];
    size_t n;
    bool ok = true;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            ok = false;
            break;
        }
    }
    fclose(in);
    if (fclose(out) != 0)
        ok = false;
    return ok;
}

static bool copy_tree(const char *src, const char *dst) {
    DIR *dir = opendir(src);
    if (!dir)
        return false;

    struct stat st;
    if (stat(dst, &st) != 0) {
        if (mkdir(dst, 0755) != 0 && errno != EEXIST) {
            closedir(dir);
            return false;
        }
    }

    bool ok = true;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, ".."))
            continue;

        char s[4096], d[4096];
        snprintf(s, sizeof(s), "%s/%s", src, ent->d_name);
        snprintf(d, sizeof(d), "%s/%s", dst, ent->d_name);

        if (stat(s, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode)) {
            if (!copy_tree(s, d))
                ok = false;
        } else if (S_ISREG(st.st_mode)) {
            if (!copy_file(s, d))
                ok = false;
        }
    }
    closedir(dir);
    return ok;
}

static bool make_dir(const char *path) {
    if (mkdir(path, 0755) == 0 || errno == EEXIST)
        return true;
    return false;
}

static bool dir_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static bool path_writable(const char *path) {
    if (!make_dir(path))
        return false;
    char probe[4096];
    snprintf(probe, sizeof(probe), "%s/.vmrp-write-test", path);
    FILE *f = fopen(probe, "wb");
    if (!f)
        return false;
    fputc(0, f);
    fclose(f);
    unlink(probe);
    return true;
}

/* Pick a writable directory for the extracted Mythroad runtime.  On BB10 the
 * save directory can be read-only while the SD-card system directory is
 * writable, so try both before falling back to the current directory. */
static void choose_runtime_dir(const char *save_dir, const char *system_dir) {
    const char *bases[3];
    int count = 0;
    if (save_dir && save_dir[0])
        bases[count++] = save_dir;
    if (system_dir && system_dir[0])
        bases[count++] = system_dir;
    for (int i = 0; i < count; ++i) {
        snprintf(runtime_dir, sizeof(runtime_dir), "%s/vmrp", bases[i]);
        if (path_writable(runtime_dir))
            return;
    }
    snprintf(runtime_dir, sizeof(runtime_dir), "./vmrp-runtime");
    make_dir(runtime_dir);
}

static const char *get_env_dir(unsigned cmd) {
    const char *value = NULL;
    if (!env_cb)
        return NULL;
    if (!env_cb(cmd, &value))
        return NULL;
    return value;
}

/* Copy the shared Mythroad runtime (cfunction.ext + mythroad/) into a
 * writable directory so that the emulated application can create saves. */
static bool prepare_runtime(const char *system_dir) {
    if (!runtime_dir[0])
        return false;
    if (!make_dir(runtime_dir))
        return false;

    char path[4096];

    if (!file_exists((snprintf(path, sizeof(path), "%s/cfunction.ext", runtime_dir), path))) {
        char src[4096];
        if (system_dir && file_exists((snprintf(src, sizeof(src), "%s/cfunction.ext", system_dir), src))) {
            snprintf(path, sizeof(path), "%s/cfunction.ext", runtime_dir);
            if (!copy_file(src, path))
                log_msg(RETRO_LOG_ERROR, "VMRP: cannot copy cfunction.ext\n");
        }
    }

    snprintf(path, sizeof(path), "%s/mythroad", runtime_dir);
    if (!dir_exists(path) && system_dir) {
        char src[4096];
        snprintf(src, sizeof(src), "%s/mythroad", system_dir);
        if (dir_exists(src) && !copy_tree(src, path))
            log_msg(RETRO_LOG_ERROR, "VMRP: cannot copy mythroad runtime\n");
    }

    return file_exists((snprintf(path, sizeof(path), "%s/cfunction.ext", runtime_dir), path));
}

/* ------------------------------------------------------------------ */
/* video                                                               */
/* ------------------------------------------------------------------ */

void guiDrawBitmap(uint16_t *bmp, int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)x;
    (void)y;
    (void)w;
    (void)h;

    /* The Mythroad bridge always passes the full 240x320 RGB565 screen
     * buffer here, regardless of the dirty rectangle arguments.  The SDL
     * frontend mirrors that behaviour as well. */
    if (bmp) {
        int row;
        for (row = 0; row < SCREEN_HEIGHT; row++) {
            memcpy(&video_buffer[row * OUT_WIDTH + OUT_XOFF],
                   bmp + row * SCREEN_WIDTH,
                   SCREEN_WIDTH * sizeof(uint16_t));
        }
    }
}

/* ------------------------------------------------------------------ */
/* text input (no real on-screen keyboard in a libretro core)           */
/* ------------------------------------------------------------------ */

static char edit_buffer[256];
static bool edit_active;

int32_t editCreate(const char *title, const char *text, int32_t type, int32_t max_size) {
    (void)title;
    (void)type;
    edit_active = true;
    if (text)
        snprintf(edit_buffer, sizeof(edit_buffer), "%s", text);
    else
        edit_buffer[0] = '\0';
    (void)max_size;
    return 1234;
}

int32_t editRelease(int32_t edit) {
    (void)edit;
    edit_active = false;
    return MR_SUCCESS;
}

char *editGetText(int32_t edit) {
    (void)edit;
    return edit_buffer;
}

/* ------------------------------------------------------------------ */
/* timers                                                              */
/* ------------------------------------------------------------------ */

static uint32_t timer_interval_ms;
static double timer_accum_ms;

int32_t timerStart(uint16_t t) {
    timer_interval_ms = t;
    timer_accum_ms = 0.0;
    return MR_SUCCESS;
}

int32_t timerStop(void) {
    timer_interval_ms = 0;
    timer_accum_ms = 0.0;
    return MR_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* audio                                                               */
/* ------------------------------------------------------------------ */

typedef struct WavData {
    int16_t *samples; /* interleaved stereo at 44100 Hz */
    uint32_t frames;
    uint32_t position;
    bool loop;
} WavData;

static WavData wav;

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wav_stop(void) {
    free(wav.samples);
    memset(&wav, 0, sizeof(wav));
}

/* Convert mono/stereo PCM of arbitrary rate to 44100 Hz stereo s16. */
static bool wav_convert(const uint8_t *data, uint32_t len, uint32_t rate,
                        uint16_t channels, uint16_t bits, bool loop) {
    if (!data || !len || !rate || !channels || (bits != 8 && bits != 16))
        return false;

    uint32_t bytes_per_sample = bits / 8;
    uint32_t frame_bytes = bytes_per_sample * channels;
    uint32_t in_frames = len / frame_bytes;
    if (!in_frames)
        return false;

    uint64_t out64 = ((uint64_t)in_frames * VMRP_SAMPLE_RATE + rate - 1) / rate;
    if (!out64 || out64 > (64u * 1024u * 1024u))
        return false;
    uint32_t out_frames = (uint32_t)out64;

    int16_t *out = malloc((size_t)out_frames * 2 * sizeof(int16_t));
    if (!out)
        return false;

    for (uint32_t i = 0; i < out_frames; ++i) {
        uint32_t src_frame = (uint32_t)(((uint64_t)i * rate) / VMRP_SAMPLE_RATE);
        if (src_frame >= in_frames)
            src_frame = in_frames - 1;

        int32_t left = 0, right = 0;
        for (uint16_t c = 0; c < channels; ++c) {
            const uint8_t *p = data + (size_t)src_frame * frame_bytes + (size_t)c * bytes_per_sample;
            int32_t v;
            if (bits == 8)
                v = ((int32_t)p[0] - 128) << 8;
            else
                v = (int16_t)rd16(p);
            if (c == 0)
                left = v;
            else
                right = v;
        }
        if (channels == 1)
            right = left;

        out[i * 2 + 0] = (int16_t)left;
        out[i * 2 + 1] = (int16_t)right;
    }

    wav_stop();
    wav.samples = out;
    wav.frames = out_frames;
    wav.loop = loop;
    return true;
}

static bool play_wav(const uint8_t *data, uint32_t len, bool loop) {
    if (len < 44 || memcmp(data, "RIFF", 4) != 0 || memcmp(data + 8, "WAVE", 4) != 0)
        return false;

    const uint8_t *p = data + 12;
    const uint8_t *end = data + len;
    uint16_t format = 1, channels = 0, bits = 0;
    uint32_t rate = 0;
    const uint8_t *pcm = NULL;
    uint32_t pcm_len = 0;

    while (p + 8 <= end) {
        uint32_t chunk_len = rd32(p + 4);
        const uint8_t *chunk = p + 8;
        if (chunk + chunk_len > end)
            chunk_len = (uint32_t)(end - chunk);

        if (!memcmp(p, "fmt ", 4) && chunk_len >= 16) {
            format = rd16(chunk + 0);
            channels = rd16(chunk + 2);
            rate = rd32(chunk + 4);
            bits = rd16(chunk + 14);
        } else if (!memcmp(p, "data", 4)) {
            pcm = chunk;
            pcm_len = chunk_len;
        }

        p = chunk + chunk_len + (chunk_len & 1u);
    }

    if (format != 1 || !pcm || !pcm_len)
        return false;
    return wav_convert(pcm, pcm_len, rate, channels, bits, loop);
}

#if VMRP_ENABLE_MIDI
static bool midi_ensure(void)
{
    if (midi_player)
        return true;

    mj_config cfg;
    cfg.sample_rate = VMRP_SAMPLE_RATE;
    cfg.max_voices = 0;
    cfg.gain = 0.35f;
    midi_player = mj_create(&cfg);
    if (!midi_player)
        log_msg(RETRO_LOG_ERROR, "VMRP: cannot create MIDI player\n");
    return midi_player != NULL;
}
#endif

int32_t vmrp_audio_play(int32_t type, const void *data, uint32_t data_len, int32_t loop) {
    int32_t rc;

    audio_trace("f=%llu PLAY type=%d len=%u loop=%d\n",
                (unsigned long long)audio_frame, (int)type, data_len, (int)loop);

    if (!data || !data_len) {
        audio_trace("f=%llu PLAY-DONE type=%d empty\n",
                    (unsigned long long)audio_frame, (int)type);
        return MR_FAILED;
    }

    switch (type) {
        case VMRP_AUDIO_WAV:
            if (play_wav((const uint8_t *)data, data_len, loop != 0))
                rc = MR_SUCCESS;
            else {
                log_msg(RETRO_LOG_WARN, "VMRP: unsupported WAV data\n");
                rc = MR_FAILED;
            }
            break;

        case VMRP_AUDIO_PCM: {
            /* Mythroad PCM is signed 16-bit mono at 8 kHz. */
            if (!wav_convert((const uint8_t *)data, data_len, 8000, 1, 16, loop != 0))
                rc = MR_FAILED;
            else
                rc = MR_SUCCESS;
            break;
        }

        case VMRP_AUDIO_MIDI:
#if VMRP_ENABLE_MIDI
            if (!midi_ensure()) {
                rc = MR_FAILED;
                break;
            }
            audio_trace("f=%llu MIDI-BEFORE-LOAD playing=%d active=%d score_ms=%.1f err=%s",
                        (unsigned long long)audio_frame,
                        mj_playing(midi_player), mj_active(midi_player),
                        mj_score_ms(midi_player),
                        mj_error(midi_player) ? mj_error(midi_player) : "(none)");
            if (mj_load(midi_player, data, data_len) != 0) {
                audio_trace("f=%llu MIDI-LOAD-FAIL rc!=0 playing=%d active=%d err=%s",
                            (unsigned long long)audio_frame,
                            mj_playing(midi_player), mj_active(midi_player),
                            mj_error(midi_player) ? mj_error(midi_player) : "(none)");
                log_msg(RETRO_LOG_WARN, "VMRP: bad MIDI data: %s\n",
                        mj_error(midi_player) ? mj_error(midi_player)
                                              : "parse error");
                rc = MR_FAILED;
                break;
            }
#if VMRP_AUDIO_DEBUG
            {
                mj_info info;
                mj_get_info(midi_player, &info);
                audio_trace("f=%llu MIDI-AFTER-LOAD fmt=%d tracks=%d div=%u events=%u notes=%u/%u progs=%u ctrl=%u tempo=%u score_ms=%.1f",
                            (unsigned long long)audio_frame,
                            info.format, info.tracks, (unsigned)info.division,
                            (unsigned)info.events, (unsigned)info.note_on,
                            (unsigned)info.note_off, (unsigned)info.programs,
                            (unsigned)info.controllers,
                            (unsigned)info.tempo_changes, mj_score_ms(midi_player));
            }
#endif
            mj_start(midi_player, loop != 0);
            audio_trace("f=%llu MIDI-AFTER-START playing=%d active=%d score_ms=%.1f err=%s",
                        (unsigned long long)audio_frame,
                        mj_playing(midi_player), mj_active(midi_player),
                        mj_score_ms(midi_player),
                        mj_error(midi_player) ? mj_error(midi_player) : "(none)");
            log_msg(RETRO_LOG_INFO, "VMRP: MIDI %u bytes, %.1f s, loop=%d\n",
                    data_len, mj_score_ms(midi_player) / 1000.0, (int)loop);
            rc = MR_SUCCESS;
#else
            log_msg(RETRO_LOG_WARN, "VMRP: MIDI support is disabled at build time\n");
            rc = MR_FAILED;
#endif
            break;

        case VMRP_AUDIO_MP3:
        case VMRP_AUDIO_AMR:
        default:
            log_msg(RETRO_LOG_WARN, "VMRP: audio type %d is not implemented yet\n", (int)type);
            rc = MR_FAILED;
            break;
    }

    audio_trace("f=%llu PLAY-DONE type=%d rc=%d\n",
                (unsigned long long)audio_frame, (int)type, (int)rc);
    return rc;
}

int32_t vmrp_audio_stop(int32_t type) {
    audio_trace("f=%llu STOP type=%d\n",
                (unsigned long long)audio_frame, (int)type);
    switch (type) {
        case VMRP_AUDIO_MIDI:
#if VMRP_ENABLE_MIDI
            if (midi_player) {
                audio_trace("f=%llu MIDI-BEFORE-STOP playing=%d active=%d score_ms=%.1f",
                            (unsigned long long)audio_frame,
                            mj_playing(midi_player), mj_active(midi_player),
                            mj_score_ms(midi_player));
                mj_stop(midi_player);
                audio_trace("f=%llu MIDI-AFTER-STOP playing=%d active=%d",
                            (unsigned long long)audio_frame,
                            mj_playing(midi_player), mj_active(midi_player));
            }
#endif
            break;

        case VMRP_AUDIO_WAV:
        case VMRP_AUDIO_PCM:
            wav_stop();
            break;

        default:
            /* MP3/AMR are not implemented; do not disturb WAV or MIDI. */
            break;
    }
    return MR_SUCCESS;
}

static void audio_render(int16_t *out, uint32_t frames) {
    memset(out, 0, (size_t)frames * 2 * sizeof(int16_t));

    /* Existing WAV/PCM path, unchanged. */
    if (wav.samples && wav.frames) {
        for (uint32_t i = 0; i < frames; ++i) {
            if (wav.position >= wav.frames) {
                if (wav.loop)
                    wav.position = 0;
                else
                    break;
            }
            int32_t l = out[i * 2 + 0] + wav.samples[wav.position * 2 + 0];
            int32_t r = out[i * 2 + 1] + wav.samples[wav.position * 2 + 1];
            if (l > 32767) l = 32767;
            if (l < -32768) l = -32768;
            if (r > 32767) r = 32767;
            if (r < -32768) r = -32768;
            out[i * 2 + 0] = (int16_t)l;
            out[i * 2 + 1] = (int16_t)r;
            ++wav.position;
        }
    }

#if VMRP_ENABLE_MIDI
    /* MIDI is generated into its own buffer and summed afterwards.  The
     * buffer is fully overwritten for every chunk, so no stale samples from
     * a previous frame or a stopped song are mixed in.  Keep rendering while
     * the score is running even if no voice is active (rests still advance
     * the event clock), and finish release tails after it ends. */
    if (midi_player && (mj_playing(midi_player) || mj_active(midi_player))) {
        uint32_t done = 0;
        while (done < frames) {
            uint32_t n = frames - done;
            if (n > VMRP_FRAMES_PER_RUN)
                n = VMRP_FRAMES_PER_RUN;

            mj_render(midi_player, midi_scratch, n);
            for (uint32_t i = 0; i < n; ++i) {
                int32_t l = out[(done + i) * 2 + 0] + midi_scratch[i * 2 + 0];
                int32_t r = out[(done + i) * 2 + 1] + midi_scratch[i * 2 + 1];
                if (l > 32767) l = 32767;
                if (l < -32768) l = -32768;
                if (r > 32767) r = 32767;
                if (r < -32768) r = -32768;
                out[(done + i) * 2 + 0] = (int16_t)l;
                out[(done + i) * 2 + 1] = (int16_t)r;
            }
            done += n;
        }
    }
#endif
}

/* ------------------------------------------------------------------ */
/* input                                                               */
/* ------------------------------------------------------------------ */

static bool key_state[MR_KEY_NONE];
static int pointer_last_x = -1;
static int pointer_last_y = -1;
static bool pointer_down;

static void send_key(int key, bool down) {
    if (key < 0 || key >= MR_KEY_NONE)
        return;
    if (key_state[key] == down)
        return;
    key_state[key] = down;
    event(down ? MR_KEY_PRESS : MR_KEY_RELEASE, key, 0);
}

static int map_joypad(unsigned id) {
    switch (id) {
        case RETRO_DEVICE_ID_JOYPAD_UP: return MR_KEY_UP;
        case RETRO_DEVICE_ID_JOYPAD_DOWN: return MR_KEY_DOWN;
        case RETRO_DEVICE_ID_JOYPAD_LEFT: return MR_KEY_LEFT;
        case RETRO_DEVICE_ID_JOYPAD_RIGHT: return MR_KEY_RIGHT;
        case RETRO_DEVICE_ID_JOYPAD_A: return MR_KEY_5;
        case RETRO_DEVICE_ID_JOYPAD_B: return MR_KEY_SOFTRIGHT;
        case RETRO_DEVICE_ID_JOYPAD_X: return MR_KEY_SOFTLEFT;
        case RETRO_DEVICE_ID_JOYPAD_Y: return MR_KEY_STAR;
        case RETRO_DEVICE_ID_JOYPAD_L: return MR_KEY_9;
        case RETRO_DEVICE_ID_JOYPAD_R: return MR_KEY_3;
        case RETRO_DEVICE_ID_JOYPAD_L2: return MR_KEY_1;
        case RETRO_DEVICE_ID_JOYPAD_R2: return MR_KEY_7;
        case RETRO_DEVICE_ID_JOYPAD_L3: return MR_KEY_0;
        case RETRO_DEVICE_ID_JOYPAD_R3: return MR_KEY_POUND;
        case RETRO_DEVICE_ID_JOYPAD_START: return MR_KEY_SEND;
        case RETRO_DEVICE_ID_JOYPAD_SELECT: return MR_KEY_POWER;
        default: return -1;
    }
}

static void poll_keyboard(bool down[MR_KEY_NONE]) {
    static const struct { unsigned retrok; int mr; } map[] = {
        { RETROK_UP, MR_KEY_UP },       { RETROK_DOWN, MR_KEY_DOWN },
        { RETROK_LEFT, MR_KEY_LEFT },   { RETROK_RIGHT, MR_KEY_RIGHT },
        { RETROK_RETURN, MR_KEY_SELECT },
        { RETROK_MINUS, MR_KEY_STAR },  { RETROK_EQUALS, MR_KEY_POUND },
        { RETROK_TAB, MR_KEY_SEND },    { RETROK_ESCAPE, MR_KEY_POWER },
        { RETROK_0, MR_KEY_0 }, { RETROK_1, MR_KEY_1 }, { RETROK_2, MR_KEY_2 },
        { RETROK_3, MR_KEY_3 }, { RETROK_4, MR_KEY_4 }, { RETROK_5, MR_KEY_5 },
        { RETROK_6, MR_KEY_6 }, { RETROK_7, MR_KEY_7 }, { RETROK_8, MR_KEY_8 },
        { RETROK_9, MR_KEY_9 },
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); ++i) {
        if (input_state_cb &&
            input_state_cb(0, RETRO_DEVICE_KEYBOARD, 0, map[i].retrok))
            down[map[i].mr] = true;
    }
}

static void poll_pointer(void) {
    if (!input_state_cb)
        return;

    int16_t px = (int16_t)input_state_cb(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_X);
    int16_t py = (int16_t)input_state_cb(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_Y);
    bool down = input_state_cb(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_PRESSED) != 0;

    int x = ((int)px + 32768) * OUT_WIDTH / 65536 - OUT_XOFF;
    int y = ((int)py + 32768) * OUT_HEIGHT / 65536;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x >= SCREEN_WIDTH) x = SCREEN_WIDTH - 1;
    if (y >= SCREEN_HEIGHT) y = SCREEN_HEIGHT - 1;

    if (down) {
        if (!pointer_down || x != pointer_last_x || y != pointer_last_y)
            event(MR_MOUSE_DOWN, x, y);
        else
            event(MR_MOUSE_MOVE, x, y);
        pointer_last_x = x;
        pointer_last_y = y;
    } else if (pointer_down) {
        event(MR_MOUSE_UP, pointer_last_x >= 0 ? pointer_last_x : x,
              pointer_last_y >= 0 ? pointer_last_y : y);
        pointer_last_x = -1;
        pointer_last_y = -1;
    }
    pointer_down = down;
}

static void poll_input(bool deliver) {
    bool down[MR_KEY_NONE] = {false};

    if (input_poll_cb)
        input_poll_cb();

    if (input_state_cb) {
        static const unsigned ids[] = {
            RETRO_DEVICE_ID_JOYPAD_UP, RETRO_DEVICE_ID_JOYPAD_DOWN,
            RETRO_DEVICE_ID_JOYPAD_LEFT, RETRO_DEVICE_ID_JOYPAD_RIGHT,
            RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_B,
            RETRO_DEVICE_ID_JOYPAD_X, RETRO_DEVICE_ID_JOYPAD_Y,
            RETRO_DEVICE_ID_JOYPAD_L, RETRO_DEVICE_ID_JOYPAD_R,
            RETRO_DEVICE_ID_JOYPAD_L2, RETRO_DEVICE_ID_JOYPAD_R2,
            RETRO_DEVICE_ID_JOYPAD_L3, RETRO_DEVICE_ID_JOYPAD_R3,
            RETRO_DEVICE_ID_JOYPAD_START, RETRO_DEVICE_ID_JOYPAD_SELECT,
        };
        for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); ++i) {
            int mr = map_joypad(ids[i]);
            if (mr >= 0 && input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, ids[i]))
                down[mr] = true;
        }
        poll_keyboard(down);
    }

    /* Always drain frontend input so BB10's QNX event queue and the menu
     * hotkey keep working; never deliver input to a guest that called exit(). */
    if (deliver) {
        for (int i = 0; i < MR_KEY_NONE && !game_exit_requested; ++i)
            send_key(i, down[i]);
        if (!game_exit_requested)
            poll_pointer();
    }
}

/* ------------------------------------------------------------------ */
/* libretro API                                                        */
/* ------------------------------------------------------------------ */

void retro_set_environment(retro_environment_t cb) {
    env_cb = cb;
    bool no_game = true;
    if (env_cb)
        env_cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_game);
}

void retro_set_video_refresh(retro_video_refresh_t cb) { video_cb = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb) { (void)cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { audio_batch_cb = cb; }
void retro_set_input_poll(retro_input_poll_t cb) { input_poll_cb = cb; }
void retro_set_input_state(retro_input_state_t cb) { input_state_cb = cb; }

unsigned retro_api_version(void) { return RETRO_API_VERSION; }

void retro_init(void) {
    struct retro_log_callback log;
    if (env_cb && env_cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log))
        log_cb = log.log;
    bridge_set_exit_callback(request_game_exit);
#if VMRP_ENABLE_MIDI
    log_msg(RETRO_LOG_INFO, "VMRP: MIDI synth enabled\n");
#endif
}

void retro_deinit(void) {
    if (game_loaded)
        retro_unload_game();
    wav_stop();
#if VMRP_ENABLE_MIDI
    if (midi_player) {
        mj_destroy(midi_player);
        midi_player = NULL;
    }
#endif
}

void retro_get_system_info(struct retro_system_info *info) {
    memset(info, 0, sizeof(*info));
    info->library_name = "VMRP";
    info->library_version = "1.0";
    info->valid_extensions = "mrp";
    info->need_fullpath = false;
    info->block_extract = false;
}

void retro_get_system_av_info(struct retro_system_av_info *info) {
    memset(info, 0, sizeof(*info));
    info->geometry.base_width = OUT_WIDTH;
    info->geometry.base_height = OUT_HEIGHT;
    info->geometry.max_width = OUT_WIDTH;
    info->geometry.max_height = OUT_HEIGHT;
    info->geometry.aspect_ratio = 1.0f;
    info->timing.fps = VMRP_FPS;
    info->timing.sample_rate = VMRP_SAMPLE_RATE;
}

void retro_set_controller_port_device(unsigned port, unsigned device) {
    (void)port;
    (void)device;
}

void retro_reset(void) {
    /* Restarting a Mythroad application is safest by unloading/reloading in
     * the frontend.  Keep the current frame as-is. */
}

void retro_run(void) {
    if (!game_loaded)
        return;

    ++audio_frame;
    ++audio_frame;
    /* Always drain frontend input; only deliver it while the guest runs. */
    poll_input(!game_exit_requested);

    if (!game_exit_requested) {
        pollVmrpEvent();

        /* The guest may call exit() inside pollVmrpEvent(). */
        if (!game_exit_requested) {
            timer_accum_ms += 1000.0 / VMRP_FPS;
            if (timer_interval_ms) {
                int guard = 0;
                while (timer_accum_ms >= timer_interval_ms &&
                       guard++ < 4 && !game_exit_requested) {
                    timer_accum_ms -= timer_interval_ms;
                    timer();
                }
            }
        }
    }

    int16_t audio[VMRP_FRAMES_PER_RUN * 2];
    if (game_exit_requested) {
        /* Guest called exit().  Keep the frontend alive; present a black,
         * silent frame and let the user open the menu / Close Content. */
        memset(audio, 0, sizeof(audio));
        memset(video_buffer, 0, sizeof(video_buffer));
    } else {
        audio_render(audio, VMRP_FRAMES_PER_RUN);
    }

    if (audio_batch_cb)
        audio_batch_cb(audio, VMRP_FRAMES_PER_RUN);

    if (video_cb)
        video_cb(video_buffer, OUT_WIDTH, OUT_HEIGHT, OUT_WIDTH * sizeof(uint16_t));

    if (game_exit_requested && !game_exit_message_sent) {
        game_exit_message_sent = true;
        log_msg(RETRO_LOG_INFO,
                "VMRP: game ended; frontend shutdown suppressed\n");
        if (env_cb) {
            struct retro_message msg;
            msg.msg = "Game ended. Open the RetroArch menu and choose Close Content.";
            msg.frames = 300;
            (void)env_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &msg);
        }
    }
}

size_t retro_serialize_size(void) { return 0; }
bool retro_serialize(void *data, size_t size) { (void)data; (void)size; return false; }
bool retro_unserialize(const void *data, size_t size) { (void)data; (void)size; return false; }

void retro_cheat_reset(void) {}
void retro_cheat_set(unsigned index, bool enabled, const char *code) {
    (void)index; (void)enabled; (void)code;
}

static bool read_game_file(const char *path, uint8_t **data, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    long len = ftell(f);
    if (len < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return false;
    }
    uint8_t *buf = malloc((size_t)len);
    if (!buf) {
        fclose(f);
        return false;
    }
    if (len > 0 && fread(buf, 1, (size_t)len, f) != (size_t)len) {
        free(buf);
        fclose(f);
        return false;
    }
    fclose(f);
    *data = buf;
    *size = (size_t)len;
    return true;
}

bool retro_load_game(const struct retro_game_info *game) {
    if (!game)
        return false;

    vmrp_diag("L1 retro_load_game enter path=%s data=%p size=%u",
              game->path ? game->path : "(null)", game->data,
              (unsigned)game->size);

    game_exit_requested = false;
    game_exit_message_sent = false;

    if (env_cb) {
        enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_RGB565;
        if (!env_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt)) {
            log_msg(RETRO_LOG_ERROR, "VMRP: RGB565 video is not supported\n");
            return false;
        }
    }

    const char *system_dir = get_env_dir(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY);
    const char *save_dir = get_env_dir(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY);

    vmrp_diag("L2 system=%s save=%s", system_dir ? system_dir : "(null)",
              save_dir ? save_dir : "(null)");

    choose_runtime_dir(save_dir, system_dir);
    vmrp_diag("L3 runtime=%s", runtime_dir);

    if (!prepare_runtime(system_dir)) {
        vmrp_diag("L4 prepare_runtime FAILED");
        log_msg(RETRO_LOG_ERROR,
                "VMRP: cfunction.ext was not found. Put cfunction.ext and mythroad/ "
                "into the RetroArch system directory (%s).\n",
                system_dir ? system_dir : "?");
        return false;
    }
    vmrp_diag("L4 prepare_runtime OK");

    if (!getcwd(original_cwd, sizeof(original_cwd)))
        original_cwd[0] = '\0';

    /* Resolve a relative content path before entering the runtime directory. */
    char resolved_game_path[4096];
    const char *input_game_path = game->path;
    if (game->path && game->path[0] != '/' && original_cwd[0]) {
        snprintf(resolved_game_path, sizeof(resolved_game_path), "%s/%s",
                 original_cwd, game->path);
        input_game_path = resolved_game_path;
    }

    if (chdir(runtime_dir) != 0) {
        vmrp_diag("L5 chdir runtime FAILED path=%s", runtime_dir);
        log_msg(RETRO_LOG_ERROR, "VMRP: cannot enter runtime dir %s\n", runtime_dir);
        return false;
    }
    vmrp_diag("L5 chdir runtime OK path=%s", runtime_dir);

    /* Mythroad applications use their own filename as an application id, so
     * keep the original name when it is ASCII instead of renaming everything
     * to game.mrp.  Non-ASCII names (UTF-8 from RetroArch, or GBK stored on
     * the SD card) are mapped to a stable ASCII id because the Mythroad
     * runtime re-encodes every internal path as GBK. */
    const char *src_path = game->path ? game->path : "game.mrp";
    const char *base = src_path;
    for (const char *p = src_path; *p; ++p) {
        if (*p == '/' || *p == '\\')
            base = p + 1;
    }
    if (!*base)
        base = "game.mrp";
    char game_name[512];
    make_app_name(base, game_name, sizeof(game_name));
    vmrp_diag("L6 game_name=%s input=%s", game_name,
              input_game_path ? input_game_path : "(null)");
    if (strcmp(game_name, base) != 0) {
        log_msg(RETRO_LOG_INFO,
                "VMRP: content name '%.120s' mapped to ASCII id '%s' "
                "(Mythroad expects a GB2312 pack name)\n",
                base, game_name);
    }

    char game_path[4096];
    snprintf(game_path, sizeof(game_path), "%s/%s", runtime_dir, game_name);
    bool have_game = false;
    if (game->data && game->size) {
        FILE *f = fopen(game_path, "wb");
        if (f) {
            have_game = fwrite(game->data, 1, game->size, f) == game->size;
            fclose(f);
        }
    } else if (input_game_path) {
        uint8_t *data = NULL;
        size_t size = 0;
        if (read_game_file(input_game_path, &data, &size)) {
            FILE *f = fopen(game_path, "wb");
            if (f) {
                have_game = fwrite(data, 1, size, f) == size;
                fclose(f);
            }
            free(data);
        }
    }

    if (!have_game) {
        vmrp_diag("L7 have_game=0 game_path=%s", game_path);
        log_msg(RETRO_LOG_ERROR, "VMRP: cannot write %s\n", game_path);
        if (original_cwd[0])
            chdir(original_cwd);
        return false;
    }
    vmrp_diag("L7 have_game=1 game_path=%s", game_path);

    /* The stock Mythroad launcher installs a copy of the application inside
     * mythroad/.  Some applications open mythroad/<name> for their assets, so
     * an empty marker file is not enough: copy the whole MRP. */
    char mythroad_dir[4096];
    snprintf(mythroad_dir, sizeof(mythroad_dir), "%s/mythroad", runtime_dir);
    make_dir(mythroad_dir);
    char marker_path[4096];
    snprintf(marker_path, sizeof(marker_path), "%s/%s", mythroad_dir, game_name);
    if (!copy_file(game_path, marker_path))
        log_msg(RETRO_LOG_WARN, "VMRP: cannot install %s under mythroad/\n", game_name);

    memset(video_buffer, 0, sizeof(video_buffer));
    memset(key_state, 0, sizeof(key_state));
    pointer_last_x = pointer_last_y = -1;
    pointer_down = false;
    timer_interval_ms = 0;
    timer_accum_ms = 0.0;
    wav_stop();
#if VMRP_ENABLE_MIDI
    if (midi_player)
        mj_unload(midi_player);
#endif

    int32_t rc = startVmrp(game_name, "start.mr", NULL);
    vmrp_diag("L8 startVmrp rc=%d", (int)rc);
    if (rc != MR_SUCCESS) {
        log_msg(RETRO_LOG_ERROR, "VMRP: startVmrp failed: %d\n", (int)rc);
        freeVmrp();
        if (original_cwd[0])
            chdir(original_cwd);
        return false;
    }

    game_loaded = true;
    vmrp_diag("L9 loaded OK");
    log_msg(RETRO_LOG_INFO, "VMRP: loaded %s\n", game->path ? game->path : "<memory>");
    return true;
}

bool retro_load_game_special(unsigned game_type,
                             const struct retro_game_info *info,
                             size_t num_info) {
    (void)game_type;
    (void)info;
    (void)num_info;
    /* Old BB10 RetroArch requires the symbol to exist even for cores that
     * only load a single content file. */
    return false;
}

void retro_unload_game(void) {
    if (!game_loaded)
        return;
    freeVmrp();
    game_exit_requested = false;
    game_exit_message_sent = false;
    wav_stop();
#if VMRP_ENABLE_MIDI
    if (midi_player)
        mj_unload(midi_player);
#endif
    game_loaded = false;
    if (original_cwd[0])
        chdir(original_cwd);
}

unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }

void *retro_get_memory_data(unsigned id) { (void)id; return NULL; }
size_t retro_get_memory_size(unsigned id) { (void)id; return 0; }
