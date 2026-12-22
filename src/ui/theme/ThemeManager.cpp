#include "ThemeManager.h"

#include "../TouchMode.h"

#include <QApplication>
#include <QFontDatabase>
#include <QPainter>
#include <QProxyStyle>
#include <QStyle>
#include <QStyleOption>
#include <QStyleFactory>
#include <QStyleHints>

static void initThemeResources() { Q_INIT_RESOURCE(theme); }

namespace bld::ui::theme {

namespace {

// Fusion draws the box of a checkbox or radio button in colors made from
// Window and Base, which are both the panel color here: in the light theme
// an unticked box didn't show at all, and a ticked one was a bare tick.
// This outlines both in the muted text color (at least 3:1 on the panel,
// as WCAG asks of a control's edge).
class IndicatorStyle : public QProxyStyle {
public:
    using QProxyStyle::QProxyStyle;
    void drawPrimitive(PrimitiveElement pe, const QStyleOption* opt, QPainter* p,
                       const QWidget* w) const override {
        QProxyStyle::drawPrimitive(pe, opt, p, w);
        if (pe != PE_IndicatorCheckBox && pe != PE_IndicatorRadioButton) return;
        const bool enabled = opt->state.testFlag(State_Enabled);
        const QColor edge = opt->palette.color(enabled ? QPalette::Active : QPalette::Disabled,
                                               enabled ? QPalette::PlaceholderText : QPalette::Mid);
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setBrush(Qt::NoBrush);
        p->setPen(QPen(edge, 1.2));
        const QRectF r = QRectF(opt->rect).adjusted(0.6, 0.6, -0.6, -0.6);
        if (pe == PE_IndicatorRadioButton) p->drawEllipse(r);
        else p->drawRoundedRect(r, 2.5, 2.5);
        p->restore();
    }
};

}  // namespace

bool loadFonts() {
    static const bool ok = [] {
        initThemeResources();
        for (const char* f : { "Figtree-Regular", "Figtree-Medium", "Figtree-SemiBold", "Figtree-Bold",
                               "BricolageGrotesque-Medium", "BricolageGrotesque-Bold" })
            QFontDatabase::addApplicationFont(QStringLiteral(":/bld/fonts/%1.ttf").arg(QLatin1String(f)));
        return QFontDatabase::hasFamily(QLatin1String(kBodyFamily))
               && QFontDatabase::hasFamily(QLatin1String(kHeadingFamily));
    }();
    return ok;
}

Mode resolveMode(ThemeChoice choice, Qt::ColorScheme system) {
    switch (choice) {
    case ThemeChoice::Light: return Mode::Light;
    case ThemeChoice::Dark: return Mode::Dark;
    case ThemeChoice::System: break;
    }
    return system == Qt::ColorScheme::Dark ? Mode::Dark : Mode::Light;
}

QPalette buildPalette(Mode mode, const Accent& accent) {
    const Neutrals& n = neutrals(mode);
    QPalette p;
    const auto all = [&p](QPalette::ColorRole role, const QColor& c) { p.setColor(role, c); };
    all(QPalette::Window, n.panel);
    all(QPalette::WindowText, n.ink);
    all(QPalette::Base, n.panel);
    all(QPalette::AlternateBase, n.soft);
    all(QPalette::Text, n.ink);
    all(QPalette::Button, n.panel);
    all(QPalette::ButtonText, n.ink);
    all(QPalette::BrightText, n.danger);
    all(QPalette::Light, n.panel);
    all(QPalette::Midlight, n.line);
    all(QPalette::Mid, n.border);
    all(QPalette::Dark, n.border);
    all(QPalette::Shadow, mode == Mode::Dark ? QColor(0, 0, 0) : n.border);
    all(QPalette::Highlight, accent.main);
    all(QPalette::HighlightedText, accent.onMain);
    all(QPalette::Accent, accent.main);
    all(QPalette::Link, accent.text(mode));
    all(QPalette::LinkVisited, accent.text(mode));
    all(QPalette::PlaceholderText, n.muted);
    all(QPalette::ToolTipBase, n.tourBg);
    all(QPalette::ToolTipText, n.tourInk);
    for (QPalette::ColorRole r : { QPalette::WindowText, QPalette::Text, QPalette::ButtonText })
        p.setColor(QPalette::Disabled, r, n.muted);
    p.setColor(QPalette::Disabled, QPalette::Base, n.soft);
    p.setColor(QPalette::Disabled, QPalette::Button, n.soft);
    p.setColor(QPalette::Disabled, QPalette::Highlight, n.border);
    return p;
}

QString buildStyleSheet(Mode mode, const Accent& a, bool touch, const ChromeTheme* chrome) {
    const Neutrals& n = neutrals(mode);
    QString css = QStringLiteral(R"(
QMainWindow::separator { background: @line; width: 1px; height: 1px; }
QToolBar[mainToolbar="true"] { background: @panel; border: none; border-bottom: 1px solid @line; padding: 4px 10px; spacing: 2px; }
QToolBar[mainToolbar="true"]::separator { background: @line; width: 1px; margin: 8px 6px; }
QToolBar[mainToolbar="true"] QToolButton { border: none; border-radius: @rcpx; padding: 4px 6px; color: @muted; font-weight: 600; }
QToolBar[mainToolbar="true"] QToolButton:hover { background: @soft; color: @ink; }
QToolBar[mainToolbar="true"] QToolButton:checked { background: @asoft; color: @atext; }
QToolBar[mainToolbar="true"] QToolButton:disabled { color: @border; }
QToolBar[mainToolbar="true"] QToolButton[popupMode="1"] { padding-right: 18px; }
QToolBar[mainToolbar="true"] QToolButton::menu-button { border: none; width: 14px; }
QFrame#TaskTabs { background: @soft; border-radius: @rcpx; padding: 3px; }
QFrame#TaskTabs QToolButton { border: none; border-radius: 8px; padding: 6px 14px; color: @muted; font-weight: 600; background: transparent; }
QFrame#TaskTabs QToolButton:hover { color: @ink; }
QFrame#TaskTabs QToolButton:checked { background: @panel; color: @ink; font-weight: 700; }
QToolButton#HelpButton { border: 1px solid @border; border-radius: @rcpx; background: @panel; color: @ink; font-weight: 800; min-width: 30px; min-height: 30px; }
QToolButton#HelpButton:hover { background: @soft; }
QWidget#PanelHeader { background: @panel; border-bottom: 1px solid @line; }
QLabel#PanelTitle { color: @ink; }
QToolButton#PanelClose { border: none; border-radius: 6px; color: @muted; padding: 0 4px; }
QToolButton#PanelClose:hover { background: @soft; color: @ink; }
QToolButton#PanelMenu { border: none; border-radius: 6px; color: @muted; padding: 0 4px; }
QToolButton#PanelMenu:hover { background: @soft; color: @ink; }
QToolButton#PanelMenu::menu-indicator { image: none; width: 0; }
QDockWidget { color: @ink; }
QFrame[viewCard="true"] { background: @panel; border: 1px solid @line; border-radius: @rcpx; }
QFrame[viewCard="true"][active="true"] { background: @soft; border-color: @amain; }
QFrame[libraryRow="true"] { background: @panel; border: 1px solid @line; border-radius: @rcpx; }
QFrame[libraryRow="true"]:hover { background: @soft; }
QLabel[libraryPicture="true"] { background: @soft; border: 1px solid @line; border-radius: 8px; }
QLabel[rowTitle="true"] { color: @ink; font-weight: 700; }
QLabel[groupHeader="true"] { color: @muted; font-weight: 700; padding: 6px 2px 0 2px; }
QLabel[muted="true"] { color: @muted; }
QLabel[danger="true"] { color: @danger; }
QLabel[tone="bad"] { color: @danger; font-weight: 600; }
QLabel[tone="warn"] { color: @warn; font-weight: 600; }
QLabel[tone="good"] { color: @ok; font-weight: 600; }
QLabel[pill="true"] { background: @asoft; color: @atext; border-radius: 10px; padding: 2px 8px; font-weight: 700; }
QWidget#libraryStatus { background: @soft; border-radius: @rcpx; }
QToolButton[rowMore="true"] { border: 1px solid @border; border-radius: @rcpx; background: @panel; color: @ink; padding: 4px 8px; font-weight: 800; }
QToolButton[rowMore="true"]:hover { background: @soft; }
QToolButton[rowMore="true"]::menu-indicator { image: none; width: 0px; }
QFrame#ViewOptions { background: transparent; border: none; border-top: 1px solid @line; }
QToolButton[viewRowTool="true"] { background: transparent; border: none; border-radius: @rcpx; color: @muted; font-weight: 600; padding: 2px 6px; }
QToolButton[viewRowTool="true"]:hover { background: @soft; color: @ink; }
QToolButton[viewRowTool="true"]:checked { color: @ink; }
QFrame#Segmented { background: @soft; border-radius: @rcpx; }
QFrame#Segmented QPushButton { background: transparent; border: none; color: @muted; padding: 5px 10px; }
QFrame#Segmented QPushButton:checked { background: @panel; color: @ink; font-weight: 700; border: 1px solid @line; }
QFrame#ViewIndicator { background: @panel; border: 1px solid @line; border-radius: 16px; }
QFrame#ViewIndicator QPushButton { background: transparent; border: none; color: @atext; font-weight: 600; padding: 4px 10px; }
QFrame#ViewIndicator QPushButton:hover { background: @soft; }
QFrame#LoadingCard { background: @panel; border: 1px solid @line; border-radius: @rcardpx; }
QFrame#LoadingCard QLabel#LoadingTitle { color: @ink; }
QFrame#LoadingCard[failed="true"] QLabel#LoadingTitle { color: @danger; font-weight: 700; }
QFrame#LoadingCard QLabel#LoadingCount, QFrame#LoadingCard QLabel#LoadingDetail { color: @muted; }
QFrame#LoadingCard QProgressBar { background: @soft; border: none; border-radius: 4px; }
QFrame#LoadingCard QProgressBar::chunk { background: @amain; border-radius: 4px; }
QFrame#LoadingCard QToolButton#LoadingHide { border: none; border-radius: @rcpx; color: @muted; padding: 4px 8px; }
QFrame#LoadingCard QToolButton#LoadingHide:hover { background: @soft; color: @ink; }
QFrame#NoticeCard { background: @panel; border: 1px solid @line; border-radius: @rcardpx; }
QFrame#NoticeCard[important="true"] { border: 2px solid @danger; }
QFrame#NoticeCard QLabel#NoticeTitle { color: @ink; font-weight: 700; }
QFrame#NoticeCard[important="true"] QLabel#NoticeTitle { color: @danger; }
QFrame#NoticeCard QLabel#NoticeText { color: @ink; }
QFrame#NoticeCard QScrollArea#NoticeDetails, QFrame#NoticeCard QScrollArea#NoticeDetails > QWidget > QWidget { background: @soft; border-radius: @rcpx; }
QFrame#NoticeCard QScrollArea#NoticeDetails QLabel { color: @ink; padding: 8px; }
QFrame#NoticeCard QToolButton#NoticeClose { border: none; border-radius: @rcpx; color: @muted; padding: 4px 8px; }
QFrame#NoticeCard QToolButton#NoticeClose:hover { background: @soft; color: @ink; }
QPushButton { background: @panel; color: @ink; border: 1px solid @border; border-radius: @rcpx; padding: 6px 14px; min-height: 20px; }
QPushButton:hover { background: @soft; }
QPushButton:pressed { background: @line; }
QPushButton:default, QPushButton[accent="true"] { background: @amain; color: @aon; border-color: @amain; font-weight: 700; }
QPushButton[danger="true"] { background: @danger; color: @panel; border-color: @danger; font-weight: 700; }
QPushButton:disabled { color: @muted; background: @soft; border-color: @line; }
QTabWidget::pane { border: 1px solid @line; border-radius: @rcpx; top: -1px; }
QTabBar::tab { background: transparent; color: @muted; padding: 6px 14px; margin-right: 2px; border-top-left-radius: 8px; border-top-right-radius: 8px; font-weight: 600; }
QTabBar::tab:selected { background: @panel; color: @ink; border: 1px solid @line; border-bottom-color: @panel; }
QTabBar::tab:hover:!selected { color: @ink; background: @soft; }
QStatusBar { background: @panel; color: @muted; border-top: 1px solid @line; }
QStatusBar::item { border: none; }
QStatusBar QLabel { color: @muted; padding: 0 8px; }
QStatusBar QLabel#ZoomLabel { color: @ink; font-weight: 700; }
QToolTip { background: @tourBg; color: @tourInk; border: none; border-radius: 8px; padding: 6px 8px; }
QMenu { background: @panel; color: @ink; border: 1px solid @line; border-radius: 8px; padding: 4px; }
QMenu::item { padding: 6px 24px 6px 12px; border-radius: 6px; }
QMenu::item:selected { background: @soft; color: @ink; }
QMenu::item:disabled { color: @muted; }
QMenu::separator { height: 1px; background: @line; margin: 4px 8px; }
QMenuBar { background: @panel; color: @ink; border-bottom: 1px solid @line; }
QMenuBar::item { padding: 6px 10px; background: transparent; border-radius: 6px; }
QMenuBar::item:selected { background: @soft; }
)");
    // Touch mode: dividers a finger can grab (at least 24 px), taller
    // buttons and fields.
    if (touch)
        css += QStringLiteral(R"(
QMainWindow::separator { background: @panel; width: 24px; height: 24px; }
QSplitter::handle:horizontal { width: 24px; }
QSplitter::handle:vertical { height: 24px; }
QPushButton { min-height: 44px; }
QComboBox, QLineEdit, QSpinBox, QDoubleSpinBox { min-height: 40px; }
QAbstractButton#HelpIcon { min-width: 44px; min-height: 44px; }
QStatusBar QToolButton { min-height: 44px; }
QCheckBox, QRadioButton { min-height: 44px; }
QListWidget#sheetList::item { min-height: 44px; }
QListWidget#settingsSections::item { min-height: 44px; }
QToolBar[mainToolbar="true"] QToolButton { min-height: 44px; min-width: 44px; }
QToolButton#qt_toolbar_ext_button { min-width: 44px; min-height: 44px; }
)");
    // The whole app: the bars and panel tops take the color, and the window
    // behind the panels a fainter tint of it (ColorTheme.h keeps the text
    // on them readable).
    if (chrome) {
        css += QStringLiteral(R"(
QMainWindow { background: @cbg; }
QMainWindow::separator { background: @cline; }
QToolBar[mainToolbar="true"] { background: @chrome; border-bottom: 1px solid @cline; }
QWidget#PanelHeader { background: @chrome; border-bottom: 1px solid @cline; }
QMenuBar { background: @chrome; border-bottom: 1px solid @cline; }
QStatusBar { background: @chrome; border-top: 1px solid @cline; }
)");
        css.replace(QLatin1String("@chrome"), chrome->chrome.name());
        css.replace(QLatin1String("@cline"), chrome->chromeLine.name());
        css.replace(QLatin1String("@cbg"), chrome->bg.name());
    }
    const QList<std::pair<const char*, QColor>> vars{
        { "@panel", n.panel }, { "@line", n.line }, { "@border", n.border }, { "@ink", n.ink },
        { "@muted", n.muted }, { "@soft", n.soft }, { "@tourBg", n.tourBg }, { "@tourInk", n.tourInk },
        { "@danger", n.danger }, { "@ok", n.ok }, { "@warn", accent(QStringLiteral("sunny")).text(mode) }, { "@asoft", a.soft(mode) }, { "@atext", a.text(mode) }, { "@amain", a.main }, { "@aon", a.onMain },
    };
    for (const auto& [name, color] : vars) css.replace(QLatin1String(name), color.name());
    css.replace(QLatin1String("@rcpx"), QStringLiteral("%1px").arg(Radius::control));
    css.replace(QLatin1String("@rcardpx"), QStringLiteral("%1px").arg(Radius::card));
    return css;
}

ThemeManager::ThemeManager(PrefsStore& store, QObject* parent) : QObject(parent), store_(store) {
    system_ = QGuiApplication::styleHints()->colorScheme();
    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this,
            &ThemeManager::onColorSchemeChanged);
    connect(&store_, &PrefsStore::changed, this, [this] { apply(); });
    connect(&TouchMode::instance(), &TouchMode::changed, this, [this] { apply(); });
    loadFonts();
    baseFont_ = QApplication::font();
    if (QFontDatabase::hasFamily(QLatin1String(kBodyFamily))) baseFont_.setFamily(QLatin1String(kBodyFamily));
}

void ThemeManager::onColorSchemeChanged(Qt::ColorScheme scheme) {
    system_ = scheme;
    if (store_.prefs().theme == ThemeChoice::System) apply();
}

void ThemeManager::apply() {
    const AppPrefs& p = store_.prefs();
    mode_ = resolveMode(p.theme, system_);
    const Accent a = effectiveAccent(p, mode_);
    const ChromeTheme chrome = chromeTheme(a.main, mode_);
    // Once: setting a style again re-polishes every widget.
    // (QApplication owns the style it is given; the analyzer can't see that.)
    // NOLINTBEGIN(clang-analyzer-cplusplus.NewDeleteLeaks)
    static bool fusion = false;
    if (!fusion) {
        QApplication::setStyle(new IndicatorStyle(QStyleFactory::create(QStringLiteral("Fusion"))));
        fusion = true;
    }
    // NOLINTEND(clang-analyzer-cplusplus.NewDeleteLeaks)
    QFont f = baseFont_;
    if (p.largeText) {
        if (f.pointSizeF() > 0) f.setPointSizeF(f.pointSizeF() * kLargeTextScale);
        else f.setPixelSize(qRound(f.pixelSize() * kLargeTextScale));
    }
    QApplication::setFont(f);
    QApplication::setPalette(buildPalette(mode_, a));
    qApp->setStyleSheet(buildStyleSheet(mode_, a, TouchMode::instance().active(),
                                        p.colorStyle == QLatin1String("full") ? &chrome : nullptr));
    emit applied();
}

}  // namespace bld::ui::theme
