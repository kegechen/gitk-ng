#pragma once

#include <QByteArray>
#include <QImage>
#include <QObject>
#include <QString>
#include <QThreadPool>
#include <atomic>
#include <functional>
#include <memory>

// Where one side of a file comparison comes from: a blob in git, or a file in the work tree.
struct BlobSource {
    enum Kind : quint8 { None, Git, File };
    Kind kind = None;
    QString spec;  // Git: the object as `git cat-file` names it ("<rev>:<path>", ":<path>" is the index); File: the path
    QString label; // for the user: "父提交 1a2b3c4", "索引", "工作区"

    static BlobSource git(const QString& spec, const QString& label) { return {Git, spec, label}; }
    static BlobSource file(const QString& path, const QString& label) { return {File, path, label}; }
};

// What was read from a source, and the picture in it if there is one.
struct BlobData {
    bool present = false;  // the source exists (a file added or deleted in the change has one side only)
    bool tooLarge = false; // over BlobLoader::kMaxBytes: not read
    QString label;
    QString error;     // could not be read
    QByteArray data;   // the content
    QImage image;      // decoded with Qt's image plugins; null when it is no picture Qt can read
    QString format;    // "PNG", "JPEG", ... (empty without a picture)
    QString imageError; // why `data` is no picture (also set for a damaged one)
};

// Both sides of a file comparison, and where their pictures differ.
struct BlobPair {
    BlobData oldSide, newSide;
    QImage mask;           // diffMask() of the two pictures; null unless both sides are pictures
    qint64 diffPixels = 0; // the pixels marked in it
};

// Reads the two sides of a file comparison on worker threads, decodes them as pictures and
// compares those there (a large PNG takes a while). Only the newest request is delivered.
class BlobLoader : public QObject {
    Q_OBJECT
public:
    explicit BlobLoader(const QString& workDir, QObject* parent = nullptr);
    ~BlobLoader() override;

    // Returns the number the result will carry.
    int load(const BlobSource& oldSide, const BlobSource& newSide);
    void cancel(); // drops the result of the request in progress

    static constexpr qint64 kMaxBytes = 64ll << 20;

    // Reads and decodes one source (blocking; the loader's worker threads call it). `cancelled`
    // is asked while git is read: when it says yes the reading stops (and `data` stays empty).
    static BlobData read(const BlobSource& src, const QString& workDir, const std::function<bool()>& cancelled = {});
    // Fills `image` / `format` / `imageError` of `d` from its data.
    static void decode(BlobData& d);

signals:
    void loaded(int generation, const BlobPair& pair);

private:
    struct Job;
    QString m_dir;
    QThreadPool m_pool;
    std::atomic<int> m_gen{0}; // read by the workers to skip requests that were superseded
};
