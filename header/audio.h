#ifndef VMRP_AUDIO_H
#define VMRP_AUDIO_H

#include <stdint.h>

/* Sound types match the MR_SOUND_TYPE enum used by the Mythroad bridge.
 * Keep these values stable: they are also passed to the libretro frontend. */
enum VmrpAudioType {
    VMRP_AUDIO_MIDI = 0,
    VMRP_AUDIO_WAV = 1,
    VMRP_AUDIO_MP3 = 2,
    VMRP_AUDIO_AMR = 3,
    VMRP_AUDIO_PCM = 4
};

/* Implemented by the frontend when VMRP_LIBRETRO is defined. Return
 * MR_SUCCESS on success or MR_FAILED when the format cannot be played. */
int32_t vmrp_audio_play(int32_t type, const void *data, uint32_t data_len, int32_t loop);
int32_t vmrp_audio_stop(int32_t type);

#endif
