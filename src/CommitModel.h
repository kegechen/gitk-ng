#pragma once

#include "LogLoader.h"

#include <QAbstractTableModel>
#include <QHash>
#include <QSet>
#include <QStringList>
#include <QVector>
#include <vector>

struct RefInfo {
    enum Kind : quint8 { Local, Remote, Tag, Stash, Other, DetachedHead };
    Kind kind = Other;
    bool current = false;
    QString name;
    QStringList remotes; // Local only: remotes whose same-named branch points at the same commit
};

enum CommitFlag : quint8 { CfBoundary = 1, CfUnstaged = 2, CfStaged = 4, CfMerge = 8 };

struct CommitInfo {
    QByteArray hash;
    QString subject;
    qint64 time = 0;
    quint32 id = 0;
    quint32 parentOff = 0;
    quint32 person = 0;
    quint16 parentCount = 0;
    quint8 flags = 0;
    bool isPseudo() const { return flags & (CfUnstaged | CfStaged); }
};

struct Person {
    QString name;
    QString email;
};

// ---------------------------------------------------------------------------
// Lane layout. Each row stores the segments crossing it, split in a top half
// (row top -> node centre) and a bottom half (node centre -> row bottom), so
// painting a row never needs neighbouring rows.
enum SegKind : quint8 { SegFull, SegTop, SegBottom, SegStub };
struct GraphSeg {
    quint16 from, to;
    quint8 color, kind;
};
struct GraphRow {
    quint32 segOff = 0;
    quint16 segCount = 0;
    quint16 col = 0;
    quint16 width = 0;
    quint8 color = 0;
};

class GraphLayout {
public:
    void reset();
    void add(quint32 id, const quint32* parents, int n, int stubs);
    int rowCount() const { return int(m_rows.size()); }
    const GraphRow& row(int r) const { return m_rows[size_t(r)]; }
    const GraphSeg* segs(const GraphRow& r) const { return m_segs.data() + r.segOff; }

private:
    struct Lane {
        quint32 id = 0;
        quint8 color = 0;
    };
    std::vector<Lane> m_lanes;
    std::vector<GraphRow> m_rows;
    std::vector<GraphSeg> m_segs;
    quint8 m_nextColor = 0;
};

struct SearchSpec {
    enum Mode { None, Text, Hashes } mode = None;
    QString text;
    // Text: space-separated keywords; a commit matches when every keyword is found (any order,
    // case-insensitive) in its subject, author, SHA prefix or ref names...
    QStringList tokens;
    // ...or when its hash is in here. Hashes: the matches. Text: commits whose full message
    // (body included, which the log does not load) matched `git log --grep`.
    QSet<QByteArray> hashes;
};

class CommitModel : public QAbstractTableModel {
    Q_OBJECT
public:
    enum Column { ColSubject, ColAuthor, ColDate, ColSha, ColCount };

    explicit CommitModel(QObject* parent = nullptr);

    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QVariant headerData(int section, Qt::Orientation o, int role) const override;

    void clear();
    void appendBatch(const std::vector<RawCommit>& batch);
    void finishLoading();
    void setRefs(QHash<QByteArray, QVector<RefInfo>> refs);
    void setLocalChanges(const QByteArray& headHash, bool staged, bool unstaged);
    void setFirstParentOnly(bool on) { m_firstParent = on; }

    int count() const { return int(m_commits.size()); }
    const CommitInfo& at(int row) const { return m_commits[size_t(row)]; }
    const Person& person(int row) const { return m_people[at(row).person]; }
    QVector<QByteArray> parentHashes(int row) const;
    QVector<int> childRows(int row) const;
    int rowOf(const QByteArray& hash) const;
    int findPrefix(const QString& prefix) const;
    const QVector<RefInfo>* refsAt(int row) const;
    const GraphLayout& graph() const { return m_graph; }
    int pseudoCount() const { return m_pseudo; }

    void setSearch(SearchSpec spec);
    const SearchSpec& search() const { return m_search; }
    bool isMatch(int row) const { return size_t(row) < m_match.size() && m_match[size_t(row)]; }
    int matchCount() const { return m_matchCount; }
    int matchOrdinal(int row) const; // 1-based position among matches, 0 if not a match
    int nextMatch(int from, bool forward) const;

    static QString formatDate(qint64 t);

signals:
    void matchesChanged();

private:
    quint32 intern(const QByteArray& h);
    quint32 personIndex(const QString& name, const QString& email);
    void layoutRow(int row, bool final);
    void relayout(bool final);
    bool computeMatch(int row) const;

    std::vector<CommitInfo> m_commits;
    std::vector<quint32> m_parentPool;
    QHash<QByteArray, quint32> m_idOf;
    std::vector<QByteArray> m_hashOfId;
    std::vector<qint32> m_rowOfId;
    QHash<quint32, QVector<quint32>> m_childrenOfId;
    std::vector<Person> m_people;
    QHash<QString, quint32> m_personOf;
    QHash<QByteArray, QVector<RefInfo>> m_refs;
    GraphLayout m_graph;
    SearchSpec m_search;
    std::vector<quint8> m_match;
    int m_matchCount = 0;
    int m_pseudo = 0;
    QByteArray m_pseudoHead;
    bool m_firstParent = false;
    bool m_final = false;
};
