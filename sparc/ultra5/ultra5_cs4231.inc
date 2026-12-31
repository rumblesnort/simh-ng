/* ultra5_cs4231.inc: Crystal Semiconductor CS4231A (SUNW,CS4231 / audiocs) + EBus2 DMA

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
     [CS4231A] Crystal Semiconductor CS4231A Parallel Interface Multimedia Audio Codec Data Sheet
     [PCIO]    STP2003QFP PCI Input Output Controller (PCIO) User's Manual (Part No. 802-7837-01)
     [G711]    ITU-T Recommendation G.711 (u-law / A-law companding)
*/

#ifdef USE_SIM_VIDEO
#include <SDL2/SDL.h>
#endif

/* [PCIO] EBus2 DMA DCSR (offset +0x00) bits */
#define EBDMA_DCSR_INT_PEND     0x00000001u
#define EBDMA_DCSR_ERR_PEND     0x00000002u
#define EBDMA_DCSR_DRAINING     0x00000004u
#define EBDMA_DCSR_INT_EN       0x00000010u
#define EBDMA_DCSR_RESET        0x00000080u
#define EBDMA_DCSR_WRITE        0x00000100u
#define EBDMA_DCSR_EN_DMA       0x00000200u
#define EBDMA_DCSR_CYC_PEND     0x00000400u
#define EBDMA_DCSR_DIAG_RD_DONE 0x00000800u
#define EBDMA_DCSR_DIAG_WR_DONE 0x00001000u
#define EBDMA_DCSR_EN_CNT       0x00002000u
#define EBDMA_DCSR_TC           0x00004000u
#define EBDMA_DCSR_NEXT_EN      0x00010000u
#define EBDMA_DCSR_A_LOADED     0x00020000u
#define EBDMA_DCSR_NA_LOADED    0x00040000u
#define EBDMA_DCSR_EN_NEXT      0x01000000u

/* EBus2 DMA channel indices (8 KB stride at 0x700000, 0x702000, 0x704000, 0x706000) */
#define EBDMA_CH_AUDIO_PLAY     1u
#define EBDMA_CH_AUDIO_REC      2u

/* [CS4231A] Indirect register indices */
#define CS_I_LINPUT             0u
#define CS_I_RINPUT             1u
#define CS_I_LOUT               6u
#define CS_I_ROUT               7u
#define CS_I_FS_FORMAT          8u
#define CS_I_INTERFACE          9u
#define CS_I_PIN_CTRL           10u
#define CS_I_ERR_INIT           11u
#define CS_I_MODE_ID            12u
#define CS_I_PLAY_UBASE         14u
#define CS_I_PLAY_LBASE         15u
#define CS_I_ALT_FEAT_STAT      24u
#define CS_I_VERSION_ID         25u

/* [CS4231A] Direct register bits */
#define CS_IAR_INDEX_MASK       0x1Fu
#define CS_IAR_TRD              0x20u
#define CS_IAR_MCE              0x40u
#define CS_CSR_INT              0x01u
#define CS_CSR_PRDY             0x02u
#define CS_CSR_CRDY             0x20u
#define CS_IFACE_PEN            0x01u
#define CS_IFACE_CEN            0x02u
#define CS_PIN_IEN              0x02u
#define CS_AFS_PI               0x10u
#define CS_AFS_CI               0x20u

#define CS_HOST_RATE            44100u
#define CS_MAX_QUEUE_BYTES      (CS_HOST_RATE * 4u / 4u) /* ~250 ms cap */
#define CS_CHUNK_BYTES          4096u
#define CS_IDLE_PAUSE_MS        2000u

static struct {
    uint8  iar;
    uint8  csr;
    uint8  iregs[32];
    uint32 auxio2;
    int    trace;
#ifdef USE_SIM_VIDEO
    SDL_AudioDeviceID dev_id;
    t_bool sdl_tried;
    t_bool sdl_ok;
    t_bool paused;
    t_bool idle_timer_armed;
    uint32 idle_since_ms;
#endif
} cs4231;

t_bool ultra5_cs4231_is_active(void)
{
    return ((ebus_dma[EBDMA_CH_AUDIO_PLAY].dcsr & EBDMA_DCSR_EN_DMA) &&
            (cs4231.iregs[CS_I_INTERFACE] & CS_IFACE_PEN)) ? TRUE : FALSE;
}

static void cs4231_wake_audio(void)
{
#ifdef USE_SIM_VIDEO
    cs4231.idle_timer_armed = FALSE;
    if (cs4231.dev_id != 0 && cs4231.paused) {
        SDL_PauseAudioDevice(cs4231.dev_id, 0);
        cs4231.paused = FALSE;
        if (ultra5_sleep_trace_enabled())
            fprintf(stderr, "[SLEEP] AUD paused -> active (unpause)\n");
    }
#endif
}

static void cs4231_check_idle_pause(void)
{
#ifdef USE_SIM_VIDEO
    if (!ultra5_periph_sleep_enabled() || cs4231.dev_id == 0 || cs4231.paused)
        return;
    if (ultra5_cs4231_is_active() || SDL_GetQueuedAudioSize(cs4231.dev_id) != 0u) {
        cs4231.idle_timer_armed = FALSE;
        return;
    }
    if (!cs4231.idle_timer_armed) {
        cs4231.idle_since_ms = sim_os_msec();
        cs4231.idle_timer_armed = TRUE;
        return;
    }
    if ((uint32)(sim_os_msec() - cs4231.idle_since_ms) >= CS_IDLE_PAUSE_MS) {
        SDL_PauseAudioDevice(cs4231.dev_id, 1);
        cs4231.paused = TRUE;
        if (ultra5_sleep_trace_enabled())
            fprintf(stderr, "[SLEEP] AUD active -> paused (idle >= %ums)\n", CS_IDLE_PAUSE_MS);
    }
#endif
}

static int cs4231_trace_enabled(void)
{
    if (cs4231.trace == 0) {
        const char *e = getenv("SPARC_AUDIO_TRACE");
        cs4231.trace = (e && e[0] && e[0] != '0') ? 1 : -1;
    }
    return cs4231.trace > 0;
}

/* Exact crystal divider table per [CS4231A] Table 5 (FS[3:0]):
 *   FS[0] = 0 -> XTAL1 (24.576 MHz), FS[0] = 1 -> XTAL2 (16.9344 MHz). */
static const uint16 cs4231_rates[8] = {
    8000u, 16000u, 27428u, 32000u, 0u, 0u, 48000u, 9600u
};
static const uint16 cs4231_rates_xtal2[8] = {
    5512u, 11025u, 18900u, 22050u, 37800u, 44100u, 33075u, 6615u
};
static uint32 cs4231_sample_rate(void)
{
    uint8 fs = cs4231.iregs[CS_I_FS_FORMAT];
    uint32 sel = (fs >> 1) & 7u;
    uint32 rate = (fs & 0x01u) ? cs4231_rates_xtal2[sel] : cs4231_rates[sel];
    return rate ? rate : 8000u;
}

/* [G711] Decode 8-bit u-law sample to signed 16-bit PCM */
static int16 cs4231_ulaw_to_s16(uint8 u)
{
    int16 t;
    u = (uint8)(~u);
    t = (int16)((((int32)(u & 0x0Fu)) << 3) + 0x84);
    t = (int16)(t << ((u & 0x70u) >> 4));
    return (u & 0x80u) ? (int16)(0x84 - t) : (int16)(t - 0x84);
}

/* [G711] Decode 8-bit A-law sample to signed 16-bit PCM */
static int16 cs4231_alaw_to_s16(uint8 a)
{
    int16 t, seg;
    a ^= 0x55u;
    t = (int16)((a & 0x0Fu) << 4);
    seg = (int16)((a & 0x70u) >> 4);
    if (seg == 0) t = (int16)(t + 8);
    else if (seg == 1) t = (int16)(t + 0x108);
    else t = (int16)((t + 0x108) << (seg - 1));
    return (a & 0x80u) ? t : (int16)(-t);
}

static void cs4231_update_irq(void)
{
    t_bool play_irq = FALSE;
    t_bool rec_irq = FALSE;
    if ((ebus_dma[EBDMA_CH_AUDIO_PLAY].dcsr & EBDMA_DCSR_INT_PEND) &&
        (ebus_dma[EBDMA_CH_AUDIO_PLAY].dcsr & EBDMA_DCSR_INT_EN))
        play_irq = TRUE;
    if ((cs4231.csr & CS_CSR_INT) && (cs4231.iregs[CS_I_PIN_CTRL] & CS_PIN_IEN)) {
        if (cs4231.iregs[CS_I_ALT_FEAT_STAT] & CS_AFS_PI)
            play_irq = TRUE;
        if (cs4231.iregs[CS_I_ALT_FEAT_STAT] & CS_AFS_CI)
            rec_irq = TRUE;
    }
    if ((ebus_dma[EBDMA_CH_AUDIO_REC].dcsr & EBDMA_DCSR_INT_PEND) &&
        (ebus_dma[EBDMA_CH_AUDIO_REC].dcsr & EBDMA_DCSR_INT_EN))
        rec_irq = TRUE;
    ultra5_set_irq(U5_INO_CS4231_PLAY, play_irq);
    ultra5_set_irq(U5_INO_CS4231_REC, rec_irq);
}

static void cs4231_close_audio(void)
{
#ifdef USE_SIM_VIDEO
    if (cs4231.dev_id != 0) {
        SDL_CloseAudioDevice(cs4231.dev_id);
        cs4231.dev_id = 0;
    }
    cs4231.sdl_tried = FALSE;
    cs4231.sdl_ok = FALSE;
    cs4231.paused = FALSE;
    cs4231.idle_timer_armed = FALSE;
    cs4231.idle_since_ms = 0u;
#endif
}

static t_bool cs4231_ensure_audio(void)
{
#ifdef USE_SIM_VIDEO
    SDL_AudioSpec want, have;
    if (!ultra5_m64_window_open())
        return FALSE;
    if (cs4231.sdl_ok && cs4231.dev_id != 0)
        return TRUE;
    if (cs4231.sdl_tried)
        return FALSE;
    cs4231.sdl_tried = TRUE;
    if (!(SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO)) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0)
            return FALSE;
    }
    memset(&want, 0, sizeof(want));
    want.freq = (int)CS_HOST_RATE;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    cs4231.dev_id = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (cs4231.dev_id == 0)
        return FALSE;
    SDL_PauseAudioDevice(cs4231.dev_id, 0);
    cs4231.paused = FALSE;
    cs4231.idle_timer_armed = FALSE;
    cs4231.sdl_ok = TRUE;
    return TRUE;
#else
    return FALSE;
#endif
}

static void cs4231_reset(void)
{
    cs4231_close_audio();
    memset(&cs4231.iregs, 0, sizeof(cs4231.iregs));
    cs4231.iar = 0u;
    cs4231.csr = (uint8)(CS_CSR_PRDY | CS_CSR_CRDY);
    cs4231.iregs[CS_I_LOUT] = 0x80u;      /* muted */
    cs4231.iregs[CS_I_ROUT] = 0x80u;      /* muted */
    cs4231.iregs[CS_I_MODE_ID] = 0x8Au;   /* MODE2 | CS4231A ID */
    cs4231.iregs[CS_I_VERSION_ID] = 0xA0u;
    cs4231.auxio2 = 0u;
    cs4231_update_irq();
}

static uint8 cs4231_read(uint32 off)
{
    uint8 v = 0u;
    /* Sun Ultra 5 EBus2 maps SUNW,CS4231 with a 4-byte register stride (0x00/0x04/0x08/0x0C). */
    switch ((off >> 2) & 3u) {
    case 0u: v = cs4231.iar; break;
    case 1u: v = cs4231.iregs[cs4231.iar & CS_IAR_INDEX_MASK]; break;
    case 2u: v = cs4231.csr; break;
    case 3u: v = 0u; break; /* PIO data */
    default: v = 0u; break;
    }
    if (cs4231_trace_enabled())
        fprintf(stderr, "[AUD] rd off=0x%x (iar=0x%02x) -> 0x%02x\n", off, cs4231.iar, v);
    return v;
}

static void cs4231_write(uint32 off, uint8 val)
{
    uint32 idx;
    if (cs4231_trace_enabled())
        fprintf(stderr, "[AUD] wr off=0x%x (iar=0x%02x) <- 0x%02x\n", off, cs4231.iar, val);
    /* Sun Ultra 5 EBus2 maps SUNW,CS4231 with a 4-byte register stride (0x00/0x04/0x08/0x0C). */
    switch ((off >> 2) & 3u) {
    case 0u:
        cs4231.iar = val;
        break;
    case 1u:
        idx = cs4231.iar & CS_IAR_INDEX_MASK;
        if (idx == CS_I_ERR_INIT || idx == CS_I_VERSION_ID)
            break; /* read-only */
        if (idx == CS_I_MODE_ID) {
            cs4231.iregs[idx] = (uint8)((val & 0xC0u) | 0x0Au);
            break;
        }
        if (idx == CS_I_ALT_FEAT_STAT) {
            /* W0C/clear pending PI/CI flags when written 0 */
            cs4231.iregs[idx] &= val;
            if (!(cs4231.iregs[idx] & (CS_AFS_PI | CS_AFS_CI)))
                cs4231.csr &= (uint8)(~CS_CSR_INT);
            cs4231_update_irq();
            break;
        }
        cs4231.iregs[idx] = val;
        if (cs4231_trace_enabled() && (idx == CS_I_FS_FORMAT || idx == CS_I_INTERFACE || idx == CS_I_PIN_CTRL))
            fprintf(stderr, "[AUD] ireg[%u]=0x%02x\n", idx, val);
        if (idx == CS_I_PIN_CTRL)
            cs4231_update_irq();
        if (idx == CS_I_INTERFACE && ultra5_cs4231_is_active()) {
            cs4231_wake_audio();
            ultra5_m64_wake();
        }
        break;
    case 2u:
        /* Any write to CSR clears CS_CSR_INT and PI/CI flags */
        cs4231.csr &= (uint8)(~CS_CSR_INT);
        cs4231.iregs[CS_I_ALT_FEAT_STAT] &= (uint8)(~(CS_AFS_PI | CS_AFS_CI));
        cs4231_update_irq();
        break;
    case 3u:
        break; /* PIO data ignored; DMA path used by audiocs */
    }
}

static void cs4231_queue_pcm(const uint8 *src, uint32 nbytes)
{
#ifdef USE_SIM_VIDEO
    uint8 fs = cs4231.iregs[CS_I_FS_FORMAT];
    uint32 fmt = (fs >> 5) & 7u;
    t_bool stereo = (fs & 0x10u) != 0u;
    uint32 rate = cs4231_sample_rate();
    uint32 bytes_per_sample = (fmt == 3u || fmt == 6u) ? 2u : 1u;
    uint32 frame_bytes = bytes_per_sample * (stereo ? 2u : 1u);
    uint32 nframes, out_frames, i;
    int16 l_gain, r_gain;
    int16 out_buf[2048];
    uint32 out_pos = 0u;

    if (!cs4231_ensure_audio() || frame_bytes == 0u || rate == 0u)
        return;
    cs4231_wake_audio();
    if (SDL_GetQueuedAudioSize(cs4231.dev_id) > CS_MAX_QUEUE_BYTES)
        return;

    /* Simple linear attenuation from CS4231A LOUT/ROUT (bits [5:0], 1.5 dB steps; bit 7 = mute) */
    l_gain = (cs4231.iregs[CS_I_LOUT] & 0x80u) ? 0 : (int16)(256 - ((int32)(cs4231.iregs[CS_I_LOUT] & 0x3Fu) * 4));
    r_gain = (cs4231.iregs[CS_I_ROUT] & 0x80u) ? 0 : (int16)(256 - ((int32)(cs4231.iregs[CS_I_ROUT] & 0x3Fu) * 4));
    if (l_gain < 0) l_gain = 0;
    if (r_gain < 0) r_gain = 0;

    nframes = nbytes / frame_bytes;
    if (nframes == 0u)
        return;
    out_frames = (uint32)(((t_uint64)nframes * CS_HOST_RATE) / rate);
    if (out_frames == 0u)
        return;

    for (i = 0u; i < out_frames; i++) {
        uint32 si = (uint32)(((t_uint64)i * rate) / CS_HOST_RATE);
        const uint8 *p;
        int16 sl = 0, sr = 0;
        if (si >= nframes) si = nframes - 1u;
        p = src + si * frame_bytes;
        switch (fmt) {
        case 0u: /* 8-bit u-law */
            sl = cs4231_ulaw_to_s16(p[0]);
            sr = stereo ? cs4231_ulaw_to_s16(p[1]) : sl;
            break;
        case 2u: /* 8-bit A-law */
            sl = cs4231_alaw_to_s16(p[0]);
            sr = stereo ? cs4231_alaw_to_s16(p[1]) : sl;
            break;
        case 3u: /* 16-bit LE signed PCM */
            sl = (int16)((uint16)p[0] | ((uint16)p[1] << 8));
            sr = stereo ? (int16)((uint16)p[2] | ((uint16)p[3] << 8)) : sl;
            break;
        case 6u: /* 16-bit BE signed PCM */
            sl = (int16)(((uint16)p[0] << 8) | (uint16)p[1]);
            sr = stereo ? (int16)(((uint16)p[2] << 8) | (uint16)p[3]) : sl;
            break;
        case 1u: /* 8-bit unsigned linear PCM */
        default:
            sl = (int16)(((int32)p[0] - 128) << 8);
            sr = stereo ? (int16)(((int32)p[1] - 128) << 8) : sl;
            break;
        }
        out_buf[out_pos++] = (int16)(((int32)sl * l_gain) >> 8);
        out_buf[out_pos++] = (int16)(((int32)sr * r_gain) >> 8);
        if (out_pos >= 2048u) {
            SDL_QueueAudio(cs4231.dev_id, out_buf, out_pos * sizeof(int16));
            out_pos = 0u;
        }
    }
    if (out_pos > 0u)
        SDL_QueueAudio(cs4231.dev_id, out_buf, out_pos * sizeof(int16));
#else
    (void)src;
    (void)nbytes;
#endif
}

/* Called at ~60 Hz from m64_svc() to advance CS4231A EBus2 playback DMA */
void ultra5_cs4231_tick(void)
{
    uint32 ch = EBDMA_CH_AUDIO_PLAY;
    uint32 dcsr = ebus_dma[ch].dcsr;
    uint8 buf[CS_CHUNK_BYTES];
    uint32 chunk;

    if (!ultra5_cs4231_is_active()) {
        cs4231_check_idle_pause();
        return;
    }
    if (!(dcsr & EBDMA_DCSR_A_LOADED) || ebus_dma[ch].dbcr == 0u) {
        if (dcsr & EBDMA_DCSR_NA_LOADED) {
            ebus_dma[ch].dacr = ebus_dma[ch].next_dacr;
            ebus_dma[ch].dbcr = ebus_dma[ch].next_dbcr;
            ebus_dma[ch].dcsr = (dcsr & ~EBDMA_DCSR_NA_LOADED) | EBDMA_DCSR_A_LOADED;
        }
        return;
    }
    chunk = ebus_dma[ch].dbcr;
    if (chunk > CS_CHUNK_BYTES)
        chunk = CS_CHUNK_BYTES;
    if (ultra5_dma_copy_from_guest(ebus_dma[ch].dacr, buf, chunk)) {
        if (cs4231_trace_enabled())
            fprintf(stderr, "[AUD] tick dacr=0x%08x dbcr=%u chunk=%u dcsr=0x%08x\n",
                    ebus_dma[ch].dacr, ebus_dma[ch].dbcr, chunk, dcsr);
        cs4231_queue_pcm(buf, chunk);
    } else if (cs4231_trace_enabled()) {
        fprintf(stderr, "[AUD] tick DMA FAIL dacr=0x%08x chunk=%u\n", ebus_dma[ch].dacr, chunk);
    }
    ebus_dma[ch].dacr += chunk;
    ebus_dma[ch].dbcr -= chunk;
    if (ebus_dma[ch].dbcr == 0u) {
        dcsr = ebus_dma[ch].dcsr;
        dcsr &= ~EBDMA_DCSR_A_LOADED;
        if (dcsr & EBDMA_DCSR_NA_LOADED) {
            ebus_dma[ch].dacr = ebus_dma[ch].next_dacr;
            ebus_dma[ch].dbcr = ebus_dma[ch].next_dbcr;
            dcsr = (dcsr & ~EBDMA_DCSR_NA_LOADED) | EBDMA_DCSR_A_LOADED;
        }
        dcsr |= (EBDMA_DCSR_TC | EBDMA_DCSR_INT_PEND);
        ebus_dma[ch].dcsr = dcsr;
        cs4231.csr |= CS_CSR_INT;
        cs4231.iregs[CS_I_ALT_FEAT_STAT] |= CS_AFS_PI;
        cs4231_update_irq();
    }
}
