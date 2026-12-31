/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_sb16.c: Clean-room Creative Sound Blaster 16 ISA audio adapter
 * (Base 0x220-0x22F, OPL3 stub 0x388-0x38B, IRQ 5, 8-bit DMA 1, 16-bit DMA 5)
 * with SDL2 live audio output and optional RIFF WAV capture via ATTACH SB16.
 *
 * References:
 *   - [SB16-HW] Creative Technology Ltd., "Sound Blaster Series Hardware
 *     Programming Guide" (DSP v4.05 commands, CT1745 Mixer regs 0x00-0x82,
 *     8-bit/16-bit single-cycle & auto-init DMA, IRQ ACK ports 0x22E/0x22F).
 *   - [8237A] Intel 8237A Programmable DMA Controller Datasheet (Ch 1 & Ch 5).
 */

#include "x86_defs.h"
#include "x86_sleep.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
#include <SDL.h>
#define X86_HAS_SDL_AUDIO   1
#else
#define X86_HAS_SDL_AUDIO   0
#endif

#define SB16_OUT_RATE       44100u
#define SB16_READ_FIFO_SZ   64u

static struct {
    const X86_BUS_CB *cb;

    /* DSP reset / command / read FIFO state [SB16-HW] §3, §6 */
    uint8  reset_reg;
    uint8  cmd;
    uint8  cmd_params[4];
    uint32 cmd_need;
    uint32 cmd_got;
    uint8  read_fifo[SB16_READ_FIFO_SZ];
    uint32 rf_head, rf_tail;
    uint8  test_reg;
    t_bool speaker_on;
    uint8  e2_val;
    uint32 e2_cnt;

    /* CT1745 Mixer registers [SB16-HW] §5 */
    uint8  mixer_idx;
    uint8  mixer[256];
    uint8  irq_stat;                /* Mixer 0x82: bit0=8-bit, bit1=16-bit */

    /* OPL3 / AdLib dual-timer detection stub (0x220-0x223, 0x228-0x229, 0x388-0x38B) */
    uint8  opl_idx;
    uint8  opl_regs[256];
    uint8  opl_status;

    /* Active DMA playback state */
    t_bool dma_active;
    t_bool dma_paused;
    t_bool dma_auto;
    t_bool dma_exit_auto;
    t_bool dma_16bit;
    t_bool dma_stereo;
    t_bool dma_signed;
    t_bool dma_input;
    t_bool silence_active;
    uint32 sample_rate;
    uint32 block_samples;           /* Samples per block (L and R count separately) */
    uint32 dma_rem;                 /* Remaining samples in current block */
    uint32 last_poll_ms;
    uint32 frac_accum;              /* Fractional frame accumulator (in 1/1000 frames) */

    /* Linear resampler state (guest rate -> 44100 Hz stereo int16) */
    uint32 resamp_phase;            /* 16.16 fixed-point phase */
    int16  prev_l, prev_r;

    /* Telemetry & SIMH controls */
    t_bool audio_enabled;
    uint32 total_frames;
    uint32 nonsilent_frames;
    uint32 irqs_raised;
    uint32 dsp_cmds;

    /* Optional WAV file capture (ATTACH SB16 <file.wav>) */
    FILE  *wav_fp;
    uint32 wav_data_bytes;

#if X86_HAS_SDL_AUDIO
    SDL_AudioDeviceID sdl_dev;
    t_bool sdl_failed;
    t_bool audio_paused;
    uint32 audio_idle_since_ms;
    uint32 audio_last_check_ms;
#endif
} sb16;

t_bool x86_sb16_audio_is_active (void)
{
#if X86_HAS_SDL_AUDIO
    return sb16.dma_active || (sb16.sdl_dev != 0 && !sb16.audio_paused &&
                               SDL_GetQueuedAudioSize (sb16.sdl_dev) > 0u);
#else
    return sb16.dma_active;
#endif
}

/* =========================================================================
 * Helper: Configured IRQ / DMA Channels from CT1745 Mixer 0x80 / 0x81
 * ========================================================================= */
static uint32 sb16_irq_num (void)
{
    uint8 v = sb16.mixer[0x80];
    if (v & 0x01u) return 9u;   /* ISA IRQ 2 routes to slave PIC IRQ 9 on PC/AT */
    if (v & 0x02u) return 5u;
    if (v & 0x04u) return 7u;
    if (v & 0x08u) return 10u;
    return 5u;
}

static int sb16_dma8_ch (void)
{
    uint8 v = sb16.mixer[0x81];
    if (v & 0x02u) return 1;
    if (v & 0x08u) return 3;
    if (v & 0x01u) return 0;
    return 1;
}

static int sb16_dma16_ch (void)
{
    uint8 v = sb16.mixer[0x81];
    if (v & 0x20u) return 5;
    if (v & 0x40u) return 6;
    if (v & 0x80u) return 7;
    return sb16_dma8_ch ();
}

static void sb16_update_irq (void)
{
    if (!sb16.cb || !sb16.cb->irq_set)
        return;
    sb16.cb->irq_set (sb16.cb->ctx, sb16_irq_num (), (sb16.irq_stat & 0x07u) != 0);
}

static void sb16_raise_irq (uint8 bit)
{
    sb16.irq_stat |= bit;
    sb16.irqs_raised++;
    sb16_update_irq ();
}

static void sb16_fifo_clear (void)
{
    sb16.rf_head = 0;
    sb16.rf_tail = 0;
}

static void sb16_fifo_push (uint8 b)
{
    uint32 next = (sb16.rf_head + 1u) % SB16_READ_FIFO_SZ;
    if (next != sb16.rf_tail) {
        sb16.read_fifo[sb16.rf_head] = b;
        sb16.rf_head = next;
    }
}

static t_bool sb16_fifo_has (void)
{
    return sb16.rf_head != sb16.rf_tail;
}

static uint8 sb16_fifo_pop (void)
{
    if (!sb16_fifo_has ())
        return 0xAAu;
    uint8 b = sb16.read_fifo[sb16.rf_tail];
    sb16.rf_tail = (sb16.rf_tail + 1u) % SB16_READ_FIFO_SZ;
    return b;
}

/* =========================================================================
 * SDL2 Audio & WAV Capture Output (44100 Hz, 16-bit Signed Stereo)
 * ========================================================================= */
#if X86_HAS_SDL_AUDIO
static void sb16_sdl_close (void)
{
    if (sb16.sdl_dev != 0) {
        SDL_CloseAudioDevice (sb16.sdl_dev);
        sb16.sdl_dev = 0;
        sb16.audio_paused = FALSE;
        sb16.audio_idle_since_ms = 0u;
    }
}

static void sb16_sdl_unpause (void)
{
    if (sb16.sdl_dev != 0 && sb16.audio_paused) {
        SDL_PauseAudioDevice (sb16.sdl_dev, 0);
        sb16.audio_paused = FALSE;
        sb16.audio_idle_since_ms = 0u;
        X86_SLEEP_TRACE ("SB16 audio unpaused (instant wake)");
    }
}

static void sb16_sdl_ensure_open (void)
{
    if (!sb16.audio_enabled || sb16.sdl_dev != 0 || sb16.sdl_failed)
        return;
    if (!(SDL_WasInit (SDL_INIT_AUDIO) & SDL_INIT_AUDIO)) {
        if (SDL_InitSubSystem (SDL_INIT_AUDIO) < 0) {
            sb16.sdl_failed = TRUE;
            return;
        }
    }
    SDL_AudioSpec want, have;
    memset (&want, 0, sizeof (want));
    want.freq     = (int)SB16_OUT_RATE;
    want.format   = AUDIO_S16SYS;
    want.channels = 2;
    want.samples  = 1024;
    sb16.sdl_dev = SDL_OpenAudioDevice (NULL, 0, &want, &have, 0);
    if (sb16.sdl_dev == 0) {
        sb16.sdl_failed = TRUE;
        return;
    }
    SDL_PauseAudioDevice (sb16.sdl_dev, 0);
    sb16.audio_paused = FALSE;
    sb16.audio_idle_since_ms = 0u;
}
#endif

static void sb16_wav_write_header (FILE *fp, uint32 data_bytes)
{
    uint32 riff_sz = 36u + data_bytes;
    uint32 byte_rate = SB16_OUT_RATE * 4u;
    uint8 hdr[44] = {
        'R','I','F','F',
        (uint8)(riff_sz & 0xFFu), (uint8)((riff_sz >> 8) & 0xFFu),
        (uint8)((riff_sz >> 16) & 0xFFu), (uint8)((riff_sz >> 24) & 0xFFu),
        'W','A','V','E',
        'f','m','t',' ',
        16, 0, 0, 0,                        /* PCM fmt chunk size */
        1, 0,                               /* PCM format = 1 */
        2, 0,                               /* 2 channels (stereo) */
        (uint8)(SB16_OUT_RATE & 0xFFu), (uint8)((SB16_OUT_RATE >> 8) & 0xFFu),
        (uint8)((SB16_OUT_RATE >> 16) & 0xFFu), (uint8)((SB16_OUT_RATE >> 24) & 0xFFu),
        (uint8)(byte_rate & 0xFFu), (uint8)((byte_rate >> 8) & 0xFFu),
        (uint8)((byte_rate >> 16) & 0xFFu), (uint8)((byte_rate >> 24) & 0xFFu),
        4, 0,                               /* Block align: 2ch * 2 bytes */
        16, 0,                              /* 16 bits/sample */
        'd','a','t','a',
        (uint8)(data_bytes & 0xFFu), (uint8)((data_bytes >> 8) & 0xFFu),
        (uint8)((data_bytes >> 16) & 0xFFu), (uint8)((data_bytes >> 24) & 0xFFu)
    };
    fseek (fp, 0, SEEK_SET);
    fwrite (hdr, 1, sizeof (hdr), fp);
}

static void sb16_emit_stereo (const int16 *pcm, uint32 frames)
{
    if (frames == 0)
        return;
    sb16.total_frames += frames;
    for (uint32 i = 0; i < frames; i++) {
        int32 l = pcm[i * 2u];
        int32 r = pcm[i * 2u + 1u];
        if (l > 32 || l < -32 || r > 32 || r < -32)
            sb16.nonsilent_frames++;
    }
    if (sb16.wav_fp) {
        fwrite (pcm, 4u, frames, sb16.wav_fp);
        sb16.wav_data_bytes += frames * 4u;
    }
#if X86_HAS_SDL_AUDIO
    if (sb16.audio_enabled) {
        sb16_sdl_ensure_open ();
        if (sb16.sdl_dev != 0) {
            sb16_sdl_unpause ();
            /* Cap SDL audio queue to ~160 ms to keep latency low */
            uint32 max_q = (SB16_OUT_RATE * 4u * 160u) / 1000u;
            if (SDL_GetQueuedAudioSize (sb16.sdl_dev) < max_q)
                SDL_QueueAudio (sb16.sdl_dev, pcm, frames * 4u);
        }
    }
#endif
}

/* =========================================================================
 * Mixer Reset & Register I/O (0x224 / 0x225) [SB16-HW] §5
 * ========================================================================= */
static void sb16_mixer_reset (void)
{
    memset (sb16.mixer, 0, sizeof (sb16.mixer));
    sb16.mixer[0x04] = 0xCCu;       /* Voice volume L/R */
    sb16.mixer[0x22] = 0xCCu;       /* Master volume L/R */
    sb16.mixer[0x26] = 0xCCu;       /* MIDI volume L/R */
    sb16.mixer[0x30] = 0xF8u;       /* Master L (5-bit, bits 7:3) */
    sb16.mixer[0x31] = 0xF8u;       /* Master R */
    sb16.mixer[0x32] = 0xF8u;       /* Voice L */
    sb16.mixer[0x33] = 0xF8u;       /* Voice R */
    sb16.mixer[0x34] = 0xF8u;       /* MIDI L */
    sb16.mixer[0x35] = 0xF8u;       /* MIDI R */
    sb16.mixer[0x36] = 0xF8u;       /* CD L */
    sb16.mixer[0x37] = 0xF8u;       /* CD R */
    sb16.mixer[0x38] = 0xF8u;       /* Line L */
    sb16.mixer[0x39] = 0xF8u;       /* Line R */
    sb16.mixer[0x3A] = 0x00u;       /* Mic */
    sb16.mixer[0x3B] = 0x00u;       /* PC Speaker */
    sb16.mixer[0x3C] = 0x1Fu;       /* Output switch */
    sb16.mixer[0x44] = 0x80u;       /* Treble L */
    sb16.mixer[0x45] = 0x80u;       /* Treble R */
    sb16.mixer[0x46] = 0x80u;       /* Bass L */
    sb16.mixer[0x47] = 0x80u;       /* Bass R */
    sb16.mixer[0x80] = 0x02u;       /* IRQ 5 */
    sb16.mixer[0x81] = 0x22u;       /* 8-bit DMA 1 | 16-bit DMA 5 */
}

static void sb16_dsp_reset (void)
{
    sb16.cmd = 0;
    sb16.cmd_need = 0;
    sb16.cmd_got = 0;
    sb16.dma_active = FALSE;
    sb16.dma_paused = FALSE;
    sb16.dma_auto = FALSE;
    sb16.dma_exit_auto = FALSE;
    sb16.silence_active = FALSE;
    sb16.sample_rate = 22050u;
    sb16.block_samples = 2048u;
    sb16.dma_rem = 0;
    sb16.irq_stat = 0;
    sb16.e2_val = 0xAAu;
    sb16.e2_cnt = 0;
    sb16.prev_l = 0;
    sb16.prev_r = 0;
    sb16.resamp_phase = 0;
    sb16.frac_accum = 0;
    sb16.last_poll_ms = sim_os_msec ();
    sb16_fifo_clear ();
    sb16_update_irq ();
}

static void sb16_reset (const X86_BUS_CB *cb)
{
    FILE  *saved_wav = sb16.wav_fp;
    uint32 saved_wav_bytes = sb16.wav_data_bytes;
    t_bool saved_audio = sb16.audio_enabled;
#if X86_HAS_SDL_AUDIO
    SDL_AudioDeviceID saved_dev = sb16.sdl_dev;
#endif
    memset (&sb16, 0, sizeof (sb16));
    sb16.cb = cb;
    sb16.wav_fp = saved_wav;
    sb16.wav_data_bytes = saved_wav_bytes;
    sb16.audio_enabled = saved_audio;
#if X86_HAS_SDL_AUDIO
    sb16.sdl_dev = saved_dev;
#endif
    sb16_mixer_reset ();
    sb16_dsp_reset ();
}

/* =========================================================================
 * DSP Command Execution [SB16-HW] Ch. 3 & Ch. 6
 * ========================================================================= */
static uint32 sb16_cmd_param_count (uint8 cmd)
{
    if ((cmd >= 0xB0u && cmd <= 0xBFu) || (cmd >= 0xC0u && cmd <= 0xCFu))
        return 3u;
    switch (cmd) {
    case 0x10u: /* Direct 8-bit DAC */
    case 0x40u: /* Set Time Constant */
    case 0xE0u: /* DSP Identification */
    case 0xE2u: /* DMA Identification */
    case 0xE4u: /* Write Test Register */
    case 0x04u: /* ASP/CSP set mode register (1 param) */
    case 0x08u: /* ASP/CSP get version (1 param) */
    case 0x0Fu: /* ASP/CSP get register (1 param -> replies 1 byte) */
        return 1u;
    case 0x05u: /* ASP/CSP set codec parameter (2 params) */
    case 0x0Eu: /* ASP/CSP set register (2 params) */
    case 0x14u: /* 8-bit single-cycle DMA */
    case 0x16u: /* 2-bit ADPCM */
    case 0x17u: /* 2-bit ADPCM ref */
    case 0x24u: /* 8-bit single-cycle ADC */
    case 0x41u: /* Set Output Sample Rate (hi, lo) */
    case 0x42u: /* Set Input Sample Rate (hi, lo) */
    case 0x48u: /* Set DMA Block Transfer Size (lo, hi) */
    case 0x74u: /* 4-bit ADPCM */
    case 0x75u: /* 4-bit ADPCM ref */
    case 0x76u: /* 2.6-bit ADPCM */
    case 0x77u: /* 2.6-bit ADPCM ref */
    case 0x80u: /* Silence DAC */
        return 2u;
    default:
        return 0u;
    }
}

static void sb16_exec_cmd (uint8 cmd)
{
    const uint8 *p = sb16.cmd_params;
    sb16.dsp_cmds++;

    /* SB16 16-bit (0xB0..0xBF) and 8-bit (0xC0..0xCF) DMA commands [SB16-HW] §6.3 */
    if ((cmd >= 0xB0u && cmd <= 0xBFu) || (cmd >= 0xC0u && cmd <= 0xCFu)) {
        t_bool is16 = (cmd < 0xC0u);
        uint32 len = ((uint32)p[1] | ((uint32)p[2] << 8)) + 1u;
        sb16.dma_16bit     = is16;
        sb16.dma_input     = (cmd & 0x08u) != 0;
        sb16.dma_auto      = (cmd & 0x04u) != 0;
        sb16.dma_exit_auto = FALSE;
        sb16.dma_stereo    = (p[0] & 0x20u) != 0;
        sb16.dma_signed    = (p[0] & 0x10u) != 0;
        sb16.block_samples = len;
        sb16.dma_rem       = len;
        sb16.dma_active    = TRUE;
        sb16.dma_paused    = FALSE;
        sb16.silence_active = FALSE;
        sb16.last_poll_ms  = sim_os_msec ();
        sb16.frac_accum    = 0;
        return;
    }

    switch (cmd) {
    case 0x10u: { /* Direct 8-bit DAC sample */
        int16 s = (int16)(((int32)p[0] - 128) << 8);
        int16 pair[2] = { s, s };
        sb16_emit_stereo (pair, 1u);
        break;
    }
    case 0x14u: /* 8-bit single-cycle DMA output */
    case 0x24u: /* 8-bit single-cycle DMA input */
        sb16.dma_16bit     = FALSE;
        sb16.dma_input     = (cmd == 0x24u);
        sb16.dma_auto      = FALSE;
        sb16.dma_exit_auto = FALSE;
        sb16.dma_stereo    = FALSE;
        sb16.dma_signed    = FALSE;
        sb16.block_samples = ((uint32)p[0] | ((uint32)p[1] << 8)) + 1u;
        sb16.dma_rem       = sb16.block_samples;
        sb16.dma_active    = TRUE;
        sb16.dma_paused    = FALSE;
        sb16.silence_active = FALSE;
        sb16.last_poll_ms  = sim_os_msec ();
        sb16.frac_accum    = 0;
        break;
    case 0x1Cu: /* 8-bit auto-init DMA output */
    case 0x90u: /* High-speed 8-bit auto-init DMA output */
    case 0x91u: /* High-speed 8-bit single-cycle DMA output */
        sb16.dma_16bit     = FALSE;
        sb16.dma_input     = FALSE;
        sb16.dma_auto      = (cmd != 0x91u);
        sb16.dma_exit_auto = FALSE;
        sb16.dma_stereo    = FALSE;
        sb16.dma_signed    = FALSE;
        sb16.dma_rem       = sb16.block_samples ? sb16.block_samples : 1024u;
        sb16.dma_active    = TRUE;
        sb16.dma_paused    = FALSE;
        sb16.silence_active = FALSE;
        sb16.last_poll_ms  = sim_os_msec ();
        sb16.frac_accum    = 0;
        break;
    case 0x40u: { /* Set Time Constant */
        uint32 d = 256u - (uint32)p[0];
        uint32 r = d ? (1000000u / d) : 44100u;
        if (r < 4000u) r = 4000u;
        if (r > 48000u) r = 48000u;
        sb16.sample_rate = r;
        break;
    }
    case 0x41u: /* Set Output Sampling Rate (MSB first) */
    case 0x42u: { /* Set Input Sampling Rate */
        uint32 r = ((uint32)p[0] << 8) | (uint32)p[1];
        if (r < 4000u) r = 4000u;
        if (r > 48000u) r = 48000u;
        sb16.sample_rate = r;
        break;
    }
    case 0x48u: /* Set DMA Block Transfer Size (LSB first) */
        sb16.block_samples = ((uint32)p[0] | ((uint32)p[1] << 8)) + 1u;
        break;
    case 0x80u: /* Silence DAC for N samples then raise 8-bit IRQ */
        sb16.dma_16bit      = FALSE;
        sb16.dma_auto       = FALSE;
        sb16.dma_active     = TRUE;
        sb16.dma_paused     = FALSE;
        sb16.silence_active = TRUE;
        sb16.dma_rem        = ((uint32)p[0] | ((uint32)p[1] << 8)) + 1u;
        sb16.last_poll_ms   = sim_os_msec ();
        sb16.frac_accum     = 0;
        break;
    case 0xD0u: /* Halt 8-bit DMA */
    case 0xD5u: /* Halt 16-bit DMA */
        sb16.dma_paused = TRUE;
        break;
    case 0xD4u: /* Continue 8-bit DMA */
    case 0xD6u: /* Continue 16-bit DMA */
        sb16.dma_paused = FALSE;
        sb16.last_poll_ms = sim_os_msec ();
        break;
    case 0xD9u: /* Exit 16-bit auto-init */
    case 0xDAu: /* Exit 8-bit auto-init */
        sb16.dma_exit_auto = TRUE;
        sb16.dma_auto = FALSE;
        break;
    case 0xD1u: sb16.speaker_on = TRUE; break;
    case 0xD3u: sb16.speaker_on = FALSE; break;
    case 0xD8u: sb16_fifo_push (sb16.speaker_on ? 0xFFu : 0x00u); break;
    case 0xE0u: /* DSP Identification */
        sb16_fifo_push ((uint8)(~p[0]));
        break;
    case 0xE1u: /* DSP Version: 4.05 (Sound Blaster 16) */
        sb16_fifo_push (0x04u);
        sb16_fifo_push (0x05u);
        break;
    case 0xE2u: { /* DMA Identification test byte [SB16-HW] */
        static const uint8 e2_tbl[2][4] = {
            { 0x96u, 0xA5u, 0x69u, 0x5Au },
            { 0x69u, 0x5Au, 0x96u, 0xA5u }
        };
        sb16.e2_val = (uint8)(sb16.e2_val + (p[0] ^ e2_tbl[sb16.e2_cnt & 1u][(sb16.e2_cnt >> 1) & 3u]));
        sb16.e2_cnt++;
        x86_dma_write_ch (sb16_dma8_ch (), &sb16.e2_val, 1u);
        break;
    }
    case 0xE3u: { /* Creative Copyright String */
        static const char cstr[] = "COPYRIGHT (C) CREATIVE TECHNOLOGY LTD, 1992.";
        for (size_t i = 0; i <= sizeof (cstr) - 1u; i++)
            sb16_fifo_push ((uint8)cstr[i]);
        break;
    }
    case 0xE4u: sb16.test_reg = p[0]; break;
    case 0xE8u: sb16_fifo_push (sb16.test_reg); break;
    case 0xF2u: /* Force 8-bit IRQ (used by Win95 SB16.VXD IRQ detection) */
        sb16_raise_irq (0x01u);
        break;
    case 0xF3u: /* Force 16-bit IRQ */
        sb16_raise_irq (0x02u);
        break;
    case 0x08u: /* ASP/CSP get version: 0xFF = no CSP installed */
    case 0x0Fu: /* ASP/CSP get register: 0xFF = no CSP installed */
    case 0xF9u:
        sb16_fifo_push (0xFFu);
        break;
    case 0xFBu: /* DSP version / status stub */
    case 0xFCu:
    case 0xFDu:
        sb16_fifo_push (0x00u);
        break;
    default:
        break;
    }
}

/* =========================================================================
 * ISA I/O Port Handlers (0x220-0x22F, OPL3 0x388-0x38B)
 * ========================================================================= */
static t_bool sb16_io_rd (uint16 port, uint32 size, uint32 *val)
{
    if (size > 1u) {
        uint32 r = 0;
        for (uint32 i = 0; i < size; i++) {
            uint32 b = 0;
            if (!sb16_io_rd ((uint16)(port + i), 1u, &b))
                return FALSE;
            r |= (b & 0xFFu) << (i * 8u);
        }
        *val = r;
        return TRUE;
    }

    /* OPL3 / AdLib status ports (0x388..0x38B, 0x220..0x223, 0x228..0x229) */
    if ((port >= 0x388u && port <= 0x38Bu) ||
        (port >= 0x220u && port <= 0x223u) ||
        port == 0x228u || port == 0x229u) {
        if ((port & 1u) == 0)
            *val = sb16.opl_status;
        else
            *val = 0xFFu;
        return TRUE;
    }

    if (port < 0x220u || port > 0x22Fu)
        return FALSE;

    switch (port) {
    case 0x224u: /* Mixer Index */
        *val = sb16.mixer_idx;
        return TRUE;
    case 0x225u: /* Mixer Data */
        if (sb16.mixer_idx == 0x82u)
            *val = 0x20u | (sb16.irq_stat & 0x07u);
        else
            *val = sb16.mixer[sb16.mixer_idx];
        return TRUE;
    case 0x22Au: /* DSP Read Data */
        *val = sb16_fifo_pop ();
        return TRUE;
    case 0x22Cu: /* DSP Write Buffer Status (bit 7 = 0 -> ready) */
        *val = 0x7Fu;
        return TRUE;
    case 0x22Eu: /* DSP Read Buffer Status & 8-bit IRQ Acknowledge */
        if (sb16.irq_stat & 0x01u) {
            sb16.irq_stat &= (uint8)~0x01u;
            sb16_update_irq ();
        }
        *val = sb16_fifo_has () ? 0xAAu : 0x2Au;
        return TRUE;
    case 0x22Fu: /* 16-bit IRQ Acknowledge */
        if (sb16.irq_stat & 0x02u) {
            sb16.irq_stat &= (uint8)~0x02u;
            sb16_update_irq ();
        }
        *val = 0xFFu;
        return TRUE;
    default:
        *val = 0xFFu;
        return TRUE;
    }
}

static t_bool sb16_io_wr (uint16 port, uint32 val, uint32 size)
{
    if (size > 1u) {
        for (uint32 i = 0; i < size; i++) {
            if (!sb16_io_wr ((uint16)(port + i), (val >> (i * 8u)) & 0xFFu, 1u))
                return FALSE;
        }
        return TRUE;
    }

    uint8 b = (uint8)(val & 0xFFu);

    /* OPL3 / AdLib timer stub so FM detection passes cleanly */
    if ((port >= 0x388u && port <= 0x38Bu) ||
        (port >= 0x220u && port <= 0x223u) ||
        port == 0x228u || port == 0x229u) {
        if ((port & 1u) == 0) {
            sb16.opl_idx = b;
        } else {
            sb16.opl_regs[sb16.opl_idx] = b;
            if (sb16.opl_idx == 0x04u) {
                if (b & 0x80u) {
                    sb16.opl_status = 0x00u;    /* IRQ reset */
                } else {
                    if ((b & 0x01u) && !(b & 0x40u))
                        sb16.opl_status |= 0xC0u; /* Timer 1 expired */
                    if ((b & 0x02u) && !(b & 0x20u))
                        sb16.opl_status |= 0xA0u; /* Timer 2 expired */
                }
            }
        }
        return TRUE;
    }

    if (port < 0x220u || port > 0x22Fu)
        return FALSE;

    switch (port) {
    case 0x224u:
        sb16.mixer_idx = b;
        return TRUE;
    case 0x225u:
        if (sb16.mixer_idx == 0x00u) {
            sb16_mixer_reset ();
        } else if (sb16.mixer_idx == 0x80u) {
            sb16.mixer[0x80] = b & 0x0Fu;
            sb16_update_irq ();
        } else if (sb16.mixer_idx == 0x81u) {
            sb16.mixer[0x81] = b & 0xEBu;
        } else if (sb16.mixer_idx != 0x82u) {
            sb16.mixer[sb16.mixer_idx] = b;
            /* Mirror legacy 4-bit master/voice volumes (0x22/0x04) <-> SB16 (0x30..0x33) */
            if (sb16.mixer_idx == 0x22u) {
                sb16.mixer[0x30] = (uint8)((b & 0xF0u) | 0x08u);
                sb16.mixer[0x31] = (uint8)(((b & 0x0Fu) << 4) | 0x08u);
            } else if (sb16.mixer_idx == 0x04u) {
                sb16.mixer[0x32] = (uint8)((b & 0xF0u) | 0x08u);
                sb16.mixer[0x33] = (uint8)(((b & 0x0Fu) << 4) | 0x08u);
            }
        }
        return TRUE;
    case 0x226u: /* DSP Reset */
        if (b & 0x01u) {
            sb16.reset_reg = 1u;
            sb16_dsp_reset ();
        } else if (sb16.reset_reg) {
            sb16.reset_reg = 0;
            sb16_dsp_reset ();
            sb16_fifo_push (0xAAu);
        }
        return TRUE;
    case 0x22Cu: /* DSP Write Command / Data */
        if (sb16.cmd_need == 0) {
            sb16.cmd = b;
            sb16.cmd_need = sb16_cmd_param_count (b);
            sb16.cmd_got = 0;
            if (sb16.cmd_need == 0)
                sb16_exec_cmd (b);
        } else {
            sb16.cmd_params[sb16.cmd_got++] = b;
            if (sb16.cmd_got >= sb16.cmd_need) {
                sb16.cmd_need = 0;
                sb16_exec_cmd (sb16.cmd);
            }
        }
        return TRUE;
    default:
        return TRUE;
    }
}

/* =========================================================================
 * Periodic DMA Audio Pump & Linear Resampler (called from x86_chipset_tick)
 * ========================================================================= */
void x86_sb16_poll (void)
{
    if (!sb16.dma_active || sb16.dma_paused) {
#if X86_HAS_SDL_AUDIO
        if (x86_periph_sleep_enabled () && sb16.sdl_dev != 0 && !sb16.audio_paused) {
            uint32 now_ms = sim_os_msec ();
            if ((now_ms - sb16.audio_last_check_ms) >= (X86_SLEEP_AUDIO_CHECK_US / 1000u)) {
                sb16.audio_last_check_ms = now_ms;
                if (SDL_GetQueuedAudioSize (sb16.sdl_dev) == 0u) {
                    if (sb16.audio_idle_since_ms == 0u)
                        sb16.audio_idle_since_ms = now_ms;
                    else if ((now_ms - sb16.audio_idle_since_ms) >= X86_SLEEP_AUDIO_PAUSE_MS) {
                        SDL_PauseAudioDevice (sb16.sdl_dev, 1);
                        sb16.audio_paused = TRUE;
                        X86_SLEEP_TRACE ("SB16 audio paused after %u ms silence", X86_SLEEP_AUDIO_PAUSE_MS);
                    }
                } else {
                    sb16.audio_idle_since_ms = 0u;
                }
            }
        }
#endif
        return;
    }
#if X86_HAS_SDL_AUDIO
    sb16.audio_idle_since_ms = 0u;
    if (sb16.audio_paused)
        sb16_sdl_unpause ();
#endif

    uint32 now = sim_os_msec ();
    uint32 dt_ms = now - sb16.last_poll_ms;
    if (dt_ms == 0)
        return;
    sb16.last_poll_ms = now;
    if (dt_ms > 40u)
        dt_ms = 40u;

    uint32 rate = sb16.sample_rate ? sb16.sample_rate : 22050u;
    uint32 samples_per_frame = sb16.dma_stereo ? 2u : 1u;
    uint32 bytes_per_sample  = sb16.dma_16bit  ? 2u : 1u;
    uint32 bytes_per_frame   = samples_per_frame * bytes_per_sample;

    sb16.frac_accum += rate * dt_ms;
    uint32 want_frames = sb16.frac_accum / 1000u;
    sb16.frac_accum %= 1000u;
    if (want_frames == 0)
        return;
    if (want_frames > 2048u)
        want_frames = 2048u;

    /* Master + Voice volume scaling (0..256) */
    uint32 vol_l = ((((uint32)(sb16.mixer[0x30] >> 3) + 1u) *
                     ((uint32)(sb16.mixer[0x32] >> 3) + 1u)) >> 2);
    uint32 vol_r = ((((uint32)(sb16.mixer[0x31] >> 3) + 1u) *
                     ((uint32)(sb16.mixer[0x33] >> 3) + 1u)) >> 2);
    if (vol_l > 256u) vol_l = 256u;
    if (vol_r > 256u) vol_r = 256u;

    int ch = sb16.dma_16bit ? sb16_dma16_ch () : sb16_dma8_ch ();

    /* Linear resampling step: guest_rate / 44100 in 16.16 fixed point */
    uint32 step = (uint32)(((t_uint64)rate << 16) / SB16_OUT_RATE);
    if (step == 0)
        step = 1u;

    uint8 raw[1024];
    int16 out_pcm[2048 * 2];
    uint32 out_cnt = 0;

    while (want_frames > 0 && sb16.dma_active && !sb16.dma_paused) {
        uint32 rem_frames = (sb16.dma_rem + samples_per_frame - 1u) / samples_per_frame;
        uint32 chunk = want_frames;
        if (chunk > rem_frames) chunk = rem_frames;
        uint32 max_chunk = sizeof (raw) / bytes_per_frame;
        if (chunk > max_chunk) chunk = max_chunk;
        if (chunk == 0)
            break;

        uint32 nbytes = chunk * bytes_per_frame;
        if (sb16.silence_active) {
            memset (raw, sb16.dma_signed ? 0x00 : 0x80, nbytes);
        } else if (sb16.dma_input) {
            memset (raw, sb16.dma_signed ? 0x00 : 0x80, nbytes);
            x86_dma_write_ch (ch, raw, nbytes);
        } else {
            if (!x86_dma_ch_enabled (ch))
                break;
            t_bool tc = FALSE;
            uint32 got = x86_dma_read_ch (ch, raw, nbytes, &tc);
            if (got < nbytes)
                memset (raw + got, sb16.dma_signed ? 0x00 : 0x80, nbytes - got);
        }

        /* Decode guest PCM chunk and linearly resample to 44100 Hz stereo */
        if (!sb16.dma_input) {
            for (uint32 i = 0; i < chunk; i++) {
                int32 sl = 0, sr = 0;
                const uint8 *p = raw + i * bytes_per_frame;
                if (sb16.dma_16bit) {
                    uint16 ul = (uint16)p[0] | ((uint16)p[1] << 8);
                    sl = sb16.dma_signed ? (int16)ul : (int32)ul - 32768;
                    if (sb16.dma_stereo) {
                        uint16 ur = (uint16)p[2] | ((uint16)p[3] << 8);
                        sr = sb16.dma_signed ? (int16)ur : (int32)ur - 32768;
                    } else {
                        sr = sl;
                    }
                } else {
                    sl = sb16.dma_signed ? ((int32)(int8)p[0] << 8)
                                         : (((int32)p[0] - 128) << 8);
                    if (sb16.dma_stereo) {
                        sr = sb16.dma_signed ? ((int32)(int8)p[1] << 8)
                                             : (((int32)p[1] - 128) << 8);
                    } else {
                        sr = sl;
                    }
                }
                sl = (sl * (int32)vol_l) >> 8;
                sr = (sr * (int32)vol_r) >> 8;
                if (sl > 32767) sl = 32767; else if (sl < -32768) sl = -32768;
                if (sr > 32767) sr = 32767; else if (sr < -32768) sr = -32768;

                while (sb16.resamp_phase < 0x10000u) {
                    uint32 f = sb16.resamp_phase;
                    int32 ol = ((int32)sb16.prev_l * (int32)(0x10000u - f) + sl * (int32)f) >> 16;
                    int32 or_ = ((int32)sb16.prev_r * (int32)(0x10000u - f) + sr * (int32)f) >> 16;
                    out_pcm[out_cnt * 2u + 0u] = (int16)ol;
                    out_pcm[out_cnt * 2u + 1u] = (int16)or_;
                    out_cnt++;
                    if (out_cnt >= 2048u) {
                        sb16_emit_stereo (out_pcm, out_cnt);
                        out_cnt = 0;
                    }
                    sb16.resamp_phase += step;
                }
                sb16.resamp_phase -= 0x10000u;
                sb16.prev_l = (int16)sl;
                sb16.prev_r = (int16)sr;
            }
        }

        uint32 consumed = chunk * samples_per_frame;
        if (consumed >= sb16.dma_rem) {
            sb16.dma_rem = 0;
            sb16_raise_irq (sb16.dma_16bit ? 0x02u : 0x01u);
            if (sb16.dma_auto && !sb16.dma_exit_auto) {
                sb16.dma_rem = sb16.block_samples ? sb16.block_samples : 1024u;
            } else {
                sb16.dma_active = FALSE;
                sb16.silence_active = FALSE;
            }
        } else {
            sb16.dma_rem -= consumed;
        }
        want_frames -= chunk;
    }

    if (out_cnt > 0)
        sb16_emit_stereo (out_pcm, out_cnt);
}

/* =========================================================================
 * SIMH SB16 Device (ATTACH <file.wav>, SET AUDIO/NOAUDIO, SHOW SB16)
 * ========================================================================= */
static t_stat sb16_dev_reset (DEVICE *dptr)
{
    (void)dptr;
    sb16_reset (sb16.cb);
    return SCPE_OK;
}

static t_stat sb16_attach (UNIT *uptr, CONST char *cptr)
{
    if (!cptr || !*cptr)
        return SCPE_ARG;
    if (sb16.wav_fp) {
        sb16_wav_write_header (sb16.wav_fp, sb16.wav_data_bytes);
        fclose (sb16.wav_fp);
        sb16.wav_fp = NULL;
        sb16.wav_data_bytes = 0;
    }
    FILE *fp = fopen (cptr, "wb");
    if (!fp)
        return SCPE_OPENERR;
    sb16.wav_data_bytes = 0;
    sb16_wav_write_header (fp, 0);
    sb16.wav_fp = fp;
    uptr->filename = (char *)calloc (1, strlen (cptr) + 1);
    if (uptr->filename)
        strcpy (uptr->filename, cptr);
    uptr->flags |= UNIT_ATT;
    return SCPE_OK;
}

static t_stat sb16_detach (UNIT *uptr)
{
    if (sb16.wav_fp) {
        sb16_wav_write_header (sb16.wav_fp, sb16.wav_data_bytes);
        fclose (sb16.wav_fp);
        sb16.wav_fp = NULL;
    }
    if (uptr->filename) {
        free (uptr->filename);
        uptr->filename = NULL;
    }
    uptr->flags &= ~UNIT_ATT;
    return SCPE_OK;
}

static t_stat sb16_set_audio (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr;
    (void)cptr;
    (void)desc;
    sb16.audio_enabled = (val != 0);
#if X86_HAS_SDL_AUDIO
    if (!sb16.audio_enabled)
        sb16_sdl_close ();
#endif
    return SCPE_OK;
}

static t_stat sb16_show_state (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr;
    (void)val;
    (void)desc;
    fprintf (st, "Sound Blaster 16 (DSP 4.05) | IO=0x220 IRQ=%u DMA8=%d DMA16=%d | audio=%s | active=%s (%uHz %ubit %s) | cmds=%u irqs=%u frames=%u nonsilent=%u wav=%uB\n",
             sb16_irq_num (), sb16_dma8_ch (), sb16_dma16_ch (),
             sb16.audio_enabled ? (X86_HAS_SDL_AUDIO ? "SDL2" : "NO-SDL") : "OFF",
             sb16.dma_active ? "PLAY" : "IDLE",
             sb16.sample_rate, sb16.dma_16bit ? 16u : 8u,
             sb16.dma_stereo ? "stereo" : "mono",
             sb16.dsp_cmds, sb16.irqs_raised, sb16.total_frames,
             sb16.nonsilent_frames, sb16.wav_data_bytes);
    return SCPE_OK;
}

static UNIT sb16_unit = {
    UDATA (NULL, UNIT_ATTABLE, 0)
};

static MTAB sb16_mod[] = {
    { MTAB_XTD | MTAB_VDV, 1, NULL, "AUDIO",   &sb16_set_audio, NULL, NULL, "Enable SDL2 audio output" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "NOAUDIO", &sb16_set_audio, NULL, NULL, "Disable SDL2 audio output" },
    { MTAB_XTD | MTAB_VDV, 0, "STATE", NULL, NULL, &sb16_show_state, NULL, "Show Sound Blaster 16 status" },
    { 0 }
};

static const char *sb16_desc (DEVICE *dptr)
{
    (void)dptr;
    return "Creative Sound Blaster 16 (CT2230, DSP 4.05, 0x220, IRQ 5, DMA 1/5)";
}

DEVICE sb16_dev = {
    "SB16", &sb16_unit, NULL, sb16_mod,
    1, 16, 16, 1, 16, 8,
    NULL, NULL, &sb16_dev_reset, NULL, &sb16_attach, &sb16_detach,
    NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL,
    &sb16_desc
};

static const X86_PERIPH_OPS sb16_ops = {
    "SB16",
    sb16_io_rd,
    sb16_io_wr,
    NULL,
    NULL,
    sb16_reset
};

void x86_sb16_register (void)
{
    sb16.audio_enabled = (X86_HAS_SDL_AUDIO != 0);
    x86_register_periph (&sb16_ops);
}
