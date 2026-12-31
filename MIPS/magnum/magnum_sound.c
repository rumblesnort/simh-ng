/* magnum_sound.c: MIPS Magnum R4000 (Jazz) Sound Controller & SDL2 Audio

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Redistribution and use in source and binary forms, with or without
   modification, are permitted provided that the following conditions are met:

   1. Redistributions of source code must retain the above copyright notice,
      this list of conditions and the following disclaimer.
   2. Redistributions in binary form must reproduce the above copyright notice,
      this list of conditions and the following disclaimer in the documentation
      and/or other materials provided with the distribution.
   3. Neither the name of the copyright holder nor the names of its
      contributors may be used to endorse or promote products derived from
      this software without specific prior written permission.

   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
   AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
   IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
   ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
   LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
   CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
   SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
   INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
   CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
   ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
   POSSIBILITY OF SUCH DAMAGE.

   Clean-Room Sources Cited:
     [R4030]      MIPS R4030 / RC4030 System Controller (Jazz) Architecture
     [NETBSD-ARC] NetBSD/arc (sys/arch/arc/jazz/) - factual address/IRQ map
                  (PA 0x8000C000, size 16 bytes, IRQ bit 2 / Vector 19, DMA ch 2)
*/

#include "magnum_defs.h"
#include "../mips_sleep.h"
#include <stdlib.h>
#include <string.h>
#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
#include <SDL.h>
#endif

#define MAGNUM_SND_REGS         16u
#define MAGNUM_SND_TICK_US      10000u  /* 10 ms wall-clock DMA poll */
#define MAGNUM_SND_DEFAULT_RATE 22050u
#define MAGNUM_SND_BUF_MAX      4096u

#define SND_DBG_REG             0x01u
#define SND_DBG_DMA             0x02u
#define SND_DBG_IRQ             0x04u

typedef struct {
    uint8  regs[MAGNUM_SND_REGS];
    uint32 rate;
    uint32 dma_frames;
    t_bool audio_en;
    t_bool playing;
#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
    SDL_AudioDeviceID sdl_dev;
    t_bool sdl_failed;
    t_bool sdl_paused;
    uint32 sdl_idle_since_ms;
#endif
} MAGNUM_SOUND_STATE;

static MAGNUM_SOUND_STATE snd_state;

static t_stat snd_svc(UNIT *uptr);
static t_stat snd_reset(DEVICE *dptr);
static t_stat snd_set_audio(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat snd_show_state(FILE *st, UNIT *uptr, int32 val, CONST void *desc);

static UNIT snd_unit = { UDATA(&snd_svc, UNIT_IDLE, 0), MAGNUM_SND_TICK_US };

static MTAB snd_mod[] = {
    { MTAB_XTD|MTAB_VDV, 1, NULL, "AUDIO",    &snd_set_audio, NULL, NULL, "Enable SDL2 audio output" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "HEADLESS", &snd_set_audio, NULL, NULL, "Disable SDL2 audio output" },
    { MTAB_XTD|MTAB_VDV, 0, "STATE", NULL, NULL, &snd_show_state, NULL, "Show Jazz sound state" },
    { 0 }
};

static DEBTAB snd_debug[] = {
    { "REG", SND_DBG_REG, "Sound register reads/writes" },
    { "DMA", SND_DBG_DMA, "R4030 audio DMA transfers" },
    { "IRQ", SND_DBG_IRQ, "Audio interrupt assertions" },
    { 0 }
};

static const char *snd_description(DEVICE *dptr)
{
    (void)dptr;
    return "Magnum R4000 Jazz Audio Controller (PA 0x8000C000, IRQ 2 / Vec 19, DMA ch 2)";
}

DEVICE sound_dev = {
    "SOUND", &snd_unit, NULL, snd_mod,
    1, 16, 4, 1, 16, 8,
    NULL, NULL, &snd_reset,
    NULL, NULL, NULL, NULL, DEV_DEBUG, 0, snd_debug,
    NULL, NULL, NULL, NULL, NULL, &snd_description
};

#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
static void snd_sdl_close(void)
{
    if (snd_state.sdl_dev != 0) {
        SDL_CloseAudioDevice(snd_state.sdl_dev);
        snd_state.sdl_dev = 0;
        snd_state.sdl_paused = FALSE;
        snd_state.sdl_idle_since_ms = 0u;
    }
}

static void snd_wake_audio(void)
{
    snd_state.sdl_idle_since_ms = 0u;
    if (snd_state.sdl_dev != 0 && snd_state.sdl_paused) {
        SDL_PauseAudioDevice(snd_state.sdl_dev, 0);
        snd_state.sdl_paused = FALSE;
        mips_sleep_trace("SOUND paused -> active (unpause)");
    }
}

static void snd_sdl_queue_pcm(const uint8 *pcm, uint32 bytes)
{
    if (!snd_state.audio_en || snd_state.sdl_failed || bytes == 0u)
        return;
    if (snd_state.sdl_dev == 0) {
        SDL_AudioSpec want, have;
        if (SDL_WasInit(SDL_INIT_AUDIO) == 0) {
            if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
                snd_state.sdl_failed = TRUE;
                sim_printf("SOUND: SDL_InitSubSystem(AUDIO) failed: %s\n", SDL_GetError());
                return;
            }
        }
        memset(&want, 0, sizeof(want));
        want.freq = (int)snd_state.rate;
        want.format = AUDIO_S16SYS;
        want.channels = 2;
        want.samples = 1024;
        snd_state.sdl_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
        if (snd_state.sdl_dev == 0) {
            snd_state.sdl_failed = TRUE;
            sim_printf("SOUND: SDL_OpenAudioDevice failed: %s\n", SDL_GetError());
            return;
        }
        snd_state.sdl_paused = FALSE;
        snd_state.sdl_idle_since_ms = 0u;
        SDL_PauseAudioDevice(snd_state.sdl_dev, 0);
    }
    /* [FB-029] Instant wake (~0.1 ms) before queuing PCM */
    snd_wake_audio();
    /* Cap queued audio at ~150 ms to avoid runaway latency */
    if (SDL_GetQueuedAudioSize(snd_state.sdl_dev) < (snd_state.rate * 4u * 150u) / 1000u)
        SDL_QueueAudio(snd_state.sdl_dev, pcm, bytes);
}
#else
static void snd_sdl_close(void) {}
static void snd_wake_audio(void) {}
static void snd_sdl_queue_pcm(const uint8 *pcm, uint32 bytes) { (void)pcm; (void)bytes; }
#endif

t_bool magnum_sound_is_active(void)
{
    if (snd_state.playing)
        return TRUE;
#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
    if (snd_state.sdl_dev != 0 && !snd_state.sdl_paused)
        return TRUE;
#endif
    return FALSE;
}

void magnum_sound_kick_dma(void)
{
    snd_wake_audio();
    if (!sim_is_active(&snd_unit))
        sim_activate_after(&snd_unit, MAGNUM_SND_TICK_US);
}

uint32 magnum_sound_read(uint32 off)
{
    uint32 idx = off & (MAGNUM_SND_REGS - 1u);
    uint8 val = snd_state.regs[idx];
    if (idx == 0x02u || idx == 0x03u) {
        /* Endian/control readback: little-endian Jazz hardware reports 0 [R4030]
         * Verified against Windows NT 4.0 MIPS MIPSSND.SYS which writes 0xF8 to
         * offset 0x2 and expects 0x00 back before continuing init. */
        val = 0x00u;
    }
    sim_debug(SND_DBG_REG, &sound_dev, "SND RD off=0x%X -> 0x%02X\n", idx, val);
    return val;
}

void magnum_sound_write(uint32 off, uint32 val)
{
    uint32 idx = off & (MAGNUM_SND_REGS - 1u);
    uint8 b = (uint8)(val & 0xFFu);
    snd_state.regs[idx] = b;
    sim_debug(SND_DBG_REG, &sound_dev, "SND WR off=0x%X <- 0x%02X\n", idx, b);

    /* Jazz audio control/endian register at offset 0x02 [R4030]:
     *   - NT 4.0 MIPSSND.SYS writes 0xF8 to reset/clear IRQ and expects readback 0x00.
     *   - It then writes 0xFE and stalls 100 us expecting the audio IRQ (Vec 19) to fire
     *     so SoundISR sets its interrupt-verified flag. */
    if (idx == 0x02u) {
        if (b == 0xFEu) {
            sim_debug(SND_DBG_IRQ, &sound_dev, "SND IRQ raised (ctrl 0xFE probe)\n");
            magnum_irq_set(MAGNUM_IRQ_AUDIO);
        } else if (b == 0xF8u || b == 0x00u) {
            snd_state.playing = FALSE;
            magnum_irq_clr(MAGNUM_IRQ_AUDIO);
        } else if ((b & 0x01u) != 0u) {
            snd_state.playing = TRUE;
            magnum_sound_kick_dma();
        } else {
            snd_state.playing = FALSE;
            magnum_irq_clr(MAGNUM_IRQ_AUDIO);
        }
    }
}

static t_stat snd_svc(UNIT *uptr)
{
    t_bool active = (!(sound_dev.flags & DEV_DIS) &&
                     magnum_dma_enabled(R4030_DMA_CH_AUDIO));
    if (active) {
        uint8 buf[MAGNUM_SND_BUF_MAX];
        uint32 want = magnum_dma_count(R4030_DMA_CH_AUDIO);
        if (want > sizeof(buf))
            want = sizeof(buf);
        if (want > 0u) {
            /* On R4030, DMA_ENABLE bit 1 (0x02) indicates a memory-read (playback)
             * transfer: confirmed live with Windows NT 4.0 MIPSSND.SYS playing
             * chimes.wav via sndrec32 (2756-byte chunk on DMA ch 2). */
            if (magnum_dma_is_dev_to_mem(R4030_DMA_CH_AUDIO)) {
                uint32 got = magnum_dma_from_mem(R4030_DMA_CH_AUDIO, buf, want);
                if (got > 0u) {
                    snd_state.dma_frames += got;
                    snd_sdl_queue_pcm(buf, got);
                    sim_debug(SND_DBG_DMA, &sound_dev, "SND DMA OUT %u bytes (rem=%u)\n",
                              got, magnum_dma_count(R4030_DMA_CH_AUDIO));
                }
            } else {
                memset(buf, 0, want);
                uint32 put = magnum_dma_to_mem(R4030_DMA_CH_AUDIO, buf, want);
                sim_debug(SND_DBG_DMA, &sound_dev, "SND DMA IN %u bytes (rem=%u)\n",
                          put, magnum_dma_count(R4030_DMA_CH_AUDIO));
            }
            if (magnum_dma_count(R4030_DMA_CH_AUDIO) == 0u) {
                sim_debug(SND_DBG_IRQ, &sound_dev, "SND IRQ raised (DMA done)\n");
                magnum_irq_set(MAGNUM_IRQ_AUDIO);
            }
        }
        sim_activate_after(uptr, MAGNUM_SND_TICK_US);
        return SCPE_OK;
    }
    if (mips_periph_sleep_enabled()) {
#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
        if (snd_state.sdl_dev != 0 && !snd_state.sdl_paused) {
            if (SDL_GetQueuedAudioSize(snd_state.sdl_dev) == 0u) {
                uint32 now_ms = sim_os_msec();
                if (snd_state.sdl_idle_since_ms == 0u)
                    snd_state.sdl_idle_since_ms = now_ms;
                if (now_ms - snd_state.sdl_idle_since_ms >= MIPS_SLEEP_AUDIO_IDLE_MS) {
                    SDL_PauseAudioDevice(snd_state.sdl_dev, 1);
                    snd_state.sdl_paused = TRUE;
                    mips_sleep_trace("SOUND active -> paused (2000ms idle)");
                    return SCPE_OK; /* Disarm until DMA starts */
                }
            } else {
                snd_state.sdl_idle_since_ms = 0u;
            }
            sim_activate_after(uptr, MAGNUM_SND_TICK_US);
            return SCPE_OK;
        }
#endif
        return SCPE_OK; /* [FB-029] Disarm when DMA inactive */
    }
    sim_activate_after(uptr, MAGNUM_SND_TICK_US);
    return SCPE_OK;
}

static t_stat snd_reset(DEVICE *dptr)
{
    static t_bool snd_defaulted = FALSE;
    (void)dptr;
    snd_sdl_close();
    memset(snd_state.regs, 0, sizeof(snd_state.regs));
    snd_state.rate = MAGNUM_SND_DEFAULT_RATE;
    snd_state.dma_frames = 0u;
    snd_state.playing = FALSE;
    if (!snd_defaulted) {
        snd_state.audio_en = TRUE;
        snd_defaulted = TRUE;
    }
    magnum_irq_clr(MAGNUM_IRQ_AUDIO);
    if (mips_periph_sleep_enabled())
        sim_cancel(&snd_unit);
    else
        sim_activate_after(&snd_unit, MAGNUM_SND_TICK_US);
    return SCPE_OK;
}

static t_stat snd_set_audio(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    snd_state.audio_en = (val != 0);
    if (!snd_state.audio_en)
        snd_sdl_close();
    return SCPE_OK;
}

static t_stat snd_show_state(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "audio=%s rate=%u dma_bytes=%u playing=%u",
            snd_state.audio_en ? "AUDIO" : "HEADLESS",
            snd_state.rate, snd_state.dma_frames, (unsigned)snd_state.playing);
    return SCPE_OK;
}
