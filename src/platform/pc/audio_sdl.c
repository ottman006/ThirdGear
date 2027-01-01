/* PC reference build audio: an SDL3 audio stream on the default output device. Stereo, or with surround (the game's 3D
 * sound mode, #19) as many channels as the default device has (4, 6 or 8; 3, 5 and 7 take the next
 * smaller even layout and SDL converts). port.txt sound_channels = 2 / 4 / 6 / 8 sets it instead. */
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>

#include "audio.h"
#include "rt.h"

static SDL_AudioStream *g_dev;
static int g_ch = 2;
static FILE *g_dump;                    /* tests: NFS3_AUDIO_DUMP=file gets the raw stream as pushed */

/* channels of the default output device, 0 when SDL can't tell */
static int device_channels(void) {
    SDL_AudioSpec spec;
    return SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL) ? spec.channels : 0;
}

int audio_open(uint32_t rate, int surround) {
    SDL_AudioSpec want;
    int dev_ch = 0, ch = 2, cfg;
    if (g_dev) audio_close();
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "512");
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) { rt_log("audio: %s", SDL_GetError()); return 0; }
    if (surround) {
        dev_ch = device_channels();
        cfg = rt_cfg_int("sound_channels", 0);
        ch = cfg >= 2 ? cfg : dev_ch;
        ch = ch >= 8 ? 8 : ch >= 6 ? 6 : ch >= 4 ? 4 : 2;
    }
    want.freq = (int)rate; want.format = SDL_AUDIO_S16; want.channels = ch;
    g_dev = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &want, NULL, NULL);
    if (!g_dev && ch != 2) {            /* no such layout: stereo */
        rt_log("audio: %d channels: %s; stereo instead", ch, SDL_GetError());
        want.channels = ch = 2;
        g_dev = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &want, NULL, NULL);
    }
    if (!g_dev) { rt_log("audio: %s", SDL_GetError()); return 0; }
    g_ch = ch;
    if (!g_dump && getenv("NFS3_AUDIO_DUMP")) g_dump = fopen(getenv("NFS3_AUDIO_DUMP"), "wb");
    if (surround) rt_log("audio: %u Hz, %d channels (the device has %d) on %s", rate, ch, dev_ch, SDL_GetCurrentAudioDriver());
    else rt_log("audio: %u Hz stereo on %s", rate, SDL_GetCurrentAudioDriver());
    SDL_ResumeAudioStreamDevice(g_dev);
    return 1;
}

int audio_channels(void) { return g_ch; }

void audio_close(void) {
    if (g_dev) SDL_DestroyAudioStream(g_dev);      /* closes its device too */
    g_dev = NULL;
}

uint32_t audio_queued(void) {
    int n = g_dev ? SDL_GetAudioStreamQueued(g_dev) : 0;
    return n > 0 ? (uint32_t)n / (2u * (uint32_t)g_ch) : 0;
}

void audio_push(const int16_t *frames_, uint32_t frames) {
    if (g_dev) SDL_PutAudioStreamData(g_dev, frames_, (int)(frames * 2u * (uint32_t)g_ch));
    if (g_dump) fwrite(frames_, 2u * (size_t)g_ch, frames, g_dump);
}
