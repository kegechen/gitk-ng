#include "Theme.h"

#include <QApplication>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QPalette>
#include <QStyleHints>
#include <QWidget>
#include <QWindow>
#include <algorithm>
#include <cstdlib>
#include <initializer_list>
#include <iterator>
#include <thread>
#include <utility>
#include <vector>

#ifdef Q_OS_WIN
#include <windows.h>
#include <dwmapi.h>
#endif

void traceMark(const char* what); // MainWindow.cpp

static Theme g_theme;
// zoom levels in percent, as in Chrome
static constexpr int kZoomLevels[] = {75, 80, 90, 100, 110, 125, 150, 175, 200};
static int g_zoom = 100;

static qreal zoomedPt()
{
    return Theme::kBasePt * g_zoom / 100.0;
}

QColor mix(const QColor& a, const QColor& b, qreal t)
{
    return QColor::fromRgbF(float(a.redF() + (b.redF() - a.redF()) * t),
                            float(a.greenF() + (b.greenF() - a.greenF()) * t),
                            float(a.blueF() + (b.blueF() - a.blueF()) * t), 1.0f);
}

static Theme makeDark()
{
    Theme t;
    t.dark = true;
    t.window = QColor(0x1b, 0x1d, 0x23);
    t.base = QColor(0x15, 0x17, 0x1c);
    t.panel = QColor(0x1f, 0x22, 0x29);
    t.menu = QColor(0x24, 0x27, 0x2f);
    t.text = QColor(0xe1, 0xe4, 0xea);
    t.dim = QColor(0x93, 0x9a, 0xa7);
    t.faint = QColor(0x5f, 0x66, 0x73);
    t.border = QColor(0x2d, 0x31, 0x3a);
    t.accent = QColor(0x4c, 0x8d, 0xff);
    t.accentFg = QColor(0xff, 0xff, 0xff);
    t.accentSoft = mix(t.window, t.accent, 0.22);
    t.selection = mix(t.base, t.accent, 0.30);
    t.selectionInactive = mix(t.base, t.text, 0.12);
    t.hover = mix(t.base, t.text, 0.06);
    t.pressed = mix(t.base, t.text, 0.12);
    t.matchBg = QColor(0x8a, 0x6d, 0x14);
    t.matchBar = QColor(0xf2, 0xc1, 0x4e);
    t.matchCur = QColor(0xb0, 0x5a, 0x0a);
    t.addFg = QColor(0x3f, 0xb9, 0x50);
    t.delFg = QColor(0xf8, 0x51, 0x49);
    t.addBg = mix(t.base, t.addFg, 0.14);
    t.addGutter = mix(t.base, t.addFg, 0.24);
    t.delBg = mix(t.base, t.delFg, 0.13);
    t.delGutter = mix(t.base, t.delFg, 0.23);
    t.hunkBg = mix(t.base, t.accent, 0.11);
    t.hunkFg = QColor(0x8c, 0xb4, 0xff);
    t.fileBg = t.panel;
    t.metaFg = t.dim;
    t.gutterFg = QColor(0x6b, 0x72, 0x80);
    t.linkFg = QColor(0x6c, 0xa6, 0xff);
    t.textSel = mix(t.base, t.accent, 0.42);
    t.tagColor = QColor(0xe3, 0xb3, 0x41);
    t.stashColor = QColor(0xa0, 0x8c, 0xd8);
    t.otherColor = QColor(0x8b, 0x94, 0x9e);
    t.unstagedColor = QColor(0xf0, 0x88, 0x3e);
    t.stagedColor = QColor(0x3f, 0xb9, 0x50);
    t.headColor = t.accent;
    t.scroll = mix(t.base, t.text, 0.18);
    t.scrollHover = mix(t.base, t.text, 0.32);
    const QColor lanes[8] = {QColor(0x4c, 0x8d, 0xff), QColor(0x3f, 0xb9, 0x50), QColor(0xf0, 0x88, 0x3e), QColor(0xa3, 0x71, 0xf7),
                             QColor(0xf7, 0x78, 0xba), QColor(0x39, 0xc5, 0xcf), QColor(0xe3, 0xb3, 0x41), QColor(0xff, 0x7b, 0x72)};
    std::copy(std::begin(lanes), std::end(lanes), t.lanes);
    return t;
}

static Theme makeLight()
{
    Theme t;
    t.dark = false;
    t.window = QColor(0xf5, 0xf6, 0xf8);
    t.base = QColor(0xff, 0xff, 0xff);
    t.panel = QColor(0xf6, 0xf8, 0xfa);
    t.menu = QColor(0xff, 0xff, 0xff);
    t.text = QColor(0x1f, 0x23, 0x28);
    t.dim = QColor(0x65, 0x6d, 0x76);
    t.faint = QColor(0xa0, 0xa7, 0xb0);
    t.border = QColor(0xdf, 0xe3, 0xe8);
    t.accent = QColor(0x09, 0x69, 0xda);
    t.accentFg = QColor(0xff, 0xff, 0xff);
    t.accentSoft = mix(t.window, t.accent, 0.12);
    t.selection = mix(t.base, t.accent, 0.15);
    t.selectionInactive = mix(t.base, t.text, 0.08);
    t.hover = mix(t.base, t.text, 0.04);
    t.pressed = mix(t.base, t.text, 0.09);
    t.matchBg = QColor(0xff, 0xe5, 0x8f);
    t.matchBar = QColor(0xd4, 0xa0, 0x17);
    t.matchCur = QColor(0xff, 0x9e, 0x3d);
    t.addFg = QColor(0x1a, 0x7f, 0x37);
    t.delFg = QColor(0xcf, 0x22, 0x2e);
    t.addBg = QColor(0xe6, 0xff, 0xec);
    t.addGutter = QColor(0xcc, 0xff, 0xd8);
    t.delBg = QColor(0xff, 0xeb, 0xe9);
    t.delGutter = QColor(0xff, 0xd7, 0xd5);
    t.hunkBg = QColor(0xdd, 0xf4, 0xff);
    t.hunkFg = QColor(0x05, 0x50, 0xae);
    t.fileBg = t.panel;
    t.metaFg = t.dim;
    t.gutterFg = QColor(0x8c, 0x95, 0x9f);
    t.linkFg = QColor(0x09, 0x69, 0xda);
    t.textSel = QColor(0xb6, 0xd6, 0xff);
    t.tagColor = QColor(0x9a, 0x67, 0x00);
    t.stashColor = QColor(0x82, 0x50, 0xdf);
    t.otherColor = QColor(0x6e, 0x77, 0x81);
    t.unstagedColor = QColor(0xbc, 0x4c, 0x00);
    t.stagedColor = QColor(0x1a, 0x7f, 0x37);
    t.headColor = t.accent;
    t.scroll = mix(t.base, t.text, 0.20);
    t.scrollHover = mix(t.base, t.text, 0.36);
    const QColor lanes[8] = {QColor(0x09, 0x69, 0xda), QColor(0x1a, 0x7f, 0x37), QColor(0xbc, 0x4c, 0x00), QColor(0x82, 0x50, 0xdf),
                             QColor(0xbf, 0x39, 0x89), QColor(0x1b, 0x7c, 0x83), QColor(0x9a, 0x67, 0x00), QColor(0xcf, 0x22, 0x2e)};
    std::copy(std::begin(lanes), std::end(lanes), t.lanes);
    return t;
}

QColor Theme::statusColor(QChar status) const
{
    switch (status.unicode()) {
    case 'A': return addFg;
    case 'D': return delFg;
    case 'R': return lanes[3];
    case 'C': return lanes[5];
    case 'T': return lanes[6];
    default: return dark ? QColor(0xd2, 0x99, 0x22) : QColor(0x9a, 0x67, 0x00);
    }
}

const Theme& Theme::current()
{
    return g_theme;
}

static QString cssColor(const QColor& c)
{
    if (c.alpha() == 255)
        return c.name();
    return QStringLiteral("rgba(%1,%2,%3,%4)").arg(c.red()).arg(c.green()).arg(c.blue()).arg(c.alpha());
}

static QString styleSheet(const Theme& t)
{
    QString s = QStringLiteral(R"CSS(
QMainWindow, QDialog, QMessageBox, QInputDialog { background: @window; }
QWidget { color: @text; }
QWidget#topBar { background: @window; border-bottom: 1px solid @border; }
QWidget#paneBar { background: @panel; border-bottom: 1px solid @border; }
QLabel#dimLabel { color: @dim; }
QFrame#branchPopup, QFrame#pickerPopup { background: @menu; border: 1px solid @border; }
QFrame#branchPopup QListView, QFrame#pickerPopup QListView { background: @menu; }
QFrame#popupSep { background: @border; border: none; }
QFrame#popupPrompt { background: @panel; border: 1px solid @border; border-radius: 6px; }
QFrame#popupPrompt[danger="true"] { background: @dangerBg; border-color: @dangerLine; }
QToolButton#promptAction { background: @accent; color: @accentFg; padding: 3px 12px; }
QToolButton#promptAction[danger="true"] { background: @danger; color: #ffffff; }
QToolButton#promptClose { padding: 3px 8px; }
QToolButton#statusLink { color: @accent; padding: 0px 6px; }
QToolButton#zoomReset { border: 1px solid @border; padding: 3px 12px; }
QToolButton#zoomReset:disabled { border-color: @hover; }
QFrame#previewBar { background: @previewBg; border-bottom: 1px solid @previewLine; }
QLabel#previewIcon { color: @accent; }
QToolButton { background: transparent; border: none; border-radius: 6px; padding: 4px 7px; color: @text; }
QToolButton:hover { background: @hover; }
QToolButton:pressed { background: @pressed; }
QToolButton:checked { background: @accentSoft; color: @accent; }
QToolButton:disabled { color: @faint; }
QToolButton::menu-indicator { image: none; width: 0px; }
QToolButton[dropdown="true"] { padding-right: 22px; }
QToolButton#branchChip { color: @accent; background: @accentSoft; border-radius: 10px; padding: 1px 22px 1px 10px; }
QToolButton#branchChip:hover { border: 1px solid @accent; padding: 0px 21px 0px 9px; }
QToolButton#filterChip { color: @accent; background: @accentSoft; border-radius: 9px; padding: 1px 9px; }
QToolButton#previewSwitch { background: @accent; color: @accentFg; padding: 3px 12px; }
QToolButton#previewSwitch:hover { background: @accentHover; }
QLineEdit { background: @base; border: 1px solid @border; border-radius: 6px; padding: 4px 8px; selection-background-color: @accent; selection-color: @accentFg; }
QLineEdit:focus { border: 1px solid @accent; }
QPlainTextEdit, QTextEdit { background: @base; border: 1px solid @border; border-radius: 6px; selection-background-color: @accent; selection-color: @accentFg; }
QComboBox { background: @base; border: 1px solid @border; border-radius: 6px; padding: 3px 8px; combobox-popup: 0; }
QComboBox:hover { border-color: @faint; }
QComboBox:focus { border-color: @accent; }
QComboBox::drop-down { border: none; width: 22px; }
QComboBox::down-arrow { image: url(:/gitk-ng/chevron-down.png); width: 10px; height: 10px; }
QComboBox QAbstractItemView { background: @menu; border: 1px solid @border; selection-background-color: @hover; selection-color: @text; outline: 0; padding: 4px; }
QTableView, QListView { background: @base; border: none; outline: 0; }
QHeaderView { background: @base; border: none; }
QHeaderView::section { background: @base; color: @dim; border: none; border-bottom: 1px solid @border; padding: 5px 8px; }
QHeaderView::section:hover { color: @text; }
QSplitter::handle { background: @border; }
QSplitter::handle:horizontal { width: 1px; }
QSplitter::handle:vertical { height: 1px; }
QScrollBar:vertical { background: transparent; width: 12px; margin: 0; }
QScrollBar:horizontal { background: transparent; height: 12px; margin: 0; }
QScrollBar::handle:vertical { background: @scroll; min-height: 32px; border-radius: 3px; margin: 2px 3px; }
QScrollBar::handle:horizontal { background: @scroll; min-width: 32px; border-radius: 3px; margin: 3px 2px; }
QScrollBar::handle:hover { background: @scrollHover; }
QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; border: none; background: none; }
QScrollBar::add-page, QScrollBar::sub-page { background: none; }
QMenu { background: @menu; border: 1px solid @border; padding: 4px; }
QMenu::item { padding: 5px 28px 5px 24px; border-radius: 4px; color: @text; background: transparent; }
QMenu::item:selected { background: @hover; }
QMenu::item:disabled { color: @faint; }
QMenu::separator { height: 1px; background: @border; margin: 4px 6px; }
QMenu::indicator { width: 14px; height: 14px; left: 5px; }
QStatusBar { background: @window; color: @dim; border-top: 1px solid @border; }
QStatusBar QLabel { color: @dim; padding: 0 6px; }
QStatusBar::item { border: none; }
QToolTip { background: @menu; color: @text; border: 1px solid @border; padding: 4px 6px; }
QPushButton { background: @panel; border: 1px solid @border; border-radius: 6px; padding: 5px 16px; min-width: 64px; }
QPushButton:hover { background: @hover; }
QPushButton:pressed { background: @pressed; }
QPushButton:default { background: @accent; color: @accentFg; border-color: @accent; }
QCheckBox { spacing: 6px; }
)CSS");
    std::vector<std::pair<QString, QColor>> vars = {
        {QStringLiteral("@window"), t.window},       {QStringLiteral("@base"), t.base},
        {QStringLiteral("@panel"), t.panel},         {QStringLiteral("@menu"), t.menu},
        {QStringLiteral("@text"), t.text},           {QStringLiteral("@dim"), t.dim},
        {QStringLiteral("@faint"), t.faint},         {QStringLiteral("@border"), t.border},
        {QStringLiteral("@accentSoft"), t.accentSoft}, {QStringLiteral("@accentFg"), t.accentFg},
        {QStringLiteral("@accent"), t.accent},       {QStringLiteral("@hover"), t.hover},
        {QStringLiteral("@pressed"), t.pressed},     {QStringLiteral("@scrollHover"), t.scrollHover},
        {QStringLiteral("@scroll"), t.scroll},       {QStringLiteral("@danger"), t.delFg},
        {QStringLiteral("@dangerBg"), mix(t.menu, t.delFg, 0.10)},
        {QStringLiteral("@dangerLine"), mix(t.menu, t.delFg, 0.40)},
        {QStringLiteral("@previewBg"), mix(t.window, t.accent, 0.09)},
        {QStringLiteral("@previewLine"), mix(t.window, t.accent, 0.30)},
        {QStringLiteral("@accentHover"), mix(t.accent, t.text, 0.15)},
    };
    // longest tokens first so "@accentSoft" is not clobbered by "@accent"
    std::sort(vars.begin(), vars.end(), [](const auto& a, const auto& b) { return a.first.size() > b.first.size(); });
    for (const auto& v : vars)
        s.replace(v.first, cssColor(v.second));
    return s;
}

bool Theme::systemPrefersDark()
{
    return QGuiApplication::styleHints()->colorScheme() == Qt::ColorScheme::Dark;
}

void Theme::apply(bool dark)
{
    g_theme = dark ? makeDark() : makeLight();
    const Theme& t = g_theme;
    QPalette p;
    for (auto group : {QPalette::Active, QPalette::Inactive}) {
        p.setColor(group, QPalette::Window, t.window);
        p.setColor(group, QPalette::WindowText, t.text);
        p.setColor(group, QPalette::Base, t.base);
        p.setColor(group, QPalette::AlternateBase, t.panel);
        p.setColor(group, QPalette::Text, t.text);
        p.setColor(group, QPalette::Button, t.panel);
        p.setColor(group, QPalette::ButtonText, t.text);
        p.setColor(group, QPalette::BrightText, t.accentFg);
        p.setColor(group, QPalette::Highlight, t.accent);
        p.setColor(group, QPalette::HighlightedText, t.accentFg);
        p.setColor(group, QPalette::ToolTipBase, t.menu);
        p.setColor(group, QPalette::ToolTipText, t.text);
        p.setColor(group, QPalette::PlaceholderText, t.faint);
        p.setColor(group, QPalette::Link, t.linkFg);
        p.setColor(group, QPalette::Light, mix(t.panel, t.text, 0.10));
        p.setColor(group, QPalette::Midlight, mix(t.panel, t.text, 0.06));
        p.setColor(group, QPalette::Mid, t.border);
        p.setColor(group, QPalette::Dark, mix(t.window, Qt::black, 0.3));
        p.setColor(group, QPalette::Shadow, mix(t.window, Qt::black, 0.5));
    }
    p.setColor(QPalette::Disabled, QPalette::WindowText, t.faint);
    p.setColor(QPalette::Disabled, QPalette::Text, t.faint);
    p.setColor(QPalette::Disabled, QPalette::ButtonText, t.faint);
    p.setColor(QPalette::Disabled, QPalette::Base, t.window);
    p.setColor(QPalette::Disabled, QPalette::Window, t.window);
    p.setColor(QPalette::Disabled, QPalette::Button, t.panel);
    QApplication::setPalette(p);
    qApp->setStyleSheet(styleSheet(t));
    for (QWidget* w : QApplication::topLevelWidgets())
        if (w->isWindow() && w->testAttribute(Qt::WA_WState_Created))
            applyWindowFrame(w);
}

void Theme::applyWindowFrame(QWidget* w)
{
#ifdef Q_OS_WIN
    // offscreen / minimal platforms (tests): winId() is not an HWND
    if (!w || QGuiApplication::platformName() != QLatin1String("windows"))
        return;
    const Qt::WindowFlags flags = w->windowFlags();
    const Qt::WindowType wt = w->windowType();
    if ((flags & Qt::FramelessWindowHint) || wt == Qt::Popup || wt == Qt::ToolTip)
        return;
    const HWND hwnd = reinterpret_cast<HWND>(w->winId());
    const BOOL dark = g_theme.dark ? TRUE : FALSE;
    if (FAILED(DwmSetWindowAttribute(hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof dark)))
        DwmSetWindowAttribute(hwnd, 19 /*Win10 1809-1909*/, &dark, sizeof dark);
    const QColor c = g_theme.window;
    const COLORREF caption = RGB(c.red(), c.green(), c.blue());
    DwmSetWindowAttribute(hwnd, 35 /*DWMWA_CAPTION_COLOR*/, &caption, sizeof caption);
    const QColor b = g_theme.border;
    const COLORREF border = RGB(b.red(), b.green(), b.blue());
    DwmSetWindowAttribute(hwnd, 34 /*DWMWA_BORDER_COLOR*/, &border, sizeof border);
#else
    Q_UNUSED(w);
#endif
}

#ifdef Q_OS_WIN
static int CALLBACK fontFoundProc(const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM lp)
{
    *reinterpret_cast<bool*>(lp) = true;
    return 0;
}
#endif

// Asks GDI first (fast, avoids populating QFontDatabase on startup for default families);
// falls back to QFontDatabase only for user-selected / long (>= LF_FACESIZE) family names.
static bool installed(const QString& family, bool allowFontDbFallback = false)
{
    if (family.isEmpty())
        return false;
#ifdef Q_OS_WIN
    if (family.size() < LF_FACESIZE) {
        if (HDC dc = GetDC(nullptr)) {
            LOGFONTW lf{};
            lf.lfCharSet = DEFAULT_CHARSET;
            family.toWCharArray(lf.lfFaceName);
            bool found = false;
            EnumFontFamiliesExW(dc, &lf, fontFoundProc, reinterpret_cast<LPARAM>(&found), 0);
            ReleaseDC(nullptr, dc);
            if (found)
                return true;
            if (!allowFontDbFallback)
                return false;
        }
    }
    return QGuiApplication::instance() && QFontDatabase::hasFamily(family);
#else
    Q_UNUSED(allowFontDbFallback);
    return !QGuiApplication::instance() || QFontDatabase::hasFamily(family);
#endif
}

// First installed family of the candidates.
static QString pickFamily(std::initializer_list<const char*> candidates)
{
    for (const char* name : candidates)
        if (installed(QString::fromLatin1(name), false))
            return QString::fromLatin1(name);
    return QString::fromLatin1(*candidates.begin());
}

// Chosen in the font settings; empty: the default.
static QString g_uiChoice, g_monoChoice;

QString Theme::defaultUiFamily()
{
    // Microsoft YaHei UI carries Segoe-UI-style Latin plus CJK and the symbols the UI uses,
    // so no UI string needs a fallback face.
    static const QString f = pickFamily({"Microsoft YaHei UI", "Segoe UI"});
    return f;
}

QString Theme::defaultMonoFamily()
{
    static const QString f = pickFamily({"Cascadia Mono", "Consolas"});
    return f;
}

void Theme::setFontChoice(const QString& ui, const QString& mono)
{
    // one that is not installed (settings from another machine) means the default
    g_uiChoice = installed(ui, true) ? ui : QString();
    g_monoChoice = installed(mono, true) ? mono : QString();
}

QString Theme::uiChoice()
{
    return g_uiChoice;
}

QString Theme::monoChoice()
{
    return g_monoChoice;
}

static QString uiFamily()
{
    return g_uiChoice.isEmpty() ? Theme::defaultUiFamily() : g_uiChoice;
}

QFont Theme::uiFont()
{
    QFont f(uiFamily());
    f.setPointSizeF(zoomedPt());
    f.setHintingPreference(QFont::PreferNoHinting);
    return f;
}

QFont Theme::monoFont()
{
    QFont f(g_monoChoice.isEmpty() ? defaultMonoFamily() : g_monoChoice);
    f.setStyleHint(QFont::Monospace);
    f.setFixedPitch(true);
    f.setPointSizeF(zoomedPt());
    return f;
}

QFont Theme::monoAltFont()
{
    QFont f(uiFamily());
    f.setPointSizeF(zoomedPt());
    return f;
}

QFont Theme::iconFont(qreal pt)
{
    static const QString family = pickFamily({"Segoe Fluent Icons", "Segoe MDL2 Assets"});
    QFont f(family);
    f.setPointSizeF(pt);
    return f;
}

struct FontWarmUpGuard {
    std::thread t;
    ~FontWarmUpGuard()
    {
        if (t.joinable())
            t.join();
    }
};
static FontWarmUpGuard g_fontWarmUp;

void Theme::warmUpFontFallbacks()
{
    if (g_fontWarmUp.t.joinable())
        return;
    traceMark("font_warmup_begin");
    g_fontWarmUp.t = std::thread([] {
        const QStringList all = QFontDatabase::families(); // the expensive full population
        for (const QString& f : all)
            QFontDatabase::writingSystems(f); // one short lock per family
        traceMark("font_warmup_done");
    });
}

void Theme::waitFontWarmUp()
{
    if (g_fontWarmUp.t.joinable())
        g_fontWarmUp.t.join();
}

int Theme::zoom()
{
    return g_zoom;
}

void Theme::setZoom(int percent)
{
    int best = 100;
    for (int l : kZoomLevels)
        if (std::abs(l - percent) < std::abs(best - percent))
            best = l;
    g_zoom = best;
}

int Theme::zoomStep(int percent, int dir)
{
    if (dir > 0) {
        for (int l : kZoomLevels)
            if (l > percent)
                return l;
        return maxZoom();
    }
    for (auto it = std::rbegin(kZoomLevels); it != std::rend(kZoomLevels); ++it)
        if (*it < percent)
            return *it;
    return minZoom();
}

int Theme::minZoom()
{
    return kZoomLevels[0];
}

int Theme::maxZoom()
{
    return std::end(kZoomLevels)[-1];
}
