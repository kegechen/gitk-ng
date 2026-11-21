#pragma once

#include "DiffDoc.h"

#include <QCache>
#include <QHash>
#include <QObject>
#include <QThreadPool>
#include <atomic>
#include <memory>

struct DiffRequest {
    enum Kind : quint8 { Commit, Unstaged, Staged, Range };
    Kind kind = Commit;
    QByteArray hash; // Commit: the commit; Range: "new" side (empty = working tree)
    QByteArray base; // Range: "old" side
    QString path;    // optional pathspec (single file)
    int context = 3;
    bool ignoreWs = false;
    bool firstParent = false; // merges: diff against the first parent instead of --cc

    QString key() const;
    bool cacheable() const { return kind == Commit || (kind == Range && !hash.isEmpty()); }
};

struct DiffResult {
    DiffRequest req;
    CommitMeta meta;
    ParsedDiff diff;
    QString error;
    qint64 bytes = 0;
    bool bytesTruncated = false;
    int elapsedMs = 0;
};
using DiffResultPtr = std::shared_ptr<const DiffResult>;

// Runs `git show` / `git diff` and parses the output on a worker thread.
// Only the newest request is delivered; finished commit diffs are cached, and
// neighbouring commits can be prefetched so arrow-key browsing is instant.
class DiffLoader : public QObject {
    Q_OBJECT
public:
    explicit DiffLoader(const QString& workDir, QObject* parent = nullptr);
    ~DiffLoader() override;

    void request(const DiffRequest& r);
    void prefetch(const DiffRequest& r);
    void cancel();
    void clearCache();

    static constexpr int kMaxLines = 120000;
    static constexpr qint64 kMaxBytes = 96ll << 20;

signals:
    void loaded(DiffResultPtr result);

private:
    using Token = std::shared_ptr<std::atomic<bool>>;
    void start(const DiffRequest& r, const QString& key);
    void finish(const QString& key, const Token& tok, std::shared_ptr<DiffResult> res);

    QString m_dir;
    QThreadPool m_pool;
    QCache<QString, DiffResultPtr> m_cache;
    QHash<QString, Token> m_inflight;
    QString m_wantKey;     // result the UI is waiting for
    QString m_currentKey;  // job started on behalf of the UI (cancellable)
    bool m_currentCancelable = false;
};
