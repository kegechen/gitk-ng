#include "CommitModel.h"

#include <QDateTime>
#include <QVarLengthArray>
#include <algorithm>

// ---------------------------------------------------------------- GraphLayout

void GraphLayout::reset()
{
    m_lanes.clear();
    m_rows.clear();
    m_segs.clear();
    m_nextColor = 0;
}

void GraphLayout::add(quint32 id, const quint32* parents, int n, int stubs)
{
    GraphRow row;
    row.segOff = quint32(m_segs.size());
    const int laneCount = int(m_lanes.size());

    int col = -1;
    for (int i = 0; i < laneCount; ++i) {
        if (m_lanes[size_t(i)].id == id) {
            col = i;
            break;
        }
    }
    quint8 color;
    if (col < 0) { // branch tip: nobody is waiting for this commit yet
        for (int i = 0; i < laneCount; ++i) {
            if (m_lanes[size_t(i)].id == 0) {
                col = i;
                break;
            }
        }
        if (col < 0) {
            col = laneCount;
            m_lanes.push_back({});
        }
        color = quint8(m_nextColor++ & 7);
    } else {
        color = m_lanes[size_t(col)].color;
    }

    int width = col + 1;
    for (int i = 0; i < laneCount; ++i) {
        Lane& l = m_lanes[size_t(i)];
        if (!l.id)
            continue;
        if (l.id == id) {
            m_segs.push_back({quint16(i), quint16(col), l.color, SegTop});
            l.id = 0;
        } else {
            m_segs.push_back({quint16(i), quint16(i), l.color, SegFull});
        }
        width = std::max(width, i + 1);
    }

    for (int k = 0; k < n; ++k) {
        const quint32 p = parents[k];
        int target = -1;
        if (k == 0) {
            target = col; // first parent continues straight down
            m_lanes[size_t(col)] = {p, color};
        } else {
            for (int j = 0; j < int(m_lanes.size()); ++j) {
                if (m_lanes[size_t(j)].id == p) {
                    target = j;
                    break;
                }
            }
            if (target < 0) {
                for (int j = col + 1; j < int(m_lanes.size()); ++j) {
                    if (!m_lanes[size_t(j)].id) {
                        target = j;
                        break;
                    }
                }
                if (target < 0) {
                    target = int(m_lanes.size());
                    m_lanes.push_back({});
                }
                m_lanes[size_t(target)] = {p, quint8(m_nextColor++ & 7)};
            }
        }
        m_segs.push_back({quint16(col), quint16(target), m_lanes[size_t(target)].color, SegBottom});
        width = std::max(width, target + 1);
    }
    if (stubs > 0)
        m_segs.push_back({quint16(col), quint16(col), color, SegStub});

    while (!m_lanes.empty() && m_lanes.back().id == 0)
        m_lanes.pop_back();

    row.segCount = quint16(std::min<size_t>(m_segs.size() - row.segOff, 0xffff));
    row.col = quint16(col);
    row.color = color;
    row.width = quint16(width);
    m_rows.push_back(row);
}

// ---------------------------------------------------------------- CommitModel

CommitModel::CommitModel(QObject* parent) : QAbstractTableModel(parent)
{
    clear();
}

int CommitModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : int(m_commits.size());
}

int CommitModel::columnCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : ColCount;
}

QString CommitModel::formatDate(qint64 t)
{
    return QDateTime::fromSecsSinceEpoch(t).toString(QStringLiteral("yyyy-MM-dd HH:mm"));
}

QVariant CommitModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || size_t(index.row()) >= m_commits.size())
        return {};
    const CommitInfo& c = m_commits[size_t(index.row())];
    const Person& p = m_people[c.person];
    if (role == Qt::DisplayRole) {
        switch (index.column()) {
        case ColSubject: return c.subject;
        case ColAuthor: return p.name;
        case ColDate: return c.isPseudo() ? QString() : formatDate(c.time);
        case ColSha: return c.isPseudo() ? QString() : QString::fromLatin1(c.hash);
        }
    } else if (role == Qt::ToolTipRole) {
        switch (index.column()) {
        case ColSubject: {
            QString tip = c.subject.toHtmlEscaped();
            if (const auto* refs = refsAt(index.row())) {
                QStringList names;
                for (const RefInfo& r : *refs) {
                    names << r.name;
                    for (const QString& rm : r.remotes)
                        names << rm + QLatin1Char('/') + r.name;
                }
                tip += QStringLiteral("<br><span style='color:gray'>") + names.join(QStringLiteral(", ")).toHtmlEscaped() + QStringLiteral("</span>");
            }
            return tip;
        }
        case ColAuthor: return p.email.isEmpty() ? p.name : QStringLiteral("%1 <%2>").arg(p.name, p.email);
        case ColDate: return c.isPseudo() ? QVariant() : QVariant(QDateTime::fromSecsSinceEpoch(c.time).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss dddd")));
        case ColSha: return c.isPseudo() ? QVariant() : QVariant(QString::fromLatin1(c.hash));
        }
    }
    return {};
}

QVariant CommitModel::headerData(int section, Qt::Orientation o, int role) const
{
    if (o != Qt::Horizontal || role != Qt::DisplayRole)
        return {};
    switch (section) {
    case ColSubject: return QStringLiteral("提交说明");
    case ColAuthor: return QStringLiteral("作者");
    case ColDate: return QStringLiteral("日期");
    case ColSha: return QStringLiteral("SHA");
    }
    return {};
}

void CommitModel::clear()
{
    const bool hadMatches = m_matchCount > 0;
    beginResetModel();
    m_commits.clear();
    m_parentPool.assign(2, 0); // slots [0, 1] reserved for at most two pseudo rows
    m_idOf.clear();
    m_hashOfId.assign(1, {});
    m_rowOfId.assign(1, -1); // id 0 is the "empty lane" sentinel
    m_childrenOfId.clear();
    m_people.clear();
    m_personOf.clear();
    m_people.push_back({});
    m_refs.clear();
    m_graph.reset();
    m_match.clear();
    m_matchCount = 0;
    m_pseudo = 0;
    m_pseudoHead.clear();
    m_final = false;
    endResetModel();
    if (hadMatches)
        emit matchesChanged();
}

quint32 CommitModel::intern(const QByteArray& h)
{
    auto it = m_idOf.constFind(h);
    if (it != m_idOf.constEnd())
        return it.value();
    const quint32 id = quint32(m_rowOfId.size());
    m_rowOfId.push_back(-1);
    m_hashOfId.push_back(h);
    m_idOf.insert(h, id);
    return id;
}

quint32 CommitModel::personIndex(const QString& name, const QString& email)
{
    QString key = name;
    key += QChar(0x1f);
    key += email;
    auto it = m_personOf.constFind(key);
    if (it != m_personOf.constEnd())
        return it.value();
    const quint32 idx = quint32(m_people.size());
    m_people.push_back({name, email});
    m_personOf.insert(key, idx);
    return idx;
}

void CommitModel::layoutRow(int row, bool final)
{
    const CommitInfo& c = m_commits[size_t(row)];
    int pc = (c.flags & CfBoundary) ? 0 : c.parentCount;
    if (m_firstParent && pc > 1)
        pc = 1;
    QVarLengthArray<quint32, 64> ps;
    int stubs = 0;
    for (int i = 0; i < pc; ++i) {
        const quint32 p = m_parentPool[c.parentOff + quint32(i)];
        if (final && m_rowOfId[p] < 0)
            ++stubs;
        else
            ps.push_back(p);
    }
    m_graph.add(c.id, ps.data(), int(ps.size()), stubs);
}

void CommitModel::relayout(bool final)
{
    m_graph.reset();
    for (int r = 0; r < int(m_commits.size()); ++r)
        layoutRow(r, final);
}

void CommitModel::appendBatch(const std::vector<RawCommit>& batch)
{
    if (batch.empty())
        return;
    const int first = int(m_commits.size());
    beginInsertRows({}, first, first + int(batch.size()) - 1);
    m_commits.reserve(m_commits.size() + batch.size());
    for (const RawCommit& rc : batch) {
        CommitInfo c;
        c.hash = rc.hash;
        c.subject = rc.subject;
        c.time = rc.time;
        c.id = intern(rc.hash);
        c.person = personIndex(rc.author, rc.email);
        if (rc.mark == '-')
            c.flags |= CfBoundary;
        c.parentOff = quint32(m_parentPool.size());
        const char* s = rc.parents.constData();
        const qsizetype len = rc.parents.size();
        qsizetype start = 0;
        for (qsizetype i = 0; i <= len; ++i) {
            if (i == len || s[i] == ' ') {
                if (i > start) {
                    const quint32 pid = intern(QByteArray(s + start, i - start));
                    m_parentPool.push_back(pid);
                    auto& kids = m_childrenOfId[pid];
                    if (!kids.contains(c.id))
                        kids.push_back(c.id);
                }
                start = i + 1;
            }
        }
        c.parentCount = quint16(m_parentPool.size() - c.parentOff);
        if (c.parentCount > 1)
            c.flags |= CfMerge;
        const int row = int(m_commits.size());
        m_rowOfId[c.id] = row;
        m_commits.push_back(std::move(c));
        layoutRow(row, false);
    }
    if (m_search.mode != SearchSpec::None) {
        m_match.resize(m_commits.size(), 0);
        for (int r = first; r < int(m_commits.size()); ++r) {
            if (computeMatch(r)) {
                m_match[size_t(r)] = 1;
                ++m_matchCount;
            }
        }
    }
    endInsertRows();
    if (m_search.mode != SearchSpec::None)
        emit matchesChanged();
}

void CommitModel::finishLoading()
{
    m_final = true;
    bool missing = false;
    for (const CommitInfo& c : m_commits) {
        if (c.flags & CfBoundary)
            continue;
        const quint16 pc = (m_firstParent && c.parentCount > 1) ? quint16(1) : c.parentCount;
        for (quint16 i = 0; i < pc && !missing; ++i)
            missing = m_rowOfId[m_parentPool[c.parentOff + i]] < 0;
        if (missing)
            break;
    }
    if (missing) {
        relayout(true);
        if (!m_commits.empty())
            emit dataChanged(index(0, 0), index(count() - 1, 0));
    }
}

void CommitModel::setRefs(QHash<QByteArray, QVector<RefInfo>> refs)
{
    m_refs = std::move(refs);
    if (!m_commits.empty())
        emit dataChanged(index(0, 0), index(count() - 1, 0));
}

void CommitModel::setLocalChanges(const QByteArray& headHash, bool staged, bool unstaged)
{
    // unchanged? (common case on every auto-refresh)
    const int want = headHash.isEmpty() ? 0 : (int(staged) + int(unstaged));
    if (want == m_pseudo && headHash == m_pseudoHead) {
        bool same = true;
        if (unstaged && want > 0 && !(m_commits[0].flags & CfUnstaged))
            same = false;
        if (staged && want > 0 && !(m_commits[size_t(m_pseudo - 1)].flags & CfStaged))
            same = false;
        if (same)
            return;
    }
    m_pseudoHead = headHash;

    std::vector<CommitInfo> rows;
    if (!headHash.isEmpty()) {
        const quint32 headId = intern(headHash);
        if (unstaged) {
            CommitInfo c;
            c.hash = QByteArrayLiteral("::unstaged");
            c.subject = QStringLiteral("本地未暂存的修改（工作区）");
            c.id = intern(c.hash);
            c.flags = CfUnstaged;
            rows.push_back(c);
        }
        if (staged) {
            CommitInfo c;
            c.hash = QByteArrayLiteral("::staged");
            c.subject = QStringLiteral("已暂存、尚未提交的修改（索引）");
            c.id = intern(c.hash);
            c.flags = CfStaged;
            rows.push_back(c);
        }
        if (m_parentPool.size() < 2)
            m_parentPool.resize(2, 0);
        for (size_t i = 0; i < rows.size(); ++i) {
            rows[i].parentOff = quint32(i); // reuse reserved slots [0, 1]
            m_parentPool[i] = i + 1 < rows.size() ? rows[i + 1].id : headId;
            rows[i].parentCount = 1;
        }
    }

    const int oldK = m_pseudo;
    const int newK = int(rows.size());
    const bool hadUnstaged = oldK > 0 && (m_commits[0].flags & CfUnstaged);
    const bool hadStaged = oldK > 0 && (m_commits[size_t(oldK - 1)].flags & CfStaged);
    for (int i = 0; i < oldK; ++i)
        m_rowOfId[m_commits[size_t(i)].id] = -1;

    if (newK < oldK) {
        // When removing only ::unstaged above a remaining ::staged row, remove row 0 so selection
        // stays on ::staged instead of shifting onto the deleted row's slot.
        const bool removeFront = (oldK == 2 && newK == 1 && hadUnstaged && hadStaged && staged && !unstaged);
        const int r0 = removeFront ? 0 : newK;
        const int r1 = removeFront ? 0 : oldK - 1;
        beginRemoveRows({}, r0, r1);
        m_commits.erase(m_commits.begin() + r0, m_commits.begin() + r1 + 1);
        for (int i = 0; i < newK; ++i)
            m_commits[size_t(i)] = std::move(rows[size_t(i)]);
        if (m_match.size() >= size_t(oldK))
            m_match.erase(m_match.begin() + r0, m_match.begin() + r1 + 1);
        m_pseudo = newK;
        for (int r = 0; r < int(m_commits.size()); ++r)
            m_rowOfId[m_commits[size_t(r)].id] = r;
        relayout(m_final);
        endRemoveRows();
    } else if (newK > oldK) {
        const bool insertFront = (oldK == 1 && newK == 2 && !hadUnstaged && hadStaged && staged && unstaged);
        const int i0 = insertFront ? 0 : oldK;
        const int add = newK - oldK;
        beginInsertRows({}, i0, i0 + add - 1);
        m_commits.insert(m_commits.begin() + i0, size_t(add), CommitInfo{});
        for (int i = 0; i < newK; ++i)
            m_commits[size_t(i)] = std::move(rows[size_t(i)]);
        if (m_search.mode != SearchSpec::None)
            m_match.insert(m_match.begin() + i0, size_t(add), quint8(0));
        m_pseudo = newK;
        for (int r = 0; r < int(m_commits.size()); ++r)
            m_rowOfId[m_commits[size_t(r)].id] = r;
        relayout(m_final);
        endInsertRows();
    } else if (newK > 0) {
        for (int i = 0; i < newK; ++i) {
            m_commits[size_t(i)] = std::move(rows[size_t(i)]);
            m_rowOfId[m_commits[size_t(i)].id] = i;
        }
        relayout(m_final);
    }
    if (!m_commits.empty())
        emit dataChanged(index(0, 0), index(count() - 1, 0));
}

QVector<QByteArray> CommitModel::parentHashes(int row) const
{
    QVector<QByteArray> out;
    if (row < 0 || row >= count())
        return out;
    const CommitInfo& c = at(row);
    for (quint16 i = 0; i < c.parentCount; ++i) {
        const quint32 id = m_parentPool[c.parentOff + i];
        if (id < m_hashOfId.size())
            out << m_hashOfId[id];
    }
    return out;
}

QVector<int> CommitModel::childRows(int row) const
{
    QVector<int> out;
    if (row < 0 || row >= count())
        return out;
    const quint32 id = at(row).id;
    // Check pseudo rows first (at most 2, positioned at the top)
    for (int r = 0; r < m_pseudo && r < row; ++r) {
        const CommitInfo& c = m_commits[size_t(r)];
        for (quint16 i = 0; i < c.parentCount; ++i) {
            if (m_parentPool[c.parentOff + i] == id) {
                out << r;
                break;
            }
        }
    }
    auto it = m_childrenOfId.constFind(id);
    if (it != m_childrenOfId.constEnd()) {
        for (quint32 cid : it.value()) {
            const qint32 cr = cid < m_rowOfId.size() ? m_rowOfId[cid] : -1;
            if (cr >= m_pseudo && cr < row)
                out << cr;
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

int CommitModel::rowOf(const QByteArray& hash) const
{
    auto it = m_idOf.constFind(hash);
    if (it == m_idOf.constEnd())
        return -1;
    return m_rowOfId[it.value()];
}

static bool isHexString(const QString& s)
{
    for (QChar ch : s) {
        const char16_t c = ch.unicode();
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
            return false;
    }
    return !s.isEmpty();
}

int CommitModel::findPrefix(const QString& prefix) const
{
    if (prefix.size() < 4 || !isHexString(prefix))
        return -1;
    const QByteArray p = prefix.toLatin1().toLower();
    for (int r = m_pseudo; r < count(); ++r)
        if (m_commits[size_t(r)].hash.startsWith(p))
            return r;
    return -1;
}

const QVector<RefInfo>* CommitModel::refsAt(int row) const
{
    if (m_refs.isEmpty())
        return nullptr;
    auto it = m_refs.constFind(at(row).hash);
    return it == m_refs.constEnd() ? nullptr : &it.value();
}

// ---------------------------------------------------------------- search

bool CommitModel::computeMatch(int row) const
{
    const CommitInfo& c = m_commits[size_t(row)];
    if (c.isPseudo())
        return false;
    if (m_search.mode == SearchSpec::Hashes)
        return m_search.hashes.contains(c.hash);
    if (m_search.mode != SearchSpec::Text)
        return false;
    if (m_search.hashes.contains(c.hash))
        return true;
    if (m_search.tokens.isEmpty())
        return false;
    const Person& p = m_people[c.person];
    const QVector<RefInfo>* refs = refsAt(row);
    for (const QString& t : m_search.tokens) {
        bool found = c.subject.contains(t, Qt::CaseInsensitive) || p.name.contains(t, Qt::CaseInsensitive) ||
                     p.email.contains(t, Qt::CaseInsensitive) ||
                     (t.size() >= 4 && isHexString(t) && c.hash.startsWith(t.toLatin1().toLower()));
        if (!found && refs) {
            for (const RefInfo& r : *refs) {
                if (r.name.contains(t, Qt::CaseInsensitive)) {
                    found = true;
                    break;
                }
                for (const QString& rm : r.remotes) {
                    if (rm.contains(t, Qt::CaseInsensitive) ||
                        (rm + QLatin1Char('/') + r.name).contains(t, Qt::CaseInsensitive)) {
                        found = true;
                        break;
                    }
                }
                if (found)
                    break;
            }
        }
        if (!found)
            return false;
    }
    return true;
}

void CommitModel::setSearch(SearchSpec spec)
{
    m_search = std::move(spec);
    m_match.assign(m_commits.size(), 0);
    m_matchCount = 0;
    if (m_search.mode != SearchSpec::None) {
        for (int r = 0; r < count(); ++r) {
            if (computeMatch(r)) {
                m_match[size_t(r)] = 1;
                ++m_matchCount;
            }
        }
    }
    if (!m_commits.empty())
        emit dataChanged(index(0, 0), index(count() - 1, ColCount - 1));
    emit matchesChanged();
}

int CommitModel::matchOrdinal(int row) const
{
    if (!isMatch(row))
        return 0;
    int n = 0;
    for (int r = 0; r <= row; ++r)
        n += m_match[size_t(r)];
    return n;
}

int CommitModel::nextMatch(int from, bool forward) const
{
    const int n = count();
    if (m_matchCount == 0 || n == 0)
        return -1;
    for (int step = 1; step <= n; ++step) {
        int r = forward ? from + step : from - step;
        r = ((r % n) + n) % n;
        if (m_match[size_t(r)])
            return r;
    }
    return -1;
}
