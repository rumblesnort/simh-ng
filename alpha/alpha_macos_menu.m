/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * macOS AppKit menu bar for SIMH Alpha SDL2 windows.
 * Compiled only on Darwin; guarded internally by USE_SIM_VIDEO && HAVE_LIBSDL
 * so headless macOS builds remain completely free of AppKit calls.
 */

#include "alpha_macos_menu.h"

#if defined(__APPLE__) && defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)

#import <AppKit/AppKit.h>
#include "sim_defs.h"
#include "sim_video.h"
#include "alpha_icon_32bit.h"
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

/* Pure-C accessors provided by alpha_hostfs.c (avoids pulling alpha_defs.h into Obj-C). */
extern const char *alpha_hostfs_get_os_name (void);
extern int         alpha_hostfs_get_root_cstr (char *buf, size_t sz);

typedef struct {
    const char *token;
    const char *label;
    const char *cmd;
} AlphaHostfsPreset;

static const AlphaHostfsPreset g_hostfs_presets[] = {
    { "TRU64",   "Tru64 UNIX / Digital UNIX", "mount -t nfs -o vers=2 10.0.2.2:/hostfs /mnt" },
    { "VMS",     "OpenVMS",                   "TCPIP MOUNT DNFS0: /HOST=\"10.0.2.2\" /PATH=\"/hostfs\"" },
    { "NETBSD",  "NetBSD",                    "mount -t nfs -o nfsv2,udp,rsize=8192,wsize=8192 10.0.2.2:/hostfs /mnt" },
    { "OPENBSD", "OpenBSD",                   "mount_nfs -2 -U -r 8192 -w 8192 10.0.2.2:/hostfs /mnt" },
    { "FREEBSD", "FreeBSD",                   "mount_nfs -o nfsv2,udp,nolockd 10.0.2.2:/hostfs /mnt" },
    { "LINUX",   "Linux",                     "mount -t nfs -o vers=2,udp,nolock 10.0.2.2:/hostfs /mnt" },
};
static const NSInteger g_hostfs_preset_count =
    (NSInteger) (sizeof (g_hostfs_presets) / sizeof (g_hostfs_presets[0]));

@interface AlphaHostfsPopupDelegate : NSObject
@property (nonatomic, assign) NSTextField *cmdField;
- (void)onOSChanged:(id)sender;
@end

@implementation AlphaHostfsPopupDelegate
- (void)onOSChanged:(id)sender
{
    NSPopUpButton *popup = (NSPopUpButton *) sender;
    NSInteger idx = popup.indexOfSelectedItem;
    if (idx >= 0 && idx < g_hostfs_preset_count && self.cmdField) {
        self.cmdField.stringValue = [NSString stringWithUTF8String:g_hostfs_presets[idx].cmd];
    }
}
@end

static NSInteger hostfs_default_preset_index (void)
{
    const char *os_name = alpha_hostfs_get_os_name ();
    if (os_name) {
        for (NSInteger i = 0; i < g_hostfs_preset_count; i++) {
            if (strcmp (os_name, g_hostfs_presets[i].token) == 0)
                return i;
        }
    }
    return 0; /* Default to TRU64 on Alpha boards */
}

static void show_hostfs_mount_popup (const char *attached_path)
{
    @autoreleasepool {
        [NSApp activateIgnoringOtherApps:YES];

        NSAlert *alert = [[NSAlert alloc] init];
        alert.messageText = @"HostFS Mount Command";
        if (attached_path && *attached_path) {
            alert.informativeText = [NSString stringWithFormat:@"Shared folder: %s\nSelect your guest OS and run this command to mount via SLiRP UDP NFSv2:", attached_path];
        } else {
            alert.informativeText = @"HostFS is exported over SLiRP UDP NFSv2 (10.0.2.2:/hostfs).";
        }
        [alert addButtonWithTitle:@"Copy"];
        [alert addButtonWithTitle:@"Exit"];

        NSView *acc = [[NSView alloc] initWithFrame:NSMakeRect (0, 0, 540, 68)];

        NSTextField *osLabel = [[NSTextField alloc] initWithFrame:NSMakeRect (0, 38, 72, 22)];
        osLabel.stringValue = @"Guest OS:";
        osLabel.editable = NO;
        osLabel.selectable = NO;
        osLabel.bezeled = NO;
        osLabel.drawsBackground = NO;
        osLabel.font = [NSFont systemFontOfSize:13];

        NSPopUpButton *osPopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect (74, 34, 260, 26) pullsDown:NO];
        for (NSInteger i = 0; i < g_hostfs_preset_count; i++) {
            [osPopup addItemWithTitle:[NSString stringWithUTF8String:g_hostfs_presets[i].label]];
        }
        NSInteger initIdx = hostfs_default_preset_index ();
        [osPopup selectItemAtIndex:initIdx];

        NSTextField *cmdField = [[NSTextField alloc] initWithFrame:NSMakeRect (0, 2, 540, 24)];
        cmdField.stringValue = [NSString stringWithUTF8String:g_hostfs_presets[initIdx].cmd];
        cmdField.editable = NO;
        cmdField.selectable = YES;
        cmdField.bezeled = YES;
        cmdField.bezelStyle = NSTextFieldSquareBezel;
        cmdField.drawsBackground = YES;
        cmdField.backgroundColor = [NSColor textBackgroundColor];
        cmdField.font = [NSFont monospacedSystemFontOfSize:12 weight:NSFontWeightRegular];

        AlphaHostfsPopupDelegate *del = [[AlphaHostfsPopupDelegate alloc] init];
        del.cmdField = cmdField;
        osPopup.target = del;
        osPopup.action = @selector(onOSChanged:);

        [acc addSubview:osLabel];
        [acc addSubview:osPopup];
        [acc addSubview:cmdField];
        alert.accessoryView = acc;

        if ([alert runModal] == NSAlertFirstButtonReturn) {
            NSPasteboard *pb = [NSPasteboard generalPasteboard];
            [pb clearContents];
            [pb setString:cmdField.stringValue forType:NSPasteboardTypeString];
        }

#if !__has_feature(objc_arc)
        osPopup.target = nil;
        osPopup.action = nil;
        [del release];
        [cmdField release];
        [osPopup release];
        [osLabel release];
        [acc release];
        [alert release];
#endif
    }
}

#define ALPHA_MENU_QSIZE 16

typedef struct {
    AlphaMenuAction act;
    char path[PATH_MAX];
} AlphaMenuEvent;

static pthread_mutex_t g_menu_lock = PTHREAD_MUTEX_INITIALIZER;
static AlphaMenuEvent g_menu_q[ALPHA_MENU_QSIZE];
static unsigned g_menu_head = 0;
static unsigned g_menu_tail = 0;
static BOOL g_menu_installed = NO;
static atomic_int g_menu_ready = 0;
static NSMenuItem *g_fs_item = nil;
static char g_default_png[128] = "simh-alpha-screenshot.png";
static char g_cd_label[64] = "DKA4";

static void menu_enqueue (AlphaMenuAction act, const char *path)
{
    pthread_mutex_lock (&g_menu_lock);
    unsigned next = (g_menu_head + 1u) % ALPHA_MENU_QSIZE;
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

int alpha_macos_menu_pop (AlphaMenuAction *act, char *path_out, size_t path_sz)
{
    int found = 0;
    pthread_mutex_lock (&g_menu_lock);
    if (g_menu_tail != g_menu_head) {
        AlphaMenuEvent *ev = &g_menu_q[g_menu_tail];
        if (act)
            *act = ev->act;
        if (path_out && path_sz > 0) {
            strncpy (path_out, ev->path, path_sz - 1);
            path_out[path_sz - 1] = '\0';
        }
        g_menu_tail = (g_menu_tail + 1u) % ALPHA_MENU_QSIZE;
        found = 1;
    }
    pthread_mutex_unlock (&g_menu_lock);
    return found;
}

@interface AlphaMenuTarget : NSObject <NSMenuItemValidation>
- (void)onSendCAD:(id)sender;
- (void)onSendCtrlEsc:(id)sender;
- (void)onSendBreak:(id)sender;
- (void)onMountCD:(id)sender;
- (void)onEjectCD:(id)sender;
- (void)onMountTape:(id)sender;
- (void)onEjectTape:(id)sender;
- (void)onMountFloppy:(id)sender;
- (void)onEjectFloppy:(id)sender;
- (void)onSetHostFS:(id)sender;
- (void)onShowHostFSCmd:(id)sender;
- (void)onDetachHostFS:(id)sender;
- (void)onScreenshot:(id)sender;
- (void)onToggleFullscreen:(id)sender;
- (void)onToggleStretch:(id)sender;
- (void)onPaste:(id)sender;
- (void)onBreak:(id)sender;
@end

@implementation AlphaMenuTarget

- (BOOL)validateMenuItem:(NSMenuItem *)menuItem
{
    if (menuItem.action == @selector(onToggleFullscreen:)) {
        t_bool fs = vid_is_fullscreen ();
        menuItem.title = fs ? @"Exit Full Screen" : @"Enter Full Screen";
        menuItem.state = fs ? NSControlStateValueOn : NSControlStateValueOff;
    } else if (menuItem.action == @selector(onToggleStretch:)) {
        extern int alpha_vid_get_stretch (void);
        menuItem.state = alpha_vid_get_stretch () ? NSControlStateValueOn : NSControlStateValueOff;
    }
    return YES;
}

- (void)onSendCAD:(id)sender
{
    (void) sender;
    menu_enqueue (ALPHA_MENU_SEND_CAD, NULL);
}

- (void)onSendCtrlEsc:(id)sender
{
    (void) sender;
    menu_enqueue (ALPHA_MENU_SEND_CTRL_ESC, NULL);
}

- (void)onSendBreak:(id)sender
{
    (void) sender;
    menu_enqueue (ALPHA_MENU_SEND_BREAK, NULL);
}

- (void)onMountCD:(id)sender
{
    (void) sender;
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
            menu_enqueue (ALPHA_MENU_MOUNT_CD, p);
    }
}

- (void)onEjectCD:(id)sender
{
    (void) sender;
    menu_enqueue (ALPHA_MENU_EJECT_CD, NULL);
}

- (void)onMountTape:(id)sender
{
    (void) sender;
    [NSApp activateIgnoringOtherApps:YES];
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.title = @"Mount Tape Image (TZ)";
    panel.prompt = @"Mount";
    panel.canChooseFiles = YES;
    panel.canChooseDirectories = NO;
    panel.allowsMultipleSelection = NO;
    if ([panel runModal] == NSModalResponseOK && panel.URL) {
        const char *p = panel.URL.path.fileSystemRepresentation;
        if (p)
            menu_enqueue (ALPHA_MENU_MOUNT_TAPE, p);
    }
}

- (void)onEjectTape:(id)sender
{
    (void) sender;
    menu_enqueue (ALPHA_MENU_EJECT_TAPE, NULL);
}

- (void)onMountFloppy:(id)sender
{
    (void) sender;
    [NSApp activateIgnoringOtherApps:YES];
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.title = @"Mount Floppy Image (FD0)";
    panel.prompt = @"Mount";
    panel.canChooseFiles = YES;
    panel.canChooseDirectories = NO;
    panel.allowsMultipleSelection = NO;
    if ([panel runModal] == NSModalResponseOK && panel.URL) {
        const char *p = panel.URL.path.fileSystemRepresentation;
        if (p)
            menu_enqueue (ALPHA_MENU_MOUNT_FLOPPY, p);
    }
}

- (void)onEjectFloppy:(id)sender
{
    (void) sender;
    menu_enqueue (ALPHA_MENU_EJECT_FLOPPY, NULL);
}

- (void)onSetHostFS:(id)sender
{
    (void) sender;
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
            menu_enqueue (ALPHA_MENU_SET_HOSTFS, p);
            const char *os_name = alpha_hostfs_get_os_name ();
            if (!os_name || strcmp (os_name, "WINNT") != 0)
                show_hostfs_mount_popup (p);
        }
    }
}

- (void)onShowHostFSCmd:(id)sender
{
    (void) sender;
    char root[PATH_MAX];
    int attached = alpha_hostfs_get_root_cstr (root, sizeof (root));
    show_hostfs_mount_popup (attached ? root : NULL);
}

- (void)onDetachHostFS:(id)sender
{
    (void) sender;
    menu_enqueue (ALPHA_MENU_DETACH_HOSTFS, NULL);
}

- (void)onScreenshot:(id)sender
{
    (void) sender;
    [NSApp activateIgnoringOtherApps:YES];
    NSSavePanel *panel = [NSSavePanel savePanel];
    panel.title = @"Save Screenshot";
    panel.nameFieldStringValue = [NSString stringWithUTF8String:g_default_png];
    if ([panel runModal] == NSModalResponseOK && panel.URL) {
        const char *p = panel.URL.path.fileSystemRepresentation;
        if (p)
            menu_enqueue (ALPHA_MENU_SCREENSHOT, p);
    }
}

- (void)onToggleFullscreen:(id)sender
{
    (void) sender;
    menu_enqueue (ALPHA_MENU_TOGGLE_FULLSCREEN, NULL);
}

- (void)onToggleStretch:(id)sender
{
    (void) sender;
    menu_enqueue (ALPHA_MENU_TOGGLE_STRETCH, NULL);
}

- (void)onPaste:(id)sender
{
    (void) sender;
    menu_enqueue (ALPHA_MENU_PASTE, NULL);
}

- (void)onBreak:(id)sender
{
    (void) sender;
    menu_enqueue (ALPHA_MENU_BREAK, NULL);
}

@end

static AlphaMenuTarget *g_menu_target = nil;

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

static void install_on_main_thread (AlphaMenuConfig cfg)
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
        g_menu_target = [[AlphaMenuTarget alloc] init];

    if (cfg.default_png_name && *cfg.default_png_name) {
        strncpy (g_default_png, cfg.default_png_name, sizeof (g_default_png) - 1);
        g_default_png[sizeof (g_default_png) - 1] = '\0';
    }
    if (cfg.cd_label && *cfg.cd_label) {
        strncpy (g_cd_label, cfg.cd_label, sizeof (g_cd_label) - 1);
        g_cd_label[sizeof (g_cd_label) - 1] = '\0';
    }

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

    if (cfg.has_cad || cfg.has_ctrl_esc || cfg.has_break) {
        NSMenuItem *keysTop = [[NSMenuItem alloc] initWithTitle:@"Keys" action:nil keyEquivalent:@""];
        NSMenu *keysMenu = [[NSMenu alloc] initWithTitle:@"Keys"];
        if (cfg.has_cad) {
            [keysMenu addItem:make_item (@"Send Ctrl+Alt+Del", @selector(onSendCAD:), @"\x7f",
                                         NSEventModifierFlagCommand | NSEventModifierFlagControl)];
        }
        if (cfg.has_ctrl_esc) {
            [keysMenu addItem:make_item (@"Send Ctrl+Esc (Start Menu)", @selector(onSendCtrlEsc:), @"", 0)];
        }
        if (cfg.has_break) {
            [keysMenu addItem:make_item (@"Send Break / Halt (SRM >>>)", @selector(onSendBreak:), @"", 0)];
        }
        keysTop.submenu = keysMenu;
        [mainMenu addItem:keysTop];
    }

    if (cfg.has_cd || cfg.has_tape || cfg.has_floppy || cfg.has_hostfs) {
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
        if (cfg.has_tape) {
            if (mediaMenu.numberOfItems > 0)
                [mediaMenu addItem:[NSMenuItem separatorItem]];
            [mediaMenu addItem:make_item (@"Mount Tape (TZ)...", @selector(onMountTape:), @"", 0)];
            [mediaMenu addItem:make_item (@"Eject Tape (TZ)", @selector(onEjectTape:), @"", 0)];
        }
        if (cfg.has_floppy) {
            if (mediaMenu.numberOfItems > 0)
                [mediaMenu addItem:[NSMenuItem separatorItem]];
            [mediaMenu addItem:make_item (@"Mount Floppy (FD0)...", @selector(onMountFloppy:), @"", 0)];
            [mediaMenu addItem:make_item (@"Eject Floppy (FD0)", @selector(onEjectFloppy:), @"", 0)];
        }
        if (cfg.has_hostfs) {
            if (mediaMenu.numberOfItems > 0)
                [mediaMenu addItem:[NSMenuItem separatorItem]];
            [mediaMenu addItem:make_item (@"Choose HostFS Folder (host:)...", @selector(onSetHostFS:), @"", 0)];
            [mediaMenu addItem:make_item (@"Show HostFS Mount Command...", @selector(onShowHostFSCmd:), @"", 0)];
            [mediaMenu addItem:make_item (@"Detach HostFS (host:)", @selector(onDetachHostFS:), @"", 0)];
        }
        mediaTop.submenu = mediaMenu;
        [mainMenu addItem:mediaTop];
    }

    @autoreleasepool {
        NSMenuItem *viewTop = [[NSMenuItem alloc] initWithTitle:@"View" action:nil keyEquivalent:@""];
        NSMenu *viewMenu = [[NSMenu alloc] initWithTitle:@"View"];
        g_fs_item = make_item (@"Enter Full Screen", @selector(onToggleFullscreen:), @"f",
                               NSEventModifierFlagControl | NSEventModifierFlagCommand);
        g_fs_item.state = NSControlStateValueOff;
        [viewMenu addItem:g_fs_item];
        NSMenuItem *stItem = make_item (@"Stretch to Fill Screen", @selector(onToggleStretch:), @"", 0);
        stItem.state = NSControlStateValueOff;
        [viewMenu addItem:stItem];
        viewTop.submenu = viewMenu;
        [mainMenu addItem:viewTop];
#if !__has_feature(objc_arc)
        [stItem release];
        [viewMenu release];
        [viewTop release];
#endif
    }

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
        NSData *iconData = [NSData dataWithBytesNoCopy:(void *) alpha_icon_32bit_png
                                                length:(NSUInteger) ALPHA_ICON_32BIT_PNG_LEN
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

void alpha_macos_menu_install (const AlphaMenuConfig *cfg)
{
    AlphaMenuConfig copy;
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

void alpha_macos_menu_set_fullscreen (int on)
{
    BOOL fs = (on != 0);
    void (^apply)(void) = ^{
        if (g_fs_item) {
            g_fs_item.title = fs ? @"Exit Full Screen" : @"Enter Full Screen";
            g_fs_item.state = fs ? NSControlStateValueOn : NSControlStateValueOff;
        }
    };
    if ([NSThread isMainThread]) {
        apply ();
    } else {
        dispatch_async (dispatch_get_main_queue (), apply);
    }
}

int alpha_macos_save_png (const char *path, const uint32_t *argb, uint32_t w, uint32_t h)
{
    if (!path || !*path || !argb || w == 0 || h == 0)
        return -1;
    size_t npx = (size_t) w * (size_t) h;
    unsigned char *rgb = (unsigned char *) malloc (npx * 3u);
    if (!rgb)
        return -1;
    for (size_t i = 0; i < npx; i++) {
        uint32_t p = argb[i];
        rgb[i * 3u + 0u] = (unsigned char) ((p >> 16) & 0xFFu);
        rgb[i * 3u + 1u] = (unsigned char) ((p >> 8)  & 0xFFu);
        rgb[i * 3u + 2u] = (unsigned char) (p & 0xFFu);
    }
    int rc = -1;
    @autoreleasepool {
        unsigned char *planes[1] = { rgb };
        NSBitmapImageRep *rep = [[NSBitmapImageRep alloc]
            initWithBitmapDataPlanes:planes
                          pixelsWide:(NSInteger) w
                          pixelsHigh:(NSInteger) h
                       bitsPerSample:8
                     samplesPerPixel:3
                            hasAlpha:NO
                            isPlanar:NO
                      colorSpaceName:NSCalibratedRGBColorSpace
                         bytesPerRow:(NSInteger) (w * 3u)
                        bitsPerPixel:24];
        if (rep) {
            NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
            NSString *nsPath = [NSString stringWithUTF8String:path];
            if (png && nsPath && [png writeToFile:nsPath atomically:YES])
                rc = 0;
#if !__has_feature(objc_arc)
            [rep release];
#endif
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

char *alpha_macos_clip_get (void)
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

void alpha_macos_clip_set (const char *utf8)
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
