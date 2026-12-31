/* simhclip_win32.c: Clean-room SIMHCLIP v1 Win32 guest clipboard daemon
 *
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Compatible with Windows 95, Windows 98 SE, Windows NT 4.0, and Windows 2000+
 * (pure Win32 CF_TEXT + Winsock 1.1 wsock32.lib, zero console window, no
 * Win2K-only HWND_MESSAGE dependency).
 *
 * Build examples:
 *   MSVC 6+: cl /O2 /W3 simhclip_win32.c user32.lib wsock32.lib /link /SUBSYSTEM:WINDOWS
 *   MinGW:   i686-w64-mingw32-gcc -O2 -Wall -mwindows simhclip_win32.c -lwsock32 -o simhclip.exe
 *
 * Override host endpoint with SIMHCLIP_HOST (default 10.0.2.2) and
 * SIMHCLIP_PORT (default 19520).
 */

#define WIN32_LEAN_AND_MEAN
#include <winsock.h>
#include <windows.h>
#include <stdlib.h>
#include <string.h>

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
#define SCLP_TIMER_ID    1u
#define SCLP_TIMER_MS    300u

static SOCKET g_sock = INVALID_SOCKET;
static HWND g_next_viewer = NULL;
static int g_setting_clip = 0;
static unsigned long g_host_seq = 0;
static int g_have_host_seq = 0;
static unsigned long g_last_hash = 2166136261u;
static unsigned long g_tx_id = 1;
static unsigned char g_text[SCLP_MAX_BYTES + 1u];
static unsigned int g_text_len = 0;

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

static int udp_rpc(SOCKET s, const unsigned char *req, int rlen,
                   unsigned char *resp, int rcap)
{
    fd_set rfds;
    struct timeval tv;
    int n;
    if (s == INVALID_SOCKET)
        return -1;
    if (send(s, (const char *)req, rlen, 0) != rlen)
        return -1;
    FD_ZERO(&rfds);
    FD_SET(s, &rfds);
    tv.tv_sec = 0;
    tv.tv_usec = 200000;
    if (select(0, &rfds, NULL, NULL, &tv) <= 0)
        return -1;
    n = recv(s, (char *)resp, rcap, 0);
    if (n < (int)SCLP_HDR_LEN)
        return -1;
    if (rd_be32(resp) != SCLP_MAGIC || resp[4] != SCLP_VER || resp[5] != SCLP_OP_ACK)
        return -1;
    return n;
}

static int sclp_poll(SOCKET s, unsigned long *seq_out, unsigned int *len_out)
{
    unsigned char req[SCLP_HDR_LEN];
    unsigned char resp[SCLP_HDR_LEN + 16];
    build_hdr(req, SCLP_OP_POLL, 0, 0, 0, 0);
    if (udp_rpc(s, req, (int)sizeof(req), resp, (int)sizeof(resp)) < (int)SCLP_HDR_LEN)
        return -1;
    *seq_out = rd_be32(resp + 8);
    *len_out = rd_be16(resp + 14);
    return 0;
}

static int sclp_get(SOCKET s, unsigned long seq, unsigned int total_len)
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
        n = udp_rpc(s, req, (int)sizeof(req), resp, (int)sizeof(resp));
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

static int sclp_set(SOCKET s, const unsigned char *data, unsigned int len)
{
    unsigned int off = 0;
    unsigned long tx = g_tx_id++;
    if (len > SCLP_MAX_BYTES)
        len = SCLP_MAX_BYTES;
    if (len == 0) {
        unsigned char req[SCLP_HDR_LEN];
        unsigned char resp[SCLP_HDR_LEN + 16];
        build_hdr(req, SCLP_OP_SET, SCLP_FLAG_FINAL, tx, 0, 0);
        return udp_rpc(s, req, (int)sizeof(req), resp, (int)sizeof(resp)) >= (int)SCLP_HDR_LEN ? 0 : -1;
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
        if (udp_rpc(s, req, (int)(SCLP_HDR_LEN + chunk), resp, (int)sizeof(resp)) < (int)SCLP_HDR_LEN)
            return -1;
        off += chunk;
    }
    return 0;
}

/* Convert CRLF/CR -> LF for canonical SIMHCLIP wire format. */
static unsigned int crlf_to_lf(unsigned char *dst, unsigned int cap, const char *src)
{
    unsigned int out = 0;
    unsigned int limit = (cap > 0u) ? (cap - 1u) : 0u;
    const unsigned char *p = (const unsigned char *)src;
    while (*p && out < limit) {
        if (*p == '\r') {
            if (p[1] == '\n')
                p++;
            dst[out++] = '\n';
        } else {
            dst[out++] = *p;
        }
        p++;
    }
    if (cap > 0u)
        dst[out] = 0;
    return out;
}

static void push_guest_clipboard(HWND hwnd)
{
    HANDLE hData;
    const char *src;
    unsigned int nlen;
    unsigned long h;

    if (!IsClipboardFormatAvailable(CF_TEXT))
        return;
    if (!OpenClipboard(hwnd))
        return;
    hData = GetClipboardData(CF_TEXT);
    if (hData) {
        src = (const char *)GlobalLock(hData);
        if (src) {
            nlen = crlf_to_lf(g_text, sizeof(g_text), src);
            GlobalUnlock(hData);
            g_text_len = nlen;
            h = fnv1a(g_text, g_text_len);
            if (h != g_last_hash) {
                g_last_hash = h;
                (void)sclp_set(g_sock, g_text, g_text_len);
            }
        }
    }
    CloseClipboard();
}

static void apply_host_clipboard(HWND hwnd)
{
    unsigned int i, crlf_len = 0;
    HGLOBAL hMem;
    char *dst;

    for (i = 0; i < g_text_len; i++) {
        if (g_text[i] == '\n')
            crlf_len += 2;
        else
            crlf_len += 1;
    }
    hMem = GlobalAlloc(GMEM_MOVEABLE, crlf_len + 1u);
    if (!hMem)
        return;
    dst = (char *)GlobalLock(hMem);
    if (!dst) {
        GlobalFree(hMem);
        return;
    }
    for (i = 0; i < g_text_len; i++) {
        if (g_text[i] == '\n') {
            *dst++ = '\r';
            *dst++ = '\n';
        } else {
            *dst++ = (char)g_text[i];
        }
    }
    *dst = '\0';
    GlobalUnlock(hMem);

    if (!OpenClipboard(hwnd)) {
        GlobalFree(hMem);
        return;
    }
    g_setting_clip = 1;
    EmptyClipboard();
    if (!SetClipboardData(CF_TEXT, hMem))
        GlobalFree(hMem);
    CloseClipboard();
    g_setting_clip = 0;
}

static LRESULT CALLBACK clip_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        g_next_viewer = SetClipboardViewer(hwnd);
        SetTimer(hwnd, SCLP_TIMER_ID, SCLP_TIMER_MS, NULL);
        return 0;

    case WM_CHANGECBCHAIN:
        if ((HWND)wp == g_next_viewer)
            g_next_viewer = (HWND)lp;
        else if (g_next_viewer)
            SendMessage(g_next_viewer, msg, wp, lp);
        return 0;

    case WM_DRAWCLIPBOARD:
        if (!g_setting_clip)
            push_guest_clipboard(hwnd);
        if (g_next_viewer)
            SendMessage(g_next_viewer, msg, wp, lp);
        return 0;

    case WM_TIMER:
        if (wp == SCLP_TIMER_ID) {
            unsigned long seq = 0;
            unsigned int len = 0;
            if (sclp_poll(g_sock, &seq, &len) == 0) {
                if (!g_have_host_seq || seq != g_host_seq) {
                    g_have_host_seq = 1;
                    g_host_seq = seq;
                    if (len > 0 && sclp_get(g_sock, seq, len) == 0)
                        apply_host_clipboard(hwnd);
                }
            }
        }
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd, SCLP_TIMER_ID);
        ChangeClipboardChain(hwnd, g_next_viewer);
        PostQuitMessage(0);
        return 0;

    default:
        return DefWindowProcA(hwnd, msg, wp, lp);
    }
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR lpCmd, int nShow)
{
    WSADATA wsa;
    struct sockaddr_in sin;
    WNDCLASSA wc;
    HWND hwnd;
    MSG msg;
    HANDLE hMutex;
    char host_buf[64];
    char port_buf[16];
    const char *host = "10.0.2.2";
    int port = 19520;
    unsigned long addr;

    (void)hPrev;
    (void)lpCmd;
    (void)nShow;

    hMutex = CreateMutexA(NULL, FALSE, "SimhClipWin32Mutex");
    if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(hMutex);
        return 0;
    }

    if (GetEnvironmentVariableA("SIMHCLIP_HOST", host_buf, sizeof(host_buf)) > 0)
        host = host_buf;
    if (GetEnvironmentVariableA("SIMHCLIP_PORT", port_buf, sizeof(port_buf)) > 0) {
        int p = atoi(port_buf);
        if (p > 0 && p <= 65535)
            port = p;
    }

    if (WSAStartup(MAKEWORD(1, 1), &wsa) != 0)
        return 1;

    g_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (g_sock == INVALID_SOCKET) {
        WSACleanup();
        return 1;
    }
    addr = inet_addr(host);
    if (addr == INADDR_NONE) {
        closesocket(g_sock);
        WSACleanup();
        return 1;
    }
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons((unsigned short)port);
    sin.sin_addr.s_addr = addr;
    if (connect(g_sock, (struct sockaddr *)&sin, sizeof(sin)) != 0) {
        closesocket(g_sock);
        WSACleanup();
        return 1;
    }

    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = clip_wnd_proc;
    wc.hInstance = hInst;
    wc.lpszClassName = "SimhClipWin32Class";
    if (!RegisterClassA(&wc)) {
        closesocket(g_sock);
        WSACleanup();
        return 1;
    }

    /* Use a regular hidden window (not Win2K+ HWND_MESSAGE) for Win95/98/NT4 support. */
    hwnd = CreateWindowA("SimhClipWin32Class", "simhclip", WS_OVERLAPPED,
                         0, 0, 0, 0, NULL, NULL, hInst, NULL);
    if (!hwnd) {
        closesocket(g_sock);
        WSACleanup();
        return 1;
    }

    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }

    closesocket(g_sock);
    WSACleanup();
    if (hMutex)
        CloseHandle(hMutex);
    return 0;
}
