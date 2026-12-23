/*
 * libnabu.wakebright.dylib — Preserve brightness across lock/wake while keeping
 * Auto-Brightness (BKEnableALS = true) enabled on Xiaomi Pad 5 (nabu, iPadOS 16.5).
 *
 * Root cause on nabu:
 * 1. /redwood/lib/bri.dylib (needed because it links sen.dylib -> als.dylib for
 *    SensorHub rotation and ALS) hooks CBABModuleiOS addHIDServiceClient:/handleHIDEvent:
 *    and dispatches a fixed ReplacementCurve (L0a=10, L0b=207, L1=195.58 nits)
 *    with ALSLockScreenAutoBrightness=true whenever a virtual ALS service connects.
 * 2. When the display sleeps and wakes (or sensorhub-owner reconnects virtual HID),
 *    either ReplacementCurve wipes the user's learned ALSUserPreference offset or
 *    CBABModuleiOS snaps Lock Screen brightness to the fixed curve (~48% / 195 nits)
 *    before steady ambient samples arrive.
 *
 * This tweak runs inside backboardd alongside bri.dylib (never replacing it):
 * - Forces ALSLockScreenAutoBrightness = NO in ALSInternalSettings so Auto-Brightness
 *   remains active during normal unlocked use without snapping on lock/wake.
 * - Blocks duplicate ReplacementCurve pushes after initial setup (and skips overwriting
 *   an already-calibrated 500-nit user preference curve).
 * - Guards a short post-wake window (2.5 s) against automatic brightness jumps while
 *   keeping manual user slider changes immediately responsive, and restores the last
 *   pre-sleep awake brightness if CoreBrightness resets it on wake.
 *
 * SPDX-License-Identifier: MIT
 */
#import <Foundation/Foundation.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <fcntl.h>
#include <mach/mach_time.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static pthread_mutex_t gLock = PTHREAD_MUTEX_INITIALIZER;
static BOOL gSleeping = NO;
static uint64_t gLastWakeNs = 0;
static uint64_t gLastSleepNs = 0;
static BOOL gHasAwakeBrightness = NO;
static float gLastAwakeBrightness = -1.0f;
static BOOL gLastBrightnessWasDict = YES;
static BOOL gAppliedCurveOnce = NO;
static BOOL gRestoringBrightness = NO;

static uint64_t wb_now_ns(void) {
    static mach_timebase_info_data_t tb = {0, 0};
    if (tb.denom == 0) mach_timebase_info(&tb);
    uint64_t t = mach_absolute_time();
    return (t / tb.denom) * tb.numer + ((t % tb.denom) * tb.numer) / tb.denom;
}

static void wb_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void wb_log(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    int fd = open("/private/var/tmp/nabu-wakebright.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) {
        struct stat st;
        if (fstat(fd, &st) == 0 && st.st_size > 65536) {
            (void)!ftruncate(fd, 0);
        }
        (void)!write(fd, buf, (size_t)(n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1));
        close(fd);
    }
}

static BOOL wb_extract_float(id obj, float *out) {
    if (!obj || !out) return NO;
    if ([obj isKindOfClass:[NSNumber class]]) {
        *out = [(NSNumber *)obj floatValue];
        return YES;
    }
    if ([obj isKindOfClass:[NSDictionary class]]) {
        NSDictionary *d = (NSDictionary *)obj;
        id v = d[@"DisplayBrightness"];
        if (!v) v = d[@"Brightness"];
        if (!v) v = d[@"Nits"];
        if (!v) v = d[@"DisplayBrightnessFactor"];
        if (!v) v = d[@"Factor"];
        if ([v isKindOfClass:[NSNumber class]]) {
            *out = [(NSNumber *)v floatValue];
            return YES;
        }
    }
    return NO;
}

static BOOL wb_is_interesting_key(NSString *key) {
    if (![key isKindOfClass:[NSString class]]) return NO;
    return [key rangeOfString:@"Bright" options:NSCaseInsensitiveSearch].location != NSNotFound ||
           [key rangeOfString:@"ALS" options:NSCaseInsensitiveSearch].location != NSNotFound ||
           [key rangeOfString:@"Curve" options:NSCaseInsensitiveSearch].location != NSNotFound ||
           [key rangeOfString:@"Power" options:NSCaseInsensitiveSearch].location != NSNotFound ||
           [key rangeOfString:@"Blank" options:NSCaseInsensitiveSearch].location != NSNotFound ||
           [key rangeOfString:@"Nits" options:NSCaseInsensitiveSearch].location != NSNotFound ||
           [key rangeOfString:@"Factor" options:NSCaseInsensitiveSearch].location != NSNotFound ||
           [key rangeOfString:@"Lock" options:NSCaseInsensitiveSearch].location != NSNotFound;
}

static BOOL wb_is_power_key(NSString *key) {
    if (![key isKindOfClass:[NSString class]]) return NO;
    return [key isEqualToString:@"DisplayBrightnessFactor"] ||
           [key isEqualToString:@"DisplayBrightnessFactorWithFade"] ||
           [key isEqualToString:@"DisplayPower"] ||
           [key isEqualToString:@"BKDisplayBlanking"] ||
           [key isEqualToString:@"DisplayOn"] ||
           [key isEqualToString:@"DisplayState"];
}

static BOOL wb_is_auto_brightness_key(NSString *key) {
    if (![key isKindOfClass:[NSString class]]) return NO;
    return [key isEqualToString:@"DisplayBrightnessAuto"] ||
           [key isEqualToString:@"AutoBrightness"] ||
           [key isEqualToString:@"TrustedLux"] ||
           [key isEqualToString:@"DisplayBrightnessAuto2"];
}

static BOOL wb_is_brightness_value_key(NSString *key) {
    if (![key isKindOfClass:[NSString class]]) return NO;
    return [key isEqualToString:@"DisplayBrightness"] ||
           [key isEqualToString:@"DisplayBrightness2"] ||
           [key isEqualToString:@"Brightness"];
}

static BOOL wb_in_wake_guard(void) {
    uint64_t now = wb_now_ns();
    pthread_mutex_lock(&gLock);
    uint64_t wake = gLastWakeNs;
    BOOL sleeping = gSleeping;
    pthread_mutex_unlock(&gLock);
    if (sleeping) return YES;
    return wake != 0 && now >= wake && (now - wake) < 2500000000ull; /* 2.5 s */
}

static BOOL wb_has_saved_user_curve(id module) {
    if (module && [module respondsToSelector:@selector(copyPropertyForKey:)]) {
        id pref = ((id (*)(id, SEL, id))objc_msgSend)(module, @selector(copyPropertyForKey:), @"ALSUserPreference");
        if ([pref isKindOfClass:[NSDictionary class]]) {
            NSDictionary *d = (NSDictionary *)pref;
            float l2 = [d[@"L2"] floatValue];
            NSDictionary *inner = d[@"Prefs"];
            NSArray *lprefs = [inner isKindOfClass:[NSDictionary class]] ? inner[@"Lprefs"] : nil;
            float mid = ([lprefs isKindOfClass:[NSArray class]] && lprefs.count > 1) ? [lprefs[1] floatValue] : 0.0f;
            [pref release];
            if (l2 > 100.0f && l2 <= 510.0f && mid > 1.0f) {
                return YES;
            }
        } else if (pref) {
            [pref release];
        }
    }
    NSDictionary *pl = [NSDictionary dictionaryWithContentsOfFile:@"/var/mobile/Library/Preferences/com.apple.backboardd.plist"];
    NSDictionary *u = [pl isKindOfClass:[NSDictionary class]] ? pl[@"BKALSUserPreferences"] : nil;
    if ([u isKindOfClass:[NSDictionary class]]) {
        float l2 = [u[@"L2"] floatValue];
        NSDictionary *inner = u[@"Prefs"];
        NSArray *lprefs = [inner isKindOfClass:[NSDictionary class]] ? inner[@"Lprefs"] : nil;
        float mid = ([lprefs isKindOfClass:[NSArray class]] && lprefs.count > 1) ? [lprefs[1] floatValue] : 0.0f;
        if (l2 > 100.0f && l2 <= 510.0f && mid > 1.0f) {
            return YES;
        }
    }
    return NO;
}

static void wb_note_power_event(const char *who, NSString *key, id prop) {
    float v = -1.0f;
    BOOL hasNum = wb_extract_float(prop, &v);
    if (!hasNum) return;

    BOOL isBlankKey = [key isEqualToString:@"BKDisplayBlanking"];
    BOOL nowAsleep = isBlankKey ? (v > 0.5f) : (v <= 0.001f);

    uint64_t now = wb_now_ns();
    BOOL transitioned = NO;
    BOOL woke = NO;
    float savedB = -1.0f;
    BOOL hasSaved = NO;

    pthread_mutex_lock(&gLock);
    if (nowAsleep && !gSleeping) {
        gSleeping = YES;
        gLastSleepNs = now;
        savedB = gLastAwakeBrightness;
        hasSaved = gHasAwakeBrightness;
        transitioned = YES;
    } else if (!nowAsleep && gSleeping) {
        gSleeping = NO;
        gLastWakeNs = now;
        transitioned = YES;
        woke = YES;
        savedB = gLastAwakeBrightness;
        hasSaved = gHasAwakeBrightness;
    }
    pthread_mutex_unlock(&gLock);

    if (transitioned) {
        wb_log("wakebright: %s power %s=%.3f -> %s (savedB=%d:%.3f)\n",
               who, [key UTF8String], v, woke ? "WAKE" : "SLEEP", hasSaved ? 1 : 0, savedB);
    }
}

static void wb_record_awake_brightness(const char *who, NSString *key, id prop, float v, BOOL forceFromUser) {
    if (!(v > 0.01f && v <= 1.0f)) return;
    pthread_mutex_lock(&gLock);
    BOOL allow = forceFromUser || (!gSleeping && !gRestoringBrightness);
    if (allow) {
        gLastAwakeBrightness = v;
        gHasAwakeBrightness = YES;
        gLastBrightnessWasDict = [prop isKindOfClass:[NSDictionary class]];
        if (forceFromUser) {
            /* User manually moved slider: lift wake guard immediately. */
            gLastWakeNs = 0;
        }
    }
    pthread_mutex_unlock(&gLock);
    if (allow) {
        wb_log("wakebright: %s recorded %s=%.4f dict=%d user=%d\n",
               who, [key UTF8String], v, gLastBrightnessWasDict ? 1 : 0, forceFromUser ? 1 : 0);
    }
}

/* ---- Original IMP pointers ---- */
static BOOL (*orig_ab_setProp)(id, SEL, id, id) = NULL;
static void (*orig_ab_sendNotif)(id, SEL, id, id) = NULL;
static BOOL (*orig_disp_setProp)(id, SEL, id, id) = NULL;
static void (*orig_disp_handleNotif)(id, SEL, id, id) = NULL;
static BOOL (*orig_cont_setProp)(id, SEL, id, id) = NULL;
static void (*orig_cont_handleNotif)(id, SEL, id, id) = NULL;
static BOOL (*orig_bsi_setPropClient)(id, SEL, id, id, id) = NULL;

/* ---- CBABModuleiOS hooks ---- */
static BOOL hook_ab_setProp(id self, SEL _cmd, id prop, id key) {
    NSString *k = [key isKindOfClass:[NSString class]] ? (NSString *)key : nil;
    if (k) {
        if (wb_is_power_key(k)) {
            wb_note_power_event("CBAB", k, prop);
        }
        if ([k isEqualToString:@"ReplacementCurve"]) {
            pthread_mutex_lock(&gLock);
            BOOL already = gAppliedCurveOnce;
            pthread_mutex_unlock(&gLock);
            if (already) {
                wb_log("wakebright: CBAB blocked duplicate ReplacementCurve\n");
                return YES;
            }
            if (wb_has_saved_user_curve(self)) {
                pthread_mutex_lock(&gLock);
                gAppliedCurveOnce = YES;
                pthread_mutex_unlock(&gLock);
                wb_log("wakebright: CBAB skipped ReplacementCurve (existing calibrated user curve preserved)\n");
                return YES;
            }
            pthread_mutex_lock(&gLock);
            gAppliedCurveOnce = YES;
            pthread_mutex_unlock(&gLock);
            wb_log("wakebright: CBAB allowing initial ReplacementCurve\n");
        } else if ([k isEqualToString:@"ALSInternalSettings"] && [prop isKindOfClass:[NSDictionary class]]) {
            NSMutableDictionary *mut = [(NSDictionary *)prop mutableCopy];
            mut[@"ALSLockScreenAutoBrightness"] = @NO;
            wb_log("wakebright: CBAB patched ALSInternalSettings ALSLockScreenAutoBrightness=NO\n");
            BOOL r = orig_ab_setProp ? orig_ab_setProp(self, _cmd, mut, key) : NO;
            [mut release];
            return r;
        } else if (wb_is_interesting_key(k)) {
            float v = -1.0f;
            if (wb_extract_float(prop, &v)) {
                wb_log("wakebright: CBAB setProp %s=%.4f\n", [k UTF8String], v);
                if (wb_is_brightness_value_key(k) && !wb_is_auto_brightness_key(k)) {
                    wb_record_awake_brightness("CBAB", k, prop, v, NO);
                }
            } else {
                wb_log("wakebright: CBAB setProp %s=<%s>\n", [k UTF8String], prop ? class_getName(object_getClass(prop)) : "nil");
            }
        }
    }
    return orig_ab_setProp ? orig_ab_setProp(self, _cmd, prop, key) : NO;
}

static void hook_ab_sendNotif(id self, SEL _cmd, id key, id val) {
    NSString *k = [key isKindOfClass:[NSString class]] ? (NSString *)key : nil;
    if (k && wb_is_interesting_key(k)) {
        float v = -1.0f;
        BOOL hasV = wb_extract_float(val, &v);
        if (wb_in_wake_guard() && (wb_is_auto_brightness_key(k) || wb_is_brightness_value_key(k))) {
            wb_log("wakebright: CBAB suppressed wake-guard notif %s=%.4f\n", [k UTF8String], hasV ? v : -1.0f);
            return;
        }
        wb_log("wakebright: CBAB sendNotif %s=%.4f\n", [k UTF8String], hasV ? v : -1.0f);
    }
    if (orig_ab_sendNotif) orig_ab_sendNotif(self, _cmd, key, val);
}

/* ---- CBDisplayModuleiOS hooks ---- */
static BOOL hook_disp_setProp(id self, SEL _cmd, id prop, id key) {
    NSString *k = [key isKindOfClass:[NSString class]] ? (NSString *)key : nil;
    if (k) {
        if (wb_is_power_key(k)) {
            wb_note_power_event("CBDisp", k, prop);
        }
        if (wb_is_brightness_value_key(k)) {
            float v = -1.0f;
            if (wb_extract_float(prop, &v)) {
                if (wb_is_auto_brightness_key(k) && wb_in_wake_guard()) {
                    wb_log("wakebright: CBDisp suppressed wake-guard %s=%.4f\n", [k UTF8String], v);
                    return YES;
                }
                wb_log("wakebright: CBDisp setProp %s=%.4f (wakeGuard=%d)\n", [k UTF8String], v, wb_in_wake_guard() ? 1 : 0);
                if (!wb_in_wake_guard()) {
                    wb_record_awake_brightness("CBDisp", k, prop, v, NO);
                }
            }
        }
    }
    return orig_disp_setProp ? orig_disp_setProp(self, _cmd, prop, key) : NO;
}

static void hook_disp_handleNotif(id self, SEL _cmd, id key, id prop) {
    NSString *k = [key isKindOfClass:[NSString class]] ? (NSString *)key : nil;
    if (k && wb_is_interesting_key(k)) {
        float v = -1.0f;
        BOOL hasV = wb_extract_float(prop, &v);
        if (wb_in_wake_guard() && wb_is_auto_brightness_key(k)) {
            wb_log("wakebright: CBDisp suppressed wake-guard handleNotif %s=%.4f\n", [k UTF8String], hasV ? v : -1.0f);
            return;
        }
        wb_log("wakebright: CBDisp handleNotif %s=%.4f\n", [k UTF8String], hasV ? v : -1.0f);
    }
    if (orig_disp_handleNotif) orig_disp_handleNotif(self, _cmd, key, prop);
}

/* ---- CBDisplayContaineriOS hooks ---- */
static BOOL hook_cont_setProp(id self, SEL _cmd, id prop, id key) {
    NSString *k = [key isKindOfClass:[NSString class]] ? (NSString *)key : nil;
    if (k) {
        if (wb_is_power_key(k)) {
            wb_note_power_event("CBCont", k, prop);
        }
        if (wb_is_interesting_key(k)) {
            float v = -1.0f;
            if (wb_extract_float(prop, &v)) {
                wb_log("wakebright: CBCont setProp %s=%.4f (wakeGuard=%d)\n", [k UTF8String], v, wb_in_wake_guard() ? 1 : 0);
                if (wb_is_brightness_value_key(k) && !wb_in_wake_guard()) {
                    wb_record_awake_brightness("CBCont", k, prop, v, NO);
                }
            }
        }
    }
    return orig_cont_setProp ? orig_cont_setProp(self, _cmd, prop, key) : NO;
}

static void hook_cont_handleNotif(id self, SEL _cmd, id key, id prop) {
    NSString *k = [key isKindOfClass:[NSString class]] ? (NSString *)key : nil;
    if (k && wb_is_interesting_key(k)) {
        float v = -1.0f;
        BOOL hasV = wb_extract_float(prop, &v);
        if (wb_in_wake_guard() && wb_is_auto_brightness_key(k)) {
            wb_log("wakebright: CBCont suppressed wake-guard handleNotif %s=%.4f\n", [k UTF8String], hasV ? v : -1.0f);
            return;
        }
        wb_log("wakebright: CBCont handleNotif %s=%.4f\n", [k UTF8String], hasV ? v : -1.0f);
    }
    if (orig_cont_handleNotif) orig_cont_handleNotif(self, _cmd, key, prop);
}

/* ---- BrightnessSystemInternal hooks ---- */
static BOOL hook_bsi_setPropClient(id self, SEL _cmd, id prop, id key, id client) {
    NSString *k = [key isKindOfClass:[NSString class]] ? (NSString *)key : nil;
    if (k) {
        if (wb_is_power_key(k)) {
            BOOL wasSleeping = NO;
            pthread_mutex_lock(&gLock);
            wasSleeping = gSleeping;
            pthread_mutex_unlock(&gLock);
            wb_note_power_event("BSI", k, prop);
            BOOL nowSleeping = NO;
            float savedB = -1.0f;
            BOOL hasSaved = NO;
            pthread_mutex_lock(&gLock);
            nowSleeping = gSleeping;
            savedB = gLastAwakeBrightness;
            hasSaved = gHasAwakeBrightness;
            pthread_mutex_unlock(&gLock);

            BOOL r = orig_bsi_setPropClient ? orig_bsi_setPropClient(self, _cmd, prop, key, client) : NO;
            /* On SLEEP -> WAKE transition, if CoreBrightness snaps brightness to a fixed default,
             * re-apply the user's pre-sleep brightness smoothly right after wake completes. */
            if (wasSleeping && !nowSleeping && hasSaved && savedB > 0.01f && savedB <= 1.0f) {
                id target = [self retain];
                float restoreVal = savedB;
                dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(180 * NSEC_PER_MSEC)),
                               dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
                    @autoreleasepool {
                        float cur = -1.0f;
                        if ([target respondsToSelector:@selector(copyPropertyForKey:client:)]) {
                            id cobj = ((id (*)(id, SEL, id, id))objc_msgSend)(target, @selector(copyPropertyForKey:client:), @"DisplayBrightness", nil);
                            wb_extract_float(cobj, &cur);
                            if (cobj) [cobj release];
                        }
                        /* Only restore if brightness drifted noticeably (> 3%) and user didn't drag slider. */
                        BOOL stillGuard = wb_in_wake_guard();
                        if (stillGuard && (cur < 0.0f || fabsf(cur - restoreVal) > 0.03f)) {
                            pthread_mutex_lock(&gLock);
                            gRestoringBrightness = YES;
                            BOOL useDict = gLastBrightnessWasDict;
                            pthread_mutex_unlock(&gLock);
                            id restoreObj = useDict ? (id)@{ @"Brightness": @(restoreVal) } : (id)@(restoreVal);
                            if (orig_bsi_setPropClient) {
                                orig_bsi_setPropClient(target, @selector(setProperty:forKey:client:), restoreObj, @"DisplayBrightness", nil);
                            }
                            pthread_mutex_lock(&gLock);
                            gRestoringBrightness = NO;
                            pthread_mutex_unlock(&gLock);
                            wb_log("wakebright: BSI post-wake restored %.4f (was %.4f)\n", restoreVal, cur);
                        } else {
                            wb_log("wakebright: BSI post-wake ok cur=%.4f saved=%.4f guard=%d\n", cur, restoreVal, stillGuard ? 1 : 0);
                        }
                        [target release];
                    }
                });
            }
            return r;
        }
        if (wb_is_interesting_key(k)) {
            float v = -1.0f;
            BOOL hasV = wb_extract_float(prop, &v);
            wb_log("wakebright: BSI setProp %s=%.4f client=%p\n", [k UTF8String], hasV ? v : -1.0f, client);
            if (hasV && wb_is_brightness_value_key(k) && !wb_is_auto_brightness_key(k)) {
                /* Client-originated DisplayBrightness is an explicit slider/system brightness set. */
                wb_record_awake_brightness("BSI", k, prop, v, client != nil);
            }
        }
    }
    return orig_bsi_setPropClient ? orig_bsi_setPropClient(self, _cmd, prop, key, client) : NO;
}

static BOOL hook_one(Class cls, const char *selName, IMP replacement, IMP *outOrig) {
    if (!cls) return NO;
    SEL sel = sel_registerName(selName);
    Method m = class_getInstanceMethod(cls, sel);
    if (!m) return NO;
    *outOrig = method_getImplementation(m);
    if (*outOrig == replacement) return YES;
    method_setImplementation(m, replacement);
    wb_log("wakebright: hooked -[%s %s]\n", class_getName(cls), selName);
    return YES;
}

static void wb_try_install(int attempt) {
    static BOOL doneAB = NO, doneDisp = NO, doneCont = NO, doneBSI = NO;

    if (!doneAB) {
        Class c = NSClassFromString(@"CBABModuleiOS");
        if (c) {
            hook_one(c, "setProperty:forKey:", (IMP)hook_ab_setProp, (IMP *)&orig_ab_setProp);
            hook_one(c, "sendNotificationForKey:withValue:", (IMP)hook_ab_sendNotif, (IMP *)&orig_ab_sendNotif);
            doneAB = YES;
        }
    }
    if (!doneDisp) {
        Class c = NSClassFromString(@"CBDisplayModuleiOS");
        if (c) {
            hook_one(c, "setProperty:forKey:", (IMP)hook_disp_setProp, (IMP *)&orig_disp_setProp);
            hook_one(c, "handleNotificationForKey:withProperty:", (IMP)hook_disp_handleNotif, (IMP *)&orig_disp_handleNotif);
            doneDisp = YES;
        }
    }
    if (!doneCont) {
        Class c = NSClassFromString(@"CBDisplayContaineriOS");
        if (c) {
            hook_one(c, "setProperty:forKey:", (IMP)hook_cont_setProp, (IMP *)&orig_cont_setProp);
            hook_one(c, "handleNotificationForKey:withProperty:", (IMP)hook_cont_handleNotif, (IMP *)&orig_cont_handleNotif);
            doneCont = YES;
        }
    }
    if (!doneBSI) {
        Class c = NSClassFromString(@"BrightnessSystemInternal");
        if (c) {
            hook_one(c, "setProperty:forKey:client:", (IMP)hook_bsi_setPropClient, (IMP *)&orig_bsi_setPropClient);
            doneBSI = YES;
        }
    }

    if ((!doneAB || !doneDisp || !doneBSI) && attempt < 6) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(500 * NSEC_PER_MSEC)),
                       dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
            wb_try_install(attempt + 1);
        });
    } else if (attempt == 0 || (doneAB && doneDisp && doneBSI)) {
        wb_log("wakebright: install status attempt=%d AB=%d Disp=%d Cont=%d BSI=%d\n",
               attempt, doneAB, doneDisp, doneCont, doneBSI);
    }
}

__attribute__((constructor))
static void wb_init(void) {
    const char *prog = getprogname();
    if (!prog || strcmp(prog, "backboardd") != 0) return;
    wb_log("wakebright: loaded in backboardd pid=%d\n", (int)getpid());
    wb_try_install(0);
}
