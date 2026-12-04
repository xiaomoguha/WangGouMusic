// taskbarlyrics_mac.mm —— 菜单栏歌词的 macOS 实现
//
// 对应 Windows 的 taskbarlyrics_win.cpp（任务栏歌词），效果对齐酷狗 mac 版的状态栏歌词：逐字扫过、长句滚动、鼠标放上去换成三个按钮。
// 做法：
//   1. 菜单栏上放一个固定宽度的 NSStatusItem，歌词视图直接作为 statusItem.view（系统接受自绘视图，悬停 / 点击都走标准派发）。
//      不用 NSVariableStatusItemLength：歌词长短会让状态项忽宽忽窄、整条菜单栏跟着抖；长句在固定宽度里向左滚。
//   2. 用 CoreText 排版整行，每个高亮单位的横坐标用 CTLineGetOffsetForStringIndex 取（同 DirectWrite 的 HitTestTextPosition）。
//      画的时候先整行画未唱色，再把绘图区裁剪到播放点左边用已唱色重画一遍，逐字扫过的效果就是这么来的。
//   3. 鼠标进入视图换成三个按钮（NSTrackingArea 感知进入/离开），按下和松开是同一个按钮才算点了它。
//      不给状态项设 menu，否则点击会被系统拦截去弹菜单。状态项窗口不激活 App，点它不会把主界面带到前面来。
//   4. AppKit 必须在主线程：TaskbarLyrics::pushLine 本来就在主线程被 60Hz 调用（有歌词时），
//      每次把进度存下、标 needsDisplay 即可，不需要工作线程（Windows 开线程是因为窗口成了 explorer 的子窗口）。
//   5. 这个状态项兼任托盘（macOS 26+）：应用图标画在歌词左边，点图标弹托盘菜单（mactrayitem.mm 把图标和菜单挂过来）；
//      没歌词时只剩图标。⌘ 拖动时图标和歌词一起走，不会被系统拆开隐藏。
// 和 Windows 版不同的地方：
//   - 菜单栏的空间由系统管，没有 API 查询剩余空间：前台 App 的菜单太长时第三方状态项会被系统直接隐藏，这是系统行为。
//   - 状态项是固定的一块矩形，做不到 Windows 版「只有有内容的像素能被鼠标碰到」；但只有点到按钮才有反应，没有副作用。
//   - 用户 ⌘ 拖动把状态项拖出菜单栏 = 不想要它了：尊重这个操作，本次运行不再显示（下次启动会回来，同原生托盘）。

#import <Cocoa/Cocoa.h>
#import <CoreText/CoreText.h>

#include "taskbarlyrics.h"
#include "trayhost_mac.h"

#include <algorithm>
#include <cmath>
#include <vector>

#ifdef Q_OS_MAC

namespace
{
// 状态项的宽度（pt，不含系统在窗口两侧各留的 8pt）。菜单栏高 22/24pt，12px 字一行大约能放 10 个汉字，长句向左滚
constexpr CGFloat kItemWidth = 118.0f;
// 悬停时每个按钮的宽度、歌词离两边的留白（pt，同 Windows 版的 DIP）。三个按钮 78pt + 底板留白，紧凑地放在文字区里
constexpr CGFloat kControlBtnW = 26.0f;
constexpr CGFloat kPadL        = 2.0f; // 歌词离视图两边的留白。视图已经伸到状态项窗口的边缘，所以只留一点
constexpr CGFloat kPadR        = 2.0f;
// 托盘图标区：图标画在歌词左边，点它弹托盘菜单；没歌词时状态项只剩这一块。图标 18pt 居中在这块宽度里
constexpr CGFloat kTrayIconSize = 18.0f;
constexpr CGFloat kTrayWidth    = 24.0f;

CGFloat clampf(CGFloat v, CGFloat lo, CGFloat hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

// style.sung 是 0x00RRGGBB（见 TaskbarLyrics::applyStyle）
NSColor *ColorOfRgb(unsigned long rgb, CGFloat alpha)
{
    return [NSColor colorWithSRGBRed:((rgb >> 16) & 0xFF) / 255.0
                                green:((rgb >> 8) & 0xFF) / 255.0
                                 blue:(rgb & 0xFF) / 255.0
                                alpha:alpha];
}

// 设置里的字号是按 Windows 任务栏（约 40px 高）调的；菜单栏只有 22pt 高，等比缩一点：14 → 12
CGFloat MacFontPx(int px)
{
    return clampf(round(px * 6.0 / 7.0), 10.0, 16.0);
}

// 悬停时的四个按钮图标（0 上一曲 1 播放 2 下一曲 3 暂停）：坐标以图标中心为原点，几何同 Windows 版（上下对称，y 轴方向无所谓）
CGPathRef createIconPath(int icon)
{
    CGMutablePathRef p = CGPathCreateMutable();
    const auto bar = [&](CGFloat x, CGFloat y, CGFloat w, CGFloat h) { CGPathAddRect(p, nullptr, CGRectMake(x, y, w, h)); };
    const auto tri = [&](CGFloat x0, CGFloat y0, CGFloat x1, CGFloat y1, CGFloat x2, CGFloat y2) {
        CGPathMoveToPoint(p, nullptr, x0, y0);
        CGPathAddLineToPoint(p, nullptr, x1, y1);
        CGPathAddLineToPoint(p, nullptr, x2, y2);
        CGPathCloseSubpath(p);
    };
    switch (icon)
    {
    case 0: // 上一曲：左边一根竖条，右边一个朝左的三角
        bar(-7.0, -5.0, 2.6, 10.0);
        tri(7.0, -6.0, -1.5, 0.0, 7.0, 6.0);
        break;
    case 1: // 播放
        tri(-5.0, -6.5, 6.5, 0.0, -5.0, 6.5);
        break;
    case 2: // 下一曲：左边一个朝右的三角，右边一根竖条
        tri(-7.0, -6.0, 1.5, 0.0, -7.0, 6.0);
        bar(4.4, -5.0, 2.6, 10.0);
        break;
    default: // 暂停
        bar(-5.6, -6.0, 3.6, 12.0);
        bar(2.0, -6.0, 3.6, 12.0);
        break;
    }
    return p;
}
} // namespace

#pragma mark - 歌词视图

@protocol WGMMenubarLyricsViewDelegate <NSObject>
// 点了按钮（0 上一曲 1 播放暂停 2 下一曲，同 TaskbarLyricsCommand）；只做转发，别在里面干重活
- (void)lyricsView:(id)view didClickButton:(NSInteger)button;
@end

// 菜单栏里的歌词视图：只负责画和鼠标。状态由 WGMMenubarLyrics（下面）转进来，
// 排版 / 滚动 / 按钮的算法和 Windows 版的 Renderer 一一对应
@interface WGMMenubarLyricsView : NSView
// 整行歌词，和每个高亮单位的起始位置（UTF-16 码元），末尾再追加一个 text 的总长度（同 TaskbarLyricsWorker::setLine）
@property (nonatomic, copy) NSString *text;
@property (nonatomic, copy) NSArray<NSNumber *> *unitStarts;
// 正在唱第几个高亮单位（-1 = 还没开始）、这个单位内唱了多少（0~1）
@property (nonatomic, assign) NSInteger charIndex;
@property (nonatomic, assign) CGFloat charProgress;
// 悬停时中间那个按钮画「暂停」还是「播放」；「上一曲」能不能用（一起听没有上一曲）
@property (nonatomic, assign) BOOL playing;
@property (nonatomic, assign) BOOL prevEnabled;
// 外观：字号（pt）、对齐（0 靠右 / 1 靠左 / 2 居中）、已唱 / 未唱的颜色
@property (nonatomic, assign) CGFloat fontPx;
@property (nonatomic, assign) NSInteger align;
@property (nonatomic, strong) NSColor *sungColor;
@property (nonatomic, strong) NSColor *unsungColor;
// 没歌词 / 关了开关：不画歌词（挂着托盘图标时状态项还在，只剩图标）
@property (nonatomic, assign) BOOL lyricsHidden;
// 托盘（可选，WGMMenubarLyrics 挂上）：图标画在歌词左边，点它弹 menu
@property (nonatomic, strong) NSImage *trayIcon;
@property (nonatomic, strong) NSMenu *trayMenu;
@property (nonatomic, copy) NSString *trayTooltip;
@property (nonatomic, weak) id<WGMMenubarLyricsViewDelegate> delegate;

- (void)lineChanged;  // 文本变了：排版结果作废、滚动归零
- (void)styleChanged; // 字号 / 颜色 / 对齐变了
- (void)setProgress:(NSInteger)index progress:(CGFloat)progress;
// 托盘图标 / 菜单挂上或摘掉后调一次
- (void)trayChanged;

@end

@implementation WGMMenubarLyricsView
{
    CTFontRef _font;       // 按字号建好的字体
    CGFloat _fontBuiltPx;  // _font 对应的字号
    // 排版缓存：同一行两种颜色各一条（CoreText 的颜色是写在属性字串里的）。行序号没变就不用重新排版
    CTLineRef _lineUnsung;
    CTLineRef _lineSung;
    BOOL _layoutDirty;
    CGFloat _textW;                // 整行的宽度
    std::vector<CGFloat> _unitX;   // 每个高亮单位起始处的横坐标

    CGFloat _scroll;        // 长句向左滚动的距离
    BOOL _scrollSettled;
    NSTimer *_settleTimer;  // 暂停后没有 60Hz 推送了，用它把还没滚稳的长句滚完
    NSTimer *_hoverWatchdog;     // 悬停期间定期确认光标还在视图里
    BOOL _hoverExitCheckPending; // 收到「光标还在视图里」的离开事件后，等 60ms 再确认的那次检查

    // 鼠标悬停状态（只在这个线程上读写）
    BOOL _hover;          // 鼠标正停在视图上：显示按钮、不显示歌词
    NSInteger _hoverBtn;  // 鼠标停在第几个按钮上（-1 = 没停在按钮上）
    NSInteger _pressBtn;  // 正按着哪个按钮
    BOOL _controlsShown;  // 悬停期间按钮位置不变：进入悬停时算一次
    CGFloat _controlsLeft;
    NSTrackingArea *_hoverArea;                  // 整个视图一块：鼠标进来 / 离开
    NSMutableArray<NSTrackingArea *> *_buttonAreas; // 悬停时每个按钮一块：决定高亮哪个

    // 托盘（挂上了才有）：图标那块有自己的 tracking area 画悬停高亮；图标 / 菜单本身是上面的属性
    NSTrackingArea *_trayArea;
    NSToolTipTag _trayTip; // 图标区 tooltip 的 tag（0 = 没有）
    BOOL _trayHovered;
    BOOL _trayPressed;
    BOOL _trayExitCheckPending;

    CGPathRef _icons[4];
}

- (instancetype)initWithFrame:(NSRect)frameRect
{
    self = [super initWithFrame:frameRect];
    if (self)
    {
        _text       = @"";
        _unitStarts = @[];
        _charIndex  = -1;
        _prevEnabled = YES;
        _fontPx     = 14.0;
        _sungColor  = [NSColor systemRedColor];
        // 未唱部分：默认白色。用系统文字色（深色菜单栏上是白、浅色上是黑），不压暗
        _unsungColor = [NSColor labelColor];
        _buttonAreas = [[NSMutableArray alloc] init];
        _layoutDirty  = YES;
        _scrollSettled = YES;
        _hoverBtn = -1;
        _pressBtn = -1;
    }
    return self;
}

- (void)dealloc
{
    [self releaseLines];
    if (_font)
        CFRelease(_font);
    for (CGPathRef &p : _icons)
        if (p)
            CFRelease(p);
    [_settleTimer invalidate];
    [_hoverWatchdog invalidate];
}

- (void)releaseLines
{
    if (_lineUnsung)
    {
        CFRelease(_lineUnsung);
        _lineUnsung = nullptr;
    }
    if (_lineSung)
    {
        CFRelease(_lineSung);
        _lineSung = nullptr;
    }
}

// 字体：优先用随包打包的 Sarasa Gothic SC（main.cpp 里 QFontDatabase::addApplicationFont 注册到了进程的 CoreText，
// 和主界面是同一套字），找不到就退到系统的 PingFang SC
+ (CTFontRef)fontOfSize:(CGFloat)size
{
    CTFontRef font      = CTFontCreateWithName(CFSTR("Sarasa Gothic SC"), size, nullptr);
    CFStringRef family  = CTFontCopyFamilyName(font);
    const BOOL found    = family && [(__bridge NSString *)family rangeOfString:@"Sarasa"].location != NSNotFound;
    if (family)
        CFRelease(family);
    if (!found)
    {
        CFRelease(font);
        font = CTFontCreateWithName(CFSTR("PingFang SC"), size, nullptr);
    }
    return font;
}

- (BOOL)isDarkBar
{
    NSArray<NSAppearanceName> *names = @[ NSAppearanceNameAqua, NSAppearanceNameDarkAqua ];
    return [[self.effectiveAppearance bestMatchFromAppearancesWithNames:names] isEqualToString:NSAppearanceNameDarkAqua];
}

// 已唱部分的颜色。C++ 那边 applyStyle 已经把太暗的颜色往亮里提过（给深色背景准备的）；
// 菜单栏是浅色时反过来：封面取出来的浅色看不清，把亮度压到 0.4
- (NSColor *)resolvedSungColor
{
    NSColor *c = _sungColor;
    if (![self isDarkBar])
    {
        NSColor *rgb = [c colorUsingColorSpace:[NSColorSpace sRGBColorSpace]] ?: c;
        const CGFloat b = [rgb brightnessComponent];
        if (b > 0.65)
            c = [c shadowWithLevel:1.0 - 0.4 / b];
    }
    return c;
}

// 返回 ObjC 对象（ARC 下调用期间有效），调用点再桥接给 CoreText
- (NSAttributedString *)attributedStringWithColor:(CGColorRef)color
{
    NSDictionary *attrs = @{
        (__bridge NSString *)kCTFontAttributeName : (__bridge id)_font,
        (__bridge NSString *)kCTForegroundColorAttributeName : (__bridge id)color,
    };
    return [[NSAttributedString alloc] initWithString:_text attributes:attrs];
}

// 同 Renderer::ensureLayout：行或字号变了才重新排版，顺便记下每个高亮单位的横坐标
- (void)ensureLayout
{
    if (!_layoutDirty)
        return;
    _layoutDirty = NO;
    [self releaseLines];
    _unitX.clear();
    _textW = 0.0;
    if (_text.length == 0)
        return;
    if (!_font || _fontBuiltPx != _fontPx)
    {
        if (_font)
            CFRelease(_font);
        _font        = [WGMMenubarLyricsView fontOfSize:_fontPx];
        _fontBuiltPx = _fontPx;
    }
    // labelColor 这类动态颜色要按本视图所在菜单栏的明暗解析，不能按 App 自己的外观
    [self.effectiveAppearance performAsCurrentDrawingAppearance:^{
        _lineUnsung = CTLineCreateWithAttributedString(
            (__bridge CFAttributedStringRef)[self attributedStringWithColor:_unsungColor.CGColor]);
        _lineSung = CTLineCreateWithAttributedString(
            (__bridge CFAttributedStringRef)[self attributedStringWithColor:[self resolvedSungColor].CGColor]);
    }];
    _textW = CTLineGetTypographicBounds(_lineUnsung, nullptr, nullptr, nullptr);
    _unitX.reserve(_unitStarts.count);
    for (NSNumber *start in _unitStarts)
        _unitX.push_back(CTLineGetOffsetForStringIndex(_lineUnsung, start.unsignedIntValue, nullptr));
}

// 壳（系统给的那块）从视图的哪里开始。视图伸到了窗口左右两边的系统留白里，所以图标区、歌词区都从这里算。
// 每次现算：setFrame: 不保证先改原点再改尺寸，不能在 setFrameSize: 里缓存
- (CGFloat)hostLeft
{
    NSView *host = self.superview;
    if (!host || !self.window)
        return 0.0;
    // 壳的左边缘在视图坐标里的位置：视图比壳往左多伸出了一段
    return [self convertRect:host.bounds fromView:host].origin.x;
}

// 托盘图标区（图标居中）
- (NSRect)trayArea
{
    return NSMakeRect([self hostLeft], 1.0, kTrayWidth, self.bounds.size.height - 2.0);
}

// 歌词区的左边缘：有托盘图标时从图标右边开始
- (CGFloat)contentLeft
{
    return _trayIcon ? ([self hostLeft] + kTrayWidth) : kPadL;
}

- (BOOL)cursorOnTray
{
    return _trayIcon && NSMouseInRect([self mouseLocationInView], [self trayArea], self.isFlipped);
}

// 当前这句歌词在视图里横向占的范围 [left, right]；scrolling = 比能用的宽度长、正在向左滚。同 Renderer::lyricSpan
- (BOOL)lyricSpan:(CGFloat *)left right:(CGFloat *)right scrolling:(BOOL *)scrolling
{
    if (!_lineUnsung || _textW <= 0.0)
        return NO;
    const CGFloat winW   = self.bounds.size.width;
    const CGFloat textL  = [self contentLeft];
    const CGFloat availW = std::max<CGFloat>(1.0, winW - textL - kPadR);
    if (_textW > availW)
    {
        // 长句：文字向左滚，整段都用上
        *left  = textL;
        *right = winW - kPadR;
        if (scrolling)
            *scrolling = YES;
        return YES;
    }
    // 短句：文字按设置贴边（0 靠右 / 2 居中 / 其它靠左）
    const CGFloat extra = availW - _textW;
    *left               = textL + (_align == 0 ? extra : (_align == 2 ? extra * 0.5 : 0.0));
    *right              = *left + _textW;
    if (scrolling)
        *scrolling = NO;
    return YES;
}

// 悬停时最左边那个按钮离视图左边缘的距离：三个按钮固定居中在歌词文字区（图标右边 ~ 文字区右边缘），
// 不跟歌词的长短 / 对齐跑（Windows 版是跟着歌词中心走的，这里菜单栏窄、下面就是图标，固定住更稳）。
// 宽度没变时算一次就缓存，画回歌词时作废
- (CGFloat)controlsLeft
{
    if (_controlsShown)
        return _controlsLeft;
    const CGFloat winW   = self.bounds.size.width;
    const CGFloat textL  = [self contentLeft];
    const CGFloat availW = std::max<CGFloat>(1.0, winW - textL - kPadR);
    const CGFloat block  = kControlBtnW * 3.0;
    _controlsLeft        = textL + std::max<CGFloat>(0.0, (availW - block) * 0.5);
    _controlsShown       = YES;
    return _controlsLeft;
}

- (void)ensureIcons
{
    if (_icons[0])
        return;
    for (int i = 0; i < 4; ++i)
        _icons[i] = createIconPath(i);
}

- (void)drawControlsInContext:(CGContextRef)ctx
{
    [self ensureIcons];
    const CGFloat winW = self.bounds.size.width, winH = self.bounds.size.height;
    const CGFloat left = [self controlsLeft];

    // 按钮底下垫一块半透明的胶囊形底板：一是看得出现在是一排按钮，二是菜单栏是浅色时按钮也有个深底
    const CGFloat pillL = std::max<CGFloat>(2.0, left - 10.0);
    const CGFloat pillR = std::min<CGFloat>(winW - 2.0, left + kControlBtnW * 3.0 + 10.0);
    const CGFloat pillT = 2.0, pillB = winH - 2.0, pillRy = (pillB - pillT) * 0.5;
    CGPathRef pill      = CGPathCreateWithRoundedRect(CGRectMake(pillL, pillT, pillR - pillL, pillB - pillT), pillRy, pillRy, nullptr);
    CGContextSetFillColorWithColor(ctx, [NSColor colorWithWhite:0 alpha:0.28].CGColor);
    CGContextAddPath(ctx, pill);
    CGContextFillPath(ctx);
    CGContextSetStrokeColorWithColor(ctx, [NSColor colorWithWhite:1 alpha:0.16].CGColor);
    CGContextAddPath(ctx, pill);
    CGContextStrokePath(ctx);
    CGPathRelease(pill);

    NSColor *sung = [self resolvedSungColor];
    for (NSInteger i = 0; i < 3; ++i)
    {
        const BOOL usable = (i != 0) || _prevEnabled; // 一起听没有上一曲
        NSColor *color    = [NSColor colorWithWhite:1 alpha:0.88];
        if (!usable)
            color = [NSColor colorWithWhite:1 alpha:0.25];
        else if (_pressBtn == i)
            color = [sung colorWithAlphaComponent:0.7];
        else if (_hoverBtn == i)
            color = [sung colorWithAlphaComponent:1.0];
        const NSInteger icon = (i == 1) ? (_playing ? 3 : 1) : i;
        const CGFloat cx     = left + kControlBtnW * (i + 0.5);
        CGContextSaveGState(ctx);
        CGContextTranslateCTM(ctx, cx, winH * 0.5);
        if (usable)
        {
            // 阴影：Windows 版往下 1px（y 朝下），这里 y 朝上所以是 -1
            CGContextSaveGState(ctx);
            CGContextTranslateCTM(ctx, 0, -1);
            CGContextSetFillColorWithColor(ctx, [NSColor colorWithWhite:0 alpha:0.55].CGColor);
            CGContextAddPath(ctx, _icons[icon]);
            CGContextFillPath(ctx);
            CGContextRestoreGState(ctx);
        }
        CGContextSetFillColorWithColor(ctx, color.CGColor);
        CGContextAddPath(ctx, _icons[icon]);
        CGContextFillPath(ctx);
        CGContextRestoreGState(ctx);
    }
}

// 同 Renderer::drawLyric
- (void)drawLyricInContext:(CGContextRef)ctx
{
    const CGFloat winW = self.bounds.size.width, winH = self.bounds.size.height;

    // 播放点：已唱和未唱的分界
    CGFloat playX  = 0.0;
    BOOL started   = NO;
    const size_t units = _unitX.size();
    if (_charIndex >= 0 && units > 0)
    {
        const size_t idx = std::min<size_t>(static_cast<size_t>(_charIndex), units - 1);
        const CGFloat x0 = _unitX[idx];
        const CGFloat x1 = (idx + 1 < units) ? _unitX[idx + 1] : _textW;
        playX   = x0 + (x1 - x0) * clampf(_charProgress, 0.0, 1.0);
        started = YES;
    }

    BOOL scrolling = NO;
    CGFloat spanL = 0.0, spanR = 0.0;
    if (![self lyricSpan:&spanL right:&spanR scrolling:&scrolling])
        return;
    const CGFloat textL  = [self contentLeft];
    const CGFloat availW = std::max<CGFloat>(1.0, winW - textL - kPadR);

    // 文字左边缘相对视图左边缘的偏移
    CGFloat shift = 0.0;
    if (scrolling)
    {
        // 比能用的宽度长：向左滚，让正在唱的字停在这块区域的 45% 处
        CGFloat target = clampf(playX - availW * 0.45, 0.0, _textW - availW);
        _scroll += (target - _scroll) * 0.18;
        if (std::fabs(target - _scroll) < 0.25)
            _scroll = target;
        _scrollSettled = (_scroll == target);
        shift          = textL - _scroll;
    }
    else
    {
        // 比能用的宽度短：不滚，按设置贴边
        _scroll        = 0.0;
        _scrollSettled = YES;
        shift          = spanR - _textW;
    }

    // 基线：按汉字的 em 框在高度里居中（字框从基线下 0.12em 到基线上 0.88em）。CJK 字体的 ascent/descent 往往很大，
    // 按它们居中字会偏下
    const CGFloat baseline = round((winH - _fontPx) * 0.5 + 0.12 * _fontPx);
    const CGFloat textR = winW - kPadR;

    // 未唱的整行 + 阴影（菜单栏是浅色时也能看清）。文字只许出现在留白之间的区域。
    // 每次 CTLineDraw 前都要把 text matrix 归零：CoreText 画完一行会把它往后挪一行宽，而 text matrix 不属于 GState，
    // RestoreGState 恢复不了，不归零的话第二遍会画到裁剪区外面（实验里就是这么消失的）
    CGContextSaveGState(ctx);
    CGContextClipToRect(ctx, CGRectMake(textL, 0, textR - textL, winH));
    CGContextTranslateCTM(ctx, shift, baseline);
    CGContextSetTextMatrix(ctx, CGAffineTransformIdentity);
    CGContextSetShadowWithColor(ctx, CGSizeMake(0, -1), 0, [NSColor colorWithWhite:0 alpha:0.65].CGColor);
    CGContextSetFillColorWithColor(ctx, _unsungColor.CGColor);
    CTLineDraw(_lineUnsung, ctx);
    CGContextRestoreGState(ctx);

    // 已唱部分：只画到播放点为止
    const CGFloat clipX = started ? shift + playX : 0.0;
    if (clipX > textL)
    {
        CGContextSaveGState(ctx);
        CGContextClipToRect(ctx, CGRectMake(textL, 0, std::min(textR, clipX) - textL, winH));
        CGContextTranslateCTM(ctx, shift, baseline);
        CGContextSetTextMatrix(ctx, CGAffineTransformIdentity);
        CGContextSetFillColorWithColor(ctx, [self resolvedSungColor].CGColor);
        CTLineDraw(_lineSung, ctx);
        CGContextRestoreGState(ctx);
    }
}

// 托盘图标，底下按系统状态项的样子垫一层悬停 / 按下的高亮
- (void)drawTrayIconInContext:(CGContextRef)ctx
{
    const NSRect area = [self trayArea];
    if (_trayHovered || _trayPressed)
    {
        const CGFloat alpha = _trayPressed ? 0.24 : 0.13;
        NSColor *hl = [self isDarkBar] ? [NSColor colorWithWhite:1 alpha:alpha] : [NSColor colorWithWhite:0 alpha:alpha * 0.7];
        const CGFloat ry = area.size.height * 0.5;
        CGPathRef cap   = CGPathCreateWithRoundedRect(area, ry, ry, nullptr);
        CGContextSetFillColorWithColor(ctx, hl.CGColor);
        CGContextAddPath(ctx, cap);
        CGContextFillPath(ctx);
        CGPathRelease(cap);
    }
    const NSRect icon = NSMakeRect(NSMidX(area) - kTrayIconSize * 0.5, NSMidY(area) - kTrayIconSize * 0.5, kTrayIconSize, kTrayIconSize);
    [_trayIcon drawInRect:icon fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1 respectFlipped:YES hints:nil];
}

// 点图标弹托盘菜单。popUp 是同步的，菜单关掉才返回。菜单顶边贴着菜单栏下沿（状态项窗口的底边），左缘对齐图标区
- (void)popTrayMenu
{
    if (!_trayMenu)
        return;
    _trayPressed = YES;
    [self setNeedsDisplay:YES];
    [[self window] displayIfNeeded]; // 先把按下的样子画出来（popUp 是同步的，不先画就看不到）
    // inView:nil 时 atLocation 要的是屏幕坐标（原点在屏幕左下角），不是窗口坐标
    const NSRect winFrame = self.window.frame;
    const CGFloat winX    = [self convertRect:[self trayArea] toView:nil].origin.x;
    [_trayMenu popUpMenuPositioningItem:nil atLocation:NSMakePoint(winFrame.origin.x + winX, winFrame.origin.y) inView:nil];
    _trayPressed = NO;
    [self setNeedsDisplay:YES];
}

// 图标区的 tooltip（只有图标那一块有）
- (void)syncTrayToolTip
{
    if (_trayTip)
    {
        [self removeToolTip:_trayTip];
        _trayTip = 0;
    }
    if (_trayIcon && _trayTooltip.length > 0)
        _trayTip = [self addToolTipRect:[self trayArea] owner:self userData:nil];
}

- (NSString *)view:(NSView *)view stringForToolTip:(NSToolTipTag)tag point:(NSPoint)point userData:(void *)data
{
    (void)view;
    (void)tag;
    (void)point;
    (void)data;
    return _trayTooltip;
}

- (void)drawRect:(NSRect)dirtyRect
{
    (void)dirtyRect;
    CGContextRef ctx = [NSGraphicsContext currentContext].CGContext;
    CGContextSaveGState(ctx);
    if (_trayIcon)
        [self drawTrayIconInContext:ctx];
    if (!_lyricsHidden)
    {
        [self ensureLayout];
        if (_hover)
            [self drawControlsInContext:ctx];
        else if (_text.length > 0)
            [self drawLyricInContext:ctx];
    }
    CGContextRestoreGState(ctx);
    // 暂停后没有 60Hz 的推送了，但长句滚动可能还没停稳：自己再画几帧
    if (!_lyricsHidden && !_hover && !_scrollSettled && !_settleTimer)
        [self startSettleTimer];
}

- (void)startSettleTimer
{
    __weak WGMMenubarLyricsView *weakSelf = self;
    _settleTimer = [NSTimer timerWithTimeInterval:1.0 / 60 repeats:YES block:^(NSTimer *t) {
        WGMMenubarLyricsView *s = weakSelf;
        if (!s || !s.window || s->_hover || s->_scrollSettled || s->_lyricsHidden)
        {
            [t invalidate];
            s->_settleTimer = nil;
            return;
        }
        [s setNeedsDisplay:YES];
    }];
    [[NSRunLoop mainRunLoop] addTimer:_settleTimer forMode:NSRunLoopCommonModes];
}

// 客户区横坐标 x 落在第几个按钮上；不在按钮上（或者那个按钮是灰的）返回 -1。同 Engine::buttonAt
- (NSInteger)buttonAt:(NSPoint)p
{
    const CGFloat dx = p.x - [self controlsLeft];
    if (dx < 0.0 || dx >= kControlBtnW * 3.0)
        return -1;
    const NSInteger button = static_cast<NSInteger>(dx / kControlBtnW);
    if (button < 0 || button > 2)
        return -1;
    if (button == 0 && !_prevEnabled)
        return -1; // 一起听没有上一曲：那个按钮是灰的，不算按钮
    return button;
}

// 鼠标现在的位置（视图坐标）。mouseExited 事件里带的位置不可靠，直接问系统
- (NSPoint)mouseLocationInView
{
    NSPoint p = [self.window convertPointFromScreen:[NSEvent mouseLocation]];
    return [self convertPoint:p fromView:nil];
}

- (void)setFrameSize:(NSSize)newSize
{
    [super setFrameSize:newSize];
    _controlsShown = NO; // 宽度变了，按钮位置要重算
    [self updateTrackingAreas];
    [self syncTrayToolTip];
}

// 系统调（进出窗口、几何变了）。视图级的「进入 / 离开」区域只要还在、矩形没变就不动它：
// 鼠标正停在里面的时候把它删了再加，会把正在派发的进入事件弄丢
- (void)updateTrackingAreas
{
    [super updateTrackingAreas];
    if (!_buttonAreas)
        return; // initWithFrame 过程中会走到这里，那时候成员还没初始化
    // activeAlways：App 不在前台也要能感知鼠标（菜单栏上的东西本来就不该点了才激活 App）
    if (!_hoverArea || ![self.trackingAreas containsObject:_hoverArea] || !NSEqualRects(_hoverArea.rect, self.bounds))
    {
        if (_hoverArea)
            [self removeTrackingArea:_hoverArea];
        _hoverArea = [[NSTrackingArea alloc] initWithRect:self.bounds
                                                   options:(NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways | NSTrackingEnabledDuringMouseDrag)
                                                     owner:self userInfo:@{@"kind" : @"view"}];
        [self addTrackingArea:_hoverArea];
    }
    // 按钮的区域只在悬停中丢了的情况下补（悬停切换时由 syncButtonAreasLater 负责增删）
    if (_hover && _buttonAreas.count == 0)
        [self syncButtonAreas];
    // 托盘图标那块：悬停高亮
    const NSRect trayRect = [self trayArea];
    if (_trayIcon && (!_trayArea || ![self.trackingAreas containsObject:_trayArea] || !NSEqualRects(_trayArea.rect, trayRect)))
    {
        if (_trayArea)
            [self removeTrackingArea:_trayArea];
        _trayArea = [[NSTrackingArea alloc] initWithRect:trayRect
                                                  options:(NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways)
                                                    owner:self userInfo:@{ @"kind" : @"tray" }];
        [self addTrackingArea:_trayArea];
    }
    else if (!_trayIcon && _trayArea)
    {
        [self removeTrackingArea:_trayArea];
        _trayArea = nil;
    }
}

// 只动按钮的 tracking area。每个按钮各自一块：进入 / 离开决定高亮哪个，不依赖 mouseMoved
- (void)syncButtonAreas
{
    if (!_buttonAreas)
        return;
    for (NSTrackingArea *a in _buttonAreas)
        [self removeTrackingArea:a];
    [_buttonAreas removeAllObjects];
    if (!_hover)
        return;
    const NSTrackingAreaOptions opts = NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways | NSTrackingEnabledDuringMouseDrag;
    const CGFloat left = _controlsLeft;
    for (NSInteger i = 0; i < 3; ++i)
    {
        NSRect r = NSMakeRect(left + kControlBtnW * i, 0, kControlBtnW, self.bounds.size.height);
        NSTrackingArea *a = [[NSTrackingArea alloc] initWithRect:r options:opts owner:self
                                                        userInfo:@{ @"kind" : @"button", @"index" : @(i) }];
        [self addTrackingArea:a];
        [_buttonAreas addObject:a];
    }
}

// 悬停状态变了：按钮的 tracking area 要跟着增删。但不能在 AppKit 正在派发 tracking 事件的回调里改，推到下一轮
- (void)syncButtonAreasLater
{
    dispatch_async(dispatch_get_main_queue(), ^{
        [self syncButtonAreas];
    });
}

// 鼠标现在是不是真的在视图里。增删 tracking area 时系统也会补发进入 / 离开事件，不能全信，以鼠标实际位置为准
- (BOOL)mouseIsInside
{
    return NSMouseInRect([self mouseLocationInView], self.bounds, self.isFlipped);
}

// 事件带的用户数据。文档上说是 tracking area 的 userInfo，老系统上给的是 NSTrackingArea 本身，两种都认。
// 认错了的话是 unrecognized selector 异常，AppKit 在派发 tracking 事件时会把它吞掉：不崩、不报错，就是收不到事件（实测踩过）
- (NSDictionary *)infoOfEvent:(NSEvent *)event
{
    id userData = (__bridge id)event.userData;
    if ([userData isKindOfClass:[NSTrackingArea class]])
        return [(NSTrackingArea *)userData userInfo];
    return [userData isKindOfClass:[NSDictionary class]] ? userData : nil;
}

// 进入悬停：换成按钮
- (void)beginHover
{
    _hover         = YES;
    _controlsShown = NO; // 每次悬停按钮的位置重新算
    [self syncButtonAreasLater];
    _hoverBtn = [self buttonAt:[self mouseLocationInView]];
    [self setNeedsDisplay:YES];
    [self startHoverWatchdog];
}

// 退出悬停：换回歌词
- (void)endHover
{
    _hover    = NO;
    _hoverBtn = -1;
    _pressBtn = -1;
    [NSCursor.arrowCursor set];
    [self syncButtonAreasLater];
    [self setNeedsDisplay:YES];
    [_hoverWatchdog invalidate];
    _hoverWatchdog = nil;
    if (!_scrollSettled)
        [self startSettleTimer];
}

// 悬停期间 20Hz 看一眼光标还在不在视图里。不能只靠 mouseExited：它不一定来
- (void)startHoverWatchdog
{
    if (_hoverWatchdog)
        return;
    __weak WGMMenubarLyricsView *weakSelf = self;
    _hoverWatchdog = [NSTimer timerWithTimeInterval:0.05 repeats:YES block:^(NSTimer *t) {
        WGMMenubarLyricsView *s = weakSelf;
        if (!s || !s->_hover)
        {
            [t invalidate];
            s->_hoverWatchdog = nil;
            return;
        }
        if (![s mouseIsInside])
            [s endHover];
    }];
    [[NSRunLoop mainRunLoop] addTimer:_hoverWatchdog forMode:NSRunLoopCommonModes];
}

// 收到了离开事件、但光标按坐标算还在视图里：稍后再确认一次。
// 一种是区域重新注册带来的假事件，紧接着会有新的进入事件把它取消；另一种是真的离开了——
// macOS 26+ 的状态项窗口左侧有 ~12pt 的死区，光标到那里系统就认为离开了，但坐标还在视图范围内（实测）。
// 60ms 后还在悬停、期间没有新的进入事件，就当真离开了
- (void)scheduleHoverExitCheck
{
    if (_hoverExitCheckPending)
        return;
    _hoverExitCheckPending = YES;
    __weak WGMMenubarLyricsView *weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.06 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        WGMMenubarLyricsView *s = weakSelf;
        if (!s || !s->_hoverExitCheckPending)
            return;
        s->_hoverExitCheckPending = NO;
        if (s->_hover)
            [s endHover];
    });
}

// 图标区的离开事件，但光标还在图标上：稍后再确认（道理同 scheduleHoverExitCheck：左边邻近状态项的高亮区会伸过来）
- (void)scheduleTrayExitCheck
{
    if (_trayExitCheckPending)
        return;
    _trayExitCheckPending = YES;
    __weak WGMMenubarLyricsView *weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.06 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        WGMMenubarLyricsView *s = weakSelf;
        if (!s || !s->_trayExitCheckPending)
            return;
        s->_trayExitCheckPending = NO;
        if (s->_trayHovered && ![s cursorOnTray])
        {
            s->_trayHovered = NO;
            [s setNeedsDisplay:YES];
        }
    });
}

- (void)mouseEntered:(NSEvent *)event
{
    NSDictionary *info = [self infoOfEvent:event];
    const NSString *kind = info[@"kind"];
    if ([kind isEqualToString:@"tray"])
    {
        _trayExitCheckPending = NO;
        _trayHovered         = YES;
        [self setNeedsDisplay:YES];
        if (_hover)
            [self endHover]; // 光标在图标上：歌词区不显示按钮
        return;
    }
    if ([kind isEqualToString:@"view"])
    {
        _hoverExitCheckPending = NO; // 跟在假离开事件后面的进入事件：取消那次离开确认
        if (![self mouseIsInside])
            return; // 假的进入事件
        if (_hover)
            return;
        if (_lyricsHidden || [self cursorOnTray])
            return; // 没歌词，或者光标落在托盘图标上（图标有自己的区域）
        [self beginHover];
    }
    else
    {
        // 按鼠标现在的位置算（不用事件里的序号）：「上一曲」灰了以后它那块区域还在，但不算按钮
        const NSInteger now = [self buttonAt:[self mouseLocationInView]];
        if (now != _hoverBtn)
        {
            _hoverBtn = now;
            (now >= 0 ? [NSCursor.pointingHandCursor set] : [NSCursor.arrowCursor set]);
            [self setNeedsDisplay:YES];
        }
    }
}

- (void)mouseExited:(NSEvent *)event
{
    NSDictionary *info = [self infoOfEvent:event];
    const NSString *kind = info[@"kind"];
    if ([kind isEqualToString:@"tray"])
    {
        if ([self cursorOnTray])
        {
            [self scheduleTrayExitCheck]; // 光标还在图标上：可能是左边邻近状态项的高亮区伸过来带出来的假事件，稍后再确认
            return;
        }
        _trayHovered = NO;
        [self setNeedsDisplay:YES];
        // 从图标挪到歌词上：视图级的进入事件不会再来了，这里补上
        if (!_hover && !_lyricsHidden && [self mouseIsInside])
            [self beginHover];
        return;
    }
    if ([kind isEqualToString:@"view"])
    {
        if ([self mouseIsInside])
        {
            [self scheduleHoverExitCheck];
            return;
        }
        [self endHover];
    }
    else
    {
        // 可能是从一个按钮挪到相邻的按钮：按鼠标现在的位置算，别在这里把光标改回箭头（两个事件的先后不保证）
        const NSInteger now = [self buttonAt:[self mouseLocationInView]];
        if (now != _hoverBtn)
        {
            _hoverBtn = now;
            (now >= 0 ? [NSCursor.pointingHandCursor set] : [NSCursor.arrowCursor set]);
            [self setNeedsDisplay:YES];
        }
    }
}

// 按下和松开是同一个按钮才算点了它（按住拖出去再松开不算）
- (void)mouseDown:(NSEvent *)event
{
    // 托盘图标：左键右键都是弹菜单（同原生托盘）。按光标实际位置算，不信事件里的坐标
    if (_trayIcon && [self cursorOnTray])
    {
        [self popTrayMenu];
        return;
    }
    if (!_hover)
    {
        [super mouseDown:event];
        return;
    }
    const NSInteger b = [self buttonAt:[self convertPoint:event.locationInWindow fromView:nil]];
    if (b >= 0)
    {
        _pressBtn = b;
        _hoverBtn = b;
        [self setNeedsDisplay:YES]; // 画出按下的样子
    }
}

- (void)mouseUp:(NSEvent *)event
{
    (void)event;
    const NSInteger clicked = (_hoverBtn >= 0 && _hoverBtn == _pressBtn) ? _hoverBtn : -1;
    _pressBtn = -1;
    if (_hover)
        [self setNeedsDisplay:YES];
    if (clicked >= 0 && [_delegate respondsToSelector:@selector(lyricsView:didClickButton:)])
        [_delegate lyricsView:self didClickButton:clicked];
}

// 点它不抢别的窗口的焦点：第一次点击就要收到，不能只用来激活 App
- (BOOL)acceptsFirstMouse:(NSEvent *)event
{
    (void)event;
    return YES;
}

- (void)rightMouseDown:(NSEvent *)event
{
    (void)event;
    [self popTrayMenu];
}

- (void)lineChanged
{
    _layoutDirty   = YES;
    _scroll        = 0.0;
    _scrollSettled = YES;
    _controlsShown = NO;
    [self setNeedsDisplay:YES];
}

// 歌词藏起来时（挂着托盘图标，状态项还在）：悬停着的按钮也要收回去
- (void)setLyricsHidden:(BOOL)hidden
{
    _lyricsHidden = hidden;
    if (hidden && _hover)
        [self endHover];
    [self setNeedsDisplay:YES];
}

// 托盘图标 / 菜单挂上或摘掉后调一次
- (void)trayChanged
{
    _trayHovered         = NO;
    _trayPressed         = NO;
    _trayExitCheckPending = NO;
    _controlsShown       = NO; // 歌词区的起点变了
    [self updateTrackingAreas];
    [self syncTrayToolTip];
    [self setNeedsDisplay:YES];
}

- (void)styleChanged
{
    _layoutDirty = YES; // 颜色写在排版结果里，字号变了字体也要重建
    _scroll      = 0.0;
    _scrollSettled = YES;
    [self setNeedsDisplay:YES];
}

- (void)setProgress:(NSInteger)index progress:(CGFloat)progress
{
    if (_charIndex == index && _charProgress == progress)
        return;
    _charIndex    = index;
    _charProgress = progress;
    if (!_hover) // 悬停时画的是按钮，不用跟着进度重画
        [self setNeedsDisplay:YES];
}

// 菜单栏明暗变了：动态颜色要重新解析
- (void)viewDidChangeEffectiveAppearance
{
    [super viewDidChangeEffectiveAppearance];
    _layoutDirty = YES;
    [self setNeedsDisplay:YES];
}

@end

#pragma mark - 状态项

// 状态项的壳。系统给 view 的宽度只有 length，窗口左右还各留 8pt（macOS 26+ 给悬停底板用的，老系统上是 0），
// 歌词要画进那 8pt 里，不然和两边的图标隔出一大截。系统只管壳的 frame，歌词视图是它的子视图，按窗口留白往两边伸。
// 伸出去的部分照样能画、能收到 tracking 事件；只是点击派发走 hitTest，伸出去的那一小条点不到，按钮不会放到那里
@interface WGMMenubarLyricsHost : NSView
@end

@implementation WGMMenubarLyricsHost
{
    WGMMenubarLyricsView *_lyrics; // 强引用；它的 superview 是 weak，没有环
}

- (instancetype)initWithLyricsView:(WGMMenubarLyricsView *)lyrics
{
    self = [super initWithFrame:lyrics.frame];
    if (self)
    {
        _lyrics = lyrics;
        [self addSubview:lyrics];
        [self syncLyricsFrame];
    }
    return self;
}

// 按壳在窗口里的位置，把歌词视图伸到窗口的左右边缘。还没进窗口时（没有留白可查）就铺满壳
- (void)syncLyricsFrame
{
    NSRect frame = self.bounds;
    if (self.window)
    {
        const NSRect inWin = [self convertRect:self.bounds toView:nil];
        const CGFloat padL = std::max<CGFloat>(0.0, inWin.origin.x);
        const CGFloat padR = std::max<CGFloat>(0.0, self.window.frame.size.width - NSMaxX(inWin));
        frame = NSMakeRect(-padL, 0.0, NSWidth(frame) + padL + padR, NSHeight(frame));
    }
    if (!NSEqualRects(_lyrics.frame, frame))
        _lyrics.frame = frame;
}

// 系统排版时会直接改壳的 frame（刚挂上去时窗口还是 0 高），每次改完都重新算
- (void)setFrame:(NSRect)frameRect
{
    [super setFrame:frameRect];
    [self syncLyricsFrame];
}

- (void)viewDidMoveToWindow
{
    [super viewDidMoveToWindow];
    [self syncLyricsFrame];
}

@end

// 菜单栏上的状态项。方法一一对应 TaskbarLyricsWorker（Windows 的工作线程接口），TaskbarLyricsMac 转发到这里。
// macOS 26+ 上它兼任托盘（见文件头第 5 条）
@interface WGMMenubarLyrics : NSObject <WGMMenubarLyricsViewDelegate>
- (void)setEnabled:(BOOL)on;
- (void)setStyle:(const TaskbarLyricsStyle &)style;
- (void)setLine:(NSString *)text unitStarts:(const std::vector<unsigned int> &)starts;
- (void)setProgress:(int)index progress:(float)progress;
- (void)setPlaying:(BOOL)playing;
- (void)setPaused:(BOOL)paused;
- (void)setPrevEnabled:(BOOL)on;
// 点了按钮的回调（只做转发，别在里面干重活）
- (void)setCommandHandler:(const std::function<void(TaskbarLyricsCommand)> &)handler;
// 托盘：图标画在歌词左边，点它弹 menu（menu 里 target 之类的东西由 keepAlive 持着）
- (BOOL)attachTrayIcon:(NSImage *)icon tooltip:(NSString *)tooltip menu:(NSMenu *)menu keepAlive:(id)keepAlive;
- (void)detachTray;
@end

// 进程里唯一的那个状态项（TaskbarLyrics 只建一个）。mactrayitem.mm 挂托盘时从这里找
static WGMMenubarLyrics *g_menubarLyrics = nil;

@implementation WGMMenubarLyrics
{
    NSStatusItem *_item;         // 菜单栏上的状态项，view 是壳，歌词视图挂在壳里
    WGMMenubarLyricsView *_view;
    BOOL _enabled;
    BOOL _userRemoved; // 用户 ⌘ 拖动把状态项拖出了菜单栏：本次运行不再显示
    BOOL _wantShown;   // 上次要求的状态：隐藏状态下被用户拖走不算，显示状态下被拖走才是
    id _trayKeepAlive; // 托盘菜单的 target（挂上托盘时才持有）
    std::function<void(TaskbarLyricsCommand)> _onCommand;
}

- (instancetype)init
{
    self = [super init];
    if (self)
    {
        NSStatusBar *bar   = [NSStatusBar systemStatusBar];
        const NSRect rect = NSMakeRect(0, 0, kItemWidth, bar.thickness);
        _item              = [bar statusItemWithLength:kItemWidth];
        // 不设 autosaveName：被用户 ⌘ 拖走的状态项会记住，下次启动托盘也跟着没了；不记的话下次启动自己回来（同原生托盘）
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        // 自绘视图直接当状态项的 view。不设 button：悬停时系统会在 button 底下画高亮，和我们的按钮叠在一起；
        // 也不设 menu，否则点击会被系统拦截去弹菜单
        _view         = [[WGMMenubarLyricsView alloc] initWithFrame:rect];
        _view.delegate = self;
        _item.view     = [[WGMMenubarLyricsHost alloc] initWithLyricsView:_view];
#pragma clang diagnostic pop
        _item.visible = NO; // 有歌词才显示，见 updateVisible
        [_item addObserver:self forKeyPath:@"visible" options:NSKeyValueObservingOptionNew context:nullptr];
        g_menubarLyrics = self;
    }
    return self;
}

- (void)dealloc
{
    if (g_menubarLyrics == self)
        g_menubarLyrics = nil;
    [_item removeObserver:self forKeyPath:@"visible"];
    [[NSStatusBar systemStatusBar] removeStatusItem:_item];
}

// 我们自己藏它（没歌词 / 关了开关）时，想要的状态就是不可见；想要显示却被拖走了 → 那是用户不想要它了
- (void)observeValueForKeyPath:(NSString *)keyPath ofObject:(id)object change:(NSDictionary *)change context:(void *)context
{
    (void)object;
    (void)change;
    (void)context;
    if ([keyPath isEqualToString:@"visible"] && !_item.isVisible && _wantShown)
    {
        _userRemoved = YES;
        [self updateVisible];
    }
}

- (BOOL)wantsVisible
{
    return _enabled && _view.text.length > 0;
}

- (void)updateVisible
{
    const BOOL lyrics = [self wantsVisible] && !_userRemoved;
    _view.lyricsHidden = !lyrics;
    if (_view.trayIcon)
    {
        // 兼任托盘：状态项一直在，没歌词时只剩图标（宽度跟着收）
        _item.length = kTrayWidth + (lyrics ? kItemWidth : 0);
        _item.visible = !_userRemoved;
        _wantShown   = !_userRemoved;
    }
    else
    {
        _item.length = kItemWidth;
        _item.visible = lyrics;
        _wantShown   = lyrics;
    }
}

- (BOOL)attachTrayIcon:(NSImage *)icon tooltip:(NSString *)tooltip menu:(NSMenu *)menu keepAlive:(id)keepAlive
{
    if (!icon || !menu)
        return NO;
    _view.trayIcon    = icon;
    _view.trayMenu    = menu;
    _view.trayTooltip = tooltip;
    _trayKeepAlive    = keepAlive;
    [_view trayChanged];
    [self updateVisible];
    return YES;
}

- (void)detachTray
{
    if (!_view.trayIcon)
        return;
    _view.trayIcon    = nil;
    _view.trayMenu    = nil;
    _view.trayTooltip = nil;
    _trayKeepAlive    = nil;
    [_view trayChanged];
    [self updateVisible];
}

- (void)setEnabled:(BOOL)on
{
    _enabled = on;
    [self updateVisible];
}

- (void)setStyle:(const TaskbarLyricsStyle &)style
{
    _view.fontPx    = MacFontPx(style.fontPx);
    _view.align     = style.align;
    _view.sungColor = ColorOfRgb(style.sung, 1.0);
    // 未唱部分不用 style.unsung（那是给深色任务栏配的、压暗过的浅灰）：菜单栏默认白色，
    // 用系统文字色——深色菜单栏上是白、浅色上是黑（白字在浅色菜单栏上看不见）
    _view.unsungColor = [NSColor labelColor];
    [_view styleChanged];
}

- (void)setLine:(NSString *)text unitStarts:(const std::vector<unsigned int> &)starts
{
    NSMutableArray<NSNumber *> *arr = [NSMutableArray arrayWithCapacity:starts.size()];
    for (unsigned int s : starts)
        [arr addObject:@(s)];
    _view.text       = text;
    _view.unitStarts = arr;
    [_view lineChanged];
    [self updateVisible];
}

- (void)setProgress:(int)index progress:(float)progress
{
    [_view setProgress:index progress:progress];
}

// 播放中与否在 mac 这边没有帧定时器要管（进度是推送来的），只是接口对齐 Windows 版
- (void)setPlaying:(BOOL)playing
{
    (void)playing;
}

// 暂停与否只决定悬停时中间那个按钮画「播放」还是「暂停」（同 Windows 版的 setPaused）
- (void)setPaused:(BOOL)paused
{
    if (_view.playing == !paused)
        return;
    _view.playing = !paused;
    [_view setNeedsDisplay:YES];
}

- (void)setPrevEnabled:(BOOL)on
{
    if (_view.prevEnabled == on)
        return;
    _view.prevEnabled = on;
    [_view setNeedsDisplay:YES];
}

- (void)setCommandHandler:(const std::function<void(TaskbarLyricsCommand)> &)handler
{
    _onCommand = handler;
}

- (void)lyricsView:(id)view didClickButton:(NSInteger)button
{
    (void)view;
    if (_onCommand)
        _onCommand(static_cast<TaskbarLyricsCommand>(button));
}

@end

// ---------------------------------------------------------------- C++ 侧接口（TaskbarLyricsMac）

TaskbarLyricsMac::TaskbarLyricsMac()
    : m_impl((__bridge_retained void *)[[WGMMenubarLyrics alloc] init])
{
}

TaskbarLyricsMac::~TaskbarLyricsMac()
{
    // 还掉创建时 __bridge_retained 多持的那一次：状态项随之从菜单栏移除
    CFBridgingRelease(m_impl);
    m_impl = nullptr;
}

#define WGM_IMPL ((__bridge WGMMenubarLyrics *)m_impl)

void TaskbarLyricsMac::setEnabled(bool on)
{
    [WGM_IMPL setEnabled:on];
}

void TaskbarLyricsMac::setStyle(const TaskbarLyricsStyle &style)
{
    [WGM_IMPL setStyle:style];
}

void TaskbarLyricsMac::setLine(const QString &text, const std::vector<unsigned int> &unitStarts)
{
    [WGM_IMPL setLine:text.toNSString() unitStarts:unitStarts];
}

void TaskbarLyricsMac::setProgress(int charIndex, float progress)
{
    [WGM_IMPL setProgress:charIndex progress:progress];
}

void TaskbarLyricsMac::setPlaying(bool playing)
{
    [WGM_IMPL setPlaying:playing];
}

void TaskbarLyricsMac::setPaused(bool paused)
{
    [WGM_IMPL setPaused:paused];
}

void TaskbarLyricsMac::setPrevEnabled(bool on)
{
    [WGM_IMPL setPrevEnabled:on];
}

void TaskbarLyricsMac::setCommandHandler(const std::function<void(TaskbarLyricsCommand)> &handler)
{
    [WGM_IMPL setCommandHandler:handler];
}

// ---------------------------------------------------------------- 托盘挂载入口（mactrayitem.mm 调）

BOOL WGMAttachTrayToMenubarLyrics(NSImage *icon, NSString *tooltip, NSMenu *menu, id keepAlive)
{
    return g_menubarLyrics ? [g_menubarLyrics attachTrayIcon:icon tooltip:tooltip menu:menu keepAlive:keepAlive] : NO;
}

void WGMDetachTrayFromMenubarLyrics(void)
{
    [g_menubarLyrics detachTray];
}

#endif // Q_OS_MAC
