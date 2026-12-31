/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * macOS AppKit menu bar for SIMH SPARC SDL2 windows.
 * Compiled only on Darwin; guarded internally by USE_SIM_VIDEO && HAVE_LIBSDL
 * so headless macOS builds remain completely free of AppKit calls.
 */

#include "sparc_macos_menu.h"
#include "sparc_hostfs.h"

#if defined(__APPLE__) && defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)

#import <AppKit/AppKit.h>
#include "sparc_icon_32bit.h"
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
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
static atomic_int g_menu_ready = 0;
static char g_default_png[128] = "simh-sparc-screenshot.png";
static char g_cd_label[64] = "IDE2";
static int  (*g_is_fullscreen)(void) = NULL;
static void (*g_on_toggle_fullscreen)(void) = NULL;
static int  (*g_is_stretch)(void) = NULL;
static void (*g_on_toggle_stretch)(void) = NULL;
static void (*g_on_paste)(void) = NULL;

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
- (void)onShowHostFSMountCmd:(id)sender;
- (void)onDetachHostFS:(id)sender;
- (void)onScreenshot:(id)sender;
- (void)onBreak:(id)sender;
- (void)onToggleFullscreen:(id)sender;
- (void)onToggleStretch:(id)sender;
- (void)onPaste:(id)sender;
- (void)onHostFSOSChanged:(id)sender;
@end

static NSTextField *g_hostfs_cmd_field = nil;

static NSString *hostfs_os_token_for_index (NSInteger idx)
{
    switch (idx) {
    case 0:  return @"SOLARIS";
    case 1:  return @"NETBSD";
    case 2:  return @"OPENBSD";
    case 3:  return @"FREEBSD";
    case 4:  return @"LINUX";
    default: return @"SOLARIS";
    }
}

static NSInteger hostfs_index_for_os_token (const char *tok)
{
    if (!tok || !*tok) return 0;
    if (strcasecmp (tok, "NETBSD") == 0)  return 1;
    if (strcasecmp (tok, "OPENBSD") == 0) return 2;
    if (strcasecmp (tok, "FREEBSD") == 0) return 3;
    if (strcasecmp (tok, "LINUX") == 0)   return 4;
    return 0;
}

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
        if (p) {
            menu_enqueue (SPARC_MENU_SET_HOSTFS, p);
            sparc_macos_show_hostfs_mount_popup (p, sparc_hostfs_get_os ());
        }
    }
}

- (void)onShowHostFSMountCmd:(id)sender
{
    (void)sender;
    char root_buf[PATH_MAX];
    const char *shown = NULL;
    root_buf[0] = '\0';
    if (sparc_hostfs_get_root_copy (root_buf, sizeof (root_buf), NULL) && root_buf[0] != '\0')
        shown = root_buf;
    sparc_macos_show_hostfs_mount_popup (shown, sparc_hostfs_get_os ());
}

- (void)onHostFSOSChanged:(id)sender
{
    if (![sender isKindOfClass:[NSPopUpButton class]] || !g_hostfs_cmd_field)
        return;
    NSInteger idx = [(NSPopUpButton *)sender indexOfSelectedItem];
    NSString *tok = hostfs_os_token_for_index (idx);
    const char *cmd = sparc_hostfs_mount_cmd ([tok UTF8String]);
    [g_hostfs_cmd_field setStringValue:[NSString stringWithUTF8String:cmd]];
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

- (void)onToggleFullscreen:(id)sender
{
    (void)sender;
    if (g_on_toggle_fullscreen)
        g_on_toggle_fullscreen ();
}

- (void)onToggleStretch:(id)sender
{
    (void)sender;
    if (g_on_toggle_stretch)
        g_on_toggle_stretch ();
}

- (void)onPaste:(id)sender
{
    (void)sender;
    if (g_on_paste)
        g_on_paste ();
}

- (BOOL)validateMenuItem:(NSMenuItem *)menuItem
{
    if (menuItem.action == @selector(onToggleFullscreen:)) {
        BOOL fs = (g_is_fullscreen && g_is_fullscreen ()) ? YES : NO;
        menuItem.title = fs ? @"Exit Full Screen" : @"Enter Full Screen";
        menuItem.state = fs ? NSControlStateValueOn : NSControlStateValueOff;
        return g_on_toggle_fullscreen ? YES : NO;
    }
    if (menuItem.action == @selector(onToggleStretch:)) {
        BOOL st = (g_is_stretch && g_is_stretch ()) ? YES : NO;
        menuItem.state = st ? NSControlStateValueOn : NSControlStateValueOff;
        return g_on_toggle_stretch ? YES : NO;
    }
    return YES;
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
    return [item autorelease];
}

static void show_hostfs_mount_popup_on_main (NSString *attachedPath, NSString *osToken)
{
    @autoreleasepool {
        [NSApp activateIgnoringOtherApps:YES];

        NSAlert *alert = [[NSAlert alloc] init];
        alert.messageText = @"HostFS Mount Command";
        if (attachedPath && attachedPath.length > 0) {
            alert.informativeText = [NSString stringWithFormat:@"Attached folder: %@\nExported over SLiRP UDP NFSv2 (10.0.2.2:/hostfs).", attachedPath];
        } else {
            alert.informativeText = @"HostFS is exported over SLiRP UDP NFSv2 (10.0.2.2:/hostfs)";
        }

        NSView *accessory = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 520, 62)];
        NSTextField *label = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 36, 70, 20)];
        label.stringValue = @"Guest OS:";
        label.bezeled = NO;
        label.drawsBackground = NO;
        label.editable = NO;
        label.selectable = NO;
        [accessory addSubview:label];
        [label release];

        NSPopUpButton *popup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(72, 32, 160, 26) pullsDown:NO];
        [popup addItemsWithTitles:@[@"Solaris", @"NetBSD", @"OpenBSD", @"FreeBSD", @"Linux"]];
        NSInteger selIdx = hostfs_index_for_os_token (osToken ? [osToken UTF8String] : NULL);
        [popup selectItemAtIndex:selIdx];
        if (!g_menu_target)
            g_menu_target = [[SparcMenuTarget alloc] init];
        popup.target = g_menu_target;
        popup.action = @selector(onHostFSOSChanged:);
        [accessory addSubview:popup];

        NSTextField *cmdField = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 2, 512, 24)];
        cmdField.editable = NO;
        cmdField.selectable = YES;
        cmdField.bezeled = YES;
        cmdField.font = [NSFont monospacedSystemFontOfSize:12 weight:NSFontWeightRegular];
        NSString *selTok = hostfs_os_token_for_index (selIdx);
        cmdField.stringValue = [NSString stringWithUTF8String:sparc_hostfs_mount_cmd ([selTok UTF8String])];
        [accessory addSubview:cmdField];

        g_hostfs_cmd_field = cmdField;
        alert.accessoryView = accessory;
        [alert addButtonWithTitle:@"Copy"];
        [alert addButtonWithTitle:@"Exit"];

        NSModalResponse resp = [alert runModal];
        if (resp == NSAlertFirstButtonReturn) {
            NSPasteboard *pb = [NSPasteboard generalPasteboard];
            [pb clearContents];
            [pb setString:cmdField.stringValue forType:NSPasteboardTypeString];
        }

        g_hostfs_cmd_field = nil;
        [cmdField release];
        [popup release];
        [accessory release];
        [alert release];
    }
}

void sparc_macos_show_hostfs_mount_popup (const char *attached_path, const char *os_token)
{
    NSString *nsPath = (attached_path && *attached_path) ? [NSString stringWithUTF8String:attached_path] : @"";
    NSString *nsOs = (os_token && *os_token) ? [NSString stringWithUTF8String:os_token] : @"SOLARIS";
    if ([NSThread isMainThread]) {
        show_hostfs_mount_popup_on_main (nsPath, nsOs);
    } else {
        NSString *pathCopy = [nsPath copy];
        NSString *osCopy = [nsOs copy];
        dispatch_async (dispatch_get_main_queue (), ^{
            show_hostfs_mount_popup_on_main (pathCopy, osCopy);
            [pathCopy release];
            [osCopy release];
        });
    }
}

static void install_on_main_thread (SparcMenuConfig cfg)
{
    if (g_menu_installed)
        return;
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        if (!app)
            return;
        NSMenu *mainMenu = app.mainMenu;
        if (!mainMenu) {
            mainMenu = [[NSMenu alloc] init];
            app.mainMenu = mainMenu;
            [mainMenu release];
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
        g_is_fullscreen = cfg.is_fullscreen;
        g_on_toggle_fullscreen = cfg.on_toggle_fullscreen;
        g_is_stretch = cfg.is_stretch;
        g_on_toggle_stretch = cfg.on_toggle_stretch;
        g_on_paste = cfg.on_paste;

        if (g_on_paste) {
            NSMenuItem *editTop = [[NSMenuItem alloc] initWithTitle:@"Edit" action:nil keyEquivalent:@""];
            NSMenu *editMenu = [[NSMenu alloc] initWithTitle:@"Edit"];
            [editMenu addItem:make_item (@"Paste",
                                         @selector(onPaste:),
                                         @"v",
                                         NSEventModifierFlagCommand)];
            editTop.submenu = editMenu;
            [editMenu release];
            if (mainMenu.numberOfItems > 1)
                [mainMenu insertItem:editTop atIndex:1];
            else
                [mainMenu addItem:editTop];
            [editTop release];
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
            [keysMenu release];
            [mainMenu addItem:keysTop];
            [keysTop release];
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
                [mediaMenu addItem:make_item (@"Show HostFS Mount Command...", @selector(onShowHostFSMountCmd:), @"", 0)];
                [mediaMenu addItem:make_item (@"Detach HostFS (host:)", @selector(onDetachHostFS:), @"", 0)];
            }
            mediaTop.submenu = mediaMenu;
            [mediaMenu release];
            [mainMenu addItem:mediaTop];
            [mediaTop release];
        }

        if (g_on_toggle_fullscreen || g_on_toggle_stretch) {
            NSMenuItem *viewTop = [[NSMenuItem alloc] initWithTitle:@"View" action:nil keyEquivalent:@""];
            NSMenu *viewMenu = [[NSMenu alloc] initWithTitle:@"View"];
            if (g_on_toggle_fullscreen) {
                [viewMenu addItem:make_item (@"Toggle Full Screen",
                                             @selector(onToggleFullscreen:),
                                             @"f",
                                             NSEventModifierFlagControl | NSEventModifierFlagCommand)];
            }
            if (g_on_toggle_stretch) {
                [viewMenu addItem:make_item (@"Stretch to Fill Screen",
                                             @selector(onToggleStretch:),
                                             @"",
                                             0)];
            }
            viewTop.submenu = viewMenu;
            [viewMenu release];
            [mainMenu addItem:viewTop];
            [viewTop release];
        }

        NSMenuItem *machTop = [[NSMenuItem alloc] initWithTitle:@"Machine" action:nil keyEquivalent:@""];
        NSMenu *machMenu = [[NSMenu alloc] initWithTitle:@"Machine"];
        [machMenu addItem:make_item (@"Save Screenshot...", @selector(onScreenshot:), @"", 0)];
        [machMenu addItem:[NSMenuItem separatorItem]];
        [machMenu addItem:make_item (@"Break to sim>", @selector(onBreak:), @"", 0)];
        machTop.submenu = machMenu;
        [machMenu release];
        [mainMenu addItem:machTop];
        [machTop release];

        NSData *iconData = [[NSData alloc] initWithBytesNoCopy:(void *)sparc_icon_32bit_png
                                                        length:sparc_icon_32bit_png_len
                                                  freeWhenDone:NO];
        if (iconData) {
            NSImage *iconImg = [[NSImage alloc] initWithData:iconData];
            if (iconImg) {
                [app setApplicationIconImage:iconImg];
                [iconImg release];
            }
            [iconData release];
        }

        g_menu_installed = YES;
        atomic_store_explicit (&g_menu_ready, 1, memory_order_release);
    }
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

char *sparc_macos_clip_get (void)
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

void sparc_macos_clip_set (const char *utf8)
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
