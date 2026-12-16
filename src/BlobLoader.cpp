#include "BlobLoader.h"

#include "Git.h"
#include "ImageDiff.h"

#include <QBuffer>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QProcess>

struct BlobLoader::Job {
    BlobPair pair;              // each side written by one worker; the last one compares them
    std::atomic<int> pending{2};
};

BlobLoader::BlobLoader(const QString& workDir, QObject* parent) : QObject(parent), m_dir(workDir)
{
    m_pool.setMaxThreadCount(2);
    m_pool.setExpiryTimeout(30000);
}

BlobLoader::~BlobLoader()
{
    ++m_gen; // nothing is delivered any more, and queued work is skipped
    m_pool.waitForDone();
}

int BlobLoader::load(const BlobSource& oldSide, const BlobSource& newSide)
{
    const int gen = ++m_gen;
    auto job = std::make_shared<Job>();
    const BlobSource sources[2] = {oldSide, newSide};
    for (int i = 0; i < 2; ++i) {
        m_pool.start([this, job, gen, i, src = sources[i]] {
            if (gen != m_gen) // a newer request came while this one waited for a thread
                return;
            (i == 0 ? job->pair.oldSide : job->pair.newSide) = read(src, m_dir, [this, gen] { return gen != m_gen; });
            if (job->pending.fetch_sub(1) != 1)
                return;
            BlobPair& p = job->pair;
            if (gen != m_gen)
                return;
            if (!p.oldSide.image.isNull() && !p.newSide.image.isNull())
                p.mask = diffMask(p.oldSide.image, p.newSide.image, &p.diffPixels);
            if (gen != m_gen)
                return;
            QMetaObject::invokeMethod(
                this,
                [this, job, gen] {
                    if (gen == m_gen)
                        emit loaded(gen, job->pair);
                },
                Qt::QueuedConnection);
        });
    }
    return gen;
}

void BlobLoader::cancel()
{
    ++m_gen;
}

BlobData BlobLoader::read(const BlobSource& src, const QString& workDir, const std::function<bool()>& cancelled)
{
    BlobData d;
    d.label = src.label;
    if (src.kind == BlobSource::None)
        return d;
    d.present = true;

    if (src.kind == BlobSource::File) {
        const QFileInfo fi(src.spec);
        if (!fi.exists()) {
            d.present = false;
            return d;
        }
        if (!fi.isFile()) {
            d.error = QStringLiteral("不是普通文件，无法按文件内容读取");
            return d;
        }
        QFile f(src.spec);
        if (!f.open(QIODevice::ReadOnly)) {
            d.error = f.errorString();
            return d;
        }
        if (f.size() > kMaxBytes) {
            d.tooLarge = true;
            return d;
        }
        d.data = f.read(kMaxBytes + 1);
        if (f.error() != QFileDevice::NoError) {
            d.data.clear();
            d.error = f.errorString();
            return d;
        }
        if (d.data.size() > kMaxBytes) {
            d.data.clear();
            d.tooLarge = true;
            return d;
        }
    } else {
        QProcess p;
        Git::setup(p, workDir);
        p.setArguments(Git::baseArgs() + QStringList{QStringLiteral("cat-file"), QStringLiteral("blob"), QStringLiteral("--"), src.spec});
        p.start();
        QElapsedTimer startTimer;
        startTimer.start();
        bool started = false;
        while ((!cancelled || !cancelled()) && startTimer.elapsed() < 15000) {
            if (p.waitForStarted(50)) {
                started = true;
                break;
            }
            if (p.error() == QProcess::FailedToStart)
                break;
        }
        if (cancelled && cancelled()) {
            Git::killTree(&p);
            p.waitForFinished(2000);
            return d;
        }
        if (!started) {
            if (p.state() != QProcess::NotRunning) {
                Git::killTree(&p);
                p.waitForFinished(2000);
            }
            d.error = QStringLiteral("无法启动 git：") + p.errorString();
            return d;
        }
        for (;;) {
            const bool more = p.waitForReadyRead(30);
            d.data += p.readAllStandardOutput();
            if (d.data.size() > kMaxBytes) {
                d.data.clear();
                d.tooLarge = true;
                Git::killTree(&p);
                p.waitForFinished(2000);
                return d;
            }
            if (cancelled && cancelled()) { // superseded: stop reading, the result is dropped
                d.data.clear();
                Git::killTree(&p);
                p.waitForFinished(2000);
                return d;
            }
            if (!more && p.state() == QProcess::NotRunning)
                break;
        }
        if (p.state() != QProcess::NotRunning && !p.waitForFinished(5000)) {
            Git::killTree(&p);
            p.waitForFinished(2000);
            d.data.clear();
            d.error = QStringLiteral("读取文件内容超时，git 未能及时退出");
            return d;
        }
        d.data += p.readAllStandardOutput();
        if (d.data.size() > kMaxBytes) {
            d.data.clear();
            d.tooLarge = true;
            return d;
        }
        const int code = p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1;
        if (code != 0) {
            d.data.clear();
            const QString err = QString::fromUtf8(p.readAllStandardError()).trimmed();
            // "path 'x' does not exist in 'HEAD'", "path 'x' exists on disk, but not in the index",
            // or unborn HEAD ("Not a valid object name HEAD:..."): the file is not in that version.
            if (err.contains(QLatin1String("does not exist")) || err.contains(QLatin1String("but not in")) ||
                err.contains(QLatin1String("Not a valid object name"))) {
                d.present = false;
                return d;
            }
            d.error = err.isEmpty() ? QStringLiteral("git 退出码 %1").arg(code) : err;
            return d;
        }
    }
    if (cancelled && cancelled())
        return d;
    decode(d);
    return d;
}

void BlobLoader::decode(BlobData& d)
{
    d.image = QImage();
    d.format.clear();
    d.imageError.clear();
    if (d.data.isEmpty()) {
        d.imageError = QStringLiteral("文件为空");
        return;
    }
    // `git cat-file blob` hands out what is stored: for a file under Git LFS that is the pointer
    if (d.data.startsWith("version https://git-lfs.github.com/spec/")) {
        d.imageError = QStringLiteral("Git LFS 指针文件：仓库里存的是指向大文件的指针，不是图片本身");
        return;
    }
    QBuffer buf(&d.data);
    buf.open(QIODevice::ReadOnly);
    QImageReader reader(&buf); // the format is found from the content, not from a file name
    reader.setAutoTransform(true); // EXIF orientation, as every viewer shows it
    const QByteArray format = reader.format();
    if (format.isEmpty()) {
        d.imageError = QStringLiteral("不是 Qt 能识别的图片（格式不支持，或缺少对应的图片插件）");
        return;
    }
    d.format = QString::fromLatin1(format).toUpper();
    d.image = reader.read();
    if (d.image.isNull())
        d.imageError = QStringLiteral("图片已损坏或无法解码（%1）").arg(reader.errorString());
}
