/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * macOS AppKit menu bar for SIMH x86 SDL2 window.
 * Compiled only on Darwin; guarded internally by USE_SIM_VIDEO && HAVE_LIBSDL
 * so headless macOS builds remain completely free of AppKit calls.
 */

#include "x86_macos_menu.h"

#if defined(__APPLE__) && defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)

#import <AppKit/AppKit.h>
#include "sim_defs.h"
#include "sim_video.h"
#include "x86_icon_32bit.h"
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define X86_MENU_QSIZE 16

typedef struct {
    X86MenuAction act;
    char path[PATH_MAX];
} X86MenuEvent;

static pthread_mutex_t g_menu_lock = PTHREAD_MUTEX_INITIALIZER;
static X86MenuEvent g_menu_q[X86_MENU_QSIZE];
static unsigned g_menu_head = 0;
static unsigned g_menu_tail = 0;
static BOOL g_menu_installed = NO;
static atomic_int g_menu_ready = 0;
static char g_png_name[128] = "simh-x86-screenshot.png";
static char g_cd_label[64] = "IDE1";
static char g_fd_label[64] = "FD0";
static char g_hostfs_label[64] = "Z:";
static int g_has_cad = 1;
static int g_has_ctrl_esc = 1;
static int g_has_cd = 1;
static int g_has_fd = 1;
static int g_has_hostfs = 1;

static void menu_enqueue (X86MenuAction act, const char *path)
{
    pthread_mutex_lock (&g_menu_lock);
    unsigned next = (g_menu_head + 1u) % X86_MENU_QSIZE;
    if (next != g_menu_tail) {
        g_menu_q[g_menu_head].act = act;
        if (path && *path) {
            strncpy (g_menu_q[g_menu_head].path, path, PATH_MAX - 1);
            g_menu_q[g_menu_head].path[PATH_MAX - 1] = '\0';
        } else {
            g_menu_q[g_menu_head].path[0] = '\0';
        }
        g_menu_head = next;
    }
    pthread_mutex_unlock (&g_menu_lock);
}

int x86_macos_menu_pop (X86MenuAction *act, char *path_out, size_t path_sz)
{
    int found = 0;
    pthread_mutex_lock (&g_menu_lock);
    if (g_menu_tail != g_menu_head) {
        X86MenuEvent *ev = &g_menu_q[g_menu_tail];
        if (act)
            *act = ev->act;
        if (path_out && path_sz > 0) {
            strncpy (path_out, ev->path, path_sz - 1);
            path_out[path_sz - 1] = '\0';
        }
        g_menu_tail = (g_menu_tail + 1u) % X86_MENU_QSIZE;
        found = 1;
    }
    pthread_mutex_unlock (&g_menu_lock);
    return found;
}

@interface X86MenuTarget : NSObject <NSMenuItemValidation>
- (void)onSendCAD:(id)sender;
- (void)onSendCtrlEsc:(id)sender;
- (void)onToggleFullscreen:(id)sender;
- (void)onToggleStretch:(id)sender;
- (void)onPaste:(id)sender;
- (void)onMountCD:(id)sender;
- (void)onEjectCD:(id)sender;
- (void)onMountFD0:(id)sender;
- (void)onEjectFD0:(id)sender;
- (void)onSetHostFS:(id)sender;
- (void)onDetachHostFS:(id)sender;
- (void)onScreenshot:(id)sender;
- (void)onBreak:(id)sender;
@end

@implementation X86MenuTarget

- (BOOL)validateMenuItem:(NSMenuItem *)menuItem
{
    if (menuItem.action == @selector(onToggleFullscreen:)) {
        t_bool fs = vid_is_fullscreen ();
        menuItem.title = fs ? @"Exit Full Screen" : @"Enter Full Screen";
        menuItem.state = fs ? NSControlStateValueOn : NSControlStateValueOff;
    } else if (menuItem.action == @selector(onToggleStretch:)) {
        extern int x86_vga_get_stretch (void);
        menuItem.state = x86_vga_get_stretch () ? NSControlStateValueOn : NSControlStateValueOff;
    }
    return YES;
}

- (void)onToggleFullscreen:(id)sender
{
    (void)sender;
    menu_enqueue (X86_MENU_TOGGLE_FULLSCREEN, NULL);
}

- (void)onToggleStretch:(id)sender
{
    (void)sender;
    menu_enqueue (X86_MENU_TOGGLE_STRETCH, NULL);
}

- (void)onPaste:(id)sender
{
    (void)sender;
    menu_enqueue (X86_MENU_PASTE, NULL);
}

- (void)onSendCAD:(id)sender
{
    (void)sender;
    menu_enqueue (X86_MENU_SEND_CAD, NULL);
}

- (void)onSendCtrlEsc:(id)sender
{
    (void)sender;
    menu_enqueue (X86_MENU_SEND_CTRL_ESC, NULL);
}

- (void)onMountCD:(id)sender
{
    (void)sender;
    [NSApp activateIgnoringOtherApps:YES];
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.title = [NSString stringWithFormat:@"Mount CD-ROM Image (%s)", g_cd_label];
    panel.prompt = @"Mount";
    panel.canChooseFiles = YES;
    panel.canChooseDirectories = NO;
    panel.allowsMultipleSelection = NO;
    if ([panel runModal] == NSModalResponseOK && panel.URL) {
        const char *p = panel.URL.path.fileSystemRepresentation;
        if (p)
            menu_enqueue (X86_MENU_MOUNT_CD, p);
    }
}

- (void)onEjectCD:(id)sender
{
    (void)sender;
    menu_enqueue (X86_MENU_EJECT_CD, NULL);
}

- (void)onMountFD0:(id)sender
{
    (void)sender;
    [NSApp activateIgnoringOtherApps:YES];
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.title = [NSString stringWithFormat:@"Insert Floppy A: Image (%s)", g_fd_label];
    panel.prompt = @"Insert";
    panel.canChooseFiles = YES;
    panel.canChooseDirectories = NO;
    panel.allowsMultipleSelection = NO;
    if ([panel runModal] == NSModalResponseOK && panel.URL) {
        const char *p = panel.URL.path.fileSystemRepresentation;
        if (p)
            menu_enqueue (X86_MENU_MOUNT_FD0, p);
    }
}

- (void)onEjectFD0:(id)sender
{
    (void)sender;
    menu_enqueue (X86_MENU_EJECT_FD0, NULL);
}

- (void)onSetHostFS:(id)sender
{
    (void)sender;
    [NSApp activateIgnoringOtherApps:YES];
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.title = [NSString stringWithFormat:@"Choose HostFS Shared Folder (%s)", g_hostfs_label];
    panel.prompt = @"Select";
    panel.canChooseFiles = NO;
    panel.canChooseDirectories = YES;
    panel.allowsMultipleSelection = NO;
    if ([panel runModal] == NSModalResponseOK && panel.URL) {
        const char *p = panel.URL.path.fileSystemRepresentation;
        if (p)
            menu_enqueue (X86_MENU_SET_HOSTFS, p);
    }
}

- (void)onDetachHostFS:(id)sender
{
    (void)sender;
    menu_enqueue (X86_MENU_DETACH_HOSTFS, NULL);
}

- (void)onScreenshot:(id)sender
{
    (void)sender;
    [NSApp activateIgnoringOtherApps:YES];
    NSSavePanel *panel = [NSSavePanel savePanel];
    panel.title = @"Save Screenshot";
    panel.nameFieldStringValue = [NSString stringWithUTF8String:g_png_name];
    if ([panel runModal] == NSModalResponseOK && panel.URL) {
        const char *p = panel.URL.path.fileSystemRepresentation;
        if (p)
            menu_enqueue (X86_MENU_SCREENSHOT, p);
    }
}

- (void)onBreak:(id)sender
{
    (void)sender;
    menu_enqueue (X86_MENU_BREAK, NULL);
}

@end

static X86MenuTarget *g_menu_target = nil;

static NSMenuItem *make_item (NSString *title, SEL action, NSString *keyEq, NSEventModifierFlags mods)
{
    NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:title
                                                  action:action
                                           keyEquivalent:keyEq ? keyEq : @""];
    if (mods)
        item.keyEquivalentModifierMask = mods;
    item.target = g_menu_target;
    return item;
}

static void install_on_main_thread (void)
{
    if (g_menu_installed)
        return;
    NSApplication *app = [NSApplication sharedApplication];
    if (!app)
        return;
    NSMenu *mainMenu = app.mainMenu;
    if (!mainMenu) {
        mainMenu = [[NSMenu alloc] init];
        app.mainMenu = mainMenu;
    }
    if (!g_menu_target)
        g_menu_target = [[X86MenuTarget alloc] init];

    /* Edit menu (inserted at index 1 per macOS HIG / STYLE_GUIDE.md §4) */
    @autoreleasepool {
        NSMenuItem *editTop = [[NSMenuItem alloc] initWithTitle:@"Edit" action:nil keyEquivalent:@""];
        NSMenu *editMenu = [[NSMenu alloc] initWithTitle:@"Edit"];
        NSMenuItem *pasteItem = make_item (@"Paste", @selector(onPaste:), @"v",
                                           NSEventModifierFlagCommand);
        [editMenu addItem:pasteItem];
        editTop.submenu = editMenu;
        if (mainMenu.numberOfItems > 1)
            [mainMenu insertItem:editTop atIndex:1];
        else
            [mainMenu addItem:editTop];
#if !__has_feature(objc_arc)
        [pasteItem release];
        [editMenu release];
        [editTop release];
#endif
    }

    /* Keys menu */
    if (g_has_cad || g_has_ctrl_esc) {
        NSMenuItem *keysTop = [[NSMenuItem alloc] initWithTitle:@"Keys" action:nil keyEquivalent:@""];
        NSMenu *keysMenu = [[NSMenu alloc] initWithTitle:@"Keys"];
        if (g_has_cad) {
            [keysMenu addItem:make_item (@"Send Ctrl+Alt+Del", @selector(onSendCAD:), @"\x7f",
                                         NSEventModifierFlagCommand | NSEventModifierFlagControl)];
        }
        if (g_has_ctrl_esc) {
            [keysMenu addItem:make_item (@"Send Ctrl+Esc (Start Menu)", @selector(onSendCtrlEsc:), @"", 0)];
        }
        keysTop.submenu = keysMenu;
        [mainMenu addItem:keysTop];
    }

    /* View menu (native macOS Spaces fullscreen) */
    @autoreleasepool {
        NSMenuItem *viewTop = [[NSMenuItem alloc] initWithTitle:@"View" action:nil keyEquivalent:@""];
        NSMenu *viewMenu = [[NSMenu alloc] initWithTitle:@"View"];
        NSMenuItem *fsItem = make_item (@"Enter Full Screen", @selector(onToggleFullscreen:), @"f",
                                        NSEventModifierFlagControl | NSEventModifierFlagCommand);
        [viewMenu addItem:fsItem];
        [fsItem release];
        NSMenuItem *stItem = make_item (@"Stretch to Fill Screen", @selector(onToggleStretch:), @"", 0);
        [viewMenu addItem:stItem];
        [stItem release];
        viewTop.submenu = viewMenu;
        [mainMenu addItem:viewTop];
        [viewMenu release];
        [viewTop release];
    }

    /* Media menu */
    if (g_has_cd || g_has_fd || g_has_hostfs) {
        NSMenuItem *mediaTop = [[NSMenuItem alloc] initWithTitle:@"Media" action:nil keyEquivalent:@""];
        NSMenu *mediaMenu = [[NSMenu alloc] initWithTitle:@"Media"];
        if (g_has_cd) {
            [mediaMenu addItem:make_item ([NSString stringWithFormat:@"Mount CD-ROM (%s)...", g_cd_label],
                                          @selector(onMountCD:), @"", 0)];
            [mediaMenu addItem:make_item ([NSString stringWithFormat:@"Eject CD-ROM (%s)", g_cd_label],
                                          @selector(onEjectCD:), @"", 0)];
        }
        if (g_has_fd) {
            if (mediaMenu.numberOfItems > 0)
                [mediaMenu addItem:[NSMenuItem separatorItem]];
            [mediaMenu addItem:make_item ([NSString stringWithFormat:@"Insert Floppy A: (%s)...", g_fd_label],
                                          @selector(onMountFD0:), @"", 0)];
            [mediaMenu addItem:make_item ([NSString stringWithFormat:@"Eject Floppy A: (%s)", g_fd_label],
                                          @selector(onEjectFD0:), @"", 0)];
        }
        if (g_has_hostfs) {
            if (mediaMenu.numberOfItems > 0)
                [mediaMenu addItem:[NSMenuItem separatorItem]];
            [mediaMenu addItem:make_item ([NSString stringWithFormat:@"Choose HostFS Folder (%s)...", g_hostfs_label],
                                          @selector(onSetHostFS:), @"", 0)];
            [mediaMenu addItem:make_item ([NSString stringWithFormat:@"Detach HostFS (%s)", g_hostfs_label],
                                          @selector(onDetachHostFS:), @"", 0)];
        }
        mediaTop.submenu = mediaMenu;
        [mainMenu addItem:mediaTop];
    }

    /* Machine menu */
    NSMenuItem *machTop = [[NSMenuItem alloc] initWithTitle:@"Machine" action:nil keyEquivalent:@""];
    NSMenu *machMenu = [[NSMenu alloc] initWithTitle:@"Machine"];
    [machMenu addItem:make_item (@"Save Screenshot...", @selector(onScreenshot:), @"", 0)];
    [machMenu addItem:[NSMenuItem separatorItem]];
    [machMenu addItem:make_item (@"Break to sim>", @selector(onBreak:), @"", 0)];
    machTop.submenu = machMenu;
    [mainMenu addItem:machTop];

    g_menu_installed = YES;

    /* Set 32-bit Interlocking S-Diamond Dock / Cmd+Tab icon (STYLE_GUIDE.md §4). */
    @autoreleasepool {
        NSData *iconData = [NSData dataWithBytesNoCopy:(void *)x86_icon_32bit_png
                                                length:(NSUInteger)X86_ICON_32BIT_PNG_LEN
                                          freeWhenDone:NO];
        if (iconData) {
            NSImage *iconImg = [[NSImage alloc] initWithData:iconData];
            if (iconImg) {
                [app setApplicationIconImage:iconImg];
#if !__has_feature(objc_arc)
                [iconImg release];
#endif
            }
        }
    }
    atomic_store_explicit (&g_menu_ready, 1, memory_order_release);
}

void x86_macos_menu_install (const X86MenuConfig *cfg)
{
    if (cfg) {
        if (cfg->default_png_name && *cfg->default_png_name) {
            strncpy (g_png_name, cfg->default_png_name, sizeof (g_png_name) - 1);
            g_png_name[sizeof (g_png_name) - 1] = '\0';
        }
        if (cfg->cd_label && *cfg->cd_label) {
            strncpy (g_cd_label, cfg->cd_label, sizeof (g_cd_label) - 1);
            g_cd_label[sizeof (g_cd_label) - 1] = '\0';
        }
        if (cfg->fd_label && *cfg->fd_label) {
            strncpy (g_fd_label, cfg->fd_label, sizeof (g_fd_label) - 1);
            g_fd_label[sizeof (g_fd_label) - 1] = '\0';
        }
        if (cfg->hostfs_label && *cfg->hostfs_label) {
            strncpy (g_hostfs_label, cfg->hostfs_label, sizeof (g_hostfs_label) - 1);
            g_hostfs_label[sizeof (g_hostfs_label) - 1] = '\0';
        }
        g_has_cad      = cfg->has_cad;
        g_has_ctrl_esc = cfg->has_ctrl_esc;
        g_has_cd       = cfg->has_cd;
        g_has_fd       = cfg->has_fd;
        g_has_hostfs   = cfg->has_hostfs;
    }
    if ([NSThread isMainThread]) {
        install_on_main_thread ();
    } else {
        dispatch_async (dispatch_get_main_queue (), ^{
            install_on_main_thread ();
        });
    }
}

int x86_macos_save_png (const char *path, const uint32_t *argb, uint32_t w, uint32_t h)
{
    if (!path || !*path || !argb || w == 0 || h == 0)
        return -1;
    size_t npx = (size_t)w * (size_t)h;
    unsigned char *rgb = (unsigned char *)malloc (npx * 3u);
    if (!rgb)
        return -1;
    for (size_t i = 0; i < npx; i++) {
        uint32_t p = argb[i];
        rgb[i * 3u + 0u] = (unsigned char)((p >> 16) & 0xFFu);
        rgb[i * 3u + 1u] = (unsigned char)((p >> 8)  & 0xFFu);
        rgb[i * 3u + 2u] = (unsigned char)(p & 0xFFu);
    }
    int rc = -1;
    @autoreleasepool {
        unsigned char *planes[1] = { rgb };
        NSBitmapImageRep *rep = [[NSBitmapImageRep alloc]
            initWithBitmapDataPlanes:planes
                          pixelsWide:(NSInteger)w
                          pixelsHigh:(NSInteger)h
                       bitsPerSample:8
                     samplesPerPixel:3
                            hasAlpha:NO
                            isPlanar:NO
                      colorSpaceName:NSCalibratedRGBColorSpace
                         bytesPerRow:(NSInteger)(w * 3u)
                        bitsPerPixel:24];
        if (rep) {
            NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
            NSString *nsPath = [NSString stringWithUTF8String:path];
            if (png && nsPath && [png writeToFile:nsPath atomically:YES])
                rc = 0;
            [rep release];
        }
    }
    free (rgb);
    return rc;
}

static char *clip_get_on_main (void)
{
    char *result = NULL;
    @autoreleasepool {
        NSPasteboard *pb = [NSPasteboard generalPasteboard];
        NSString *s = pb ? [pb stringForType:NSPasteboardTypeString] : nil;
        if (s) {
            const char *utf8 = [s UTF8String];
            if (utf8)
                result = strdup (utf8);
        }
    }
    return result;
}

char *x86_macos_clip_get (void)
{
    if (!atomic_load_explicit (&g_menu_ready, memory_order_acquire))
        return NULL;
    if ([NSThread isMainThread])
        return clip_get_on_main ();
    __block char *out = NULL;
    dispatch_sync (dispatch_get_main_queue (), ^{
        out = clip_get_on_main ();
    });
    return out;
}

void x86_macos_clip_set (const char *utf8)
{
    if (!atomic_load_explicit (&g_menu_ready, memory_order_acquire))
        return;
    if (!utf8)
        utf8 = "";
    if ([NSThread isMainThread]) {
        @autoreleasepool {
            NSPasteboard *pb = [NSPasteboard generalPasteboard];
            NSString *s = [NSString stringWithUTF8String:utf8];
            if (pb && s) {
                [pb clearContents];
                [pb setString:s forType:NSPasteboardTypeString];
            }
        }
        return;
    }
    char *copy = strdup (utf8);
    if (!copy)
        return;
    dispatch_async (dispatch_get_main_queue (), ^{
        @autoreleasepool {
            NSPasteboard *pb = [NSPasteboard generalPasteboard];
            NSString *s = [NSString stringWithUTF8String:copy];
            if (pb && s) {
                [pb clearContents];
                [pb setString:s forType:NSPasteboardTypeString];
            }
        }
        free (copy);
    });
}

#endif /* __APPLE__ && USE_SIM_VIDEO && HAVE_LIBSDL */
