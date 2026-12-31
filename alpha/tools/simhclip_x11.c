/* simhclip_x11.c: Clean-room SIMHCLIP v1 X11 guest clipboard daemon
 *
 * Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Compiles with zero third-party dependencies:
 *   Linux / NetBSD / OpenBSD / FreeBSD / Tru64:
 *     cc -O2 simhclip_x11.c -lX11 -o simhclip
 *   Solaris 8/9/10:
 *     cc -O2 simhclip_x11.c -lX11 -lsocket -lnsl -o simhclip
 *
 * Override host endpoint with SIMHCLIP_HOST (default 10.0.2.2) and
 * SIMHCLIP_PORT (default 19520).
 */

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>

#define SCLP_MAGIC       0x53434C50u
#define SCLP_VER         1u
#define SCLP_OP_POLL     1u
#define SCLP_OP_GET      2u
#define SCLP_OP_SET      3u
#define SCLP_OP_ACK      4u
#define SCLP_FLAG_FINAL  1u
#define SCLP_HDR_LEN     16u
#define SCLP_MAX_CHUNK   1024u
#define SCLP_MAX_BYTES   65535u

static unsigned long g_host_seq = 0;
static int g_have_host_seq = 0;
static unsigned long g_last_hash = 2166136261u;
static unsigned char g_text[SCLP_MAX_BYTES + 1u];
static unsigned int g_text_len = 0;
static unsigned long g_tx_id = 1;
static int g_we_own_clip = 0;

static unsigned int rd_be16(const unsigned char *p)
{
    return ((unsigned int)p[0] << 8) | (unsigned int)p[1];
}

static unsigned long rd_be32(const unsigned char *p)
{
    return ((unsigned long)p[0] << 24) |
           ((unsigned long)p[1] << 16) |
           ((unsigned long)p[2] << 8)  |
           (unsigned long)p[3];
}

static void wr_be16(unsigned char *p, unsigned int v)
{
    p[0] = (unsigned char)((v >> 8) & 0xFFu);
    p[1] = (unsigned char)(v & 0xFFu);
}

static void wr_be32(unsigned char *p, unsigned long v)
{
    p[0] = (unsigned char)((v >> 24) & 0xFFu);
    p[1] = (unsigned char)((v >> 16) & 0xFFu);
    p[2] = (unsigned char)((v >> 8) & 0xFFu);
    p[3] = (unsigned char)(v & 0xFFu);
}

static unsigned long fnv1a(const unsigned char *data, unsigned int len)
{
    unsigned long h = 2166136261u;
    unsigned int i;
    for (i = 0; i < len; i++) {
        h ^= (unsigned long)data[i];
        h = (h * 16777619u) & 0xFFFFFFFFu;
    }
    return h;
}

static int udp_rpc(int fd, const unsigned char *req, size_t rlen,
                   unsigned char *resp, size_t rcap)
{
    fd_set rfds;
    struct timeval tv;
    ssize_t n;
    if (send(fd, req, rlen, 0) != (ssize_t)rlen)
        return -1;
    FD_ZERO(&rfds);
    FD_SET(fd, &rfds);
    tv.tv_sec = 0;
    tv.tv_usec = 200000;
    if (select(fd + 1, &rfds, NULL, NULL, &tv) <= 0)
        return -1;
    n = recv(fd, resp, rcap, 0);
    if (n < (ssize_t)SCLP_HDR_LEN)
        return -1;
    if (rd_be32(resp) != SCLP_MAGIC || resp[4] != SCLP_VER || resp[5] != SCLP_OP_ACK)
        return -1;
    return (int)n;
}

static void build_hdr(unsigned char *buf, unsigned char op, unsigned int flags,
                      unsigned long seq, unsigned int off, unsigned int len)
{
    wr_be32(buf + 0, SCLP_MAGIC);
    buf[4] = SCLP_VER;
    buf[5] = op;
    wr_be16(buf + 6, flags);
    wr_be32(buf + 8, seq);
    wr_be16(buf + 12, off);
    wr_be16(buf + 14, len);
}

static int sclp_poll(int fd, unsigned long *seq_out, unsigned int *len_out)
{
    unsigned char req[SCLP_HDR_LEN];
    unsigned char resp[SCLP_HDR_LEN + 16];
    build_hdr(req, SCLP_OP_POLL, 0, 0, 0, 0);
    if (udp_rpc(fd, req, sizeof(req), resp, sizeof(resp)) < (int)SCLP_HDR_LEN)
        return -1;
    *seq_out = rd_be32(resp + 8);
    *len_out = rd_be16(resp + 14);
    return 0;
}

static int sclp_get(int fd, unsigned long seq, unsigned int total_len)
{
    unsigned int off = 0;
    if (total_len > SCLP_MAX_BYTES)
        total_len = SCLP_MAX_BYTES;
    while (off < total_len) {
        unsigned char req[SCLP_HDR_LEN];
        unsigned char resp[SCLP_HDR_LEN + SCLP_MAX_CHUNK];
        unsigned int want = total_len - off;
        unsigned int got;
        int n;
        if (want > SCLP_MAX_CHUNK)
            want = SCLP_MAX_CHUNK;
        build_hdr(req, SCLP_OP_GET, 0, seq, off, want);
        n = udp_rpc(fd, req, sizeof(req), resp, sizeof(resp));
        if (n < (int)SCLP_HDR_LEN)
            return -1;
        got = rd_be16(resp + 14);
        if (got == 0 || (int)(SCLP_HDR_LEN + got) > n || off + got > SCLP_MAX_BYTES)
            break;
        memcpy(g_text + off, resp + SCLP_HDR_LEN, got);
        off += got;
        if (rd_be16(resp + 6) & SCLP_FLAG_FINAL)
            break;
    }
    g_text[off] = 0;
    g_text_len = off;
    g_last_hash = fnv1a(g_text, g_text_len);
    return 0;
}

static int sclp_set(int fd, const unsigned char *data, unsigned int len)
{
    unsigned int off = 0;
    unsigned long tx = g_tx_id++;
    if (len > SCLP_MAX_BYTES)
        len = SCLP_MAX_BYTES;
    if (len == 0) {
        unsigned char req[SCLP_HDR_LEN];
        unsigned char resp[SCLP_HDR_LEN + 16];
        build_hdr(req, SCLP_OP_SET, SCLP_FLAG_FINAL, tx, 0, 0);
        return udp_rpc(fd, req, sizeof(req), resp, sizeof(resp)) >= (int)SCLP_HDR_LEN ? 0 : -1;
    }
    while (off < len) {
        unsigned char req[SCLP_HDR_LEN + SCLP_MAX_CHUNK];
        unsigned char resp[SCLP_HDR_LEN + 16];
        unsigned int chunk = len - off;
        unsigned int flags = 0;
        if (chunk > SCLP_MAX_CHUNK)
            chunk = SCLP_MAX_CHUNK;
        if (off + chunk >= len)
            flags = SCLP_FLAG_FINAL;
        build_hdr(req, SCLP_OP_SET, flags, tx, off, chunk);
        memcpy(req + SCLP_HDR_LEN, data + off, chunk);
        if (udp_rpc(fd, req, SCLP_HDR_LEN + chunk, resp, sizeof(resp)) < (int)SCLP_HDR_LEN)
            return -1;
        off += chunk;
    }
    return 0;
}

static void handle_selection_request(Display *dpy, const XSelectionRequestEvent *req,
                                     Atom atom_targets, Atom atom_utf8, Atom atom_text)
{
    XSelectionEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = SelectionNotify;
    ev.requestor = req->requestor;
    ev.selection = req->selection;
    ev.target = req->target;
    ev.time = req->time;
    ev.property = None;

    if (req->target == atom_targets) {
        Atom list[4];
        list[0] = atom_targets;
        list[1] = atom_utf8;
        list[2] = XA_STRING;
        list[3] = atom_text;
        XChangeProperty(dpy, req->requestor, req->property, XA_ATOM, 32,
                        PropModeReplace, (unsigned char *)list, 4);
        ev.property = req->property;
    } else if (req->target == atom_utf8 || req->target == XA_STRING || req->target == atom_text) {
        XChangeProperty(dpy, req->requestor, req->property, req->target, 8,
                        PropModeReplace, g_text, (int)g_text_len);
        ev.property = req->property;
    }
    XSendEvent(dpy, req->requestor, False, 0, (XEvent *)&ev);
    XFlush(dpy);
}

int main(void)
{
    const char *host = getenv("SIMHCLIP_HOST");
    const char *port_s = getenv("SIMHCLIP_PORT");
    int port = port_s ? atoi(port_s) : 19520;
    struct sockaddr_in sin;
    int fd, xfd, poll_tick = 0;
    Display *dpy;
    Window win;
    Atom atom_clip, atom_targets, atom_utf8, atom_text, atom_prop;

    if (!host || !*host)
        host = "10.0.2.2";
    fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        perror("socket");
        return 1;
    }
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, host, &sin.sin_addr) != 1) {
        fprintf(stderr, "simhclip: invalid host %s\n", host);
        return 1;
    }
    if (connect(fd, (struct sockaddr *)&sin, sizeof(sin)) < 0) {
        perror("connect");
        return 1;
    }

    dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "simhclip: cannot open X display\n");
        return 1;
    }
    win = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 0, 0, 1, 1, 0, 0, 0);
    atom_clip = XInternAtom(dpy, "CLIPBOARD", False);
    atom_targets = XInternAtom(dpy, "TARGETS", False);
    atom_utf8 = XInternAtom(dpy, "UTF8_STRING", False);
    atom_text = XInternAtom(dpy, "TEXT", False);
    atom_prop = XInternAtom(dpy, "SIMHCLIP_DATA", False);
    xfd = ConnectionNumber(dpy);

    for (;;) {
        fd_set rfds;
        struct timeval tv;
        FD_ZERO(&rfds);
        FD_SET(xfd, &rfds);
        tv.tv_sec = 0;
        tv.tv_usec = 300000;
        (void)select(xfd + 1, &rfds, NULL, NULL, &tv);

        while (XPending(dpy) > 0) {
            XEvent xev;
            XNextEvent(dpy, &xev);
            if (xev.type == SelectionRequest) {
                handle_selection_request(dpy, &xev.xselectionrequest,
                                         atom_targets, atom_utf8, atom_text);
            } else if (xev.type == SelectionClear) {
                if (xev.xselectionclear.selection == atom_clip)
                    g_we_own_clip = 0;
            } else if (xev.type == SelectionNotify) {
                if (xev.xselection.property == atom_prop) {
                    Atom actual_type;
                    int actual_fmt;
                    unsigned long nitems = 0, bytes_after = 0;
                    unsigned char *data = NULL;
                    if (XGetWindowProperty(dpy, win, atom_prop, 0, SCLP_MAX_BYTES / 4,
                                           True, AnyPropertyType, &actual_type,
                                           &actual_fmt, &nitems, &bytes_after,
                                           &data) == Success && data) {
                        unsigned int len = (unsigned int)nitems;
                        if (len > SCLP_MAX_BYTES)
                            len = SCLP_MAX_BYTES;
                        if (actual_fmt == 8 && len > 0) {
                            unsigned long h = fnv1a(data, len);
                            if (h != g_last_hash) {
                                memcpy(g_text, data, len);
                                g_text[len] = 0;
                                g_text_len = len;
                                g_last_hash = h;
                                (void)sclp_set(fd, g_text, g_text_len);
                            }
                        }
                        XFree(data);
                    }
                }
            }
        }

        /* Poll host clipboard every ~300 ms */
        {
            unsigned long seq = 0;
            unsigned int len = 0;
            if (sclp_poll(fd, &seq, &len) == 0) {
                if (!g_have_host_seq || seq != g_host_seq) {
                    g_have_host_seq = 1;
                    g_host_seq = seq;
                    if (len > 0 && sclp_get(fd, seq, len) == 0) {
                        XSetSelectionOwner(dpy, atom_clip, win, CurrentTime);
                        XSetSelectionOwner(dpy, XA_PRIMARY, win, CurrentTime);
                        g_we_own_clip = 1;
                        XFlush(dpy);
                    }
                }
            }
        }

        /* If another X11 client owns CLIPBOARD, sample it every ~600 ms */
        if (!g_we_own_clip && ((++poll_tick) & 1) == 0) {
            if (XGetSelectionOwner(dpy, atom_clip) != None) {
                XConvertSelection(dpy, atom_clip, atom_utf8, atom_prop, win, CurrentTime);
                XFlush(dpy);
            }
        }
    }
}
