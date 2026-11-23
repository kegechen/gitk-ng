#include "BlobLoader.h"

#include "Git.h"
#include "ImageDiff.h"

#include <QBuffer>
#include <QFile>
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
            if (gen == m_gen && !p.oldSide.image.isNull() && !p.newSide.image.isNull())
                p.mask = diffMask(p.oldSide.image, p.newSide.image, &p.diffPixels);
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
        QFile f(src.spec);
        if (!f.exists()) {
            d.present = false;
            return d;
        }
        if (!f.open(QIODevice::ReadOnly)) {
            d.error = f.errorString();
            return d;
        }
        if (f.size() > kMaxBytes) {
            d.tooLarge = true;
            return d;
        }
        d.data = f.readAll();
    } else {
        QProcess p;
        Git::setup(p, workDir);
        // git's messages untranslated: "does not exist" below is matched in them
        QProcessEnvironment env = p.processEnvironment();
        env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
        env.insert(QStringLiteral("LANGUAGE"), QStringLiteral("C"));
        p.setProcessEnvironment(env);
        p.setArguments(Git::baseArgs() + QStringList{QStringLiteral("cat-file"), QStringLiteral("blob"), src.spec});
        p.start();
        if (!p.waitForStarted(15000)) {
            d.error = QStringLiteral("无法启动 git：") + p.errorString();
            return d;
        }
        for (;;) {
            const bool more = p.waitForReadyRead(30);
            d.data += p.readAllStandardOutput();
            if (d.data.size() > kMaxBytes) {
                d.data.clear();
                d.tooLarge = true;
                p.kill();
                p.waitForFinished(2000);
                return d;
            }
            if (cancelled && cancelled()) { // superseded: stop reading, the result is dropped
                d.data.clear();
                p.kill();
                p.waitForFinished(2000);
                return d;
            }
            if (!more && p.state() == QProcess::NotRunning)
                break;
        }
        d.data += p.readAllStandardOutput();
        p.waitForFinished(5000);
        const int code = p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1;
        if (code != 0) {
            d.data.clear();
            const QString err = QString::fromUtf8(p.readAllStandardError()).trimmed();
            // "path 'x' does not exist in 'HEAD'", "path 'x' exists on disk, but not in the index":
            // the file is not in that version (a merge, or a status the diff did not tell)
            if (err.contains(QLatin1String("does not exist")) || err.contains(QLatin1String("but not in"))) {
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
