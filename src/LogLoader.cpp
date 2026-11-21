#include "LogLoader.h"

#include "Git.h"
#include "MainWindow.h"

#include <QElapsedTimer>
#include <QProcess>
#include <QThread>

LogLoader::LogLoader(const QStringList& gitArgs, const QString& workDir, QObject* parent)
    : QObject(parent), m_args(gitArgs), m_dir(workDir)
{
}

LogLoader::~LogLoader()
{
    m_cancel = true;
    if (m_thread) {
        m_thread->wait();
        delete m_thread;
    }
}

void LogLoader::start()
{
    m_thread = QThread::create([this] { threadMain(); });
    m_thread->start();
}

static inline bool isHex(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}

// Record layout: %m%H \x1f %P \x1f %an \x1f %ae \x1f %at \x1f %s
static void parseRecord(const char* s, qsizetype n, std::vector<RawCommit>& out)
{
    while (n > 0 && (*s == '\n' || *s == '\r')) {
        ++s;
        --n;
    }
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r'))
        --n;
    if (n < 8)
        return;

    const char* f[6];
    qsizetype len[6];
    int nf = 0;
    const char* start = s;
    const char* end = s + n;
    for (const char* q = s; q < end && nf < 5; ++q) {
        if (*q == '\x1f') {
            f[nf] = start;
            len[nf] = q - start;
            ++nf;
            start = q + 1;
        }
    }
    if (nf < 5)
        return;
    f[5] = start;
    len[5] = end - start;

    RawCommit c;
    if ((len[0] == 40 || len[0] == 64) && isHex(f[0][0])) {
        c.hash = QByteArray(f[0], len[0]);
    } else {
        c.mark = f[0][0];
        c.hash = QByteArray(f[0] + 1, len[0] - 1);
    }
    c.parents = QByteArray(f[1], len[1]);
    c.author = QString::fromUtf8(f[2], len[2]);
    c.email = QString::fromUtf8(f[3], len[3]);
    c.time = QByteArray::fromRawData(f[4], len[4]).toLongLong();
    c.subject = QString::fromUtf8(f[5], len[5]);
    out.push_back(std::move(c));
}

void LogLoader::threadMain()
{
    QProcess p;
    Git::setup(p, m_dir);
    p.setArguments(Git::baseArgs() + m_args);
    traceMark("log_spawn");
    p.start();
    if (!p.waitForStarted(15000)) {
        emit finished(false, QStringLiteral("无法启动 git：%1").arg(p.errorString()), 0);
        return;
    }

    QByteArray buf;
    auto batch = std::make_shared<std::vector<RawCommit>>();
    batch->reserve(256);
    int total = 0;
    bool firstSent = false;
    QElapsedTimer clock;
    clock.start();
    qint64 lastEmit = 0;

    auto flush = [&] {
        if (batch->empty())
            return;
        total += int(batch->size());
        if (!firstSent)
            traceMark("first_batch_emit");
        emit batchReady(batch);
        batch = std::make_shared<std::vector<RawCommit>>();
        batch->reserve(8192);
        lastEmit = clock.elapsed();
        firstSent = true;
    };
    auto shouldFlush = [&] {
        if (batch->empty())
            return false;
        const qint64 since = clock.elapsed() - lastEmit;
        if (!firstSent)
            return batch->size() >= 120 || since >= 12;
        return batch->size() >= 30000 || since >= 60;
    };
    auto parseAvailable = [&](bool final) {
        qsizetype pos = 0;
        for (;;) {
            const qsizetype nul = buf.indexOf('\0', pos);
            if (nul < 0)
                break;
            parseRecord(buf.constData() + pos, nul - pos, *batch);
            pos = nul + 1;
            if (!firstSent && batch->size() >= 120)
                flush();
        }
        if (final && pos < buf.size()) {
            parseRecord(buf.constData() + pos, buf.size() - pos, *batch);
            pos = buf.size();
        }
        if (pos > 0)
            buf.remove(0, pos);
    };

    while (!m_cancel) {
        if (p.waitForReadyRead(25)) {
            if (buf.isEmpty() && total == 0 && batch->empty())
                traceMark("log_first_bytes");
            buf += p.readAllStandardOutput();
            parseAvailable(false);
        } else if (p.state() == QProcess::NotRunning) {
            break;
        }
        if (shouldFlush())
            flush();
    }
    if (m_cancel) {
        p.kill();
        p.waitForFinished(2000);
        return;
    }
    p.waitForFinished(-1);
    buf += p.readAllStandardOutput();
    parseAvailable(true);
    flush();

    const bool ok = p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
    const QString err = ok ? QString() : QString::fromUtf8(p.readAllStandardError()).trimmed();
    emit finished(ok, err, total);
}
