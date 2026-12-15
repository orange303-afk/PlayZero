#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>

#include "AudioEngine.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <string>
#include <sys/file.h>
#include <unistd.h>
#include <vector>
#include <cstdarg>

static void pzLog(const char* fmt, ...) {
    static FILE* file = []() -> FILE* {
        const char* path = getenv("PLAYZERO_LOG");
        if (!path || !*path) return nullptr;
        return fopen(path, "a");
    }();
    if (!file) return;
    va_list args;
    va_start(args, fmt);
    std::vfprintf(file, fmt, args);
    va_end(args);
    std::fputc('\n', file);
    std::fflush(file);
}

static const CGFloat kWinW = 519.0;
static const CGFloat kWinH = 141.0;
static const CGFloat kCompactH = 44.0;
static const CGFloat kTitleMaxWidth = 300.0;
static const CGFloat kVolumeYTop = 38.0;
static const CGFloat kVolumeYBottom = 98.0;
static const CGFloat kVolumeHitL = 476.0;
static const CGFloat kSnapThreshold = 10.0;

static NSString* const kOpenFileNotification = @"PlayZeroOpenFile";
static NSString* const kBundleID = @"com.ilyaorange.PlayZero";

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------
struct MacSettings {
    BOOL alwaysOnTop = NO;
    BOOL loop = NO;
    CGFloat volume = 0.80;
    BOOL focusOnLoad = YES;
    int scalePercent = 100;
    BOOL hasWindowPos = NO;
    CGFloat windowX = 0.0;
    CGFloat windowY = 0.0;
};

static BOOL ValidScale(int p) {
    return p == 50 || p == 75 || p == 100 || p == 125 || p == 150 || p == 200;
}

static NSUserDefaults* Defaults() { return [NSUserDefaults standardUserDefaults]; }

static MacSettings LoadSettings() {
    NSUserDefaults* ud = Defaults();
    MacSettings s;
    s.alwaysOnTop = [ud boolForKey:@"AlwaysOnTop"];
    s.loop = [ud boolForKey:@"Loop"];
    int vol = (int)[ud integerForKey:@"Volume"];
    s.volume = std::clamp(vol, 0, 100) / 100.0;
    s.focusOnLoad = [ud objectForKey:@"FocusOnLoad"] ? [ud boolForKey:@"FocusOnLoad"] : YES;
    int sc = (int)[ud integerForKey:@"ScalePercent"];
    s.scalePercent = ValidScale(sc) ? sc : 100;
    if ([ud objectForKey:@"WindowX"] && [ud objectForKey:@"WindowY"]) {
        s.hasWindowPos = YES;
        s.windowX = [ud doubleForKey:@"WindowX"];
        s.windowY = [ud doubleForKey:@"WindowY"];
    }
    return s;
}

static void SaveSettings(const MacSettings& s) {
    NSUserDefaults* ud = Defaults();
    [ud setBool:s.alwaysOnTop forKey:@"AlwaysOnTop"];
    [ud setBool:s.loop forKey:@"Loop"];
    [ud setInteger:(NSInteger)std::lround(std::clamp(s.volume, 0.0, 1.0) * 100.0) forKey:@"Volume"];
    [ud setBool:s.focusOnLoad forKey:@"FocusOnLoad"];
    [ud setInteger:s.scalePercent forKey:@"ScalePercent"];
    if (s.hasWindowPos) {
        [ud setDouble:s.windowX forKey:@"WindowX"];
        [ud setDouble:s.windowY forKey:@"WindowY"];
    }
    [ud synchronize];
}

// ---------------------------------------------------------------------------
// Small utilities
// ---------------------------------------------------------------------------
static std::string ToUtf8(NSString* s) {
    if (!s) return {};
    const char* p = s.UTF8String;
    return p ? std::string(p) : std::string();
}

static NSString* FromUtf8(const std::string& s) {
    if (s.empty()) return @"";
    NSString* r = [NSString stringWithUTF8String:s.c_str()];
    if (r) return r;
    return [[NSString alloc] initWithBytes:s.data() length:s.size() encoding:NSISOLatin1StringEncoding] ?: @"";
}

static NSString* FormatTime(double seconds) {
    if (!(seconds > 0.0) || !std::isfinite(seconds)) return @"0:00";
    long long total = (long long)std::llround(seconds);
    int h = (int)(total / 3600);
    int m = (int)((total % 3600) / 60);
    int s = (int)(total % 60);
    if (h > 0) return [NSString stringWithFormat:@"%d:%02d:%02d", h, m, s];
    return [NSString stringWithFormat:@"%d:%02d", m, s];
}

static NSScreen* ScreenForRect(NSRect r) {
    NSScreen* best = nil;
    CGFloat bestArea = -1.0;
    for (NSScreen* s in [NSScreen screens]) {
        NSRect inter = NSIntersectionRect(s.frame, r);
        CGFloat area = inter.size.width * inter.size.height;
        if (area > bestArea) {
            bestArea = area;
            best = s;
        }
    }
    if (!best || bestArea <= 0.0) {
        NSPoint c = NSMakePoint(NSMidX(r), NSMidY(r));
        CGFloat bestD = 1e30;
        for (NSScreen* s in [NSScreen screens]) {
            CGFloat d = std::hypot(c.x - NSMidX(s.frame), c.y - NSMidY(s.frame));
            if (d < bestD) {
                bestD = d;
                best = s;
            }
        }
    }
    return best ?: [NSScreen mainScreen];
}

static NSRect ClampOriginToScreen(NSRect frame) {
    NSScreen* s = ScreenForRect(frame);
    NSRect vf = s.visibleFrame;
    if (frame.size.width <= vf.size.width) {
        frame.origin.x = std::clamp(frame.origin.x, vf.origin.x, vf.origin.x + vf.size.width - frame.size.width);
    } else {
        frame.origin.x = vf.origin.x;
    }
    if (frame.size.height <= vf.size.height) {
        frame.origin.y = std::clamp(frame.origin.y, vf.origin.y, vf.origin.y + vf.size.height - frame.size.height);
    } else {
        frame.origin.y = vf.origin.y;
    }
    return frame;
}

static NSRect InitialWindowFrame(NSSize size, const MacSettings& s) {
    if (s.hasWindowPos) {
        NSRect r = NSMakeRect(s.windowX, s.windowY, size.width, size.height);
        return ClampOriginToScreen(r);
    }
    NSScreen* scr = [NSScreen mainScreen];
    NSRect vf = scr ? scr.visibleFrame : NSMakeRect(0, 0, 1440, 900);
    return NSMakeRect(vf.origin.x + (vf.size.width - size.width) / 2.0,
                      vf.origin.y + (vf.size.height - size.height) / 2.0,
                      size.width, size.height);
}

// ---------------------------------------------------------------------------
// Drawing helpers (all coordinates are logical DIPs; the view CTM is scaled)
// ---------------------------------------------------------------------------
static void FillRounded(CGContextRef ctx, CGRect r, CGFloat rad, CGFloat rr, CGFloat gg, CGFloat bb, CGFloat a) {
    CGPathRef p = CGPathCreateWithRoundedRect(r, rad, rad, nullptr);
    CGContextAddPath(ctx, p);
    CGContextSetRGBFillColor(ctx, rr, gg, bb, a);
    CGContextFillPath(ctx);
    CGPathRelease(p);
}

static void StrokeRounded(CGContextRef ctx, CGRect r, CGFloat rad, CGFloat rr, CGFloat gg, CGFloat bb, CGFloat a, CGFloat width) {
    CGPathRef p = CGPathCreateWithRoundedRect(r, rad, rad, nullptr);
    CGContextAddPath(ctx, p);
    CGContextSetRGBStrokeColor(ctx, rr, gg, bb, a);
    CGContextSetLineWidth(ctx, width);
    CGContextStrokePath(ctx);
    CGPathRelease(p);
}

static void FillCircle(CGContextRef ctx, CGFloat cx, CGFloat cy, CGFloat radius, CGFloat rr, CGFloat gg, CGFloat bb, CGFloat a) {
    CGContextSetRGBFillColor(ctx, rr, gg, bb, a);
    CGContextFillEllipseInRect(ctx, CGRectMake(cx - radius, cy - radius, radius * 2.0, radius * 2.0));
}

static void StrokeCircle(CGContextRef ctx, CGFloat cx, CGFloat cy, CGFloat radius, CGFloat rr, CGFloat gg, CGFloat bb, CGFloat a, CGFloat width) {
    CGContextSetRGBStrokeColor(ctx, rr, gg, bb, a);
    CGContextSetLineWidth(ctx, width);
    CGContextStrokeEllipseInRect(ctx, CGRectMake(cx - radius, cy - radius, radius * 2.0, radius * 2.0));
}

static void StrokeLine(CGContextRef ctx, CGFloat x1, CGFloat y1, CGFloat x2, CGFloat y2, CGFloat width,
                       CGFloat rr, CGFloat gg, CGFloat bb, CGFloat a) {
    CGContextSetRGBStrokeColor(ctx, rr, gg, bb, a);
    CGContextSetLineWidth(ctx, width);
    CGContextSetLineCap(ctx, kCGLineCapRound);
    CGContextMoveToPoint(ctx, x1, y1);
    CGContextAddLineToPoint(ctx, x2, y2);
    CGContextStrokePath(ctx);
}

static NSColor* Col(CGFloat r, CGFloat g, CGFloat b, CGFloat a = 1.0) {
    return [NSColor colorWithSRGBRed:r green:g blue:b alpha:a];
}

static CGImageRef CreateRibbonMask() {
    const int n = 512;
    uint8_t* data = static_cast<uint8_t*>(std::calloc(static_cast<size_t>(n), 1));
    if (!data) return nullptr;
    for (int i = 0; i < n; ++i) {
        double t = (i + 0.5) / n;
        double a = 1.0;
        if (t < 0.16) a = t / 0.16;
        else if (t > 0.84) a = (1.0 - t) / 0.16;
        a = a * a * (3.0 - 2.0 * a);
        data[i] = static_cast<uint8_t>(std::lround(std::clamp(a, 0.0, 1.0) * 255.0));
    }
    CGColorSpaceRef space = CGColorSpaceCreateDeviceGray();
    CGDataProviderRef provider = CGDataProviderCreateWithData(nullptr, data, n, [](void*, const void* p, size_t) {
        std::free(const_cast<void*>(p));
    });
    CGImageRef img = CGImageCreate(static_cast<size_t>(n), 1, 8, 8, static_cast<size_t>(n), space,
                                   kCGImageAlphaNone, provider, nullptr, false, kCGRenderingIntentDefault);
    CGDataProviderRelease(provider);
    CGColorSpaceRelease(space);
    return img;
}

// ---------------------------------------------------------------------------
// About window
// ---------------------------------------------------------------------------
@class AboutWindow;

@interface AboutContentView : NSView
@property (nonatomic, weak) AboutWindow* owner;
@property (nonatomic, assign) CGFloat uiScale;
@end

@interface AboutWindow : NSWindow
@property (nonatomic, strong) AboutContentView* aboutView;
@property (nonatomic, strong) NSVisualEffectView* effect;
@property (nonatomic, weak) NSWindow* playerWindow;
@property (nonatomic, weak) NSView* playerView;
@property (nonatomic, assign) CGFloat uiScale;
- (instancetype)initWithPlayerWindow:(NSWindow*)player scale:(CGFloat)uiScale;
- (void)showOverPlayer;
- (void)closeAbout;
@end

@implementation AboutContentView {
    int _focused;
}
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent*)e { return YES; }
- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) _focused = -1;
    return self;
}
- (NSRect)viewBounds { return NSMakeRect(0, 0, 300.0, 242.0); }
- (NSArray<NSString*>*)links {
    return @[
        @"https://ilyaorange.bandcamp.com",
        @"https://naukograd.bandcamp.com",
        @"https://ilyaorange.gumroad.com",
        @"https://ko-fi.com/ilyaorange",
        @"https://boosty.to/ilyaorange"
    ];
}
- (CGFloat)linkY:(int)i { return 62.0 + i * 25.0 + (i >= 3 ? 26.0 : 0.0); }
- (NSPoint)logicalPoint:(NSEvent*)event {
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    return NSMakePoint(p.x / self.uiScale, p.y / self.uiScale);
}
- (int)hitAt:(NSPoint)p {
    if (p.x >= 300.0 - 36.0 && p.y >= 0.0 && p.y < 36.0) return 5;
    for (int i = 0; i < 5; ++i) {
        if (p.x >= 17.0 && p.x <= 284.0 && p.y >= [self linkY:i] && p.y < [self linkY:i] + 23.0) return i;
    }
    return -1;
}
- (void)activate:(int)item {
    if (item == 5) {
        [self.owner closeAbout];
    } else if (item >= 0 && item < 5) {
        NSURL* url = [NSURL URLWithString:[self links][item]];
        if (url) [[NSWorkspace sharedWorkspace] openURL:url];
    }
}
- (void)updateTracking {
    [self.window invalidateCursorRectsForView:self];
}
- (void)mouseMoved:(NSEvent*)event {
    int f = [self hitAt:[self logicalPoint:event]];
    if (f != _focused) {
        _focused = f;
        [self setNeedsDisplay:YES];
    }
    if (_focused >= 0) [[NSCursor pointingHandCursor] set];
    else [[NSCursor arrowCursor] set];
}
- (void)mouseDown:(NSEvent*)event {
    [self.window makeFirstResponder:self];
    int f = [self hitAt:[self logicalPoint:event]];
    [self activate:f];
}
- (void)keyDown:(NSEvent*)event {
    if (event.keyCode == 53) {
        [self.owner closeAbout];
    } else if (event.keyCode == 36 || event.keyCode == 76) {
        [self activate:_focused];
    } else if (event.keyCode == 48) {
        _focused = (_focused + 7) % 6;
        [self setNeedsDisplay:YES];
    } else {
        [super keyDown:event];
    }
}
- (void)drawRect:(NSRect)dirty {
    CGContextRef ctx = [[NSGraphicsContext currentContext] CGContext];
    if (!ctx) return;
    CGContextSaveGState(ctx);
    CGContextScaleCTM(ctx, self.uiScale, self.uiScale);
    CGContextSetShouldAntialias(ctx, true);

    CGRect panel = CGRectMake(0.5, 0.5, 299.0, 241.0);
    FillRounded(ctx, panel, 10.5, 0.042, 0.060, 0.105, 0.36);
    FillRounded(ctx, CGRectMake(1.0, 1.0, 298.0, 1.2), 0.6, 1.0, 1.0, 1.0, 0.045);
    StrokeRounded(ctx, panel, 10.5, 1.0, 1.0, 1.0, 0.14, 1.0);

    NSFont* heading = [NSFont systemFontOfSize:18.0 weight:NSFontWeightRegular];
    NSFont* body = [NSFont systemFontOfSize:12.0 weight:NSFontWeightRegular];
    auto drawText = [&](NSString* str, CGFloat x, CGFloat y, NSFont* font, NSColor* color) {
        NSDictionary* attrs = @{NSFontAttributeName: font, NSForegroundColorAttributeName: color};
        [str drawAtPoint:NSMakePoint(x, y) withAttributes:attrs];
    };
    NSColor* white = Col(0.95, 0.97, 1.0);
    NSColor* muted = Col(0.79, 0.84, 0.90);
    drawText(@"PlayZero", 18.0, 10.0, heading, white);
    drawText(@"by Ilya Orange", 19.0, 34.0, body, muted);
    drawText(@"Support", 19.0, 139.0, body, muted);
    NSArray<NSString*>* links = [self links];
    for (int i = 0; i < 5; ++i) {
        NSColor* c = (_focused == i) ? white : Col(0.66, 0.84, 1.0);
        drawText(links[i], 19.0, [self linkY:i], body, c);
    }
    drawText(@"×", 300.0 - 25.0, 8.0, heading, _focused == 5 ? white : muted);
    CGContextRestoreGState(ctx);
}
@end

@implementation AboutWindow
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return YES; }
- (instancetype)initWithPlayerWindow:(NSWindow*)player scale:(CGFloat)uiScale {
    self = [super initWithContentRect:NSMakeRect(0, 0, 300.0 * uiScale, 242.0 * uiScale)
                            styleMask:NSWindowStyleMaskBorderless
                              backing:NSBackingStoreBuffered
                                defer:NO];
    if (!self) return nil;
    self.playerWindow = player;
    self.uiScale = uiScale;
    [self setOpaque:NO];
    [self setBackgroundColor:[NSColor clearColor]];
    [self setHasShadow:YES];
    [self setReleasedWhenClosed:NO];
    [self setTitle:@"About PlayZero"];
    [self setLevel:NSFloatingWindowLevel];
    NSView* content = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 300.0 * uiScale, 242.0 * uiScale)];
    content.wantsLayer = YES;
    NSVisualEffectView* effect = [[NSVisualEffectView alloc] initWithFrame:content.bounds];
    effect.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    effect.material = NSVisualEffectMaterialHUDWindow;
    effect.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    effect.state = NSVisualEffectStateActive;
    effect.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    effect.wantsLayer = YES;
    effect.layer.cornerRadius = 10.5 * uiScale;
    effect.layer.masksToBounds = YES;
    [content addSubview:effect];
    AboutContentView* av = [[AboutContentView alloc] initWithFrame:content.bounds];
    av.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    av.owner = self;
    av.uiScale = uiScale;
    av.wantsLayer = YES;
    av.layer.backgroundColor = [NSColor clearColor].CGColor;
    [effect addSubview:av];
    self.aboutView = av;
    self.effect = effect;
    [self setContentView:content];
    return self;
}
- (void)showOverPlayer {
    if (!self.playerWindow) return;
    NSRect pf = self.playerWindow.frame;
    NSRect f = self.frame;
    f.origin.x = pf.origin.x + (pf.size.width - f.size.width) / 2.0;
    f.origin.y = pf.origin.y + (pf.size.height - f.size.height) / 2.0;
    f = ClampOriginToScreen(f);
    [self setFrame:f display:YES];
    [self.playerWindow addChildWindow:self ordered:NSWindowAbove];
    [self makeKeyAndOrderFront:nil];
    [self makeFirstResponder:self.aboutView];
}
- (void)closeAbout {
    NSWindow* parent = self.playerWindow;
    [parent removeChildWindow:self];
    [self orderOut:nil];
    if (parent) {
        [parent makeKeyAndOrderFront:nil];
        if (self.playerView) [parent makeFirstResponder:self.playerView];
    }
}
- (void)dealloc {
    if (self.playerWindow) [self.playerWindow removeChildWindow:self];
}
@end

// ---------------------------------------------------------------------------
// Player view
// ---------------------------------------------------------------------------
@class PlayZeroView;

enum class Hot : int {
    None = 0,
    Close,
    Play,
    Pause,
    Loop,
    Title,
    Seek,
    Volume,
    Count
};
static constexpr int kHotCount = static_cast<int>(Hot::Count);

static inline bool InRect(CGFloat x, CGFloat y, CGFloat l, CGFloat t, CGFloat r, CGFloat b) {
    return x >= l && x <= r && y >= t && y <= b;
}

@interface PlayZeroView : NSView
- (instancetype)initWithFrame:(NSRect)frame;
- (void)startPlayer;
- (void)shutdownPlayer;
- (void)saveWindowState;
- (void)openFileFromExternal:(NSString*)path;
- (void)openFileDirect:(NSString*)path;
- (BOOL)focusOnLoad;
- (void)setCollapsed:(BOOL)compact;
- (void)showAbout;
- (void)activatePlayerWindow;
- (void)suppressNextActivation;
- (void)returnFocusAwayFromPlayer;
- (NSRect)windowFrameForLogicalCompact:(BOOL)compact;
@end

@implementation PlayZeroView {
    AudioEngine* _engine;
    MacSettings _settings;
    TrackSnapshot _snap;
    CGFloat _uiScale;
    CGFloat _scale;           // uiScale, kept as CGFloat alias
    BOOL _collapsed;
    BOOL _draggingSeek;
    double _dragPos;
    BOOL _draggingVolume;
    BOOL _draggingWindow;
    NSPoint _dragStartMouse;
    NSPoint _dragStartOrigin;
    BOOL _displayFilenameOnly;
    BOOL _titleToggledOnDown;
    BOOL _suppressNextActivation;
    double _suppressActivationUntil;
    CGFloat _titleHitRight;
    CGFloat _visualVolume;
    double _lastFrame;
    double _toastUntil;
    double _volumeToastUntil;
    double _noDeviceSince;
    BOOL _noDeviceToastShown;
    std::string _toastText;
    BOOL _toastSuccess;
    uint64_t _seenTrackId;
    uint64_t _seenErrorSerial;
    Hot _hot;
    std::array<float, kHotCount> _hover;
    std::array<float, AudioEngine::kSpectrumBands> _spectrumSmooth;
    std::array<float, AudioEngine::kSpectrumBands> _spectrumCurve;
    CGImageRef _ribbonMask;
    AboutWindow* _aboutWindow;
    NSTimer* _timer;
    NSTrackingArea* _tracking;
    NSFont* _titleFont;
    NSFont* _timeFont;
    NSFont* _pillFont;
}
- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return NO; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent*)event { return YES; }
- (BOOL)canBecomeKeyView { return YES; }

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (!self) return nil;
    _engine = new AudioEngine();
    _settings = LoadSettings();
    _uiScale = _settings.scalePercent / 100.0;
    _scale = _uiScale;
    _collapsed = NO;
    _displayFilenameOnly = NO;
    _titleToggledOnDown = NO;
    _titleHitRight = 13.0;
    _visualVolume = (CGFloat)_settings.volume;
    _hot = Hot::None;
    _hover.fill(0.0f);
    _spectrumSmooth.fill(0.0f);
    _spectrumCurve.fill(0.0f);
    _lastFrame = 0.0;
    _toastUntil = 0.0;
    _volumeToastUntil = 0.0;
    _ribbonMask = CreateRibbonMask();
    _titleFont = [NSFont systemFontOfSize:11.5 weight:NSFontWeightRegular];
    _timeFont = [NSFont systemFontOfSize:11.5 weight:NSFontWeightRegular];
    _pillFont = [NSFont systemFontOfSize:10.5 weight:NSFontWeightSemibold];
    self.wantsLayer = YES;
    self.layer.backgroundColor = [NSColor clearColor].CGColor;
    self.layer.opaque = NO;
    [self createTrackingArea];
    [self registerForDraggedTypes:@[NSPasteboardTypeFileURL]];
    self.window.acceptsMouseMovedEvents = YES;
    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(appDidBecomeActive:)
                                                 name:NSApplicationDidBecomeActiveNotification
                                               object:nil];
    return self;
}

- (void)dealloc {
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [self shutdownPlayer];
    delete _engine;
    _engine = nullptr;
    if (_ribbonMask) CGImageRelease(_ribbonMask);
}

- (void)returnFocusAwayFromPlayer {
    id del = [NSApp delegate];
    if ([del respondsToSelector:@selector(returnFocusAwayFromPlayer)]) {
        [del performSelector:@selector(returnFocusAwayFromPlayer)];
    } else if ([NSApp isActive]) {
        [NSApp deactivate];
    }
}
- (void)suppressNextActivation {
    _suppressNextActivation = YES;
    _suppressActivationUntil = CACurrentMediaTime() + 1.2;
    pzLog("focus: suppress activation");
    for (double delay : {0.0, 0.12, 0.30, 0.55, 0.9}) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(delay * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
            if (self->_suppressNextActivation && CACurrentMediaTime() <= self->_suppressActivationUntil) {
                if ([NSApp isActive]) {
                    pzLog("focus: return attempt delay=%.2f", delay);
                    [self returnFocusAwayFromPlayer];
                } else {
                    pzLog("focus: not active at delay=%.2f", delay);
                }
            }
        });
    }
}
- (void)appDidBecomeActive:(NSNotification*)note {
    pzLog("focus: didBecomeActive suppress=%d withinWindow=%d", _suppressNextActivation ? 1 : 0, CACurrentMediaTime() <= _suppressActivationUntil ? 1 : 0);
    if (_suppressNextActivation && CACurrentMediaTime() <= _suppressActivationUntil) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.08 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
            if (self->_suppressNextActivation && [NSApp isActive]) {
                pzLog("focus: return from active notification");
                [self returnFocusAwayFromPlayer];
            }
        });
    } else if (CACurrentMediaTime() > _suppressActivationUntil) {
        _suppressNextActivation = NO;
    }
}

- (void)createTrackingArea {
    if (_tracking) [self removeTrackingArea:_tracking];
    _tracking = [[NSTrackingArea alloc] initWithRect:self.bounds
                                             options:(NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited |
                                                      NSTrackingActiveAlways | NSTrackingInVisibleRect)
                                               owner:self
                                            userInfo:nil];
    [self addTrackingArea:_tracking];
}

- (void)viewDidMoveToWindow {
    [super viewDidMoveToWindow];
    if (self.window) {
        self.window.acceptsMouseMovedEvents = YES;
        [self.window makeFirstResponder:self];
    }
}

// ------------------------- helpers / state -------------------------
- (void)setHoverFromEvent:(NSEvent*)event {
    NSPoint vp = [self convertPoint:event.locationInWindow fromView:nil];
    NSPoint p = NSMakePoint(vp.x / _scale, vp.y / _scale);
    [self updateHot:p.x y:p.y];
}
- (void)updateHot:(CGFloat)x y:(CGFloat)y {
    Hot old = _hot;
    if (_draggingSeek) _hot = Hot::Seek;
    else if (_draggingVolume) _hot = Hot::Volume;
    else _hot = [self hitAtX:x y:y];
    if (_hot != old) [self updateCursor];
}
- (void)updateCursor {
    if (_hot != Hot::None) [[NSCursor pointingHandCursor] set];
    else [[NSCursor arrowCursor] set];
}
- (BOOL)inHeaderX:(CGFloat)x y:(CGFloat)y {
    return x >= 0.0 && x < 485.0 && y >= 0.0 && y < 30.0;
}
- (Hot)hitAtX:(CGFloat)x y:(CGFloat)y {
    if (_collapsed) {
        if (InRect(x, y, 6.0, 2.0, 46.0, kCompactH - 2.0)) return Hot::Play;
        if (InRect(x, y, 94.0, 2.0, 476.0, kCompactH - 2.0)) return Hot::Seek;
        return Hot::None;
    }
    if (InRect(x, y, 485.0, 0.0, kWinW, 36.0)) return Hot::Close;
    if (InRect(x, y, 2.0, 29.0, 37.0, 55.0)) return Hot::Play;
    if (InRect(x, y, 2.0, 55.0, 37.0, 81.0)) return Hot::Pause;
    if (InRect(x, y, 2.0, 81.0, 37.0, 107.0)) return Hot::Loop;
    if (InRect(x, y, 48.0, 104.0, 463.0, 137.0)) return Hot::Seek;
    if (InRect(x, y, kVolumeHitL, 28.0, kWinW, 106.0)) return Hot::Volume;
    if ([self tagsAvailable] && InRect(x, y, 13.0, 5.0, _titleHitRight, 29.0)) return Hot::Title;
    return Hot::None;
}
- (BOOL)tagsAvailable {
    return !_snap.artist.empty() || !_snap.title.empty();
}
- (NSString*)tagsText {
    NSString* artist = FromUtf8(_snap.artist);
    NSString* title = FromUtf8(_snap.title);
    if (artist.length && title.length) return [NSString stringWithFormat:@"%@ - %@", artist, title];
    if (title.length) return title;
    return artist;
}
- (CGFloat)volumeFromY:(CGFloat)y {
    return std::clamp((kVolumeYBottom - y) / (kVolumeYBottom - kVolumeYTop), 0.0, 1.0);
}
- (CGFloat)seekX1 { return _collapsed ? 102.0 : 57.0; }
- (CGFloat)seekX2 { return _collapsed ? 466.0 : 451.0; }
- (double)seekFromX:(CGFloat)x {
    CGFloat f = std::clamp((x - [self seekX1]) / ([self seekX2] - [self seekX1]), 0.0, 1.0);
    return _snap.duration > 0.0 ? f * _snap.duration : 0.0;
}
- (void)setVolume:(CGFloat)v {
    v = std::clamp(v, 0.0, 1.0);
    _settings.volume = v;
    _engine->setVolume((float)v);
    _volumeToastUntil = CACurrentMediaTime() + 1.3;
    SaveSettings(_settings);
}
- (void)setLoop:(BOOL)l {
    _settings.loop = l;
    _engine->setLoop(l);
    SaveSettings(_settings);
}
- (void)saveWindowState {
    if (!self.window) return;
    NSRect f = self.window.frame;
    _settings.hasWindowPos = YES;
    _settings.windowX = f.origin.x;
    _settings.windowY = f.origin.y;
}
- (void)applyFocusBehaviorForExternalOpen {
    pzLog("focus: external open focusOnLoad=%d appActive=%d", _settings.focusOnLoad ? 1 : 0, [NSApp isActive] ? 1 : 0);
    if (_settings.focusOnLoad) {
        _suppressNextActivation = NO;
        [self activatePlayerWindow];
    } else {
        [self suppressNextActivation];
        if ([NSApp isActive]) [self returnFocusAwayFromPlayer];
    }
}
- (void)activatePlayerWindow {
    if (!self.window) return;
    [NSApp activateIgnoringOtherApps:YES];
    [self.window makeKeyAndOrderFront:nil];
    [self.window makeFirstResponder:self];
}
- (void)openFileDirect:(NSString*)path {
    if (!path.length) return;
    _displayFilenameOnly = NO;
    _draggingSeek = NO;
    _draggingVolume = NO;
    _toastText.clear();
    _toastSuccess = NO;
    _displayFilenameOnly = NO;
    _engine->openFile(ToUtf8(path), true);
    [self setNeedsDisplay:YES];
}
- (void)openFileFromExternal:(NSString*)path {
    if (!path.length) return;
    [self openFileDirect:path];
    [self applyFocusBehaviorForExternalOpen];
}
- (BOOL)focusOnLoad { return _settings.focusOnLoad; }
- (CGFloat)uiScale { return _uiScale; }

// ------------------------- lifecycle -------------------------
- (void)startPlayer {
    _engine->setVolume((float)_settings.volume);
    _engine->setLoop(_settings.loop);
    _engine->start();
    if (!_timer) {
        _timer = [NSTimer timerWithTimeInterval:1.0 / 60.0 target:self selector:@selector(tick) userInfo:nil repeats:YES];
        [[NSRunLoop mainRunLoop] addTimer:_timer forMode:NSRunLoopCommonModes];
    }
    if (getenv("PLAYZERO_START_COLLAPSED")) {
        dispatch_async(dispatch_get_main_queue(), ^{ [self setCollapsed:YES]; });
    }
    if (getenv("PLAYZERO_START_ABOUT")) {
        dispatch_async(dispatch_get_main_queue(), ^{ [self showAbout]; });
    }
}
- (void)shutdownPlayer {
    if (_timer) {
        [_timer invalidate];
        _timer = nil;
    }
    if (_engine) {
        _engine->shutdown();
    }
    if (_aboutWindow) {
        [_aboutWindow closeAbout];
        _aboutWindow = nil;
    }
    [self saveWindowState];
    SaveSettings(_settings);
}
- (void)tick {
    TrackSnapshot s = _engine->snapshot();
    double now = CACurrentMediaTime();
    double dt = _lastFrame > 0.0 ? std::clamp(now - _lastFrame, 0.0, 0.1) : 0.016;
    _lastFrame = now;

    if (s.trackId != _seenTrackId) {
        _seenTrackId = s.trackId;
        _displayFilenameOnly = NO;
        _draggingSeek = NO;
    }
    if (s.errorSerial != _seenErrorSerial) {
        _seenErrorSerial = s.errorSerial;
        if (!s.error.empty()) {
            _toastText = s.error;
            _toastSuccess = NO;
            _toastUntil = now + 5.2;
        }
    }
    if (s.error.empty() && _settings.loop != s.loop) _settings.loop = s.loop;
    _snap = s;

    std::array<float, AudioEngine::kSpectrumBands> raw{};
    _engine->getSpectrum(raw);
    const float kAttack = 1.0f - std::exp(-(float)dt / 0.045f);
    const float kRelease = 1.0f - std::exp(-(float)dt / 0.22f);
    for (int i = 0; i < AudioEngine::kSpectrumBands; ++i) {
        size_t idx = (size_t)i;
        float target = std::clamp(raw[idx], 0.0f, 1.0f);
        float k = target > _spectrumSmooth[idx] ? kAttack : kRelease;
        _spectrumSmooth[idx] += (target - _spectrumSmooth[idx]) * k;
    }
    // Spatial blur over the log-spaced bands (same as the Windows build).
    std::array<float, AudioEngine::kSpectrumBands> curve = _spectrumSmooth;
    std::array<float, AudioEngine::kSpectrumBands> temp{};
    for (int pass = 0; pass < 9; ++pass) {
        for (int i = 0; i < AudioEngine::kSpectrumBands; ++i) {
            int a = std::max(0, i - 1);
            int b = std::min(AudioEngine::kSpectrumBands - 1, i + 1);
            temp[(size_t)i] = 0.25f * curve[(size_t)a] + 0.50f * curve[(size_t)i] + 0.25f * curve[(size_t)b];
        }
        curve = temp;
    }
    for (int i = 0; i < AudioEngine::kSpectrumBands; ++i) {
        _spectrumCurve[(size_t)i] = 0.95f * (1.0f - std::exp(-curve[(size_t)i] * 3.30f));
    }
    const float kv = 1.0f - std::exp(-(float)dt / 0.10f);
    _visualVolume += ((CGFloat)_settings.volume - _visualVolume) * kv;

    const float kh = 1.0f - std::exp(-(float)dt / 0.045f);
    for (int i = 0; i < kHotCount; ++i) {
        float target = (static_cast<int>(_hot) == i) ? 1.0f : 0.0f;
        _hover[(size_t)i] += (target - _hover[(size_t)i]) * kh;
    }

    if (_snap.playing && _snap.hasFile && !_snap.deviceOk) {
        if (_noDeviceSince == 0.0) _noDeviceSince = now;
        if (now - _noDeviceSince > 1.2 && !_noDeviceToastShown) {
            _noDeviceToastShown = YES;
            _toastText = "No audio output device";
            _toastSuccess = NO;
            _toastUntil = now + 4.2;
        }
    } else {
        _noDeviceSince = 0.0;
        if (_snap.deviceOk) _noDeviceToastShown = NO;
    }
    if (!_toastText.empty() && now >= _toastUntil) _toastText.clear();
    [self setNeedsDisplay:YES];
}

// ------------------------- collapsing / scaling -------------------------
- (NSRect)windowFrameForLogicalCompact:(BOOL)compact {
    NSRect old = self.window ? self.window.frame : NSMakeRect(0, 0, kWinW * _scale, kWinH * _scale);
    CGFloat top = old.origin.y + old.size.height;
    CGFloat w = kWinW * _scale;
    CGFloat h = (compact ? kCompactH : kWinH) * _scale;
    NSRect f = NSMakeRect(old.origin.x, top - h, w, h);
    return ClampOriginToScreen(f);
}
- (void)updateEffectCorner {
    NSView* cv = self.window.contentView;
    NSMutableArray<NSView*>* views = [NSMutableArray array];
    if (cv) [views addObject:cv];
    if (cv) [views addObjectsFromArray:cv.subviews];
    for (NSView* v in views) {
        if ([v isKindOfClass:[NSVisualEffectView class]]) {
            v.wantsLayer = YES;
            v.layer.cornerRadius = (_collapsed ? 10.5 : 8.5) * _scale;
            v.layer.masksToBounds = YES;
            v.needsDisplay = YES;
        }
    }
}
- (void)setCollapsed:(BOOL)compact {
    if (_collapsed == compact || !self.window) return;
    _collapsed = compact;
    _draggingSeek = NO;
    _draggingVolume = NO;
    _draggingWindow = NO;
    _titleToggledOnDown = NO;
    _hot = Hot::None;
    NSRect f = [self windowFrameForLogicalCompact:compact];
    [self.window setFrame:f display:YES];
    [self updateEffectCorner];
    [self saveWindowState];
    SaveSettings(_settings);
    [self setNeedsDisplay:YES];
    [self.window makeFirstResponder:self];
}
- (void)setScalePercent:(int)percent {
    if (!ValidScale(percent) || _settings.scalePercent == percent || !self.window) return;
    _settings.scalePercent = percent;
    _uiScale = percent / 100.0;
    _scale = _uiScale;
    _titleHitRight = 13.0;
    [self createTrackingArea];
    NSRect f = [self windowFrameForLogicalCompact:_collapsed];
    [self.window setFrame:f display:YES];
    [self updateEffectCorner];
    [self saveWindowState];
    SaveSettings(_settings);
    [self setNeedsDisplay:YES];
}

// ------------------------- actions -------------------------
- (void)closePlayer {
    [self saveWindowState];
    SaveSettings(_settings);
    [NSApp terminate:nil];
}
- (void)showAbout {
    if (_aboutWindow && _aboutWindow.isVisible) {
        [_aboutWindow showOverPlayer];
        return;
    }
    _aboutWindow = nil;
    AboutWindow* aw = [[AboutWindow alloc] initWithPlayerWindow:self.window scale:_scale];
    aw.playerView = self;
    _aboutWindow = aw;
    [aw showOverPlayer];
}
- (void)openFilePanel {
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.allowsMultipleSelection = NO;
    panel.canChooseDirectories = NO;
    panel.allowsOtherFileTypes = YES;
    panel.title = @"Open Audio File";
    if ([panel runModal] == NSModalResponseOK) {
        NSURL* url = panel.URL;
        if (url) [self openFileFromExternal:url.path];
    }
    [self.window makeKeyAndOrderFront:nil];
    [self.window makeFirstResponder:self];
}

// ------------------------- mouse -------------------------
- (NSPoint)logicalPointForEvent:(NSEvent*)event {
    NSPoint vp = [self convertPoint:event.locationInWindow fromView:nil];
    return NSMakePoint(vp.x / _scale, vp.y / _scale);
}
- (void)mouseMoved:(NSEvent*)event {
    [self setHoverFromEvent:event];
    [self updateCursor];
}
- (void)mouseEntered:(NSEvent*)event {
    [self setHoverFromEvent:event];
    [self updateCursor];
}
- (void)mouseExited:(NSEvent*)event {
    if (!_draggingSeek && !_draggingVolume && !_draggingWindow) {
        _hot = Hot::None;
        [self updateCursor];
    }
}
- (void)mouseDown:(NSEvent*)event {
    [self.window makeFirstResponder:self];
    NSPoint p = [self logicalPointForEvent:event];
    if (event.clickCount >= 2) {
        if (_collapsed) {
            [self setCollapsed:NO];
            return;
        }
        if ([self inHeaderX:p.x y:p.y]) {
            if (_titleToggledOnDown) {
                _displayFilenameOnly = !_displayFilenameOnly;
                _titleToggledOnDown = NO;
            }
            [self setCollapsed:YES];
        }
        return;
    }
    _titleToggledOnDown = NO;
    Hot hit = [self hitAtX:p.x y:p.y];
    switch (hit) {
        case Hot::Close:
            [self closePlayer];
            return;
        case Hot::Play:
            if (_snap.hasFile) {
                if (_collapsed) _engine->togglePlay();
                else _engine->play();
            }
            break;
        case Hot::Pause:
            if (_snap.hasFile) _engine->pause();
            break;
        case Hot::Loop:
            [self setLoop:!_settings.loop];
            break;
        case Hot::Title:
            if ([self tagsAvailable]) {
                _displayFilenameOnly = !_displayFilenameOnly;
                _titleToggledOnDown = YES;
            }
            break;
        case Hot::Seek:
            if (_snap.hasFile && _snap.duration > 0.0) {
                _draggingSeek = YES;
                _dragPos = [self seekFromX:p.x];
                _hot = Hot::Seek;
            }
            break;
        case Hot::Volume:
            if (!_collapsed) {
                _draggingVolume = YES;
                [self setVolume:[self volumeFromY:p.y]];
                _hot = Hot::Volume;
            }
            break;
        default:
            _draggingWindow = YES;
            _dragStartMouse = [NSEvent mouseLocation];
            _dragStartOrigin = self.window.frame.origin;
            [[NSCursor closedHandCursor] set];
            break;
    }
    [self setNeedsDisplay:YES];
}
- (void)mouseDragged:(NSEvent*)event {
    if (_draggingWindow) {
        NSPoint cur = [NSEvent mouseLocation];
        NSRect f = self.window.frame;
        f.origin.x = _dragStartOrigin.x + (cur.x - _dragStartMouse.x);
        f.origin.y = _dragStartOrigin.y + (cur.y - _dragStartMouse.y);
        NSScreen* scr = ScreenForRect(f);
        NSRect vf = scr.visibleFrame;
        const CGFloat th = kSnapThreshold;
        if (std::fabs(f.origin.x - vf.origin.x) <= th) f.origin.x = vf.origin.x;
        else if (std::fabs(NSMaxX(f) - NSMaxX(vf)) <= th) f.origin.x = NSMaxX(vf) - f.size.width;
        if (std::fabs(f.origin.y - vf.origin.y) <= th) f.origin.y = vf.origin.y;
        else if (std::fabs(NSMaxY(f) - NSMaxY(vf)) <= th) f.origin.y = NSMaxY(vf) - f.size.height;
        [self.window setFrameOrigin:f.origin];
        return;
    }
    NSPoint p = [self logicalPointForEvent:event];
    if (_draggingSeek) {
        _dragPos = [self seekFromX:p.x];
        _hot = Hot::Seek;
    } else if (_draggingVolume && !_collapsed) {
        [self setVolume:[self volumeFromY:p.y]];
        _hot = Hot::Volume;
    }
    [self setNeedsDisplay:YES];
}
- (void)mouseUp:(NSEvent*)event {
    if (_draggingWindow) {
        _draggingWindow = NO;
        [self saveWindowState];
        SaveSettings(_settings);
        [self updateCursor];
    }
    if (_draggingSeek) {
        _draggingSeek = NO;
        _engine->seek(_dragPos);
    }
    if (_draggingVolume) {
        _draggingVolume = NO;
        SaveSettings(_settings);
    }
    [self setNeedsDisplay:YES];
}
- (void)rightMouseDown:(NSEvent*)event {
    [self.window makeFirstResponder:self];
    NSMenu* menu = [[NSMenu alloc] initWithTitle:@""];
    menu.autoenablesItems = NO;
    auto addToggle = [&](NSString* title, BOOL on, SEL action) {
        NSMenuItem* it = [[NSMenuItem alloc] initWithTitle:title action:action keyEquivalent:@""];
        it.target = self;
        it.state = on ? NSControlStateValueOn : NSControlStateValueOff;
        [menu addItem:it];
    };
    addToggle(@"Always on top", _settings.alwaysOnTop, @selector(menuToggleAlwaysOnTop:));
    addToggle(@"Focus on loading", _settings.focusOnLoad, @selector(menuToggleFocusOnLoad:));

    NSMenuItem* scaleItem = [[NSMenuItem alloc] initWithTitle:@"Scale" action:nil keyEquivalent:@""];
    NSMenu* sub = [[NSMenu alloc] initWithTitle:@"Scale"];
    sub.autoenablesItems = NO;
    const int scales[] = {50, 75, 100, 125, 150, 200};
    for (int pct : scales) {
        NSMenuItem* it = [[NSMenuItem alloc] initWithTitle:[NSString stringWithFormat:@"%d%%", pct]
                                                    action:@selector(menuSetScale:)
                                             keyEquivalent:@""];
        it.target = self;
        it.tag = pct;
        it.state = (_settings.scalePercent == pct) ? NSControlStateValueOn : NSControlStateValueOff;
        [sub addItem:it];
    }
    scaleItem.submenu = sub;
    [menu addItem:scaleItem];
    [menu addItem:[NSMenuItem separatorItem]];
    NSMenuItem* open = [[NSMenuItem alloc] initWithTitle:@"Open File…" action:@selector(menuOpenFile:) keyEquivalent:@""];
    open.target = self;
    [menu addItem:open];
    [menu addItem:[NSMenuItem separatorItem]];
    NSMenuItem* about = [[NSMenuItem alloc] initWithTitle:@"About" action:@selector(menuAbout:) keyEquivalent:@""];
    about.target = self;
    [menu addItem:about];
    [NSMenu popUpContextMenu:menu withEvent:event forView:self];
}
- (void)menuToggleAlwaysOnTop:(NSMenuItem*)item {
    _settings.alwaysOnTop = !_settings.alwaysOnTop;
    self.window.level = _settings.alwaysOnTop ? NSFloatingWindowLevel : NSNormalWindowLevel;
    SaveSettings(_settings);
}
- (void)menuToggleFocusOnLoad:(NSMenuItem*)item {
    _settings.focusOnLoad = !_settings.focusOnLoad;
    SaveSettings(_settings);
}
- (void)menuSetScale:(NSMenuItem*)item {
    [self setScalePercent:item.tag];
}
- (void)menuOpenFile:(NSMenuItem*)item {
    [self openFilePanel];
}
- (void)menuAbout:(NSMenuItem*)item {
    [self showAbout];
}
- (void)scrollWheel:(NSEvent*)event {
    NSPoint vp = [self convertPoint:event.locationInWindow fromView:nil];
    CGFloat x = vp.x / _scale;
    CGFloat y = vp.y / _scale;
    CGFloat dy = event.scrollingDeltaY;
    if (event.hasPreciseScrollingDeltas) dy /= 28.0;
    if (dy == 0.0) return;
    static CGFloat volAccum = 0.0;
    static CGFloat seekAccum = 0.0;
    bool overVolume = !_collapsed && InRect(x, y, kVolumeHitL, 28.0, kWinW, 106.0);
    bool overSeek = _collapsed ? InRect(x, y, 94.0, 0.0, 476.0, kCompactH)
                               : InRect(x, y, 48.0, 104.0, 463.0, 137.0);
    if (overVolume) {
        volAccum += dy;
        while (volAccum >= 1.0) { [self setVolume:_settings.volume + 0.05]; volAccum -= 1.0; }
        while (volAccum <= -1.0) { [self setVolume:_settings.volume - 0.05]; volAccum += 1.0; }
    } else if (overSeek) {
        seekAccum += dy;
        while (seekAccum >= 1.0) {
            if (_snap.hasFile && _snap.duration > 0.0) _engine->seekRelative(5.0);
            seekAccum -= 1.0;
        }
        while (seekAccum <= -1.0) {
            if (_snap.hasFile && _snap.duration > 0.0) _engine->seekRelative(-5.0);
            seekAccum += 1.0;
        }
    }
}
- (void)keyDown:(NSEvent*)event {
    switch (event.keyCode) {
        case 53: [self closePlayer]; return; // Esc
        case 49: if (_snap.hasFile) _engine->togglePlay(); return; // Space
        case 123: if (_snap.hasFile && _snap.duration > 0.0) _engine->seekRelative(-5.0); return;
        case 124: if (_snap.hasFile && _snap.duration > 0.0) _engine->seekRelative(5.0); return;
        case 126: [self setVolume:_settings.volume + 0.05]; return;
        case 125: [self setVolume:_settings.volume - 0.05]; return;
        default: break;
    }
    [super keyDown:event];
}
- (void)otherMouseDown:(NSEvent*)event { [super otherMouseDown:event]; }

// ------------------------- drag and drop -------------------------
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
    NSPasteboard* pb = [sender draggingPasteboard];
    if ([pb availableTypeFromArray:@[NSPasteboardTypeFileURL]]) return NSDragOperationCopy;
    return NSDragOperationNone;
}
- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender {
    NSPasteboard* pb = [sender draggingPasteboard];
    NSArray<NSURL*>* urls = [pb readObjectsForClasses:@[[NSURL class]]
                                              options:@{NSPasteboardURLReadingFileURLsOnlyKey: @YES}];
    if (urls.count > 0 && urls[0].isFileURL) {
        [self openFileDirect:urls[0].path];
        [self activatePlayerWindow];
        return YES;
    }
    return NO;
}

// ------------------------- drawing -------------------------
- (void)drawRect:(NSRect)dirtyRect {
    CGContextRef ctx = [[NSGraphicsContext currentContext] CGContext];
    if (!ctx) return;
    CGContextSaveGState(ctx);
    CGContextScaleCTM(ctx, _scale, _scale);
    CGContextSetShouldAntialias(ctx, true);
    CGContextSetAllowsAntialiasing(ctx, true);
    CGContextSetLineJoin(ctx, kCGLineJoinRound);
    CGContextSetLineCap(ctx, kCGLineCapRound);

    const CGFloat winH = _collapsed ? kCompactH : kWinH;
    const CGFloat radius = _collapsed ? 10.5 : 8.5;
    CGRect panel = CGRectMake(0.5, 0.5, kWinW - 0.5, winH - 0.5);
    FillRounded(ctx, panel, radius, 0.042, 0.060, 0.105, 0.32);
    FillRounded(ctx, CGRectMake(1.0, 1.0, kWinW - 1.0, 1.2), 0.6, 1.0, 1.0, 1.0, 0.045);

    if (_collapsed) {
        [self drawCompact:ctx];
        StrokeRounded(ctx, panel, radius, 1.0, 1.0, 1.0, 0.14, 1.0);
        CGContextRestoreGState(ctx);
        return;
    }

    [self drawRibbons:ctx];
    StrokeRounded(ctx, panel, radius, 1.0, 1.0, 1.0, 0.14, 1.0);
    [self drawVolume:ctx];
    [self drawSeekFull:ctx];
    [self drawIcons:ctx];
    [self drawTexts:ctx];
    [self drawClose:ctx];
    CGContextRestoreGState(ctx);
}

- (void)ribbonPointsTop:(CGPoint*)top bottom:(CGPoint*)bottom forDefinition:(int)defIndex {
    struct RibbonDef {
        float anchor, direction, amount, specShift, thick, r, g, b, fillAlpha, edgeAlpha;
    };
    static const RibbonDef defs[] = {
        {-2.4f, -1.0f, 21.0f,  0.000f, 1.30f, 0.26f, 0.76f, 0.96f, 0.170f, 0.85f},
        { 2.4f,  1.0f, 21.0f,  0.012f, 1.15f, 0.45f, 0.57f, 1.00f, 0.160f, 0.74f},
        {-0.9f, -1.0f, 13.0f,  0.035f, 0.95f, 0.65f, 0.47f, 1.00f, 0.130f, 0.62f},
        { 0.9f,  1.0f, 13.0f, -0.020f, 1.45f, 0.18f, 0.64f, 0.88f, 0.100f, 0.48f},
    };
    constexpr int N = 96;
    constexpr int kBands = AudioEngine::kSpectrumBands;
    const RibbonDef& d = defs[defIndex];
    const float vol = std::pow(std::clamp((float)_visualVolume, 0.0f, 1.0f), 1.15f);
    auto sampleBand = [&](float pos) {
        pos = std::clamp(pos, 0.0f, 1.0f);
        float fi = pos * (kBands - 1);
        int i0 = (int)fi;
        float t = fi - i0;
        auto at = [&](int idx) {
            idx = std::clamp(idx, 0, kBands - 1);
            return std::max(0.0f, _spectrumCurve[(size_t)idx]);
        };
        float p0 = at(i0 - 1), p1 = at(i0), p2 = at(i0 + 1), p3 = at(i0 + 2);
        float v = 0.5f * ((2.0f * p1) + (-p0 + p2) * t
                          + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t * t
                          + (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t * t * t);
        return std::max(0.0f, v);
    };
    const float x0 = 39.0f, x1 = 467.0f, centerY = 67.0f;
    for (int i = 0; i < N; ++i) {
        float s = (float)i / (float)(N - 1);
        float taper = std::sin(3.14159265f * s);
        float level = sampleBand(s + d.specShift);
        float local = std::clamp(level * vol, 0.0f, 1.0f);
        float offset = d.anchor + d.direction * (1.0f + d.amount * local);
        float cy = centerY + taper * offset;
        float thickness = taper * (0.30f + (0.45f + 5.2f * local) * d.thick);
        float x = x0 + (x1 - x0) * s;
        top[i] = CGPointMake(x, cy - thickness);
        bottom[i] = CGPointMake(x, cy + thickness);
    }
}

- (void)drawRibbons:(CGContextRef)ctx {
    constexpr int N = 96;
    struct RibbonDef {
        float r, g, b, fillAlpha, edgeAlpha;
    };
    static const RibbonDef defs[] = {
        {0.26f, 0.76f, 0.96f, 0.170f, 0.85f},
        {0.45f, 0.57f, 1.00f, 0.160f, 0.74f},
        {0.65f, 0.47f, 1.00f, 0.130f, 0.62f},
        {0.18f, 0.64f, 0.88f, 0.100f, 0.48f},
    };
    constexpr int kBands = AudioEngine::kSpectrumBands;
    float peak = 0.0f, sumSq = 0.0f;
    for (float v : _spectrumSmooth) {
        float c = std::clamp(v, 0.0f, 1.0f);
        peak = std::max(peak, c);
        sumSq += c * c;
    }
    float rms = std::sqrt(sumSq / (float)kBands);
    float vol = std::pow(std::clamp((float)_visualVolume, 0.0f, 1.0f), 1.15f);
    float activity = std::clamp(peak * 0.65f + rms * 1.5f, 0.0f, 1.0f) * vol;
    float alphaScale = 0.16f + 0.84f * activity;

    auto controls = [&](const CGPoint* pts, int i, CGPoint& c1, CGPoint& c2) {
        const CGPoint& a = pts[i];
        const CGPoint& b = pts[i + 1];
        const CGPoint& prev = pts[std::max(i - 1, 0)];
        const CGPoint& next = pts[std::min(i + 2, N - 1)];
        c1 = CGPointMake(a.x + (b.x - prev.x) / 6.0f, a.y + (b.y - prev.y) / 6.0f);
        c2 = CGPointMake(b.x - (next.x - a.x) / 6.0f, b.y - (next.y - a.y) / 6.0f);
    };
    auto addForward = [&](const CGPoint* pts) {
        for (int i = 0; i < N - 1; ++i) {
            CGPoint c1{}, c2{};
            controls(pts, i, c1, c2);
            CGContextAddCurveToPoint(ctx, c1.x, c1.y, c2.x, c2.y, pts[i + 1].x, pts[i + 1].y);
        }
    };
    auto addReverse = [&](const CGPoint* pts) {
        for (int i = N - 2; i >= 0; --i) {
            CGPoint c1{}, c2{};
            controls(pts, i, c1, c2);
            CGContextAddCurveToPoint(ctx, c2.x, c2.y, c1.x, c1.y, pts[i].x, pts[i].y);
        }
    };

    CGContextSaveGState(ctx);
    if (_ribbonMask) CGContextClipToMask(ctx, CGRectMake(36, 24, 434, 86), _ribbonMask);

    for (int k = 0; k < 4; ++k) {
        CGPoint top[N], bottom[N];
        [self ribbonPointsTop:top bottom:bottom forDefinition:k];
        CGContextBeginPath(ctx);
        CGContextMoveToPoint(ctx, top[0].x, top[0].y);
        addForward(top);
        CGContextAddLineToPoint(ctx, bottom[N - 1].x, bottom[N - 1].y);
        addReverse(bottom);
        CGContextClosePath(ctx);
        CGContextSetRGBFillColor(ctx, defs[k].r, defs[k].g, defs[k].b, defs[k].fillAlpha * alphaScale);
        CGContextFillPath(ctx);
    }
    for (int k = 0; k < 4; ++k) {
        CGPoint top[N], bottom[N];
        [self ribbonPointsTop:top bottom:bottom forDefinition:k];
        float alpha = defs[k].edgeAlpha * alphaScale;
        CGContextBeginPath(ctx);
        CGContextMoveToPoint(ctx, top[0].x, top[0].y);
        addForward(top);
        CGContextSetLineCap(ctx, kCGLineCapRound);
        CGContextSetRGBStrokeColor(ctx, defs[k].r, defs[k].g, defs[k].b, alpha * 0.20f);
        CGContextSetLineWidth(ctx, 4.6);
        CGContextStrokePath(ctx);
        CGContextBeginPath(ctx);
        CGContextMoveToPoint(ctx, top[0].x, top[0].y);
        addForward(top);
        CGContextSetRGBStrokeColor(ctx, std::min(1.0f, defs[k].r + 0.10f), std::min(1.0f, defs[k].g + 0.10f), std::min(1.0f, defs[k].b + 0.05f), alpha);
        CGContextSetLineWidth(ctx, 1.25);
        CGContextStrokePath(ctx);

        CGContextBeginPath(ctx);
        CGContextMoveToPoint(ctx, bottom[0].x, bottom[0].y);
        addForward(bottom);
        CGContextSetRGBStrokeColor(ctx, defs[k].r, defs[k].g, defs[k].b, alpha * 0.16f);
        CGContextSetLineWidth(ctx, 3.6);
        CGContextStrokePath(ctx);
        CGContextBeginPath(ctx);
        CGContextMoveToPoint(ctx, bottom[0].x, bottom[0].y);
        addForward(bottom);
        CGContextSetRGBStrokeColor(ctx, defs[k].r, defs[k].g, defs[k].b, alpha * 0.62f);
        CGContextSetLineWidth(ctx, 1.0);
        CGContextStrokePath(ctx);
    }
    CGContextRestoreGState(ctx);
}

- (void)drawSeekFull:(CGContextRef)ctx {
    const CGFloat x1 = 57.0, x2 = 451.0, y = 120.0;
    CGFloat hv = std::max(_hover[(int)Hot::Seek], _draggingSeek ? 1.0f : 0.0f);
    bool hasFile = _snap.hasFile;
    double dur = _snap.duration;
    double pos = _draggingSeek ? _dragPos : _snap.position;
    double frac = dur > 0.0 ? std::clamp(pos / dur, 0.0, 1.0) : 0.0;
    CGFloat tx = x1 + (CGFloat)frac * (x2 - x1);
    StrokeLine(ctx, x1, y, x2, y, 1.4, 1.0, 1.0, 1.0, 0.22 + 0.16 * hv);
    if (hasFile && dur > 0.0) StrokeLine(ctx, x1, y, tx, y, 1.9, 0.50, 0.79, 1.0, 0.95);
    CGFloat rad = 5.8 + 0.6 * hv;
    if (hv > 0.01) FillCircle(ctx, tx, y, rad + 5.0, 0.50, 0.79, 1.0, 0.22 * hv);
    FillCircle(ctx, tx, y, rad, 0.96, 0.98, 1.0, hasFile ? 1.0 : 0.48);
    StrokeCircle(ctx, tx, y, rad, 0.50, 0.79, 1.0, hasFile ? 0.92 : 0.35, 1.0);
}

- (void)drawSeekCompact:(CGContextRef)ctx {
    const CGFloat x1 = [self seekX1], x2 = [self seekX2], y = 22.0;
    CGFloat hv = std::max(_hover[(int)Hot::Seek], _draggingSeek ? 1.0f : 0.0f);
    bool hasFile = _snap.hasFile;
    double dur = _snap.duration;
    double pos = _draggingSeek ? _dragPos : _snap.position;
    double frac = dur > 0.0 ? std::clamp(pos / dur, 0.0, 1.0) : 0.0;
    CGFloat tx = x1 + (CGFloat)frac * (x2 - x1);
    StrokeLine(ctx, x1, y, x2, y, 1.6, 1.0, 1.0, 1.0, 0.22 + 0.16 * hv);
    if (hasFile && dur > 0.0) StrokeLine(ctx, x1, y, tx, y, 2.0, 0.50, 0.79, 1.0, 0.95);
    CGFloat rad = 4.9 + 0.5 * hv;
    if (hv > 0.01) FillCircle(ctx, tx, y, rad + 4.5, 0.50, 0.79, 1.0, 0.22 * hv);
    FillCircle(ctx, tx, y, rad, 0.96, 0.98, 1.0, hasFile ? 1.0 : 0.48);
    StrokeCircle(ctx, tx, y, rad, 0.50, 0.79, 1.0, hasFile ? 0.92 : 0.35, 1.0);
}

- (void)drawVolume:(CGContextRef)ctx {
    CGFloat hv = _hover[(int)Hot::Volume];
    if (hv > 0.01) FillRounded(ctx, CGRectMake(482, 28, 34, 76), 8.0, 1.0, 1.0, 1.0, 0.055 * hv);
    CGFloat volume = std::clamp((CGFloat)_settings.volume, 0.0, 1.0);
    int lit = volume <= 0.0001 ? 0 : (int)std::ceil(volume * 8.0 - 0.01);
    lit = std::clamp(lit, 0, 8);
    for (int j = 0; j < 8; ++j) {
        int bottomIndex = 7 - j;
        bool on = bottomIndex < lit;
        CGFloat y = 40.4 + j * 7.5;
        if (on) {
            CGFloat rr = 0.90 + (0.56 - 0.90) * hv;
            CGFloat gg = 0.95 + (0.82 - 0.95) * hv;
            FillRounded(ctx, CGRectMake(496, y, 8.0, 1.2), 0.6, rr, gg, 1.0, 0.90 + 0.08 * hv);
        } else {
            FillRounded(ctx, CGRectMake(496, y, 8.0, 1.2), 0.6, 1.0, 1.0, 1.0, 0.21 + 0.13 * hv);
        }
    }
    if (CACurrentMediaTime() < _volumeToastUntil) {
        CGRect pill = CGRectMake(434, 43, 42, 21);
        FillRounded(ctx, pill, 10.5, 0.02, 0.035, 0.07, 0.62);
        StrokeRounded(ctx, pill, 10.5, 1.0, 1.0, 1.0, 0.14, 1.0);
        int pct = (int)std::lround(volume * 100.0);
        NSString* txt = [NSString stringWithFormat:@"%d%%", pct];
        NSDictionary* attrs = @{NSFontAttributeName: _pillFont, NSForegroundColorAttributeName: Col(0.96, 0.98, 1.0, 0.95)};
        NSSize sz = [txt sizeWithAttributes:attrs];
        [txt drawAtPoint:NSMakePoint(434 + (42 - sz.width) / 2.0, 43 + (21 - sz.height) / 2.0) withAttributes:attrs];
    }
}

- (void)drawLoopGeometry:(CGContextRef)ctx cx:(CGFloat)cx cy:(CGFloat)cy {
    const CGFloat sc = 0.59;
    auto P = [&](CGFloat x, CGFloat y) { return CGPointMake(cx + (x - 12.0) * sc, cy + (y - 12.0) * sc); };
    const CGFloat rad = 4.0 * sc;
    CGPoint p;
    p = P(17, 2); CGContextMoveToPoint(ctx, p.x, p.y);
    p = P(21, 6); CGContextAddLineToPoint(ctx, p.x, p.y);
    p = P(17, 10); CGContextAddLineToPoint(ctx, p.x, p.y);

    p = P(3, 11); CGContextMoveToPoint(ctx, p.x, p.y);
    p = P(3, 10); CGContextAddLineToPoint(ctx, p.x, p.y);
    CGPoint c = P(7, 10);
    CGContextAddArc(ctx, c.x, c.y, rad, M_PI, 1.5 * M_PI, 0);
    p = P(7, 6); // exact end of arc is (7,6)
    p = P(21, 6); CGContextAddLineToPoint(ctx, p.x, p.y);

    p = P(7, 22); CGContextMoveToPoint(ctx, p.x, p.y);
    p = P(3, 18); CGContextAddLineToPoint(ctx, p.x, p.y);
    p = P(7, 14); CGContextAddLineToPoint(ctx, p.x, p.y);

    p = P(21, 13); CGContextMoveToPoint(ctx, p.x, p.y);
    p = P(21, 14); CGContextAddLineToPoint(ctx, p.x, p.y);
    c = P(17, 14);
    CGContextAddArc(ctx, c.x, c.y, rad, 0, M_PI / 2.0, 0);
    p = P(3, 18); CGContextAddLineToPoint(ctx, p.x, p.y);
    CGContextStrokePath(ctx);
}

- (void)drawIcons:(CGContextRef)ctx {
    const CGFloat cx = 19.0;
    const bool hasFile = _snap.hasFile;
    const bool playing = _snap.playing;
    const bool playActive = hasFile && (playing || _snap.ended);
    const bool pauseActive = hasFile && !playing && !_snap.ended;
    const bool loopActive = _snap.loop;
    auto bg = [&](Hot h, CGFloat cy) {
        CGFloat lv = _hover[(int)h];
        if (lv > 0.01) FillRounded(ctx, CGRectMake(4, cy - 12, 30, 24), 6.0, 1.0, 1.0, 1.0, 0.085 * lv);
    };
    auto color = [&](Hot h, bool active, bool enabled, CGFloat& r, CGFloat& g, CGFloat& b, CGFloat& a) {
        CGFloat lv = _hover[(int)h];
        CGFloat base = enabled ? (active ? 0.92 : 0.64) : 0.28;
        a = base + (1.0 - base) * lv * 0.85;
        if (active) { r = 0.54; g = 0.81; b = 1.0; }
        else { r = 0.95; g = 0.97; b = 1.0; }
    };
    CGFloat r, g, b, a;
    // Play
    {
        CGFloat cy = 42.0;
        bg(Hot::Play, cy);
        color(Hot::Play, playActive, hasFile, r, g, b, a);
        CGFloat t = 1.55;
        auto p1 = CGPointMake(cx - 4.0, cy - 5.4), p2 = CGPointMake(cx + 5.3, cy), p3 = CGPointMake(cx - 4.0, cy + 5.4);
        CGContextBeginPath(ctx);
        CGContextMoveToPoint(ctx, p1.x, p1.y); CGContextAddLineToPoint(ctx, p2.x, p2.y); CGContextAddLineToPoint(ctx, p3.x, p3.y);
        CGContextClosePath(ctx);
        CGContextSetRGBStrokeColor(ctx, r, g, b, a);
        CGContextSetLineWidth(ctx, t);
        CGContextSetLineJoin(ctx, kCGLineJoinRound);
        CGContextStrokePath(ctx);
    }
    // Pause
    {
        CGFloat cy = 68.0;
        bg(Hot::Pause, cy);
        color(Hot::Pause, pauseActive, hasFile, r, g, b, a);
        StrokeLine(ctx, cx - 3.3, cy - 5.2, cx - 3.3, cy + 5.2, 2.15, r, g, b, a);
        StrokeLine(ctx, cx + 3.3, cy - 5.2, cx + 3.3, cy + 5.2, 2.15, r, g, b, a);
    }
    // Loop
    {
        CGFloat cy = 93.0;
        bg(Hot::Loop, cy);
        color(Hot::Loop, loopActive, true, r, g, b, a);
        CGContextSetRGBStrokeColor(ctx, r, g, b, a);
        CGContextSetLineWidth(ctx, 1.42);
        CGContextSetLineCap(ctx, kCGLineCapRound);
        CGContextSetLineJoin(ctx, kCGLineJoinRound);
        [self drawLoopGeometry:ctx cx:cx cy:cy];
    }
}

- (void)drawClose:(CGContextRef)ctx {
    CGFloat lv = _hover[(int)Hot::Close];
    if (lv > 0.01) FillRounded(ctx, CGRectMake(488, 3, 31, 28), 7.0, 1.0, 1.0, 1.0, 0.10 * lv);
    StrokeLine(ctx, 498.8, 12.8, 507.2, 21.2, 1.5, 0.96, 0.97, 1.0, 0.60 + 0.40 * lv);
    StrokeLine(ctx, 507.2, 12.8, 498.8, 21.2, 1.5, 0.96, 0.97, 1.0, 0.60 + 0.40 * lv);
}

- (void)drawTime:(NSString*)str leftX:(CGFloat)x centerY:(CGFloat)y rightAligned:(BOOL)right color:(NSColor*)color {
    NSDictionary* attrs = @{NSFontAttributeName: _timeFont, NSForegroundColorAttributeName: color};
    NSSize sz = [str sizeWithAttributes:attrs];
    CGFloat drawX = right ? x - sz.width : x;
    CGFloat drawY = y - sz.height / 2.0;
    [str drawAtPoint:NSMakePoint(drawX, drawY) withAttributes:attrs];
}

- (void)drawTexts:(CGContextRef)ctx {
    NSString* text = @"";
    NSColor* color = Col(0.96, 0.97, 1.0, 0.92);
    double now = CACurrentMediaTime();
    bool toastActive = !_toastText.empty() && now < _toastUntil;
    if (toastActive) {
        text = FromUtf8(_toastText);
        color = _toastSuccess ? Col(0.70, 0.90, 1.0, 0.98) : Col(1.0, 0.80, 0.78, 0.96);
    } else if (_snap.filename.empty()) {
        text = @"PlayZero  ·  Drop an audio file to play";
        color = Col(0.86, 0.90, 0.98, 0.55);
    } else if (!_displayFilenameOnly && [self tagsAvailable]) {
        text = [self tagsText];
        color = Col(0.96, 0.97, 1.0, 0.90 + 0.10 * _hover[(int)Hot::Title]);
    } else {
        text = FromUtf8(_snap.filename);
        CGFloat lv = [self tagsAvailable] ? _hover[(int)Hot::Title] : 0.0;
        CGFloat alpha = _snap.hasFile ? (0.88 + 0.12 * lv) : 0.62;
        color = Col(0.96, 0.97, 1.0, alpha);
    }
    bool clickable = !toastActive && !_snap.filename.empty() && [self tagsAvailable];
    NSMutableParagraphStyle* ps = [[NSMutableParagraphStyle alloc] init];
    ps.lineBreakMode = NSLineBreakByTruncatingTail;
    ps.alignment = NSTextAlignmentLeft;
    NSDictionary* attrs = @{NSFontAttributeName: _titleFont, NSForegroundColorAttributeName: color, NSParagraphStyleAttributeName: ps};
    NSSize natural = [text sizeWithAttributes:@{NSFontAttributeName: _titleFont}];
    _titleHitRight = clickable ? std::clamp(14.0 + std::min(natural.width, kTitleMaxWidth) + 6.0, 24.0, 14.0 + kTitleMaxWidth + 6.0) : 13.0;
    [text drawWithRect:NSMakeRect(14.0, 6.5, kTitleMaxWidth, 22.0)
               options:NSStringDrawingUsesLineFragmentOrigin | NSStringDrawingTruncatesLastVisibleLine
            attributes:attrs];

    NSString* current = FormatTime(_draggingSeek ? _dragPos : _snap.position);
    NSString* total;
    if (_snap.hasFile && _snap.duration > 0.0) total = FormatTime(_snap.duration);
    else if (_snap.filename.empty()) total = @"0:00";
    else total = @"--:--";
    [self drawTime:current leftX:15.0 centerY:120.0 rightAligned:NO color:Col(0.92, 0.95, 1.0, 0.82)];
    [self drawTime:total leftX:499.0 centerY:120.0 rightAligned:YES color:Col(0.92, 0.95, 1.0, 0.72)];
}

- (void)drawCompact:(CGContextRef)ctx {
    const CGFloat cx = 26.0, cy = 22.0;
    const bool hasFile = _snap.hasFile;
    const bool playing = hasFile && _snap.playing;
    const CGFloat lv = _hover[(int)Hot::Play];
    if (lv > 0.01) FillRounded(ctx, CGRectMake(8, 6, 36, 32), 8.0, 1.0, 1.0, 1.0, 0.085 * lv);
    if (playing) {
        CGFloat a = 0.92 + 0.08 * lv;
        StrokeLine(ctx, cx - 3.4, cy - 5.2, cx - 3.4, cy + 5.2, 2.15, 0.54, 0.81, 1.0, a);
        StrokeLine(ctx, cx + 3.4, cy - 5.2, cx + 3.4, cy + 5.2, 2.15, 0.54, 0.81, 1.0, a);
    } else {
        CGFloat base = hasFile ? 0.82 : 0.28;
        CGFloat a = base + (1.0 - base) * lv * 0.85;
        auto p1 = CGPointMake(cx - 4.0, cy - 5.4), p2 = CGPointMake(cx + 5.3, cy), p3 = CGPointMake(cx - 4.0, cy + 5.4);
        CGContextBeginPath(ctx);
        CGContextMoveToPoint(ctx, p1.x, p1.y); CGContextAddLineToPoint(ctx, p2.x, p2.y); CGContextAddLineToPoint(ctx, p3.x, p3.y);
        CGContextClosePath(ctx);
        CGContextSetRGBStrokeColor(ctx, 0.95, 0.97, 1.0, a);
        CGContextSetLineWidth(ctx, 1.65);
        CGContextSetLineJoin(ctx, kCGLineJoinRound);
        CGContextStrokePath(ctx);
    }
    NSString* current = FormatTime(_draggingSeek ? _dragPos : _snap.position);
    NSString* total;
    if (_snap.hasFile && _snap.duration > 0.0) total = FormatTime(_snap.duration);
    else if (_snap.filename.empty()) total = @"0:00";
    else total = @"--:--";
    [self drawTime:current leftX:50.0 centerY:22.0 rightAligned:NO color:Col(0.92, 0.95, 1.0, 0.84)];
    [self drawTime:total leftX:510.0 centerY:22.0 rightAligned:YES color:Col(0.92, 0.95, 1.0, 0.72)];
    [self drawSeekCompact:ctx];
}
@end

// ---------------------------------------------------------------------------
// Borderless key window
// ---------------------------------------------------------------------------
@interface PlayZeroWindow : NSWindow
@end
@implementation PlayZeroWindow
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return YES; }
@end

// ---------------------------------------------------------------------------
// App delegate / controller
// ---------------------------------------------------------------------------
static BOOL IsHelperUIAgent(NSRunningApplication* app) {
    NSString* bid = app.bundleIdentifier;
    if (!bid) return NO;
    static NSArray<NSString*>* excluded = @[
        @"com.apple.dock", @"com.apple.controlcenter", @"com.apple.systemuiserver",
        @"com.apple.notificationcenterui", @"com.apple.WindowManager", @"com.apple.Spotlight"
    ];
    return [excluded containsObject:bid];
}

static NSRunningApplication* PreviousFrontmostApplication() {
    NSRunningApplication* selfApp = [NSRunningApplication currentApplication];
    pid_t selfPid = getpid();
    CFArrayRef windows = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
    NSRunningApplication* fallback = nil;
    if (windows) {
        NSArray* list = CFBridgingRelease(windows);
        for (NSDictionary* info in list) {
            NSNumber* pidNum = info[(id)kCGWindowOwnerPID];
            NSNumber* layerNum = info[(id)kCGWindowLayer];
            if (!pidNum || pidNum.intValue == selfPid) continue;
            NSRunningApplication* app = [NSRunningApplication runningApplicationWithProcessIdentifier:pidNum.intValue];
            if (!app || app.terminated || IsHelperUIAgent(app)) continue;
            if (app.bundleIdentifier && [app.bundleIdentifier isEqualToString:kBundleID]) continue;
            if (layerNum.intValue == 0) return app;
            if (!fallback) fallback = app;
        }
    }
    if (!fallback) {
        NSArray<NSRunningApplication*>* finders = [NSRunningApplication runningApplicationsWithBundleIdentifier:@"com.apple.finder"];
        if (finders.count > 0) fallback = finders.firstObject;
    }
    (void)selfApp;
    return fallback;
}

static NSString* FindPathFromArguments(NSArray<NSString*>* args) {
    for (NSUInteger i = 1; i < args.count; ++i) {
        NSString* a = args[i];
        if (!a.length) continue;
        if ([a hasPrefix:@"-"]) continue;
        return a;
    }
    return nil;
}

@interface AppDelegate : NSObject <NSApplicationDelegate, NSWindowDelegate>
@property (nonatomic, strong) PlayZeroWindow* window;
@property (nonatomic, strong) PlayZeroView* player;
@property (nonatomic, assign) int lockFd;
@property (nonatomic, strong) NSString* pendingOpenPath;
@property (nonatomic, strong) NSRunningApplication* lastOtherApp;
@property (nonatomic, assign) BOOL launchingDone;
@end

static AppDelegate* gDelegate = nil;

@implementation AppDelegate
- (instancetype)init {
    self = [super init];
    if (self) _lockFd = -1;
    return self;
}
- (void)buildMainMenu {
    NSMenu* mainMenu = [[NSMenu alloc] initWithTitle:@""];
    NSMenuItem* appItem = [[NSMenuItem alloc] initWithTitle:@"PlayZero" action:nil keyEquivalent:@""];
    NSMenu* appMenu = [[NSMenu alloc] initWithTitle:@"PlayZero"];
    NSMenuItem* about = [[NSMenuItem alloc] initWithTitle:@"About PlayZero" action:@selector(menuShowAbout:) keyEquivalent:@""];
    about.target = self;
    [appMenu addItem:about];
    [appMenu addItem:[NSMenuItem separatorItem]];
    NSMenuItem* hide = [[NSMenuItem alloc] initWithTitle:@"Hide PlayZero" action:@selector(hide:) keyEquivalent:@"h"];
    [appMenu addItem:hide];
    NSMenuItem* hideOthers = [[NSMenuItem alloc] initWithTitle:@"Hide Others" action:@selector(hideOtherApplications:) keyEquivalent:@"h"];
    hideOthers.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagOption;
    [appMenu addItem:hideOthers];
    [appMenu addItem:[NSMenuItem separatorItem]];
    NSMenuItem* quit = [[NSMenuItem alloc] initWithTitle:@"Quit PlayZero" action:@selector(terminate:) keyEquivalent:@"q"];
    [appMenu addItem:quit];
    appItem.submenu = appMenu;
    [mainMenu addItem:appItem];

    NSMenuItem* fileItem = [[NSMenuItem alloc] initWithTitle:@"File" action:nil keyEquivalent:@""];
    NSMenu* fileMenu = [[NSMenu alloc] initWithTitle:@"File"];
    NSMenuItem* open = [[NSMenuItem alloc] initWithTitle:@"Open…" action:@selector(menuOpenFile:) keyEquivalent:@"o"];
    open.target = self;
    [fileMenu addItem:open];
    NSMenuItem* close = [[NSMenuItem alloc] initWithTitle:@"Close Window" action:@selector(menuClosePlayer:) keyEquivalent:@"w"];
    close.target = self;
    [fileMenu addItem:close];
    fileItem.submenu = fileMenu;
    [mainMenu addItem:fileItem];
    [NSApp setMainMenu:mainMenu];
}
- (void)menuShowAbout:(id)sender { [self.player showAbout]; }
- (void)menuOpenFile:(id)sender { [self.player openFilePanel]; }
- (void)menuClosePlayer:(id)sender { [self.player closePlayer]; }

- (void)workspaceDidActivateApp:(NSNotification*)note {
    NSRunningApplication* app = note.userInfo[NSWorkspaceApplicationKey];
    if (app && ![app.bundleIdentifier isEqualToString:kBundleID] && !IsHelperUIAgent(app)) {
        self.lastOtherApp = app;
        pzLog("focus: remembered other app %s", app.localizedName ? app.localizedName.UTF8String : "?");
    }
}
- (void)returnFocusAwayFromPlayer {
    NSRunningApplication* other = self.lastOtherApp;
    if (other && !other.terminated) {
        BOOL ok = [other activateWithOptions:NSApplicationActivateIgnoringOtherApps];
        pzLog("focus: activate previous app %s ok=%d", other.localizedName ? other.localizedName.UTF8String : "?", ok ? 1 : 0);
    } else {
        pzLog("focus: no previous app, deactivate");
        [NSApp deactivate];
    }
    if ([NSApp isActive]) [NSApp deactivate];
}
- (void)applicationWillFinishLaunching:(NSNotification*)notification {
    NSRunningApplication* front = [[NSWorkspace sharedWorkspace] frontmostApplication];
    if (front && ![front.bundleIdentifier isEqualToString:kBundleID]) {
        self.lastOtherApp = front;
    } else {
        self.lastOtherApp = PreviousFrontmostApplication();
    }
    pzLog("willFinish frontmost=%s previous=%s", front.localizedName ? front.localizedName.UTF8String : "?",
          self.lastOtherApp.localizedName ? self.lastOtherApp.localizedName.UTF8String : "(nil)");
    [[[NSWorkspace sharedWorkspace] notificationCenter] addObserver:self
                                                           selector:@selector(workspaceDidActivateApp:)
                                                               name:NSWorkspaceDidActivateApplicationNotification
                                                             object:nil];
}

- (void)applicationDidFinishLaunching:(NSNotification*)notification {
    // Single-instance lock: a second direct launch forwards its path.
    NSString* lockPath = [NSTemporaryDirectory() stringByAppendingPathComponent:[NSString stringWithFormat:@"playzero-%d.lock", getuid()]];
    int fd = open(lockPath.fileSystemRepresentation, O_CREAT | O_RDWR, 0600);
    BOOL secondInstance = NO;
    if (fd >= 0) {
        if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
            secondInstance = YES;
        } else {
            _lockFd = fd;
        }
    }
    if (secondInstance) {
        NSArray<NSString*>* args = [[NSProcessInfo processInfo] arguments];
        NSString* path = FindPathFromArguments(args);
        NSDictionary* userInfo = path ? @{@"path": path} : @{};
        [[NSDistributedNotificationCenter defaultCenter] postNotificationName:kOpenFileNotification
                                                                     object:nil
                                                                   userInfo:userInfo
                                                         deliverImmediately:YES];
        if (path && ![path hasPrefix:@"/"]) path = [[NSFileManager defaultManager] currentDirectoryPath];
        // Give the running instance a moment to receive the notification.
        usleep(180000);
        exit(0);
    }

    _player = [[PlayZeroView alloc] initWithFrame:NSMakeRect(0, 0, kWinW, kWinH)];
    MacSettings settings = LoadSettings();
    CGFloat sc = settings.scalePercent / 100.0;
    NSSize size = NSMakeSize(kWinW * sc, kWinH * sc);
    NSRect frame = InitialWindowFrame(size, settings);
    _window = [[PlayZeroWindow alloc] initWithContentRect:frame
                                                styleMask:NSWindowStyleMaskBorderless
                                                  backing:NSBackingStoreBuffered
                                                    defer:NO];
    [_window setOpaque:NO];
    [_window setBackgroundColor:[NSColor clearColor]];
    [_window setHasShadow:YES];
    [_window setReleasedWhenClosed:NO];
    [_window setTitle:@"PlayZero"];
    [_window setDelegate:self];
    [_window setAcceptsMouseMovedEvents:YES];
    [_window setCollectionBehavior:NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary];
    if (settings.alwaysOnTop) _window.level = NSFloatingWindowLevel;

    NSView* content = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, size.width, size.height)];
    content.wantsLayer = YES;
    NSVisualEffectView* effect = [[NSVisualEffectView alloc] initWithFrame:content.bounds];
    effect.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    effect.material = NSVisualEffectMaterialHUDWindow;
    effect.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    effect.state = NSVisualEffectStateActive;
    effect.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    effect.wantsLayer = YES;
    effect.layer.cornerRadius = 8.5 * sc;
    effect.layer.masksToBounds = YES;
    [content addSubview:effect];

    _player.frame = effect.bounds;
    _player.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [effect addSubview:_player];
    [_window setContentView:content];

    _launchingDone = YES;
    NSArray<NSString*>* args = [[NSProcessInfo processInfo] arguments];
    if (!_pendingOpenPath.length) _pendingOpenPath = FindPathFromArguments(args);
    BOOL hasInitialPath = _pendingOpenPath.length > 0;
    BOOL focusOnStart = settings.focusOnLoad || !hasInitialPath;

    pzLog("didFinish args=%s pending=%s", [[args componentsJoinedByString:@" | "] UTF8String], _pendingOpenPath ? _pendingOpenPath.UTF8String : "(nil)");
    [_player startPlayer];
    if (hasInitialPath) [_player openFileDirect:_pendingOpenPath];

    if (focusOnStart) {
        [NSApp activateIgnoringOtherApps:YES];
        [_window makeKeyAndOrderFront:nil];
        [_window makeFirstResponder:_player];
    } else {
        pzLog("focus: launching unfocused hasInitialPath=%d", hasInitialPath ? 1 : 0);
        [_player suppressNextActivation];
        [_window orderFrontRegardless];
        if ([NSApp isActive]) [self returnFocusAwayFromPlayer];
    }

    [[NSDistributedNotificationCenter defaultCenter] addObserver:self
                                                        selector:@selector(distributedOpen:)
                                                            name:kOpenFileNotification
                                                          object:nil];

    const char* snapPath = getenv("PLAYZERO_SNAPSHOT");
    if (snapPath && *snapPath) {
        double delay = 1.5;
        if (const char* d = getenv("PLAYZERO_SNAPSHOT_DELAY")) delay = std::max(0.1, atof(d));
        NSString* outPath = [NSString stringWithUTF8String:snapPath];
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(delay * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
            [self writeSnapshot:outPath];
            const char* quit = getenv("PLAYZERO_SNAPSHOT_EXIT");
            if (quit && *quit && quit[0] != '0') {
                dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.2 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
                    [NSApp terminate:nil];
                });
            }
        });
    }
}
- (void)writeSnapshot:(NSString*)path {
    NSView* content = self.window.contentView;
    if (getenv("PLAYZERO_SNAPSHOT_ABOUT")) {
        for (NSWindow* w in [NSApp windows]) {
            if ([w.title isEqualToString:@"About PlayZero"]) {
                content = w.contentView;
                break;
            }
        }
    }
    if (!content) return;
    NSRect bounds = content.bounds;
    NSBitmapImageRep* rep = [content bitmapImageRepForCachingDisplayInRect:bounds];
    if (!rep) return;
    [content cacheDisplayInRect:bounds toBitmapImageRep:rep];
    NSData* png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
    if (png) [png writeToFile:path atomically:YES];
}
- (void)distributedOpen:(NSNotification*)note {
    NSDictionary* info = note.userInfo;
    NSString* path = info[@"path"];
    dispatch_async(dispatch_get_main_queue(), ^{
        if (path.length) {
            [self.player openFileFromExternal:path];
        } else {
            [self.player activatePlayerWindow];
        }
    });
}
- (void)application:(NSApplication*)application openFiles:(NSArray<NSString*>*)filenames {
    pzLog("openFiles count=%lu launchingDone=%d", (unsigned long)filenames.count, self.launchingDone ? 1 : 0);
    if (filenames.count > 0) {
        NSString* path = filenames[0];
        if (!self.launchingDone || !self.player) {
            self.pendingOpenPath = path;
        } else {
            dispatch_async(dispatch_get_main_queue(), ^{
                [self.player openFileFromExternal:path];
            });
        }
    }
    [application replyToOpenOrPrint:NSApplicationDelegateReplySuccess];
}
- (void)application:(NSApplication*)application openURLs:(NSArray<NSURL*>*)urls {
    for (NSURL* url in urls) {
        if (url.isFileURL) {
            NSString* path = url.path;
            if (!self.launchingDone || !self.player) {
                self.pendingOpenPath = path;
            } else {
                dispatch_async(dispatch_get_main_queue(), ^{
                    [self.player openFileFromExternal:path];
                });
            }
            break;
        }
    }
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)sender {
    return YES;
}
- (void)applicationWillTerminate:(NSNotification*)notification {
    if (_player) [_player shutdownPlayer];
    SaveSettings(LoadSettings());
    if (_lockFd >= 0) {
        close(_lockFd);
        _lockFd = -1;
    }
    (void)notification;
}
- (void)windowWillClose:(NSNotification*)notification {
    if (_player) [_player shutdownPlayer];
}
@end

// ---------------------------------------------------------------------------
// Entry point
// ---------------------------------------------------------------------------
int main(int argc, const char** argv) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        NSUserDefaults* ud = [NSUserDefaults standardUserDefaults];
        [ud registerDefaults:@{
            @"AlwaysOnTop": @NO,
            @"Loop": @NO,
            @"Volume": @80,
            @"FocusOnLoad": @YES,
            @"ScalePercent": @100
        }];
        gDelegate = [[AppDelegate alloc] init];
        [NSApp setDelegate:gDelegate];
        [gDelegate buildMainMenu];
        [NSApp run];
        (void)argc; (void)argv;
    }
    return 0;
}
