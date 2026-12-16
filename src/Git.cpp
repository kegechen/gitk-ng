#include "Git.h"

#include <QDir>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <algorithm>
#include <memory>
#include <vector>

#ifdef Q_OS_WIN
#include <windows.h>
#include <tlhelp32.h>
#endif

namespace Git {

QString Result::errorText() const
{
    QString e = QString::fromUtf8(err).trimmed();
    if (e.isEmpty())
        e = QString::fromUtf8(out).trimmed();
    if (e.isEmpty())
        e = QStringLiteral("git 退出码 %1").arg(exitCode);
    return e;
}

QString program()
{
    static const QString prog = [] {
        const QString env = qEnvironmentVariable("GITK_NG_GIT");
        if (!env.isEmpty())
            return env;
        const QString found = QStandardPaths::findExecutable(QStringLiteral("git"));
        if (found.isEmpty())
            return QStringLiteral("git");
        const QFileInfo fi(found);
        const QDir dir = fi.absoluteDir();
        if (dir.dirName().compare(QLatin1String("cmd"), Qt::CaseInsensitive) == 0) {
            for (const char* sub : {"../mingw64/bin/git.exe", "../clangarm64/bin/git.exe", "../mingw32/bin/git.exe"}) {
                const QString c = QDir::cleanPath(dir.absoluteFilePath(QLatin1String(sub)));
                if (QFileInfo::exists(c))
                    return c;
            }
        }
        return fi.absoluteFilePath();
    }();
    return prog;
}

static const QProcessEnvironment& environment()
{
    static const QProcessEnvironment env = [] {
        QProcessEnvironment e = QProcessEnvironment::systemEnvironment();
        e.insert(QStringLiteral("GIT_OPTIONAL_LOCKS"), QStringLiteral("0")); // read-only: never touch the index
        e.insert(QStringLiteral("GIT_TERMINAL_PROMPT"), QStringLiteral("0"));
        e.insert(QStringLiteral("GIT_PAGER"), QStringLiteral("cat"));
        e.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
        e.insert(QStringLiteral("LANGUAGE"), QStringLiteral("C"));
        const QFileInfo gi(program());
        if (gi.isAbsolute()) {
            // Mimic the cmd\git.exe launcher: make git's own tool dirs visible to child processes.
            const QDir bin = gi.absoluteDir();
            QStringList extra{QDir::toNativeSeparators(bin.absolutePath())};
#ifdef Q_OS_WIN
            const QString usrBin = QDir::cleanPath(bin.absoluteFilePath(QStringLiteral("../../usr/bin")));
            if (QFileInfo::exists(usrBin + QStringLiteral("/sh.exe")))
                extra << QDir::toNativeSeparators(usrBin);
#endif
            const QChar sep = QDir::listSeparator();
            e.insert(QStringLiteral("PATH"), extra.join(sep) + sep + e.value(QStringLiteral("PATH")));
        }
        return e;
    }();
    return env;
}

QStringList baseArgs()
{
    return {QStringLiteral("-c"), QStringLiteral("core.quotepath=false"),
            QStringLiteral("-c"), QStringLiteral("log.showSignature=false"),
            QStringLiteral("-c"), QStringLiteral("color.ui=false"),
            QStringLiteral("-c"), QStringLiteral("i18n.logOutputEncoding=UTF-8"),
            QStringLiteral("-c"), QStringLiteral("diff.mnemonicPrefix=false"),
            QStringLiteral("-c"), QStringLiteral("diff.noprefix=false")};
}

void setup(QProcess& p, const QString& workDir, bool nullStdin)
{
    p.setProgram(program());
    p.setProcessEnvironment(environment());
    if (nullStdin)
        p.setStandardInputFile(QProcess::nullDevice());
    if (!workDir.isEmpty())
        p.setWorkingDirectory(workDir);
}

Result run(const QStringList& args, const QString& workDir, int timeoutMs)
{
    QProcess p;
    setup(p, workDir);
    p.setArguments(baseArgs() + args);
    p.start();
    Result r;
    if (!p.waitForStarted(15000)) {
        r.err = p.errorString().toUtf8();
        return r;
    }
    if (!p.waitForFinished(timeoutMs)) {
        killTree(&p);
        p.waitForFinished(2000);
        r.err = QStringLiteral("超时：git %1 在 %2 秒内没有完成").arg(args.value(0)).arg(timeoutMs / 1000.0).toUtf8();
        return r;
    }
    r.out = p.readAllStandardOutput();
    r.err = p.readAllStandardError();
    r.exitCode = p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1;
    return r;
}

namespace {
class AsyncProcess : public QProcess {
public:
    explicit AsyncProcess(QObject* parent) : QProcess(parent) {}
    std::shared_ptr<bool> done = std::make_shared<bool>(false);
};
} // namespace

QProcess* runAsync(const QStringList& args, const QString& workDir, QObject* context, Callback cb)
{
    auto* p = new AsyncProcess(context);
    setup(*p, workDir);
    p->setArguments(baseArgs() + args);
    const std::shared_ptr<bool> done = p->done;
    const QPointer<QProcess> gp(p);
    QObject* receiver = context ? context : static_cast<QObject*>(p);
    QObject::connect(p, &QProcess::finished, receiver, [gp, cb, done](int code, QProcess::ExitStatus st) {
        if (*done || !gp)
            return;
        *done = true;
        Result r;
        r.out = gp->readAllStandardOutput();
        r.err = gp->readAllStandardError();
        r.exitCode = st == QProcess::NormalExit ? code : -1;
        gp->deleteLater();
        cb(r);
    });
    // QueuedConnection guarantees `errorOccurred(FailedToStart)` never fires synchronously
    // inside `p->start()` before the caller has finished initializing or assigning `p`.
    QObject::connect(
        p, &QProcess::errorOccurred, receiver,
        [gp, cb, done](QProcess::ProcessError e) {
            if (e != QProcess::FailedToStart || *done || !gp)
                return;
            *done = true;
            Result r;
            r.err = (QStringLiteral("无法启动 git：") + gp->errorString()).toUtf8();
            gp->deleteLater();
            cb(r);
        },
        Qt::QueuedConnection);
    p->start();
    return p;
}

void cancel(QPointer<QProcess>& p)
{
    if (p) {
        if (auto* ap = dynamic_cast<AsyncProcess*>(p.data()))
            *ap->done = true; // also suppresses any already-queued errorOccurred event
        p->disconnect();
        if (p->state() == QProcess::NotRunning) {
            p->deleteLater();
        } else {
            // deleting it before the kill lands makes ~QProcess warn and block on it
            QObject::connect(p, &QProcess::finished, p, &QObject::deleteLater);
            QObject::connect(p, &QProcess::errorOccurred, p, [raw = p.data()](QProcess::ProcessError e) {
                if (e == QProcess::FailedToStart)
                    raw->deleteLater();
            });
            killTree(p);
        }
    }
    p = nullptr;
}

#ifdef Q_OS_WIN
// When the process `pid` was created (0: unknown, e.g. gone already).
static quint64 creationTime(DWORD pid)
{
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h)
        return 0;
    FILETIME c, e, k, u;
    quint64 t = 0;
    if (GetProcessTimes(h, &c, &e, &k, &u))
        t = (quint64(c.dwHighDateTime) << 32) | c.dwLowDateTime;
    CloseHandle(h);
    return t;
}
#endif

void killTree(QProcess* p)
{
    if (!p || p->state() == QProcess::NotRunning)
        return;
#ifdef Q_OS_WIN
    // The descendants, found by their parent process id. Windows keeps a dead parent's id in its
    // children, and ids are reused: a "child" created before its parent is not one.
    struct Proc {
        DWORD pid, parent;
    };
    std::vector<Proc> all;
    if (HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W e;
        e.dwSize = sizeof(e);
        for (BOOL more = Process32FirstW(snap, &e); more; more = Process32NextW(snap, &e))
            all.push_back({e.th32ProcessID, e.th32ParentProcessID});
        CloseHandle(snap);
    }
    struct Node {
        DWORD pid;
        quint64 created;
    };
    const DWORD root = DWORD(p->processId());
    std::vector<Node> tree{{root, creationTime(root)}};
    for (size_t k = 0; k < tree.size(); ++k) {
        for (const Proc& c : all) {
            if (c.parent != tree[k].pid || c.pid == root || c.pid == 0)
                continue;
            if (std::any_of(tree.begin(), tree.end(), [&](const Node& n) { return n.pid == c.pid; }))
                continue;
            const quint64 created = creationTime(c.pid);
            if (created && tree[k].created && created >= tree[k].created)
                tree.push_back({c.pid, created});
        }
    }
    for (size_t k = 1; k < tree.size(); ++k) {
        if (HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, tree[k].pid)) {
            TerminateProcess(h, 1);
            CloseHandle(h);
        }
    }
#endif
    p->kill();
}

bool startDetached(const QStringList& args, const QString& workDir)
{
    QProcess p;
    setup(p, workDir, false);
    p.setArguments(baseArgs() + args);
    return p.startDetached();
}

} // namespace Git
