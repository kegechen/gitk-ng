#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QVector>
#include <vector>

// Line kinds. Everything >= LkMeta belongs to a file section and uses the
// monospace font plus the line-number gutter.
enum LineKind : quint8 {
    LkSubject,
    LkField,
    LkBody,
    LkBlank,
    LkSeparator,
    LkInfo,
    LkNotice,
    LkFileHeader,
    LkMeta,
    LkHunk,
    LkAdd,
    LkDel,
    LkCtx,
    LkGap, // side-by-side only: the empty cell facing a line the other version lacks
};

enum SpanStyle : quint8 {
    SsNormal, SsDim, SsLink, SsAdd, SsDel, SsAccent,
    // reference badges (UI-font lines), styled like the commit list's ref chips; leave room
    // around them (the text needs a few spaces between consecutive badges)
    SsRefLocal, SsRefHead, SsRefRemote, SsRefTag, SsRefOther,
};

struct DiffSpan {
    int start = 0;
    int len = 0;
    quint8 style = SsNormal;
    int link = -1;
};

struct TextRange {
    int start = 0;
    int len = 0;
};

struct DiffLine {
    QString text;
    QString label;           // LkField only
    QVector<DiffSpan> spans; // optional styling (header lines)
    qint32 oldNo = 0;
    qint32 newNo = 0;
    qint32 file = -1;
    qint32 cols = 0;   // visual columns for monospace lines
    quint8 kind = LkCtx;
    quint8 prefix = 0; // number of leading +/- marker columns

    // Side-by-side rows (see SplitDiff.h): one row holds the old version's line (text, kind, oldNo)
    // and the new version's (text2, kind2, newNo), both without +/- markers.
    bool split = false;
    quint8 kind2 = LkCtx;
    qint32 cols2 = 0;
    QString text2;
    QVector<TextRange> marks, marks2; // the changed part of a cell whose partner line differs
};

struct FileEntry {
    QString path;
    QString oldPath;
    QChar status = QLatin1Char('M');
    int adds = 0;
    int dels = 0;
    bool binary = false;
    int line = -1; // header line index in the document, -1 if not rendered
};

struct ParsedDiff {
    std::vector<DiffLine> lines;
    std::vector<FileEntry> files;
    int adds = 0;
    int dels = 0;
    int totalLines = 0;
    bool truncated = false;
};

struct CommitMeta {
    QByteArray hash;
    QList<QByteArray> parents;
    QString authorName, authorEmail;
    qint64 authorTime = 0;
    QString committerName, committerEmail;
    qint64 commitTime = 0;
    QString message;
    bool valid = false;
};

void parseDiff(const QByteArray& patch, qsizetype from, ParsedDiff& out, int maxLines, int maxLineLen = 2000);
// Parses the "%H\x1f%P\x1f...%B\0" header produced by `git show --format=...`.
// Returns the offset where the patch starts.
qsizetype parseShowHeader(const QByteArray& data, CommitMeta& meta);
int visualColumns(QStringView s);
QString expandTabs(QStringView s, int tab = 4);

// Every occurrence of any of `terms` in `s` at or after `from`, in order; overlapping or touching
// occurrences are merged into one range (search highlighting).
QVector<TextRange> findTerms(QStringView s, const QStringList& terms, Qt::CaseSensitivity cs, int from = 0);
