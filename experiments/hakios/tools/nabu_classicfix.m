/*
 * libnabu.classicfix.dylib — Native 16:10 (1600x2560) full-screen compatibility
 * for third-party iPad apps on Xiaomi Pad 5 (nabu, iPadOS 16.5).
 *
 * On Xiaomi Pad 5, hw.machine=iPad7,3 (4:3 1668x2224) while the real panel is
 * 16:10 (1600x2560). SpringBoard's SBApplication classic-mode heuristic falls
 * back to 4:3 iPad Classic (1536x2048 / 768x1024 pt) for non-system user apps
 * and stretches them vertically to fill 1600x2560 (showing top/bottom black
 * bars on launch snapshot followed by a stretched scene).
 *
 * This tweak runs inside SpringBoard, checks whether an application declares
 * iPad support (UIDeviceFamily contains 2), and forces classic mode to None (0)
 * so iPad-capable third-party apps render natively at 1600x2560 (800x1280 @2x)
 * with zero letterboxing and zero stretching, while leaving iPhone-only apps
 * untouched.
 *
 * SPDX-License-Identifier: MIT
 */
#import <Foundation/Foundation.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void cf_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void cf_log(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    int fd = open("/private/var/tmp/nabu-classicfix.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) {
        (void)!write(fd, buf, (size_t)(n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1));
        close(fd);
    }
}

static BOOL (*orig_isClassic)(id, SEL) = NULL;
static NSInteger (*orig_classicMode)(id, SEL) = NULL;
static NSInteger (*orig_defaultClassicMode)(id, SEL) = NULL;
static NSInteger (*orig_classicModeForExt)(id, SEL, id) = NULL;
static BOOL (*orig_classicAppFullScreen)(id, SEL) = NULL;
static BOOL (*orig_classicAppScaled)(id, SEL) = NULL;
static BOOL (*orig_classicAppZoomedIn)(id, SEL) = NULL;
static BOOL (*orig_classicAppZoomedInOrHiDPI)(id, SEL) = NULL;
static BOOL (*orig_info_supportsMultiwindow)(id, SEL) = NULL;

static NSMutableDictionary *gPadSupportCache = nil;
static dispatch_queue_t gCacheLock = nil;

static BOOL app_supports_ipad(id app) {
    if (!app) return NO;
    SEL infoSel = sel_registerName("info");
    if (![app respondsToSelector:infoSel]) return NO;
    id info = ((id (*)(id, SEL))objc_msgSend)(app, infoSel);
    if (!info) return NO;

    NSString *bid = nil;
    SEL bidSel = sel_registerName("bundleIdentifier");
    if ([info respondsToSelector:bidSel]) {
        bid = ((id (*)(id, SEL))objc_msgSend)(info, bidSel);
    }

    if (bid && gCacheLock) {
        __block NSNumber *cached = nil;
        dispatch_sync(gCacheLock, ^{
            cached = [gPadSupportCache[bid] retain];
        });
        if (cached) {
            BOOL r = [cached boolValue];
            [cached release];
            return r;
        }
    }

    BOOL pad = NO;
    // 1. Check -[FBSApplicationInfo deviceFamilies] (array of NSNumber: 1=iPhone, 2=iPad)
    SEL dfSel = sel_registerName("deviceFamilies");
    if ([info respondsToSelector:dfSel]) {
        NSArray *fams = ((id (*)(id, SEL))objc_msgSend)(info, dfSel);
        if ([fams isKindOfClass:[NSArray class]]) {
            for (id f in fams) {
                if ([f respondsToSelector:@selector(integerValue)] && [f integerValue] == 2) {
                    pad = YES;
                    break;
                }
            }
        }
    }
    // 2. Fallback: read UIDeviceFamily from bundleURL/Info.plist
    if (!pad) {
        SEL urlSel = sel_registerName("bundleURL");
        if ([info respondsToSelector:urlSel]) {
            NSURL *url = ((id (*)(id, SEL))objc_msgSend)(info, urlSel);
            if ([url isKindOfClass:[NSURL class]]) {
                NSDictionary *pl = [NSDictionary dictionaryWithContentsOfURL:[url URLByAppendingPathComponent:@"Info.plist"]];
                NSArray *fams = [pl objectForKey:@"UIDeviceFamily"];
                if ([fams isKindOfClass:[NSArray class]]) {
                    for (id f in fams) {
                        if ([f respondsToSelector:@selector(integerValue)] && [f integerValue] == 2) {
                            pad = YES;
                            break;
                        }
                    }
                }
            }
        }
    }

    if (bid && gCacheLock) {
        dispatch_sync(gCacheLock, ^{
            gPadSupportCache[bid] = @(pad);
        });
        cf_log("classicfix: app=%s supports_ipad=%d\n", [bid UTF8String], pad ? 1 : 0);
    }
    return pad;
}

static BOOL hook_isClassic(id self, SEL _cmd) {
    if (app_supports_ipad(self)) return NO;
    return orig_isClassic ? orig_isClassic(self, _cmd) : NO;
}

static NSInteger hook_classicMode(id self, SEL _cmd) {
    if (app_supports_ipad(self)) return 0; /* SBApplicationClassicModeNone */
    return orig_classicMode ? orig_classicMode(self, _cmd) : 0;
}

static NSInteger hook_defaultClassicMode(id self, SEL _cmd) {
    if (app_supports_ipad(self)) return 0;
    return orig_defaultClassicMode ? orig_defaultClassicMode(self, _cmd) : 0;
}

static NSInteger hook_classicModeForExt(id self, SEL _cmd, id ext) {
    if (app_supports_ipad(self)) return 0;
    return orig_classicModeForExt ? orig_classicModeForExt(self, _cmd, ext) : 0;
}

static BOOL hook_classicAppFullScreen(id self, SEL _cmd) {
    if (app_supports_ipad(self)) return NO;
    return orig_classicAppFullScreen ? orig_classicAppFullScreen(self, _cmd) : NO;
}

static BOOL hook_classicAppScaled(id self, SEL _cmd) {
    if (app_supports_ipad(self)) return NO;
    return orig_classicAppScaled ? orig_classicAppScaled(self, _cmd) : NO;
}

static BOOL hook_classicAppZoomedIn(id self, SEL _cmd) {
    if (app_supports_ipad(self)) return NO;
    return orig_classicAppZoomedIn ? orig_classicAppZoomedIn(self, _cmd) : NO;
}

static BOOL hook_classicAppZoomedInOrHiDPI(id self, SEL _cmd) {
    if (app_supports_ipad(self)) return NO;
    return orig_classicAppZoomedInOrHiDPI ? orig_classicAppZoomedInOrHiDPI(self, _cmd) : NO;
}

static void hook_sel(Class cls, const char *name, IMP replacement, IMP *origOut) {
    SEL sel = sel_registerName(name);
    Method m = class_getInstanceMethod(cls, sel);
    if (!m) return;
    IMP old = method_setImplementation(m, replacement);
    if (origOut) *origOut = old;
    cf_log("classicfix: hooked -[%s %s]\n", class_getName(cls), name);
}

static void dump_matching_methods(Class cls) {
    if (!cls) return;
    unsigned int count = 0;
    Method *list = class_copyMethodList(cls, &count);
    for (unsigned int i = 0; i < count; i++) {
        const char *name = sel_getName(method_getName(list[i]));
        if (strcasestr(name, "classic") || strcasestr(name, "compat") ||
            strcasestr(name, "screen") || strcasestr(name, "zoom") ||
            strcasestr(name, "scale") || strcasestr(name, "displaymode")) {
            cf_log("classicfix: method -[%s %s]\n", class_getName(cls), name);
        }
    }
    free(list);
}

static BOOL gInstalled = NO;

static void install_hooks(void) {
    if (gInstalled) return;
    Class sbApp = objc_getClass("SBApplication");
    if (!sbApp) return;
    gInstalled = YES;
    Class sbInfo = objc_getClass("SBApplicationInfo");
    dump_matching_methods(sbApp);
    hook_sel(sbApp, "isClassic", (IMP)hook_isClassic, (IMP *)&orig_isClassic);
    hook_sel(sbApp, "_classicMode", (IMP)hook_classicMode, (IMP *)&orig_classicMode);
    hook_sel(sbApp, "classicMode", (IMP)hook_classicMode, (IMP *)&orig_classicMode);
    hook_sel(sbApp, "_defaultClassicMode", (IMP)hook_defaultClassicMode, (IMP *)&orig_defaultClassicMode);
    hook_sel(sbApp, "_classicModeForHostingExtensionContainedInApplication:", (IMP)hook_classicModeForExt, (IMP *)&orig_classicModeForExt);
    hook_sel(sbApp, "classicAppFullScreen", (IMP)hook_classicAppFullScreen, (IMP *)&orig_classicAppFullScreen);
    hook_sel(sbApp, "classicAppScaled", (IMP)hook_classicAppScaled, (IMP *)&orig_classicAppScaled);
    hook_sel(sbApp, "classicAppZoomedIn", (IMP)hook_classicAppZoomedIn, (IMP *)&orig_classicAppZoomedIn);
    hook_sel(sbApp, "classicAppZoomedInOrRequiresHiDPI", (IMP)hook_classicAppZoomedInOrHiDPI, (IMP *)&orig_classicAppZoomedInOrHiDPI);
    if (sbInfo) {
        dump_matching_methods(sbInfo);
    }
    cf_log("classicfix: hooks active\n");
}

__attribute__((constructor))
static void nabu_classicfix_init(void) {
    const char *prog = getprogname();
    if (!prog || strcmp(prog, "SpringBoard") != 0) return;

    gPadSupportCache = [[NSMutableDictionary alloc] init];
    gCacheLock = dispatch_queue_create("org.nabu.classicfix.cache", DISPATCH_QUEUE_SERIAL);
    cf_log("classicfix: init in %s pid=%d\n", prog, getpid());

    install_hooks();
    if (!gInstalled) {
        dispatch_async(dispatch_get_main_queue(), ^{
            install_hooks();
        });
    }
    (void)orig_info_supportsMultiwindow;
}
