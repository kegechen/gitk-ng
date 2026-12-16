#include "DiffLoader.h"

#include "Git.h"

#include <QElapsedTimer>
#include <QProcess>

QString DiffRequest::key() const
{
    QString k;
    k.reserve(100 + path.size());
    k += QChar(u'0' + kind);
    k += QLatin1Char('|');
    k += QLatin1String(hash);
    k += QLatin1Char('|');
    k += QLatin1String(base);
    k += QLatin1Char('|');
    k += QString::number(context);
    k += ignoreWs ? QLatin1String("|w") : QLatin1String("|-");
    k += firstParent ? QLatin1String("|f|") : QLatin1String("|c|");
    k += path;
    return k;
}

DiffLoader::DiffLoader(const QString& workDir, QObject* parent) : QObject(parent), m_dir(workDir)
{
    m_pool.setMaxThreadCount(4);
    m_pool.setExpiryTimeout(30000);
    m_cache.setMaxCost(600000); // ~ total cached diff lines
}

DiffLoader::~DiffLoader()
{
    for (const Token& t : std::as_const(m_inflight))
        t->store(true);
    m_pool.waitForDone();
}

static QStringList buildArgs(const DiffRequest& r)
{
    QStringList a;
    const QString ctx = QStringLiteral("-U%1").arg(r.context);
    switch (r.kind) {
    case DiffRequest::Commit:
        a << QStringLiteral("show") << QStringLiteral("--no-color") << QStringLiteral("--no-ext-diff")
          << QStringLiteral("--encoding=UTF-8")
          << QStringLiteral("--format=%H%x1f%P%x1f%an%x1f%ae%x1f%at%x1f%cn%x1f%ce%x1f%ct%x1f%B%x00") << ctx;
        if (r.firstParent)
            a << QStringLiteral("--diff-merges=first-parent");
        else
            a << QStringLiteral("--cc");
        break;
    case DiffRequest::Unstaged:
        a << QStringLiteral("diff") << QStringLiteral("--no-color") << QStringLiteral("--no-ext-diff") << ctx;
        break;
    case DiffRequest::Staged:
        a << QStringLiteral("diff") << QStringLiteral("--cached") << QStringLiteral("--no-color")
          << QStringLiteral("--no-ext-diff") << ctx;
        break;
    case DiffRequest::Range:
        a << QStringLiteral("diff") << QStringLiteral("--no-color") << QStringLiteral("--no-ext-diff") << ctx;
        break;
    }
    if (r.ignoreWs)
        a << QStringLiteral("-w");
    if (r.kind == DiffRequest::Commit) {
        a << QStringLiteral("--end-of-options") << QString::fromLatin1(r.hash);
    } else if (r.kind == DiffRequest::Range) {
        a << QStringLiteral("--end-of-options") << QString::fromLatin1(r.base);
        if (!r.hash.isEmpty())
            a << QString::fromLatin1(r.hash);
    }
    a << QStringLiteral("--");
    if (!r.path.isEmpty())
        a << (QStringLiteral(":(top,literal)") + r.path);
    return a;
}

static std::shared_ptr<DiffResult> runJob(const DiffRequest& r, const QString& dir, const std::atomic<bool>& cancelled)
{
    QElapsedTimer timer;
    timer.start();
    auto res = std::make_shared<DiffResult>();
    res->req = r;

    QProcess p;
    Git::setup(p, dir);
    p.setArguments(Git::baseArgs() + buildArgs(r));
    p.start();
    bool started = false;
    while (!cancelled.load() && timer.elapsed() < 15000) {
        if (p.waitForStarted(50)) {
            started = true;
            break;
        }
        if (p.error() == QProcess::FailedToStart)
            break;
    }
    if (cancelled.load()) {
        Git::killTree(&p);
        p.waitForFinished(2000);
        return nullptr;
    }
    if (!started) {
        if (p.state() != QProcess::NotRunning) {
            Git::killTree(&p);
            p.waitForFinished(2000);
        }
        res->error = QStringLiteral("无法启动 git：") + p.errorString();
        return res;
    }
    QByteArray out;
    for (;;) {
        if (cancelled.load()) {
            Git::killTree(&p);
            p.waitForFinished(2000);
            return nullptr;
        }
        const bool more = p.waitForReadyRead(30);
        out += p.readAllStandardOutput();
        if (out.size() > DiffLoader::kMaxBytes) {
            res->bytesTruncated = true;
            out.truncate(DiffLoader::kMaxBytes);
            const qsizetype nl = out.lastIndexOf('\n');
            if (nl >= 0)
                out.truncate(nl + 1);
            Git::killTree(&p);
            p.waitForFinished(2000);
            break;
        }
        if (!more && p.state() == QProcess::NotRunning)
            break;
    }
    if (!res->bytesTruncated) {
        if (p.state() != QProcess::NotRunning && !p.waitForFinished(5000)) {
            Git::killTree(&p);
            p.waitForFinished(2000);
            res->error = QStringLiteral("读取差异超时，git 未能及时退出");
            return res;
        }
        out += p.readAllStandardOutput();
        if (out.size() > DiffLoader::kMaxBytes) {
            res->bytesTruncated = true;
            out.truncate(DiffLoader::kMaxBytes);
            const qsizetype nl = out.lastIndexOf('\n');
            if (nl >= 0)
                out.truncate(nl + 1);
        } else {
            const QByteArray err = p.readAllStandardError();
            const int code = p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1;
            if (code != 0) {
                res->error = QString::fromUtf8(err).trimmed();
                if (res->error.isEmpty())
                    res->error = QStringLiteral("git 退出码 %1").arg(code);
                return res;
            }
        }
    }
    if (cancelled.load())
        return nullptr;
    res->bytes = out.size();
    qsizetype off = 0;
    if (r.kind == DiffRequest::Commit)
        off = parseShowHeader(out, res->meta);
    parseDiff(out, off, res->diff, DiffLoader::kMaxLines);
    if (res->bytesTruncated)
        res->diff.truncated = true;
    res->elapsedMs = int(timer.elapsed());
    return res;
}

void DiffLoader::start(const DiffRequest& r, const QString& key)
{
    Token tok = std::make_shared<std::atomic<bool>>(false);
    m_inflight.insert(key, tok);
    const QString dir = m_dir;
    m_pool.start([this, r, key, tok, dir] {
        std::shared_ptr<DiffResult> res = runJob(r, dir, *tok);
        if (tok->load())
            return;
        QMetaObject::invokeMethod(this, [this, key, tok, res] { finish(key, tok, res); }, Qt::QueuedConnection);
    });
}

void DiffLoader::finish(const QString& key, const Token& tok, std::shared_ptr<DiffResult> res)
{
    if (m_inflight.value(key) == tok)
        m_inflight.remove(key);
    if (tok->load() || !res)
        return;
    DiffResultPtr p = std::move(res);
    if (p->req.cacheable() && p->error.isEmpty()) {
        const int cost = int(p->diff.lines.size() + p->diff.files.size()) + 50;
        m_cache.insert(key, new DiffResultPtr(p), cost);
    }
    if (key == m_wantKey) {
        m_wantKey.clear();
        if (m_currentKey == key)
            m_currentKey.clear();
        emit loaded(p);
    }
}

void DiffLoader::request(const DiffRequest& r)
{
    const QString key = r.key();
    if (!m_currentKey.isEmpty() && m_currentCancelable && (m_currentKey != key || !r.cacheable())) {
        if (Token t = m_inflight.value(m_currentKey)) {
            t->store(true);
            m_inflight.remove(m_currentKey);
        }
    }
    m_currentKey.clear();
    m_wantKey = key;
    if (r.cacheable()) {
        if (DiffResultPtr* c = m_cache.object(key)) {
            const DiffResultPtr hit = *c;
            m_wantKey.clear();
            emit loaded(hit);
            return;
        }
        if (m_inflight.contains(key)) { // a prefetch is already on it
            m_currentKey = key;
            m_currentCancelable = false;
            return;
        }
    }
    start(r, key);
    m_currentKey = key;
    m_currentCancelable = true;
}

void DiffLoader::prefetch(const DiffRequest& r)
{
    if (!r.cacheable())
        return;
    const QString key = r.key();
    if (m_cache.contains(key) || m_inflight.contains(key))
        return;
    if (m_inflight.size() >= 3)
        return;
    start(r, key);
}

void DiffLoader::cancel()
{
    for (auto it = m_inflight.begin(); it != m_inflight.end(); ++it) {
        if (it.value())
            it.value()->store(true);
    }
    m_inflight.clear();
    m_currentKey.clear();
    m_wantKey.clear();
}

void DiffLoader::clearCache()
{
    m_cache.clear();
}
