/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * macOS AppKit menu bar for SIMH MIPS SDL2 windows.
 * Compiled only on Darwin; guarded internally by USE_SIM_VIDEO && HAVE_LIBSDL
 * so headless macOS builds remain completely free of AppKit calls.
 */

#include "mips_macos_menu.h"

#if defined(__APPLE__) && defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)

#import <AppKit/AppKit.h>
#include "mips_icon_32bit.h"
#include "mips_hostfs.h"
#include "sim_video.h"
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define MIPS_MENU_QSIZE 16

typedef struct {
    MipsMenuAction act;
    char path[PATH_MAX];
} MipsMenuEvent;

static pthread_mutex_t g_menu_lock = PTHREAD_MUTEX_INITIALIZER;
static MipsMenuEvent g_menu_q[MIPS_MENU_QSIZE];
static unsigned g_menu_head = 0;
static unsigned g_menu_tail = 0;
static BOOL g_menu_installed = NO;
static char g_default_png[128] = "simh-mips-screenshot.png";
static char g_cd_label[64] = "RZ4";
static atomic_int g_stretch_state = 0;
static atomic_int g_menu_ready = 0;

void mips_macos_menu_set_stretch (int on)
{
    atomic_store_explicit (&g_stretch_state, on ? 1 : 0, memory_order_release);
}

static void menu_enqueue (MipsMenuAction act, const char *path)
{
    pthread_mutex_lock (&g_menu_lock);
    unsigned next = (g_menu_head + 1u) % MIPS_MENU_QSIZE;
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

int mips_macos_menu_pop (MipsMenuAction *act, char *path_out, size_t path_sz)
{
    int found = 0;
    pthread_mutex_lock (&g_menu_lock);
    if (g_menu_tail != g_menu_head) {
        MipsMenuEvent *ev = &g_menu_q[g_menu_tail];
        if (act)
            *act = ev->act;
        if (path_out && path_sz > 0) {
            strncpy (path_out, ev->path, path_sz - 1);
            path_out[path_sz - 1] = '\0';
        }
        g_menu_tail = (g_menu_tail + 1u) % MIPS_MENU_QSIZE;
        found = 1;
    }
    pthread_mutex_unlock (&g_menu_lock);
    return found;
}

@interface MipsHostFSMountHelper : NSObject
@property (nonatomic, assign) NSTextField *cmdField;
- (void)onOSChanged:(NSPopUpButton *)sender;
@end

@implementation MipsHostFSMountHelper
@synthesize cmdField = _cmdField;
- (void)onOSChanged:(NSPopUpButton *)sender
{
    if (_cmdField && sender) {
        MIPS_HOSTFS_OS os = (MIPS_HOSTFS_OS)[sender selectedTag];
        const char *cmd = mips_hostfs_mount_cmd (os);
        _cmdField.stringValue = [NSString stringWithUTF8String:(cmd ? cmd : "")];
    }
}
@end

static void show_hostfs_mount_popup (NSString *attachedPath)
{
    @autoreleasepool {
        [NSApp activateIgnoringOtherApps:YES];

        NSAlert *alert = [[NSAlert alloc] init];
        alert.messageText = @"HostFS Mount Command";

        if (attachedPath && [attachedPath length] > 0) {
            alert.informativeText = [NSString stringWithFormat:
                @"Attached folder: %@\nRun this command inside the guest OS to mount HostFS:",
                attachedPath];
        } else {
            char root_buf[PATH_MAX];
            t_bool ro = FALSE;
            if (mips_hostfs_get_root_copy (root_buf, sizeof (root_buf), &ro)) {
                alert.informativeText = [NSString stringWithFormat:
                    @"Attached folder: %s%s\nRun this command inside the guest OS to mount HostFS:",
                    root_buf, ro ? " (read-only)" : ""];
            } else {
                alert.informativeText = @"HostFS is exported over SLiRP UDP NFSv2 (10.0.2.2:/hostfs).";
            }
        }

        NSView *acc = [[NSView alloc] initWithFrame:NSMakeRect (0, 0, 520, 68)];

        NSTextField *osLabel = [[NSTextField alloc] initWithFrame:NSMakeRect (0, 40, 72, 20)];
        osLabel.stringValue = @"Guest OS:";
        osLabel.editable = NO;
        osLabel.selectable = NO;
        osLabel.bezeled = NO;
        osLabel.drawsBackground = NO;
        osLabel.font = [NSFont systemFontOfSize:13];
        [acc addSubview:osLabel];

        NSPopUpButton *popup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect (76, 36, 160, 26)
                                                          pullsDown:NO];
        const struct {
            const char *title;
            MIPS_HOSTFS_OS os;
        } items[] = {
            { "IRIX",    MIPS_HOSTFS_OS_IRIX   },
            { "ULTRIX",  MIPS_HOSTFS_OS_ULTRIX },
            { "NEWS-OS", MIPS_HOSTFS_OS_NEWSOS },
            { "NetBSD",  MIPS_HOSTFS_OS_NETBSD }
        };
        for (size_t i = 0; i < sizeof (items) / sizeof (items[0]); i++) {
            [popup addItemWithTitle:[NSString stringWithUTF8String:items[i].title]];
            [[popup lastItem] setTag:(NSInteger)items[i].os];
        }

        MIPS_HOSTFS_OS eff = mips_hostfs_get_os_effective ();
        if (eff == MIPS_HOSTFS_OS_WINNT || eff == MIPS_HOSTFS_OS_AUTO)
            eff = MIPS_HOSTFS_OS_IRIX;
        [popup selectItemWithTag:(NSInteger)eff];
        [acc addSubview:popup];

        NSTextField *cmdField = [[NSTextField alloc] initWithFrame:NSMakeRect (0, 6, 520, 24)];
        cmdField.editable = NO;
        cmdField.selectable = YES;
        cmdField.bezeled = YES;
        cmdField.drawsBackground = YES;
        cmdField.font = [NSFont monospacedSystemFontOfSize:12 weight:NSFontWeightRegular];
        cmdField.stringValue = [NSString stringWithUTF8String:mips_hostfs_mount_cmd (eff)];
        [acc addSubview:cmdField];

        MipsHostFSMountHelper *helper = [[MipsHostFSMountHelper alloc] init];
        helper.cmdField = cmdField;
        popup.target = helper;
        popup.action = @selector(onOSChanged:);

        alert.accessoryView = acc;
        [alert addButtonWithTitle:@"Copy"];
        [alert addButtonWithTitle:@"Exit"];

        NSModalResponse resp = [alert runModal];
        if (resp == NSAlertFirstButtonReturn) {
            NSPasteboard *pb = [NSPasteboard generalPasteboard];
            [pb clearContents];
            [pb setString:cmdField.stringValue forType:NSPasteboardTypeString];
        }

        popup.target = nil;
        popup.action = nil;
        [helper release];
        [cmdField release];
        [popup release];
        [osLabel release];
        [acc release];
        [alert release];
    }
}

@interface MipsMenuTarget : NSObject <NSMenuItemValidation>
- (void)onSendCAD:(id)sender;
- (void)onSendCtrlEsc:(id)sender;
- (void)onSendBreak:(id)sender;
- (void)onMountCD:(id)sender;
- (void)onEjectCD:(id)sender;
- (void)onSetHostFS:(id)sender;
- (void)onShowHostFSMount:(id)sender;
- (void)onDetachHostFS:(id)sender;
- (void)onToggleFullscreen:(id)sender;
- (void)onToggleStretch:(id)sender;
- (void)onPaste:(id)sender;
- (void)onScreenshot:(id)sender;
- (void)onBreak:(id)sender;
@end

@implementation MipsMenuTarget

- (void)onSendCAD:(id)sender
{
    (void)sender;
    menu_enqueue (MIPS_MENU_SEND_CAD, NULL);
}

- (void)onSendCtrlEsc:(id)sender
{
    (void)sender;
    menu_enqueue (MIPS_MENU_SEND_CTRL_ESC, NULL);
}

- (void)onSendBreak:(id)sender
{
    (void)sender;
    menu_enqueue (MIPS_MENU_SEND_BREAK, NULL);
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
            menu_enqueue (MIPS_MENU_MOUNT_CD, p);
    }
}

- (void)onEjectCD:(id)sender
{
    (void)sender;
    menu_enqueue (MIPS_MENU_EJECT_CD, NULL);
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
            menu_enqueue (MIPS_MENU_SET_HOSTFS, p);
            if (mips_hostfs_get_os_effective () != MIPS_HOSTFS_OS_WINNT)
                show_hostfs_mount_popup ([NSString stringWithUTF8String:p]);
        }
    }
}

- (void)onShowHostFSMount:(id)sender
{
    (void)sender;
    show_hostfs_mount_popup (nil);
}

- (void)onDetachHostFS:(id)sender
{
    (void)sender;
    menu_enqueue (MIPS_MENU_DETACH_HOSTFS, NULL);
}

- (BOOL)validateMenuItem:(NSMenuItem *)menuItem
{
    if (menuItem && menuItem.action == @selector(onToggleFullscreen:)) {
        t_bool fs = vid_is_fullscreen ();
        menuItem.title = fs ? @"Exit Full Screen" : @"Enter Full Screen";
        menuItem.state = fs ? NSControlStateValueOn : NSControlStateValueOff;
    } else if (menuItem && menuItem.action == @selector(onToggleStretch:)) {
        int st = atomic_load_explicit (&g_stretch_state, memory_order_acquire);
        menuItem.state = st ? NSControlStateValueOn : NSControlStateValueOff;
    }
    return YES;
}

- (void)onToggleFullscreen:(id)sender
{
    (void)sender;
    t_bool next = !vid_is_fullscreen ();
    menu_enqueue (MIPS_MENU_TOGGLE_FULLSCREEN, next ? "1" : "0");
    (void)vid_set_fullscreen (next);
}

- (void)onToggleStretch:(id)sender
{
    (void)sender;
    menu_enqueue (MIPS_MENU_TOGGLE_STRETCH, NULL);
}

- (void)onPaste:(id)sender
{
    (void)sender;
    menu_enqueue (MIPS_MENU_PASTE, NULL);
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
            menu_enqueue (MIPS_MENU_SCREENSHOT, p);
    }
}

- (void)onBreak:(id)sender
{
    (void)sender;
    menu_enqueue (MIPS_MENU_BREAK, NULL);
}

@end

static MipsMenuTarget *g_menu_target = nil;

static NSMenuItem *make_item (NSString *title, SEL action, NSString *keyEq, NSEventModifierFlags mods)
{
    NSMenuItem *item = [[[NSMenuItem alloc] initWithTitle:title
                                                   action:action
                                            keyEquivalent:keyEq ? keyEq : @""] autorelease];
    if (mods)
        item.keyEquivalentModifierMask = mods;
    item.target = g_menu_target;
    return item;
}

static void install_on_main_thread (MipsMenuConfig cfg)
{
    if (g_menu_installed)
        return;
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        if (!app)
            return;
        /* Apply 128x128 32-bit Interlocking S-Diamond Dock icon (STYLE_GUIDE.md §4) */
        NSData *iconData = [NSData dataWithBytesNoCopy:(void *)mips_icon_32bit_png
                                                length:MIPS_ICON_32BIT_PNG_LEN
                                          freeWhenDone:NO];
        if (iconData) {
            NSImage *iconImg = [[[NSImage alloc] initWithData:iconData] autorelease];
            if (iconImg)
                [app setApplicationIconImage:iconImg];
        }
        NSMenu *mainMenu = app.mainMenu;
        if (!mainMenu) {
            mainMenu = [[[NSMenu alloc] init] autorelease];
            app.mainMenu = mainMenu;
        }
        if (!g_menu_target)
            g_menu_target = [[MipsMenuTarget alloc] init];

        if (cfg.default_png_name && *cfg.default_png_name) {
            strncpy (g_default_png, cfg.default_png_name, sizeof (g_default_png) - 1);
            g_default_png[sizeof (g_default_png) - 1] = '\0';
        }
        if (cfg.cd_label && *cfg.cd_label) {
            strncpy (g_cd_label, cfg.cd_label, sizeof (g_cd_label) - 1);
            g_cd_label[sizeof (g_cd_label) - 1] = '\0';
        }

        {
            NSMenuItem *editTop = [[[NSMenuItem alloc] initWithTitle:@"Edit" action:nil keyEquivalent:@""] autorelease];
            NSMenu *editMenu = [[[NSMenu alloc] initWithTitle:@"Edit"] autorelease];
            [editMenu addItem:make_item (@"Paste", @selector(onPaste:), @"v",
                                         NSEventModifierFlagCommand)];
            editTop.submenu = editMenu;
            if (mainMenu.numberOfItems > 1)
                [mainMenu insertItem:editTop atIndex:1];
            else
                [mainMenu addItem:editTop];
        }

        if (cfg.has_cad || cfg.has_ctrl_esc || cfg.has_break) {
            NSMenuItem *keysTop = [[[NSMenuItem alloc] initWithTitle:@"Keys" action:nil keyEquivalent:@""] autorelease];
            NSMenu *keysMenu = [[[NSMenu alloc] initWithTitle:@"Keys"] autorelease];
            if (cfg.has_cad) {
                [keysMenu addItem:make_item (@"Send Ctrl+Alt+Del", @selector(onSendCAD:), @"\x7f",
                                             NSEventModifierFlagCommand | NSEventModifierFlagControl)];
            }
            if (cfg.has_ctrl_esc) {
                [keysMenu addItem:make_item (@"Send Ctrl+Esc (Start Menu)", @selector(onSendCtrlEsc:), @"", 0)];
            }
            if (cfg.has_break) {
                [keysMenu addItem:make_item (@"Send Break (Console Interrupt)", @selector(onSendBreak:), @"", 0)];
            }
            keysTop.submenu = keysMenu;
            [mainMenu addItem:keysTop];
        }

        if (cfg.has_cd || cfg.has_hostfs) {
            NSMenuItem *mediaTop = [[[NSMenuItem alloc] initWithTitle:@"Media" action:nil keyEquivalent:@""] autorelease];
            NSMenu *mediaMenu = [[[NSMenu alloc] initWithTitle:@"Media"] autorelease];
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
                [mediaMenu addItem:make_item (@"Show HostFS Mount Command...", @selector(onShowHostFSMount:), @"", 0)];
                [mediaMenu addItem:make_item (@"Detach HostFS (host:)", @selector(onDetachHostFS:), @"", 0)];
            }
            mediaTop.submenu = mediaMenu;
            [mainMenu addItem:mediaTop];
        }

        NSMenuItem *viewTop = [[[NSMenuItem alloc] initWithTitle:@"View" action:nil keyEquivalent:@""] autorelease];
        NSMenu *viewMenu = [[[NSMenu alloc] initWithTitle:@"View"] autorelease];
        [viewMenu addItem:make_item (@"Toggle Full Screen", @selector(onToggleFullscreen:), @"f",
                                     NSEventModifierFlagControl | NSEventModifierFlagCommand)];
        [viewMenu addItem:make_item (@"Stretch to Fill Screen", @selector(onToggleStretch:), @"", 0)];
        viewTop.submenu = viewMenu;
        [mainMenu addItem:viewTop];

        NSMenuItem *machTop = [[[NSMenuItem alloc] initWithTitle:@"Machine" action:nil keyEquivalent:@""] autorelease];
        NSMenu *machMenu = [[[NSMenu alloc] initWithTitle:@"Machine"] autorelease];
        [machMenu addItem:make_item (@"Save Screenshot...", @selector(onScreenshot:), @"", 0)];
        [machMenu addItem:[NSMenuItem separatorItem]];
        [machMenu addItem:make_item (@"Break to sim>", @selector(onBreak:), @"", 0)];
        machTop.submenu = machMenu;
        [mainMenu addItem:machTop];

        g_menu_installed = YES;
        atomic_store_explicit (&g_menu_ready, 1, memory_order_release);
    }
}

void mips_macos_menu_install (const MipsMenuConfig *cfg)
{
    MipsMenuConfig copy;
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

int mips_macos_save_png (const char *path, const uint32_t *argb, uint32_t w, uint32_t h)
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

char *mips_macos_clip_get (void)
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

void mips_macos_clip_set (const char *utf8)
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
