/* netrat1_lom.c: Clean-room Sun Netra t1 LOMlite (SUNW,lom) EBus controller
                  and opt-in "#." interactive lom> escape shell.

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
     [NETRAT1UG]   Sun Netra t1 Model 100/105 Server User's Guide (806-1305)
     [LOMLITE]     Sun Netra t1 Lights Out Management (LOMlite) Administration Guide
     [OPENBSD-LOM] OpenBSD sparc64 lom(4) factual idx/data register reference (no code copied)
*/

#include "netrat1_lom.h"
#include "ultra5_defs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint32 model;           /* 100 (-48V DC) or 105 (AC) */
    t_bool escape_enabled;  /* Opt-in "#." console escape (default FALSE) */
    t_bool in_shell;        /* TRUE when inside lom> prompt */
    t_bool saw_hash;        /* TRUE after '#' pending '.' */
    t_bool power_on;        /* Chassis power state */

    uint8  idx;             /* Selected command/register index */
    uint8  status;          /* Handshake status (LOM_SR_READY | LOM_SR_DATA_AVAIL) */
    uint8  fault_led;       /* 0 = off, 1 = on */
    uint8  alarm_mask;      /* Bits 0..2 = Alarms 1..3 */
    uint8  wdt_ctrl;        /* Bit 0 = enable, Bit 1 = reset on timeout */
    uint8  wdt_timeout;     /* Timeout value in seconds */
    uint32 wdt_pets;        /* Watchdog pet counter */
    uint8  temp_c;          /* Chassis temperature (C), nominal 28 C */

    char   cmd_buf[128];
    uint32 cmd_len;
} LOM_STATE;

static LOM_STATE lom = {
    LOM_MODEL_100, /* model */
    FALSE,         /* escape_enabled (NOESCAPE default for CI/PTY safety) */
    FALSE,         /* in_shell */
    FALSE,         /* saw_hash */
    TRUE,          /* power_on */
    0u,            /* idx */
    LOM_SR_READY,  /* status */
    0u,            /* fault_led */
    0u,            /* alarm_mask */
    0u,            /* wdt_ctrl */
    0u,            /* wdt_timeout */
    0u,            /* wdt_pets */
    28u,           /* temp_c */
    {0},           /* cmd_buf */
    0u             /* cmd_len */
};

static void lom_puts(const char *s)
{
    while (*s) {
        sim_putchar((int32)(uint8)*s++);
    }
    fflush(stdout);
}

uint32 netrat1_lom_get_model(void)
{
    return lom.model;
}

const char *netrat1_lom_power_desc(void)
{
    return (lom.model == LOM_MODEL_105) ? "AC" : "-48V DC";
}

t_bool netrat1_lom_escape_enabled(void)
{
    return lom.escape_enabled;
}

void netrat1_lom_reset_state(void)
{
    lom.idx = 0u;
    lom.status = LOM_SR_READY;
    lom.in_shell = FALSE;
    lom.saw_hash = FALSE;
    lom.power_on = TRUE;
    lom.fault_led = 0u;
    lom.alarm_mask = 0u;
    lom.wdt_ctrl = 0u;
    lom.wdt_timeout = 0u;
    lom.wdt_pets = 0u;
    lom.temp_c = 28u;
    lom.cmd_len = 0u;
    lom.cmd_buf[0] = '\0';
}

/* [LOMLITE] / [OPENBSD-LOM] Read indirect LOMlite register */
static uint8 lom_reg_read(uint8 idx)
{
    switch (idx) {
    case LOM_REG_STATUS:      return 0x00u; /* healthy */
    case LOM_REG_ID:          return (lom.model == LOM_MODEL_105) ? 0x15u : 0x10u;
    case LOM_REG_FW_VER:      return 0x10u; /* clean-room v1.0 */
    case LOM_REG_PSU_STAT:    return (lom.model == LOM_MODEL_105) ? 0x01u : 0x03u;
    case LOM_REG_FAN0:        return 0x64u; /* 100% nominal */
    case LOM_REG_FAN1:        return 0x64u;
    case LOM_REG_FAN2:        return 0x64u;
    case LOM_REG_TEMP:        return lom.temp_c;
    case LOM_REG_FAULT_LED:   return lom.fault_led;
    case LOM_REG_ALARM:       return lom.alarm_mask;
    case LOM_REG_WDT_CTRL:    return lom.wdt_ctrl;
    case LOM_REG_WDT_TIMEOUT: return lom.wdt_timeout;
    case LOM_REG_WDT_PET:     return (uint8)(lom.wdt_pets & 0xFFu);
    case LOM_REG_POWER_CTRL:  return lom.power_on ? 0x00u : 0x01u; /* bit 0 = power-off */
    case LOM_REG_MODEL:       return (uint8)lom.model;
    default:                  return 0x00u;
    }
}

static void netrat1_request_halt(t_bool do_reset)
{
    if (do_reset) {
        lom_puts("\nLOMlite: reset requested\n");
        reset_all(0);
    } else {
        lom.power_on = FALSE;
        lom_puts("\nLOMlite: poweroff requested\nHALT\n");
        sparc_halt_req = TRUE;
    }
}

/* [LOMLITE] / [OPENBSD-LOM] Write command/register value */
static void lom_reg_write(uint8 idx, uint8 val)
{
    switch (idx) {
    case LOM_REG_FAULT_LED:
        lom.fault_led = (val != 0u) ? 1u : 0u;
        break;
    case LOM_REG_ALARM:
        lom.alarm_mask = (uint8)(val & 0x07u);
        break;
    case LOM_REG_WDT_CTRL:
        lom.wdt_ctrl = (uint8)(val & 0x03u);
        break;
    case LOM_REG_WDT_TIMEOUT:
        lom.wdt_timeout = val;
        break;
    case LOM_REG_WDT_PET:
        lom.wdt_pets++;
        break;
    case LOM_REG_POWER_CTRL:
        if (val == 0x01u)
            netrat1_request_halt(FALSE);
        else if (val == 0x02u)
            netrat1_request_halt(TRUE);
        break;
    default:
        break;
    }
}

uint8 netrat1_lom_read(uint32 off)
{
    switch (off & 3u) {
    case LOM_PORT_IDX:
        return lom.idx;
    case LOM_PORT_DATA: {
        uint8 v = lom_reg_read(lom.idx);
        lom.status = LOM_SR_READY;
        return v;
    }
    case LOM_PORT_STATUS:
        return lom.status;
    default:
        return 0x00u;
    }
}

void netrat1_lom_write(uint32 off, uint8 val)
{
    switch (off & 3u) {
    case LOM_PORT_IDX:
        lom.idx = val;
        lom.status = (uint8)(LOM_SR_READY | LOM_SR_DATA_AVAIL);
        break;
    case LOM_PORT_DATA:
        lom_reg_write(lom.idx, val);
        lom.status = LOM_SR_READY;
        break;
    default:
        break;
    }
}

static void lom_print_env(void)
{
    char buf[384];
    if (lom.model == LOM_MODEL_105) {
        snprintf(buf, sizeof(buf),
                 "PSUs:      PSU AC OK\n"
                 "Fans:      Fan 0 OK (100%%), Fan 1 OK (100%%), Fan 2 OK (100%%)\n"
                 "Temp:      %u C (nominal)\n"
                 "Fault LED: %s\n"
                 "Alarms:    0x%02x\n"
                 "Watchdog:  %s (timeout=%us, pets=%u)\n",
                 (unsigned)lom.temp_c,
                 lom.fault_led ? "ON" : "OFF",
                 (unsigned)lom.alarm_mask,
                 (lom.wdt_ctrl & 1u) ? "enabled" : "disabled",
                 (unsigned)lom.wdt_timeout,
                 (unsigned)lom.wdt_pets);
    } else {
        snprintf(buf, sizeof(buf),
                 "PSUs:      PSU A -48V DC OK, PSU B -48V DC OK\n"
                 "Fans:      Fan 0 OK (100%%), Fan 1 OK (100%%), Fan 2 OK (100%%)\n"
                 "Temp:      %u C (nominal)\n"
                 "Fault LED: %s\n"
                 "Alarms:    0x%02x\n"
                 "Watchdog:  %s (timeout=%us, pets=%u)\n",
                 (unsigned)lom.temp_c,
                 lom.fault_led ? "ON" : "OFF",
                 (unsigned)lom.alarm_mask,
                 (lom.wdt_ctrl & 1u) ? "enabled" : "disabled",
                 (unsigned)lom.wdt_timeout,
                 (unsigned)lom.wdt_pets);
    }
    lom_puts(buf);
}

static void lom_exec_cmd(const char *cmd)
{
    while (*cmd == ' ' || *cmd == '\t')
        cmd++;
    if (cmd[0] == '\0')
        return;
    if (strcmp(cmd, "show") == 0) {
        char buf[160];
        snprintf(buf, sizeof(buf),
                 "Netra t1 Model %u (%s) LOMlite v1.0 (clean-room) power=%s\n",
                 (unsigned)lom.model, netrat1_lom_power_desc(),
                 lom.power_on ? "ON" : "OFF");
        lom_puts(buf);
    } else if (strcmp(cmd, "environment") == 0 || strcmp(cmd, "env") == 0) {
        lom_print_env();
    } else if (strcmp(cmd, "poweron") == 0) {
        lom.power_on = TRUE;
        lom_puts("Power is ON.\n");
    } else if (strcmp(cmd, "poweroff") == 0) {
        netrat1_request_halt(FALSE);
    } else if (strcmp(cmd, "reset") == 0) {
        netrat1_request_halt(TRUE);
    } else if (strcmp(cmd, "faulton") == 0) {
        lom.fault_led = 1u;
        lom_puts("Fault LED ON.\n");
    } else if (strcmp(cmd, "faultoff") == 0) {
        lom.fault_led = 0u;
        lom_puts("Fault LED OFF.\n");
    } else if (strcmp(cmd, "alarmon") == 0) {
        lom.alarm_mask |= 0x01u;
        lom_puts("Alarm 1 ON.\n");
    } else if (strcmp(cmd, "alarmoff") == 0) {
        lom.alarm_mask = 0u;
        lom_puts("Alarms OFF.\n");
    } else if (strcmp(cmd, "console") == 0) {
        lom.in_shell = FALSE;
        lom_puts("[returning to console]\n");
    } else if (strcmp(cmd, "help") == 0 || strcmp(cmd, "?") == 0) {
        lom_puts("Commands: show environment poweron poweroff reset faulton faultoff alarmon alarmoff console help\n");
    } else {
        lom_puts("Invalid command (type help).\n");
    }
}

/* Returns TRUE if character was consumed by LOMlite "#." shell. */
t_bool netrat1_lom_filter_rx(uint8 ch)
{
    if (!lom.escape_enabled)
        return FALSE;

    if (!lom.in_shell) {
        if (lom.saw_hash) {
            lom.saw_hash = FALSE;
            if (ch == '.') {
                lom.in_shell = TRUE;
                lom.cmd_len = 0u;
                lom.cmd_buf[0] = '\0';
                lom_puts("\nlom> ");
                return TRUE;
            }
            /* Replay buffered '#' to guest UART; re-arm if current char is also '#' (P2-21). */
            ultra5_se_inject_rx('#');
            if (ch == '#') {
                lom.saw_hash = TRUE;
                return TRUE;
            }
            return FALSE;
        }
        if (ch == '#') {
            lom.saw_hash = TRUE;
            return TRUE;
        }
        return FALSE;
    }

    if (ch == '\r' || ch == '\n') {
        lom.cmd_buf[lom.cmd_len] = '\0';
        lom_puts("\n");
        lom_exec_cmd(lom.cmd_buf);
        lom.cmd_len = 0u;
        if (lom.in_shell)
            lom_puts("lom> ");
        return TRUE;
    }
    if (ch == 0x08u || ch == 0x7Fu) {
        if (lom.cmd_len > 0u) {
            lom.cmd_len--;
            lom_puts("\b \b");
        }
        return TRUE;
    }
    if (ch >= 0x20u && ch < 0x7Fu && lom.cmd_len + 1u < sizeof(lom.cmd_buf)) {
        char s[2] = { (char)ch, '\0' };
        lom.cmd_buf[lom.cmd_len++] = (char)ch;
        lom_puts(s);
    }
    return TRUE;
}

static t_stat lom_reset(DEVICE *dptr)
{
    (void)dptr;
    netrat1_lom_reset_state();
    return SCPE_OK;
}

static t_stat lom_set_model(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)val; (void)desc;
    if (!cptr)
        return SCPE_ARG;
    if (strcmp(cptr, "100") == 0)
        lom.model = LOM_MODEL_100;
    else if (strcmp(cptr, "105") == 0)
        lom.model = LOM_MODEL_105;
    else
        return SCPE_ARG;
    ultra5_prom_init_tree();
    return SCPE_OK;
}

static t_stat lom_show_model(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "MODEL=%u (%s)", (unsigned)lom.model, netrat1_lom_power_desc());
    return SCPE_OK;
}

static t_stat lom_set_escape(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    lom.escape_enabled = val ? TRUE : FALSE;
    if (!lom.escape_enabled) {
        lom.in_shell = FALSE;
        lom.saw_hash = FALSE;
    }
    return SCPE_OK;
}

static t_stat lom_show_status(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "model=%u (%s) escape=%s psu=OK fans=3/3 temp=%uC fault=%s alarm=0x%02x wdt=%s",
            (unsigned)lom.model,
            netrat1_lom_power_desc(),
            lom.escape_enabled ? "on" : "off",
            (unsigned)lom.temp_c,
            lom.fault_led ? "on" : "off",
            (unsigned)lom.alarm_mask,
            (lom.wdt_ctrl & 1u) ? "on" : "off");
    return SCPE_OK;
}

static MTAB lom_mod[] = {
    { MTAB_XTD | MTAB_VDV | MTAB_VALR, 0, "MODEL", "MODEL=100|105",
      &lom_set_model, &lom_show_model, NULL, "Select Netra t1 Model 100 (-48V DC) or 105 (AC)" },
    { MTAB_XTD | MTAB_VDV, 1, NULL, "ESCAPE",
      &lom_set_escape, NULL, NULL, "Enable interactive #. LOM escape shell" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "NOESCAPE",
      &lom_set_escape, NULL, NULL, "Disable interactive #. LOM escape shell (default)" },
    { MTAB_XTD | MTAB_VDV, 0, "STATUS", NULL,
      NULL, &lom_show_status, NULL, "Display LOMlite telemetry status" },
    { 0 }
};

static const char *lom_description(DEVICE *dptr)
{
    (void)dptr;
    return "Clean-room Sun Netra t1 LOMlite controller (SUNW,lom, EBus 0x14,300000)";
}

UNIT lom_unit = { UDATA(NULL, 0, 0) };
DEVICE lom_dev = {
    "LOM", &lom_unit, NULL, lom_mod,
    1, 16, 8, 1, 16, 8,
    NULL, NULL, &lom_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &lom_description
};
