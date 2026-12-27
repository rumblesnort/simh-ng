/*
 * Copyright (c) 2026 Richard Fogle
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * macOS AppKit menu bar for SIMH SPARC SDL2 windows.
 * Compiled only on Darwin; guarded internally by USE_SIM_VIDEO && HAVE_LIBSDL
 * so headless macOS builds remain completely free of AppKit calls.
 */

#include "sparc_macos_menu.h"

#if defined(__APPLE__) && defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)

#import <AppKit/AppKit.h>
#include <limits.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define SPARC_MENU_QSIZE 16

typedef struct {
    SparcMenuAction act;
    char path[PATH_MAX];
} SparcMenuEvent;

static pthread_mutex_t g_menu_lock = PTHREAD_MUTEX_INITIALIZER;
static SparcMenuEvent g_menu_q[SPARC_MENU_QSIZE];
static unsigned g_menu_head = 0;
static unsigned g_menu_tail = 0;
static BOOL g_menu_installed = NO;
static char g_default_png[128] = "simh-sparc-screenshot.png";
static char g_cd_label[64] = "IDE2";

static void menu_enqueue (SparcMenuAction act, const char *path)
{
    pthread_mutex_lock (&g_menu_lock);
    unsigned next = (g_menu_head + 1u) % SPARC_MENU_QSIZE;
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

int sparc_macos_menu_pop (SparcMenuAction *act, char *path_out, size_t path_sz)
{
    int found = 0;
    pthread_mutex_lock (&g_menu_lock);
    if (g_menu_tail != g_menu_head) {
        SparcMenuEvent *ev = &g_menu_q[g_menu_tail];
        if (act)
            *act = ev->act;
        if (path_out && path_sz > 0) {
            strncpy (path_out, ev->path, path_sz - 1);
            path_out[path_sz - 1] = '\0';
        }
        g_menu_tail = (g_menu_tail + 1u) % SPARC_MENU_QSIZE;
        found = 1;
    }
    pthread_mutex_unlock (&g_menu_lock);
    return found;
}

@interface SparcMenuTarget : NSObject
- (void)onSendStopA:(id)sender;
- (void)onSendCtrlC:(id)sender;
- (void)onToggleConsole:(id)sender;
- (void)onMountCD:(id)sender;
- (void)onEjectCD:(id)sender;
- (void)onSetHostFS:(id)sender;
- (void)onDetachHostFS:(id)sender;
- (void)onScreenshot:(id)sender;
- (void)onBreak:(id)sender;
@end

@implementation SparcMenuTarget

- (void)onSendStopA:(id)sender
{
    (void)sender;
    menu_enqueue (SPARC_MENU_SEND_STOP_A, NULL);
}

- (void)onSendCtrlC:(id)sender
{
    (void)sender;
    menu_enqueue (SPARC_MENU_SEND_CTRL_C, NULL);
}

- (void)onToggleConsole:(id)sender
{
    (void)sender;
    menu_enqueue (SPARC_MENU_TOGGLE_CONSOLE, NULL);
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
            menu_enqueue (SPARC_MENU_MOUNT_CD, p);
    }
}

- (void)onEjectCD:(id)sender
{
    (void)sender;
    menu_enqueue (SPARC_MENU_EJECT_CD, NULL);
}

- (void)onSetHostFS:(id)sender
{
    (void)sender;
    [NSApp activateIgnoringOtherApps:YES];
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.title = @"Choose HostFS Shared Folder (host:)";
    panel.prompt = @"Select";
    panel.canChooseFiles = NO;
    panel.canChooseDirectories = YES;
    panel.allowsMultipleSelection = NO;
    if ([panel runModal] == NSModalResponseOK && panel.URL) {
        const char *p = panel.URL.path.fileSystemRepresentation;
        if (p)
            menu_enqueue (SPARC_MENU_SET_HOSTFS, p);
    }
}

- (void)onDetachHostFS:(id)sender
{
    (void)sender;
    menu_enqueue (SPARC_MENU_DETACH_HOSTFS, NULL);
}

- (void)onScreenshot:(id)sender
{
    (void)sender;
    [NSApp activateIgnoringOtherApps:YES];
    NSSavePanel *panel = [NSSavePanel savePanel];
    panel.title = @"Save Screenshot";
    panel.nameFieldStringValue = [NSString stringWithUTF8String:g_default_png];
    if ([panel runModal] == NSModalResponseOK && panel.URL) {
        const char *p = panel.URL.path.fileSystemRepresentation;
        if (p)
            menu_enqueue (SPARC_MENU_SCREENSHOT, p);
    }
}

- (void)onBreak:(id)sender
{
    (void)sender;
    menu_enqueue (SPARC_MENU_BREAK, NULL);
}

@end

static SparcMenuTarget *g_menu_target = nil;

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

static void install_on_main_thread (SparcMenuConfig cfg)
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
        g_menu_target = [[SparcMenuTarget alloc] init];

    if (cfg.default_png_name && *cfg.default_png_name) {
        strncpy (g_default_png, cfg.default_png_name, sizeof (g_default_png) - 1);
        g_default_png[sizeof (g_default_png) - 1] = '\0';
    }
    if (cfg.cd_label && *cfg.cd_label) {
        strncpy (g_cd_label, cfg.cd_label, sizeof (g_cd_label) - 1);
        g_cd_label[sizeof (g_cd_label) - 1] = '\0';
    }

    if (cfg.has_stop_a || cfg.has_ctrl_c || cfg.has_console_toggle) {
        NSMenuItem *keysTop = [[NSMenuItem alloc] initWithTitle:@"Keys" action:nil keyEquivalent:@""];
        NSMenu *keysMenu = [[NSMenu alloc] initWithTitle:@"Keys"];
        if (cfg.has_stop_a) {
            [keysMenu addItem:make_item (@"Send Stop+A (L1+A)", @selector(onSendStopA:), @"", 0)];
        }
        if (cfg.has_ctrl_c) {
            [keysMenu addItem:make_item (@"Send Ctrl+C", @selector(onSendCtrlC:), @"", 0)];
        }
        if ((cfg.has_stop_a || cfg.has_ctrl_c) && cfg.has_console_toggle)
            [keysMenu addItem:[NSMenuItem separatorItem]];
        if (cfg.has_console_toggle) {
            [keysMenu addItem:make_item (@"Toggle Console (SCREENCONS / SERIALCONS)",
                                         @selector(onToggleConsole:), @"", 0)];
        }
        keysTop.submenu = keysMenu;
        [mainMenu addItem:keysTop];
    }

    if (cfg.has_cd || cfg.has_hostfs) {
        NSMenuItem *mediaTop = [[NSMenuItem alloc] initWithTitle:@"Media" action:nil keyEquivalent:@""];
        NSMenu *mediaMenu = [[NSMenu alloc] initWithTitle:@"Media"];
        if (cfg.has_cd) {
            [mediaMenu addItem:make_item (
                [NSString stringWithFormat:@"Mount CD-ROM (%s)...", g_cd_label],
                @selector(onMountCD:), @"", 0)];
            [mediaMenu addItem:make_item (
                [NSString stringWithFormat:@"Eject CD-ROM (%s)", g_cd_label],
                @selector(onEjectCD:), @"", 0)];
        }
        if (cfg.has_cd && cfg.has_hostfs)
            [mediaMenu addItem:[NSMenuItem separatorItem]];
        if (cfg.has_hostfs) {
            [mediaMenu addItem:make_item (@"Choose HostFS Folder (host:)...", @selector(onSetHostFS:), @"", 0)];
            [mediaMenu addItem:make_item (@"Detach HostFS (host:)", @selector(onDetachHostFS:), @"", 0)];
        }
        mediaTop.submenu = mediaMenu;
        [mainMenu addItem:mediaTop];
    }

    NSMenuItem *machTop = [[NSMenuItem alloc] initWithTitle:@"Machine" action:nil keyEquivalent:@""];
    NSMenu *machMenu = [[NSMenu alloc] initWithTitle:@"Machine"];
    [machMenu addItem:make_item (@"Save Screenshot...", @selector(onScreenshot:), @"", 0)];
    [machMenu addItem:[NSMenuItem separatorItem]];
    [machMenu addItem:make_item (@"Break to sim>", @selector(onBreak:), @"", 0)];
    machTop.submenu = machMenu;
    [mainMenu addItem:machTop];

    g_menu_installed = YES;
}

void sparc_macos_menu_install (const SparcMenuConfig *cfg)
{
    SparcMenuConfig copy;
    if (cfg) {
        copy = *cfg;
    } else {
        memset (&copy, 0, sizeof (copy));
    }
    if ([NSThread isMainThread]) {
        install_on_main_thread (copy);
    } else {
        dispatch_async (dispatch_get_main_queue (), ^{
            install_on_main_thread (copy);
        });
    }
}

int sparc_macos_save_png (const char *path, const uint32_t *argb, uint32_t w, uint32_t h)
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

#endif /* __APPLE__ && USE_SIM_VIDEO && HAVE_LIBSDL */
