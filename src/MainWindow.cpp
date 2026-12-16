#include "MainWindow.h"

#include "BlobLoader.h"
#include "CommitView.h"
#include "DiffView.h"
#include "FileList.h"
#include "FontDialog.h"
#include "Git.h"
#include "ImageDiff.h"
#include "LogLoader.h"
#include "PickerPopup.h"
#include "Theme.h"
#include "ZoomBubble.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QCollator>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QImageReader>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QMutex>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpression>
#include <QScreen>
#include <QScrollBar>
#include <QSettings>
#include <QShortcut>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QStyleHints>
#include <QTextStream>
#include <QTranslator>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#ifdef Q_OS_WIN
// Watches top-level git directories with FindFirstChangeNotificationW so we never hold handles on
// transient nested ref directories like `.git/refs/heads/feature` (which causes QFileSystemWatcher
// to emit QCRITICAL "Access denied" when git removes empty directories on branch delete) and also
// automatically notices newly created subdirectories under `refs/`.
class WinDirWatcher {
public:
    WinDirWatcher(const QString& gitDir, const QString& commonDir, std::function<void()> onChange)
        : m_onChange(std::move(onChange))
    {
        m_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!m_stop)
            return;
        auto add = [&](const QString& path, bool subtree) {
            if (path.isEmpty() || !QFileInfo(path).isDir())
                return;
            const QString native = QDir::toNativeSeparators(QDir::cleanPath(path));
            const DWORD flags = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE;
            HANDLE h = FindFirstChangeNotificationW(reinterpret_cast<LPCWSTR>(native.utf16()), subtree ? TRUE : FALSE, flags);
            if (h && h != INVALID_HANDLE_VALUE)
                m_handles.push_back(h);
        };
        add(gitDir, false);
        if (commonDir != gitDir)
            add(commonDir, false);
        add(commonDir + QStringLiteral("/refs"), true);
        if (m_handles.empty())
            return;
        m_thread = std::thread([this] { run(); });
    }

    ~WinDirWatcher()
    {
        if (m_stop)
            SetEvent(m_stop);
        if (m_thread.joinable())
            m_thread.join();
        for (HANDLE h : m_handles)
            FindCloseChangeNotification(h);
        if (m_stop)
            CloseHandle(m_stop);
    }

private:
    void run()
    {
        std::vector<HANDLE> waitList;
        waitList.reserve(m_handles.size() + 1);
        waitList.push_back(m_stop);
        for (HANDLE h : m_handles)
            waitList.push_back(h);
        while (waitList.size() > 1) {
            const DWORD r = WaitForMultipleObjects(DWORD(waitList.size()), waitList.data(), FALSE, INFINITE);
            if (r == WAIT_OBJECT_0 || r == WAIT_FAILED)
                break;
            if (r > WAIT_OBJECT_0 && r < WAIT_OBJECT_0 + waitList.size()) {
                const size_t idx = size_t(r - WAIT_OBJECT_0);
                if (m_onChange)
                    m_onChange();
                if (!FindNextChangeNotification(waitList[idx]))
                    waitList.erase(waitList.begin() + ptrdiff_t(idx));
            }
        }
    }

    HANDLE m_stop = nullptr;
    std::vector<HANDLE> m_handles;
    std::function<void()> m_onChange;
    std::thread m_thread;
};
#endif

namespace {

const char* const kRefFormat = "--format=%(objectname)%09%(*objectname)%09%(HEAD)%09%(refname)";

enum Glyph : ushort {
    GBack = 0xE72B,
    GForward = 0xE72A,
    GRefresh = 0xE72C,
    GSearch = 0xE721,
    GUp = 0xE70E,
    GDown = 0xE70D,
    GMore = 0xE712,
    GSun = 0xE706,
    GMoon = 0xE708,
    GZoomIn = 0xE8A3,
    GZoomOut = 0xE71F,
};

// The icon font at `pt` (at 100 %) times the zoom.
QFont zoomedIconFont(qreal pt)
{
    return Theme::iconFont(pt * Theme::zoom() / 100.0);
}

QToolButton* glyphButton(QWidget* parent, ushort glyph, const QString& tip)
{
    auto* b = new QToolButton(parent);
    b->setProperty("glyphPt", 10.0); // grows with the zoom, see zoomChanged()
    b->setFont(zoomedIconFont(10));
    b->setText(QString(QChar(glyph)));
    b->setToolTip(tip);
    b->setAutoRaise(true);
    b->setFocusPolicy(Qt::NoFocus);
    return b;
}

QToolButton* textButton(QWidget* parent, const QString& text, const QString& tip, bool checkable = false)
{
    auto* b = new QToolButton(parent);
    b->setText(text);
    b->setToolTip(tip);
    b->setAutoRaise(true);
    b->setCheckable(checkable);
    b->setFocusPolicy(Qt::NoFocus);
    return b;
}

QString sideBySideTip()
{
    return QStringLiteral("并排对比：左边是旧版本，右边是新版本，改动的字符会标出（类似 Beyond Compare）。\n再次点击回到统一差异（git diff）风格。");
}

// Menu button whose chevron is painted with the icon font into the right padding that the
// style sheet reserves for [dropdown="true"]. A "▾" in the label would need a fallback face.
class DropButton : public QToolButton {
public:
    explicit DropButton(QWidget* parent) : QToolButton(parent)
    {
        setProperty("dropdown", true);
        setPopupMode(QToolButton::InstantPopup);
        setAutoRaise(true);
        setFocusPolicy(Qt::NoFocus);
    }

protected:
    void paintEvent(QPaintEvent* e) override
    {
        QToolButton::paintEvent(e);
        QPainter p(this);
        p.setFont(Theme::iconFont(6.5));
        const Theme& t = Theme::current();
        p.setPen(!isEnabled() ? t.faint : objectName() == QLatin1String("branchChip") ? t.accent : t.dim);
        p.drawText(QRect(width() - 20, 0, 12, height()), Qt::AlignCenter, QString(QChar(GDown)));
    }
};

QToolButton* dropButton(QWidget* parent, const QString& tip)
{
    auto* b = new DropButton(parent);
    b->setToolTip(tip);
    return b;
}

// Full work-tree path in the top bar: parent directories dimmed, repository name bold. When the
// bar is narrow the parent part is elided in the middle; the name stays whole as long as possible,
// and only a very tight bar shortens it too (the tooltip and the window title have the full path).
// It gives way first: its size hint is its minimum, and it takes the room the others leave (layout
// stretch), up to its whole width.
class PathLabel : public QWidget {
public:
    PathLabel(const QString& root, QWidget* parent) : QWidget(parent)
    {
        const QString native = QDir::toNativeSeparators(QDir::cleanPath(root));
        const qsizetype cut = native.lastIndexOf(QDir::separator()) + 1;
        m_parent = native.left(cut);
        m_name = native.mid(cut);
        if (m_name.isEmpty()) { // drive root, e.g. "D:\"
            m_name = native;
            m_parent.clear();
        }
        setAttribute(Qt::WA_Hover);
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        setMaximumWidth(fullWidth());
    }

    std::function<void()> onClick;

    QSize sizeHint() const override { return minimumSizeHint(); }
    QSize minimumSizeHint() const override
    {
        const QFontMetrics fm(font()), fb(boldFont());
        const int name = std::min(fb.horizontalAdvance(m_name), fb.horizontalAdvance(m_name.left(8) + QStringLiteral("…")));
        return {2 * kPad + fm.horizontalAdvance(QStringLiteral("…\\")) + name + 2, fm.height() + 10};
    }

protected:
    bool event(QEvent* e) override
    {
        if (e->type() == QEvent::HoverEnter || e->type() == QEvent::HoverLeave)
            update();
        if (e->type() == QEvent::FontChange) // zoomed
            setMaximumWidth(fullWidth());
        return QWidget::event(e);
    }
    void mouseReleaseEvent(QMouseEvent* e) override
    {
        if (e->button() == Qt::LeftButton && rect().contains(e->position().toPoint()) && onClick)
            onClick();
    }
    void paintEvent(QPaintEvent*) override
    {
        const Theme& t = Theme::current();
        QPainter p(this);
        if (underMouse()) {
            p.setRenderHint(QPainter::Antialiasing);
            p.setPen(Qt::NoPen);
            p.setBrush(t.hover);
            p.drawRoundedRect(QRectF(rect()), 6, 6);
        }
        const QFont bold = boldFont();
        const QFontMetrics fm(font()), fb(bold);
        const int nameW = std::min(fb.horizontalAdvance(m_name), width() - 2 * kPad);
        const int parW = width() - 2 * kPad - nameW - 2;
        const QString par = parW > 0 ? fm.elidedText(m_parent, Qt::ElideMiddle, parW) : QString();
        const int pw = par.isEmpty() ? 0 : fm.horizontalAdvance(par);
        p.setPen(t.dim);
        p.drawText(QRect(kPad, 0, pw + 1, height()), Qt::AlignVCenter | Qt::AlignLeft, par);
        p.setFont(bold);
        p.setPen(t.text);
        p.drawText(QRect(kPad + pw, 0, width() - kPad - pw, height()), Qt::AlignVCenter | Qt::AlignLeft,
                   fb.elidedText(m_name, Qt::ElideRight, width() - 2 * kPad - pw));
    }

private:
    static constexpr int kPad = 7;
    int fullWidth() const
    {
        return 2 * kPad + QFontMetrics(font()).horizontalAdvance(m_parent) + QFontMetrics(boldFont()).horizontalAdvance(m_name) + 2;
    }
    QFont boldFont() const
    {
        QFont f = font();
        f.setWeight(QFont::Bold);
        return f;
    }
    QString m_parent, m_name;
};

// The search counter next to the search box ("3/15 · 第 2/4 处"): exactly as wide as its text, so a
// tight bar elides the repository path instead of cutting the counter, and never narrower than a
// short count, so the search box does not jump while typing. Measured with the current font, so
// it follows zooming.
class MatchLabel : public QLabel {
public:
    explicit MatchLabel(QWidget* parent) : QLabel(parent)
    {
        setAlignment(Qt::AlignCenter);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    }
    QSize sizeHint() const override
    {
        const QSize s = QLabel::sizeHint();
        // + 2: antialiased glyph edges at fractional scale factors
        return {std::max(s.width() + 2, fontMetrics().horizontalAdvance(QStringLiteral("00000/00000"))), s.height()};
    }
    QSize minimumSizeHint() const override { return sizeHint(); }
};

QIcon glyphIcon(ushort glyph, const QColor& color)
{
    const qreal dpr = qApp->devicePixelRatio();
    const int sz = 16;
    QPixmap pm(QSize(sz, sz) * dpr);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::TextAntialiasing);
    p.setFont(Theme::iconFont(9.5));
    p.setPen(color);
    p.drawText(QRectF(0, 0, sz, sz), Qt::AlignCenter, QString(QChar(glyph)));
    return QIcon(pm);
}

QString fullDate(qint64 t)
{
    return QDateTime::fromSecsSinceEpoch(t).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
}

QString relTime(qint64 t)
{
    const qint64 d = QDateTime::currentSecsSinceEpoch() - t;
    if (d < 0)
        return QStringLiteral("未来");
    if (d < 60)
        return QStringLiteral("刚刚");
    if (d < 3600)
        return QStringLiteral("%1 分钟前").arg(d / 60);
    if (d < 86400)
        return QStringLiteral("%1 小时前").arg(d / 3600);
    if (d < 86400 * 31)
        return QStringLiteral("%1 天前").arg(d / 86400);
    if (d < 86400 * 365)
        return QStringLiteral("%1 个月前").arg(d / (86400 * 30));
    return QStringLiteral("%1 年前").arg(QString::number(d / (86400.0 * 365.25), 'f', 1));
}

QString shortHash(const QByteArray& h)
{
    return QString::fromLatin1(h.left(10));
}

// by MainWindow::SearchMode (Text, Pickaxe, Path); `brief`: for a tight top bar
QString searchPlaceholder(int mode, bool brief)
{
    switch (mode) {
    case 1: return brief ? QStringLiteral("搜索改动内容（-S）") : QStringLiteral("搜索增删了某字符串的提交（-S），回车开始");
    case 2: return brief ? QStringLiteral("搜索路径（* ?）") : QStringLiteral("搜索涉及某路径的提交，支持通配符 * ?");
    default: return brief ? QStringLiteral("搜索（Ctrl+F）") : QStringLiteral("搜索提交说明 / 正文 / 作者 / SHA / 引用（Ctrl+F）");
    }
}

// The search box never cuts its placeholder off: as wide as the full one when the top bar has the
// room, else (a small screen, a large zoom) it shows the brief one. Measured with the current UI
// font, so fit() again after zooming (the widget's own font may not have changed yet).
class SearchEdit : public QLineEdit {
public:
    explicit SearchEdit(QWidget* parent) : QLineEdit(parent)
    {
        setSizePolicy(QSizePolicy::Preferred, sizePolicy().verticalPolicy()); // the free room is the path's
    }

    void setMode(int mode)
    {
        m_mode = mode;
        pickPlaceholder();
    }
    void fit()
    {
        int full = 0, brief = 0;
        for (int mode = 0; mode < 3; ++mode) {
            full = std::max(full, need(searchPlaceholder(mode, false)));
            brief = std::max(brief, need(searchPlaceholder(mode, true)));
        }
        m_hint = full;
        setMinimumWidth(brief);
        setMaximumWidth(std::max(full, QFontMetrics(Theme::uiFont()).averageCharWidth() * 72));
        updateGeometry();
        pickPlaceholder();
    }
    QSize sizeHint() const override { return {m_hint, QLineEdit::sizeHint().height()}; }

protected:
    void resizeEvent(QResizeEvent* e) override
    {
        QLineEdit::resizeEvent(e);
        pickPlaceholder();
    }

private:
    // the text + mode icon + clear button + padding
    static int need(const QString& text)
    {
        const QFontMetrics fm(Theme::uiFont());
        return fm.horizontalAdvance(text) + 2 * fm.height() + 40;
    }
    void pickPlaceholder()
    {
        const QString full = searchPlaceholder(m_mode, false);
        setPlaceholderText(width() >= need(full) ? full : searchPlaceholder(m_mode, true));
    }

    int m_mode = 0;
    int m_hint = 0;
};

void fitSearchWidth(QLineEdit* e)
{
    static_cast<SearchEdit*>(e)->fit();
}

// Hands the events of every object of the application to `fn` (installed on qApp).
class FunctionFilter : public QObject {
public:
    FunctionFilter(QObject* parent, std::function<bool(QObject*, QEvent*)> fn) : QObject(parent), m_fn(std::move(fn)) {}

protected:
    bool eventFilter(QObject* o, QEvent* e) override { return m_fn(o, e); }

private:
    std::function<bool(QObject*, QEvent*)> m_fn;
};

// The menu of a top-bar button lists the window's shortcuts for reference only: as live
// shortcuts they would clash with the window's own ones, and Qt then runs neither of them
// ("ambiguous shortcut"). They still work while the menu itself is open.
void displayOnlyShortcuts(QMenu* menu)
{
    for (QAction* a : menu->actions()) {
        a->setShortcutContext(Qt::WidgetShortcut);
        if (a->menu())
            displayOnlyShortcuts(a->menu());
    }
}

void prepareDialog(QWidget* w)
{
    w->winId();
    Theme::applyWindowFrame(w);
}

// The texts of Qt's own dialog parts the app shows (no Qt translations are deployed).
class QtTexts : public QTranslator {
public:
    using QTranslator::QTranslator;
    bool isEmpty() const override { return false; }
    QString translate(const char* context, const char* source, const char*, int) const override
    {
        static const struct {
            const char *context, *source;
            const char16_t* text;
        } texts[] = {
            {"QMessageBox", "Show Details...", u"显示详细信息…"},
            {"QMessageBox", "Hide Details...", u"隐藏详细信息"},
            {"QPlatformTheme", "OK", u"确定"},
            {"QPlatformTheme", "Cancel", u"取消"},
        };
        for (const auto& x : texts)
            if (qstrcmp(context, x.context) == 0 && qstrcmp(source, x.source) == 0)
                return QString::fromUtf16(x.text);
        return {};
    }
};

// More refs on a commit than this: its menu opens a picker for them instead of listing them.
constexpr int kMenuRefs = 6;

} // namespace

// Status text, shortened in the middle to the room it gets: a long message (a path, a branch
// name) never widens the window. The whole text is in the tooltip then.
class ElideLabel : public QLabel {
public:
    ElideLabel(const QString& text, QWidget* parent) : QLabel(parent)
    {
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        setFullText(text);
    }
    void setFullText(const QString& text)
    {
        m_full = text;
        m_full.replace(QLatin1Char('\n'), QLatin1Char(' '));
        refit();
    }
    const QString& fullText() const { return m_full; }

protected:
    void resizeEvent(QResizeEvent* e) override
    {
        QLabel::resizeEvent(e);
        refit();
    }
    void changeEvent(QEvent* e) override
    {
        QLabel::changeEvent(e);
        if (e->type() == QEvent::FontChange)
            refit();
    }

private:
    void refit()
    {
        const QString shown = fontMetrics().elidedText(m_full, Qt::ElideMiddle, std::max(0, contentsRect().width()));
        if (shown != text())
            setText(shown);
        setToolTip(shown == m_full ? QString() : m_full);
    }

    QString m_full;
};

// ---------------------------------------------------------------- RepoInfo

RepoInfo RepoInfo::discover(const QString& start)
{
    RepoInfo r;
    QFileInfo si(start);
    QDir d(si.isDir() ? si.absoluteFilePath() : si.absolutePath());
    r.workDir = d.absolutePath();
    for (;;) {
        const QString dotGit = d.absoluteFilePath(QStringLiteral(".git"));
        const QFileInfo fi(dotGit);
        if (fi.isDir()) {
            r.root = d.absolutePath();
            r.gitDir = dotGit;
            break;
        }
        if (fi.isFile()) {
            QFile f(dotGit);
            if (f.open(QIODevice::ReadOnly)) {
                const QByteArray line = f.readLine().trimmed();
                if (line.startsWith("gitdir:")) {
                    QString p = QString::fromUtf8(line.mid(7).trimmed());
                    if (QDir::isRelativePath(p))
                        p = d.absoluteFilePath(p);
                    r.root = d.absolutePath();
                    r.gitDir = QDir::cleanPath(p);
                    break;
                }
            }
        }
        if (QFileInfo(d.absoluteFilePath(QStringLiteral("HEAD"))).isFile() &&
            QFileInfo(d.absoluteFilePath(QStringLiteral("objects"))).isDir() &&
            QFileInfo(d.absoluteFilePath(QStringLiteral("refs"))).isDir()) { // bare repository
            r.root = d.absolutePath();
            r.gitDir = d.absolutePath();
            break;
        }
        if (!d.cdUp())
            return r;
    }
    r.commonDir = r.gitDir;
    QFile cf(r.gitDir + QStringLiteral("/commondir"));
    if (cf.open(QIODevice::ReadOnly)) {
        QString c = QString::fromUtf8(cf.readAll().trimmed());
        if (QDir::isRelativePath(c))
            c = QDir(r.gitDir).absoluteFilePath(c);
        r.commonDir = QDir::cleanPath(c);
    }
    return r;
}

quint32 repoKey(const QString& root)
{
    quint32 h = 2166136261u; // FNV-1a over the canonical case-folded path
    const QString canon = QFileInfo(root).canonicalFilePath();
    const QString s = QDir::cleanPath(canon.isEmpty() ? root : canon).toLower();
    for (QChar c : s) {
        h ^= c.unicode();
        h *= 16777619u;
    }
    return h ? h : 1;
}

#ifdef Q_OS_WIN
namespace {
struct FindCtx {
    quint32 key;
    HWND found = nullptr;
};

BOOL CALLBACK findWindowProc(HWND hwnd, LPARAM lp)
{
    auto* ctx = reinterpret_cast<FindCtx*>(lp);
    const HANDLE v = GetPropW(hwnd, L"gitk-ng.repo");
    if (v && quint32(quintptr(v)) == ctx->key) {
        ctx->found = hwnd;
        return FALSE;
    }
    return TRUE;
}
} // namespace

bool activateRunningWindow(const QString& root)
{
    FindCtx ctx{repoKey(root)};
    EnumWindows(findWindowProc, reinterpret_cast<LPARAM>(&ctx));
    if (!ctx.found)
        return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(ctx.found, &pid);
    AllowSetForegroundWindow(pid);
    DWORD_PTR res = 0;
    return SendMessageTimeoutW(ctx.found, MainWindow::kActivateMessage, 0, 0, SMTO_ABORTIFHUNG, 1500, &res) && res == 1;
}
#else
bool activateRunningWindow(const QString&)
{
    return false;
}
#endif

qint64 msSinceProcessStart()
{
#ifdef Q_OS_WIN
    FILETIME c, e, k, u, now;
    if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u))
        return -1;
    GetSystemTimePreciseAsFileTime(&now);
    ULARGE_INTEGER a, b;
    a.LowPart = c.dwLowDateTime;
    a.HighPart = c.dwHighDateTime;
    b.LowPart = now.dwLowDateTime;
    b.HighPart = now.dwHighDateTime;
    return qint64((b.QuadPart - a.QuadPart) / 10000);
#else
    return -1;
#endif
}

static QMutex g_traceLock;
static QStringList g_traceMarks;

void traceMark(const char* what)
{
    static const bool on = !qEnvironmentVariableIsEmpty("GITK_NG_TRACE");
    if (!on)
        return;
    const qint64 t = msSinceProcessStart();
    QMutexLocker lock(&g_traceLock);
    g_traceMarks << QStringLiteral("%1=%2").arg(QLatin1String(what)).arg(t);
}

// ---------------------------------------------------------------- construction

MainWindow::MainWindow(const LaunchOptions& opts) : m_opts(opts), m_dir(opts.repo.workDir)
{
    traceMark("ctor");
    m_uptime.start();
    static const bool qtTexts = QCoreApplication::installTranslator(new QtTexts(qApp));
    Q_UNUSED(qtTexts);
    m_model = new CommitModel(this);
    loadSettings();
    if (!m_opts.select.isEmpty())
        m_waitSelectRev = true;

    // Kick off git first: the processes start while the widgets are built.
    reload(false);
    traceMark("git_started");
    if (m_waitSelectRev) {
        m_selectProc = Git::runAsync({QStringLiteral("rev-parse"), QStringLiteral("--verify"), QStringLiteral("--quiet"),
                                      m_opts.select + QStringLiteral("^{commit}")},
                                     m_dir, this, [this](const Git::Result& r) {
                                         m_waitSelectRev = false;
                                         if (r.ok())
                                             m_pendingSelect = r.out.trimmed();
                                         trySelectPending();
                                         if (m_logDone && m_statusReady)
                                             fallbackSelect();
                                     });
    }

    m_loader = new DiffLoader(m_dir, this);
    connect(m_loader, &DiffLoader::loaded, this, &MainWindow::onDiffLoaded);

    buildUi();
    traceMark("ui_built");
    restoreLayout();
    updateWindowTitle();
    applyTheme();
    traceMark("theme_applied");

    m_diffTimer.setSingleShot(true);
    m_diffTimer.setInterval(8);
    connect(&m_diffTimer, &QTimer::timeout, this, &MainWindow::requestDiffForCurrent);
    m_searchTimer.setSingleShot(true);
    connect(&m_searchTimer, &QTimer::timeout, this, [this] { runSearch(true); });
    m_checkTimer.setSingleShot(true);
    connect(&m_checkTimer, &QTimer::timeout, this, &MainWindow::checkForChanges);
    m_flashTimer.setSingleShot(true);
    m_flashTimer.setInterval(3500);
    connect(&m_flashTimer, &QTimer::timeout, this, [this] { m_status->setFullText(m_baseStatus); });
    m_fetchTick.setInterval(1000);
    connect(&m_fetchTick, &QTimer::timeout, this, &MainWindow::onRemoteTick);

    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, [this] {
        if (m_themeMode == ThemeMode::System)
            applyTheme();
    });
    QTimer::singleShot(400, this, &MainWindow::setupWatcher);
    // Ctrl + wheel anywhere in the window zooms; a click elsewhere closes the zoom bubble
    qApp->installEventFilter(new FunctionFilter(this, [this](QObject* o, QEvent* e) { return zoomEvent(o, e); }));

#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() == QLatin1String("windows")) // offscreen tests: no HWND
        SetPropW(reinterpret_cast<HWND>(winId()), L"gitk-ng.repo", reinterpret_cast<HANDLE>(quintptr(repoKey(m_opts.repo.root))));
#endif
}

MainWindow::~MainWindow()
{
    delete m_zoomBubble; // its closed() would reach this half-destroyed window
#ifdef Q_OS_WIN
    delete m_winWatcher;
    m_winWatcher = nullptr;
#endif
    // Pending Git::runAsync processes are our children: ~QWidget would delete them after our
    // members are gone, and ~QProcess emits finished() into the half-destroyed window.
    for (QProcess* p : findChildren<QProcess*>(Qt::FindDirectChildrenOnly)) {
        p->disconnect();
        Git::killTree(p);
        p->waitForFinished(1000); // else ~QProcess warns, and waits anyway
    }
    if (m_logLoader)
        m_logLoader->cancel();
    if (m_loader)
        m_loader->cancel();
    if (m_blobs)
        m_blobs->cancel();
    while (m_busyCursors > 0) {
        QApplication::restoreOverrideCursor();
        --m_busyCursors;
    }
#ifdef Q_OS_WIN
    if (testAttribute(Qt::WA_WState_Created) && QGuiApplication::platformName() == QLatin1String("windows"))
        RemovePropW(reinterpret_cast<HWND>(winId()), L"gitk-ng.repo");
#endif
}

void MainWindow::buildUi()
{
    auto* central = new QWidget(this);
    auto* root = new QVBoxLayout(central);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    traceMark("ui_begin");
    root->addWidget(buildTopBar());
    traceMark("ui_topbar");

    m_list = new CommitView(central);
    m_list->setModel(m_model);
    m_delegate = new CommitDelegate(m_model, m_list);
    m_list->setItemDelegate(m_delegate);
    m_list->verticalHeader()->setDefaultSectionSize(m_delegate->rowHeight());
    QHeaderView* hh = m_list->horizontalHeader();
    hh->setSectionResizeMode(CommitModel::ColSubject, QHeaderView::Stretch);
    hh->setSectionResizeMode(CommitModel::ColAuthor, QHeaderView::Interactive);
    hh->setSectionResizeMode(CommitModel::ColDate, QHeaderView::Interactive);
    hh->setSectionResizeMode(CommitModel::ColSha, QHeaderView::Interactive);
    const QFontMetrics fm(Theme::uiFont());
    hh->resizeSection(CommitModel::ColAuthor, fm.averageCharWidth() * 20 + 40);
    hh->resizeSection(CommitModel::ColDate, fm.horizontalAdvance(QStringLiteral("0000-00-00 00:00")) + 28);
    hh->resizeSection(CommitModel::ColSha, fm.averageCharWidth() * 8 + 34);
    m_list->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_list, &QWidget::customContextMenuRequested, this, &MainWindow::showCommitMenu);
    connect(m_list->selectionModel(), &QItemSelectionModel::currentRowChanged, this, &MainWindow::onCurrentRowChanged);
    connect(m_list, &QAbstractItemView::clicked, this, [this](const QModelIndex& idx) {
        if (idx.isValid() && m_curReq.kind == DiffRequest::Range) // leave a range comparison
            requestDiffForCurrent();
    });
    connect(m_model, &CommitModel::matchesChanged, this, &MainWindow::updateMatchLabel);
    m_list->installEventFilter(this);
    m_list->viewport()->installEventFilter(this);
    traceMark("ui_list");

    // diff pane: the text diff with its bar, or (in its place) the pictures of a file
    m_diffStack = new QStackedWidget(central);
    QWidget* diffPane = m_diffStack;
    m_textPage = new QWidget(m_diffStack);
    auto* dl = new QVBoxLayout(m_textPage);
    dl->setContentsMargins(0, 0, 0, 0);
    dl->setSpacing(0);
    dl->addWidget(buildDiffBar());
    traceMark("ui_diffbar");
    m_diff = new DiffView(m_textPage);
    m_diff->setSideBySide(m_sideBySide);
    dl->addWidget(m_diff, 1);
    m_diffStack->addWidget(m_textPage);
    connect(m_diff, &DiffView::linkActivated, this, &MainWindow::onLinkActivated);
    connect(m_diff, &DiffView::hitsChanged, this, &MainWindow::updateMatchLabel);
    connect(m_diff, &DiffView::sideBySideAvailable, this, [this](bool can) {
        m_sbsBtn->setEnabled(can);
        m_sbsBtn->setToolTip(can ? sideBySideTip()
                                 : QStringLiteral("合并提交的组合差异（--cc）没有“旧 / 新”两侧，无法并排显示。\n开启“对比第一父提交”后可以并排查看。"));
    });
    connect(m_diff, &DiffView::currentFileChanged, this, [this](int f) {
        if (m_files && m_fileOnly.isEmpty() && !blobShown()) // (hidden while a picture is shown)
            m_files->setCurrentFile(f);
    });
    m_diff->viewport()->installEventFilter(this);
    traceMark("ui_diff");

    // file pane
    auto* filePane = new QWidget(central);
    auto* fl = new QVBoxLayout(filePane);
    fl->setContentsMargins(0, 0, 0, 0);
    fl->setSpacing(0);
    fl->addWidget(buildFilesBar());
    m_files = new FileList(filePane);
    m_files->setRepoRoot(m_opts.repo.root);
    fl->addWidget(m_files, 1);
    connect(m_files, &FileList::fileActivated, this, &MainWindow::onFileActivated);
    connect(m_files, &FileList::historyRequested, this, &MainWindow::setPathFilter);
    m_files->viewport()->installEventFilter(this);
    m_diff->setMessage(QStringLiteral("正在读取提交历史…"));
    traceMark("ui_files");

    m_hsplit = new QSplitter(Qt::Horizontal, central);
    m_hsplit->setChildrenCollapsible(false);
    m_hsplit->addWidget(diffPane);
    m_hsplit->addWidget(filePane);
    m_hsplit->setStretchFactor(0, 4);
    m_hsplit->setStretchFactor(1, 1);

    m_vsplit = new QSplitter(Qt::Vertical, central);
    m_vsplit->setChildrenCollapsible(false);
    m_vsplit->addWidget(m_list);
    m_vsplit->addWidget(m_hsplit);
    m_vsplit->setStretchFactor(0, 4);
    m_vsplit->setStretchFactor(1, 5);
    root->addWidget(m_vsplit, 1);
    setCentralWidget(central);

    m_status = new ElideLabel(QStringLiteral("正在加载…"), this);
    m_perf = new QLabel(this);
    m_fetchLabel = new QLabel(this);
    m_fetchLabel->hide();
    m_fetchCancel = textButton(this, QStringLiteral("取消"), QStringLiteral("停止 git fetch"));
    m_fetchCancel->setObjectName(QStringLiteral("statusLink"));
    m_fetchCancel->hide();
    connect(m_fetchCancel, &QToolButton::clicked, this, &MainWindow::cancelRemoteOp);
    statusBar()->setSizeGripEnabled(false);
    statusBar()->addWidget(m_status, 1);
    statusBar()->addPermanentWidget(m_fetchLabel);
    statusBar()->addPermanentWidget(m_fetchCancel);
    statusBar()->addPermanentWidget(m_perf);
    traceMark("ui_status");

    // shortcuts
    auto sc = [this](const QKeySequence& k, auto fn) {
        auto* s = new QShortcut(k, this);
        s->setContext(Qt::WindowShortcut);
        connect(s, &QShortcut::activated, this, fn);
    };
    sc(QKeySequence::Find, [this] {
        m_search->setFocus();
        m_search->selectAll();
    });
    sc(QKeySequence(Qt::Key_F3), [this] { findNext(true); });
    sc(QKeySequence(Qt::SHIFT | Qt::Key_F3), [this] { findNext(false); });
    sc(QKeySequence(Qt::CTRL | Qt::Key_G), [this] { findNext(true); });
    sc(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_G), [this] { findNext(false); });
    sc(QKeySequence(Qt::Key_F5), [this] { reload(true); });
    sc(QKeySequence(Qt::CTRL | Qt::Key_F5), [this] {
        m_loader->clearCache();
        reload(true);
    });
    sc(QKeySequence(Qt::CTRL | Qt::Key_Equal), [this] { zoomBy(1); });
    sc(QKeySequence(Qt::CTRL | Qt::Key_Plus), [this] { zoomBy(1); });
    sc(QKeySequence(Qt::CTRL | Qt::Key_Minus), [this] { zoomBy(-1); });
    sc(QKeySequence(Qt::CTRL | Qt::Key_0), [this] { applyZoom(100); });
    sc(QKeySequence(Qt::ALT | Qt::Key_Left), [this] { navigateHistory(-1); });
    sc(QKeySequence(Qt::ALT | Qt::Key_Right), [this] { navigateHistory(1); });
    sc(QKeySequence::Open, [this] { openOtherRepo(); });
    sc(QKeySequence(Qt::CTRL | Qt::Key_W), [this] { close(); });
    sc(QKeySequence(Qt::CTRL | Qt::Key_Q), [this] { close(); });

    m_list->setFocus();
}

QWidget* MainWindow::buildTopBar()
{
    auto* bar = new QWidget(this);
    traceMark("tb_0");
    bar->setObjectName(QStringLiteral("topBar"));
    bar->setAttribute(Qt::WA_StyledBackground);
    auto* h = new QHBoxLayout(bar);
    h->setContentsMargins(8, 5, 8, 5);
    h->setSpacing(4);

    m_backBtn = glyphButton(bar, GBack, QStringLiteral("后退（Alt+←）"));
    m_fwdBtn = glyphButton(bar, GForward, QStringLiteral("前进（Alt+→）"));
    connect(m_backBtn, &QToolButton::clicked, this, [this] { navigateHistory(-1); });
    connect(m_fwdBtn, &QToolButton::clicked, this, [this] { navigateHistory(1); });
    traceMark("tb_nav");
    h->addWidget(m_backBtn);
    h->addWidget(m_fwdBtn);
    h->addSpacing(6);

    auto* path = new PathLabel(m_opts.repo.root, bar);
    m_repoLabel = path;
    {
        QString tip = QStringLiteral("工作区：") + QDir::toNativeSeparators(m_opts.repo.root);
        if (m_opts.repo.gitDir != m_opts.repo.commonDir) // linked worktree
            tip += QStringLiteral("\n链接工作树，主仓库：") + QDir::toNativeSeparators(QFileInfo(m_opts.repo.commonDir).absolutePath());
        path->setToolTip(tip + QStringLiteral("\n点击：复制路径 / 在资源管理器中打开 / 本仓库的工作树"));
    }
    path->onClick = [this] { openRepoMenu(); };
    h->addWidget(path, 1); // the room the others leave, up to its whole width
    m_branchChip = dropButton(bar, QString());
    m_branchChip->setObjectName(QStringLiteral("branchChip"));
    m_branchChip->setPopupMode(QToolButton::DelayedPopup); // no menu: the list is built on click
    m_branchChip->setCursor(Qt::PointingHandCursor);
    m_branchChip->hide();
    connect(m_branchChip, &QToolButton::clicked, this, &MainWindow::showBranchMenu);
    h->addWidget(m_branchChip);
    h->addSpacing(10);

    m_scopeBtn = dropButton(bar, QStringLiteral("选择要显示的引用范围"));
    auto* scopeMenu = new QMenu(m_scopeBtn);
    auto* scopeGroup = new QActionGroup(scopeMenu);
    const std::pair<Scope, QString> scopes[] = {{Scope::All, QStringLiteral("全部引用（--all）")},
                                                {Scope::Local, QStringLiteral("本地分支（--branches）")},
                                                {Scope::Head, QStringLiteral("仅当前分支（HEAD）")}};
    for (const auto& [sc, label] : scopes) {
        QAction* a = scopeMenu->addAction(label);
        a->setCheckable(true);
        a->setChecked(sc == m_scope);
        a->setActionGroup(scopeGroup);
        const Scope s = sc;
        connect(a, &QAction::triggered, this, [this, s] {
            m_opts.revs.clear();
            exitBranchPreview(false);
            m_scope = s;
            updateScopeButton();
            reload(true);
        });
    }
    // an occasional view option: in this menu, and named on the button while it is on
    scopeMenu->addSeparator();
    m_fpAct = scopeMenu->addAction(QStringLiteral("仅显示第一父提交（--first-parent）"));
    m_fpAct->setObjectName(QStringLiteral("firstParent"));
    m_fpAct->setCheckable(true);
    m_fpAct->setChecked(m_firstParent);
    m_fpAct->setToolTip(QStringLiteral("只沿合并提交的第一父提交显示主线历史，合并进来的分支上的提交不再列出"));
    connect(m_fpAct, &QAction::toggled, this, [this](bool on) {
        m_firstParent = on;
        updateScopeButton();
        reload(true);
    });
    scopeMenu->setToolTipsVisible(true);
    m_scopeBtn->setMenu(scopeMenu);
    h->addWidget(m_scopeBtn);

    m_pathChip = textButton(bar, QString(), QStringLiteral("点击取消路径过滤"));
    m_pathChip->setObjectName(QStringLiteral("filterChip"));
    m_pathChip->hide();
    connect(m_pathChip, &QToolButton::clicked, this, [this] {
        m_opts.paths.clear();
        setPathFilter(QString());
    });
    h->addWidget(m_pathChip);
    h->addSpacerItem(new QSpacerItem(0, 0, QSizePolicy::Expanding, QSizePolicy::Minimum)); // the rest (no stretch: after the path)

    traceMark("tb_scope");
    m_search = new SearchEdit(bar);
    traceMark("se_new");
    m_search->setClearButtonEnabled(true);
    traceMark("se_clear");
    { QFontMetrics fmx(Theme::uiFont()); traceMark("se_fm"); fmx.averageCharWidth(); traceMark("se_acw"); }
    fitSearchWidth(m_search);
    m_search->setToolTip(QStringLiteral("多个关键词用空格分隔：全部命中才算匹配，顺序不限，不区分大小写\n"
                                        "提交正文由 git log --grep 在后台搜索，结果随后合并\n"
                                        "关键词在右侧详情中高亮；回车 / F3：下一处　Shift+回车 / Shift+F3：上一处\n"
                                        "左侧图标切换搜索方式：改动内容（-S）、文件路径"));
    traceMark("se_width");
    m_searchModeAct = m_search->addAction(QIcon(), QLineEdit::LeadingPosition);
    traceMark("se_act");
    m_searchModeAct->setToolTip(QStringLiteral("切换搜索方式"));
    m_searchModeMenu = new QMenu(this);
    auto* modeGroup = new QActionGroup(m_searchModeMenu);
    const std::pair<SearchMode, QString> modes[] = {
        {SearchMode::Text, QStringLiteral("提交说明（含正文）/ 作者 / SHA / 引用名")},
        {SearchMode::Pickaxe, QStringLiteral("改动内容（增删了该字符串的提交，-S）")},
        {SearchMode::Path, QStringLiteral("涉及的文件路径")}};
    for (const auto& [mode, label] : modes) {
        QAction* a = m_searchModeMenu->addAction(label);
        a->setCheckable(true);
        a->setChecked(mode == m_searchMode);
        a->setActionGroup(modeGroup);
        const SearchMode md = mode;
        connect(a, &QAction::triggered, this, [this, md] { setSearchMode(md); });
    }
    connect(m_searchModeAct, &QAction::triggered, this, [this] {
        m_searchModeMenu->exec(m_search->mapToGlobal(QPoint(0, m_search->height() + 2)));
    });
    connect(m_search, &QLineEdit::textEdited, this, [this] {
        m_searchTimer.start(m_searchMode == SearchMode::Text ? 120 : 450);
    });
    connect(m_search, &QLineEdit::textChanged, this, [this](const QString& t) {
        if (t.isEmpty()) { // clear button
            m_searchTimer.stop();
            runSearch();
        }
    });
    m_search->installEventFilter(this);
    h->addWidget(m_search);

    traceMark("tb_search");
    m_matchLabel = new MatchLabel(bar);
    m_matchLabel->setObjectName(QStringLiteral("dimLabel"));
    h->addWidget(m_matchLabel);
    m_prevBtn = glyphButton(bar, GUp, QStringLiteral("上一处匹配（Shift+F3）\n先在当前提交里逐处跳转，到头后转到上一个匹配的提交"));
    m_nextBtn = glyphButton(bar, GDown, QStringLiteral("下一处匹配（F3）\n先在当前提交里逐处跳转，到头后转到下一个匹配的提交"));
    connect(m_prevBtn, &QToolButton::clicked, this, [this] { findNext(false); });
    connect(m_nextBtn, &QToolButton::clicked, this, [this] { findNext(true); });
    h->addWidget(m_prevBtn);
    h->addWidget(m_nextBtn);
    h->addSpacing(8);

    // shown while the zoom is not 100 % (and while its bubble is open), as in Chrome
    m_zoomBtn = glyphButton(bar, GZoomIn, QString());
    m_zoomBtn->hide();
    connect(m_zoomBtn, &QToolButton::clicked, this, [this] {
        if (m_zoomBubble && m_zoomBubble->isVisible() && m_zoomBubble->sticky())
            m_zoomBubble->hide();
        else
            showZoomBubble(true);
    });
    h->addWidget(m_zoomBtn);
    m_refreshBtn = glyphButton(bar, GRefresh, QStringLiteral("刷新并更新当前分支（git pull --rebase --autostash）"));
    connect(m_refreshBtn, &QToolButton::clicked, this, [this] {
        if (writeBusy()) {
            flashStatus(QStringLiteral("有 Git 写操作正在进行，请稍候…"));
            return;
        }
        if (m_detached)
            reload(true);
        else
            startPull();
    });
    h->addWidget(m_refreshBtn);
    m_themeBtn = glyphButton(bar, GMoon, QStringLiteral("切换深色 / 浅色主题"));
    connect(m_themeBtn, &QToolButton::clicked, this, [this] {
        m_themeMode = Theme::current().dark ? ThemeMode::Light : ThemeMode::Dark;
        applyTheme();
    });
    h->addWidget(m_themeBtn);
    m_moreBtn = glyphButton(bar, GMore, QStringLiteral("更多"));
    m_moreBtn->setPopupMode(QToolButton::InstantPopup);
    traceMark("tb_btns");
    m_moreBtn->setMenu(buildMoreMenu());
    traceMark("tb_more");
    h->addWidget(m_moreBtn);

    updateScopeButton();
    updateNavButtons();
    updateMatchLabel();
    updateZoomButton();
    setSearchMode(m_searchMode);
    return bar;
}

QMenu* MainWindow::buildMoreMenu()
{
    auto* m = new QMenu(this);
    QAction* refresh = m->addAction(QStringLiteral("刷新"), this, [this] { reload(true); });
    refresh->setShortcut(QKeySequence(Qt::Key_F5));
    QAction* hard = m->addAction(QStringLiteral("重新加载（清除差异缓存）"), this, [this] {
        m_loader->clearCache();
        reload(true);
    });
    hard->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_F5));
    m->addSeparator();

    QMenu* order = m->addMenu(QStringLiteral("提交排序"));
    auto* og = new QActionGroup(order);
    m_orderDate = order->addAction(QStringLiteral("按提交时间（--date-order）"));
    m_orderTopo = order->addAction(QStringLiteral("按拓扑分组（--topo-order）"));
    for (QAction* a : {m_orderDate, m_orderTopo}) {
        a->setCheckable(true);
        a->setActionGroup(og);
    }
    (m_topoOrder ? m_orderTopo : m_orderDate)->setChecked(true);
    connect(m_orderDate, &QAction::triggered, this, [this] {
        m_topoOrder = false;
        reload(true);
    });
    connect(m_orderTopo, &QAction::triggered, this, [this] {
        m_topoOrder = true;
        reload(true);
    });

    QMenu* theme = m->addMenu(QStringLiteral("主题"));
    auto* tg = new QActionGroup(theme);
    const QString names[3] = {QStringLiteral("跟随系统"), QStringLiteral("浅色"), QStringLiteral("深色")};
    for (int i = 0; i < 3; ++i) {
        m_themeActs[i] = theme->addAction(names[i]);
        m_themeActs[i]->setCheckable(true);
        m_themeActs[i]->setActionGroup(tg);
        connect(m_themeActs[i], &QAction::triggered, this, [this, i] {
            m_themeMode = ThemeMode(i);
            applyTheme();
        });
    }

    QMenu* zoom = m->addMenu(QStringLiteral("缩放"));
    zoom->addAction(QStringLiteral("放大"), this, [this] { zoomBy(1); })->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Equal));
    zoom->addAction(QStringLiteral("缩小"), this, [this] { zoomBy(-1); })->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Minus));
    zoom->addAction(QStringLiteral("恢复为 100%"), this, [this] { applyZoom(100); })->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_0));
    m->addAction(QStringLiteral("字体…"), this, &MainWindow::showFontDialog)->setObjectName(QStringLiteral("fonts"));
    m->addSeparator();

    m->addAction(QStringLiteral("更新当前分支（git pull --rebase --autostash）"), this, &MainWindow::startPull)
        ->setObjectName(QStringLiteral("pull"));
    m->addAction(QStringLiteral("获取远程更新（git fetch --all --prune）"), this, &MainWindow::startFetch);
    m->addSeparator();
    m->addAction(QStringLiteral("打开其他仓库…"), this, &MainWindow::openOtherRepo)->setShortcut(QKeySequence::Open);
    m->addAction(QStringLiteral("在资源管理器中打开仓库"), this, [this] {
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_opts.repo.root));
    });
    const QFileInfo gi(Git::program());
    const QString bash = QDir::cleanPath(gi.absolutePath() + QStringLiteral("/../../git-bash.exe"));
    if (QFileInfo::exists(bash)) {
        m->addAction(QStringLiteral("在此打开 Git Bash"), this, [this, bash] {
            QProcess::startDetached(bash, {QStringLiteral("--cd=") + QDir::toNativeSeparators(m_opts.repo.root)});
        });
    }
    m->addSeparator();
    m->addAction(QStringLiteral("关于 gitk-ng"), this, &MainWindow::showAbout);
    displayOnlyShortcuts(m);
    return m;
}

QWidget* MainWindow::buildDiffBar()
{
    auto* bar = new QWidget(this);
    bar->setObjectName(QStringLiteral("paneBar"));
    bar->setAttribute(Qt::WA_StyledBackground);
    auto* h = new QHBoxLayout(bar);
    h->setContentsMargins(12, 3, 6, 3);
    h->setSpacing(4);
    m_diffTitle = new QLabel(bar);
    m_diffTitle->setTextFormat(Qt::RichText);
    h->addWidget(m_diffTitle, 1);

    m_mergeBtn = textButton(bar, QStringLiteral("对比第一父提交"),
                            QStringLiteral("合并提交默认显示组合差异（--cc），开启后显示相对第一父提交的全部改动"), true);
    m_mergeBtn->setChecked(m_mergeFirstParent);
    m_mergeBtn->hide();
    connect(m_mergeBtn, &QToolButton::toggled, this, [this](bool on) {
        m_mergeFirstParent = on;
        requestDiffForCurrent();
    });
    h->addWidget(m_mergeBtn);

    m_sbsBtn = textButton(bar, QStringLiteral("并排"), sideBySideTip(), true);
    m_sbsBtn->setChecked(m_sideBySide);
    connect(m_sbsBtn, &QToolButton::toggled, this, [this](bool on) {
        m_sideBySide = on;
        m_diff->setSideBySide(on);
    });
    h->addWidget(m_sbsBtn);

    m_wsBtn = textButton(bar, QStringLiteral("忽略空白"), QStringLiteral("忽略空白字符的改动（-w）"), true);
    m_wsBtn->setChecked(m_ignoreWs);
    connect(m_wsBtn, &QToolButton::toggled, this, [this](bool on) {
        m_ignoreWs = on;
        refreshActiveDiff();
    });
    h->addWidget(m_wsBtn);

    m_ctxBtn = dropButton(bar, QStringLiteral("差异上下文行数"));
    auto* menu = new QMenu(m_ctxBtn);
    auto* g = new QActionGroup(menu);
    for (int n : {0, 1, 3, 5, 10, 25, 100000}) {
        QAction* a = menu->addAction(n >= 100000 ? QStringLiteral("显示全文") : QStringLiteral("%1 行").arg(n));
        a->setCheckable(true);
        a->setChecked(n == m_context);
        a->setActionGroup(g);
        connect(a, &QAction::triggered, this, [this, n] {
            m_context = n;
            m_ctxBtn->setText(n >= 100000 ? QStringLiteral("上下文：全文") : QStringLiteral("上下文：%1 行").arg(n));
            refreshActiveDiff();
        });
    }
    m_ctxBtn->setMenu(menu);
    m_ctxBtn->setText(m_context >= 100000 ? QStringLiteral("上下文：全文") : QStringLiteral("上下文：%1 行").arg(m_context));
    h->addWidget(m_ctxBtn);
    return bar;
}

QWidget* MainWindow::buildFilesBar()
{
    auto* bar = new QWidget(this);
    bar->setObjectName(QStringLiteral("paneBar"));
    bar->setAttribute(Qt::WA_StyledBackground);
    auto* h = new QHBoxLayout(bar);
    h->setContentsMargins(12, 3, 6, 3);
    m_filesTitle = new QLabel(QStringLiteral("文件"), bar);
    h->addWidget(m_filesTitle, 1);
    // keep both bars the same height
    auto* spacer = textButton(bar, QStringLiteral(" "), QString());
    spacer->setEnabled(false);
    spacer->setFixedWidth(1);
    h->addWidget(spacer);
    return bar;
}

// ---------------------------------------------------------------- settings / theme

QSettings& appSettings()
{
    static const std::unique_ptr<QSettings> s = [] {
        const QString ini = qEnvironmentVariable("GITK_NG_SETTINGS");
        if (!ini.isEmpty())
            return std::make_unique<QSettings>(ini, QSettings::IniFormat);
        auto s = std::make_unique<QSettings>(QStringLiteral("gitk-ng"), QStringLiteral("gitk-ng"));
        if (s->allKeys().isEmpty()) { // first run under the new name: take over the old settings
            const QSettings old(QStringLiteral("gitk-rb"), QStringLiteral("gitk-rb")); // its former name
            for (const QString& k : old.allKeys())
                s->setValue(k, old.value(k));
        }
        return s;
    }();
    return *s;
}

static QSettings& settings()
{
    return appSettings();
}

void MainWindow::loadSettings()
{
    QSettings& s = settings();
    m_scope = Scope(std::clamp(s.value(QStringLiteral("scope"), 0).toInt(), 0, 2));
    m_firstParent = s.value(QStringLiteral("firstParent"), false).toBool();
    m_topoOrder = s.value(QStringLiteral("topoOrder"), false).toBool();
    m_themeMode = ThemeMode(std::clamp(s.value(QStringLiteral("theme"), 0).toInt(), 0, 2));
    m_context = s.value(QStringLiteral("context"), 3).toInt();
    m_ignoreWs = s.value(QStringLiteral("ignoreWs"), false).toBool();
    m_sideBySide = s.value(QStringLiteral("sideBySide"), false).toBool();
    m_mergeFirstParent = s.value(QStringLiteral("mergeFirstParent"), false).toBool();
}

void MainWindow::restoreLayout()
{
    QSettings& s = settings();
    const QByteArray geo = s.value(QStringLiteral("geometry")).toByteArray();
    if (geo.isEmpty() || !restoreGeometry(geo)) {
        const QRect avail = screen() ? screen()->availableGeometry() : QRect(0, 0, 1600, 1000);
        const QSize sz(std::min(1500, int(avail.width() * 0.82)), std::min(980, int(avail.height() * 0.85)));
        resize(sz);
        move(avail.center() - QPoint(sz.width() / 2, sz.height() / 2));
    }
    if (!m_vsplit->restoreState(s.value(QStringLiteral("vsplit")).toByteArray()))
        m_vsplit->setSizes({height() * 45 / 100, height() * 55 / 100});
    if (!m_hsplit->restoreState(s.value(QStringLiteral("hsplit")).toByteArray()))
        m_hsplit->setSizes({width() * 76 / 100, width() * 24 / 100});
    const QByteArray cols = s.value(QStringLiteral("columns")).toByteArray();
    if (!cols.isEmpty())
        m_list->horizontalHeader()->restoreState(cols);
    m_list->horizontalHeader()->setSectionResizeMode(CommitModel::ColSubject, QHeaderView::Stretch);
}

void MainWindow::saveSettings()
{
    QSettings& s = settings();
    s.setValue(QStringLiteral("geometry"), saveGeometry());
    s.setValue(QStringLiteral("vsplit"), m_vsplit->saveState());
    s.setValue(QStringLiteral("hsplit"), m_hsplit->saveState());
    s.setValue(QStringLiteral("columns"), m_list->horizontalHeader()->saveState());
    s.setValue(QStringLiteral("scope"), int(m_scope));
    s.setValue(QStringLiteral("firstParent"), m_firstParent);
    s.setValue(QStringLiteral("topoOrder"), m_topoOrder);
    s.setValue(QStringLiteral("theme"), int(m_themeMode));
    s.setValue(QStringLiteral("zoom"), Theme::zoom());
    s.remove(QStringLiteral("fontDelta")); // before zoom levels: 0.5 pt steps
    s.setValue(QStringLiteral("context"), m_context);
    s.setValue(QStringLiteral("ignoreWs"), m_ignoreWs);
    s.setValue(QStringLiteral("sideBySide"), m_sideBySide);
    s.setValue(QStringLiteral("mergeFirstParent"), m_mergeFirstParent);
    s.sync();
}

void MainWindow::applyTheme()
{
    const bool dark = m_themeMode == ThemeMode::System ? Theme::systemPrefersDark() : m_themeMode == ThemeMode::Dark;
    const bool changed = dark != Theme::current().dark;
    if (changed)
        Theme::apply(dark);
    if (changed) {
        for (QWidget* top : QApplication::topLevelWidgets())
            if (auto* w = qobject_cast<MainWindow*>(top))
                w->applyThemeChrome();
    } else {
        applyThemeChrome();
    }
}

void MainWindow::applyThemeChrome()
{
    const bool dark = Theme::current().dark;
    Theme::applyWindowFrame(this);
    for (int i = 0; i < 3; ++i)
        if (m_themeActs[i])
            m_themeActs[i]->setChecked(int(m_themeMode) == i);
    m_themeBtn->setText(QString(QChar(dark ? GSun : GMoon)));
    m_themeBtn->setToolTip(dark ? QStringLiteral("切换到浅色主题") : QStringLiteral("切换到深色主题"));
    refreshGlyphIcons();
    m_list->viewport()->update();
    m_diff->viewport()->update();
    m_files->viewport()->update();
}

void MainWindow::refreshGlyphIcons()
{
    m_searchModeAct->setIcon(glyphIcon(GSearch, Theme::current().dim));
}

// ---------------------------------------------------------------- zoom

void MainWindow::applyZoom(int percent)
{
    const int before = Theme::zoom();
    Theme::setZoom(percent);
    if (Theme::zoom() != before) {
        refreshFonts(before);
        appSettings().setValue(QStringLiteral("zoom"), Theme::zoom()); // kept right away
    }
    showZoomBubble(m_zoomBubble && m_zoomBubble->isVisible() && m_zoomBubble->sticky());
}

void MainWindow::zoomBy(int steps)
{
    int z = Theme::zoom();
    for (int i = 0; i < std::abs(steps); ++i)
        z = Theme::zoomStep(z, steps);
    applyZoom(z);
}

void MainWindow::refreshFonts(int zoomBefore)
{
    QApplication::setFont(Theme::uiFont());
    // widgets polished by the style sheet keep their font until it is applied again
    qApp->setStyleSheet(qApp->styleSheet());
    for (QWidget* tl : QApplication::topLevelWidgets()) // the fonts are global: every window
        if (auto* mw = qobject_cast<MainWindow*>(tl)) {
            mw->zoomChanged(zoomBefore);
            if (mw != this && mw->m_zoomBubble) // it would show the old level
                mw->m_zoomBubble->hide();
        }
}

void MainWindow::showFontDialog()
{
    if (m_fontDialog) {
        m_fontDialog->raise();
        m_fontDialog->activateWindow();
        return;
    }
    auto* d = new FontDialog(this);
    d->setAttribute(Qt::WA_DeleteOnClose);
    connect(d, &QDialog::accepted, this, [this, d] { applyFonts(d->uiFamily(), d->monoFamily()); });
    m_fontDialog = d;
    prepareDialog(d);
    d->open();
}

void MainWindow::applyFonts(const QString& ui, const QString& mono)
{
    Theme::setFontChoice(ui, mono);
    QSettings& s = appSettings();
    const std::pair<QString, QString> keys[] = {{QStringLiteral("uiFont"), Theme::uiChoice()},
                                                {QStringLiteral("monoFont"), Theme::monoChoice()}};
    for (const auto& [key, family] : keys) {
        if (family.isEmpty())
            s.remove(key);
        else
            s.setValue(key, family);
    }
    refreshFonts(Theme::zoom());
}

void MainWindow::zoomChanged(int before)
{
    const QFont f = Theme::uiFont();
    for (QToolButton* b : findChildren<QToolButton*>())
        if (const QVariant pt = b->property("glyphPt"); pt.isValid())
            b->setFont(zoomedIconFont(pt.toReal()));
    // the columns beside the subject keep their share of the text (also when set by hand)
    QHeaderView* hh = m_list->horizontalHeader();
    for (int c : {CommitModel::ColAuthor, CommitModel::ColDate, CommitModel::ColSha})
        hh->resizeSection(c, qRound(hh->sectionSize(c) * qreal(Theme::zoom()) / before));
    m_delegate->updateMetrics(f);
    m_list->verticalHeader()->setDefaultSectionSize(m_delegate->rowHeight());
    m_list->viewport()->update();
    m_diff->refreshMetrics();
    if (m_imageDiff)
        m_imageDiff->refreshMetrics();
    m_files->refreshMetrics();
    fitSearchWidth(m_search);
    updateWindowTitle(); // re-measures the branch chip
    updateZoomButton();
}

void MainWindow::updateZoomButton()
{
    if (!m_zoomBtn)
        return;
    const int z = Theme::zoom();
    m_zoomBtn->setText(QString(QChar(z < 100 ? GZoomOut : GZoomIn)));
    m_zoomBtn->setToolTip(QStringLiteral("缩放：%1%\n点击可放大、缩小或恢复为 100%（Ctrl+0）").arg(z));
    m_zoomBtn->setVisible(z != 100 || (m_zoomBubble && m_zoomBubble->isVisible()));
}

void MainWindow::showZoomBubble(bool sticky)
{
    if (!m_zoomBubble) {
        m_zoomBubble = new ZoomBubble(this);
        connect(m_zoomBubble, &ZoomBubble::zoomRequested, this, [this](int dir) {
            if (dir)
                zoomBy(dir);
            else
                applyZoom(100);
        });
        connect(m_zoomBubble, &ZoomBubble::closed, this, &MainWindow::updateZoomButton);
    }
    m_zoomBtn->show(); // the anchor, also at 100 % while the bubble shows
    m_zoomBtn->parentWidget()->layout()->activate();
    m_zoomBubble->showFor(m_zoomBtn, sticky);
    updateZoomButton();
}

bool MainWindow::zoomEvent(QObject* o, QEvent* e)
{
    const QEvent::Type t = e->type();
    if ((t != QEvent::Wheel && t != QEvent::MouseButtonPress && t != QEvent::Move) || !o->isWidgetType())
        return false;
    QWidget* w = static_cast<QWidget*>(o);
    const bool bubble = m_zoomBubble && m_zoomBubble->isVisible();
    if (t == QEvent::Move) { // the top bar laid out anew (after zooming): the bubble follows its icon
        if (bubble && w == m_zoomBtn)
            m_zoomBubble->place(m_zoomBtn);
        return false;
    }
    if (t == QEvent::MouseButtonPress) {
        auto* me = static_cast<QMouseEvent*>(e);
        if (me->button() == Qt::MiddleButton && (me->modifiers() & Qt::ControlModifier) && w->window() == this) {
            applyZoom(100); // Ctrl + a click of the wheel: back to 100 %
            return true;
        }
        // a click elsewhere closes the bubble; its icon toggles it
        if (bubble && w->window() != m_zoomBubble.data() && w != m_zoomBtn)
            m_zoomBubble->hide();
        return false;
    }
    auto* we = static_cast<QWheelEvent*>(e);
    if (!(we->modifiers() & Qt::ControlModifier) || (w->window() != this && w->window() != m_zoomBubble.data()))
        return false;
    // Ctrl + wheel: a level per notch (120); a touchpad sends smaller steps
    const int dy = we->angleDelta().y();
    if (dy != 0 && (m_wheelZoom > 0) != (dy > 0))
        m_wheelZoom = 0; // turned around
    m_wheelZoom += dy;
    const int steps = m_wheelZoom / 120;
    m_wheelZoom -= steps * 120;
    if (steps)
        zoomBy(steps);
    return true; // not a page scroll as well
}

void MainWindow::updateWindowTitle()
{
    QString t = QDir::toNativeSeparators(m_opts.repo.root); // full path: tells same-named work trees apart
    if (!m_headName.isEmpty())
        t += QStringLiteral(" · ") + (m_detached ? QStringLiteral("分离 HEAD") : m_headName);
    setWindowTitle(t + QStringLiteral(" — gitk-ng"));
    if (m_branchChip) {
        if (m_statusReady && !m_headHash.isEmpty()) {
            // a long branch name is shortened in the middle, so the bar keeps room for the search
            // counter on a small screen; the tooltip has it whole
            const QFontMetrics fm(m_branchChip->font());
            m_branchChip->setText(m_detached ? QStringLiteral("HEAD @ %1").arg(QString::fromLatin1(m_headHash.left(8)))
                                             : fm.elidedText(m_headName, Qt::ElideMiddle, fm.averageCharWidth() * 24));
            m_branchChip->setToolTip(m_detached ? QStringLiteral("当前 HEAD：%1\n点击切换分支").arg(QString::fromLatin1(m_headHash))
                                                : QStringLiteral("当前分支：%1\nHEAD：%2\n点击切换分支").arg(m_headName, QString::fromLatin1(m_headHash)));
            m_branchChip->show();
        } else {
            m_branchChip->hide();
        }
    }
}

void MainWindow::updateScopeButton()
{
    if (!m_scopeBtn)
        return;
    QString t;
    if (previewing()) {
        t = QStringLiteral("预览：") + m_preview.name;
        if (t.size() > 36)
            t = t.left(34) + QStringLiteral("…");
    } else if (!m_opts.revs.isEmpty()) {
        t = QStringLiteral("命令行：") + m_opts.revs.join(QLatin1Char(' '));
        if (t.size() > 36)
            t = t.left(34) + QStringLiteral("…");
    } else {
        switch (m_scope) {
        case Scope::All: t = QStringLiteral("全部引用"); break;
        case Scope::Local: t = QStringLiteral("本地分支"); break;
        case Scope::Head: t = QStringLiteral("当前分支"); break;
        }
    }
    if (m_firstParent)
        t += QStringLiteral(" · 仅第一父");
    m_scopeBtn->setText(t);
}

void MainWindow::updateNavButtons()
{
    if (!m_backBtn)
        return;
    m_backBtn->setEnabled(m_histPos > 0);
    m_fwdBtn->setEnabled(m_histPos >= 0 && m_histPos + 1 < m_history.size());
}

// ---------------------------------------------------------------- loading

QStringList MainWindow::scopeRevs() const
{
    if (previewing()) // the full ref: a tag or file of the same name must not get in the way
        return {(m_preview.remote ? QStringLiteral("refs/remotes/") : QStringLiteral("refs/heads/")) + m_preview.name};
    if (!m_opts.revs.isEmpty())
        return m_opts.revs;
    switch (m_scope) {
    case Scope::All: return {QStringLiteral("--all")};
    case Scope::Local: return {QStringLiteral("--branches"), QStringLiteral("HEAD")};
    case Scope::Head: return {QStringLiteral("HEAD")};
    }
    return {};
}

QStringList MainWindow::logPaths() const
{
    if (!m_pathFilter.isEmpty())
        return {m_pathFilter};
    return m_opts.paths;
}

QStringList MainWindow::logArgs() const
{
    QStringList a{QStringLiteral("log"),
                  QStringLiteral("--no-color"),
                  QStringLiteral("-z"),
                  QStringLiteral("--pretty=format:%m%H%x1f%P%x1f%an%x1f%ae%x1f%at%x1f%s"),
                  QStringLiteral("--parents"),
                  QStringLiteral("--boundary"),
                  m_topoOrder ? QStringLiteral("--topo-order") : QStringLiteral("--date-order")};
    if (m_firstParent)
        a << QStringLiteral("--first-parent");
    a << scopeRevs();
    a << QStringLiteral("--");
    a << logPaths();
    return a;
}

void MainWindow::reload(bool keepSelection)
{
    if (keepSelection && m_list) {
        const int row = currentRow();
        if (row >= 0) {
            m_pendingSelect = m_model->at(row).hash;
            m_restoreTop = m_list->verticalScrollBar()->value();
        }
        m_userMoved = false;
    }
    if (m_logLoader) {
        m_logLoader->abandon();
        m_logLoader = nullptr;
    }
    Git::cancel(m_checkProc);
    Git::cancel(m_searchProc);
    m_searchBusy = false;
    m_bodySearchBusy = false;
    const int gen = ++m_loadGen;
    m_clearOnFirstBatch = m_model->count() > 0;
    if (!m_clearOnFirstBatch)
        m_model->clear();
    m_model->setFirstParentOnly(m_firstParent);
    m_loadedCount = 0;
    m_firstBatchMs = m_firstPaintMs = -1;
    m_loading = true;
    m_logDone = false;
    m_refsReady = false;
    m_statusReady = false;
    m_loadClock.start();

    auto* loader = new LogLoader(logArgs(), m_dir, this);
    m_logLoader = loader;
    connect(loader, &LogLoader::batchReady, this, [this, gen](RawBatch b) {
        if (gen == m_loadGen)
            onBatch(b);
    });
    connect(loader, &LogLoader::finished, this, [this, gen](bool ok, const QString& e, int n) {
        if (gen == m_loadGen)
            onLogFinished(ok, e, n);
    });
    loader->start();
    loadRefs();
    loadStatus(false);
    if (m_search && !m_search->text().trimmed().isEmpty())
        runSearch(false);
    if (m_status)
        setBaseStatus(QStringLiteral("正在加载…"));
}

void MainWindow::clearForReload()
{
    m_clearOnFirstBatch = false;
    m_model->clear();
    m_model->setFirstParentOnly(m_firstParent);
    if (m_statusReady) // previewing another branch: the work tree's changes don't belong there
        m_model->setLocalChanges(previewing() ? QByteArray() : m_headHash, m_hasStaged, m_hasUnstaged);
    if (m_refsReady)
        applyRefs();
    if (m_model->search().mode != SearchSpec::None)
        m_model->setSearch(m_model->search());
}

void MainWindow::onBatch(const RawBatch& batch)
{
    if (m_clearOnFirstBatch)
        clearForReload();
    m_model->appendBatch(*batch);
    m_loadedCount += int(batch->size());
    if (m_firstBatchMs < 0) {
        m_firstBatchMs = m_loadClock.elapsed();
        traceMark("first_batch_ui");
    }
    trySelectPending();
    setBaseStatus(QStringLiteral("正在加载… 已读取 %L1 个提交").arg(m_loadedCount));
}

void MainWindow::onLogFinished(bool ok, const QString& err, int count)
{
    if (m_clearOnFirstBatch)
        clearForReload();
    m_loading = false;
    m_logDone = true;
    m_loadMs = m_loadClock.elapsed();
    m_model->finishLoading();
    if (!ok) {
        QString e = err.isEmpty() ? QStringLiteral("git log 失败") : err;
        if (count == 0 && (e.contains(QLatin1String("does not have any commits")) || e.contains(QLatin1String("unknown revision"))))
            e = QStringLiteral("当前分支还没有任何提交");
        setBaseStatus(QStringLiteral("加载失败：") + e.section(QLatin1Char('\n'), 0, 0));
        if (m_model->count() == 0)
            m_diff->setMessage(QStringLiteral("无法读取提交历史\n\n") + e);
    } else {
        setBaseStatus(count ? QStringLiteral("共 %L1 个提交").arg(count) : QStringLiteral("没有可显示的提交"));
        if (m_model->count() == 0)
            m_diff->setMessage(QStringLiteral("没有可显示的提交"));
    }
    if (!m_pendingSelect.isEmpty() && m_model->rowOf(m_pendingSelect) < 0) {
        m_pendingSelect.clear();
        m_restoreTop = -1;
    }
    if (m_statusReady)
        fallbackSelect();
    updatePerf();
    if (m_initialLoad) {
        m_initialLoad = false;
        const int n = count;
        QTimer::singleShot(m_opts.quitAfterLoad ? 60 : 0, this, [this, n] {
            writeTrace(n);
            if (m_opts.quitAfterLoad)
                close();
        });
        // Pay the one-off font database population while the user is still reading the
        // first screen, instead of when the first emoji / rare glyph scrolls into view.
        if (!m_opts.quitAfterLoad)
            QTimer::singleShot(1500, this, [] { Theme::warmUpFontFallbacks(); });
    }
    if (m_watcher)
        setupWatcher();
}

void MainWindow::updatePerf()
{
    if (!m_perf)
        return;
    QStringList parts;
    if (m_firstPaintSinceStart >= 0)
        parts << QStringLiteral("启动→首屏 %1 ms").arg(m_firstPaintSinceStart);
    if (m_logDone && m_loadMs >= 0)
        parts << QStringLiteral("%L1 个提交 · 读取 %2 ms").arg(m_model->count() - m_model->pseudoCount()).arg(m_loadMs);
    m_perf->setText(parts.join(QStringLiteral("  ·  ")));
}

void MainWindow::writeTrace(int count)
{
    const QString path = qEnvironmentVariable("GITK_NG_TRACE");
    if (path.isEmpty())
        return;
    QFile f(path);
    if (!f.open(QIODevice::Append | QIODevice::Text))
        return;
    QTextStream ts(&f);
    ts << "repo=" << m_opts.repo.root << " commits=" << count << " first_batch_ms=" << m_firstBatchMs
       << " first_paint_ms=" << m_firstPaintMs << " first_paint_since_start_ms=" << m_firstPaintSinceStart
       << " loaded_since_start_ms=" << msSinceProcessStart();
    QMutexLocker lock(&g_traceLock);
    if (!g_traceMarks.isEmpty())
        ts << "  [" << g_traceMarks.join(QLatin1Char(' ')) << "]";
    g_traceMarks.clear();
    ts << "\n";
}

void MainWindow::setBaseStatus(const QString& s)
{
    m_baseStatus = s;
    if (m_status && !m_flashTimer.isActive())
        m_status->setFullText(s);
}

void MainWindow::flashStatus(const QString& msg)
{
    m_status->setFullText(msg);
    m_flashTimer.start();
}

void MainWindow::loadRefs()
{
    Git::cancel(m_refsProc);
    const int gen = m_loadGen;
    m_refsProc = Git::runAsync({QStringLiteral("for-each-ref"), QString::fromLatin1(kRefFormat)}, m_dir, this,
                               [this, gen](const Git::Result& r) {
                                   if (gen != m_loadGen)
                                       return;
                                   m_refsRaw = r.ok() ? r.out : QByteArray();
                                   m_refsReady = true;
                                   if (!m_clearOnFirstBatch)
                                       applyRefs();
                               });
}

void MainWindow::applyRefs()
{
    QHash<QByteArray, QVector<RefInfo>> refs;
    struct RemoteRef {
        QByteArray hash;
        QString remote, branch;
    };
    std::vector<RemoteRef> remotes;
    QHash<QString, QByteArray> localAt;
    for (const QByteArray& line : m_refsRaw.split('\n')) {
        const QList<QByteArray> f = line.split('\t');
        if (f.size() < 4)
            continue;
        const QByteArray hash = f[1].isEmpty() ? f[0] : f[1];
        const QString name = QString::fromUtf8(f[3]);
        RefInfo ri;
        if (name.startsWith(QLatin1String("refs/heads/"))) {
            ri.kind = RefInfo::Local;
            ri.name = name.mid(11);
            ri.current = f[2] == "*";
            localAt.insert(ri.name, hash);
        } else if (name.startsWith(QLatin1String("refs/remotes/"))) {
            const QString rn = name.mid(13);
            if (rn.endsWith(QLatin1String("/HEAD")))
                continue;
            const int slash = int(rn.indexOf(QLatin1Char('/')));
            remotes.push_back({hash, slash > 0 ? rn.left(slash) : rn, slash > 0 ? rn.mid(slash + 1) : QString()});
            continue;
        } else if (name.startsWith(QLatin1String("refs/tags/"))) {
            ri.kind = RefInfo::Tag;
            ri.name = name.mid(10);
        } else if (name == QLatin1String("refs/stash")) {
            ri.kind = RefInfo::Stash;
            ri.name = QStringLiteral("stash");
        } else {
            ri.kind = RefInfo::Other;
            ri.name = name.mid(5);
        }
        refs[hash].push_back(ri);
    }
    for (const RemoteRef& rr : remotes) {
        bool merged = false;
        if (!rr.branch.isEmpty() && localAt.value(rr.branch) == rr.hash) {
            for (RefInfo& ri : refs[rr.hash]) {
                if (ri.kind == RefInfo::Local && ri.name == rr.branch) {
                    ri.remotes << rr.remote;
                    merged = true;
                    break;
                }
            }
        }
        if (!merged) {
            RefInfo ri;
            ri.kind = RefInfo::Remote;
            ri.name = rr.branch.isEmpty() ? rr.remote : rr.remote + QLatin1Char('/') + rr.branch;
            refs[rr.hash].push_back(ri);
        }
    }
    if (m_detached && !m_headHash.isEmpty()) {
        RefInfo ri;
        ri.kind = RefInfo::DetachedHead;
        ri.name = QStringLiteral("HEAD");
        ri.current = true;
        refs[m_headHash].push_back(ri);
    }
    auto rank = [](const RefInfo& r) {
        if (r.kind == RefInfo::DetachedHead)
            return 0;
        switch (r.kind) {
        case RefInfo::Local: return r.current ? 0 : 1;
        case RefInfo::Remote: return 2;
        case RefInfo::Tag: return 3;
        case RefInfo::Stash: return 4;
        default: return 5;
        }
    };
    for (auto it = refs.begin(); it != refs.end(); ++it)
        std::stable_sort(it->begin(), it->end(), [&](const RefInfo& a, const RefInfo& b) { return rank(a) < rank(b); });
    m_model->setRefs(std::move(refs));
    if (m_model->search().mode == SearchSpec::Text)
        m_model->setSearch(m_model->search());
}

void MainWindow::loadStatus(bool fromCheck)
{
    Git::cancel(m_statusProc);
    const int gen = m_loadGen;
    m_statusProc = Git::runAsync(
        {QStringLiteral("status"), QStringLiteral("--porcelain=v2"), QStringLiteral("--branch"),
         QStringLiteral("--untracked-files=no"), QStringLiteral("--ignore-submodules=dirty")},
        m_dir, this, [this, gen, fromCheck](const Git::Result& r) {
            if (gen != m_loadGen)
                return;
            QByteArray oid;
            QString head;
            bool staged = false, unstaged = false;
            auto applyStatus = [this, gen, fromCheck](const QByteArray& oid, const QString& head, bool staged, bool unstaged) {
                if (gen != m_loadGen)
                    return;
                const bool wasReady = m_statusReady;
                const bool headMoved = wasReady && oid != m_headHash;
                const bool detached = head == QLatin1String("(detached)");
                const bool detachChanged = detached != m_detached || headMoved;
                m_headHash = oid;
                m_headName = head;
                m_detached = detached;
                m_hasStaged = staged;
                m_hasUnstaged = unstaged;
                m_statusReady = true;
                if (previewing() && !m_preview.remote && !detached && head == m_preview.name) {
                    exitBranchPreview(true);
                    return;
                }
                if (m_list)
                    m_list->setHeadHash(oid);
                if (!m_clearOnFirstBatch) {
                    m_model->setLocalChanges(previewing() ? QByteArray() : oid, staged, unstaged);
                    if (m_refsReady && detachChanged)
                        applyRefs();
                }
                if (m_list)
                    m_list->viewport()->update();
                updateWindowTitle();
                if (previewing()) // names the branch the work tree is on
                    updatePreviewBar();
                if (headMoved && m_logDone && !oid.isEmpty() && m_model->rowOf(oid) < 0) {
                    reload(true);
                    return;
                }
                trySelectPending();
                if (m_logDone)
                    fallbackSelect();
                const int row = currentRow();
                if (fromCheck && row >= 0 && m_model->at(row).isPseudo()) {
                    m_shownKey.clear();
                    requestDiffForCurrent();
                }
            };
            if (r.ok()) {
                for (const QByteArray& line : r.out.split('\n')) {
                    if (line.startsWith("# branch.oid ")) {
                        oid = line.mid(13).trimmed();
                        if (oid.startsWith('('))
                            oid.clear();
                    } else if (line.startsWith("# branch.head ")) {
                        head = QString::fromUtf8(line.mid(14).trimmed());
                    } else if ((line.startsWith("1 ") || line.startsWith("2 ")) && line.size() > 4) {
                        if (line[2] != '.')
                            staged = true;
                        if (line[3] != '.')
                            unstaged = true;
                    } else if (line.startsWith("u ")) {
                        staged = unstaged = true;
                    }
                }
                applyStatus(oid, head, staged, unstaged);
            } else {
                // bare repository or other failure: resolve HEAD asynchronously without blocking UI
                m_statusProc = Git::runAsync({QStringLiteral("rev-parse"), QStringLiteral("--verify"), QStringLiteral("-q"), QStringLiteral("HEAD")},
                                             m_dir, this, [this, gen, applyStatus](const Git::Result& h) {
                                                 if (gen != m_loadGen)
                                                     return;
                                                 const QByteArray headOid = h.ok() ? h.out.trimmed() : QByteArray();
                                                 m_statusProc = Git::runAsync(
                                                     {QStringLiteral("symbolic-ref"), QStringLiteral("-q"), QStringLiteral("--short"), QStringLiteral("HEAD")},
                                                     m_dir, this, [gen, headOid, applyStatus](const Git::Result& s) {
                                                         const QString headName = s.ok() ? QString::fromUtf8(s.out.trimmed()) : QStringLiteral("(detached)");
                                                         applyStatus(headOid, headName, false, false);
                                                     });
                                             });
            }
        });
}

int MainWindow::currentRow() const
{
    if (!m_list)
        return -1;
    const QModelIndex idx = m_list->currentIndex();
    return idx.isValid() && idx.row() < m_model->count() ? idx.row() : -1;
}

void MainWindow::trySelectPending()
{
    if (m_userMoved || !m_list || m_clearOnFirstBatch)
        return;
    QByteArray target = m_pendingSelect;
    if (target.isEmpty()) {
        if (m_waitSelectRev || currentRow() >= 0 || !m_statusReady)
            return;
        target = m_headHash;
        if (target.isEmpty())
            return;
    }
    const int row = m_model->rowOf(target);
    if (row < 0)
        return;
    m_pendingSelect.clear();
    m_programmatic = true;
    if (m_restoreTop >= 0) {
        selectRow(row, false);
        m_list->verticalScrollBar()->setValue(m_restoreTop);
        m_restoreTop = -1;
    } else {
        selectRow(row, true);
    }
    m_programmatic = false;
}

void MainWindow::fallbackSelect()
{
    if (m_userMoved || m_waitSelectRev || currentRow() >= 0 || m_model->count() == 0)
        return;
    if (!m_pendingSelect.isEmpty() && m_model->rowOf(m_pendingSelect) >= 0)
        return trySelectPending();
    m_pendingSelect.clear();
    if (!m_headHash.isEmpty() && m_model->rowOf(m_headHash) >= 0) {
        trySelectPending();
        return;
    }
    m_programmatic = true;
    selectRow(std::min(m_model->pseudoCount(), m_model->count() - 1), false);
    m_programmatic = false;
}

void MainWindow::scheduleCheck(int delayMs)
{
    m_checkTimer.start(delayMs);
}

void MainWindow::checkForChanges()
{
    if (m_loading || writeBusy()) {
        m_checkTimer.start(400);
        return;
    }
    const int gen = m_loadGen;
    Git::cancel(m_checkProc);
    m_checkProc = Git::runAsync({QStringLiteral("for-each-ref"), QString::fromLatin1(kRefFormat)}, m_dir, this,
                                [this, gen](const Git::Result& r) {
                                    if (!r.ok() || gen != m_loadGen || m_loading || writeBusy())
                                        return;
                                    if (r.out != m_refsRaw)
                                        reload(true);
                                    else
                                        loadStatus(true);
                                });
}

void MainWindow::setupWatcher()
{
    if (!m_opts.repo.valid())
        return;
#ifdef Q_OS_WIN
    delete m_winWatcher;
    m_winWatcher = new WinDirWatcher(m_opts.repo.gitDir, m_opts.repo.commonDir, [this] {
        QMetaObject::invokeMethod(this, [this] { scheduleCheck(); }, Qt::QueuedConnection);
    });
#else
    if (!m_watcher) {
        m_watcher = new QFileSystemWatcher(this);
        connect(m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] { scheduleCheck(); });
        connect(m_watcher, &QFileSystemWatcher::fileChanged, this, [this] { scheduleCheck(); });
    } else {
        const QStringList old = m_watcher->directories() + m_watcher->files();
        if (!old.isEmpty())
            m_watcher->removePaths(old);
    }
    const QString g = m_opts.repo.gitDir, c = m_opts.repo.commonDir;
    QStringList dirs{g};
    if (c != g)
        dirs << c;
    int budget = 256;
    for (const char* sub : {"refs/heads", "refs/tags", "refs/remotes"}) {
        const QString d = c + QLatin1Char('/') + QLatin1String(sub);
        if (!QFileInfo(d).isDir())
            continue;
        dirs << d;
        QDirIterator it(d, QDir::Dirs | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext() && budget-- > 0)
            dirs << it.next();
    }
    m_watcher->addPaths(dirs);
#endif
}

// ---------------------------------------------------------------- events

void MainWindow::closeEvent(QCloseEvent* e)
{
    if (!m_opts.quitAfterLoad && (pullIntegrating() || m_writeOps > 0)) {
        if (!confirm(QStringLiteral("Git 操作正在进行"),
                     QStringLiteral("当前有 Git 写操作或变基正在执行，强行关闭窗口可能会让仓库停在半途状态。\n\n确定仍要关闭窗口？"),
                     true)) {
            e->ignore();
            return;
        }
    }
    if (!m_opts.quitAfterLoad)
        saveSettings();
    if (m_logLoader)
        m_logLoader->cancel();
    if (m_loader)
        m_loader->cancel();
    if (m_blobs)
        m_blobs->cancel();
    QMainWindow::closeEvent(e);
}

bool MainWindow::event(QEvent* e)
{
    if (m_zoomBubble && m_zoomBubble->isVisible()) {
        switch (e->type()) {
        case QEvent::Move:
        case QEvent::Hide:
            m_zoomBubble->hide();
            break;
        case QEvent::Resize:
            m_zoomBubble->place(m_zoomBtn);
            break;
        case QEvent::WindowDeactivate: // another window came up: not the bubble itself
            QTimer::singleShot(0, this, [this] {
                const QWidget* a = QApplication::activeWindow();
                if (m_zoomBubble && a != this && a != m_zoomBubble.data())
                    m_zoomBubble->hide();
            });
            break;
        default:
            break;
        }
    }
    if (e->type() == QEvent::WindowActivate && !m_initialLoad) {
        const qint64 now = m_uptime.elapsed();
        if (now - m_lastActivateCheck > 1500) {
            m_lastActivateCheck = now;
            scheduleCheck(60);
        }
    }
    return QMainWindow::event(e);
}

bool MainWindow::nativeEvent(const QByteArray& type, void* message, qintptr* result)
{
#ifdef Q_OS_WIN
    const MSG* msg = static_cast<const MSG*>(message);
    if (msg->message == kActivateMessage) {
        activateFromOtherInstance();
        *result = 1;
        return true;
    }
#endif
    return QMainWindow::nativeEvent(type, message, result);
}

void MainWindow::activateFromOtherInstance()
{
    if (isMinimized())
        showNormal();
    raise();
    activateWindow();
    scheduleCheck(0);
}

bool MainWindow::eventFilter(QObject* o, QEvent* e)
{
    if (!m_list || !m_diff || !m_files) // still building the UI
        return QMainWindow::eventFilter(o, e);
    const QEvent::Type t = e->type();
    if (t == QEvent::MouseButtonPress) {
        auto* me = static_cast<QMouseEvent*>(e);
        if (me->button() == Qt::BackButton) {
            navigateHistory(-1);
            return true;
        }
        if (me->button() == Qt::ForwardButton) {
            navigateHistory(1);
            return true;
        }
        if (o == m_list->viewport())
            m_userMoved = true;
    }
    if (o == m_list->viewport() && t == QEvent::Paint && m_firstPaintMs < 0 && m_model->count() > 0) {
        m_firstPaintMs = m_loadClock.isValid() ? m_loadClock.elapsed() : 0;
        if (m_firstPaintSinceStart < 0)
            m_firstPaintSinceStart = msSinceProcessStart();
        QTimer::singleShot(0, this, &MainWindow::updatePerf);
    }
    if (o == m_list && t == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(e);
        m_userMoved = true;
        if (ke->key() == Qt::Key_Space || ke->key() == Qt::Key_Backspace) {
            if (!blobShown()) { // (the text diff is hidden behind a picture: nothing to page through)
                const bool up = ke->key() == Qt::Key_Backspace || (ke->modifiers() & Qt::ShiftModifier);
                m_diff->verticalScrollBar()->triggerAction(up ? QAbstractSlider::SliderPageStepSub : QAbstractSlider::SliderPageStepAdd);
            }
            return true;
        }
        if (ke->matches(QKeySequence::Copy)) {
            QStringList hs;
            const QModelIndexList rows = m_list->selectionModel()->selectedRows();
            for (const QModelIndex& i : rows)
                if (!m_model->at(i.row()).isPseudo())
                    hs << QString::fromLatin1(m_model->at(i.row()).hash);
            if (!hs.isEmpty())
                copyText(hs.join(QLatin1Char('\n')), QStringLiteral("SHA"));
            return true;
        }
    }
    if (o == m_search && t == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(e);
        if (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) {
            if (m_searchTimer.isActive() || m_model->search().mode == SearchSpec::None) {
                m_searchTimer.stop();
                runSearch();
            } else {
                findNext(!(ke->modifiers() & Qt::ShiftModifier));
            }
            return true;
        }
        if (ke->key() == Qt::Key_Escape) {
            if (!m_search->text().isEmpty())
                m_search->clear();
            else
                m_list->setFocus();
            return true;
        }
        if (ke->key() == Qt::Key_Down && !m_search->text().isEmpty()) {
            findNext(true);
            return true;
        }
        if (ke->key() == Qt::Key_Up && !m_search->text().isEmpty()) {
            findNext(false);
            return true;
        }
    }
    return QMainWindow::eventFilter(o, e);
}

// ---------------------------------------------------------------- selection / diff

void MainWindow::selectRow(int row, bool center)
{
    if (row < 0 || row >= m_model->count())
        return;
    const QModelIndex idx = m_model->index(row, 0);
    m_list->selectionModel()->setCurrentIndex(idx, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    const QRect vr = m_list->visualRect(idx);
    const bool visible = vr.isValid() && m_list->viewport()->rect().contains(vr);
    m_list->scrollTo(idx, center && !visible ? QAbstractItemView::PositionAtCenter : QAbstractItemView::EnsureVisible);
}

bool MainWindow::selectHash(const QByteArray& hash)
{
    const int row = m_model->rowOf(hash);
    if (row < 0) {
        flashStatus(QStringLiteral("提交 %1 不在当前视图中").arg(shortHash(hash)));
        return false;
    }
    m_userMoved = true;
    selectRow(row, true);
    return true;
}

void MainWindow::navigateHistory(int delta)
{
    if (delta == 0)
        return;
    const int step = delta > 0 ? 1 : -1;
    int pos = m_histPos + step;
    while (pos >= 0 && pos < m_history.size()) {
        const QByteArray h = m_history[pos];
        if (m_model->rowOf(h) >= 0) {
            m_histPos = pos;
            m_navigating = true;
            selectHash(h);
            m_navigating = false;
            updateNavButtons();
            return;
        }
        pos += step;
    }
    const int next = m_histPos + step;
    if (next >= 0 && next < m_history.size()) {
        const QByteArray h = m_history[next];
        const QString name = h == "::unstaged" ? QStringLiteral("未暂存修改")
                           : h == "::staged"   ? QStringLiteral("已暂存修改")
                                               : QStringLiteral("提交 ") + shortHash(h);
        flashStatus(QStringLiteral("%1 不在当前视图中").arg(name));
    }
}

void MainWindow::onCurrentRowChanged()
{
    const int row = currentRow();
    m_hitFromEnd = false;
    updateMatchLabel();
    if (row < 0)
        return;
    m_fileOnly.clear();
    m_keepFileList = false;
    m_pendingScrollFile = -1;
    const CommitInfo& ci = m_model->at(row);
    const QByteArray h = ci.hash;
    if (!m_navigating && !m_programmatic && !ci.isPseudo() && (m_histPos < 0 || m_history.value(m_histPos) != h)) {
        m_history.resize(m_histPos + 1);
        m_history.push_back(h);
        if (m_history.size() > 300)
            m_history.remove(0, m_history.size() - 300);
        m_histPos = int(m_history.size()) - 1;
    }
    updateNavButtons();
    m_diffTimer.start();
}

DiffRequest MainWindow::requestForRow(int row) const
{
    const CommitInfo& c = m_model->at(row);
    DiffRequest r;
    if (c.flags & CfUnstaged) {
        r.kind = DiffRequest::Unstaged;
    } else if (c.flags & CfStaged) {
        r.kind = DiffRequest::Staged;
    } else {
        r.kind = DiffRequest::Commit;
        r.hash = c.hash;
        r.firstParent = m_mergeFirstParent && (c.flags & CfMerge);
    }
    r.context = m_context;
    r.ignoreWs = m_ignoreWs;
    r.path = m_fileOnly;
    return r;
}

// What the two versions of a file in a diff depend on: the versions compared (not the path,
// the context lines or -w).
static QString blobContext(const DiffRequest& r)
{
    return QStringLiteral("%1 %2 %3").arg(int(r.kind)).arg(QString::fromLatin1(r.hash), QString::fromLatin1(r.base));
}

void MainWindow::scheduleDiffLoadingPlaceholder(const QString& key)
{
    if (m_shownKey == key)
        return;
    QTimer::singleShot(220, this, [this, key] {
        if (m_curKey == key && m_shownKey != key) {
            m_diff->setMessage(QStringLiteral("正在加载差异…"));
            if (!m_keepFileList)
                m_files->setFiles({});
        }
    });
}

void MainWindow::requestDiffForCurrent()
{
    const int row = currentRow();
    if (row < 0)
        return;
    const DiffRequest r = requestForRow(row);
    const QString key = r.key();
    if (blobShown() && blobContext(r) != m_blobCtx) // another commit: its text diff
        showTextDiff();
    m_curReq = r;
    m_curKey = key;
    if (key == m_shownKey) {
        m_hitFromEnd = false;
        return;
    }
    m_loader->request(r);
    scheduleDiffLoadingPlaceholder(key);
}

void MainWindow::refreshActiveDiff()
{
    if (m_curReq.kind == DiffRequest::Range) {
        m_diffTimer.stop();
        DiffRequest r = m_curReq;
        r.context = m_context;
        r.ignoreWs = m_ignoreWs;
        r.path = m_fileOnly;
        const QString key = r.key();
        m_curReq = r;
        m_curKey = key;
        if (key == m_shownKey) {
            m_hitFromEnd = false;
            return;
        }
        m_loader->request(r);
        scheduleDiffLoadingPlaceholder(key);
        return;
    }
    requestDiffForCurrent();
}

void MainWindow::showRangeDiff(const QByteArray& base, const QByteArray& hash, const RangeNames& names)
{
    m_diffTimer.stop();
    m_pendingScrollFile = -1;
    DiffRequest r;
    r.kind = DiffRequest::Range;
    r.base = base;
    r.hash = hash;
    r.context = m_context;
    r.ignoreWs = m_ignoreWs;
    m_rangeNames = names; // before the request: a cached diff is delivered at once
    m_fileOnly.clear();
    m_keepFileList = false;
    showTextDiff();
    m_curReq = r;
    const QString key = r.key();
    m_curKey = key;
    m_loader->request(r);
    scheduleDiffLoadingPlaceholder(key);
}

bool MainWindow::rangeNamed(const DiffRequest& r) const
{
    return r.kind == DiffRequest::Range && !m_rangeNames.oldName.isEmpty() && r.base == m_rangeNames.oldHash &&
           r.hash == m_rangeNames.newHash;
}

void MainWindow::onDiffLoaded(const DiffResultPtr& r)
{
    if (r->req.key() != m_curKey)
        return;
    m_shownKey = m_curKey;
    m_shownResult = r;
    if (blobShown() && blobContext(r->req) != m_blobCtx) // a picture of some other diff
        showTextDiff();
    if (!r->error.isEmpty()) {
        m_diff->setMessage(QStringLiteral("无法加载差异\n\n") + r->error);
        if (!m_keepFileList)
            m_files->setFiles({});
        updateDiffBar(nullptr);
        return;
    }
    std::vector<DiffLine> lines;
    QStringList links;
    const int off = buildDocument(*r, lines, links);
    std::vector<FileEntry> files = r->diff.files;
    for (FileEntry& f : files)
        if (f.line >= 0)
            f.line += off;
    const bool singleFile = !r->req.path.isEmpty();
    if (!(m_keepFileList && singleFile))
        m_files->setFiles(files);
    m_diff->setContent(std::move(lines), std::move(files), std::move(links));
    // the search keywords; scroll to the first one unless a file was asked for
    applySearchHighlight(m_pendingScrollFile < 0 && !(singleFile && m_keepFileList));
    if (m_pendingScrollFile >= 0) {
        m_diff->scrollToFile(m_pendingScrollFile);
        m_files->setCurrentFile(m_pendingScrollFile);
        m_pendingScrollFile = -1;
    } else if (singleFile && m_keepFileList) {
        for (int i = 0; i < m_files->fileModel()->count(); ++i)
            if (m_files->fileModel()->at(i).path == r->req.path)
                m_files->setCurrentFile(i);
        m_diff->scrollToFile(0);
    }
    updateDiffBar(r.get());

    // the local changes read again (the work tree changed): so is the picture shown of one
    if (blobShown() && blobContext(r->req) == m_blobCtx &&
        (r->req.kind == DiffRequest::Unstaged || r->req.kind == DiffRequest::Staged)) {
        const auto it = std::find_if(r->diff.files.begin(), r->diff.files.end(), [this](const FileEntry& f) { return f.path == m_blobPath; });
        if (it != r->diff.files.end()) {
            // the list was filled again: the file shown stays the current one
            for (int i = 0; i < m_files->fileModel()->count(); ++i)
                if (m_files->fileModel()->at(i).path == m_blobPath)
                    m_files->setCurrentFile(i);
            showBlobDiff(*it, true);
        } else if (r->req.path.isEmpty())
            showTextDiff(); // no longer changed
    }

    // prefetch the neighbours so arrow-key browsing is instant
    if (r->req.kind == DiffRequest::Commit && !singleFile) {
        const int row = currentRow();
        for (int d : {1, -1}) {
            const int n = row + d;
            if (row >= 0 && n >= 0 && n < m_model->count() && !m_model->at(n).isPseudo()) {
                DiffRequest pr = requestForRow(n);
                pr.path.clear();
                m_loader->prefetch(pr);
            }
        }
    }
}

void MainWindow::updateDiffBar(const DiffResult* r)
{
    const int row = currentRow();
    const bool merge = row >= 0 && (m_model->at(row).flags & CfMerge) && m_curReq.kind == DiffRequest::Commit;
    m_mergeBtn->setVisible(merge);
    if (!r) {
        m_diffTitle->clear();
        m_filesTitle->setText(QStringLiteral("文件"));
        return;
    }
    const Theme& t = Theme::current();
    QString title;
    switch (r->req.kind) {
    case DiffRequest::Commit: title = QStringLiteral("提交 <b>%1</b>").arg(shortHash(r->req.hash)); break;
    case DiffRequest::Unstaged: title = QStringLiteral("<b>未暂存的修改</b>"); break;
    case DiffRequest::Staged: title = QStringLiteral("<b>已暂存的修改</b>"); break;
    case DiffRequest::Range:
        if (rangeNamed(r->req)) {
            // the bar must not grow with long names: shortened in the middle (the document has them whole)
            auto brief = [](const QString& n) { return (n.size() > 32 ? n.left(14) + QChar(0x2026) + n.right(15) : n).toHtmlEscaped(); };
            title = QStringLiteral("<b>%1</b> → <b>%2</b>").arg(brief(m_rangeNames.oldName), brief(m_rangeNames.newName));
        } else
            title = QStringLiteral("<b>%1</b> → <b>%2</b>")
                        .arg(shortHash(r->req.base), r->req.hash.isEmpty() ? QStringLiteral("工作区") : shortHash(r->req.hash));
        break;
    }
    title += QStringLiteral("&nbsp;&nbsp;<span style='color:%1'>%2 个文件</span>&nbsp;&nbsp;<span style='color:%3'>+%4</span>&nbsp;<span style='color:%5'>−%6</span>")
                 .arg(t.dim.name())
                 .arg(r->diff.files.size())
                 .arg(t.addFg.name())
                 .arg(r->diff.adds)
                 .arg(t.delFg.name())
                 .arg(r->diff.dels);
    title += QStringLiteral("&nbsp;&nbsp;<span style='color:%1'>%2 ms</span>").arg(t.faint.name()).arg(r->elapsedMs);
    m_diffTitle->setText(title);
    m_filesTitle->setText(QStringLiteral("文件 · %1").arg(m_files->fileModel()->count()));
}

int MainWindow::buildDocument(const DiffResult& r, std::vector<DiffLine>& out, QStringList& links)
{
    auto add = [&](quint8 kind, const QString& text, const QString& label = QString(), QVector<DiffSpan> spans = {}) {
        DiffLine l;
        l.kind = kind;
        l.text = text;
        l.label = label;
        l.spans = std::move(spans);
        l.cols = visualColumns(text);
        out.push_back(std::move(l));
    };
    auto addLink = [&](const QString& target) {
        links << target;
        return int(links.size()) - 1;
    };
    // `name`: the branch the commit is the tip of, in front of it
    auto commitLine = [&](const QString& label, const QByteArray& hash, const QString& name = QString()) {
        const QString sh = shortHash(hash);
        QString text;
        QVector<DiffSpan> spans;
        if (!name.isEmpty()) {
            spans.push_back({0, int(name.size()), SsAccent, -1});
            text = name + QStringLiteral("    ");
        }
        spans.push_back({int(text.size()), int(sh.size()), SsLink, addLink(QStringLiteral("commit:") + QString::fromLatin1(hash))});
        text += sh;
        const int row = m_model->rowOf(hash);
        if (row >= 0) {
            const QString subj = m_model->at(row).subject;
            text += QStringLiteral("  ");
            spans.push_back({int(text.size()), int(subj.size()), SsDim, -1});
            text += subj;
        }
        add(LkField, text, label, spans);
    };
    auto personLine = [&](const QString& label, const QString& name, const QString& email, qint64 time) {
        QString text = name;
        QVector<DiffSpan> spans;
        if (!email.isEmpty()) {
            const QString e = QStringLiteral(" <") + email + QStringLiteral(">");
            spans.push_back({int(text.size()), int(e.size()), SsDim, -1});
            text += e;
        }
        if (time) {
            const QString d = QStringLiteral("    ") + fullDate(time) + QStringLiteral("（") + relTime(time) + QStringLiteral("）");
            spans.push_back({int(text.size()), int(d.size()), SsDim, -1});
            text += d;
        }
        add(LkField, text, label, spans);
    };
    auto summary = [&] {
        const ParsedDiff& d = r.diff;
        if (d.files.empty()) {
            add(LkInfo, QStringLiteral("没有文件改动"));
            return;
        }
        QString text = QStringLiteral("%1 个文件有改动").arg(d.files.size());
        QVector<DiffSpan> spans;
        const QString a = QStringLiteral("+%1").arg(d.adds), dl = QStringLiteral("−%1").arg(d.dels);
        text += QStringLiteral("    ");
        spans.push_back({int(text.size()), int(a.size()), SsAdd, -1});
        text += a;
        text += QStringLiteral("  ");
        spans.push_back({int(text.size()), int(dl.size()), SsDel, -1});
        text += dl;
        add(LkInfo, text, QString(), spans);
    };
    auto notice = [&](const QString& text, const QString& linkText = QString(), const QString& target = QString()) {
        QString t = text;
        QVector<DiffSpan> spans;
        if (!linkText.isEmpty()) {
            t += QStringLiteral("  ");
            spans.push_back({int(t.size()), int(linkText.size()), SsLink, addLink(target)});
            t += linkText;
        }
        add(LkNotice, t, QString(), spans);
    };
    // References, one labelled line per kind (branches / remotes / tags / other). Groups longer
    // than fold + 1 show `fold` names and an expand link; expanded groups wrap to the pane width.
    auto refLines = [&](const QVector<RefInfo>& refs, int fold) {
        struct Item {
            QString name;
            quint8 style;   // badge style (SsRef*)
            QString suffix; // dimmed note after the badge ("当前")
        };
        struct Group {
            QString label;
            QVector<Item> items;
        };
        Group groups[4] = {{QStringLiteral("分支"), {}}, {QStringLiteral("远程"), {}}, {QStringLiteral("标签"), {}}, {QStringLiteral("其他"), {}}};
        for (const RefInfo& ref : refs) { // already ordered: HEAD / current, local, remote, tag, ...
            switch (ref.kind) {
            case RefInfo::DetachedHead: groups[0].items.push_back({ref.name, SsRefHead, QStringLiteral("分离")}); break;
            case RefInfo::Local:
                groups[0].items.push_back({ref.name, ref.current ? SsRefHead : SsRefLocal, ref.current ? QStringLiteral("当前") : QString()});
                for (const QString& rm : ref.remotes)
                    groups[1].items.push_back({rm + QLatin1Char('/') + ref.name, SsRefRemote, QString()});
                break;
            case RefInfo::Remote: groups[1].items.push_back({ref.name, SsRefRemote, QString()}); break;
            case RefInfo::Tag: groups[2].items.push_back({ref.name, SsRefTag, QString()}); break;
            default: groups[3].items.push_back({ref.name, SsRefOther, QString()}); break;
            }
        }
        const QFontMetricsF fm(Theme::uiFont());
        const qreal labelW = std::max<qreal>(56, fm.horizontalAdvance(QStringLiteral("提交者")) + 20);
        const qreal budget = std::max<qreal>(320, m_diff->viewport()->width() - 32 - labelW - 16);
        // spaces wide enough for the badge padding on both sides plus a small gap
        const qreal space = std::max<qreal>(1, fm.horizontalAdvance(QLatin1Char(' ')));
        const QString gap(int(std::ceil((2 * DiffView::kBadgePad + 7) / space)), QLatin1Char(' '));
        const QString noteGap(int(std::ceil((DiffView::kBadgePad + 4) / space)), QLatin1Char(' '));
        // leading indent so the badge edge (not its text) lines up with the other field values
        const QString lead(int(std::round(DiffView::kBadgePad / space)), QLatin1Char(' '));
        const SearchSpec& search = m_model->search();
        for (const Group& g : groups) {
            if (g.items.isEmpty())
                continue;
            bool foldable = g.items.size() > fold + 1;
            // a search keyword in a folded-away name: show the whole group, so it is marked
            if (foldable && !m_refsExpanded && search.mode == SearchSpec::Text) {
                for (int i = fold; i < g.items.size() && foldable; ++i)
                    for (const QString& tok : search.tokens)
                        if (g.items[i].name.contains(tok, Qt::CaseInsensitive))
                            foldable = false;
            }
            const int shown = foldable && !m_refsExpanded ? fold : int(g.items.size());
            QString text = lead;
            QVector<DiffSpan> spans;
            bool first = true;
            auto flush = [&] {
                add(LkField, text, first ? g.label : QString(), spans);
                first = false;
                text = lead;
                spans.clear();
            };
            auto piece = [&](const QString& s, quint8 style, int link = -1) {
                if (!s.isEmpty()) {
                    spans.push_back({int(text.size()), int(s.size()), style, link});
                    text += s;
                }
            };
            for (int i = 0; i < shown; ++i) {
                const Item& it = g.items[i];
                const QString suffix = it.suffix.isEmpty() ? QString() : noteGap + it.suffix;
                if (!spans.isEmpty() && fm.horizontalAdvance(text + gap + it.name + suffix) > budget)
                    flush();
                if (!spans.isEmpty())
                    text += gap;
                piece(it.name, it.style);
                piece(suffix, SsDim);
            }
            if (foldable) {
                text += gap;
                piece(m_refsExpanded ? QStringLiteral("收起") : QStringLiteral("展开全部 %1 个").arg(g.items.size()), SsLink,
                      addLink(QStringLiteral("refs:")));
            }
            flush();
        }
    };

    switch (r.req.kind) {
    case DiffRequest::Commit: {
        const CommitMeta& m = r.meta;
        const QByteArray hash = m.hash.isEmpty() ? r.req.hash : m.hash;
        const int row = m_model->rowOf(hash);
        QString msg = m.message;
        while (!msg.isEmpty() && msg.back().isSpace())
            msg.chop(1);
        const QStringList ml = msg.split(QLatin1Char('\n'));
        const QString subject = ml.value(0).trimmed();
        add(LkSubject, subject.isEmpty() ? QStringLiteral("（无提交说明）") : subject);
        personLine(QStringLiteral("作者"), m.authorName, m.authorEmail, m.authorTime);
        if (m.committerName != m.authorName || m.committerEmail != m.authorEmail || qAbs(m.commitTime - m.authorTime) > 120)
            personLine(QStringLiteral("提交者"), m.committerName, m.committerEmail, m.commitTime);
        {
            const QString h = QString::fromLatin1(hash);
            const QString copy = QStringLiteral("复制");
            QString text = h + QStringLiteral("    ");
            QVector<DiffSpan> spans{{int(text.size()), int(copy.size()), SsLink, addLink(QStringLiteral("copy:") + h)}};
            text += copy;
            add(LkField, text, QStringLiteral("SHA"), spans);
        }
        for (int i = 0; i < m.parents.size(); ++i)
            commitLine(i == 0 ? QStringLiteral("父提交") : QString(), m.parents[i]);
        if (hash != m_foldHash) { // a different commit: fold again
            m_foldHash = hash;
            m_kidsExpanded = m_refsExpanded = false;
        }
        // Lists longer than kFold + 1 show kFold entries and an expand link (folding a
        // single extra entry would not save a line).
        constexpr int kFold = 3;
        if (row >= 0) {
            QVector<int> kids = m_model->childRows(row);
            kids.erase(std::remove_if(kids.begin(), kids.end(), [&](int k) { return m_model->at(k).isPseudo(); }), kids.end());
            const bool foldable = kids.size() > kFold + 1;
            const int shown = foldable && !m_kidsExpanded ? kFold : int(kids.size());
            for (int i = 0; i < shown; ++i)
                commitLine(i == 0 ? QStringLiteral("子提交") : QString(), m_model->at(kids[i]).hash);
            if (foldable) {
                const QString t = m_kidsExpanded ? QStringLiteral("收起子提交")
                                                 : QStringLiteral("展开全部 %1 个子提交").arg(kids.size());
                add(LkField, t, QString(), {{0, int(t.size()), SsLink, addLink(QStringLiteral("kids:"))}});
            }
            if (const QVector<RefInfo>* refs = m_model->refsAt(row))
                refLines(*refs, kFold);
        }
        int i = 1;
        while (i < ml.size() && ml[i].trimmed().isEmpty())
            ++i;
        if (i < ml.size()) {
            add(LkBlank, QString());
            for (; i < ml.size(); ++i) {
                QString l = ml[i];
                if (l.endsWith(QLatin1Char('\r')))
                    l.chop(1);
                add(LkBody, expandTabs(l));
            }
        }
        add(LkSeparator, QString());
        summary();
        const bool merge = m.parents.size() > 1;
        if (merge && !r.req.firstParent) {
            if (r.diff.files.empty())
                notice(QStringLiteral("合并提交：组合差异（--cc）只列出合并时额外改动或解决冲突的内容，此处为空。"),
                       QStringLiteral("查看相对第一父提交的改动"), QStringLiteral("fp:1"));
            else
                notice(QStringLiteral("合并提交：当前为组合差异（--cc）。"), QStringLiteral("查看相对第一父提交的改动"), QStringLiteral("fp:1"));
        } else if (merge) {
            notice(QStringLiteral("合并提交：以下为相对第一父提交 %1 的改动。").arg(shortHash(m.parents[0])),
                   QStringLiteral("切换为组合差异"), QStringLiteral("fp:0"));
        }
        break;
    }
    case DiffRequest::Unstaged:
    case DiffRequest::Staged: {
        const bool unstaged = r.req.kind == DiffRequest::Unstaged;
        add(LkSubject, unstaged ? QStringLiteral("工作区中尚未暂存的修改") : QStringLiteral("已暂存、等待提交的修改"));
        add(LkField, m_detached ? QStringLiteral("分离 HEAD") : m_headName, QStringLiteral("分支"));
        if (!m_headHash.isEmpty())
            commitLine(QStringLiteral("基于"), m_headHash);
        // only glyphs the UI face has (see Theme::uiFont)
        const QString cmp = unstaged ? QStringLiteral("索引 → 工作区（git diff）") : QStringLiteral("HEAD → 索引（git diff --cached）");
        add(LkField, cmp, QStringLiteral("比较"), {{0, int(cmp.size()), SsDim, -1}});
        add(LkSeparator, QString());
        summary();
        break;
    }
    case DiffRequest::Range: {
        const bool branches = rangeNamed(r.req);
        const RangeNames& n = m_rangeNames;
        add(LkSubject, branches ? QStringLiteral("比较两个分支") : QStringLiteral("比较两个版本"));
        commitLine(QStringLiteral("旧"), r.req.base, branches ? n.oldName : QString());
        if (r.req.hash.isEmpty())
            add(LkField, QStringLiteral("工作区（包含尚未暂存的修改）"), QStringLiteral("新"));
        else
            commitLine(QStringLiteral("新"), r.req.hash, branches ? n.newName : QString());
        if (branches && n.onlyOld >= 0 && n.onlyNew >= 0) {
            // what each side has that the other lacks (git rev-list --left-right --count old...new)
            const QString text = r.req.base == r.req.hash
                                     ? QStringLiteral("两个分支指向同一个提交")
                                     // one multi-argument call: a name with "%2" in it is not substituted again
                                     : QStringLiteral("%1 独有 %2 个提交，%3 独有 %4 个提交")
                                           .arg(n.oldName, QString::number(n.onlyOld), n.newName, QString::number(n.onlyNew));
            add(LkField, text, QStringLiteral("提交"), {{0, int(text.size()), SsDim, -1}});
        }
        add(LkSeparator, QString());
        summary();
        if (branches) {
            QString text = QStringLiteral("正在查看两个分支最新提交之间的差异（git diff 旧 新）。");
            QVector<DiffSpan> spans;
            for (const auto& [linkText, target] : {std::pair{QStringLiteral("交换两侧"), QStringLiteral("swap:")},
                                                   std::pair{QStringLiteral("返回当前提交"), QStringLiteral("back:")}}) {
                text += QStringLiteral("  ");
                spans.push_back({int(text.size()), int(linkText.size()), SsLink, addLink(target)});
                text += linkText;
            }
            add(LkNotice, text, QString(), spans);
        } else {
            notice(QStringLiteral("正在查看两个版本之间的差异。"), QStringLiteral("返回当前提交"), QStringLiteral("back:"));
        }
        break;
    }
    }
    if (r.diff.truncated) {
        notice(QStringLiteral("差异过大：仅显示前 %L1 行（共 %L2 行）。在右侧列表中点击灰色文件可单独加载。")
                   .arg(r.diff.lines.size())
                   .arg(r.diff.totalLines));
    }
    if (!r.req.path.isEmpty())
        notice(QStringLiteral("仅显示 %1 的差异。").arg(r.req.path), QStringLiteral("显示全部文件"), QStringLiteral("showall:"));

    const int off = int(out.size());
    out.reserve(out.size() + r.diff.lines.size());
    out.insert(out.end(), r.diff.lines.begin(), r.diff.lines.end());
    // the note of a binary file links to its pictures (or to its hex dump)
    for (size_t i = size_t(off); i < out.size(); ++i) {
        DiffLine& l = out[i];
        if (l.kind != LkMeta || l.file < 0 || size_t(l.file) >= r.diff.files.size() || !l.spans.isEmpty())
            continue;
        const FileEntry& f = r.diff.files[size_t(l.file)];
        if (!f.binary || !l.text.startsWith(QStringLiteral("二进制文件")))
            continue;
        const QString text = isImagePath(f.path) ? QStringLiteral("查看图片对比") : QStringLiteral("查看十六进制对比");
        l.text += QStringLiteral("    ");
        l.spans.push_back({int(l.text.size()), int(text.size()), SsLink, addLink(QStringLiteral("blob:") + QString::number(l.file))});
        l.text += text;
        l.cols = visualColumns(l.text);
    }
    return off;
}

void MainWindow::onLinkActivated(const QString& link)
{
    if (link.startsWith(QLatin1String("commit:"))) {
        selectHash(link.mid(7).toLatin1());
    } else if (link.startsWith(QLatin1String("copy:"))) {
        copyText(link.mid(5), QStringLiteral("SHA"));
    } else if (link == QLatin1String("showall:")) {
        m_fileOnly.clear();
        m_keepFileList = false;
        refreshActiveDiff();
    } else if (link.startsWith(QLatin1String("fp:"))) {
        m_mergeBtn->setChecked(link.endsWith(QLatin1Char('1')));
    } else if (link == QLatin1String("back:")) {
        requestDiffForCurrent();
    } else if (link == QLatin1String("swap:")) {
        if (m_shownResult && rangeNamed(m_shownResult->req)) {
            const RangeNames& n = m_rangeNames;
            RangeNames swapped;
            swapped.oldName = n.newName;
            swapped.newName = n.oldName;
            swapped.oldHash = n.newHash;
            swapped.newHash = n.oldHash;
            swapped.onlyOld = n.onlyNew;
            swapped.onlyNew = n.onlyOld;
            compareBranches(swapped);
        }
    } else if (link == QLatin1String("kids:")) {
        m_kidsExpanded = !m_kidsExpanded;
        rebuildDocument();
    } else if (link == QLatin1String("refs:")) {
        m_refsExpanded = !m_refsExpanded;
        rebuildDocument();
    } else if (link.startsWith(QLatin1String("blob:"))) {
        const int i = link.mid(5).toInt();
        if (m_shownResult && i >= 0 && size_t(i) < m_shownResult->diff.files.size()) {
            const FileEntry f = m_shownResult->diff.files[size_t(i)];
            for (int row = 0; row < m_files->fileModel()->count(); ++row)
                if (m_files->fileModel()->at(row).path == f.path)
                    m_files->setCurrentFile(row);
            showBlobDiff(f);
        }
    }
}

void MainWindow::rebuildDocument()
{
    const DiffResultPtr r = m_shownResult;
    if (!r || r->req.key() != m_shownKey || !r->error.isEmpty())
        return;
    std::vector<DiffLine> lines;
    QStringList links;
    const int off = buildDocument(*r, lines, links);
    std::vector<FileEntry> files = r->diff.files;
    for (FileEntry& f : files)
        if (f.line >= 0)
            f.line += off;
    QScrollBar* v = m_diff->verticalScrollBar();
    QScrollBar* h = m_diff->horizontalScrollBar();
    const int top = v->value(), left = h->value();
    const int hit = m_diff->currentHit();
    m_diff->setContent(std::move(lines), std::move(files), std::move(links));
    if (!applySearchHighlight(false) && hit >= 0) // the same keywords: the same one stays current
        m_diff->setCurrentHit(std::min(hit, m_diff->hitCount() - 1), false);
    v->setValue(top); // the toggled link stays where it was clicked
    h->setValue(left);
}

void MainWindow::onFileActivated(int row)
{
    if (row < 0 || row >= m_files->fileModel()->count())
        return;
    const FileEntry f = m_files->fileModel()->at(row);
    if (isImagePath(f.path) || f.binary) // the pictures, or the hex dump of what has no text diff
        showBlobDiff(f);
    else
        showFileText(row);
}

void MainWindow::showFileText(int row)
{
    showTextDiff();
    if (row < 0 || row >= m_files->fileModel()->count())
        return;
    const FileEntry f = m_files->fileModel()->at(row);
    if (m_fileOnly.isEmpty()) {
        if (f.line >= 0) {
            m_diff->scrollToFile(row);
        } else {
            m_fileOnly = f.path;
            m_keepFileList = true;
            refreshActiveDiff();
        }
        return;
    }
    if (f.path == m_fileOnly) {
        m_diff->scrollToFile(0);
        return;
    }
    if (f.line >= 0) {
        m_fileOnly.clear();
        m_keepFileList = false;
        m_pendingScrollFile = row;
    } else {
        m_fileOnly = f.path;
        m_keepFileList = true;
    }
    refreshActiveDiff();
}

// ---------------------------------------------------------------- pictures / hex dump

// By the suffix: the formats the image plugins at hand read (PNG, JPEG, GIF, BMP, ICO, SVG, ...).
bool MainWindow::isImagePath(const QString& path)
{
    static const QSet<QString> suffixes = [] {
        QSet<QString> s;
        for (const QByteArray& f : QImageReader::supportedImageFormats())
            s.insert(QString::fromLatin1(f).toLower());
        return s;
    }();
    const qsizetype dot = path.lastIndexOf(QLatin1Char('.'));
    if (dot <= path.lastIndexOf(QLatin1Char('/')) + 1) // no suffix ("Makefile", ".gitignore")
        return false;
    return suffixes.contains(path.mid(dot + 1).toLower());
}

bool MainWindow::blobShown() const
{
    return m_imageDiff && m_diffStack->currentWidget() == m_imageDiff;
}

ImageDiffView* MainWindow::imageView()
{
    if (!m_imageDiff) {
        m_blobs = new BlobLoader(m_dir, this);
        connect(m_blobs, &BlobLoader::loaded, this, &MainWindow::onBlobsLoaded);
        m_imageDiff = new ImageDiffView(ImageDiffView::Embedded, m_diffStack);
        m_diffStack->addWidget(m_imageDiff);
        // the mouse side buttons (back / forward) work over it as over the text diff
        m_imageDiff->installEventFilter(this);
        for (QWidget* w : m_imageDiff->findChildren<QWidget*>())
            w->installEventFilter(this);
        connect(m_imageDiff, &ImageDiffView::closeRequested, this, [this] {
            const QString path = m_blobPath;
            for (int row = 0; row < m_files->fileModel()->count(); ++row) {
                if (m_files->fileModel()->at(row).path == path) {
                    m_files->setCurrentFile(row);
                    showFileText(row);
                    return;
                }
            }
            showTextDiff();
        });
    }
    return m_imageDiff;
}

void MainWindow::showBlobDiff(const FileEntry& f, bool force)
{
    const DiffResultPtr r = m_shownResult;
    if (!r || !r->error.isEmpty())
        return;
    const DiffRequest& q = r->req;
    const QString ctx = blobContext(q);
    if (ctx != blobContext(m_curReq)) // the list is still that of the diff before the one asked for
        return;
    if (!force && blobShown() && ctx == m_blobCtx && f.path == m_blobPath)
        return; // already shown (a click both makes the file current and clicks it)

    // the two versions; an added file has no old one, a deleted file no new one
    const bool added = f.status == u'A', deleted = f.status == u'D';
    const QString oldPath = f.oldPath.isEmpty() ? f.path : f.oldPath;
    const QString renamed = oldPath != f.path ? QStringLiteral(" · ") + oldPath : QString();
    const QString workFile = QDir(m_opts.repo.root).filePath(f.path);
    auto at = [](const QByteArray& rev, const QString& path) { return QString::fromLatin1(rev) + QLatin1Char(':') + path; };
    BlobSource a, b;
    switch (q.kind) {
    case DiffRequest::Commit: {
        const QByteArray hash = r->meta.hash.isEmpty() ? q.hash : r->meta.hash;
        const QList<QByteArray>& parents = r->meta.parents;
        if (!added && !parents.isEmpty()) // a root commit has none
            a = BlobSource::git(at(parents[0], oldPath),
                                (parents.size() > 1 ? QStringLiteral("第一父提交 ") : QStringLiteral("父提交 ")) + shortHash(parents[0]) + renamed);
        if (!deleted)
            b = BlobSource::git(at(hash, f.path), QStringLiteral("提交 ") + shortHash(hash));
        break;
    }
    case DiffRequest::Unstaged:
        if (!added)
            a = BlobSource::git(QStringLiteral(":0:") + oldPath, QStringLiteral("索引") + renamed);
        if (!deleted)
            b = BlobSource::file(workFile, QStringLiteral("工作区"));
        break;
    case DiffRequest::Staged:
        if (!added)
            a = BlobSource::git(QStringLiteral("HEAD:") + oldPath, QStringLiteral("HEAD") + renamed);
        if (!deleted)
            b = BlobSource::git(QStringLiteral(":0:") + f.path, QStringLiteral("索引"));
        break;
    case DiffRequest::Range: {
        const bool branches = rangeNamed(q); // the picture is captioned with the branch
        if (!added)
            a = BlobSource::git(at(q.base, oldPath), (branches ? m_rangeNames.oldName : shortHash(q.base)) + renamed);
        if (!deleted)
            b = q.hash.isEmpty() ? BlobSource::file(workFile, QStringLiteral("工作区"))
                                 : BlobSource::git(at(q.hash, f.path), branches ? m_rangeNames.newName : shortHash(q.hash));
        break;
    }
    }

    ImageDiffView* v = imageView();
    const bool reload = force && blobShown() && v->isLoaded() && v->path() == f.path;
    m_blobCtx = ctx;
    m_blobPath = f.path;
    if (!reload) // a refresh keeps the pictures until the new ones are there
        v->showLoading(f.path);
    m_diffStack->setCurrentWidget(v);
    m_blobGen = m_blobs->load(a, b);
}

void MainWindow::onBlobsLoaded(int generation, const BlobPair& pair)
{
    if (generation != m_blobGen || !blobShown())
        return;
    m_imageDiff->setContent(m_blobPath, pair);
}

void MainWindow::showTextDiff()
{
    if (!blobShown())
        return;
    m_blobs->cancel();
    m_blobCtx.clear();
    m_blobPath.clear();
    m_diffStack->setCurrentWidget(m_textPage);
    m_imageDiff->showLoading(QString()); // lets go of the pictures
}

// ---------------------------------------------------------------- search

void MainWindow::setSearchMode(SearchMode m)
{
    m_searchMode = m;
    static_cast<SearchEdit*>(m_search)->setMode(int(m));
    const QList<QAction*> acts = m_searchModeMenu->actions();
    if (int(m) < acts.size())
        acts[int(m)]->setChecked(true);
    if (!m_search->text().trimmed().isEmpty())
        runSearch();
}

void MainWindow::runSearch(bool jump)
{
    Git::cancel(m_searchProc);
    m_searchBusy = false;
    m_bodySearchBusy = false;
    m_searchError.clear();
    const QString t = m_search->text().trimmed();
    if (t.isEmpty()) {
        if (m_model->search().mode != SearchSpec::None)
            m_model->setSearch({});
        searchToDetail();
        return;
    }
    QStringList a{QStringLiteral("log"), QStringLiteral("--format=%H")};
    if (m_firstParent)
        a << QStringLiteral("--first-parent");
    if (m_searchMode == SearchMode::Text) {
        // instant: subject / author / SHA / refs of the loaded commits
        SearchSpec s;
        s.mode = SearchSpec::Text;
        s.text = t;
        s.tokens = t.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        m_resultMode = SearchMode::Text;
        m_model->setSearch(s);
        if (jump)
            jumpToFirstMatch();
        searchToDetail();
        // then the message bodies, which the log does not load: git greps them in the background
        a << QStringLiteral("-i") << QStringLiteral("--fixed-strings") << QStringLiteral("--all-match");
        for (const QString& tok : std::as_const(s.tokens))
            a << QStringLiteral("--grep=") + tok;
        a << scopeRevs() << QStringLiteral("--") << logPaths();
        m_bodySearchBusy = true;
        updateMatchLabel();
        m_searchProc = Git::runAsync(a, m_dir, this, [this, s, jump](const Git::Result& r) mutable {
            m_bodySearchBusy = false;
            if (r.ok()) {
                for (const QByteArray& line : r.out.split('\n')) {
                    const QByteArray h = line.trimmed();
                    if (h.size() >= 40)
                        s.hashes.insert(h);
                }
                if (!s.hashes.isEmpty()) {
                    m_model->setSearch(std::move(s));
                    if (jump)
                        jumpToFirstMatch();
                    searchToDetail();
                }
            }
            updateMatchLabel();
        });
        return;
    }
    a << scopeRevs();
    if (m_searchMode == SearchMode::Pickaxe)
        a << QStringLiteral("-S") + t;
    a << QStringLiteral("--");
    if (m_searchMode == SearchMode::Path) {
        if (t.contains(QLatin1Char('*')) || t.contains(QLatin1Char('?')) || t.contains(QLatin1Char('[')))
            a << QStringLiteral(":(icase,glob)") + t;
        else
            a << QStringLiteral(":(icase,glob)**/*%1*").arg(t) << QStringLiteral(":(icase,glob)**/*%1*/**").arg(t);
    } else {
        a << logPaths();
    }
    m_searchBusy = true;
    updateMatchLabel();
    m_searchProc = Git::runAsync(a, m_dir, this, [this, t, mode = m_searchMode, jump](const Git::Result& r) {
        m_searchBusy = false;
        if (!r.ok()) {
            m_searchError = r.errorText();
            updateMatchLabel();
            return;
        }
        SearchSpec s;
        s.mode = SearchSpec::Hashes;
        s.text = t;
        for (const QByteArray& line : r.out.split('\n')) {
            const QByteArray h = line.trimmed();
            if (h.size() >= 40)
                s.hashes.insert(h);
        }
        m_resultMode = mode;
        m_model->setSearch(std::move(s));
        if (jump)
            jumpToFirstMatch();
        searchToDetail();
    });
}

void MainWindow::jumpToFirstMatch()
{
    updateMatchLabel();
    if (m_model->matchCount() == 0)
        return;
    const int cur = currentRow();
    if (cur >= 0 && m_model->isMatch(cur))
        return;
    const int r = m_model->nextMatch(cur < 0 ? -1 : cur, true);
    if (r >= 0) {
        m_userMoved = true;
        selectRow(r, true);
    }
}

// Steps through the keyword occurrences in the shown commit, then on to the next (previous)
// matching commit, landing on its first (last) occurrence.
void MainWindow::findNext(bool forward)
{
    if (m_searchTimer.isActive()) {
        m_searchTimer.stop();
        runSearch();
        return;
    }
    if (m_model->matchCount() == 0) {
        updateMatchLabel();
        return;
    }
    showTextDiff(); // the occurrences are in the text diff, not in a picture
    const int cur = currentRow();
    const bool inMatch = cur >= 0 && m_model->isMatch(cur) && shownIsCurrent();
    if (inMatch && m_diff->stepHit(forward))
        return;
    const int r = m_model->nextMatch(cur < 0 ? (forward ? -1 : 0) : cur, forward);
    if (r < 0)
        return;
    if (r == cur) { // the only matching commit: around its occurrences again
        if (inMatch && m_diff->hitCount() > 0)
            m_diff->setCurrentHit(forward ? 0 : m_diff->hitCount() - 1);
        return;
    }
    m_userMoved = true;
    selectRow(r, true);
    m_hitFromEnd = !forward; // after selectRow: changing the row resets it
}

void MainWindow::searchToDetail()
{
    const bool shown = shownIsCurrent();
    if (shown)
        rebuildDocument(); // folded ref names that hold a keyword unfold (and fold back)
    applySearchHighlight(shown);
}

bool MainWindow::shownIsCurrent() const
{
    const int row = currentRow();
    return row >= 0 && m_shownResult && !m_shownKey.isEmpty() && m_curReq.kind != DiffRequest::Range &&
           requestForRow(row).key() == m_shownKey;
}

bool MainWindow::applySearchHighlight(bool reveal)
{
    const SearchSpec& s = m_model->search();
    QStringList terms;
    Qt::CaseSensitivity cs = Qt::CaseInsensitive;
    quint32 kinds = 0;
    if (s.mode == SearchSpec::Text) {
        terms = s.tokens;
        kinds = 1u << LkSubject | 1u << LkField | 1u << LkBody;
    } else if (s.mode == SearchSpec::Hashes && !s.text.isEmpty()) {
        if (m_resultMode == SearchMode::Pickaxe) {
            terms = QStringList{s.text};
            cs = Qt::CaseSensitive; // as git log -S
            kinds = 1u << LkAdd | 1u << LkDel;
        } else if (m_resultMode == SearchMode::Path) {
            // the literal parts of a glob
            static const QRegularExpression wild(QStringLiteral("\\[[^\\]]*\\]|[*?]"));
            terms = s.text.split(wild, Qt::SkipEmptyParts);
            kinds = 1u << LkFileHeader;
        }
    }
    const bool changed = m_diff->setHighlight(terms, cs, kinds);
    const bool fromEnd = reveal && std::exchange(m_hitFromEnd, false);
    if (reveal && m_diff->hitCount() > 0 && (changed || m_diff->currentHit() < 0))
        m_diff->setCurrentHit(fromEnd ? m_diff->hitCount() - 1 : 0);
    updateMatchLabel();
    return changed;
}

void MainWindow::updateMatchLabel()
{
    if (!m_matchLabel)
        return;
    const bool active = m_model->search().mode != SearchSpec::None || m_searchBusy || !m_searchError.isEmpty();
    m_prevBtn->setEnabled(m_model->matchCount() > 0);
    m_nextBtn->setEnabled(m_model->matchCount() > 0);
    m_matchLabel->setToolTip(QString());
    if (!active) {
        m_matchLabel->clear();
        m_matchLabel->setToolTip(QString());
        return;
    }
    if (m_searchBusy) {
        m_matchLabel->setText(QStringLiteral("搜索中…"));
        return;
    }
    if (!m_searchError.isEmpty()) {
        m_matchLabel->setText(QStringLiteral("搜索失败"));
        m_matchLabel->setToolTip(m_searchError);
        return;
    }
    const int n = m_model->matchCount();
    m_matchLabel->setToolTip(m_bodySearchBusy ? QStringLiteral("正在后台搜索提交正文…") : QString());
    if (n == 0) {
        m_matchLabel->setText(m_bodySearchBusy ? QStringLiteral("搜索中…") : QStringLiteral("无匹配"));
        return;
    }
    const int cur = currentRow();
    const int ord = cur >= 0 ? m_model->matchOrdinal(cur) : 0;
    QString text = ord ? QStringLiteral("%1/%L2").arg(ord).arg(n) : QStringLiteral("%L1 个").arg(n);
    QString tip = ord ? QStringLiteral("第 %1 个匹配的提交，共 %L2 个").arg(ord).arg(n) : QStringLiteral("%L1 个匹配的提交").arg(n);
    // the keyword occurrences in the shown (matching) commit
    const int hits = ord && m_diff && shownIsCurrent() ? m_diff->hitCount() : 0;
    if (hits > 0) {
        const int k = m_diff->currentHit();
        text += k >= 0 ? QStringLiteral(" · 第 %1/%2 处").arg(k + 1).arg(hits) : QStringLiteral(" · %1 处").arg(hits);
        tip += k >= 0 ? QStringLiteral("\n本提交中第 %1 处关键词，共 %2 处").arg(k + 1).arg(hits)
                      : QStringLiteral("\n本提交中有 %1 处关键词").arg(hits);
        tip += QStringLiteral("\nF3 / Shift+F3：逐处跳转，到头后转到下一个 / 上一个提交");
    }
    if (m_bodySearchBusy) {
        text += QStringLiteral("…");
        tip += QStringLiteral("\n正在后台搜索提交正文…");
    }
    m_matchLabel->setText(text);
    m_matchLabel->setToolTip(tip);
}

// ---------------------------------------------------------------- actions

void MainWindow::copyText(const QString& text, const QString& what)
{
    QApplication::clipboard()->setText(text);
    flashStatus(QStringLiteral("已复制%1：%2").arg(what, text.section(QLatin1Char('\n'), 0, 0).left(80)));
}

void MainWindow::setOutputText(QMessageBox* box, const QString& text, bool informative, const QString& tail)
{
    constexpr int kLines = 12, kColumns = 120;
    QString all = text;
    all.remove(QLatin1Char('\r'));
    all = all.trimmed();
    QStringList lines = all.split(QLatin1Char('\n'));
    const qsizetype total = lines.size();
    const bool tooMany = total > kLines;
    if (tooMany)
        lines.resize(kLines - 1);
    bool tooLong = false;
    for (QString& l : lines) {
        if (l.size() > kColumns) {
            l.truncate(kColumns - 1);
            l += QChar(0x2026);
            tooLong = true;
        }
    }
    if (tooMany)
        lines << QStringLiteral("…… 还有 %1 行，完整内容见“显示详细信息”").arg(total - (kLines - 1));
    else if (tooLong)
        lines << QStringLiteral("（完整内容见“显示详细信息”）");
    QString shown = lines.join(QLatin1Char('\n'));
    if (!tail.isEmpty())
        shown += QStringLiteral("\n\n") + tail;
    if (informative)
        box->setInformativeText(shown);
    else
        box->setText(shown);
    if (tooMany || tooLong)
        box->setDetailedText(all); // scrolls
}

static bool isSafeRefName(const QString& name)
{
    if (name.isEmpty() || name.startsWith(QLatin1Char('-')) || name.startsWith(QLatin1Char('/')) ||
        name.endsWith(QLatin1Char('/')) || name.startsWith(QLatin1Char('.')) || name.endsWith(QLatin1Char('.')) ||
        name.endsWith(QLatin1String(".lock")) || name.contains(QLatin1String("..")) || name.contains(QLatin1String("@{")) ||
        name.contains(QLatin1String("//")) || name == QLatin1String("@"))
        return false;
    for (QChar ch : name) {
        const char16_t u = ch.unicode();
        if (u < 0x20 || u == 0x7f || ch.isSpace() || u == '~' || u == '^' || u == ':' || u == '?' || u == '*' || u == '[' || u == '\\')
            return false;
    }
    return true;
}

void MainWindow::pushBusyCursor()
{
    ++m_busyCursors;
    QApplication::setOverrideCursor(Qt::BusyCursor);
}

void MainWindow::popBusyCursor()
{
    if (m_busyCursors > 0) {
        --m_busyCursors;
        QApplication::restoreOverrideCursor();
    }
}

void MainWindow::warn(const QString& title, const QString& text, const QString& output)
{
    QPointer<QMessageBox> box = new QMessageBox(QMessageBox::Warning, title, QString(), QMessageBox::Ok, this);
    setOutputText(box, text, false);
    if (!output.isEmpty())
        setOutputText(box, output, true);
    prepareDialog(box);
    box->exec();
    delete box;
}

bool MainWindow::confirm(const QString& title, const QString& text, bool danger)
{
    QPointer<QMessageBox> box =
        new QMessageBox(danger ? QMessageBox::Warning : QMessageBox::Question, title, text, QMessageBox::Yes | QMessageBox::Cancel, this);
    box->setDefaultButton(danger ? QMessageBox::Cancel : QMessageBox::Yes);
    box->button(QMessageBox::Yes)->setText(QStringLiteral("确定"));
    box->button(QMessageBox::Cancel)->setText(QStringLiteral("取消"));
    prepareDialog(box);
    const int res = box->exec();
    const bool accepted = box && res == QMessageBox::Yes;
    delete box;
    return accepted;
}

void MainWindow::runGitOp(const QStringList& args, const QString& what)
{
    if (writeBusy()) {
        flashStatus(QStringLiteral("有 Git 写操作正在进行，请稍候…"));
        return;
    }
    ++m_writeOps;
    flashStatus(what + QStringLiteral("…"));
    pushBusyCursor();
    Git::runAsync(args, m_dir, this, [this, what](const Git::Result& r) {
        QPointer<MainWindow> self(this);
        --m_writeOps;
        popBusyCursor();
        if (!r.ok()) {
            warn(QStringLiteral("操作失败"), what + QStringLiteral(" 失败"), r.errorText());
        } else {
            flashStatus(what + QStringLiteral(" — 完成"));
        }
        if (self)
            scheduleCheck(0);
    });
}

void MainWindow::createBranch(const QByteArray& hash, bool checkoutByDefault)
{
    QPointer<MainWindow> self(this);
    QPointer<QDialog> dlg = new QDialog(this);
    dlg->setWindowTitle(QStringLiteral("新建分支"));
    auto* form = new QFormLayout(dlg);
    auto* name = new QLineEdit(dlg);
    auto* checkout = new QCheckBox(QStringLiteral("创建后立即检出"), dlg);
    checkout->setChecked(checkoutByDefault);
    form->addRow(QStringLiteral("起点："), new QLabel(shortHash(hash), dlg));
    form->addRow(QStringLiteral("分支名称："), name);
    form->addRow(QString(), checkout);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dlg);
    bb->button(QDialogButtonBox::Ok)->setText(QStringLiteral("创建"));
    bb->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    form->addRow(bb);
    connect(bb, &QDialogButtonBox::accepted, dlg, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, dlg, &QDialog::reject);
    dlg->resize(420, dlg->sizeHint().height());
    prepareDialog(dlg);
    const int res = dlg->exec();
    const bool ok = self && dlg && res == QDialog::Accepted;
    const QString n = ok ? name->text().trimmed() : QString();
    const bool doCheckout = ok && checkout->isChecked();
    delete dlg;
    if (!self || !ok || n.isEmpty())
        return;
    if (!isSafeRefName(n)) {
        warn(QStringLiteral("无效的分支名"), QStringLiteral("分支名 “%1” 包含不允许的字符或以 “-” 开头。").arg(n));
        return;
    }
    const QString h = QString::fromLatin1(hash);
    if (doCheckout)
        runGitOp({QStringLiteral("switch"), QStringLiteral("-c"), n, h}, QStringLiteral("新建并检出分支 ") + n);
    else
        runGitOp({QStringLiteral("branch"), QStringLiteral("--"), n, h}, QStringLiteral("新建分支 ") + n);
}

// ---------------------------------------------------------------- branch switcher

void MainWindow::showBranchMenu()
{
    if (m_branchPopup) {
        m_branchPopup->close();
        return;
    }
    queryBranches(true);
}

// `git worktree list --porcelain -z`: records of "key value" lines, an empty line after each.
static QVector<WorktreeEntry> parseWorktrees(const QByteArray& out, const QString& here)
{
    QVector<WorktreeEntry> list;
    WorktreeEntry w;
    int records = 0;
    int pinned = 0; // the main work tree (git lists it first) stays on top
    auto flush = [&] {
        if (!w.path.isEmpty() && !w.bare) { // a bare main repository has no work tree to open
            w.current = QDir::cleanPath(w.path).compare(QDir::cleanPath(here), Qt::CaseInsensitive) == 0;
            list << w;
            if (records == 0)
                pinned = 1;
        }
        if (!w.path.isEmpty())
            ++records;
        w = WorktreeEntry();
    };
    for (const QByteArray& line : out.split('\0')) {
        if (line.isEmpty()) {
            flush();
            continue;
        }
        const qsizetype sp = line.indexOf(' ');
        const QByteArray key = sp < 0 ? line : line.left(sp);
        const QByteArray val = sp < 0 ? QByteArray() : line.mid(sp + 1);
        if (key == "worktree") {
            if (!w.path.isEmpty())
                flush();
            w.path = QString::fromUtf8(val);
        } else if (key == "HEAD") {
            w.head = QString::fromLatin1(val);
        } else if (key == "branch") {
            w.branch = QString::fromUtf8(val.startsWith("refs/heads/") ? val.mid(11) : val);
        } else if (key == "detached") {
            w.detached = true;
        } else if (key == "bare") {
            w.bare = true;
        } else if (key == "locked") {
            w.locked = true;
        } else if (key == "prunable") {
            w.prunable = true;
        }
    }
    flush();
    // the rest in natural order: name-2 before name-10
    QCollator natural;
    natural.setNumericMode(true);
    natural.setCaseSensitivity(Qt::CaseInsensitive);
    std::stable_sort(list.begin() + pinned, list.end(), [&](const WorktreeEntry& a, const WorktreeEntry& b) {
        const int c = natural.compare(worktreeName(a), worktreeName(b));
        return c != 0 ? c < 0 : natural.compare(a.path, b.path) < 0;
    });
    return list;
}

namespace {
// The two queries of the branch popup run in parallel; whichever finishes last fills it.
struct BranchQuery {
    Git::Result refs;
    QVector<WorktreeEntry> worktrees;
    bool refsDone = false, worktreesDone = false;
};
} // namespace

void MainWindow::queryBranches(bool open)
{
    if (!open && !m_branchPopup && !m_branchQueryOpen)
        return; // background refresh with no open popup and no pending open request
    const bool wantOpen = open || m_branchQueryOpen;
    m_branchQueryOpen = wantOpen;
    Git::cancel(m_branchProc);
    Git::cancel(m_worktreeProc);
    auto q = std::make_shared<BranchQuery>();
    m_worktreeProc = Git::runAsync({QStringLiteral("worktree"), QStringLiteral("list"), QStringLiteral("--porcelain"), QStringLiteral("-z")},
                                   m_dir, this, [this, wantOpen, q](const Git::Result& r) {
                                       if (r.ok()) // older git without -z: no work tree list, the rest works
                                           q->worktrees = parseWorktrees(r.out, m_opts.repo.root);
                                       q->worktreesDone = true;
                                       if (q->refsDone) {
                                           m_branchQueryOpen = false;
                                           fillBranchPopup(wantOpen, q->refs, q->worktrees);
                                       }
                                   });
    m_branchProc = Git::runAsync(
        {QStringLiteral("for-each-ref"), QStringLiteral("--sort=-committerdate"),
         QStringLiteral("--format=%(HEAD)%09%(refname)%09%(upstream:short)%09%(upstream:track,nobracket)%09%(committerdate:unix)"
                        "%09%(objectname)%09%(worktreepath)"),
         QStringLiteral("refs/heads"), QStringLiteral("refs/remotes")},
        m_dir, this, [this, wantOpen, q](const Git::Result& r) {
            q->refs = r;
            q->refsDone = true;
            if (q->worktreesDone) {
                m_branchQueryOpen = false;
                fillBranchPopup(wantOpen, q->refs, q->worktrees);
            }
        });
}

namespace {

// %(upstream:track,nobracket) of for-each-ref, in the untranslated plumbing form:
// "ahead 1, behind 2" / "gone".
struct TrackInfo {
    bool gone = false;
    int ahead = 0, behind = 0;
};

TrackInfo parseTrack(const QByteArray& field)
{
    static const QRegularExpression reAhead(QStringLiteral("ahead (\\d+)")), reBehind(QStringLiteral("behind (\\d+)"));
    const QString track = QString::fromUtf8(field.trimmed());
    TrackInfo t;
    t.gone = track == QLatin1String("gone");
    if (const auto m = reAhead.match(track); m.hasMatch())
        t.ahead = m.captured(1).toInt();
    if (const auto m = reBehind.match(track); m.hasMatch())
        t.behind = m.captured(1).toInt();
    return t;
}

} // namespace

void MainWindow::fillBranchPopup(bool open, const Git::Result& r, const QVector<WorktreeEntry>& worktrees)
{
    if (!r.ok()) {
        if (open)
            warn(QStringLiteral("读取分支失败"), r.errorText());
        return;
    }
    if (open == !m_branchPopup.isNull())
        return; // already open / closed meanwhile

    QVector<BranchEntry> locals, remotes;
    for (const QByteArray& line : r.out.split('\n')) {
        const QList<QByteArray> f = line.split('\t');
        if (f.size() < 5)
            continue;
        const QString ref = QString::fromUtf8(f[1]);
        BranchEntry b;
        b.time = f[4].trimmed().toLongLong();
        if (f.size() > 5)
            b.hash = QString::fromLatin1(f[5].trimmed());
        if (ref.startsWith(QLatin1String("refs/heads/"))) {
            b.name = ref.mid(11);
            b.current = f[0] == "*";
            // checked out in a work tree; only the current branch can be in this one
            if (!b.current && f.size() > 6)
                b.otherWorktree = QString::fromUtf8(f[6].trimmed());
            b.upstream = QString::fromUtf8(f[2]);
            const TrackInfo t = parseTrack(f[3]);
            b.gone = t.gone;
            b.ahead = t.ahead;
            b.behind = t.behind;
            locals << b;
        } else if (ref.startsWith(QLatin1String("refs/remotes/"))) {
            b.name = ref.mid(13);
            b.remote = true;
            if (!b.name.endsWith(QLatin1String("/HEAD")) && b.name.contains(QLatin1Char('/')))
                remotes << b;
        }
    }
    QHash<QString, int> localIndex;
    for (int i = 0; i < locals.size(); ++i) {
        BranchEntry& b = locals[i];
        localIndex.insert(b.name, i);
        QStringList info;
        if (b.gone) {
            info << QStringLiteral("上游已删除");
        } else {
            if (b.ahead)
                info << QStringLiteral("↑%1").arg(b.ahead);
            if (b.behind)
                info << QStringLiteral("↓%1").arg(b.behind);
        }
        if (b.time)
            info << relTime(b.time);
        b.info = info.join(QStringLiteral("  "));
        if (b.upstream.isEmpty())
            b.tip = QStringLiteral("未跟踪远程分支");
        else if (b.gone)
            b.tip = QStringLiteral("跟踪 %1（远程分支已删除）").arg(b.upstream);
        else if (b.ahead || b.behind)
            b.tip = QStringLiteral("跟踪 %1：领先 %2，落后 %3").arg(b.upstream).arg(b.ahead).arg(b.behind);
        else
            b.tip = QStringLiteral("跟踪 %1：没有领先或落后").arg(b.upstream);
        if (b.time)
            b.tip += QStringLiteral("\n最后提交：") + fullDate(b.time);
        if (!b.otherWorktree.isEmpty())
            b.tip += QStringLiteral("\n已在另一个工作树中检出：") + QDir::toNativeSeparators(b.otherWorktree);
    }
    for (BranchEntry& rb : remotes) {
        const QString branch = rb.name.section(QLatin1Char('/'), 1);
        if (const auto it = localIndex.constFind(branch); it != localIndex.cend()) {
            const BranchEntry& lb = locals[*it];
            rb.hasLocal = true;
            rb.localUpstream = lb.upstream;
            rb.localAhead = lb.ahead;
            rb.localBehind = lb.behind;
            rb.localCurrent = lb.current;
            rb.otherWorktree = lb.otherWorktree; // switching to it would switch to that local branch
        }
        QStringList info;
        if (rb.hasLocal)
            info << (rb.localUpstream == rb.name ? QStringLiteral("已有本地") : QStringLiteral("有同名本地"));
        if (rb.time)
            info << relTime(rb.time);
        rb.info = info.join(QStringLiteral("  "));
        if (!rb.hasLocal)
            rb.tip = QStringLiteral("新建本地分支 %1 并跟踪 %2").arg(branch, rb.name);
        else if (rb.localUpstream == rb.name)
            rb.tip = QStringLiteral("切换到跟踪它的本地分支 %1").arg(branch);
        else
            rb.tip = QStringLiteral("已有同名本地分支 %1，但它%2").arg(branch, rb.localUpstream.isEmpty() ? QStringLiteral("没有跟踪远程分支") : QStringLiteral("跟踪的是 ") + rb.localUpstream);
        if (rb.time)
            rb.tip += QStringLiteral("\n最后提交：") + fullDate(rb.time);
        if (!rb.otherWorktree.isEmpty())
            rb.tip += QStringLiteral("\n本地分支 %1 已在另一个工作树中检出：%2").arg(branch, QDir::toNativeSeparators(rb.otherWorktree));
        else
            rb.tip += QStringLiteral("\n按上次获取到的远程状态切换，不需要联网");
    }

    m_branches = locals + remotes;
    if (open) {
        m_branchPopup = new BranchPopup(this);
        connect(m_branchPopup, &BranchPopup::branchChosen, this, &MainWindow::onBranchChosen);
        connect(m_branchPopup, &BranchPopup::newBranchRequested, this, [this] {
            if (!m_headHash.isEmpty())
                createBranch(m_headHash, true);
        });
        connect(m_branchPopup, &BranchPopup::fetchClicked, this, [this] {
            if (m_remoteOp == RemoteOp::Fetch)
                cancelRemoteOp();
            else
                startFetch();
        });
        connect(m_branchPopup, &BranchPopup::pullClicked, this, [this] {
            if (m_remoteOp == RemoteOp::Pull)
                cancelRemoteOp();
            else
                startPull();
        });
        connect(m_branchPopup, &BranchPopup::deleteRequested, this, &MainWindow::confirmBranchDelete);
        connect(m_branchPopup, &BranchPopup::previewRequested, this, &MainWindow::previewBranch);
        connect(m_branchPopup, &BranchPopup::compareRequested, this, &MainWindow::onBranchCompare);
        connect(m_branchPopup, &BranchPopup::worktreeChosen, this, &MainWindow::openWorktreeWindow);
    }
    m_branchPopup->setBranches(locals, remotes,
                               m_detached ? QStringLiteral("分离 HEAD @ %1").arg(QString::fromLatin1(m_headHash.left(8))) : QString(),
                               worktrees);
    const BranchEntry* cur = nullptr;
    for (const BranchEntry& b : locals)
        if (b.current)
            cur = &b;
    if (!cur) {
        m_branchPopup->setPullTarget(false, QStringLiteral("分离 HEAD：没有可更新的分支"));
    } else if (cur->gone) { // git pull would fail: "no such ref was fetched"
        m_branchPopup->setPullTarget(false, QStringLiteral("%1 跟踪的 %2 已在远程删除，没有可拉取的提交").arg(cur->name, cur->upstream));
    } else {
        QString tip = cur->upstream.isEmpty()
                          ? QStringLiteral("git pull --rebase --autostash origin %1\n%1 没有跟踪远程分支：从 origin 上的同名分支拉取新提交").arg(cur->name)
                          : QStringLiteral("git pull --rebase --autostash\n把 %1 的新提交拉取到 %2").arg(cur->upstream, cur->name);
        tip += QStringLiteral("；本地未推送的提交变基到最新提交之后\n未提交的修改先自动贮藏，完成后恢复");
        if (cur->behind > 0)
            tip += QStringLiteral("\n上次获取时落后 %1 个提交").arg(cur->behind);
        m_branchPopup->setPullTarget(true, tip);
    }
    updateRemoteStatus();
    if (open)
        m_branchPopup->showBelow(m_branchChip);
}

static QString boldName(const QString& name)
{
    return QStringLiteral("<b>%1</b>").arg(name.toHtmlEscaped());
}

static QString htmlLines(const QString& s)
{
    return s.trimmed().toHtmlEscaped().replace(QLatin1Char('\n'), QLatin1String("<br>"));
}

void MainWindow::confirmBranchDelete(const BranchEntry& b)
{
    if (!m_branchPopup || !BranchPopup::deleteBlocker(b).isEmpty())
        return;
    Git::cancel(m_delCheckProc);
    // what would be lost: the commits of the branch that HEAD does not have
    const QString tip = b.hash.isEmpty() ? QStringLiteral("refs/heads/") + b.name : b.hash;
    m_delCheckProc = Git::runAsync({QStringLiteral("rev-list"), QStringLiteral("--count"), QStringLiteral("--end-of-options"),
                                    QStringLiteral("HEAD..") + tip},
                                   m_dir, this, [this, b](const Git::Result& r) {
                                       if (!m_branchPopup)
                                           return;
                                       const QString here = m_detached ? QStringLiteral("当前 HEAD") : QStringLiteral("当前分支");
                                       const int unmerged = r.ok() ? r.out.trimmed().toInt() : -1;
                                       QString text;
                                       if (unmerged > 0) {
                                           const bool pushed = !b.upstream.isEmpty() && !b.gone && b.ahead == 0;
                                           text = QStringLiteral("分支 %1 有 %2 个提交不在%3中").arg(boldName(b.name)).arg(unmerged).arg(here) +
                                                  (pushed ? QStringLiteral("，但都已在 %1 上。").arg(b.upstream.toHtmlEscaped())
                                                          : QStringLiteral("，删除后只能通过 reflog 找回。")) +
                                                  QStringLiteral("仍要删除？");
                                       } else {
                                           text = QStringLiteral("删除本地分支 %1？").arg(boldName(b.name));
                                           if (unmerged == 0)
                                               text += QStringLiteral("它的提交都已在%1中。").arg(here);
                                       }
                                       m_branchPopup->showPrompt(text, unmerged > 0 ? QStringLiteral("仍然删除") : QStringLiteral("删除"),
                                                                 [this, b] { deleteBranch(b); }, true);
                                   });
}

void MainWindow::deleteBranch(const BranchEntry& b)
{
    if (writeBusy()) {
        flashStatus(QStringLiteral("有 Git 写操作正在进行，请稍候…"));
        return;
    }
    ++m_writeOps;
    if (m_branchPopup)
        m_branchPopup->showPrompt(QStringLiteral("正在删除分支 %1…").arg(boldName(b.name)));
    // -D: the user confirmed after seeing what is not merged (-d would also refuse a branch that
    // HEAD contains but its upstream does not)
    Git::runAsync({QStringLiteral("branch"), QStringLiteral("-D"), QStringLiteral("--"), b.name}, m_dir, this, [this, b](const Git::Result& r) {
        --m_writeOps;
        scheduleCheck(0);
        if (!r.ok()) {
            if (m_branchPopup)
                m_branchPopup->showPrompt(QStringLiteral("删除分支 %1 失败：%2").arg(boldName(b.name), htmlLines(r.errorText())), {}, {}, true);
            else
                warn(QStringLiteral("删除失败"), r.errorText());
            return;
        }
        flashStatus(QStringLiteral("已删除分支 ") + b.name);
        if (previewing() && !m_preview.remote && m_preview.name == b.name)
            exitBranchPreview(); // its ref is gone
        if (!m_branchPopup)
            return;
        queryBranches(false); // refresh the list
        if (b.hash.isEmpty())
            m_branchPopup->showPrompt(QStringLiteral("已删除分支 %1。").arg(boldName(b.name)));
        else
            m_branchPopup->showPrompt(QStringLiteral("已删除分支 %1（原指向 %2）。").arg(boldName(b.name), b.hash.left(8)),
                                      QStringLiteral("撤销"), [this, b] { restoreBranch(b); });
    });
}

void MainWindow::restoreBranch(const BranchEntry& b)
{
    if (writeBusy()) {
        flashStatus(QStringLiteral("有 Git 写操作正在进行，请稍候…"));
        return;
    }
    ++m_writeOps;
    Git::runAsync({QStringLiteral("branch"), QStringLiteral("--"), b.name, b.hash}, m_dir, this, [this, b](const Git::Result& r) {
        if (!r.ok()) {
            --m_writeOps;
            if (m_branchPopup)
                m_branchPopup->showPrompt(QStringLiteral("恢复分支 %1 失败：%2").arg(boldName(b.name), htmlLines(r.errorText())), {}, {}, true);
            else
                warn(QStringLiteral("恢复失败"), r.errorText());
            return;
        }
        auto done = [this, b](const QString& extra) {
            --m_writeOps;
            scheduleCheck(0);
            flashStatus(QStringLiteral("已恢复分支 ") + b.name);
            if (m_branchPopup) {
                queryBranches(false);
                m_branchPopup->showPrompt(QStringLiteral("已恢复分支 %1。").arg(boldName(b.name)) + extra);
            }
        };
        if (b.upstream.isEmpty() || b.gone) {
            done(QString());
            return;
        }
        // deleting the branch dropped its config: track the upstream again
        Git::runAsync({QStringLiteral("branch"), QStringLiteral("--set-upstream-to=") + b.upstream, QStringLiteral("--"), b.name}, m_dir, this,
                      [done, b](const Git::Result& u) {
                          done(u.ok() ? QStringLiteral("继续跟踪 %1。").arg(b.upstream.toHtmlEscaped())
                                      : QStringLiteral("但没能恢复对 %1 的跟踪。").arg(b.upstream.toHtmlEscaped()));
                      });
    });
}

// git refuses to check out a branch that another work tree has checked out; offer that one.
void MainWindow::explainWorktreeBusy(const QString& branch, const QString& path)
{
    QPointer<MainWindow> self(this);
    QPointer<QMessageBox> box = new QMessageBox(QMessageBox::Information, QStringLiteral("切换分支"),
                                                QStringLiteral("分支 “%1” 已在另一个工作树中检出：\n%2").arg(branch, QDir::toNativeSeparators(path)),
                                                QMessageBox::NoButton, this);
    box->setInformativeText(QStringLiteral("同一个分支不能同时在两个工作树里检出。可以打开那个工作树查看和操作它，"
                                           "或者在分支列表里按 Ctrl+Enter 只预览它的提交历史。"));
    QPushButton* open = box->addButton(QStringLiteral("打开该工作树"), QMessageBox::AcceptRole);
    box->addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
    box->setDefaultButton(open);
    prepareDialog(box);
    box->exec();
    const bool doOpen = self && box && box->clickedButton() == open;
    delete box;
    if (doOpen)
        openWorktreeWindow(path);
}

void MainWindow::onBranchChosen(const BranchEntry& b)
{
    if (!b.otherWorktree.isEmpty()) {
        explainWorktreeBusy(b.remote ? b.name.section(QLatin1Char('/'), 1) : b.name, b.otherWorktree);
        return;
    }
    if (!b.remote) {
        if (b.current)
            flashStatus(QStringLiteral("已经在分支 %1 上").arg(b.name));
        else
            switchBranch(b.name, QString(), QString());
        return;
    }
    // Remote branch: everything below works on the remote-tracking ref from the last fetch, so
    // it is local and instant; only "获取远程更新" talks to the network.
    const QString remoteName = b.name;
    const QString branch = remoteName.section(QLatin1Char('/'), 1);
    if (!b.hasLocal) {
        switchBranch(branch, remoteName, QString());
        return;
    }
    if (b.localUpstream == remoteName) {
        if (b.localBehind > 0 && b.localAhead == 0) {
            QPointer<MainWindow> self(this);
            QPointer<QMessageBox> box = new QMessageBox(
                QMessageBox::Question, QStringLiteral("切换分支"),
                QStringLiteral("本地分支 “%1” 跟踪 %2，落后 %3 个提交。").arg(branch, remoteName).arg(b.localBehind),
                QMessageBox::NoButton, this);
            QPushButton* ff = box->addButton(b.localCurrent ? QStringLiteral("快进到最新") : QStringLiteral("切换并快进到最新"), QMessageBox::AcceptRole);
            QPushButton* sw = b.localCurrent ? nullptr : box->addButton(QStringLiteral("仅切换"), QMessageBox::ActionRole);
            box->addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
            box->setDefaultButton(ff);
            prepareDialog(box);
            box->exec();
            const bool doFf = self && box && box->clickedButton() == ff;
            const bool doSw = self && box && sw && box->clickedButton() == sw;
            delete box;
            if (!self)
                return;
            if (doFf)
                switchBranch(branch, QString(), remoteName);
            else if (doSw)
                switchBranch(branch, QString(), QString());
            return;
        }
        if (b.localCurrent) {
            flashStatus(b.localAhead && b.localBehind
                            ? QStringLiteral("已经在分支 %1 上（与 %2 已分叉：领先 %3，落后 %4）").arg(branch, remoteName).arg(b.localAhead).arg(b.localBehind)
                            : QStringLiteral("已经在分支 %1 上").arg(branch));
            return;
        }
        switchBranch(branch, QString(), QString());
        return;
    }
    const QString why = b.localUpstream.isEmpty() ? QStringLiteral("它没有跟踪任何远程分支")
                                                  : QStringLiteral("它跟踪的是 %1").arg(b.localUpstream);
    if (confirm(QStringLiteral("切换分支"),
                QStringLiteral("已存在同名的本地分支 “%1”，但%2，而不是 %3。\n\n切换到这个本地分支？").arg(branch, why, remoteName)))
        switchBranch(branch, QString(), QString());
}

void MainWindow::openRepoMenu()
{
    Git::cancel(m_repoMenuProc);
    m_repoMenuProc = Git::runAsync({QStringLiteral("worktree"), QStringLiteral("list"), QStringLiteral("--porcelain"), QStringLiteral("-z")},
                                   m_dir, this, [this](const Git::Result& r) {
                                       const QVector<WorktreeEntry> trees = r.ok() ? parseWorktrees(r.out, m_opts.repo.root) : QVector<WorktreeEntry>();
                                       auto* menu = new QMenu(this);
                                       menu->setAttribute(Qt::WA_DeleteOnClose);
                                       fillRepoMenu(menu, &trees);
                                       menu->popup(m_repoLabel->mapToGlobal(QPoint(0, m_repoLabel->height() + 2)));
                                   });
}

void MainWindow::fillRepoMenu(QMenu* menu, const QVector<WorktreeEntry>* prefetched)
{
    const QString native = QDir::toNativeSeparators(m_opts.repo.root);
    menu->addAction(QStringLiteral("复制路径"), this, [this, native] { copyText(native, QStringLiteral("路径")); });
    menu->addAction(QStringLiteral("在资源管理器中打开"), this, [this] {
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_opts.repo.root));
    });
    QVector<WorktreeEntry> trees;
    if (prefetched) {
        trees = *prefetched;
    } else {
        const Git::Result r = Git::run({QStringLiteral("worktree"), QStringLiteral("list"), QStringLiteral("--porcelain"), QStringLiteral("-z")}, m_dir, 3000);
        if (r.ok())
            trees = parseWorktrees(r.out, m_opts.repo.root);
    }
    if (trees.size() > 1) {
        // a picker rather than a submenu: it filters, and many work trees scroll instead of
        // filling the screen
        QAction* a = menu->addAction(QStringLiteral("工作树 · %1…").arg(trees.size()), this, [this, trees] {
            QTimer::singleShot(0, this, [this, trees] { showWorktreePicker(trees); }); // once the menu is gone
        });
        a->setObjectName(QStringLiteral("worktrees"));
    }
    menu->addSeparator();
    menu->addAction(QStringLiteral("打开其他仓库…"), this, &MainWindow::openOtherRepo);
}

void MainWindow::showWorktreePicker(const QVector<WorktreeEntry>& trees)
{
    QVector<PickerItem> items;
    for (const WorktreeEntry& t : trees) {
        PickerItem it;
        it.text = worktreeName(t);
        it.detail = QDir::toNativeSeparators(t.path);
        it.info = worktreeInfo(t);
        it.current = t.current;
        it.enabled = !t.current && !t.prunable;
        it.tip = it.detail + QLatin1Char('\n') +
                 (t.current    ? QStringLiteral("当前窗口打开的就是这个工作树")
                  : t.prunable ? QStringLiteral("目录已不存在，可以用 git worktree prune 清理这条记录")
                               : QStringLiteral("回车或点击：在新窗口中打开（已打开则切到那个窗口）"));
        it.action = [this, path = t.path] { openWorktreeWindow(path); };
        items << it;
    }
    openPicker(QStringLiteral("本仓库的工作树 · %1").arg(trees.size()), QStringLiteral("筛选工作树（目录名 / 路径 / 分支，模糊匹配）"),
               items, m_repoLabel);
}

void MainWindow::openPicker(const QString& title, const QString& placeholder, const QVector<PickerItem>& items, QWidget* anchor,
                            const QPoint& at)
{
    if (m_picker)
        m_picker->close();
    auto* p = new PickerPopup(this, title, placeholder);
    m_picker = p;
    p->setItems(items);
    if (anchor)
        p->showBelow(anchor);
    else
        p->showAt(at);
}

void MainWindow::openWorktreeWindow(const QString& path)
{
    const RepoInfo info = RepoInfo::discover(path);
    if (!info.valid()) {
        warn(QStringLiteral("打开工作树"),
                             QStringLiteral("%1 不是可用的工作树（目录可能已被删除）。").arg(QDir::toNativeSeparators(path)));
        return;
    }
    const quint32 key = repoKey(info.root);
    // already open: a window of this process, or of another gitk-ng
    for (QWidget* top : QApplication::topLevelWidgets()) {
        if (auto* w = qobject_cast<MainWindow*>(top); w && repoKey(w->m_opts.repo.root) == key) {
            w->activateFromOtherInstance();
            return;
        }
    }
    if (activateRunningWindow(info.root))
        return;
    saveSettings(); // the new window starts from this one's options
    LaunchOptions o;
    o.repo = info;
    auto* w = new MainWindow(o);
    w->setAttribute(Qt::WA_DeleteOnClose);
    w->move(pos() + QPoint(32, 32));
    w->show();
}

void MainWindow::previewBranch(const BranchEntry& b)
{
    if (b.name.isEmpty())
        return;
    const bool same = previewing() && m_preview.name == b.name && m_preview.remote == b.remote;
    m_preview = b;
    updateScopeButton();
    updatePreviewBar();
    // start at the tip of the branch
    m_pendingSelect = b.hash.toLatin1();
    m_restoreTop = -1;
    m_userMoved = false;
    if (same)
        trySelectPending();
    else
        reload(false);
}

void MainWindow::onBranchCompare(const BranchEntry& b, bool pickOther)
{
    if (b.name.isEmpty() || b.hash.isEmpty())
        return;
    RangeNames sides; // `b` is the old side, as the commit menu's "与 HEAD 比较" has the commit
    sides.oldName = b.name;
    sides.oldHash = b.hash.toLatin1();
    if (!pickOther) {
        if (m_headHash.isEmpty()) { // a branch without commits yet
            flashStatus(QStringLiteral("当前分支还没有提交，没有可比较的内容"));
            return;
        }
        sides.newName = m_detached ? QStringLiteral("HEAD @ %1").arg(shortHash(m_headHash)) : m_headName;
        sides.newHash = m_headHash;
        compareBranches(sides);
        return;
    }
    QVector<PickerItem> items;
    for (const BranchEntry& o : std::as_const(m_branches)) {
        if (o.hash.isEmpty() || (o.remote == b.remote && o.name == b.name))
            continue; // not itself
        RangeNames s = sides;
        s.newName = o.name;
        s.newHash = o.hash.toLatin1();
        PickerItem it;
        it.text = o.name;
        it.group = o.remote ? QStringLiteral("远程分支") : QStringLiteral("本地分支");
        it.current = o.current;
        it.info = o.current ? QStringLiteral("当前分支") : o.time ? relTime(o.time) : QString();
        it.tip = QStringLiteral("比较 %1 → %2\n两个分支最新提交之间的差异").arg(b.name, o.name);
        it.action = [this, s] { compareBranches(s); };
        items << it;
    }
    if (items.isEmpty()) {
        flashStatus(QStringLiteral("没有其他分支可以比较"));
        return;
    }
    // where the branch popup was, once it is gone
    QTimer::singleShot(0, this, [this, items, name = b.name] {
        openPicker(QStringLiteral("比较 %1 与…").arg(name), QStringLiteral("筛选分支（模糊匹配），选中后比较"), items, m_branchChip);
    });
}

void MainWindow::compareBranches(const RangeNames& sides)
{
    if (sides.oldHash.isEmpty() || sides.newHash.isEmpty())
        return;
    showRangeDiff(sides.oldHash, sides.newHash, sides);
    if (sides.onlyOld >= 0 && sides.onlyNew >= 0)
        return;
    // the commits each side has that the other lacks; the diff does not wait for it
    const QByteArray oldHash = sides.oldHash, newHash = sides.newHash;
    Git::runAsync({QStringLiteral("rev-list"), QStringLiteral("--left-right"), QStringLiteral("--count"),
                   QString::fromLatin1(oldHash) + QStringLiteral("...") + QString::fromLatin1(newHash)},
                  m_dir, this, [this, oldHash, newHash](const Git::Result& r) {
                      if (!r.ok() || m_rangeNames.oldHash != oldHash || m_rangeNames.newHash != newHash)
                          return; // another comparison was started meanwhile
                      const QList<QByteArray> n = r.out.simplified().split(' ');
                      if (n.size() != 2)
                          return;
                      m_rangeNames.onlyOld = n[0].toInt();
                      m_rangeNames.onlyNew = n[1].toInt();
                      if (m_shownResult && rangeNamed(m_shownResult->req))
                          rebuildDocument();
                  });
}

void MainWindow::exitBranchPreview(bool reloadLog)
{
    if (!previewing())
        return;
    m_preview = BranchEntry();
    updateScopeButton();
    updatePreviewBar();
    if (reloadLog)
        reload(true);
}

void MainWindow::updatePreviewBar()
{
    if (!previewing()) {
        if (m_previewBar)
            m_previewBar->hide();
        return;
    }
    if (!m_previewBar) {
        m_previewBar = new QFrame(centralWidget());
        m_previewBar->setObjectName(QStringLiteral("previewBar"));
        auto* h = new QHBoxLayout(m_previewBar);
        h->setContentsMargins(10, 4, 8, 4);
        h->setSpacing(8);
        auto* icon = new QLabel(QString(QChar(0xE890)), m_previewBar); // "View"
        icon->setObjectName(QStringLiteral("previewIcon"));
        icon->setFont(Theme::iconFont(10));
        m_previewText = new QLabel(m_previewBar);
        m_previewText->setTextFormat(Qt::RichText);
        m_previewText->setMinimumWidth(80);
        m_previewSwitch = textButton(m_previewBar, QString(), QString());
        m_previewSwitch->setObjectName(QStringLiteral("previewSwitch"));
        m_previewExit = textButton(m_previewBar, QStringLiteral("退出预览"), QStringLiteral("回到之前的引用范围"));
        m_previewExit->setObjectName(QStringLiteral("previewExit"));
        h->addWidget(icon);
        h->addWidget(m_previewText, 1);
        h->addWidget(m_previewSwitch);
        h->addWidget(m_previewExit);
        connect(m_previewSwitch, &QToolButton::clicked, this, [this] {
            const BranchEntry b = m_preview;
            if (!b.otherWorktree.isEmpty())
                openWorktreeWindow(b.otherWorktree);
            else
                onBranchChosen(b); // a successful switch ends the preview
        });
        connect(m_previewExit, &QToolButton::clicked, this, [this] { exitBranchPreview(); });
        static_cast<QVBoxLayout*>(centralWidget()->layout())->insertWidget(1, m_previewBar);
    }
    const BranchEntry& b = m_preview;
    const QString here = m_detached ? QStringLiteral("分离 HEAD") : boldName(m_headName);
    m_previewText->setText(QStringLiteral("正在预览%1 %2 的提交历史 · 没有切换分支，工作区仍在 %3")
                               .arg(b.remote ? QStringLiteral("远程分支") : QStringLiteral("分支"), boldName(b.name), here));
    m_previewText->setToolTip(b.tip);
    const QString local = b.remote ? b.name.section(QLatin1Char('/'), 1) : b.name;
    QString sw;
    if (!b.otherWorktree.isEmpty())
        sw = QStringLiteral("打开它所在的工作树");
    else if (!b.remote)
        sw = QStringLiteral("切换到此分支");
    else if (!b.localCurrent)
        sw = b.hasLocal ? QStringLiteral("切换到本地分支 %1").arg(local) : QStringLiteral("检出为本地分支 %1").arg(local);
    m_previewSwitch->setText(sw);
    m_previewSwitch->setToolTip(b.otherWorktree.isEmpty() ? QString() : QDir::toNativeSeparators(b.otherWorktree));
    m_previewSwitch->setVisible(!sw.isEmpty());
    m_previewBar->show();
}

// ---------------------------------------------------------------- fetch

namespace {

// One line of `git fetch --progress` / `git pull --progress` output, for the status bar.
QString describeFetchProgress(const QString& line)
{
    if (line.startsWith(QLatin1String("Fetching ")))
        return QStringLiteral("正在获取 %1").arg(line.mid(9));
    static const QRegularExpression re(QStringLiteral("^(remote: )?([A-Za-z ]+):\\s+(\\d+)%(.*)$"));
    if (const auto m = re.match(line); m.hasMatch()) {
        static const QHash<QString, QString> names{
            {QStringLiteral("Enumerating objects"), QStringLiteral("枚举对象")},
            {QStringLiteral("Counting objects"), QStringLiteral("统计对象")},
            {QStringLiteral("Compressing objects"), QStringLiteral("压缩对象")},
            {QStringLiteral("Receiving objects"), QStringLiteral("接收对象")},
            {QStringLiteral("Resolving deltas"), QStringLiteral("处理差异")},
            {QStringLiteral("Checking connectivity"), QStringLiteral("检查连通性")}};
        const QString key = m.captured(2).trimmed();
        // "Receiving objects:  45% (123/456), 1.20 MiB | 600.00 KiB/s"
        QString extra;
        const QString rest = m.captured(4);
        if (const qsizetype comma = rest.indexOf(QLatin1Char(',')); comma >= 0)
            extra = rest.mid(comma + 1).remove(QStringLiteral(", done.")).trimmed();
        if (extra.startsWith(QLatin1String("done")))
            extra.clear();
        return (m.captured(1).isEmpty() ? QString() : QStringLiteral("远程")) + names.value(key, key) +
               QStringLiteral(" %1%").arg(m.captured(3)) + (extra.isEmpty() ? QString() : QStringLiteral(" · ") + extra);
    }
    if (line.startsWith(QLatin1String("From ")))
        return QStringLiteral("更新引用：%1").arg(line.mid(5));
    // the rest of `git pull --rebase --autostash`
    static const QRegularExpression reRebase(QStringLiteral("^Rebasing \\((\\d+)/(\\d+)\\)"));
    if (const auto m = reRebase.match(line); m.hasMatch())
        return QStringLiteral("变基 %1/%2").arg(m.captured(1), m.captured(2));
    if (line.startsWith(QLatin1String("Created autostash")))
        return QStringLiteral("已自动贮藏未提交的修改");
    if (line.startsWith(QLatin1String("Applied autostash")))
        return QStringLiteral("已恢复贮藏的修改");
    if (line.startsWith(QLatin1String("Updating ")) || line == QLatin1String("Fast-forward"))
        return QStringLiteral("快进");
    if (line.startsWith(QLatin1String("Successfully rebased")))
        return QStringLiteral("变基完成");
    return line.left(80);
}

// What git said when a fetch / pull failed: its messages, without the progress, the hints and
// the refs it did update; the last lines (the failure comes last).
QString remoteMessages(const QByteArray& out)
{
    static const QRegularExpression eol(QStringLiteral("[\r\n]+"));
    // "Receiving objects:  45% (…)", "remote: Counting objects: 100% (…), done." (also translated)
    static const QRegularExpression progress(QStringLiteral("^(?:remote: |远程：)?[^:：]{1,60}[:：]\\s*\\d+%"));
    QStringList keep;
    for (const QString& raw : QString::fromUtf8(out).split(eol, Qt::SkipEmptyParts)) {
        const QString l = raw.trimmed();
        if (l.isEmpty() || l.startsWith(QLatin1String("hint:")) || l.startsWith(QLatin1String("From ")) ||
            l.contains(QLatin1String(" -> ")) || progress.match(l).hasMatch())
            continue;
        keep << l;
    }
    return keep.mid(std::max<qsizetype>(0, keep.size() - 8)).join(QLatin1Char('\n'));
}

// The likely cause of a failed fetch / pull, in plain words (empty: not recognised). `cmd`:
// "git pull" / "git fetch".
QString remoteDiagnosis(const QString& said, const QString& cmd)
{
    auto has = [&](const char* s) { return said.contains(QLatin1String(s), Qt::CaseInsensitive); };
    if (has("terminal prompts disabled") || has("could not read Username") || has("could not read Password") ||
        has("Authentication failed") || has("Permission denied") || has("Access denied") || has("returned error: 401") ||
        has("returned error: 403"))
        return QStringLiteral("远程需要身份验证：请先在终端里执行一次 %1 完成登录（或配置 Git Credential Manager / SSH 密钥），"
                              "之后这里就能直接执行。")
            .arg(cmd);
    if (has("certificate"))
        return QStringLiteral("远程的 HTTPS 证书校验失败（公司网络的代理常会替换证书）：可以试试 "
                              "git config --global http.sslBackend schannel。");
    if (has("timed out") || has("Timeout was reached") || has("Operation too slow"))
        return QStringLiteral("连接远程超时：网络不通或太慢，或者需要代理 / VPN。");
    if (has("Could not resolve host") || has("Could not resolve hostname") || has("Name or service not known") ||
        has("No such host"))
        return QStringLiteral("找不到远程主机（域名解析失败）：检查网络连接、DNS 或代理设置。");
    if (has("Connection refused") || has("Couldn't connect to server") || has("Failed to connect") || has("Proxy CONNECT aborted"))
        return QStringLiteral("连不上远程服务器：检查网络连接、代理 / VPN，或者远程服务是否可用。");
    if (has("Connection reset") || has("Connection was reset") || has("Connection was aborted") || has("early EOF") ||
        has("RPC failed") || has("unexpected disconnect") || has("SSL_read") || has("SSL_connect") || has("schannel"))
        return QStringLiteral("与远程的连接中断了：多半是网络不稳定或代理问题，可以稍后重试。");
    if (has("Repository not found") || has("does not appear to be a git repository") || has("couldn't find remote ref"))
        return QStringLiteral("远程没有这个仓库或分支，或者当前账号无权访问。");
    return {};
}

// The branch checked out in this work tree, as it is now (the last `git status` may be older).
struct HeadBranch {
    QString error;    // reading it failed (HEAD unreadable, no commit yet)
    QString name;     // empty: detached HEAD
    QString upstream; // "origin/main"; empty: none
    QByteArray tip;
    bool gone = false; // the upstream was deleted on the remote, as of the last fetch
    int behind = 0;    // behind the upstream, as of the last fetch
};

void queryHeadBranch(const QString& dir, QObject* context, std::function<void(const HeadBranch&)> fn)
{
    // --points-at: only the branches at HEAD get their ahead / behind counted
    Git::runAsync({QStringLiteral("for-each-ref"), QStringLiteral("--points-at=HEAD"),
                   QStringLiteral("--format=%(HEAD)%09%(refname)%09%(upstream:short)%09%(objectname)%09%(upstream:track,nobracket)"),
                   QStringLiteral("refs/heads")},
                  dir, context, [fn](const Git::Result& r) {
                      HeadBranch h;
                      if (!r.ok()) {
                          h.error = r.errorText();
                          if (h.error.isEmpty())
                              h.error = QStringLiteral("git for-each-ref 退出码 %1").arg(r.exitCode);
                          fn(h);
                          return;
                      }
                      for (const QByteArray& line : r.out.split('\n')) {
                          const QList<QByteArray> f = line.split('\t');
                          if (f.size() < 5 || f[0] != "*" || !f[1].startsWith("refs/heads/"))
                              continue;
                          h.name = QString::fromUtf8(f[1].mid(11));
                          h.upstream = QString::fromUtf8(f[2]);
                          h.tip = f[3];
                          const TrackInfo t = parseTrack(f[4]);
                          h.gone = t.gone;
                          h.behind = t.behind;
                          break;
                      }
                      fn(h);
                  });
}

// The commit `git pull` rebased onto: the first line of FETCH_HEAD not marked not-for-merge.
// Empty when it cannot be read.
QByteArray readFetchHead(const QString& gitDir)
{
    QFile f(gitDir + QStringLiteral("/FETCH_HEAD"));
    if (!f.open(QIODevice::ReadOnly))
        return {};
    for (const QByteArray& line : f.readAll().split('\n')) {
        const QList<QByteArray> c = line.split('\t');
        if (c.size() >= 2 && c[0].size() >= 40 && c[1].isEmpty())
            return c[0];
    }
    return {};
}

// What git said about a stopped rebase ("CONFLICT (add/add): …", "error: could not apply …"),
// without the progress and the hints.
QString rebaseMessages(const QByteArray& out)
{
    static const QRegularExpression eol(QStringLiteral("[\r\n]+"));
    QStringList keep;
    for (const QString& l : QString::fromUtf8(out).split(eol, Qt::SkipEmptyParts))
        if (l.startsWith(QLatin1String("CONFLICT")) || l.startsWith(QLatin1String("error:")))
            keep << l.trimmed();
    return keep.join(QLatin1Char('\n'));
}

// The first lines of git's output under a message in the popup's strip.
QString detailHtml(const QString& details, int lines)
{
    const QStringList l = details.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    return l.isEmpty() ? QString() : QStringLiteral("<br>") + htmlLines(l.mid(0, lines).join(QLatin1Char('\n')));
}

// "a.txt、b.txt、c.txt 等 7 个文件"
QString someFiles(const QStringList& files)
{
    QString s = files.mid(0, 3).join(QStringLiteral("、"));
    if (files.size() > 3)
        s += QStringLiteral(" 等 %1 个文件").arg(files.size());
    return s;
}

QStringList splitLines(const QByteArray& out)
{
    return QString::fromUtf8(out).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
}

} // namespace

QString MainWindow::lastFetchText() const
{
    qint64 t = 0; // FETCH_HEAD lives in the per-worktree git dir
    for (const QString& dir : {m_opts.repo.gitDir, m_opts.repo.commonDir}) {
        const QFileInfo fi(dir + QStringLiteral("/FETCH_HEAD"));
        if (fi.exists())
            t = std::max(t, fi.lastModified().toSecsSinceEpoch());
    }
    return t ? QStringLiteral("上次获取：%1").arg(relTime(t)) : QStringLiteral("尚未获取过远程更新");
}

void MainWindow::startFetch()
{
    if (m_fetchProc || m_pullStarting) {
        if (m_remoteOp == RemoteOp::Pull || m_pullStarting)
            flashStatus(QStringLiteral("正在更新当前分支，完成后再获取远程更新"));
        return;
    }
    startRemoteProc(RemoteOp::Fetch, {QStringLiteral("fetch"), QStringLiteral("--all"), QStringLiteral("--prune"), QStringLiteral("--progress")});
}

void MainWindow::startPull()
{
    if (m_fetchProc) {
        if (m_remoteOp == RemoteOp::Fetch)
            flashStatus(QStringLiteral("正在获取远程更新，完成后再更新当前分支"));
        return;
    }
    if (writeBusy()) {
        flashStatus(QStringLiteral("有 Git 写操作正在进行，请稍候…"));
        return;
    }
    if (rebaseInProgress()) {
        offerRebaseAbort(QStringLiteral("仓库正停在一次变基的中途，先继续完成或中止它，才能更新分支。"), QString());
        return;
    }
    m_pullStarting = true;
    ++m_pullGen;
    queryHeadBranch(m_dir, this, [this](const HeadBranch& h) {
        m_pullStarting = false;
        if (m_fetchProc)
            return; // started meanwhile (a double click)
        if (!h.error.isEmpty()) {
            reportPull(QStringLiteral("读取当前分支失败。"), true, h.error);
            return;
        }
        if (h.name.isEmpty()) {
            reportPull(QStringLiteral("当前是分离 HEAD，没有可更新的分支。"), true);
            return;
        }
        if (h.gone) { // git pull: "no such ref was fetched"
            reportPull(QStringLiteral("分支 “%1” 跟踪的 %2 已在远程删除，没有可拉取的提交（如果远程又重建了它，先获取远程更新）。")
                           .arg(h.name, h.upstream),
                       true);
            return;
        }
        m_pullBranch = h.name;
        m_pullFrom = h.upstream.isEmpty() ? QStringLiteral("origin/") + h.name : h.upstream;
        m_pullBefore = h.tip;
        QStringList args{QStringLiteral("pull"), QStringLiteral("--rebase"), QStringLiteral("--autostash"), QStringLiteral("--progress")};
        if (h.upstream.isEmpty()) // nothing tracked: the branch of the same name on origin
            args << QStringLiteral("origin") << h.name;
        startRemoteProc(RemoteOp::Pull, args);
    });
}

void MainWindow::startRemoteProc(RemoteOp op, const QStringList& args)
{
    // Not Git::runAsync: progress is read while it runs, and it can be cancelled. No busy cursor
    // either — the UI stays fully usable during a slow fetch.
    auto* p = new QProcess(this);
    Git::setup(*p, m_dir); // GIT_TERMINAL_PROMPT=0: a missing credential fails instead of hanging
    p->setProcessChannelMode(QProcess::MergedChannels); // pull reports on stdout, too
    p->setArguments(Git::baseArgs() + args);
    m_fetchProc = p;
    m_remoteOp = op;
    m_pullIntegratingLatch = false;
    m_remoteRefsDoneLatch = false;
    m_fetchOut.clear();
    m_fetchPhase = QStringLiteral("正在连接…");
    m_fetchClock.start();
    m_fetchHeard = 0;
    m_fetchTick.start();
    connect(p, &QProcess::readyReadStandardOutput, this, &MainWindow::onRemoteOutput);
    connect(p, &QProcess::finished, this, [this, p](int code, QProcess::ExitStatus st) {
        onRemoteFinished(p, st == QProcess::NormalExit && code == 0, QString());
    });
    connect(
        p, &QProcess::errorOccurred, this,
        [this, p](QProcess::ProcessError e) {
            if (e == QProcess::FailedToStart)
                onRemoteFinished(p, false, QStringLiteral("无法启动 git：") + p->errorString());
        },
        Qt::QueuedConnection);
    p->start();
    updateRemoteStatus();
}

bool MainWindow::pullIntegrating() const
{
    if (m_remoteOp != RemoteOp::Pull || !m_fetchProc)
        return false;
    if (m_pullIntegratingLatch)
        return true;
    for (const char* s : {"Created autostash", "Rebasing (", "Successfully rebased", "Fast-forward", "CONFLICT ("})
        if (m_fetchOut.contains(s))
            return true;
    return rebaseInProgress() || QFileInfo::exists(m_opts.repo.gitDir + QStringLiteral("/MERGE_AUTOSTASH"));
}

void MainWindow::cancelRemoteOp()
{
    QProcess* p = m_fetchProc;
    if (!p)
        return;
    if (pullIntegrating()) {
        flashStatus(QStringLiteral("分支 %1 已开始变基，不能中途取消，请等它完成").arg(m_pullBranch));
        updateRemoteStatus();
        return;
    }
    const RemoteOp op = m_remoteOp;
    m_fetchProc = nullptr;
    m_remoteOp = RemoteOp::None;
    m_pullIntegratingLatch = false;
    m_remoteRefsDoneLatch = false;
    p->disconnect();
    Git::killTree(p); // `git pull` alone: its `git fetch` would go on
    p->waitForFinished(2000); // else ~QProcess warns, and waits anyway
    p->deleteLater();
    m_fetchTick.stop();
    updateRemoteStatus();
    flashStatus(op == RemoteOp::Pull ? QStringLiteral("已取消更新分支 %1").arg(m_pullBranch) : QStringLiteral("已取消获取远程更新"));
    scheduleCheck(0); // some refs may already be updated
}

bool MainWindow::waitingOnRemote() const
{
    if (!m_fetchProc || pullIntegrating())
        return false;
    // `fetch --all` goes through the remotes in turn, "Fetching origin" first
    const qsizetype from = m_fetchOut.lastIndexOf("Fetching ");
    const QByteArray cur = from < 0 ? m_fetchOut : m_fetchOut.mid(from);
    if (from < 0 && m_remoteRefsDoneLatch)
        return false;
    // refs written ("abc..def  main -> origin/main", "* branch  main -> FETCH_HEAD"), the pull
    // with nothing to do, git's housekeeping afterwards (quiet, and it can take a while)
    for (const char* s : {" -> ", "Already up to date", "Auto packing"})
        if (cur.contains(s))
            return false;
    return true;
}

int MainWindow::remoteQuietSecs() const
{
    return waitingOnRemote() ? int((m_fetchClock.elapsed() - m_fetchHeard) / 1000) : 0;
}

void MainWindow::onRemoteTick()
{
    QProcess* p = m_fetchProc;
    if (!p || remoteQuietSecs() < kRemoteTimeoutSecs) {
        updateRemoteStatus();
        return;
    }
    p->disconnect(this); // its finished() must not report it a second time
    Git::killTree(p);
    p->waitForFinished(2000);
    const QString cmd = m_remoteOp == RemoteOp::Pull ? QStringLiteral("git pull") : QStringLiteral("git fetch");
    onRemoteFinished(p, false,
                     QStringLiteral("超时：远程连续 %1 秒没有任何响应，已停止 %2。可能是网络不通或需要代理 / VPN、远程服务器无响应，"
                                    "或者 git 在等待登录（凭据管理器的登录窗口可能被其他窗口挡住了）。可以在终端里执行 %2 看看卡在哪一步。")
                         .arg(kRemoteTimeoutSecs)
                         .arg(cmd));
}

void MainWindow::onRemoteOutput()
{
    if (!m_fetchProc)
        return;
    const QByteArray more = m_fetchProc->readAllStandardOutput();
    if (more.isEmpty())
        return;
    m_fetchHeard = m_fetchClock.elapsed();
    m_fetchOut += more;
    if (m_fetchOut.size() > 256 * 1024) {
        // Preserve phase milestones before discarding older output so pullIntegrating() and
        // waitingOnRemote() never regress on very large fetches/rebases.
        if (m_remoteOp == RemoteOp::Pull) {
            for (const char* s : {"Created autostash", "Rebasing (", "Successfully rebased", "Fast-forward", "CONFLICT ("})
                if (m_fetchOut.contains(s))
                    m_pullIntegratingLatch = true;
        }
        const qsizetype from = m_fetchOut.lastIndexOf("Fetching ");
        const QByteArray cur = from < 0 ? m_fetchOut : m_fetchOut.mid(from);
        if (from >= 0)
            m_remoteRefsDoneLatch = false;
        for (const char* s : {" -> ", "Already up to date", "Auto packing"})
            if (cur.contains(s))
                m_remoteRefsDoneLatch = true;
        m_fetchOut = m_fetchOut.right(64 * 1024);
    }
    // progress updates end with '\r', messages with '\n': show the latest complete one
    auto isEol = [](char c) { return c == '\r' || c == '\n'; };
    qsizetype e = std::max(m_fetchOut.lastIndexOf('\r'), m_fetchOut.lastIndexOf('\n'));
    while (e > 0 && isEol(m_fetchOut[e - 1]))
        --e;
    if (e <= 0)
        return;
    qsizetype s = e;
    while (s > 0 && !isEol(m_fetchOut[s - 1]))
        --s;
    const QString line = QString::fromUtf8(m_fetchOut.mid(s, e - s)).trimmed();
    if (!line.isEmpty()) {
        m_fetchPhase = describeFetchProgress(line);
        updateRemoteStatus();
    }
}

void MainWindow::onRemoteFinished(QProcess* p, bool ok, const QString& why)
{
    if (p != m_fetchProc) // cancelled
        return;
    m_fetchOut += p->readAllStandardOutput();
    const RemoteOp op = m_remoteOp;
    m_fetchProc = nullptr;
    m_remoteOp = RemoteOp::None;
    m_pullIntegratingLatch = false;
    m_remoteRefsDoneLatch = false;
    p->deleteLater();
    m_fetchTick.stop();
    const double secs = m_fetchClock.elapsed() / 1000.0;
    scheduleCheck(0); // refs moved: refresh the graph
    updateRemoteStatus();
    const QString cmd = op == RemoteOp::Pull ? QStringLiteral("git pull") : QStringLiteral("git fetch");
    QString err;
    if (!ok) {
        // first the cause in plain words (as far as it is known), then what git said
        const QString said = remoteMessages(m_fetchOut);
        QStringList parts;
        if (const QString cause = why.isEmpty() ? remoteDiagnosis(said, cmd) : why; !cause.isEmpty())
            parts << cause;
        if (!said.isEmpty())
            parts << said;
        if (parts.isEmpty())
            parts << QStringLiteral("%1 退出码 %2").arg(cmd).arg(p->exitCode());
        err = parts.join(QLatin1Char('\n'));
    }
    if (op == RemoteOp::Pull)
        finishPull(ok, secs, err);
    else
        finishFetch(ok, secs, err);
}

void MainWindow::finishFetch(bool ok, double secs, const QString& err)
{
    if (ok) {
        const QString done = QStringLiteral("已获取远程更新（用时 %1 秒）").arg(secs, 0, 'f', 1);
        flashStatus(done);
        queryBranches(false); // refresh an open branch popup
        // fetching moved origin/… only: say so when the current branch is behind now
        queryHeadBranch(m_dir, this, [this, done](const HeadBranch& h) {
            if (h.behind <= 0 || h.upstream.isEmpty() || m_fetchProc)
                return;
            const QString behind = QStringLiteral("当前分支 %1 落后 %2 %3 个提交").arg(h.name, h.upstream).arg(h.behind);
            flashStatus(done + QStringLiteral(" · ") + behind + QStringLiteral("，可用“更新当前分支”拉取"));
            if (m_branchPopup) // no action: Enter, typed meanwhile, must not start a pull
                m_branchPopup->showPrompt(QStringLiteral("已获取远程更新。当前分支 %1 落后 %2 %3 个提交，点“更新当前分支”把它更新到最新。")
                                              .arg(boldName(h.name), h.upstream.toHtmlEscaped())
                                              .arg(h.behind));
        });
        return;
    }
    flashStatus(QStringLiteral("获取远程更新失败"));
    if (m_branchPopup) { // a dialog would close the popup: report it in place
        m_branchPopup->setRemoteState(RemoteOp::None, QStringLiteral("获取失败"), err);
        m_branchPopup->showPrompt(htmlLines(QStringLiteral("获取远程更新失败。")) + detailHtml(err, 4), {}, {}, true);
        return;
    }
    QPointer<QMessageBox> box = new QMessageBox(QMessageBox::Warning, QStringLiteral("获取远程更新失败"),
                                                QStringLiteral("git fetch --all --prune 失败"), QMessageBox::Ok, this);
    setOutputText(box, err);
    prepareDialog(box);
    box->exec();
    delete box;
}

void MainWindow::finishPull(bool ok, double secs, const QString& err)
{
    const QString branch = m_pullBranch;
    const int pullGen = m_pullGen;
    if (!ok) {
        if (rebaseInProgress()) { // stopped on a conflict: name the files
            flashStatus(QStringLiteral("更新分支 %1 时变基遇到冲突").arg(branch));
            QString why = rebaseMessages(m_fetchOut);
            if (why.isEmpty())
                why = err;
            Git::runAsync({QStringLiteral("diff"), QStringLiteral("--name-only"), QStringLiteral("--diff-filter=U")}, m_dir, this,
                          [this, pullGen, branch, why](const Git::Result& r) {
                              if (pullGen != m_pullGen)
                                  return;
                              const QStringList files = splitLines(r.out);
                              offerRebaseAbort(QStringLiteral("更新分支 “%1” 时，变基遇到冲突%2，仓库停在了变基的中途。")
                                                   .arg(branch, files.isEmpty() ? QString() : QStringLiteral("（%1）").arg(someFiles(files))),
                                               why);
                          });
            return;
        }
        reportPull(QStringLiteral("更新分支 “%1” 失败。").arg(branch), true, err);
        return;
    }
    queryBranches(false); // refresh an open branch popup
    // What came in: the commits of the fetched branch that the old tip did not have; the local
    // ones now on top of it (not those the rebase dropped, already upstream). FETCH_HEAD is read
    // right away: a fetch started meanwhile would rewrite it.
    QByteArray fetched = readFetchHead(m_opts.repo.gitDir);
    if (fetched.isEmpty())
        fetched = "FETCH_HEAD";
    const QString onto = QString::fromLatin1(fetched);
    struct Outcome {
        int theirs = -1, mine = -1;
        QStringList conflicts; // the stashed changes did not apply again: kept in the stash
        QString tip;           // the fetched tip: "7ac217a（3 天前）"
        int pending = 4;
    };
    auto o = std::make_shared<Outcome>();
    auto done = [this, pullGen, o, branch, from = m_pullFrom, secs] {
        if (--o->pending > 0 || pullGen != m_pullGen)
            return;
        const QString took = QStringLiteral("（用时 %1 秒）").arg(secs, 0, 'f', 1);
        QString text;
        if (o->theirs == 0) // what was compared: "up to date" alone reads as if nothing had been checked
            text = QStringLiteral("分支 “%1” 已是最新%2：").arg(branch, took) +
                   (o->tip.isEmpty() ? QStringLiteral("%1 上没有新提交。").arg(from)
                                     : QStringLiteral("%1 的最新提交 %2 已在本地分支中。").arg(from, o->tip)) +
                   (o->mine > 0 ? QStringLiteral("本地有 %1 个提交尚未推送。").arg(o->mine) : QString());
        else if (o->theirs > 0)
            text = QStringLiteral("已更新分支 “%1”：拉取了 %2 个新提交").arg(branch).arg(o->theirs) +
                   (o->mine > 0 ? QStringLiteral("，本地的 %1 个提交已变基到它们之后").arg(o->mine) : QString()) + took +
                   QStringLiteral("。");
        else
            text = QStringLiteral("已更新分支 “%1”%2。").arg(branch, took);
        if (o->conflicts.isEmpty()) {
            reportPull(text, false);
            return;
        }
        reportPull(text + QStringLiteral("但恢复自动贮藏的修改时有冲突（%1）：这些修改仍保存在贮藏里"
                                         "（git stash list），解决冲突后可以用 git stash drop 删掉它。")
                              .arg(someFiles(o->conflicts)),
                   true);
    };
    auto count = [](const Git::Result& r) { return r.ok() ? r.out.trimmed().toInt() : -1; };
    Git::runAsync({QStringLiteral("rev-list"), QStringLiteral("--count"), QString::fromLatin1(m_pullBefore) + QStringLiteral("..") + onto},
                  m_dir, this, [o, done, count](const Git::Result& r) {
                      o->theirs = count(r);
                      done();
                  });
    Git::runAsync({QStringLiteral("rev-list"), QStringLiteral("--count"), onto + QStringLiteral("..HEAD")}, m_dir, this,
                  [o, done, count](const Git::Result& r) {
                      o->mine = count(r);
                      done();
                  });
    Git::runAsync({QStringLiteral("diff"), QStringLiteral("--name-only"), QStringLiteral("--diff-filter=U")}, m_dir, this,
                  [o, done](const Git::Result& r) {
                      o->conflicts = splitLines(r.out);
                      done();
                  });
    Git::runAsync({QStringLiteral("log"), QStringLiteral("-1"), QStringLiteral("--format=%h%x09%ct"), onto, QStringLiteral("--")}, m_dir,
                  this, [o, done](const Git::Result& r) {
                      const QList<QByteArray> f = r.out.trimmed().split('\t');
                      if (r.ok() && f.size() == 2)
                          o->tip = QStringLiteral("%1（%2）").arg(QString::fromLatin1(f[0]), relTime(f[1].toLongLong()));
                      done();
                  });
}

// In the popup's strip when it is open (a dialog would close it); otherwise problems in a
// dialog and the rest in the status bar.
void MainWindow::reportPull(const QString& text, bool problem, const QString& details)
{
    flashStatus(text);
    if (m_branchPopup) {
        m_branchPopup->showPrompt(htmlLines(text) + detailHtml(details, 4), {}, {}, problem);
        return;
    }
    if (problem)
        warn(QStringLiteral("更新当前分支"), text, details);
}

bool MainWindow::rebaseInProgress() const
{
    const QString g = m_opts.repo.gitDir;
    return QFileInfo::exists(g + QStringLiteral("/rebase-merge")) ||
           (QFileInfo::exists(g + QStringLiteral("/rebase-apply")) && !QFileInfo::exists(g + QStringLiteral("/rebase-apply/applying")));
}

void MainWindow::offerRebaseAbort(const QString& text, const QString& details)
{
    const QString hint = QStringLiteral("可以解决冲突后执行 git add 和 git rebase --continue 继续；"
                                        "中止变基则回到变基开始前的状态，自动贮藏的修改也会恢复。");
    if (m_branchPopup) {
        m_branchPopup->showPrompt(htmlLines(text) + detailHtml(details, 3) + QStringLiteral("<br>") + htmlLines(hint),
                                  QStringLiteral("中止变基"), [this] { abortRebase(); }, true);
        return;
    }
    QPointer<MainWindow> self(this);
    QPointer<QMessageBox> box = new QMessageBox(QMessageBox::Warning, QStringLiteral("更新当前分支"), text, QMessageBox::NoButton, this);
    if (details.isEmpty())
        box->setInformativeText(hint);
    else
        setOutputText(box, details, true, hint);
    QPushButton* abort = box->addButton(QStringLiteral("中止变基"), QMessageBox::AcceptRole);
    box->addButton(QStringLiteral("稍后处理"), QMessageBox::RejectRole);
    box->setDefaultButton(abort);
    prepareDialog(box);
    box->exec();
    const bool doAbort = self && box && box->clickedButton() == abort;
    delete box;
    if (doAbort)
        abortRebase();
}

void MainWindow::abortRebase()
{
    if (writeBusy()) {
        flashStatus(QStringLiteral("有 Git 写操作正在进行，请稍候…"));
        return;
    }
    ++m_writeOps;
    flashStatus(QStringLiteral("正在中止变基…"));
    Git::runAsync({QStringLiteral("rebase"), QStringLiteral("--abort")}, m_dir, this, [this](const Git::Result& r) {
        --m_writeOps;
        scheduleCheck(0);
        if (!r.ok()) {
            reportPull(QStringLiteral("中止变基失败。"), true, r.errorText());
            return;
        }
        reportPull(QStringLiteral("已中止变基，分支回到了变基开始前的状态。"), false);
        if (m_branchPopup)
            queryBranches(false);
    });
}

void MainWindow::updateRemoteStatus()
{
    const bool busy = !m_fetchProc.isNull();
    // silent for a while: say so (and that it will not wait for ever)
    const int quiet = busy ? remoteQuietSecs() : 0;
    const bool stalled = quiet >= kRemoteQuietNoticeSecs;
    const QString secs = !busy    ? QString()
                         : stalled ? QStringLiteral("远程 %1 秒无响应").arg(quiet)
                                   : QStringLiteral("%1 秒").arg(m_fetchClock.elapsed() / 1000);
    const QString tip = stalled ? QStringLiteral("远程连续 %1 秒没有响应时会自动停止并报告超时；也可以现在取消。").arg(kRemoteTimeoutSecs)
                                : QString();
    const bool pull = m_remoteOp == RemoteOp::Pull;
    const bool cancellable = !pullIntegrating();
    if (m_fetchLabel) {
        const QString what = pull ? QStringLiteral("正在更新分支 %1").arg(m_pullBranch) : QStringLiteral("正在获取远程更新");
        m_fetchLabel->setText(busy ? QStringLiteral("%1 · %2 · %3").arg(what, m_fetchPhase, secs) : QString());
        m_fetchLabel->setToolTip(tip);
        m_fetchLabel->setVisible(busy);
        m_fetchCancel->setToolTip(!cancellable ? QStringLiteral("已开始变基，不能中途取消")
                                  : pull       ? QStringLiteral("停止 git pull")
                                               : QStringLiteral("停止 git fetch"));
        m_fetchCancel->setEnabled(cancellable);
        m_fetchCancel->setVisible(busy);
    }
    if (m_branchPopup)
        m_branchPopup->setRemoteState(busy ? m_remoteOp : RemoteOp::None,
                                      busy ? QStringLiteral("%1 · %2").arg(m_fetchPhase, secs) : lastFetchText(), tip, cancellable);
}

void MainWindow::switchBranch(const QString& branch, const QString& track, const QString& ffTo, bool allowStash)
{
    if (writeBusy()) {
        flashStatus(QStringLiteral("有 Git 写操作正在进行，请稍候…"));
        return;
    }
    QStringList args{QStringLiteral("switch")};
    if (!track.isEmpty())
        args << QStringLiteral("-c") << branch << QStringLiteral("--track") << track;
    else
        args << QStringLiteral("--") << branch;
    const QString what = track.isEmpty() ? QStringLiteral("切换到分支 ") + branch
                                         : QStringLiteral("新建本地分支 %1（跟踪 %2）").arg(branch, track);
    ++m_writeOps;
    flashStatus(what + QStringLiteral("…"));
    pushBusyCursor();
    Git::runAsync(args, m_dir, this, [this, branch, track, ffTo, what, allowStash](const Git::Result& r) {
        --m_writeOps;
        popBusyCursor();
        if (r.ok()) {
            exitBranchPreview(); // switched for real: the scope applies again
            if (!ffTo.isEmpty())
                runGitOp({QStringLiteral("merge"), QStringLiteral("--ff-only"), QStringLiteral("--"), ffTo}, QStringLiteral("快进到 ") + ffTo);
            else
                flashStatus(what + QStringLiteral(" — 完成"));
            scheduleCheck(0);
            return;
        }
        scheduleCheck(0);
        const QString errText = r.errorText();
        // "fatal: 'x' is already used by worktree at 'D:/y'" (older git: "is already checked out at")
        static const QRegularExpression reBusy(QStringLiteral("is already (?:used by worktree|checked out) at '([^']+)'"));
        if (const auto m = reBusy.match(errText); m.hasMatch()) {
            explainWorktreeBusy(branch, m.captured(1));
            return;
        }
        const bool untrackedConflict = errText.contains(QLatin1String("untracked working tree files would be overwritten"));
        const bool localConflict = allowStash && !untrackedConflict &&
                                   (errText.contains(QLatin1String("local changes to the following files would be overwritten")) ||
                                    errText.contains(QLatin1String("would be overwritten by checkout")) ||
                                    errText.contains(QLatin1String("would be overwritten by merge")));
        if (localConflict) {
            QPointer<MainWindow> self(this);
            QPointer<QMessageBox> box = new QMessageBox(QMessageBox::Warning, QStringLiteral("切换分支"),
                                                        what + QStringLiteral(" 失败：工作区里有未提交的修改与目标分支冲突。"),
                                                        QMessageBox::NoButton, this);
            setOutputText(box, errText, true, QStringLiteral("可以先把修改贮藏起来（git stash）再切换，之后用 git stash pop 取回。"));
            QPushButton* stash = box->addButton(QStringLiteral("贮藏修改后切换"), QMessageBox::AcceptRole);
            box->addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
            prepareDialog(box);
            box->exec();
            const bool doStash = self && box && box->clickedButton() == stash;
            delete box;
            if (!self || !doStash)
                return;
            if (writeBusy()) {
                flashStatus(QStringLiteral("有 Git 写操作正在进行，请稍候…"));
                return;
            }
            ++m_writeOps;
            pushBusyCursor();
            Git::runAsync({QStringLiteral("stash"), QStringLiteral("push"), QStringLiteral("-m"),
                           QStringLiteral("gitk-ng：切换到 %1 前自动贮藏").arg(branch)},
                          m_dir, this, [this, branch, track, ffTo](const Git::Result& s) {
                              QPointer<MainWindow> self(this);
                              --m_writeOps;
                              popBusyCursor();
                              if (!s.ok() || s.out.contains("No local changes to save")) {
                                  warn(QStringLiteral("贮藏失败"),
                                       s.ok() ? QStringLiteral("没有可贮藏的已跟踪修改，无法自动完成切换。") : s.errorText());
                                  if (self)
                                      scheduleCheck(0);
                                  return;
                              }
                              m_hasStaged = m_hasUnstaged = false;
                              switchBranch(branch, track, ffTo, false);
                          });
            return;
        }
        warn(QStringLiteral("操作失败"), what + QStringLiteral(" 失败"), errText);
    });
}

void MainWindow::createTag(const QByteArray& hash)
{
    QPointer<MainWindow> self(this);
    QPointer<QDialog> dlg = new QDialog(this);
    dlg->setWindowTitle(QStringLiteral("新建标签"));
    auto* form = new QFormLayout(dlg);
    auto* name = new QLineEdit(dlg);
    auto* msg = new QLineEdit(dlg);
    msg->setPlaceholderText(QStringLiteral("留空则创建轻量标签"));
    form->addRow(QStringLiteral("提交："), new QLabel(shortHash(hash), dlg));
    form->addRow(QStringLiteral("标签名称："), name);
    form->addRow(QStringLiteral("附注信息："), msg);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dlg);
    bb->button(QDialogButtonBox::Ok)->setText(QStringLiteral("创建"));
    bb->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    form->addRow(bb);
    connect(bb, &QDialogButtonBox::accepted, dlg, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, dlg, &QDialog::reject);
    dlg->resize(420, dlg->sizeHint().height());
    prepareDialog(dlg);
    const int res = dlg->exec();
    const bool ok = self && dlg && res == QDialog::Accepted;
    const QString n = ok ? name->text().trimmed() : QString();
    const QString m = ok ? msg->text().trimmed() : QString();
    delete dlg;
    if (!self || !ok || n.isEmpty())
        return;
    if (!isSafeRefName(n)) {
        warn(QStringLiteral("无效的标签名"), QStringLiteral("标签名 “%1” 包含不允许的字符或以 “-” 开头。").arg(n));
        return;
    }
    const QString h = QString::fromLatin1(hash);
    if (m.isEmpty())
        runGitOp({QStringLiteral("tag"), QStringLiteral("--"), n, h}, QStringLiteral("新建标签 ") + n);
    else
        runGitOp({QStringLiteral("tag"), QStringLiteral("-a"), QStringLiteral("-m"), m, QStringLiteral("--"), n, h}, QStringLiteral("新建标签 ") + n);
}

void MainWindow::exportPatch(const QByteArray& hash)
{
    QPointer<MainWindow> self(this);
    const QString h = QString::fromLatin1(hash);
    const QString file = QFileDialog::getSaveFileName(this, QStringLiteral("导出补丁"),
                                                      QDir(m_opts.repo.root).absoluteFilePath(h.left(10) + QStringLiteral(".patch")),
                                                      QStringLiteral("补丁文件 (*.patch *.diff);;所有文件 (*)"));
    if (!self || file.isEmpty())
        return;
    Git::runAsync({QStringLiteral("format-patch"), QStringLiteral("-1"), QStringLiteral("--stdout"), QStringLiteral("--end-of-options"), h}, m_dir, this,
                  [this, file](const Git::Result& r) {
                      if (!r.ok()) {
                          warn(QStringLiteral("导出失败"), r.errorText());
                          return;
                      }
                      if (r.out.isEmpty()) {
                          warn(QStringLiteral("无法导出补丁"), QStringLiteral("该提交没有可导出的单补丁内容（例如合并提交或空提交）。"));
                          return;
                      }
                      QFile f(file);
                      if (!f.open(QIODevice::WriteOnly) || f.write(r.out) != r.out.size()) {
                          warn(QStringLiteral("导出失败"), f.errorString());
                          return;
                      }
                      flashStatus(QStringLiteral("补丁已保存到 ") + QDir::toNativeSeparators(file));
                  });
}

void MainWindow::showCommitMenu(const QPoint& pos)
{
    const QModelIndex idx = m_list->indexAt(pos);
    if (!idx.isValid())
        return;
    const int row = idx.row();
    m_userMoved = true;
    if (!m_list->selectionModel()->isRowSelected(row, QModelIndex()))
        selectRow(row, false);
    const QPoint gpos = m_list->viewport()->mapToGlobal(pos);
    QPointer<QMenu> menu = new QMenu(this);
    fillCommitMenu(menu, row, gpos);
    menu->exec(gpos);
    delete menu;
}

void MainWindow::fillCommitMenu(QMenu* menu, int row, const QPoint& gpos)
{
    const CommitInfo c = m_model->at(row);
    if (c.isPseudo()) {
        menu->addAction(QStringLiteral("刷新本地修改"), this, [this] { scheduleCheck(0); });
        return;
    }
    const QByteArray hash = c.hash;
    const QString hs = QString::fromLatin1(hash);
    const QString sh = shortHash(hash);
    const QString subject = c.subject;
    menu->addAction(QStringLiteral("复制 SHA"), this, [this, hs] { copyText(hs, QStringLiteral("SHA")); });
    menu->addAction(QStringLiteral("复制短 SHA"), this, [this, sh] { copyText(sh, QStringLiteral("短 SHA")); });
    menu->addAction(QStringLiteral("复制提交说明"), this, [this, subject] { copyText(subject, QStringLiteral("提交说明")); });
    menu->addAction(QStringLiteral("复制为引用格式  %1 (\"…\")").arg(sh.left(7)), this, [this, sh, subject] {
        copyText(QStringLiteral("%1 (\"%2\")").arg(sh.left(7), subject), QString());
    });
    menu->addSeparator();

    const QModelIndexList sel = m_list->selectionModel()->selectedRows();
    if (sel.size() == 2) {
        int a = sel[0].row(), b = sel[1].row();
        if (a > b)
            std::swap(a, b);
        if (!m_model->at(a).isPseudo() && !m_model->at(b).isPseudo()) {
            const QByteArray newer = m_model->at(a).hash, older = m_model->at(b).hash;
            menu->addAction(QStringLiteral("比较选中的两个提交"), this, [this, older, newer] { showRangeDiff(older, newer); });
        }
    }
    menu->addAction(QStringLiteral("与工作区比较"), this, [this, hash] { showRangeDiff(hash, QByteArray()); });
    if (!m_headHash.isEmpty() && hash != m_headHash) {
        const QByteArray head = m_headHash;
        menu->addAction(QStringLiteral("与 HEAD 比较"), this, [this, hash, head] { showRangeDiff(hash, head); });
    }
    menu->addSeparator();

    QStringList locals, remotes, tags;
    QString currentLocal;
    if (const QVector<RefInfo>* refs = m_model->refsAt(row)) {
        for (const RefInfo& r : *refs) {
            if (r.kind == RefInfo::Local) {
                locals << r.name;
                if (r.current)
                    currentLocal = r.name;
                for (const QString& rm : r.remotes)
                    remotes << rm + QLatin1Char('/') + r.name;
            } else if (r.kind == RefInfo::Remote) {
                remotes << r.name;
            } else if (r.kind == RefInfo::Tag) {
                tags << r.name;
            }
        }
    }
    // a few refs: entries of the menu; more: one entry opening a picker for them (filters,
    // scrolls, never fills the screen)
    struct RefChoice {
        QString menuText;
        PickerItem item;
    };
    auto pickerEntry = [this, menu, gpos](const QString& text, const QString& name, const QString& title, const QString& placeholder,
                                          const QVector<RefChoice>& choices) {
        QVector<PickerItem> items;
        for (const RefChoice& ch : choices)
            items << ch.item;
        QAction* a = menu->addAction(text, this, [this, title, placeholder, items, gpos] {
            // once the menu is gone
            QTimer::singleShot(0, this, [this, title, placeholder, items, gpos] { openPicker(title, placeholder, items, nullptr, gpos); });
        });
        a->setObjectName(name);
    };
    QVector<RefChoice> checkouts;
    for (const QString& b : locals) {
        RefChoice ch;
        ch.menuText = QStringLiteral("检出分支 “%1”").arg(b);
        ch.item.text = b;
        ch.item.group = QStringLiteral("本地分支");
        ch.item.current = b == currentLocal;
        ch.item.enabled = !ch.item.current;
        if (ch.item.current)
            ch.item.info = QStringLiteral("当前分支");
        ch.item.action = [this, b] { switchBranch(b, QString(), QString()); };
        checkouts << ch;
    }
    QSet<QString> allLocals;
    for (const QByteArray& line : m_refsRaw.split('\n')) {
        const QList<QByteArray> f = line.split('\t');
        if (f.size() >= 4 && f[3].startsWith("refs/heads/"))
            allLocals.insert(QString::fromUtf8(f[3].mid(11)));
    }
    for (const QString& rb : remotes) {
        const QString local = rb.section(QLatin1Char('/'), 1);
        if (local.isEmpty() || locals.contains(local) || allLocals.contains(local))
            continue;
        RefChoice ch;
        ch.menuText = QStringLiteral("检出为本地分支 “%1”（跟踪 %2）").arg(local, rb);
        ch.item.text = local;
        ch.item.group = QStringLiteral("远程分支（检出为跟踪它的本地分支）");
        ch.item.info = QStringLiteral("跟踪 ") + rb;
        ch.item.action = [this, local, rb] { switchBranch(local, rb, QString()); };
        checkouts << ch;
    }
    if (checkouts.size() > kMenuRefs) {
        pickerEntry(QStringLiteral("检出分支…（%1 个）").arg(checkouts.size()), QStringLiteral("checkoutPicker"),
                    QStringLiteral("检出分支 · 提交 %1").arg(sh), QStringLiteral("筛选分支（模糊匹配）"), checkouts);
    } else {
        for (const RefChoice& ch : checkouts)
            menu->addAction(ch.menuText, this, ch.item.action)->setEnabled(ch.item.enabled);
    }
    menu->addAction(QStringLiteral("检出此提交（分离 HEAD）"), this, [this, hs, sh] {
        if (confirm(QStringLiteral("检出提交"), QStringLiteral("检出 %1 后将处于“分离 HEAD”状态，确定继续？").arg(sh)))
            runGitOp({QStringLiteral("checkout"), QStringLiteral("--detach"), hs}, QStringLiteral("检出 ") + sh);
    });
    menu->addAction(QStringLiteral("在此新建分支…"), this, [this, hash] { createBranch(hash); });
    menu->addAction(QStringLiteral("在此新建标签…"), this, [this, hash] { createTag(hash); });
    menu->addSeparator();

    const QString branchName = m_detached ? QStringLiteral("HEAD") : m_headName;
    QMenu* reset = menu->addMenu(QStringLiteral("将 %1 重置到此处").arg(branchName.isEmpty() ? QStringLiteral("当前分支") : branchName));
    reset->setEnabled(!m_headHash.isEmpty());
    reset->addAction(QStringLiteral("软重置（--soft：保留索引和工作区）"), this, [this, hs, sh, branchName] {
        if (confirm(QStringLiteral("软重置"), QStringLiteral("将 %1 软重置到 %2？").arg(branchName, sh)))
            runGitOp({QStringLiteral("reset"), QStringLiteral("--soft"), hs}, QStringLiteral("软重置到 ") + sh);
    });
    reset->addAction(QStringLiteral("混合重置（--mixed：保留工作区，重置索引）"), this, [this, hs, sh, branchName] {
        if (confirm(QStringLiteral("混合重置"), QStringLiteral("将 %1 混合重置到 %2？").arg(branchName, sh)))
            runGitOp({QStringLiteral("reset"), QStringLiteral("--mixed"), hs}, QStringLiteral("混合重置到 ") + sh);
    });
    reset->addAction(QStringLiteral("硬重置（--hard：丢弃所有未提交的修改）"), this, [this, hs, sh, branchName] {
        if (confirm(QStringLiteral("硬重置"),
                    QStringLiteral("将 %1 硬重置到 %2？\n\n工作区和索引中所有未提交的修改都会被永久丢弃！").arg(branchName, sh), true))
            runGitOp({QStringLiteral("reset"), QStringLiteral("--hard"), hs}, QStringLiteral("硬重置到 ") + sh);
    });
    const bool merge = c.flags & CfMerge;
    QAction* pick = menu->addAction(QStringLiteral("拣选到当前分支（cherry-pick）"), this, [this, hs, sh, merge] {
        if (!confirm(QStringLiteral("拣选提交"), QStringLiteral("把 %1 拣选（cherry-pick）到当前分支？").arg(sh)))
            return;
        QStringList a{QStringLiteral("cherry-pick")};
        if (merge)
            a << QStringLiteral("-m") << QStringLiteral("1");
        runGitOp(a << hs, QStringLiteral("拣选 ") + sh);
    });
    pick->setEnabled(!m_headHash.isEmpty() && hash != m_headHash);
    menu->addAction(QStringLiteral("还原此提交（revert）"), this, [this, hs, sh, merge] {
        if (!confirm(QStringLiteral("还原提交"), QStringLiteral("创建一个新提交来撤销 %1 的改动？").arg(sh)))
            return;
        QStringList a{QStringLiteral("revert"), QStringLiteral("--no-edit")};
        if (merge)
            a << QStringLiteral("-m") << QStringLiteral("1");
        runGitOp(a << hs, QStringLiteral("还原 ") + sh);
    });
    QVector<RefChoice> deletes;
    for (const QString& b : locals) {
        RefChoice ch;
        ch.menuText = QStringLiteral("分支 “%1”").arg(b);
        ch.item.text = b;
        ch.item.group = QStringLiteral("本地分支");
        ch.item.current = b == currentLocal;
        ch.item.enabled = !ch.item.current;
        if (ch.item.current)
            ch.item.info = QStringLiteral("当前分支，不能删除");
        ch.item.action = [this, b] {
            if (writeBusy()) {
                flashStatus(QStringLiteral("有 Git 写操作正在进行，请稍候…"));
                return;
            }
            QPointer<MainWindow> self(this);
            if (!confirm(QStringLiteral("删除分支"), QStringLiteral("删除本地分支 “%1”？").arg(b), true))
                return;
            if (!self)
                return;
            if (writeBusy()) {
                flashStatus(QStringLiteral("有 Git 写操作正在进行，请稍候…"));
                return;
            }
            ++m_writeOps;
            Git::runAsync({QStringLiteral("branch"), QStringLiteral("-d"), QStringLiteral("--"), b}, m_dir, this, [this, b](const Git::Result& r) {
                QPointer<MainWindow> self(this);
                --m_writeOps;
                if (r.ok()) {
                    flashStatus(QStringLiteral("已删除分支 ") + b);
                } else if (r.errorText().contains(QLatin1String("not fully merged"))) {
                    if (confirm(QStringLiteral("强制删除"), QStringLiteral("分支 “%1” 尚未完全合并，仍要强制删除（-D）？").arg(b), true) && self)
                        runGitOp({QStringLiteral("branch"), QStringLiteral("-D"), QStringLiteral("--"), b}, QStringLiteral("强制删除分支 ") + b);
                } else {
                    warn(QStringLiteral("删除失败"), r.errorText());
                }
                if (self)
                    scheduleCheck(0);
            });
        };
        deletes << ch;
    }
    for (const QString& tg : tags) {
        RefChoice ch;
        ch.menuText = QStringLiteral("标签 “%1”").arg(tg);
        ch.item.text = tg;
        ch.item.group = QStringLiteral("标签");
        ch.item.action = [this, tg] {
            if (confirm(QStringLiteral("删除标签"), QStringLiteral("删除标签 “%1”？").arg(tg), true))
                runGitOp({QStringLiteral("tag"), QStringLiteral("-d"), QStringLiteral("--"), tg}, QStringLiteral("删除标签 ") + tg);
        };
        deletes << ch;
    }
    if (deletes.size() > kMenuRefs) {
        pickerEntry(QStringLiteral("删除引用…（%1 个）").arg(deletes.size()), QStringLiteral("deletePicker"),
                    QStringLiteral("删除引用 · 提交 %1（删除前会确认）").arg(sh), QStringLiteral("筛选分支 / 标签（模糊匹配）"), deletes);
    } else if (!deletes.isEmpty()) {
        QMenu* del = menu->addMenu(QStringLiteral("删除引用"));
        for (const RefChoice& ch : deletes)
            del->addAction(ch.menuText, this, ch.item.action)->setEnabled(ch.item.enabled);
    }
    menu->addSeparator();
    menu->addAction(QStringLiteral("导出补丁…"), this, [this, hash] { exportPatch(hash); });
}

void MainWindow::setPathFilter(const QString& path)
{
    m_pathFilter = path;
    const QStringList paths = logPaths();
    if (paths.isEmpty()) {
        m_pathChip->hide();
    } else {
        QString t = paths.join(QStringLiteral(", "));
        if (t.size() > 48)
            t = QStringLiteral("…") + t.right(46);
        m_pathChip->setText(QStringLiteral("路径：%1  ×").arg(t));
        m_pathChip->show();
    }
    reload(true);
}

void MainWindow::openOtherRepo()
{
    QPointer<MainWindow> self(this);
    const QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("打开仓库"), m_opts.repo.root);
    if (!self || dir.isEmpty())
        return;
    const RepoInfo info = RepoInfo::discover(dir);
    if (!info.valid()) {
        warn(QStringLiteral("不是 Git 仓库"), QStringLiteral("%1 不在任何 Git 仓库中。").arg(QDir::toNativeSeparators(dir)));
        return;
    }
    saveSettings();
    LaunchOptions o;
    o.repo = info;
    auto* w = new MainWindow(o);
    w->setAttribute(Qt::WA_DeleteOnClose);
    w->move(pos() + QPoint(32, 32));
    w->show();
}

void MainWindow::showAbout()
{
    QPointer<QMessageBox> box = new QMessageBox(
        QMessageBox::Information, QStringLiteral("关于 gitk-ng"),
        QStringLiteral("<h3>gitk-ng %1</h3>"
                       "<p>gitk 的现代化、高性能重写版（C++ / Qt %2）。</p>"
                       "<p>· 后台线程流式读取 <code>git log</code>，首屏即显<br>"
                       "· 增量泳道布局，按行自包含绘制<br>"
                       "· 虚拟化差异视图，十万行差异也能流畅滚动<br>"
                       "· 相邻提交差异预取 + LRU 缓存<br>"
                       "· 自动感知仓库变化并刷新</p>"
                       "<p>git：%3</p>")
            .arg(QStringLiteral(GITK_NG_VERSION), QString::fromLatin1(qVersion()), QDir::toNativeSeparators(Git::program()).toHtmlEscaped()),
        QMessageBox::Ok, this);
    prepareDialog(box);
    box->exec();
    delete box;
}
