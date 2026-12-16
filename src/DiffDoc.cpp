#include "DiffDoc.h"

#include <QStringDecoder>
#include <QStringList>
#include <algorithm>
#include <cstring>

// File contents are usually UTF-8, but legacy repositories (GBK sources on
// Chinese Windows) are common: fall back to the ANSI code page on bad UTF-8.
static QString decode(const char* p, qsizetype n)
{
    qsizetype i = 0;
    while (i < n && uchar(p[i]) < 0x80)
        ++i;
    if (i == n)
        return QString::fromLatin1(p, n);
    QStringDecoder dec(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    QString s = dec(QByteArrayView(p, n));
    if (dec.hasError())
        return QString::fromLocal8Bit(p, n);
    return s;
}

int visualColumns(QStringView s)
{
    int n = 0;
    for (QChar ch : s) {
        const char16_t c = ch.unicode();
        if (c < 0x1100)
            n += 1;
        else if (ch.isLowSurrogate())
            n += 0;
        else if (ch.isHighSurrogate())
            n += 2;
        else if ((c >= 0x1100 && c <= 0x115F) || (c >= 0x2E80 && c <= 0xA4CF) || (c >= 0xAC00 && c <= 0xD7A3) ||
                 (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE4F) || (c >= 0xFF00 && c <= 0xFF60) ||
                 (c >= 0xFFE0 && c <= 0xFFE6))
            n += 2;
        else
            n += 1;
    }
    return n;
}

QString expandTabs(QStringView s, int tab)
{
    if (!s.contains(u'\t'))
        return s.toString();
    QString r;
    r.reserve(s.size() + 16);
    int col = 0;
    for (QChar ch : s) {
        if (ch == u'\t') {
            const int n = tab - (col % tab);
            r.append(QString(n, u' '));
            col += n;
        } else {
            r.append(ch);
            ++col;
        }
    }
    return r;
}

static inline bool startsWith(const char* p, qsizetype n, const char* lit)
{
    const size_t l = strlen(lit);
    return n >= qsizetype(l) && memcmp(p, lit, l) == 0;
}

// Undo git's C-style quoting ("a\tb", octal escapes for raw bytes).
static QString unquote(const QByteArray& s)
{
    if (s.size() < 2 || s.front() != '"' || s.back() != '"')
        return QString::fromUtf8(s);
    QByteArray out;
    out.reserve(s.size());
    for (qsizetype i = 1; i < s.size() - 1; ++i) {
        char c = s[i];
        if (c != '\\' || i + 1 >= s.size() - 1) {
            out += c;
            continue;
        }
        c = s[++i];
        switch (c) {
        case 'n': out += '\n'; break;
        case 't': out += '\t'; break;
        case 'r': out += '\r'; break;
        case 'a': out += '\a'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'v': out += '\v'; break;
        case '"': out += '"'; break;
        case '\\': out += '\\'; break;
        default:
            if (c >= '0' && c <= '7' && i + 2 < s.size() - 1 && s[i + 1] >= '0' && s[i + 1] <= '7' &&
                s[i + 2] >= '0' && s[i + 2] <= '7') {
                const int v = (c - '0') * 64 + (s[i + 1] - '0') * 8 + (s[i + 2] - '0');
                out += char(v);
                i += 2;
            } else {
                out += c;
            }
        }
    }
    return QString::fromUtf8(out);
}

static QString stripAB(const QString& p)
{
    if (p.size() > 2 && p.at(1) == u'/' && (p.at(0) == u'a' || p.at(0) == u'b'))
        return p.mid(2);
    return p;
}

static QString pathFromDiffGit(const QByteArray& s)
{
    if (s.startsWith('"')) {
        // "a/x" "b/y" or "a/x" b/y (skipping escaped quotes inside the first token)
        qsizetype close = -1;
        for (qsizetype i = 1; i < s.size(); ++i) {
            if (s[i] == '\\') {
                ++i;
                continue;
            }
            if (s[i] == '"') {
                close = i;
                break;
            }
        }
        if (close > 0 && close + 2 <= s.size() && s[close + 1] == ' ') {
            const QByteArray second = s.mid(close + 2);
            return stripAB(unquote(second));
        }
        return stripAB(unquote(s));
    }
    const qsizetype L = s.size();
    if (L % 2 == 1) {
        const qsizetype half = (L - 1) / 2;
        if (s[half] == ' ') {
            const QByteArray a = s.left(half), b = s.mid(half + 1);
            if (a.size() > 2 && a.startsWith("a/") && b.startsWith("b/") && a.mid(2) == b.mid(2))
                return QString::fromUtf8(b.mid(2));
        }
    }
    // left unquoted, right quoted: a/old "b/new\tname"
    const qsizetype qpos = s.indexOf(" \"b/");
    if (qpos > 0)
        return stripAB(unquote(s.mid(qpos + 1)));
    const qsizetype i = s.indexOf(" b/");
    if (i > 0)
        return QString::fromUtf8(s.mid(i + 3));
    return QString::fromUtf8(s);
}

static QString clip(QString s, int maxLen)
{
    if (s.size() > maxLen) {
        int cut = maxLen;
        if (cut > 0 && s.at(cut - 1).isHighSurrogate())
            --cut;
        s.truncate(cut);
        s += QStringLiteral(" …");
    }
    return s;
}

static QByteArray stripDiffHeaderTab(const QByteArray& raw)
{
    // Git escapes literal tabs inside C-quoted paths as `\t`, so any literal 0x09 byte is the
    // trailing separator Git appends after spaced filenames (whether quoted or unquoted).
    const qsizetype tab = raw.indexOf('\t');
    return tab >= 0 ? raw.left(tab) : raw;
}

void parseDiff(const QByteArray& patch, qsizetype from, ParsedDiff& out, int maxLines, int maxLineLen)
{
    const char* data = patch.constData();
    const qsizetype size = patch.size();
    qsizetype pos = from;

    int fileIdx = -1;
    bool headerEmitted = false;
    bool inHunk = false;
    bool binarySkip = false;
    int nParents = 1;
    int oldNo = 0, newNo = 0;
    std::vector<DiffLine> pendingMeta;
    QString modeOld;

    auto room = [&] { return int(out.lines.size()) < maxLines; };
    auto push = [&](DiffLine&& l) {
        ++out.totalLines;
        if (!room()) {
            out.truncated = true;
            return;
        }
        out.lines.push_back(std::move(l));
    };
    auto meta = [&](const QString& text) {
        DiffLine l;
        l.kind = LkMeta;
        l.file = fileIdx;
        l.text = text;
        l.cols = visualColumns(text);
        pendingMeta.push_back(std::move(l));
    };
    auto emitHeader = [&] {
        if (fileIdx < 0 || headerEmitted)
            return;
        headerEmitted = true;
        FileEntry& f = out.files[size_t(fileIdx)];
        DiffLine h;
        h.kind = LkFileHeader;
        h.file = fileIdx;
        if ((f.status == u'R' || f.status == u'C') && !f.oldPath.isEmpty() && f.oldPath != f.path)
            h.text = f.oldPath + QStringLiteral("  →  ") + f.path;
        else
            h.text = f.path;
        if (room())
            f.line = int(out.lines.size());
        push(std::move(h));
        for (DiffLine& m : pendingMeta)
            push(std::move(m));
        pendingMeta.clear();
    };

    while (pos < size) {
        qsizetype nl = patch.indexOf('\n', pos);
        if (nl < 0)
            nl = size;
        const char* p = data + pos;
        qsizetype n = nl - pos;
        pos = nl + 1;
        if (n > 0 && p[n - 1] == '\r')
            --n;

        const bool isGit = startsWith(p, n, "diff --git ");
        if (isGit || startsWith(p, n, "diff --cc ") || startsWith(p, n, "diff --combined ")) {
            emitHeader();
            FileEntry f;
            if (isGit) {
                f.path = pathFromDiffGit(QByteArray(p + 11, n - 11));
                nParents = 1;
            } else {
                const qsizetype off = startsWith(p, n, "diff --cc ") ? 10 : 16;
                f.path = unquote(QByteArray(p + off, n - off));
                nParents = 2;
            }
            out.files.push_back(f);
            fileIdx = int(out.files.size()) - 1;
            headerEmitted = false;
            inHunk = false;
            binarySkip = false;
            pendingMeta.clear();
            modeOld.clear();
            continue;
        }
        if (fileIdx < 0 || binarySkip)
            continue;
        FileEntry& f = out.files[size_t(fileIdx)];

        if (startsWith(p, n, "@@")) {
            int ats = 0;
            while (ats < n && p[ats] == '@')
                ++ats;
            if (ats >= 2 && ats < n && p[ats] == ' ') {
                emitHeader();
                inHunk = true;
                oldNo = 0;
                newNo = 0;
                nParents = std::max(1, ats - 1);
                // parse "-a,b ... +c,d"
                qsizetype i = ats;
                bool gotOld = false;
                while (i < n) {
                    while (i < n && p[i] == ' ')
                        ++i;
                    if (i >= n || p[i] == '@')
                        break;
                    const char sign = p[i++];
                    qsizetype j = i;
                    while (j < n && p[j] >= '0' && p[j] <= '9')
                        ++j;
                    const int v = QByteArray::fromRawData(p + i, j - i).toInt();
                    if (sign == '-' && !gotOld) {
                        oldNo = v;
                        gotOld = true;
                    } else if (sign == '+') {
                        newNo = v;
                    }
                    while (j < n && p[j] != ' ')
                        ++j;
                    i = j;
                }
                if (!room()) {
                    push(DiffLine());
                    continue;
                }
                DiffLine l;
                l.kind = LkHunk;
                l.file = fileIdx;
                l.text = clip(expandTabs(decode(p, n)), maxLineLen);
                l.cols = visualColumns(l.text);
                push(std::move(l));
                continue;
            }
        }

        if (!inHunk) {
            const QByteArray line(p, n);
            if (startsWith(p, n, "index "))
                continue;
            if (startsWith(p, n, "--- ")) {
                const QString o = unquote(stripDiffHeaderTab(line.mid(4)));
                if (o == QLatin1String("/dev/null")) {
                    if (f.status == u'M')
                        f.status = QLatin1Char('A');
                } else if (f.oldPath.isEmpty()) {
                    f.oldPath = stripAB(o);
                }
                continue;
            }
            if (startsWith(p, n, "+++ ")) {
                const QString nw = unquote(stripDiffHeaderTab(line.mid(4)));
                if (nw == QLatin1String("/dev/null"))
                    f.status = QLatin1Char('D');
                else
                    f.path = stripAB(nw);
                continue;
            }
            if (startsWith(p, n, "new file mode ")) {
                f.status = QLatin1Char('A');
                meta(QStringLiteral("新文件 · 模式 ") + QString::fromUtf8(line.mid(14)));
                continue;
            }
            if (startsWith(p, n, "deleted file mode ")) {
                f.status = QLatin1Char('D');
                meta(QStringLiteral("已删除 · 模式 ") + QString::fromUtf8(line.mid(18)));
                continue;
            }
            if (startsWith(p, n, "rename from ")) {
                f.status = QLatin1Char('R');
                f.oldPath = unquote(line.mid(12));
                continue;
            }
            if (startsWith(p, n, "rename to ")) {
                f.path = unquote(line.mid(10));
                continue;
            }
            if (startsWith(p, n, "copy from ")) {
                f.status = QLatin1Char('C');
                f.oldPath = unquote(line.mid(10));
                continue;
            }
            if (startsWith(p, n, "copy to ")) {
                f.path = unquote(line.mid(8));
                continue;
            }
            if (startsWith(p, n, "similarity index ")) {
                meta(QStringLiteral("相似度 ") + QString::fromUtf8(line.mid(17)));
                continue;
            }
            if (startsWith(p, n, "dissimilarity index "))
                continue;
            if (startsWith(p, n, "old mode ")) {
                modeOld = QString::fromUtf8(line.mid(9));
                continue;
            }
            if (startsWith(p, n, "new mode ")) {
                if (f.status == u'M')
                    f.status = QLatin1Char('T');
                meta(QStringLiteral("模式变更 %1 → %2").arg(modeOld, QString::fromUtf8(line.mid(9))));
                continue;
            }
            if (startsWith(p, n, "Binary files ") || startsWith(p, n, "GIT binary patch")) {
                f.binary = true;
                if (startsWith(p, n, "Binary files /dev/null and ") && f.status == u'M')
                    f.status = QLatin1Char('A');
                else if (startsWith(p, n, "Binary files ") && line.endsWith(" and /dev/null differ") && f.status == u'M')
                    f.status = QLatin1Char('D');
                meta(QStringLiteral("二进制文件，不显示内容差异"));
                binarySkip = startsWith(p, n, "GIT binary patch");
                continue;
            }
            meta(clip(expandTabs(decode(p, n)), maxLineLen));
            continue;
        }

        // ---- hunk body
        if (n > 0 && p[0] == '\\') {
            if (room()) {
                DiffLine l;
                l.kind = LkMeta;
                l.file = fileIdx;
                l.text = decode(p, n);
                l.cols = visualColumns(l.text);
                push(std::move(l));
            } else {
                push(DiffLine());
            }
            continue;
        }
        const int pl = int(std::min<qsizetype>(nParents, n));
        bool plus = false, minus = false, valid = true;
        for (int i = 0; i < pl; ++i) {
            if (p[i] == '+')
                plus = true;
            else if (p[i] == '-')
                minus = true;
            else if (p[i] != ' ')
                valid = false;
        }
        if (!valid) {
            // something unexpected inside a hunk: show it verbatim
            inHunk = false;
            if (room()) {
                DiffLine l;
                l.kind = LkMeta;
                l.file = fileIdx;
                l.text = clip(expandTabs(decode(p, n)), maxLineLen);
                l.cols = visualColumns(l.text);
                push(std::move(l));
            } else {
                push(DiffLine());
            }
            continue;
        }
        DiffLine l;
        l.file = fileIdx;
        if (plus) {
            l.kind = LkAdd;
            l.newNo = newNo++;
            ++f.adds;
            ++out.adds;
        } else if (minus) {
            l.kind = LkDel;
            if (nParents == 1)
                l.oldNo = oldNo++;
            ++f.dels;
            ++out.dels;
        } else {
            l.kind = LkCtx;
            if (nParents == 1)
                l.oldNo = oldNo++;
            l.newNo = newNo++;
        }
        if (!room()) {
            push(DiffLine());
            continue;
        }
        l.prefix = quint8(pl);
        l.text = clip(QString::fromLatin1(p, pl) + expandTabs(decode(p + pl, n - pl)), maxLineLen);
        l.cols = visualColumns(l.text);
        push(std::move(l));
    }
    emitHeader();
}

qsizetype parseShowHeader(const QByteArray& data, CommitMeta& meta)
{
    const qsizetype nul = data.indexOf('\0');
    if (nul < 0)
        return 0;
    const QByteArray head = data.left(nul);
    QList<QByteArray> f = head.split('\x1f');
    if (f.size() < 9)
        return nul + 1;
    while (f.size() > 9) { // message containing \x1f: join back
        f[8] += '\x1f' + f.takeAt(9);
    }
    meta.hash = f[0].trimmed();
    for (const QByteArray& p : f[1].split(' '))
        if (!p.isEmpty())
            meta.parents << p;
    meta.authorName = QString::fromUtf8(f[2]);
    meta.authorEmail = QString::fromUtf8(f[3]);
    meta.authorTime = f[4].toLongLong();
    meta.committerName = QString::fromUtf8(f[5]);
    meta.committerEmail = QString::fromUtf8(f[6]);
    meta.commitTime = f[7].toLongLong();
    meta.message = QString::fromUtf8(f[8]);
    meta.valid = true;
    return nul + 1;
}

QVector<TextRange> findTerms(QStringView s, const QStringList& terms, Qt::CaseSensitivity cs, int from)
{
    QVector<TextRange> out;
    for (const QString& t : terms) {
        if (t.isEmpty())
            continue;
        for (qsizetype at = s.indexOf(t, from, cs); at >= 0; at = s.indexOf(t, at + t.size(), cs))
            out.push_back({int(at), int(t.size())});
    }
    if (out.size() < 2)
        return out;
    std::sort(out.begin(), out.end(), [](const TextRange& a, const TextRange& b) { return a.start < b.start; });
    int w = 0;
    for (int k = 1; k < out.size(); ++k) {
        TextRange& last = out[w];
        const TextRange& r = out[k];
        if (r.start <= last.start + last.len)
            last.len = std::max(last.len, r.start + r.len - last.start);
        else
            out[++w] = r;
    }
    out.resize(w + 1);
    return out;
}
