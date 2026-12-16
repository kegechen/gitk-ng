#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QStringList>
#include <atomic>
#include <memory>
#include <vector>

class QThread;

struct RawCommit {
    QByteArray hash;
    QByteArray parents; // space separated hex ids
    QString author;
    QString email;
    qint64 time = 0;
    QString subject;
    char mark = '>'; // '-' = boundary
};
using RawBatch = std::shared_ptr<std::vector<RawCommit>>;

// Streams `git log` on a background thread and emits parsed commits in batches.
// The first batch is emitted as soon as a screenful is available so the list
// can paint immediately; later batches are coalesced to keep the UI thread idle.
class LogLoader : public QObject {
    Q_OBJECT
public:
    LogLoader(const QStringList& gitArgs, const QString& workDir, QObject* parent = nullptr);
    ~LogLoader() override;

    void start();
    void cancel() { m_cancel = true; }
    // Cancels and detaches so the UI thread never blocks waiting for `git log` to die on reload.
    void abandon();

signals:
    void batchReady(RawBatch batch);
    void finished(bool ok, const QString& error, int count);

private:
    void threadMain();

    QStringList m_args;
    QString m_dir;
    QThread* m_thread = nullptr;
    std::atomic<bool> m_cancel{false};
};

Q_DECLARE_METATYPE(RawBatch)
