#include "AppleHudGlass.h"
#include "Glyphs.h"
#include "Host.h"
#include "HudGlassSurface.h"
#include <QGuiApplication>
#include <QJsonObject>
#include <QPainter>
#include <QWindow>
#include <QtMath>
#include <algorithm>
#include <utility>
#include <vector>
#import <QuartzCore/QuartzCore.h>
#if defined(Q_OS_MACOS)
#import <AppKit/AppKit.h>
#elif defined(Q_OS_IOS)
#import <UIKit/UIKit.h>
#endif

#if (defined(Q_OS_MACOS) && __MAC_OS_X_VERSION_MAX_ALLOWED >= 260000) || \
    (defined(Q_OS_IOS) && __IPHONE_OS_VERSION_MAX_ALLOWED >= 260000)
#define RHINE_NATIVE_GLASS 1
#endif

#if RHINE_NATIVE_GLASS && defined(Q_OS_MACOS)
@interface RhineHudGlassOverlay : NSView
@end

@implementation RhineHudGlassOverlay
- (NSView *)hitTest:(NSPoint)point {
    (void)point;
    return nil;
}
@end
#endif

#if RHINE_NATIVE_GLASS && defined(Q_OS_IOS)
@interface RhineHudTabDelegate : NSObject <UITabBarControllerDelegate> {
  @public
    std::function<void(QString)> navigate;
}
- (void)openPlayer;
- (void)togglePlayback;
- (void)nextTrack;
@end

@implementation RhineHudTabDelegate
- (BOOL)tabBarController:(UITabBarController *)controller shouldSelectTab:(UITab *)tab {
    if (controller.selectedTab == tab && navigate) {
        // 同一标签仍可从 Qt 子页返回所属入口。
        navigate(QString::fromNSString(tab.identifier));
        return NO;
    }
    return YES;
}

- (void)tabBarController:(UITabBarController *)controller
            didSelectTab:(UITab *)tab
             previousTab:(UITab *)previousTab {
    Q_UNUSED(controller);
    Q_UNUSED(previousTab);
    if (navigate) {
        navigate(QString::fromNSString(tab.identifier));
    }
}
- (void)openPlayer {
    if (navigate) {
        navigate(QStringLiteral("player:detail"));
    }
}
- (void)togglePlayback {
    if (navigate) {
        navigate(QStringLiteral("player:toggle"));
    }
}
- (void)nextTrack {
    if (navigate) {
        navigate(QStringLiteral("player:next"));
    }
}
@end

API_AVAILABLE(ios(26.0))
@interface RhineHudTabHost : UIView
@property(nonatomic, weak) UITabBarController *controller;
@end

@implementation RhineHudTabHost
- (UIView *)hitTest:(CGPoint)point withEvent:(UIEvent *)event {
    UIView *hit = [super hitTest:point withEvent:event];
    UIView *accessory = self.controller.bottomAccessory.contentView;
    UITabBar *tabBar = self.controller.tabBar;
    // 底栏之外仍由下层 Qt 窗口接收触摸。
    if ((accessory && [hit isDescendantOfView:accessory]) || (tabBar && [hit isDescendantOfView:tabBar])) {
        return hit;
    }
    for (UIView *view = hit; view && view != self; view = view.superview) {
        if ([view isKindOfClass:UIControl.class]) {
            return hit;
        }
    }
    return nil;
}
@end

API_AVAILABLE(ios(26.0))
@interface RhineHudMiniPlayer : UIView {
    UIButton *_details;
    UIButton *_play;
    NSString *_playSymbol;
    UIButton *_next;
    UIImageView *_artwork;
    UILabel *_title;
    UILabel *_subtitle;
    qint64 _coverKey;
}
- (instancetype)initWithDelegate:(RhineHudTabDelegate *)delegate;
- (void)applyState:(const HudGlassTabBar &)state artwork:(const QImage &)artwork;
@end

@implementation RhineHudMiniPlayer
- (instancetype)initWithDelegate:(RhineHudTabDelegate *)delegate {
    self = [super initWithFrame:CGRectZero];
    if (!self) {
        return nil;
    }
    _details = [UIButton buttonWithType:UIButtonTypeSystem];
    _details.accessibilityLabel = @"打开当前歌曲播放页面";
    [_details addTarget:delegate action:@selector(openPlayer) forControlEvents:UIControlEventTouchUpInside];
    _play = [UIButton buttonWithType:UIButtonTypeSystem];
    [_play addTarget:delegate action:@selector(togglePlayback) forControlEvents:UIControlEventTouchUpInside];
    _next = [UIButton buttonWithType:UIButtonTypeSystem];
    [_next addTarget:delegate action:@selector(nextTrack) forControlEvents:UIControlEventTouchUpInside];
    [_next setImage:[UIImage systemImageNamed:@"forward.end.fill"] forState:UIControlStateNormal];
    _next.accessibilityLabel = @"下一首";
    _play.tintColor = UIColor.labelColor;
    _next.tintColor = UIColor.labelColor;

    _artwork = [[UIImageView alloc] initWithImage:[UIImage systemImageNamed:@"music.note"]];
    _artwork.contentMode = UIViewContentModeCenter;
    _artwork.preferredSymbolConfiguration =
        [UIImageSymbolConfiguration configurationWithPointSize:16. weight:UIImageSymbolWeightMedium];
    _artwork.backgroundColor = UIColor.tertiarySystemFillColor;
    _artwork.clipsToBounds = YES;
    _artwork.layer.cornerRadius = 6.;
    _artwork.tintColor = UIColor.secondaryLabelColor;
    _title = [[UILabel alloc] init];
    _title.font = [UIFont preferredFontForTextStyle:UIFontTextStyleSubheadline];
    _title.textColor = UIColor.labelColor;
    _subtitle = [[UILabel alloc] init];
    _subtitle.font = [UIFont preferredFontForTextStyle:UIFontTextStyleCaption1];
    _subtitle.textColor = UIColor.secondaryLabelColor;
    for (UILabel *label in @[_title, _subtitle]) {
        label.numberOfLines = 1;
        label.adjustsFontForContentSizeCategory = YES;
        label.lineBreakMode = NSLineBreakByTruncatingTail;
        [label setContentCompressionResistancePriority:UILayoutPriorityDefaultLow
                                               forAxis:UILayoutConstraintAxisHorizontal];
    }
    auto *labels = [[UIStackView alloc] initWithArrangedSubviews:@[_title, _subtitle]];
    labels.axis = UILayoutConstraintAxisVertical;
    auto *details = [[UIStackView alloc] initWithArrangedSubviews:@[_artwork, labels]];
    details.alignment = UIStackViewAlignmentCenter;
    details.spacing = 8.;
    details.userInteractionEnabled = NO;
    details.accessibilityElementsHidden = YES;
    details.translatesAutoresizingMaskIntoConstraints = NO;
    [_details addSubview:details];

    auto *controls = [[UIStackView alloc] initWithArrangedSubviews:@[_details, _play, _next]];
    controls.alignment = UIStackViewAlignmentFill;
    controls.translatesAutoresizingMaskIntoConstraints = NO;
    [self addSubview:controls];
    [NSLayoutConstraint activateConstraints:@[
        [controls.leadingAnchor constraintEqualToAnchor:self.leadingAnchor
                                               constant:HudGlassMiniPlayer::LeadingInset],
        [controls.trailingAnchor constraintEqualToAnchor:self.trailingAnchor constant:-6.],
        [controls.topAnchor constraintEqualToAnchor:self.topAnchor],
        [controls.bottomAnchor constraintEqualToAnchor:self.bottomAnchor],
        [details.leadingAnchor constraintEqualToAnchor:_details.leadingAnchor],
        [details.trailingAnchor constraintEqualToAnchor:_details.trailingAnchor],
        [details.centerYAnchor constraintEqualToAnchor:_details.centerYAnchor],
        [_artwork.widthAnchor constraintEqualToConstant:HudGlassMiniPlayer::ArtworkWidth],
        [_artwork.heightAnchor constraintEqualToAnchor:_artwork.widthAnchor],
        [_play.widthAnchor constraintEqualToConstant:44.],
        [_next.widthAnchor constraintEqualToConstant:44.],
    ]];
    return self;
}

- (void)applyState:(const HudGlassTabBar &)state artwork:(const QImage &)artwork {
    _title.text = state.displayTitle().toNSString();
    _subtitle.text = state.subtitle.toNSString();
    _subtitle.hidden = _subtitle.text.length == 0;
    _details.accessibilityValue = _title.text;
    _details.enabled = state.hasTrack;
    _play.enabled = state.hasTrack;
    _next.enabled = state.hasTrack;
    NSString *symbol = [NSString stringWithUTF8String:state.playSymbol()];
    if (![_playSymbol isEqualToString:symbol]) {
        _playSymbol = symbol;
        [_play setImage:[UIImage systemImageNamed:symbol] forState:UIControlStateNormal];
    }
    const auto pose = state.loading ? GlassPlayPose{} : state.playPose.value_or(GlassPlayPose{});
    _play.imageView.transform = CGAffineTransformMakeScale(pose.scale, pose.scale);
    _play.imageView.alpha = pose.opacity * std::max(pose.pauseMix, 1. - pose.pauseMix);
    _play.accessibilityLabel = [NSString stringWithUTF8String:state.playLabel()];
    if (artwork.cacheKey() != _coverKey) {
        _coverKey = artwork.cacheKey();
        if (CGImageRef pixels = artwork.toCGImage()) {
            _artwork.image = [UIImage imageWithCGImage:pixels];
            _artwork.contentMode = UIViewContentModeScaleAspectFill;
            _artwork.backgroundColor = UIColor.clearColor;
            CGImageRelease(pixels);
        } else {
            _artwork.image = [UIImage systemImageNamed:@"music.note"];
            _artwork.contentMode = UIViewContentModeCenter;
            _artwork.backgroundColor = UIColor.tertiarySystemFillColor;
        }
    }
}
@end
#endif

#if RHINE_NATIVE_GLASS
namespace {
#ifdef Q_OS_MACOS
using NativeView = NSView;
#else
using NativeView = UIView;
#endif

struct Panel {
    NativeView *container = nil;
    NativeView *glass = nil;
    CALayer *foreground = nil;
    CALayer *progress = nil;
    QRectF progressBounds;
    QJsonArray progressCommands;
    QJsonArray commands;
    QList<qint64> images;
    QList<QRectF> inputRegions;
    QRectF bounds;
    double radius = 0;
    double pixelScale = 0;
    double inputMaskScale = 0;
    double offsetY = 0.;
    bool dark = false;
#ifdef Q_OS_IOS
    double opacity = 0.;
    UIViewPropertyAnimator *effectAnimator = nil;
    bool effectDeparting = false;
#endif
};

void removePanel(Panel &panel) {
#ifdef Q_OS_IOS
    [panel.effectAnimator stopAnimation:YES];
#endif
    [panel.container removeFromSuperview];
    panel = {};
}

/** 创建同窗口玻璃容器，把 HUD 前景放进系统提供的内容视图。 */
void createPanel(Panel &panel, NativeView *target, bool interactive) {
#ifdef Q_OS_MACOS
    if (@available(macOS 26.0, *)) {
        auto *container = [[RhineHudGlassOverlay alloc] initWithFrame:NSZeroRect];
        auto *glass = [[NSGlassEffectView alloc] initWithFrame:NSZeroRect];
        auto *foreground = [[NSView alloc] initWithFrame:NSZeroRect];
        foreground.layer = [CALayer layer];
        foreground.wantsLayer = YES;
        glass.style = NSGlassEffectViewStyleRegular;
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 270000
        if (@available(macOS 27.0, *)) {
            glass.effectIsInteractive = interactive;
        }
#else
        Q_UNUSED(interactive);
#endif
        glass.contentView = foreground;
        [container addSubview:glass];
        [target addSubview:container positioned:NSWindowAbove relativeTo:nil];
        panel.container = container;
        panel.glass = glass;
        panel.foreground = foreground.layer;
    }
#else
    Q_UNUSED(interactive);
    if (@available(iOS 26.0, *)) {
        auto *glass = [[UIVisualEffectView alloc] initWithEffect:nil];
        glass.userInteractionEnabled = NO;
        glass.accessibilityElementsHidden = YES;
        auto *foreground = [[UIView alloc] initWithFrame:glass.contentView.bounds];
        foreground.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        [glass.contentView addSubview:foreground];
        [target addSubview:glass];
        panel.container = glass;
        panel.glass = glass;
        panel.foreground = foreground.layer;
    }
#endif
    panel.foreground.masksToBounds = YES;
    panel.foreground.cornerCurve = kCACornerCurveContinuous;
}

void layoutPanel(Panel &panel, const QRectF &bounds, double radius, bool dark, NativeView *target) {
    const bool capsule = radius * 2. >= bounds.height() - .5;
#ifdef Q_OS_MACOS
    if (@available(macOS 26.0, *)) {
        const auto y = target.isFlipped ? bounds.top() : NSHeight(target.bounds) - bounds.bottom();
        panel.container.frame = NSMakeRect(bounds.x(), y, bounds.width(), bounds.height());
        auto *glass = (NSGlassEffectView *)panel.glass;
        glass.frame = panel.container.bounds;
        glass.contentView.frame = glass.bounds;
        glass.appearance =
            [NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
        glass.cornerRadius = radius;
    }
#else
    if (@available(iOS 26.0, *)) {
        auto *glass = (UIVisualEffectView *)panel.glass;
        glass.bounds = CGRectMake(0., 0., bounds.width(), bounds.height());
        glass.center = CGPointMake(bounds.center().x(), bounds.center().y());
        glass.overrideUserInterfaceStyle = dark ? UIUserInterfaceStyleDark : UIUserInterfaceStyleLight;
        glass.cornerConfiguration =
            capsule ? [UICornerConfiguration capsuleConfiguration]
                    : [UICornerConfiguration configurationWithRadius:[UICornerRadius fixedRadius:radius]];
    }
    Q_UNUSED(target);
#endif
    panel.foreground.cornerCurve = capsule ? kCACornerCurveCircular : kCACornerCurveContinuous;
    panel.foreground.cornerRadius = radius;
}

// QML 保留文本输入、系统输入法和焦点。遮罩只为这些前景控件让出显示区域。
QList<QRectF> pageInputRegions(const QJsonObject &state, const QRectF &bounds) {
    QList<QRectF> regions;
    const auto add = [&](QRectF area) {
        area = area.intersected(bounds);
        if (!area.isEmpty()) {
            regions.append(area.translated(-bounds.topLeft()));
        }
    };
    const auto modal = state["modal"].toString();
    const auto settings = state["settingsSearchRect"].toObject();
    add({settings["x"].toDouble(), settings["y"].toDouble(), settings["width"].toDouble(),
         settings["height"].toDouble()});
    const bool playlistSearch = state["playlistSearchActive"].toBool();
    const double x = state["inputX"].toDouble();
    const double width = state["inputWidth"].toDouble();
    const double offset = state["modalOffset"].toDouble();
    if (modal == "search" || modal == "saved" || playlistSearch) {
        // 旧式工具栏的顶部说明和左侧刻度由面板绘制。
        const bool inset = !playlistSearch && !state["spotlightSearch"].toBool();
        const double left = inset ? 3. : 0.;
        const double top = inset ? 12. : 0.;
        add({x + left, state["inputY"].toDouble(302.) + (playlistSearch ? 0. : offset) + top, width - left,
             state["inputHeight"].toDouble(54.) - top});
    }
    const bool phoneLogin = modal == "login" && state["loginMethod"] == "phone";
    if (phoneLogin || modal == "playlist-form") {
        const double accountTop = 430. + offset;
        const double buttonWidth = 170.;
        // 与 Overlay.qml 的手机号输入框和验证码按钮对齐，保留两者之间的玻璃。
        add({x, accountTop, phoneLogin ? width - 180. : width, 55.});
        if (phoneLogin) {
            add({x + width - buttonWidth, accountTop, buttonWidth, 55.});
            add({x, 541. + offset, width, 55.});
        }
        add({x + width - buttonWidth, (phoneLogin ? 611. : 530.) + offset, buttonWidth, 36.});
    }
    return regions;
}

void layoutInputMask(Panel &panel, const QSizeF &size, double scale, const QList<QRectF> &regions) {
#ifdef Q_OS_MACOS
    if (regions.isEmpty()) {
        panel.container.layer.mask = nil;
        return;
    }
    panel.container.wantsLayer = YES;
    const CGRect frame = CGRectMake(0, 0, size.width(), size.height());
    const auto path = CGPathCreateMutable();
    CGPathAddRect(path, nullptr, frame);
    const auto holes = CGPathCreateMutable();
    for (const auto &r : regions) {
        const double y = panel.container.isFlipped ? r.y() * scale : size.height() - r.bottom() * scale;
        CGPathAddRect(holes, nullptr, CGRectMake(r.x() * scale, y, r.width() * scale, r.height() * scale));
    }
    auto *mask = [CAShapeLayer layer];
    mask.frame = frame;
    // 性能面板可能与搜索输入重叠。以非零环绕规则合并所有孔，再从玻璃自身轮廓扣除。
    const auto visiblePath = CGPathCreateCopyBySubtractingPath(path, holes, false);
    mask.path = visiblePath;
    CGPathRelease(visiblePath);
    CGPathRelease(holes);
    CGPathRelease(path);
    panel.container.layer.mask = mask;
#else
    if (regions.isEmpty()) {
        panel.glass.maskView = nil;
        return;
    }
    const CGRect frame = CGRectMake(0, 0, size.width(), size.height());
    auto *format = [UIGraphicsImageRendererFormat defaultFormat];
    format.scale = 1.;
    auto *renderer = [[UIGraphicsImageRenderer alloc] initWithBounds:frame format:format];
    UIImage *image = [renderer imageWithActions:^(UIGraphicsImageRendererContext *context) {
        [UIColor.whiteColor setFill];
        [context fillRect:frame];
        for (const auto &region : regions) {
            CGContextClearRect(context.CGContext, CGRectMake(region.x() * scale, region.y() * scale,
                                                            region.width() * scale, region.height() * scale));
        }
    }];
    panel.glass.maskView = [[UIImageView alloc] initWithImage:image];
#endif
}

void paintContent(CALayer *layer, const QRectF &bounds, const QJsonArray &commands, double pixelScale,
                  double dpr, Glyphs &glyphs, Host &host) {
    const QSize size(qCeil(bounds.width() * pixelScale), qCeil(bounds.height() * pixelScale));
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.scale(pixelScale, pixelScale);
    painter.translate(-bounds.topLeft());
    glyphs.commands(painter, commands, [&host](QString key) { return host.image(key); }, true);
    painter.end();
    if (CGImageRef pixels = image.toCGImage()) {
        layer.contentsScale = dpr;
        layer.contents = (__bridge id)pixels;
        CGImageRelease(pixels);
    }
}

#ifdef Q_OS_IOS
API_AVAILABLE(ios(26.0))
void updateGlassEffect(Panel &panel, const HudGlassSurface &surface, bool reduced) {
    auto *glass = (UIVisualEffectView *)panel.glass;
    const double opacity = surface.opacity;
    const double previousOpacity = std::exchange(panel.opacity, opacity);
    const bool transitioning = opacity > 0. && opacity < 1. && !reduced;
    if (!transitioning) {
        if (panel.effectAnimator) {
            [panel.effectAnimator stopAnimation:YES];
            panel.effectAnimator = nil;
        }
        const bool visible = opacity > 0.;
        if (visible != (glass.effect != nil)) {
            glass.effect = visible ? [UIGlassEffect effectWithStyle:UIGlassEffectStyleRegular] : nil;
        }
        panel.container.hidden = !visible;
        return;
    }

    panel.container.hidden = NO;
    const bool departing = surface.departing || opacity < previousOpacity;
    if (panel.effectAnimator && panel.effectDeparting != departing) {
        [panel.effectAnimator stopAnimation:YES];
        panel.effectAnimator = nil;
    }
    if (!panel.effectAnimator) {
        // 系统在 effect 与 nil 之间渲染材质过渡，和 Qt 前景使用同一进度。
        panel.effectDeparting = departing;
        auto *effect = [UIGlassEffect effectWithStyle:UIGlassEffectStyleRegular];
        glass.effect = panel.effectDeparting ? effect : nil;
        UIVisualEffect *destination = panel.effectDeparting ? nil : effect;
        panel.effectAnimator = [[UIViewPropertyAnimator alloc] initWithDuration:1.
                                                                          curve:UIViewAnimationCurveLinear
                                                                     animations:^{ glass.effect = destination; }];
        panel.effectAnimator.pausesOnCompletion = YES;
        [panel.effectAnimator startAnimation];
        [panel.effectAnimator pauseAnimation];
    }
    panel.effectAnimator.fractionComplete = panel.effectDeparting ? 1. - opacity : opacity;
}
#endif

void updatePanel(Panel &panel, const HudGlassSurface &surface, bool dark, bool reduced, bool interactive,
                 NativeView *target, double scale, double dpr, Glyphs &glyphs, Host &host,
                 const QList<QRectF> &inputRegions = {}) {
    if (!target || surface.bounds.isEmpty() || surface.commands.isEmpty()) {
        removePanel(panel);
        return;
    }
    if (!panel.container) {
        createPanel(panel, target, interactive);
    }
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
#ifdef Q_OS_MACOS
    Q_UNUSED(reduced);
    if (panel.container.alphaValue != surface.opacity) {
        panel.container.alphaValue = surface.opacity;
    }
#else
    panel.foreground.opacity = surface.opacity;
#endif

    const QRectF bounds(surface.bounds.topLeft() * scale, surface.bounds.size() * scale);
    const double offsetY = surface.offsetY * scale;
    const double radius = surface.cornerRadius * scale;
    const double pixelScale = scale * dpr;
    QList<qint64> images;
    for (const auto &value : surface.commands) {
        const auto command = value.toArray();
        const auto op = command.at(0).toString();
        if (op == "image" || op == "rounded-image") {
            images.append(host.image(command.at(1).toString()).cacheKey());
        }
    }
    const bool geometryChanged = bounds != panel.bounds || radius != panel.radius;
    const bool appearanceChanged = dark != panel.dark;
    if (geometryChanged || appearanceChanged || offsetY != panel.offsetY) {
        layoutPanel(panel, bounds.translated(0., offsetY), radius, dark, target);
    }
    if (inputRegions != panel.inputRegions ||
        (!inputRegions.isEmpty() && (bounds.size() != panel.bounds.size() || scale != panel.inputMaskScale))) {
        layoutInputMask(panel, bounds.size(), scale, inputRegions);
        panel.inputRegions = inputRegions;
        panel.inputMaskScale = scale;
    }
    if (geometryChanged || appearanceChanged || pixelScale != panel.pixelScale ||
        surface.commands != panel.commands || images != panel.images) {
        paintContent(panel.foreground, surface.bounds, surface.commands, pixelScale, dpr, glyphs, host);
    }
    if (surface.progressBounds.isEmpty()) {
        [panel.progress removeFromSuperlayer];
        panel.progress = nil;
    } else if (!panel.progress || geometryChanged || pixelScale != panel.pixelScale ||
               surface.progressBounds != panel.progressBounds || surface.progressCommands != panel.progressCommands) {
        if (!panel.progress) {
            panel.progress = [CALayer layer];
            [panel.foreground addSublayer:panel.progress];
        }
        // 进度子层与主前景等高，macOS 和 iOS 使用同一个原点。
        const auto &area = surface.progressBounds;
        panel.progress.frame = CGRectMake((area.left() - surface.bounds.left()) * scale, 0.,
                                          area.width() * scale, area.height() * scale);
        paintContent(panel.progress, area, surface.progressCommands, pixelScale, dpr, glyphs, host);
    }
    panel.progressBounds = surface.progressBounds;
    panel.progressCommands = surface.progressCommands;
    panel.bounds = bounds;
    panel.offsetY = offsetY;
    panel.radius = radius;
    panel.dark = dark;
    panel.pixelScale = pixelScale;
    panel.commands = surface.commands;
    panel.images = std::move(images);
    [CATransaction commit];
#ifdef Q_OS_IOS
    if (@available(iOS 26.0, *)) {
        updateGlassEffect(panel, surface, reduced || UIAccessibilityIsReduceMotionEnabled());
    }
#endif
}

#ifdef Q_OS_IOS
struct IOSBottomBar {
    RhineHudTabHost *host = nil;
    UITabBarController *controller = nil;
    RhineHudMiniPlayer *miniPlayer = nil;
    UITabAccessory *accessory = nil;
    std::optional<HudGlassTabBar> snapshot;
    qint64 coverKey = 0;
    double inset = 0.;
};

API_AVAILABLE(ios(26.0))
void removeBottomBar(IOSBottomBar &bar) {
    [bar.controller willMoveToParentViewController:nil];
    [bar.controller.view removeFromSuperview];
    [bar.host removeFromSuperview];
    [bar.controller removeFromParentViewController];
    bar = {};
}

API_AVAILABLE(ios(26.0))
IOSBottomBar createBottomBar(UIViewController *parent, RhineHudTabDelegate *delegate) {
    auto *tabs = [NSMutableArray<UITab *> arrayWithCapacity:std::size(hudGlassTabs)];
    for (const auto &tab : hudGlassTabs) {
        NSString *identifier = [NSString stringWithUTF8String:tab.route];
        UIImage *image = [UIImage systemImageNamed:[NSString stringWithUTF8String:tab.symbol]];
        auto *item = [[UITab alloc] initWithTitle:[NSString stringWithUTF8String:tab.title]
                                           image:image
                                      identifier:identifier
                          viewControllerProvider:^UIViewController *(UITab *tab) {
            Q_UNUSED(tab);
            auto *page = [[UIViewController alloc] init];
            page.view.backgroundColor = UIColor.clearColor;
            return page;
        }];
        item.accessibilityIdentifier = identifier;
        [tabs addObject:item];
    }

    auto *controller = [[UITabBarController alloc] initWithTabs:tabs];
    controller.delegate = delegate;
    // 禁止滚动时折叠底栏与迷你播放栏，避免列表滚动引发页面布局抖动或异常。
    controller.tabBarMinimizeBehavior = UITabBarMinimizeBehaviorNever;
    auto *host = [[RhineHudTabHost alloc] initWithFrame:CGRectZero];
    host.controller = controller;
    auto *miniPlayer = [[RhineHudMiniPlayer alloc] initWithDelegate:delegate];
    auto *accessory = [[UITabAccessory alloc] initWithContentView:miniPlayer];

    [parent addChildViewController:controller];
    [parent.view addSubview:host];
    UIView *content = controller.view;
    content.backgroundColor = UIColor.clearColor;
    content.translatesAutoresizingMaskIntoConstraints = NO;
    [host addSubview:content];
    [NSLayoutConstraint activateConstraints:@[
        [content.leadingAnchor constraintEqualToAnchor:host.leadingAnchor],
        [content.trailingAnchor constraintEqualToAnchor:host.trailingAnchor],
        [content.topAnchor constraintEqualToAnchor:host.topAnchor],
        [content.bottomAnchor constraintEqualToAnchor:host.bottomAnchor],
    ]];
    [controller didMoveToParentViewController:parent];
    // 一次性挂载底栏与迷你播放栏，后续显隐完全跟随 Qt 转场进度（bar.host.alpha / hidden），
    // 避免 UIKit 自带异步退场/入场动画与列表淡入淡出脱节。
    [controller setTabBarHidden:NO animated:NO];
    [controller setBottomAccessory:accessory animated:NO];
    host.alpha = 0.;
    host.hidden = YES;
    return {host, controller, miniPlayer, accessory};
}

API_AVAILABLE(ios(26.0))
void updateBottomBar(IOSBottomBar &bar, UIView *target, RhineHudTabDelegate *delegate,
                     const HudGlassSurface *surface, bool dark, double scale, Host &host) {
    UIViewController *parent = target.window.rootViewController;
    if (!parent) {
        return;
    }
    if (bar.controller && bar.controller.parentViewController != parent) {
        removeBottomBar(bar);
    }
    const double opacity =
        surface && surface->tabBar->presented ? std::clamp(surface->opacity, 0., 1.) : 0.;
    const bool visible = opacity > .001;
    const bool firstPresentation = !bar.controller;
    if (firstPresentation) {
        if (!visible) {
            return;
        }
        bar = createBottomBar(parent, delegate);
    }
    UIView *parentView = bar.host.superview;
    if (!parentView) {
        return;
    }
    const auto baseFrame = [target convertRect:target.bounds toView:parentView];
    const double offsetY = surface ? surface->offsetY * scale : 0.;
    const auto frame = CGRectOffset(baseFrame, 0., offsetY);
    const bool resized = !CGRectEqualToRect(bar.host.frame, frame);
    if (resized) {
        bar.host.frame = frame;
    }
    const auto style = dark ? UIUserInterfaceStyleDark : UIUserInterfaceStyleLight;
    if (bar.controller.overrideUserInterfaceStyle != style) {
        bar.controller.overrideUserInterfaceStyle = style;
    }
    if (surface) {
        const auto &state = *surface->tabBar;
        if (state.selectedIndex >= 0 && state.selectedIndex < NSInteger(bar.controller.tabs.count)) {
            UITab *tab = bar.controller.tabs[state.selectedIndex];
            if (bar.controller.selectedTab != tab) {
                bar.controller.selectedTab = tab;
            }
        }
        const QImage cover = state.cover.isEmpty() ? QImage() : host.image(state.cover);
        if (!bar.snapshot || *bar.snapshot != state || bar.coverKey != cover.cacheKey()) {
            [bar.miniPlayer applyState:state artwork:cover];
            bar.snapshot = state;
            bar.coverKey = cover.cacheKey();
        }
    }
    bar.host.userInteractionEnabled = visible && surface->acceptsInput && opacity >= .99;
    bar.host.accessibilityElementsHidden = !bar.host.userInteractionEnabled;
    const bool visibilityChanged = bar.host.hidden == visible;
    if (visible && (resized || firstPresentation)) {
        [bar.host layoutIfNeeded];
    }
    if (bar.host.alpha != opacity) {
        bar.host.alpha = opacity;
    }
    if (visibilityChanged) {
        bar.host.hidden = !visible;
    }
    if (visible && offsetY == 0. && bar.miniPlayer.window && !CGRectIsEmpty(bar.miniPlayer.bounds)) {
        const CGRect accessory = [bar.miniPlayer convertRect:bar.miniPlayer.bounds toView:target];
        const CGRect layout = [bar.controller.view convertRect:bar.controller.contentLayoutGuide.layoutFrame
                                                        toView:target];
        const double windowHeight = CGRectGetHeight(target.bounds);
        double top = CGRectGetMinY(accessory);
        if (!CGRectIsEmpty(layout)) {
            top = qMin(top, CGRectGetMaxY(layout));
        }
        if (windowHeight > 0. && top > 0. && CGRectGetMaxY(accessory) <= windowHeight) {
            bar.inset = qRound((windowHeight - top) * 1080. / windowHeight);
        }
    }
}
#endif
} // namespace
#endif

struct AppleHudGlass::State {
#if RHINE_NATIVE_GLASS
    __weak NativeView *target = nil;
    Panel page;
    Panel player;
    Panel feedback;
    std::vector<Panel> extras;
    double dpr = 1;
#ifdef Q_OS_IOS
    RhineHudTabDelegate *tabDelegate = nil;
    IOSBottomBar bottomBar;
#endif
#endif
};

AppleHudGlass::AppleHudGlass(std::function<void(QString)> navigate) : m_state(std::make_unique<State>()) {
#if RHINE_NATIVE_GLASS && defined(Q_OS_IOS)
    m_state->tabDelegate = [[RhineHudTabDelegate alloc] init];
    m_state->tabDelegate->navigate = std::move(navigate);
#else
    Q_UNUSED(navigate);
#endif
}

AppleHudGlass::~AppleHudGlass() {
    clear();
}

bool AppleHudGlass::prepare(QWindow *window) {
#if RHINE_NATIVE_GLASS
#ifdef Q_OS_MACOS
    if (!__builtin_available(macOS 26.0, *)) {
        return false;
    }
    constexpr auto platform = "cocoa";
#else
    if (!__builtin_available(iOS 26.0, *)) {
        return false;
    }
    constexpr auto platform = "ios";
#endif
    // QWindow::winId() 在对应 Qt 平台插件中才是可挂载的原生视图。
    static const bool supportsWindow = QGuiApplication::platformName() == QLatin1String(platform) &&
                                       !QCoreApplication::arguments().contains("--capture");
    bool attached = window && window->handle();
#ifdef Q_OS_MACOS
    attached = attached && window->isExposed();
#endif
    if (!supportsWindow || !attached) {
        clear();
        return false;
    }
    NativeView *target = (__bridge NativeView *)reinterpret_cast<void *>(window->winId());
    if (target != m_state->target) {
        clear();
        m_state->target = target;
    }
    m_state->dpr = window->devicePixelRatio();
    const auto bounds = target.bounds;
    const bool hasWindow = target.window != nil;
#ifdef Q_OS_IOS
    if (!target.window.rootViewController) {
        return false;
    }
#endif
    return hasWindow && CGRectGetHeight(bounds) > 0 && CGRectGetWidth(bounds) > 0;
#else
    Q_UNUSED(window);
    return false;
#endif
}

void AppleHudGlass::clear() {
#if RHINE_NATIVE_GLASS
    removePanel(m_state->page);
    removePanel(m_state->player);
    removePanel(m_state->feedback);
    for (auto &panel : m_state->extras) {
        removePanel(panel);
    }
    m_state->extras.clear();
#ifdef Q_OS_IOS
    if (@available(iOS 26.0, *)) {
        removeBottomBar(m_state->bottomBar);
    }
#endif
    m_state->target = nil;
#endif
}

std::optional<double> AppleHudGlass::bottomBarInset() const {
#if RHINE_NATIVE_GLASS && defined(Q_OS_IOS)
    UIView *target = m_state->target;
    if (target && target.traitCollection.userInterfaceIdiom == UIUserInterfaceIdiomPhone) {
        return m_state->bottomBar.inset;
    }
#endif
    return std::nullopt;
}

void AppleHudGlass::update(const HudGlassSurface &page, const HudGlassSurface &player,
                           const HudGlassSurface &feedback, const QVector<HudGlassSurface> &surfaces,
                           const QJsonObject &state, const QRectF &performancePanelBounds,
                           Glyphs &glyphs, Host &host) {
#if RHINE_NATIVE_GLASS
    NativeView *target = m_state->target;
    const double scale = CGRectGetHeight(target.bounds) / 1080.;
    const bool dark = state["dark"].toBool();
    const bool reduced = state["reduced"].toBool();
    // QML 上报窗口逻辑坐标，玻璃的轮廓和输入遮罩使用舞台坐标。
    const QRectF panelArea = scale > 0.
                                 ? QRectF(performancePanelBounds.topLeft() / scale,
                                          performancePanelBounds.size() / scale)
                                 : QRectF{};
    const auto updateSurface = [&](Panel &panel, const HudGlassSurface &surface, bool interactive,
                                   QList<QRectF> regions = {}) {
        if (!panelArea.isEmpty()) {
            const auto placedSurface = surface.bounds.translated(0., surface.offsetY);
            const auto overlap = panelArea.intersected(placedSurface);
            if (!overlap.isEmpty()) {
                regions.append(overlap.translated(-placedSurface.topLeft()));
            }
        }
        updatePanel(panel, surface, dark, reduced, interactive, target, scale, m_state->dpr, glyphs, host,
                    regions);
    };
    updateSurface(m_state->page, page, false,
                  page.bounds.isEmpty() ? QList<QRectF>{} : pageInputRegions(state, page.bounds));
    updateSurface(m_state->player, player, true);
    updateSurface(m_state->feedback, feedback, false);
    size_t count = 0;
    const HudGlassSurface *navigation = nullptr;
    for (const auto &surface : surfaces) {
        if (surface.tabBar.has_value()) {
            navigation = &surface;
            continue;
        }
        if (count == m_state->extras.size()) {
            m_state->extras.emplace_back();
        }
        updateSurface(m_state->extras[count], surface, true);
        ++count;
    }
    for (size_t index = count; index < m_state->extras.size(); ++index) {
        removePanel(m_state->extras[index]);
    }
    m_state->extras.resize(count);
#ifdef Q_OS_IOS
    if (@available(iOS 26.0, *)) {
        if (state["compactLayout"].toBool()) {
            updateBottomBar(m_state->bottomBar, target, m_state->tabDelegate, navigation, dark, scale, host);
        } else if (m_state->bottomBar.controller) {
            removeBottomBar(m_state->bottomBar);
        }
    }
#else
    Q_UNUSED(navigation);
#endif
#else
    Q_UNUSED(page);
    Q_UNUSED(player);
    Q_UNUSED(feedback);
    Q_UNUSED(surfaces);
    Q_UNUSED(state);
    Q_UNUSED(performancePanelBounds);
    Q_UNUSED(glyphs);
    Q_UNUSED(host);
#endif
}
