#pragma once

#include <QByteArray>
#include <QPointer>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <functional>

namespace Git {

struct Result {
    int exitCode = -1;
    QByteArray out;
    QByteArray err;
    bool ok() const { return exitCode == 0; }
    QString errorText() const;
};

// Resolved git executable. On Git for Windows "<root>\cmd\git.exe" is only a
// launcher that spawns "<root>\mingw64\bin\git.exe"; we call the real binary
// directly to save one process creation per invocation.
QString program();

// "-c" options applied to every invocation (stable, machine-readable output).
QStringList baseArgs();

// Prepare a QProcess (program, environment, cwd, optionally stdin=null). Arguments are
// NOT set; callers use setArguments(baseArgs() + args).
void setup(QProcess& p, const QString& workDir, bool nullStdin = true);

// Blocking helper (use only from worker threads or for tiny commands).
Result run(const QStringList& args, const QString& workDir, int timeoutMs = 60000);

using Callback = std::function<void(const Result&)>;

// Asynchronous helper. The process is a child of `context`; the callback runs
// on the context's thread and is never invoked after the context is destroyed.
QProcess* runAsync(const QStringList& args, const QString& workDir, QObject* context, Callback cb);

// Kill a pending async process without invoking its callback.
void cancel(QPointer<QProcess>& p);

// Kills a running process together with the processes it started. On Windows QProcess::kill()
// ends only the process itself: `git pull` would leave its `git fetch`, git-remote-https / ssh
// (and a credential helper's login window) running on, still waiting on the network.
void killTree(QProcess* p);

bool startDetached(const QStringList& args, const QString& workDir);

} // namespace Git
