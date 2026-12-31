/* ip22_hal2.h: SGI Indy HAL2 Iris Audio Processor + HPC3 PBUS Audio DMA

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
     [SGI-HAL2]    Silicon Graphics, Inc., Indy HAL2 Audio Architecture
                   (PA 0x1FBD8000..0x1FBD83FF, IAR/IDR indirect registers)
     [SGI-HPC3]    Silicon Graphics, Inc., HPC3 PBUS DMA Channels
                   (PA 0x1FBA0000..0x1FBBFFFF, pbdma_bptr/dptr/ctrl)
     [NETBSD-SGI]  NetBSD 11.1/sgimips (haltworeg.h, haltwo.c) - factual
                   register offsets and bitmasks only; no code copied
     [LINUX-SGI]   Linux (sound/mips/hal2.h, hal2.c) - factual
                   register offsets and bitmasks only; no code copied
*/

#ifndef IP22_HAL2_H
#define IP22_HAL2_H

#include "../mips_sleep.h"

#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
#include <SDL.h>
#endif

#define HAL2_PBUS_CHANS     8u
#define HAL2_TICK_US        10000  /* 10 ms audio service interval (100 Hz) */
#define HAL2_MAX_FRAMES     512u   /* up to 480 frames @ 48kHz per 10ms */

/* HAL2 direct register offsets (0x1FBD8000) */
#define HAL2_REG_ISR        0x0010u
#define HAL2_REG_REV        0x0020u
#define HAL2_REG_IAR        0x0030u
#define HAL2_REG_IDR0       0x0040u
#define HAL2_REG_IDR1       0x0050u
#define HAL2_REG_IDR2       0x0060u
#define HAL2_REG_IDR3       0x0070u

/* HAL2 indirect register addresses */
#define HAL2_IREG_DMA_EN    0x11u
#define HAL2_IREG_DMA_END   0x12u
#define HAL2_IREG_DMA_DRV   0x13u
#define HAL2_IREG_CODECA_1  0x24u
#define HAL2_IREG_CODECA_2  0x25u
#define HAL2_IREG_BRES1_1   0x30u
#define HAL2_IREG_BRES1_2   0x31u
#define HAL2_IREG_BRES2_1   0x32u
#define HAL2_IREG_BRES2_2   0x33u
#define HAL2_IREG_BRES3_1   0x34u
#define HAL2_IREG_BRES3_2   0x35u

/* PBUS DMA control bits */
#define PBDMA_CTRL_ENDIAN   (1u << 1)
#define PBDMA_CTRL_ACTIVE   (1u << 4)
#define PBDMA_CTRL_XIE      (1u << 5)

/* PBUS DMA descriptor flags */
#define PBDMA_DESC_EOX      0x80000000u
#define PBDMA_DESC_XIE      0x40000000u
#define PBDMA_DESC_LEN_MASK 0x00003FFFu

typedef struct {
    uint32 bptr;
    uint32 dptr;
    uint32 ctrl;
    uint32 bpld;
    uint32 cur_len;
    uint32 cur_next;
    uint32 cur_flags;
} HAL2_PBUS_CHAN;

typedef struct {
    uint32 isr;
    uint32 rev;
    uint16 idr[4];
    uint16 ireg[128][4];
    uint32 aesrx[64];
    uint32 syn[64];
    uint32 vol[64];

    HAL2_PBUS_CHAN pbus[HAL2_PBUS_CHANS];
    uint32 pbus_intstat;

    uint32 rate;
    uint32 frames_played;
    uint32 irqs;
    t_bool audio_en;
    FILE  *wav_fp;
    uint32 wav_data_bytes;

#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
    SDL_AudioDeviceID sdl_dev;
    uint32 sdl_rate;
    t_bool sdl_failed;
    t_bool sdl_paused;
    uint32 sdl_idle_since_ms;
#endif
} IP22_HAL2_STATE;

static IP22_HAL2_STATE hal2;

static t_stat hal2_reset(DEVICE *dptr);
static t_stat hal2_svc(UNIT *uptr);
static t_stat hal2_attach(UNIT *uptr, CONST char *cptr);
static t_stat hal2_detach(UNIT *uptr);
static t_stat hal2_set_audio(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat hal2_show_status(FILE *st, UNIT *uptr, int32 val, CONST void *desc);

static UNIT hal2_unit = { UDATA(&hal2_svc, UNIT_ATTABLE | UNIT_IDLE, 0), HAL2_TICK_US };

static REG hal2_reg[] = {
    { DRDATA(FRAMES, hal2.frames_played, 32) },
    { DRDATA(IRQS,   hal2.irqs,          32) },
    { DRDATA(RATE,   hal2.rate,          32) },
    { HRDATA(DMA_EN, hal2.ireg[HAL2_IREG_DMA_EN][0], 16) },
    { HRDATA(ISR,    hal2.isr,           32) },
    { HRDATA(REV,    hal2.rev,           32) },
    { NULL }
};

static MTAB hal2_mod[] = {
    { MTAB_XTD | MTAB_VDV, 1, NULL, "AUDIO",    &hal2_set_audio, NULL, NULL, "Enable SDL2 audio output" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "HEADLESS", &hal2_set_audio, NULL, NULL, "Disable SDL2 audio output" },
    { MTAB_XTD | MTAB_VDV, 0, "HAL2", NULL, NULL, &hal2_show_status, NULL, "Show HAL2 audio status" },
    { 0 }
};

static DEBTAB hal2_deb[] = {
    { "HAL2", 0x01, "HAL2 register accesses" },
    { "DMA",  0x02, "HPC3 PBUS audio DMA transfers" },
    { NULL, 0 }
};

static const char *hal2_description(DEVICE *dptr)
{
    (void)dptr;
    return "SGI Indy HAL2 Iris Audio Processor (16-bit 48kHz Stereo DAC/ADC, HPC3 PBUS DMA, PA 0x1FBD8000, S/N HAL2-A201)";
}

DEVICE hal2_dev = {
    "HAL2", &hal2_unit, hal2_reg, hal2_mod,
    1, 16, 8, 1, 16, 8,
    NULL, NULL, &hal2_reset,
    NULL, &hal2_attach, &hal2_detach,
    NULL, DEV_DEBUG, 0, hal2_deb,
    NULL, NULL, NULL, NULL, NULL, &hal2_description
};

static void hal2_wav_write_hdr(FILE *fp, uint32 rate, uint32 data_bytes)
{
    uint8 hdr[44];
    uint32 riff_sz = 36u + data_bytes;
    uint32 byte_rate = rate * 4u;
    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr + 0,  "RIFF", 4);
    hdr[4]  = (uint8)(riff_sz & 0xFFu);
    hdr[5]  = (uint8)((riff_sz >> 8) & 0xFFu);
    hdr[6]  = (uint8)((riff_sz >> 16) & 0xFFu);
    hdr[7]  = (uint8)((riff_sz >> 24) & 0xFFu);
    memcpy(hdr + 8,  "WAVEfmt ", 8);
    hdr[16] = 16u; /* PCM fmt chunk size */
    hdr[20] = 1u;  /* PCM */
    hdr[22] = 2u;  /* stereo */
    hdr[24] = (uint8)(rate & 0xFFu);
    hdr[25] = (uint8)((rate >> 8) & 0xFFu);
    hdr[26] = (uint8)((rate >> 16) & 0xFFu);
    hdr[27] = (uint8)((rate >> 24) & 0xFFu);
    hdr[28] = (uint8)(byte_rate & 0xFFu);
    hdr[29] = (uint8)((byte_rate >> 8) & 0xFFu);
    hdr[30] = (uint8)((byte_rate >> 16) & 0xFFu);
    hdr[31] = (uint8)((byte_rate >> 24) & 0xFFu);
    hdr[32] = 4u;  /* block align */
    hdr[34] = 16u; /* bits per sample */
    memcpy(hdr + 36, "data", 4);
    hdr[40] = (uint8)(data_bytes & 0xFFu);
    hdr[41] = (uint8)((data_bytes >> 8) & 0xFFu);
    hdr[42] = (uint8)((data_bytes >> 16) & 0xFFu);
    hdr[43] = (uint8)((data_bytes >> 24) & 0xFFu);
    fseek(fp, 0, SEEK_SET);
    fwrite(hdr, 1, sizeof(hdr), fp);
}

static void hal2_sdl_close(void)
{
#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
    if (hal2.sdl_dev != 0) {
        SDL_CloseAudioDevice(hal2.sdl_dev);
        hal2.sdl_dev = 0;
        hal2.sdl_rate = 0;
        hal2.sdl_paused = FALSE;
        hal2.sdl_idle_since_ms = 0u;
    }
#endif
}

static void hal2_wake_audio(void)
{
#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
    hal2.sdl_idle_since_ms = 0u;
    if (hal2.sdl_dev != 0 && hal2.sdl_paused) {
        SDL_PauseAudioDevice(hal2.sdl_dev, 0);
        hal2.sdl_paused = FALSE;
        mips_sleep_trace("HAL2 paused -> active (unpause)");
    }
#endif
}

t_bool ip22_hal2_is_active(void)
{
    uint32 dma_en = hal2.ireg[HAL2_IREG_DMA_EN][0];
    uint32 dac_ch = hal2.ireg[HAL2_IREG_CODECA_1][0] & 7u;
    if ((dma_en & (1u << dac_ch)) != 0u &&
        (hal2.pbus[dac_ch].ctrl & PBDMA_CTRL_ACTIVE) != 0u)
        return TRUE;
#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
    if (hal2.sdl_dev != 0 && !hal2.sdl_paused)
        return TRUE;
#endif
    return FALSE;
}

static void hal2_sdl_queue(const int16 *pcm, uint32 frames)
{
#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
    uint32 bytes = frames * 4u;
    if (!hal2.audio_en || hal2.sdl_failed || frames == 0u)
        return;
    if (hal2.sdl_dev != 0 && hal2.sdl_rate != hal2.rate)
        hal2_sdl_close();
    if (hal2.sdl_dev == 0) {
        SDL_AudioSpec want, have;
        if (SDL_WasInit(SDL_INIT_AUDIO) == 0) {
            if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
                hal2.sdl_failed = TRUE;
                sim_printf("HAL2: SDL_InitSubSystem(AUDIO) failed: %s\n", SDL_GetError());
                return;
            }
        }
        memset(&want, 0, sizeof(want));
        want.freq = (int)hal2.rate;
        want.format = AUDIO_S16SYS;
        want.channels = 2;
        want.samples = 1024;
        hal2.sdl_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
        if (hal2.sdl_dev == 0) {
            hal2.sdl_failed = TRUE;
            sim_printf("HAL2: SDL_OpenAudioDevice failed: %s\n", SDL_GetError());
            return;
        }
        hal2.sdl_rate = hal2.rate;
        hal2.sdl_paused = FALSE;
        hal2.sdl_idle_since_ms = 0u;
        SDL_PauseAudioDevice(hal2.sdl_dev, 0);
    }
    /* [FB-029] Instant wake (~0.1 ms) before queuing first PCM buffer */
    hal2_wake_audio();
    /* Cap queued audio at ~120 ms to prevent runaway lag */
    if (SDL_GetQueuedAudioSize(hal2.sdl_dev) < (hal2.rate * 4u * 120u) / 1000u)
        SDL_QueueAudio(hal2.sdl_dev, pcm, bytes);
#else
    (void)pcm; (void)frames;
#endif
}

static void hal2_recalc_rate(void)
{
    uint16 c1 = hal2.ireg[HAL2_IREG_CODECA_1][0];
    uint32 bres = (c1 >> 3) & 3u;
    uint32 b1_idx = HAL2_IREG_BRES1_1 + (bres > 0u ? (bres - 1u) * 2u : 0u);
    uint32 b2_idx = b1_idx + 1u;
    uint32 master = (hal2.ireg[b1_idx][0] & 1u) ? 44100u : 48000u;
    uint32 inc = hal2.ireg[b2_idx][0] & 0xFFFFu;
    uint32 mod = (uint32)(int16)hal2.ireg[b2_idx][1];
    uint32 rate = master;
    if (inc > 0u) {
        int32 m = (int32)(int16)hal2.ireg[b2_idx][1];
        uint32 den = inc + (uint32)(m < 0 ? -m : m);
        if (den >= inc && den > 0u)
            rate = (master * inc) / den;
    }
    (void)mod;
    if (rate < 8000u) rate = 8000u;
    if (rate > 48000u) rate = 48000u;
    hal2.rate = rate;
}

static void hal2_pbus_load_desc(uint32 ch)
{
    HAL2_PBUS_CHAN *c = &hal2.pbus[ch];
    if (c->dptr >= IP22_RAM_BASE && c->dptr + 12u <= IP22_RAM_BASE + ip22_ram_size) {
        uint32 off = c->dptr - (uint32)IP22_RAM_BASE;
        uint32 pbuf = ram_be_load32(off + 0u);
        uint32 cntinfo = ram_be_load32(off + 4u);
        uint32 pnext = ram_be_load32(off + 8u);
        c->bptr = pbuf;
        c->cur_flags = cntinfo;
        c->cur_len = cntinfo & PBDMA_DESC_LEN_MASK;
        c->cur_next = pnext;
        sim_debug(0x02, &hal2_dev, "PBUS[%u] desc @0x%08X: buf=0x%08X len=%u flags=0x%08X next=0x%08X\n",
                  ch, c->dptr, pbuf, c->cur_len, cntinfo, pnext);
    } else {
        c->cur_len = 0u;
        c->ctrl &= ~PBDMA_CTRL_ACTIVE;
    }
}

static t_stat hal2_svc(UNIT *uptr)
{
    uint32 dma_en = hal2.ireg[HAL2_IREG_DMA_EN][0];
    uint32 dac_ch = hal2.ireg[HAL2_IREG_CODECA_1][0] & 7u;
    HAL2_PBUS_CHAN *c = &hal2.pbus[dac_ch];
    t_bool active = ((dma_en & (1u << dac_ch)) != 0u &&
                     (c->ctrl & PBDMA_CTRL_ACTIVE) != 0u);

    if (!active) {
        if (mips_periph_sleep_enabled()) {
#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
            if (hal2.sdl_dev != 0 && !hal2.sdl_paused) {
                if (SDL_GetQueuedAudioSize(hal2.sdl_dev) == 0u) {
                    uint32 now_ms = sim_os_msec();
                    if (hal2.sdl_idle_since_ms == 0u)
                        hal2.sdl_idle_since_ms = now_ms;
                    if (now_ms - hal2.sdl_idle_since_ms >= MIPS_SLEEP_AUDIO_IDLE_MS) {
                        SDL_PauseAudioDevice(hal2.sdl_dev, 1);
                        hal2.sdl_paused = TRUE;
                        mips_sleep_trace("HAL2 active -> paused (2000ms idle)");
                        return SCPE_OK; /* Disarm until DMA starts */
                    }
                } else {
                    hal2.sdl_idle_since_ms = 0u;
                }
                sim_activate_after(uptr, HAL2_TICK_US);
                return SCPE_OK;
            }
#endif
            return SCPE_OK; /* [FB-029] Disarm when DMA inactive */
        }
        sim_activate_after(uptr, HAL2_TICK_US);
        return SCPE_OK;
    }

    sim_activate_after(uptr, HAL2_TICK_US);

    {
        uint32 need_frames = (hal2.rate * (uint32)HAL2_TICK_US) / 1000000u;
        int16 pcm[HAL2_MAX_FRAMES * 2u];
        uint32 f = 0u;
        if (need_frames == 0u) need_frames = 1u;
        if (need_frames > HAL2_MAX_FRAMES) need_frames = HAL2_MAX_FRAMES;

        while (f < need_frames && (c->ctrl & PBDMA_CTRL_ACTIVE) != 0u) {
            if (c->cur_len < 8u) {
                if (c->cur_flags & PBDMA_DESC_XIE) {
                    hal2.pbus_intstat |= (1u << dac_ch);
                    hal2.irqs++;
                    ip22_int_set_local1(INT2_L1_HPC3);
                }
                if (c->cur_flags & PBDMA_DESC_EOX) {
                    c->ctrl &= ~PBDMA_CTRL_ACTIVE;
                    break;
                }
                c->dptr = c->cur_next;
                hal2_pbus_load_desc(dac_ch);
                if (c->cur_len < 8u)
                    break;
            }
            if (c->bptr >= IP22_RAM_BASE && c->bptr + 8u <= IP22_RAM_BASE + ip22_ram_size) {
                uint32 w0 = ram_be_load32(c->bptr - (uint32)IP22_RAM_BASE);
                uint32 w1 = ram_be_load32(c->bptr - (uint32)IP22_RAM_BASE + 4u);
                pcm[f * 2u + 0u] = (int16)(w0 >> 16);
                pcm[f * 2u + 1u] = (int16)(w1 >> 16);
                c->bptr += 8u;
                c->cur_len -= 8u;
                f++;
            } else {
                c->ctrl &= ~PBDMA_CTRL_ACTIVE;
                break;
            }
        }
        if (f > 0u) {
            hal2.frames_played += f;
            hal2_sdl_queue(pcm, f);
            if (hal2.wav_fp != NULL) {
                fwrite(pcm, 4u, f, hal2.wav_fp);
                hal2.wav_data_bytes += f * 4u;
            }
        }
    }
    return SCPE_OK;
}

uint32 ip22_hal2_read(uint32 off)
{
    uint32 v = 0u;
    if (off >= 0x100u && off < 0x200u)
        v = hal2.aesrx[(off - 0x100u) >> 2];
    else if (off >= 0x200u && off < 0x300u)
        v = hal2.syn[(off - 0x200u) >> 2];
    else if (off >= 0x300u && off < 0x400u)
        v = hal2.vol[(off - 0x300u) >> 2];
    else {
        switch (off & 0xFCu) {
        case HAL2_REG_ISR:  v = hal2.isr & ~0x01u; break; /* TSTATUS = 0 (ready) */
        case HAL2_REG_REV:  v = hal2.rev; break;
        case HAL2_REG_IDR0: v = hal2.idr[0]; break;
        case HAL2_REG_IDR1: v = hal2.idr[1]; break;
        case HAL2_REG_IDR2: v = hal2.idr[2]; break;
        case HAL2_REG_IDR3: v = hal2.idr[3]; break;
        default: break;
        }
    }
    sim_debug(0x01, &hal2_dev, "HAL2 R off=0x%03X -> 0x%08X\n", off, v);
    return v;
}

void ip22_hal2_write(uint32 off, uint32 val)
{
    sim_debug(0x01, &hal2_dev, "HAL2 W off=0x%03X <- 0x%08X\n", off, val);
    if (off >= 0x100u && off < 0x200u) {
        hal2.aesrx[(off - 0x100u) >> 2] = val;
        return;
    }
    if (off >= 0x200u && off < 0x300u) {
        hal2.syn[(off - 0x200u) >> 2] = val;
        return;
    }
    if (off >= 0x300u && off < 0x400u) {
        hal2.vol[(off - 0x300u) >> 2] = val;
        return;
    }
    switch (off & 0xFCu) {
    case HAL2_REG_ISR:
        hal2.isr = val & ~0x01u;
        break;
    case HAL2_REG_IDR0: hal2.idr[0] = (uint16)(val & 0xFFFFu); break;
    case HAL2_REG_IDR1: hal2.idr[1] = (uint16)(val & 0xFFFFu); break;
    case HAL2_REG_IDR2: hal2.idr[2] = (uint16)(val & 0xFFFFu); break;
    case HAL2_REG_IDR3: hal2.idr[3] = (uint16)(val & 0xFFFFu); break;
    case HAL2_REG_IAR:
    {
        uint32 idx = val & 0x7Fu;
        if (val & 0x80u) {
            hal2.idr[0] = hal2.ireg[idx][0];
            hal2.idr[1] = hal2.ireg[idx][1];
            hal2.idr[2] = hal2.ireg[idx][2];
            hal2.idr[3] = hal2.ireg[idx][3];
        } else {
            hal2.ireg[idx][0] = hal2.idr[0];
            hal2.ireg[idx][1] = hal2.idr[1];
            hal2.ireg[idx][2] = hal2.idr[2];
            hal2.ireg[idx][3] = hal2.idr[3];
            if (idx == HAL2_IREG_CODECA_1 || (idx >= HAL2_IREG_BRES1_1 && idx <= HAL2_IREG_BRES3_2))
                hal2_recalc_rate();
            if (idx == HAL2_IREG_DMA_EN && hal2.ireg[idx][0] != 0u) {
                hal2_wake_audio();
                if (!sim_is_active(&hal2_unit))
                    sim_activate_after(&hal2_unit, HAL2_TICK_US);
            }
        }
        break;
    }
    default: break;
    }
}

uint32 ip22_pbus_dma_read(uint32 off)
{
    uint32 ch = (off >> 13) & 7u;
    uint32 reg = off & 0x1FFCu;
    HAL2_PBUS_CHAN *c = &hal2.pbus[ch];
    switch (reg) {
    case 0x0000u: return c->bptr;
    case 0x0004u: return c->dptr;
    case 0x1000u:
    {
        uint32 v = c->ctrl | ((hal2.pbus_intstat & (1u << ch)) ? 1u : 0u);
        hal2.pbus_intstat &= ~(1u << ch);
        if (hal2.pbus_intstat == 0u)
            ip22_int_clr_local1(INT2_L1_HPC3);
        return v;
    }
    case 0x1004u: return c->bpld;
    default:      return 0u;
    }
}

void ip22_pbus_dma_write(uint32 off, uint32 val)
{
    uint32 ch = (off >> 13) & 7u;
    uint32 reg = off & 0x1FFCu;
    HAL2_PBUS_CHAN *c = &hal2.pbus[ch];
    sim_debug(0x02, &hal2_dev, "PBUS[%u] W reg=0x%04X <- 0x%08X\n", ch, reg, val);
    switch (reg) {
    case 0x0000u: c->bptr = val; break;
    case 0x0004u: c->dptr = val; break;
    case 0x1000u:
        c->ctrl = val;
        if (val & PBDMA_CTRL_ACTIVE) {
            hal2_pbus_load_desc(ch);
            hal2_wake_audio();
            if (!sim_is_active(&hal2_unit))
                sim_activate_after(&hal2_unit, HAL2_TICK_US);
        }
        break;
    case 0x1004u: c->bpld = val; break;
    default: break;
    }
}

static t_stat hal2_reset(DEVICE *dptr)
{
    (void)dptr;
    hal2_sdl_close();
    memset(&hal2.pbus, 0, sizeof(hal2.pbus));
    memset(hal2.ireg, 0, sizeof(hal2.ireg));
    hal2.isr = 0u;
    hal2.rev = 0x4011u; /* Indy HAL2 A2 */
    hal2.rate = 48000u;
    hal2.pbus_intstat = 0u;
    hal2.frames_played = 0u;
    hal2.irqs = 0u;
#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
    hal2.sdl_failed = FALSE;
    {
        static t_bool hal2_audio_defaulted = FALSE;
        if (!hal2_audio_defaulted) {
            hal2.audio_en = TRUE;
            hal2_audio_defaulted = TRUE;
        }
    }
#endif
    if (mips_periph_sleep_enabled())
        sim_cancel(&hal2_unit);
    else
        sim_activate_after(&hal2_unit, HAL2_TICK_US);
    return SCPE_OK;
}

static t_stat hal2_attach(UNIT *uptr, CONST char *cptr)
{
    FILE *fp;
    if (cptr == NULL || *cptr == '\0')
        return SCPE_ARG;
    hal2_detach(uptr);
    fp = fopen(cptr, "wb");
    if (fp == NULL)
        return SCPE_OPENERR;
    hal2.wav_data_bytes = 0u;
    hal2_wav_write_hdr(fp, hal2.rate ? hal2.rate : 48000u, 0u);
    hal2.wav_fp = fp;
    uptr->filename = strdup(cptr);
    uptr->flags |= UNIT_ATT;
    return SCPE_OK;
}

static t_stat hal2_detach(UNIT *uptr)
{
    if (!(uptr->flags & UNIT_ATT))
        return SCPE_OK;
    if (hal2.wav_fp != NULL) {
        hal2_wav_write_hdr(hal2.wav_fp, hal2.rate ? hal2.rate : 48000u, hal2.wav_data_bytes);
        fclose(hal2.wav_fp);
        hal2.wav_fp = NULL;
    }
    free(uptr->filename);
    uptr->filename = NULL;
    uptr->flags &= ~UNIT_ATT;
    return SCPE_OK;
}

static t_stat hal2_set_audio(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    hal2.audio_en = (val != 0);
    if (!hal2.audio_en)
        hal2_sdl_close();
    return SCPE_OK;
}

static t_stat hal2_show_status(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "%s (%u Hz, %u frames, %u IRQs)",
            hal2.audio_en ? "SDL2 AUDIO" : "HEADLESS",
            hal2.rate, hal2.frames_played, hal2.irqs);
    return SCPE_OK;
}

#endif /* IP22_HAL2_H */
