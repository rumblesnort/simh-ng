/* ip22_midi.h: SGI Indy Serial MIDI Interface (Z8530 SCC0 Ch A / ttyd2)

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
     [SGI-MIDI]    Silicon Graphics, Inc., IRIX startmidi(1M) / midid(1M)
                   (Mac-compatible RS-422 Mini-DIN-8 at 31,250 baud on ttyd2)
     [MIDI-1.0]    MIDI Manufacturers Association, MIDI 1.0 Detailed
                   Specification (Channel Voice, Running Status, System/SysEx)
     [COREMIDI]    Apple CoreMIDI Framework Reference (MIDIServices.h)
*/

#ifndef IP22_MIDI_H
#define IP22_MIDI_H

#include <ctype.h>
#if defined(__APPLE__)
#include <CoreMIDI/MIDIServices.h>
#include <dlfcn.h>
#include <pthread.h>
#include <unistd.h>
#endif

#define IP22_MIDI_RX_SIZE   4096u
#define IP22_MIDI_MSG_MAX   256u

typedef enum {
    MIDI_MODE_NONE = 0,
    MIDI_MODE_COREMIDI,
    MIDI_MODE_LOOPBACK,
    MIDI_MODE_FILE
} IP22_MIDI_MODE;

typedef struct {
    IP22_MIDI_MODE mode;
    uint32 tx_bytes;
    uint32 rx_bytes;
    uint32 tx_msgs;
    uint32 rx_msgs;

    /* MIDI 1.0 TX byte-stream parser */
    uint8  run_status;
    uint8  msg_buf[IP22_MIDI_MSG_MAX];
    uint32 msg_len;
    uint32 msg_expected;
    t_bool in_sysex;

    /* Thread-safe RX ring buffer */
    uint8  rx_buf[IP22_MIDI_RX_SIZE];
    uint32 rx_head;
    uint32 rx_tail;
    uint32 rx_cnt;

    /* FILE:<path> backend */
    FILE  *fp;

#if defined(__APPLE__)
    pthread_mutex_t rx_lock;
    t_bool lock_init;
    void  *cm_handle;
    void  *cf_handle;
    MIDIClientRef   client;
    MIDIEndpointRef v_src;
    MIDIEndpointRef v_dst;
    MIDIPortRef     out_port;
    MIDIEndpointRef target_dst;
    char            target_name[128];
    char            cm_target_spec[128];
    pthread_t       cm_thread;
    t_bool          cm_thread_running;
    CFRunLoopRef    cm_runloop;
    pthread_mutex_t cm_init_lock;
    pthread_cond_t  cm_init_cond;
    t_bool          cm_init_lock_init;
    t_bool          cm_init_done;
    t_bool          cm_stop_req;
    OSStatus        cm_init_status;
#endif
} IP22_MIDI_STATE;

static IP22_MIDI_STATE ip22_midi;

static t_stat midi_reset(DEVICE *dptr);
static t_stat midi_attach(UNIT *uptr, CONST char *cptr);
static t_stat midi_detach(UNIT *uptr);
static t_stat midi_show_status(FILE *st, UNIT *uptr, int32 val, CONST void *desc);

static UNIT midi_unit = { UDATA(NULL, UNIT_ATTABLE, 0) };

static REG midi_reg[] = {
    { DRDATA(TX_BYTES, ip22_midi.tx_bytes, 32) },
    { DRDATA(RX_BYTES, ip22_midi.rx_bytes, 32) },
    { DRDATA(TX_MSGS,  ip22_midi.tx_msgs,  32) },
    { DRDATA(RX_MSGS,  ip22_midi.rx_msgs,  32) },
    { NULL }
};

static MTAB midi_mod[] = {
    { MTAB_XTD | MTAB_VDV, 0, "MIDI", NULL, NULL, &midi_show_status, NULL,
      "Show MIDI backend status and available CoreMIDI ports" },
    { 0 }
};

static DEBTAB midi_deb[] = {
    { "MIDI", 0x01, "Decoded MIDI 1.0 TX/RX messages" },
    { NULL, 0 }
};

static const char *midi_description(DEVICE *dptr)
{
    (void)dptr;
    return "SGI Indy Serial MIDI Interface (Mac RS-422 Mini-DIN-8 on ttyd2 / Z8530 Ch A, 31.25 kbaud, S/N SGI-MIDI-01)";
}

DEVICE midi_dev = {
    "MIDI", &midi_unit, midi_reg, midi_mod,
    1, 16, 8, 1, 16, 8,
    NULL, NULL, &midi_reset,
    NULL, &midi_attach, &midi_detach,
    NULL, DEV_DEBUG, 0, midi_deb,
    NULL, NULL, NULL, NULL, NULL, &midi_description
};

static void midi_rx_push_raw(const uint8 *data, uint32 len)
{
    uint32 i;
#if defined(__APPLE__)
    if (ip22_midi.lock_init)
        pthread_mutex_lock(&ip22_midi.rx_lock);
#endif
    for (i = 0; i < len; i++) {
        if (ip22_midi.rx_cnt < IP22_MIDI_RX_SIZE) {
            ip22_midi.rx_buf[ip22_midi.rx_tail] = data[i];
            ip22_midi.rx_tail = (ip22_midi.rx_tail + 1u) % IP22_MIDI_RX_SIZE;
            ip22_midi.rx_cnt++;
            ip22_midi.rx_bytes++;
        }
    }
#if defined(__APPLE__)
    if (ip22_midi.lock_init)
        pthread_mutex_unlock(&ip22_midi.rx_lock);
#endif
}

t_bool ip22_midi_is_attached(void)
{
    return (midi_unit.flags & UNIT_ATT) != 0 && ip22_midi.mode != MIDI_MODE_NONE;
}

t_bool ip22_midi_rx_pop(uint8 *out)
{
    t_bool ok = FALSE;
#if defined(__APPLE__)
    if (ip22_midi.lock_init)
        pthread_mutex_lock(&ip22_midi.rx_lock);
#endif
    if (ip22_midi.rx_cnt > 0u) {
        *out = ip22_midi.rx_buf[ip22_midi.rx_head];
        ip22_midi.rx_head = (ip22_midi.rx_head + 1u) % IP22_MIDI_RX_SIZE;
        ip22_midi.rx_cnt--;
        ok = TRUE;
    }
#if defined(__APPLE__)
    if (ip22_midi.lock_init)
        pthread_mutex_unlock(&ip22_midi.rx_lock);
#endif
    return ok;
}

static void midi_log_msg(const char *dir, const uint8 *buf, uint32 len)
{
    uint8 st;
    if (len == 0u)
        return;
    st = buf[0];
    if (st >= 0xF8u) {
        sim_debug(0x01, &midi_dev, "MIDI %s Realtime 0x%02X\n", dir, st);
    } else if (st == 0xF0u) {
        sim_debug(0x01, &midi_dev, "MIDI %s SysEx (%u bytes)\n", dir, len);
    } else if ((st & 0xF0u) == 0x90u && len >= 3u) {
        sim_debug(0x01, &midi_dev, "MIDI %s NoteOn  ch=%u note=%u vel=%u\n",
                  dir, (st & 0x0Fu) + 1u, buf[1] & 0x7Fu, buf[2] & 0x7Fu);
    } else if ((st & 0xF0u) == 0x80u && len >= 3u) {
        sim_debug(0x01, &midi_dev, "MIDI %s NoteOff ch=%u note=%u vel=%u\n",
                  dir, (st & 0x0Fu) + 1u, buf[1] & 0x7Fu, buf[2] & 0x7Fu);
    } else if ((st & 0xF0u) == 0xB0u && len >= 3u) {
        sim_debug(0x01, &midi_dev, "MIDI %s CC      ch=%u cc=%u val=%u\n",
                  dir, (st & 0x0Fu) + 1u, buf[1] & 0x7Fu, buf[2] & 0x7Fu);
    } else if ((st & 0xF0u) == 0xC0u && len >= 2u) {
        sim_debug(0x01, &midi_dev, "MIDI %s ProgChg ch=%u prog=%u\n",
                  dir, (st & 0x0Fu) + 1u, buf[1] & 0x7Fu);
    } else if ((st & 0xF0u) == 0xE0u && len >= 3u) {
        uint32 bend = ((uint32)(buf[2] & 0x7Fu) << 7) | (uint32)(buf[1] & 0x7Fu);
        sim_debug(0x01, &midi_dev, "MIDI %s Pitch   ch=%u val=%u\n",
                  dir, (st & 0x0Fu) + 1u, bend);
    } else {
        sim_debug(0x01, &midi_dev, "MIDI %s Msg     st=0x%02X len=%u\n", dir, st, len);
    }
}

#if defined(__APPLE__)
typedef OSStatus (*CM_ClientCreateFn)(CFStringRef, MIDINotifyProc, void *, MIDIClientRef *);
typedef OSStatus (*CM_ClientDisposeFn)(MIDIClientRef);
typedef OSStatus (*CM_SourceCreateFn)(MIDIClientRef, CFStringRef, MIDIEndpointRef *);
typedef OSStatus (*CM_DestCreateFn)(MIDIClientRef, CFStringRef, MIDIReadProc, void *, MIDIEndpointRef *);
typedef OSStatus (*CM_OutPortCreateFn)(MIDIClientRef, CFStringRef, MIDIPortRef *);
typedef OSStatus (*CM_SendFn)(MIDIPortRef, MIDIEndpointRef, const MIDIPacketList *);
typedef OSStatus (*CM_ReceivedFn)(MIDIEndpointRef, const MIDIPacketList *);
typedef ItemCount (*CM_GetNumFn)(void);
typedef MIDIEndpointRef (*CM_GetEndFn)(ItemCount);
typedef OSStatus (*CM_EndDisposeFn)(MIDIEndpointRef);
typedef OSStatus (*CM_PortDisposeFn)(MIDIPortRef);
typedef MIDIPacket *(*CM_PktInitFn)(MIDIPacketList *);
typedef MIDIPacket *(*CM_PktAddFn)(MIDIPacketList *, ByteCount, MIDIPacket *, MIDITimeStamp, ByteCount, const Byte *);
typedef OSStatus (*CM_GetStrPropFn)(MIDIObjectRef, CFStringRef, CFStringRef *);
typedef CFStringRef (*CF_StrCreateFn)(CFAllocatorRef, const char *, CFStringEncoding);
typedef Boolean (*CF_StrGetCStrFn)(CFStringRef, char *, CFIndex, CFStringEncoding);
typedef void (*CF_ReleaseFn)(CFTypeRef);
typedef CFRunLoopRef (*CF_RLGetCurrentFn)(void);
typedef void (*CF_RLRunFn)(void);
typedef SInt32 (*CF_RLRunInModeFn)(CFStringRef, CFTimeInterval, Boolean);
typedef void (*CF_RLStopFn)(CFRunLoopRef);
typedef void (*CF_RLAddTimerFn)(CFRunLoopRef, CFRunLoopTimerRef, CFStringRef);
typedef CFRunLoopTimerRef (*CF_RLTimerCreateFn)(CFAllocatorRef, CFAbsoluteTime, CFTimeInterval, CFOptionFlags, CFIndex, CFRunLoopTimerCallBack, CFRunLoopTimerContext *);
typedef CFAbsoluteTime (*CF_AbsTimeGetCurrentFn)(void);

static struct {
    t_bool loaded;
    CM_ClientCreateFn  ClientCreate;
    CM_ClientDisposeFn ClientDispose;
    CM_SourceCreateFn  SourceCreate;
    CM_DestCreateFn    DestCreate;
    CM_OutPortCreateFn OutPortCreate;
    CM_SendFn          Send;
    CM_ReceivedFn      Received;
    CM_GetNumFn        GetNumDests;
    CM_GetEndFn        GetDest;
    CM_GetNumFn        GetNumSrcs;
    CM_GetEndFn        GetSrc;
    CM_EndDisposeFn    EndDispose;
    CM_PortDisposeFn   PortDispose;
    CM_PktInitFn       PktInit;
    CM_PktAddFn        PktAdd;
    CM_GetStrPropFn    GetStrProp;
    CF_StrCreateFn     StrCreate;
    CF_StrGetCStrFn    StrGetCStr;
    CF_ReleaseFn       Release;
    CF_RLGetCurrentFn  RLGetCurrent;
    CF_RLRunFn         RLRun;
    CF_RLRunInModeFn   RLRunInMode;
    CF_RLStopFn        RLStop;
    CF_RLAddTimerFn    RLAddTimer;
    CF_RLTimerCreateFn RLTimerCreate;
    CF_AbsTimeGetCurrentFn AbsTimeGetCurrent;
    CFStringRef        rl_default_mode;
    CFStringRef        prop_name;
} cm_api;

static t_bool midi_load_coremidi(void)
{
    void *sym;
    if (cm_api.loaded)
        return TRUE;
    ip22_midi.cm_handle = dlopen("/System/Library/Frameworks/CoreMIDI.framework/CoreMIDI", RTLD_LAZY);
    ip22_midi.cf_handle = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", RTLD_LAZY);
    if (ip22_midi.cm_handle == NULL || ip22_midi.cf_handle == NULL)
        return FALSE;

#define CM_SYM(h, dst, name) do { \
    sym = dlsym((h), (name)); \
    if (sym == NULL) return FALSE; \
    memcpy(&(dst), &sym, sizeof(dst)); \
} while (0)

    CM_SYM(ip22_midi.cm_handle, cm_api.ClientCreate,  "MIDIClientCreate");
    CM_SYM(ip22_midi.cm_handle, cm_api.ClientDispose, "MIDIClientDispose");
    CM_SYM(ip22_midi.cm_handle, cm_api.SourceCreate,  "MIDISourceCreate");
    CM_SYM(ip22_midi.cm_handle, cm_api.DestCreate,    "MIDIDestinationCreate");
    CM_SYM(ip22_midi.cm_handle, cm_api.OutPortCreate, "MIDIOutputPortCreate");
    CM_SYM(ip22_midi.cm_handle, cm_api.Send,          "MIDISend");
    CM_SYM(ip22_midi.cm_handle, cm_api.Received,      "MIDIReceived");
    CM_SYM(ip22_midi.cm_handle, cm_api.GetNumDests,   "MIDIGetNumberOfDestinations");
    CM_SYM(ip22_midi.cm_handle, cm_api.GetDest,       "MIDIGetDestination");
    CM_SYM(ip22_midi.cm_handle, cm_api.GetNumSrcs,    "MIDIGetNumberOfSources");
    CM_SYM(ip22_midi.cm_handle, cm_api.GetSrc,        "MIDIGetSource");
    CM_SYM(ip22_midi.cm_handle, cm_api.EndDispose,    "MIDIEndpointDispose");
    CM_SYM(ip22_midi.cm_handle, cm_api.PortDispose,   "MIDIPortDispose");
    CM_SYM(ip22_midi.cm_handle, cm_api.PktInit,       "MIDIPacketListInit");
    CM_SYM(ip22_midi.cm_handle, cm_api.PktAdd,        "MIDIPacketListAdd");
    CM_SYM(ip22_midi.cm_handle, cm_api.GetStrProp,    "MIDIObjectGetStringProperty");
    CM_SYM(ip22_midi.cf_handle, cm_api.StrCreate,     "CFStringCreateWithCString");
    CM_SYM(ip22_midi.cf_handle, cm_api.StrGetCStr,    "CFStringGetCString");
    CM_SYM(ip22_midi.cf_handle, cm_api.Release,       "CFRelease");
    CM_SYM(ip22_midi.cf_handle, cm_api.RLGetCurrent,  "CFRunLoopGetCurrent");
    CM_SYM(ip22_midi.cf_handle, cm_api.RLRun,         "CFRunLoopRun");
    CM_SYM(ip22_midi.cf_handle, cm_api.RLRunInMode,   "CFRunLoopRunInMode");
    CM_SYM(ip22_midi.cf_handle, cm_api.RLStop,        "CFRunLoopStop");
    CM_SYM(ip22_midi.cf_handle, cm_api.RLAddTimer,    "CFRunLoopAddTimer");
    CM_SYM(ip22_midi.cf_handle, cm_api.RLTimerCreate, "CFRunLoopTimerCreate");
    CM_SYM(ip22_midi.cf_handle, cm_api.AbsTimeGetCurrent, "CFAbsoluteTimeGetCurrent");
    {
        CFStringRef *pmode = (CFStringRef *)dlsym(ip22_midi.cf_handle, "kCFRunLoopDefaultMode");
        if (pmode == NULL || *pmode == NULL)
            return FALSE;
        cm_api.rl_default_mode = *pmode;
    }
#undef CM_SYM
    cm_api.prop_name = cm_api.StrCreate(NULL, "name", kCFStringEncodingUTF8);
    cm_api.loaded = TRUE;
    return TRUE;
}

static void midi_get_endpoint_name(MIDIEndpointRef ep, char *out, size_t out_sz)
{
    CFStringRef s = NULL;
    out[0] = '\0';
    if (cm_api.loaded && cm_api.GetStrProp(ep, cm_api.prop_name, &s) == noErr && s != NULL) {
        cm_api.StrGetCStr(s, out, (CFIndex)out_sz, kCFStringEncodingUTF8);
        cm_api.Release(s);
    }
    if (out[0] == '\0')
        snprintf(out, out_sz, "(unnamed)");
}

static void midi_coremidi_read_proc(const MIDIPacketList *pktlist, void *readProcRefCon, void *srcConnRefCon);

static void midi_coremidi_notify_proc(const MIDINotification *msg, void *refCon)
{
    (void)msg; (void)refCon;
}

static void midi_coremidi_keepalive_cb(CFRunLoopTimerRef timer, void *info)
{
    (void)timer; (void)info;
}

static void *midi_coremidi_thread(void *arg)
{
    CFStringRef cname, sname, dname, pname;
    CFRunLoopTimerRef timer;
    OSStatus st = noErr;
    int attempt;
    (void)arg;

    pthread_mutex_lock(&ip22_midi.cm_init_lock);
    ip22_midi.cm_runloop = cm_api.RLGetCurrent();
    ip22_midi.cm_stop_req = FALSE;
    pthread_mutex_unlock(&ip22_midi.cm_init_lock);
    timer = cm_api.RLTimerCreate(NULL, cm_api.AbsTimeGetCurrent() + 0.25,
                                 0.25, 0, 0, midi_coremidi_keepalive_cb, NULL);
    if (timer != NULL) {
        cm_api.RLAddTimer(ip22_midi.cm_runloop, timer, cm_api.rl_default_mode);
        cm_api.Release(timer);
    }
    cm_api.RLRunInMode(cm_api.rl_default_mode, 0.01, false);

    cname = cm_api.StrCreate(NULL, "SGI Indy (SIMH)", kCFStringEncodingUTF8);
    for (attempt = 0; attempt < 3; attempt++) {
        st = cm_api.ClientCreate(cname, midi_coremidi_notify_proc, NULL, &ip22_midi.client);
        if (st == noErr || (st != -304 && st != -10833))
            break;
        usleep(150000);
    }
    cm_api.Release(cname);

    if (st == noErr) {
        sname = cm_api.StrCreate(NULL, "SGI Indy MIDI Out", kCFStringEncodingUTF8);
        dname = cm_api.StrCreate(NULL, "SGI Indy MIDI In", kCFStringEncodingUTF8);
        if (cm_api.SourceCreate(ip22_midi.client, sname, &ip22_midi.v_src) != noErr)
            sim_printf("MIDI: MIDISourceCreate failed\n");
        if (cm_api.DestCreate(ip22_midi.client, dname, midi_coremidi_read_proc, NULL, &ip22_midi.v_dst) != noErr)
            sim_printf("MIDI: MIDIDestinationCreate failed\n");
        cm_api.Release(sname);
        cm_api.Release(dname);

        if (ip22_midi.cm_target_spec[0] != '\0') {
            const char *spec = ip22_midi.cm_target_spec;
            ItemCount n = cm_api.GetNumDests();
            ItemCount i;
            char *endp = NULL;
            long idx = strtol(spec, &endp, 10);
            if (*endp == '\0' && idx >= 0 && (ItemCount)idx < n) {
                ip22_midi.target_dst = cm_api.GetDest((ItemCount)idx);
                midi_get_endpoint_name(ip22_midi.target_dst, ip22_midi.target_name, sizeof(ip22_midi.target_name));
            } else {
                for (i = 0; i < n; i++) {
                    MIDIEndpointRef ep = cm_api.GetDest(i);
                    char epname[128];
                    midi_get_endpoint_name(ep, epname, sizeof(epname));
                    if (strstr(epname, spec) != NULL) {
                        ip22_midi.target_dst = ep;
                        snprintf(ip22_midi.target_name, sizeof(ip22_midi.target_name), "%s", epname);
                        break;
                    }
                }
            }
            if (ip22_midi.target_dst != 0) {
                pname = cm_api.StrCreate(NULL, "SGI Indy Out Port", kCFStringEncodingUTF8);
                cm_api.OutPortCreate(ip22_midi.client, pname, &ip22_midi.out_port);
                cm_api.Release(pname);
            }
        }
    }

    pthread_mutex_lock(&ip22_midi.cm_init_lock);
    ip22_midi.cm_init_status = st;
    ip22_midi.cm_init_done = TRUE;
    pthread_cond_signal(&ip22_midi.cm_init_cond);
    pthread_mutex_unlock(&ip22_midi.cm_init_lock);

    if (st == noErr) {
        for (;;) {
            t_bool stop_now;
            pthread_mutex_lock(&ip22_midi.cm_init_lock);
            stop_now = ip22_midi.cm_stop_req;
            pthread_mutex_unlock(&ip22_midi.cm_init_lock);
            if (stop_now)
                break;
            cm_api.RLRunInMode(cm_api.rl_default_mode, 0.25, false);
        }
        if (ip22_midi.out_port != 0) { cm_api.PortDispose(ip22_midi.out_port); ip22_midi.out_port = 0; }
        if (ip22_midi.v_src != 0)    { cm_api.EndDispose(ip22_midi.v_src);     ip22_midi.v_src = 0; }
        if (ip22_midi.v_dst != 0)    { cm_api.EndDispose(ip22_midi.v_dst);     ip22_midi.v_dst = 0; }
        if (ip22_midi.client != 0)   { cm_api.ClientDispose(ip22_midi.client); ip22_midi.client = 0; }
    }
    pthread_mutex_lock(&ip22_midi.cm_init_lock);
    ip22_midi.cm_runloop = NULL;
    pthread_mutex_unlock(&ip22_midi.cm_init_lock);
    return NULL;
}

static void midi_coremidi_read_proc(const MIDIPacketList *pktlist, void *readProcRefCon, void *srcConnRefCon)
{
    const MIDIPacket *pkt;
    UInt32 i;
    (void)readProcRefCon; (void)srcConnRefCon;
    if (pktlist == NULL)
        return;
    /* CoreMIDI callback runs on a realtime audio thread: never call sim_debug() here. */
    pkt = &pktlist->packet[0];
    for (i = 0; i < pktlist->numPackets; i++) {
        if (pkt->length > 0u) {
            midi_rx_push_raw(pkt->data, pkt->length);
            if (ip22_midi.lock_init)
                pthread_mutex_lock(&ip22_midi.rx_lock);
            ip22_midi.rx_msgs++;
            if (ip22_midi.lock_init)
                pthread_mutex_unlock(&ip22_midi.rx_lock);
        }
        pkt = MIDIPacketNext(pkt);
    }
}

static void midi_coremidi_send_msg(const uint8 *buf, uint32 len)
{
    union {
        MIDIPacketList plist;
        t_uint64 align64[64];
    } pkt_storage;
    MIDIPacketList *plist = &pkt_storage.plist;
    MIDIPacket *pkt;
    if (!cm_api.loaded || len == 0u || len > 256u)
        return;
    pkt = cm_api.PktInit(plist);
    if (pkt == NULL)
        return;
    pkt = cm_api.PktAdd(plist, sizeof(pkt_storage), pkt, 0, len, buf);
    if (pkt == NULL)
        return;
    if (ip22_midi.v_src != 0)
        cm_api.Received(ip22_midi.v_src, plist);
    if (ip22_midi.out_port != 0 && ip22_midi.target_dst != 0)
        cm_api.Send(ip22_midi.out_port, ip22_midi.target_dst, plist);
}
#endif /* __APPLE__ */

static void midi_emit_message(const uint8 *buf, uint32 len)
{
    if (len == 0u)
        return;
    ip22_midi.tx_msgs++;
    midi_log_msg("TX", buf, len);
    if (ip22_midi.mode == MIDI_MODE_FILE && ip22_midi.fp != NULL) {
        fflush(ip22_midi.fp);
    }
#if defined(__APPLE__)
    else if (ip22_midi.mode == MIDI_MODE_COREMIDI) {
        midi_coremidi_send_msg(buf, len);
    }
#endif
}

static uint32 midi_expected_len(uint8 status)
{
    if (status < 0x80u)
        return 0u;
    if (status < 0xC0u) return 3u; /* 8n, 9n, An, Bn */
    if (status < 0xE0u) return 2u; /* Cn, Dn */
    if (status < 0xF0u) return 3u; /* En */
    switch (status) {
    case 0xF1u: case 0xF3u: return 2u;
    case 0xF2u:             return 3u;
    case 0xF6u:             return 1u;
    default:                return 1u;
    }
}

void ip22_midi_tx_byte(uint8 b)
{
    ip22_midi.tx_bytes++;
    if (ip22_midi.mode == MIDI_MODE_LOOPBACK) {
        midi_rx_push_raw(&b, 1u);
    } else if (ip22_midi.mode == MIDI_MODE_FILE && ip22_midi.fp != NULL) {
        fputc(b, ip22_midi.fp);
    }

    if (b >= 0xF8u) {
        /* System Realtime: 1-byte immediate, preserves running status */
        midi_emit_message(&b, 1u);
        return;
    }

    if (b == 0xF0u) {
        ip22_midi.in_sysex = TRUE;
        ip22_midi.run_status = 0u;
        ip22_midi.msg_buf[0] = b;
        ip22_midi.msg_len = 1u;
        ip22_midi.msg_expected = 0u;
        return;
    }

    if (b == 0xF7u) {
        if (ip22_midi.in_sysex) {
            if (ip22_midi.msg_len < IP22_MIDI_MSG_MAX)
                ip22_midi.msg_buf[ip22_midi.msg_len++] = b;
            midi_emit_message(ip22_midi.msg_buf, ip22_midi.msg_len);
            ip22_midi.in_sysex = FALSE;
            ip22_midi.msg_len = 0u;
        }
        return;
    }

    if (b >= 0x80u) {
        ip22_midi.in_sysex = FALSE;
        ip22_midi.run_status = (b < 0xF0u) ? b : 0u;
        ip22_midi.msg_buf[0] = b;
        ip22_midi.msg_len = 1u;
        ip22_midi.msg_expected = midi_expected_len(b);
        if (ip22_midi.msg_len >= ip22_midi.msg_expected) {
            midi_emit_message(ip22_midi.msg_buf, ip22_midi.msg_len);
            ip22_midi.msg_len = 0u;
        }
        return;
    }

    /* Data byte (0x00..0x7F) */
    if (ip22_midi.in_sysex) {
        if (ip22_midi.msg_len < IP22_MIDI_MSG_MAX)
            ip22_midi.msg_buf[ip22_midi.msg_len++] = b;
        if (ip22_midi.msg_len >= IP22_MIDI_MSG_MAX) {
            midi_emit_message(ip22_midi.msg_buf, ip22_midi.msg_len);
            ip22_midi.msg_len = 0u;
        }
        return;
    }

    if (ip22_midi.msg_len == 0u) {
        if (ip22_midi.run_status == 0u)
            return;
        ip22_midi.msg_buf[0] = ip22_midi.run_status;
        ip22_midi.msg_len = 1u;
        ip22_midi.msg_expected = midi_expected_len(ip22_midi.run_status);
    }
    if (ip22_midi.msg_len < IP22_MIDI_MSG_MAX)
        ip22_midi.msg_buf[ip22_midi.msg_len++] = b;
    if (ip22_midi.msg_len >= ip22_midi.msg_expected) {
        midi_emit_message(ip22_midi.msg_buf, ip22_midi.msg_len);
        ip22_midi.msg_len = 0u;
    }
}

static t_stat midi_reset(DEVICE *dptr)
{
    (void)dptr;
    ip22_midi.run_status = 0u;
    ip22_midi.msg_len = 0u;
    ip22_midi.msg_expected = 0u;
    ip22_midi.in_sysex = FALSE;
#if defined(__APPLE__)
    if (ip22_midi.lock_init)
        pthread_mutex_lock(&ip22_midi.rx_lock);
#endif
    ip22_midi.rx_head = 0u;
    ip22_midi.rx_tail = 0u;
    ip22_midi.rx_cnt = 0u;
#if defined(__APPLE__)
    if (ip22_midi.lock_init)
        pthread_mutex_unlock(&ip22_midi.rx_lock);
#endif
    return SCPE_OK;
}

static t_stat midi_detach(UNIT *uptr)
{
    if (!(uptr->flags & UNIT_ATT))
        return SCPE_OK;
    if (ip22_midi.fp != NULL) {
        fclose(ip22_midi.fp);
        ip22_midi.fp = NULL;
    }
#if defined(__APPLE__)
    if (ip22_midi.mode == MIDI_MODE_COREMIDI && cm_api.loaded) {
        if (ip22_midi.cm_thread_running) {
            CFRunLoopRef rl = NULL;
            if (ip22_midi.cm_init_lock_init) {
                pthread_mutex_lock(&ip22_midi.cm_init_lock);
                ip22_midi.cm_stop_req = TRUE;
                rl = ip22_midi.cm_runloop;
                pthread_mutex_unlock(&ip22_midi.cm_init_lock);
            }
            if (rl != NULL)
                cm_api.RLStop(rl);
            pthread_join(ip22_midi.cm_thread, NULL);
            ip22_midi.cm_thread_running = FALSE;
        }
        ip22_midi.target_dst = 0;
        ip22_midi.target_name[0] = '\0';
        ip22_midi.cm_target_spec[0] = '\0';
    }
#endif
    free(uptr->filename);
    uptr->filename = NULL;
    uptr->flags &= ~UNIT_ATT;
    ip22_midi.mode = MIDI_MODE_NONE;
    return SCPE_OK;
}

static t_stat midi_attach(UNIT *uptr, CONST char *cptr)
{
    if (cptr == NULL || *cptr == '\0')
        return SCPE_ARG;
    midi_detach(uptr);
    midi_reset(&midi_dev);

    if (sim_strncasecmp(cptr, "LOOPBACK", 8) == 0 && cptr[8] == '\0') {
        ip22_midi.mode = MIDI_MODE_LOOPBACK;
        uptr->filename = strdup("LOOPBACK");
        uptr->flags |= UNIT_ATT;
        return SCPE_OK;
    }

    if (sim_strncasecmp(cptr, "FILE:", 5) == 0 && cptr[5] != '\0') {
        ip22_midi.fp = fopen(cptr + 5, "wb");
        if (ip22_midi.fp == NULL)
            return SCPE_OPENERR;
        ip22_midi.mode = MIDI_MODE_FILE;
        uptr->filename = strdup(cptr);
        uptr->flags |= UNIT_ATT;
        return SCPE_OK;
    }

    if (sim_strncasecmp(cptr, "COREMIDI", 8) == 0 &&
        (cptr[8] == '\0' || cptr[8] == ':')) {
#if defined(__APPLE__)
        OSStatus st;
        if (!ip22_midi.lock_init) {
            pthread_mutex_init(&ip22_midi.rx_lock, NULL);
            ip22_midi.lock_init = TRUE;
        }
        if (!ip22_midi.cm_init_lock_init) {
            pthread_mutex_init(&ip22_midi.cm_init_lock, NULL);
            pthread_cond_init(&ip22_midi.cm_init_cond, NULL);
            ip22_midi.cm_init_lock_init = TRUE;
        }
        if (!midi_load_coremidi()) {
            sim_printf("MIDI: Failed to load CoreMIDI.framework\n");
            return SCPE_OPENERR;
        }
        ip22_midi.cm_target_spec[0] = '\0';
        if (cptr[8] == ':' && cptr[9] != '\0')
            snprintf(ip22_midi.cm_target_spec, sizeof(ip22_midi.cm_target_spec), "%s", cptr + 9);

        pthread_mutex_lock(&ip22_midi.cm_init_lock);
        ip22_midi.cm_init_done = FALSE;
        ip22_midi.cm_init_status = noErr;
        if (pthread_create(&ip22_midi.cm_thread, NULL, midi_coremidi_thread, NULL) != 0) {
            pthread_mutex_unlock(&ip22_midi.cm_init_lock);
            sim_printf("MIDI: Failed to start CoreMIDI thread\n");
            return SCPE_OPENERR;
        }
        ip22_midi.cm_thread_running = TRUE;
        while (!ip22_midi.cm_init_done)
            pthread_cond_wait(&ip22_midi.cm_init_cond, &ip22_midi.cm_init_lock);
        st = ip22_midi.cm_init_status;
        pthread_mutex_unlock(&ip22_midi.cm_init_lock);

        if (st != noErr) {
            pthread_join(ip22_midi.cm_thread, NULL);
            ip22_midi.cm_thread_running = FALSE;
            sim_printf("MIDI: MIDIClientCreate failed (OSStatus=%d); try 'killall MIDIServer' if CoreMIDI is unresponsive\n", (int)st);
            return SCPE_OPENERR;
        }
        if (ip22_midi.cm_target_spec[0] != '\0') {
            if (ip22_midi.target_dst != 0)
                sim_printf("MIDI: Connected output to CoreMIDI destination '%s'\n", ip22_midi.target_name);
            else
                sim_printf("MIDI: CoreMIDI destination '%s' not found (virtual ports still active)\n", ip22_midi.cm_target_spec);
        } else {
            sim_printf("MIDI: CoreMIDI ready ('SGI Indy MIDI Out' / 'SGI Indy MIDI In')\n");
        }
        ip22_midi.mode = MIDI_MODE_COREMIDI;
        uptr->filename = strdup(cptr);
        uptr->flags |= UNIT_ATT;
        return SCPE_OK;
#else
        sim_printf("MIDI: COREMIDI is only available on macOS; use LOOPBACK or FILE:<path>\n");
        return SCPE_NOFNC;
#endif
    }

    return SCPE_ARG;
}

static t_stat midi_show_status(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    const char *mname = "DETACHED";
    (void)uptr; (void)val; (void)desc;
    if (ip22_midi.mode == MIDI_MODE_COREMIDI)      mname = "COREMIDI";
    else if (ip22_midi.mode == MIDI_MODE_LOOPBACK) mname = "LOOPBACK";
    else if (ip22_midi.mode == MIDI_MODE_FILE)     mname = "FILE";
    fprintf(st, "%s (TX: %u bytes / %u msgs, RX: %u bytes / %u msgs)",
            mname, ip22_midi.tx_bytes, ip22_midi.tx_msgs,
            ip22_midi.rx_bytes, ip22_midi.rx_msgs);
#if defined(__APPLE__)
    if (ip22_midi.mode == MIDI_MODE_COREMIDI && ip22_midi.target_name[0] != '\0')
        fprintf(st, "\n\tTarget Destination: %s", ip22_midi.target_name);
    if (midi_load_coremidi()) {
        ItemCount nd = cm_api.GetNumDests();
        ItemCount i;
        if (nd > 0u) {
            fprintf(st, "\n\tCoreMIDI Destinations:");
            for (i = 0; i < nd; i++) {
                char nm[128];
                midi_get_endpoint_name(cm_api.GetDest(i), nm, sizeof(nm));
                fprintf(st, "\n\t  [%lu] %s", (unsigned long)i, nm);
            }
        }
    }
#endif
    return SCPE_OK;
}

#endif /* IP22_MIDI_H */
