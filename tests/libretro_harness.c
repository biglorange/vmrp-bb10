/* Minimal libretro host used to validate the VMRP core without RetroArch.
 * It loads the core through dlopen, provides system/save directories, runs a
 * requested number of frames and writes the last frame plus audio stats. */

#include <dlfcn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libretro.h"

static const char *system_dir;
static const char *save_dir;
static retro_log_printf_t core_log;
static unsigned frame_count;
static unsigned char *last_frame;
static unsigned last_width, last_height, last_pitch;
static uint64_t audio_samples;
static int64_t audio_peak;
static FILE *audio_out;
static uint64_t frame_hash;
static uint64_t last_hash;
static unsigned hash_changes;

/* Optional synthetic input, configured with environment variables:
 *   VMRP_CLICK="x,y,start_frame,end_frame"
 *   VMRP_KEY="retro_key,start_frame,end_frame"
 * Screen coordinates are in the core's 240x320 space. */
static int click_x = -1, click_y = -1, click_start = -1, click_end = -1;
static int key_code = -1, key_start = -1, key_end = -1;

typedef struct Click { int x, y, start, end; } Click;
static Click clicks[64];
static int click_count;

typedef struct KeyWindow { int code, start, end; } KeyWindow;
static KeyWindow keys[64];
static int key_count;

typedef struct PadWindow { int id, start, end; } PadWindow;
static PadWindow pads[64];
static int pad_count;

static const Click *active_click(void) {
    for (int i = 0; i < click_count; ++i)
        if ((int)frame_count >= clicks[i].start && (int)frame_count < clicks[i].end)
            return &clicks[i];
    return NULL;
}

static void log_printf(enum retro_log_level level, const char *fmt, ...) {
    (void)level;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fflush(stderr);
}

static bool environment(unsigned cmd, void *data) {
    switch (cmd) {
        case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
            *(const char **)data = system_dir;
            return true;
        case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
            *(const char **)data = save_dir;
            return true;
        case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
            ((struct retro_log_callback *)data)->log = log_printf;
            return true;
        case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
            return *(const enum retro_pixel_format *)data == RETRO_PIXEL_FORMAT_RGB565;
        case RETRO_ENVIRONMENT_GET_VARIABLE: {
            struct retro_variable *var = (struct retro_variable *)data;
            const char *value = var->key ? getenv(var->key) : NULL;
            if (value) {
                var->value = value;
                return true;
            }
            return false;
        }
        case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
        case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
        case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
            return true;
        default:
            return false;
    }
}

static void video_refresh(const void *data, unsigned width, unsigned height, size_t pitch) {
    if (!data)
        return;
    size_t size = (size_t)pitch * height;
    if (!last_frame || last_width != width || last_height != height || last_pitch != pitch) {
        free(last_frame);
        last_frame = malloc(size);
        last_width = width;
        last_height = height;
        last_pitch = (unsigned)pitch;
    }
    if (last_frame) {
        memcpy(last_frame, data, size);
        uint64_t h = 1469598103934665603ull;
        const unsigned char *p = (const unsigned char *)data;
        for (size_t i = 0; i < size; ++i) {
            h ^= p[i];
            h *= 1099511628211ull;
        }
        frame_hash = h;
        if (h != last_hash) {
            if (hash_changes < 40)
                fprintf(stderr, "[harness] frame %u hash -> %016llx\n",
                        frame_count, (unsigned long long)h);
            ++hash_changes;
            last_hash = h;
        }
        ++frame_count;
    }
}

static size_t audio_batch(const int16_t *data, size_t frames) {
    for (size_t i = 0; i < frames * 2; ++i) {
        int64_t v = data[i];
        if (v < 0) v = -v;
        if (v > audio_peak) audio_peak = v;
    }
    if (audio_out)
        fwrite(data, sizeof(int16_t) * 2, frames, audio_out);
    audio_samples += frames;
    return frames;
}

static void audio_sample(int16_t left, int16_t right) { (void)left; (void)right; }
static void input_poll(void) {}

static bool in_window(int start, int end) {
    return start >= 0 && (int)frame_count >= start && (int)frame_count < end;
}

static int16_t input_state(unsigned port, unsigned device, unsigned index, unsigned id) {
    (void)port;
    (void)index;
    if (device == RETRO_DEVICE_JOYPAD) {
        for (int i = 0; i < pad_count; ++i)
            if ((int)id == pads[i].id && (int)frame_count >= pads[i].start &&
                (int)frame_count < pads[i].end)
                return 1;
        return 0;
    }
    if (device == RETRO_DEVICE_POINTER) {
        const Click *c = active_click();
        int x = c ? c->x : click_x;
        int y = c ? c->y : click_y;
        bool pressed = c ? true : in_window(click_start, click_end);
        int16_t px = (int16_t)((x * 65536) / 240 - 32768);
        int16_t py = (int16_t)((y * 65536) / 320 - 32768);
        switch (id) {
            case RETRO_DEVICE_ID_POINTER_X: return px;
            case RETRO_DEVICE_ID_POINTER_Y: return py;
            case RETRO_DEVICE_ID_POINTER_PRESSED: return pressed ? 1 : 0;
        }
    }
    if (device == RETRO_DEVICE_KEYBOARD) {
        for (int i = 0; i < key_count; ++i)
            if ((int)id == keys[i].code && (int)frame_count >= keys[i].start &&
                (int)frame_count < keys[i].end)
                return 1;
        if ((int)id == key_code)
            return in_window(key_start, key_end) ? 1 : 0;
    }
    return 0;
}

static void write_ppm(const char *path) {
    if (!last_frame)
        return;
    FILE *f = fopen(path, "wb");
    if (!f)
        return;
    fprintf(f, "P6\n%u %u\n255\n", last_width, last_height);
    for (unsigned y = 0; y < last_height; ++y) {
        const uint16_t *row = (const uint16_t *)(last_frame + y * last_pitch);
        for (unsigned x = 0; x < last_width; ++x) {
            uint16_t c = row[x];
            unsigned char rgb[3] = {
                (unsigned char)(((c >> 11) & 31) * 255 / 31),
                (unsigned char)(((c >> 5) & 63) * 255 / 63),
                (unsigned char)((c & 31) * 255 / 31),
            };
            fwrite(rgb, 1, 3, f);
        }
    }
    fclose(f);
}

int main(int argc, char **argv) {
    if (argc < 5) {
        fprintf(stderr, "usage: %s core.so system_dir save_dir game.mrp [frames] [ppm]\n", argv[0]);
        return 2;
    }
    const char *core_path = argv[1];
    system_dir = argv[2];
    save_dir = argv[3];
    const char *game_path = argv[4];
    int frames = argc > 5 ? atoi(argv[5]) : 180;
    const char *ppm_path = argc > 6 ? argv[6] : "/tmp/vmrp-libretro-last.ppm";

    const char *audio_env = getenv("VMRP_AUDIO_OUT");
    if (audio_env && *audio_env)
        audio_out = fopen(audio_env, "wb");

    const char *click_env = getenv("VMRP_CLICK");
    if (click_env)
        sscanf(click_env, "%d,%d,%d,%d", &click_x, &click_y, &click_start, &click_end);
    const char *clicks_env = getenv("VMRP_CLICKS");
    if (clicks_env) {
        const char *p = clicks_env;
        while (*p && click_count < (int)(sizeof(clicks) / sizeof(clicks[0]))) {
            int x, y, a, b;
            if (sscanf(p, "%d,%d,%d,%d", &x, &y, &a, &b) == 4)
                clicks[click_count++] = (Click){x, y, a, b};
            const char *semi = strchr(p, ';');
            if (!semi) break;
            p = semi + 1;
        }
    }
    const char *key_env = getenv("VMRP_KEY");
    if (key_env)
        sscanf(key_env, "%d,%d,%d", &key_code, &key_start, &key_end);
    const char *pad_env = getenv("VMRP_PAD");
    if (pad_env) {
        const char *p = pad_env;
        while (*p && pad_count < (int)(sizeof(pads) / sizeof(pads[0]))) {
            int id, a, b;
            if (sscanf(p, "%d,%d,%d", &id, &a, &b) == 3)
                pads[pad_count++] = (PadWindow){id, a, b};
            const char *semi = strchr(p, ';');
            if (!semi) break;
            p = semi + 1;
        }
    }
    const char *keys_env = getenv("VMRP_KEYS");
    if (keys_env) {
        const char *p = keys_env;
        while (*p && key_count < (int)(sizeof(keys) / sizeof(keys[0]))) {
            int c, a, b;
            if (sscanf(p, "%d,%d,%d", &c, &a, &b) == 3)
                keys[key_count++] = (KeyWindow){c, a, b};
            const char *semi = strchr(p, ';');
            if (!semi) break;
            p = semi + 1;
        }
    }

    void *handle = dlopen(core_path, RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        fprintf(stderr, "dlopen: %s\n", dlerror());
        return 1;
    }

#define SYM(name) *(void **)(&name) = dlsym(handle, "retro_" #name); \
    if (!name) { fprintf(stderr, "missing symbol retro_%s\n", #name); return 1; }
    void (*set_environment)(retro_environment_t);
    void (*set_video_refresh)(retro_video_refresh_t);
    void (*set_audio_sample)(retro_audio_sample_t);
    void (*set_audio_sample_batch)(retro_audio_sample_batch_t);
    void (*set_input_poll)(retro_input_poll_t);
    void (*set_input_state)(retro_input_state_t);
    unsigned (*api_version)(void);
    void (*init)(void);
    void (*deinit)(void);
    void (*get_system_info)(struct retro_system_info *);
    void (*get_system_av_info)(struct retro_system_av_info *);
    bool (*load_game)(const struct retro_game_info *);
    void (*unload_game)(void);
    void (*run)(void);
    SYM(set_environment)
    SYM(set_video_refresh)
    SYM(set_audio_sample)
    SYM(set_audio_sample_batch)
    SYM(set_input_poll)
    SYM(set_input_state)
    SYM(api_version)
    SYM(init)
    SYM(deinit)
    SYM(get_system_info)
    SYM(get_system_av_info)
    SYM(load_game)
    SYM(unload_game)
    SYM(run)
#undef SYM

    fprintf(stderr, "core API version: %u\n", api_version());

    struct retro_system_info sys;
    get_system_info(&sys);
    fprintf(stderr, "core: %s %s, extensions: %s, need_fullpath: %d\n",
            sys.library_name, sys.library_version, sys.valid_extensions, sys.need_fullpath);

    set_environment(environment);
    set_video_refresh(video_refresh);
    set_audio_sample(audio_sample);
    set_audio_sample_batch(audio_batch);
    set_input_poll(input_poll);
    set_input_state(input_state);

    init();

    struct retro_system_av_info av;
    get_system_av_info(&av);
    fprintf(stderr, "av: %ux%u fps %.3f audio %.1f Hz\n",
            av.geometry.base_width, av.geometry.base_height,
            av.timing.fps, av.timing.sample_rate);

    bool no_game = getenv("HARNESS_NO_GAME") != NULL;
    void *gdata = NULL;
    struct retro_game_info info;
    memset(&info, 0, sizeof(info));

    if (!no_game) {
        FILE *gf = fopen(game_path, "rb");
        if (!gf) {
            fprintf(stderr, "cannot open game %s\n", game_path);
            return 1;
        }
        fseek(gf, 0, SEEK_END);
        long glen = ftell(gf);
        fseek(gf, 0, SEEK_SET);
        gdata = malloc(glen);
        if (fread(gdata, 1, glen, gf) != (size_t)glen) {
            fprintf(stderr, "cannot read game\n");
            return 1;
        }
        fclose(gf);

        info.path = game_path;
        info.data = gdata;
        info.size = (size_t)glen;
    }

    if (!load_game(no_game ? NULL : &info)) {
        fprintf(stderr, "retro_load_game failed\n");
        return 1;
    }

    const char *testwav = getenv("VMRP_TESTWAV");
    if (testwav && *testwav) {
        typedef int32_t (*play_fn)(int32_t, const void *, uint32_t, int32_t);
        play_fn play_sound = (play_fn)dlsym(handle, "vmrp_audio_play");
        FILE *wf = fopen(testwav, "rb");
        if (!play_sound) {
            fprintf(stderr, "VMRP_TESTWAV: no vmrp_audio_play symbol\n");
        } else if (!wf) {
            fprintf(stderr, "VMRP_TESTWAV: cannot open %s\n", testwav);
        } else {
            fseek(wf, 0, SEEK_END);
            long wlen = ftell(wf);
            fseek(wf, 0, SEEK_SET);
            void *wdata = malloc(wlen);
            if (wdata && fread(wdata, 1, wlen, wf) == (size_t)wlen) {
                int32_t rc = play_sound(1 /* VMRP_AUDIO_WAV */, wdata, (uint32_t)wlen, 1);
                fprintf(stderr, "VMRP_TESTWAV: play returned %d (%ld bytes)\n", (int)rc, wlen);
            }
            free(wdata);
            fclose(wf);
        }
    }

    get_system_av_info(&av);
    fprintf(stderr, "av after load: %ux%u fps %.3f\n",
            av.geometry.base_width, av.geometry.base_height, av.timing.fps);

    for (int i = 0; i < frames; ++i)
        run();

    write_ppm(ppm_path);

    fprintf(stderr, "frames=%u audio_frames=%llu peak=%lld hash_changes=%u hash=%016llx\n",
            frame_count, (unsigned long long)audio_samples, (long long)audio_peak,
            hash_changes, (unsigned long long)frame_hash);

    if (audio_out) {
        fclose(audio_out);
        audio_out = NULL;
    }
    unload_game();
    deinit();
    free(last_frame);
    free(gdata);
    dlclose(handle);
    return 0;
}
