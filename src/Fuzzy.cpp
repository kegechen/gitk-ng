#include "Fuzzy.h"

#include <algorithm>
#include <limits>

namespace {

constexpr int kNoMatch = std::numeric_limits<int>::min();

bool wordStart(QStringView s, int i)
{
    if (i == 0)
        return true;
    const QChar p = s[i - 1];
    if (p == QLatin1Char('/') || p == QLatin1Char('-') || p == QLatin1Char('_') || p == QLatin1Char('.') || p.isSpace())
        return true;
    return p.isLower() && s[i].isUpper();
}

bool sameChar(QChar a, QChar b)
{
    return a == b || a.toCaseFolded() == b.toCaseFolded();
}

// fzf-like score of one query token against a candidate string, kNoMatch when it does not match.
// A contiguous (case-insensitive) substring always beats a scattered subsequence; within
// each kind, matches at word starts ("feature/|bar", "fix-|crash") and shorter names win.
int fuzzyToken(QStringView q, QStringView s, QVector<int>* hits)
{
    const int n = int(s.size()), m = int(q.size());
    if (m == 0)
        return 0;
    int best = kNoMatch, bestAt = -1;
    for (qsizetype from = 0;;) {
        const qsizetype at = s.indexOf(q, from, Qt::CaseInsensitive);
        if (at < 0)
            break;
        const int sc = 10000 + (wordStart(s, int(at)) ? 3000 : 0) - int(at) * 10;
        if (sc > best) {
            best = sc;
            bestAt = int(at);
        }
        from = at + 1;
    }
    if (bestAt >= 0) {
        if (hits) {
            for (int i = 0; i < m; ++i)
                hits->push_back(bestAt + i);
        }
        return std::max(1, best - (n - m));
    }
    // subsequence: the forward pass finds the earliest end, the backward pass from there the
    // latest start, which gives the most compact window
    int qi = 0, end = -1;
    for (int i = 0; i < n; ++i) {
        if (sameChar(s[i], q[qi]) && ++qi == m) {
            end = i;
            break;
        }
    }
    if (end < 0)
        return kNoMatch;
    int start = end;
    qi = m - 1;
    for (int i = end; i >= 0 && qi >= 0; --i) {
        if (sameChar(s[i], q[qi])) {
            start = i;
            --qi;
        }
    }
    int score = 0, prev = -2;
    qi = 0;
    for (int i = start; i <= end && qi < m; ++i) {
        if (!sameChar(s[i], q[qi]))
            continue;
        score += 100;
        if (prev == i - 1)
            score += 150;
        if (wordStart(s, i))
            score += 200;
        if (hits)
            hits->push_back(i);
        prev = i;
        ++qi;
    }
    // Keep any genuine match >= 0 so long paths / branch names never turn into a "no match" sentinel.
    return std::max(0, score - (end - start + 1 - m) * 10 - (n - m));
}

// Every space-separated token has to match; scores add up.

} // namespace

int fuzzyMatch(const QStringList& tokens, const QString& s, QVector<int>* hits)
{
    const qsizetype orig = hits ? hits->size() : 0;
    int total = 0;
    for (const QString& t : tokens) {
        const int sc = fuzzyToken(t, s, hits);
        if (sc == kNoMatch) {
            if (hits)
                hits->resize(orig);
            return -1;
        }
        total += sc;
    }
    return total;
}
