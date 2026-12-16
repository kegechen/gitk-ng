#include "MainWindow.h"
#include "Theme.h"

#include <QAbstractButton>
#include <QApplication>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QLineEdit>
#include <QMessageBox>
#include <QStyle>
#include <QSettings>
#include <QStyleFactory>
#include <cstdio>
#include <thread>

#ifdef Q_OS_WIN
#include <windows.h>
#include <shellapi.h>
#endif

namespace {

const char* const kUsage =
    "用法: gg [选项] [版本范围 / git log 选项] [--] [路径...]\n"
    "\n"
    "  -C <目录>, --repo=<目录>   打开指定目录所在的仓库（默认当前目录）\n"
    "  --select-commit=<rev>      启动后选中指定提交\n"
    "  --new-window               即使该仓库已打开也新开一个窗口\n"
    "  --quit-after-load          加载完成后自动退出（配合 GITK_NG_TRACE 测启动耗时）\n"
    "  --version                  显示版本\n"
    "  -h, --help                 显示本帮助\n"
    "\n"
    "其余参数原样传给 git log，例如：gg master..feature、gg --since=2.weeks、gg -- src/\n";

void printConsole(const char* text)
{
#ifdef Q_OS_WIN
    auto writeHandle = [&](HANDLE h) -> bool {
        if (!h || h == INVALID_HANDLE_VALUE)
            return false;
        DWORD mode = 0;
        if (GetConsoleMode(h, &mode)) {
            DWORD written = 0;
            const QString s = QString::fromUtf8(text);
            return WriteConsoleW(h, s.utf16(), DWORD(s.size()), &written, nullptr) != 0;
        }
        const QByteArray bytes(text);
        DWORD written = 0;
        return WriteFile(h, bytes.constData(), DWORD(bytes.size()), &written, nullptr) != 0;
    };
    if (writeHandle(GetStdHandle(STD_OUTPUT_HANDLE)))
        return;
    // GUI subsystem: attach to the parent console if stdout was not already inherited/redirected.
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        writeHandle(GetStdHandle(STD_OUTPUT_HANDLE));
        FreeConsole();
        return;
    }
#endif
    std::fputs(text, stdout);
    std::fflush(stdout);
}

bool isRepoRoot(const QString& dir)
{
    const RepoInfo r = RepoInfo::discover(dir);
    return r.valid() && QDir::cleanPath(r.root).compare(QDir::cleanPath(QFileInfo(dir).absoluteFilePath()), Qt::CaseInsensitive) == 0;
}

} // namespace

int main(int argc, char* argv[])
{
    // ---- parse the command line (before QApplication: keeps the "already open" path instant)
    QStringList args;
#ifdef Q_OS_WIN
    {
        int n = 0;
        if (LPWSTR* w = CommandLineToArgvW(GetCommandLineW(), &n)) {
            for (int i = 1; i < n; ++i)
                args << QString::fromWCharArray(w[i]);
            LocalFree(w);
        }
    }
#else
    for (int i = 1; i < argc; ++i)
        args << QString::fromLocal8Bit(argv[i]);
#endif

    auto takesSeparateValue = [](const QString& opt) {
        static const QStringList kValOpts = {
            QStringLiteral("-n"),      QStringLiteral("--max-count"), QStringLiteral("--skip"),
            QStringLiteral("--since"), QStringLiteral("--after"),     QStringLiteral("--until"),
            QStringLiteral("--before"), QStringLiteral("--author"),   QStringLiteral("--committer"),
            QStringLiteral("--grep"),  QStringLiteral("-S"),          QStringLiteral("-G"),
            QStringLiteral("-L"),
        };
        return kValOpts.contains(opt);
    };

    LaunchOptions opts;
    QString repoDir;
    bool newWindow = false;
    QStringList positional;
    bool hasDashes = false;
    for (int i = 0; i < args.size(); ++i) {
        const QString& a = args[i];
        if (hasDashes) {
            opts.paths << a;
        } else if (a == QLatin1String("--")) {
            hasDashes = true;
        } else if (a == QLatin1String("-h") || a == QLatin1String("--help") || a == QLatin1String("/?")) {
            printConsole(kUsage);
            return 0;
        } else if (a == QLatin1String("--version")) {
            printConsole("gitk-ng " GITK_NG_VERSION "\n");
            return 0;
        } else if (a == QLatin1String("-C")) {
            if (i + 1 >= args.size()) {
                printConsole("错误：-C 缺少目录参数\n");
                return 2;
            }
            repoDir = args[++i];
        } else if (a.startsWith(QLatin1String("--repo="))) {
            repoDir = a.mid(7);
        } else if (a.startsWith(QLatin1String("--select-commit="))) {
            opts.select = a.mid(16);
        } else if (a == QLatin1String("--new-window")) {
            newWindow = true;
        } else if (a == QLatin1String("--quit-after-load")) {
            opts.quitAfterLoad = true;
            newWindow = true;
        } else if (a.startsWith(QLatin1Char('-'))) {
            opts.revs << a; // git log option (e.g. --since=..., --author=...)
            if (takesSeparateValue(a) && i + 1 < args.size() && args[i + 1] != QLatin1String("--"))
                opts.revs << args[++i];
        } else {
            positional << a;
        }
    }

    // A leading directory argument that is a repository root (e.g. "Open with")
    // selects the repository; when "--" was given, every positional before it is a revision.
    if (repoDir.isEmpty() && !positional.isEmpty() && QFileInfo(positional.front()).isDir() &&
        (isRepoRoot(positional.front()) || !RepoInfo::discover(QDir::currentPath()).valid())) {
        repoDir = positional.takeFirst();
    }
    QString start = repoDir.isEmpty() ? QDir::currentPath() : QFileInfo(repoDir).absoluteFilePath();
    opts.repo = RepoInfo::discover(start);
    for (const QString& p : std::as_const(positional)) {
        if (hasDashes) {
            opts.revs << p;
        } else if (opts.paths.isEmpty() && !QFileInfo::exists(QDir(start).absoluteFilePath(p))) {
            opts.revs << p;
        } else {
            opts.paths << p;
        }
    }

#ifdef Q_OS_WIN
    struct LaunchMutex {
        HANDLE h = nullptr;
        bool locked = false;
        void acquire(const QString& root)
        {
            if (root.isEmpty())
                return;
            const QString canon = QFileInfo(root).canonicalFilePath();
            const QByteArray u = QDir::cleanPath(canon.isEmpty() ? root : canon).toLower().toUtf8();
            quint32 hash = 2166136261u;
            for (unsigned char c : u)
                hash = (hash ^ c) * 16777619u;
            const QString name = QStringLiteral("Local\\gitk-ng-launch-%1").arg(hash, 8, 16, QLatin1Char('0'));
            h = CreateMutexW(nullptr, FALSE, reinterpret_cast<LPCWSTR>(name.utf16()));
            if (h) {
                const DWORD r = WaitForSingleObject(h, 5000);
                locked = (r == WAIT_OBJECT_0 || r == WAIT_ABANDONED);
            }
        }
        void release()
        {
            if (locked && h) {
                ReleaseMutex(h);
                locked = false;
            }
            if (h) {
                CloseHandle(h);
                h = nullptr;
            }
        }
        ~LaunchMutex() { release(); }
    } launchMutex;

    const bool singleInstance = opts.repo.valid() && !newWindow && opts.revs.isEmpty() && opts.paths.isEmpty() && opts.select.isEmpty();
    if (singleInstance) {
        launchMutex.acquire(opts.repo.root);
        if (activateRunningWindow(opts.repo.root)) // the same work tree is already open
            return 0;
    }
#endif

    // ---- UI
    traceMark("main");
    QApplication::setHighDpiScaleFactorRoundingPolicy(Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("gitk-ng"));
    QApplication::setOrganizationName(QStringLiteral("gitk-ng"));
    QApplication::setApplicationVersion(QStringLiteral(GITK_NG_VERSION));
    QApplication::setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    QApplication::setEffectEnabled(Qt::UI_AnimateCombo, false);
    traceMark("qapp");

    {
        QSettings& s = appSettings();
        // "fontDelta": before zoom levels, 0.5 pt steps from the base size
        const QVariant zoom = s.value(QStringLiteral("zoom"));
        Theme::setZoom(zoom.isValid() ? zoom.toInt()
                                      : qRound((Theme::kBasePt + 0.5 * s.value(QStringLiteral("fontDelta"), 0).toInt()) * 100 / Theme::kBasePt));
        Theme::setFontChoice(s.value(QStringLiteral("uiFont")).toString(), s.value(QStringLiteral("monoFont")).toString());
        const int mode = s.value(QStringLiteral("theme"), 0).toInt();
        Theme::apply(mode == 0 ? Theme::systemPrefersDark() : mode == 2);
    }
    QApplication::setFont(Theme::uiFont());
    traceMark("theme");
#ifdef GITK_NG_ENABLE_PROBE
    if (qEnvironmentVariableIsSet("GITK_NG_PROBE")) {
        // GITK_NG_PROBE="Family A,Family B|text;Family C|text2" measures font resolution cost on the GUI thread
        { QFontMetrics fm(QFont(QStringLiteral("Segoe UI"))); fm.height(); }
        traceMark("probe_db");
        const QStringList cases = qEnvironmentVariable("GITK_NG_PROBE").split(QLatin1Char(';'));
        static QList<QByteArray> names;
        for (int i = 0; i < cases.size(); ++i) {
            names << QByteArray("probe") + QByteArray::number(i) + "_load";
            names << QByteArray("probe") + QByteArray::number(i) + "_text";
        }
        for (int i = 0; i < cases.size(); ++i) {
            const QString fam = cases[i].section(QLatin1Char('|'), 0, 0);
            const QString text = cases[i].section(QLatin1Char('|'), 1);
            QFont f;
            f.setFamilies(fam.split(QLatin1Char(',')));
            if (fam.contains(QLatin1String("Mono")) || fam.contains(QLatin1String("Consolas")))
                f.setStyleHint(QFont::Monospace);
            { QFontMetrics fm(f); fm.height(); }
            traceMark(names[2 * i].constData());
            { QFontMetrics fm(f); fm.horizontalAdvance(text); }
            traceMark(names[2 * i + 1].constData());
        }
    }
#endif

    while (!opts.repo.valid()) {
        QMessageBox box(QMessageBox::Question, QStringLiteral("gitk-ng"),
                        QStringLiteral("%1\n不在任何 Git 仓库中。\n\n要选择一个仓库目录吗？").arg(QDir::toNativeSeparators(start)),
                        QMessageBox::Yes | QMessageBox::Cancel);
        box.button(QMessageBox::Yes)->setText(QStringLiteral("选择目录…"));
        box.button(QMessageBox::Cancel)->setText(QStringLiteral("退出"));
        if (box.exec() != QMessageBox::Yes)
            return 1;
        const QString dir = QFileDialog::getExistingDirectory(nullptr, QStringLiteral("选择 Git 仓库"), start);
        if (dir.isEmpty())
            return 1;
        start = dir;
        opts.repo = RepoInfo::discover(dir);
        opts.revs.clear();
        opts.paths.clear();
    }

    auto* w = new MainWindow(opts);
    w->setAttribute(Qt::WA_DeleteOnClose);
#ifdef Q_OS_WIN
    launchMutex.release();
#endif
    traceMark("window_created");
    w->show();
    traceMark("shown");
    const int rc = app.exec();
    Theme::waitFontWarmUp();
    return rc;
}
