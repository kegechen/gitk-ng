#include "SplitDiff.h"

#include <algorithm>

bool canSplitDiff(const std::vector<DiffLine>& lines)
{
    return std::none_of(lines.begin(), lines.end(), [](const DiffLine& l) {
        return (l.kind == LkAdd || l.kind == LkDel || l.kind == LkCtx) && l.prefix > 1;
    });
}

namespace {

// Marks, in both cells of the row, what lies between the text they share at the start and at the
// end. Cells with nothing in common are not marked: the whole line is the change.
void markChange(DiffLine& row)
{
    const QString& a = row.text;
    const QString& b = row.text2;
    const int n = int(std::min(a.size(), b.size()));
    int p = 0;
    while (p < n && a.at(p) == b.at(p))
        ++p;
    int s = 0;
    while (s < n - p && a.at(int(a.size()) - 1 - s) == b.at(int(b.size()) - 1 - s))
        ++s;
    if (p + s == 0)
        return;
    // only indentation / trailing blanks in common: the lines are not alike, no fine marks
    if (QStringView(a).left(p).trimmed().isEmpty() && QStringView(a).right(s).trimmed().isEmpty())
        return;
    // keep surrogate pairs whole
    if (p > 0 && a.at(p - 1).isHighSurrogate())
        --p;
    if (s > 0 && a.at(int(a.size()) - s).isLowSurrogate())
        --s;
    const int la = int(a.size()) - p - s, lb = int(b.size()) - p - s;
    if (la > 0)
        row.marks.push_back({p, la});
    if (lb > 0)
        row.marks2.push_back({p, lb});
}

// The cell text of a diff line: without its +/- marker.
QString cellText(const DiffLine& l)
{
    return l.text.mid(l.prefix);
}

bool sameSection(const DiffLine& a, const DiffLine& b)
{
    return a.file == b.file;
}

// "\ No newline at end of file"
bool isNoEolMarker(const DiffLine& l)
{
    return l.kind == LkMeta && l.text.startsWith(QLatin1Char('\\'));
}

} // namespace

SplitDoc splitDiff(const std::vector<DiffLine>& src)
{
    SplitDoc out;
    const size_t n = src.size();
    out.lines.reserve(n);
    out.srcOf.reserve(n);
    out.rowOf.assign(n, 0);

    auto push = [&](DiffLine&& row, size_t first) {
        out.srcOf.push_back(int(first));
        out.lines.push_back(std::move(row));
    };

    size_t i = 0;
    while (i < n) {
        const DiffLine& L = src[i];
        if (L.kind == LkCtx) {
            DiffLine r;
            r.split = true;
            r.file = L.file;
            r.kind = r.kind2 = LkCtx;
            r.text = r.text2 = cellText(L);
            r.cols = r.cols2 = visualColumns(r.text);
            r.oldNo = L.oldNo;
            r.newNo = L.newNo;
            out.rowOf[i] = int(out.lines.size());
            push(std::move(r), i);
            ++i;
        } else if (L.kind == LkDel || L.kind == LkAdd) {
            // the removed lines, then the added ones: paired in order
            size_t d1 = i;
            while (d1 < n && src[d1].kind == LkDel && sameSection(src[d1], L))
                ++d1;
            // the note of an old file without final newline sits between the runs: the pairing goes on
            const bool marker = d1 > i && d1 + 1 < n && isNoEolMarker(src[d1]) && src[d1 + 1].kind == LkAdd && sameSection(src[d1 + 1], L);
            const size_t as = marker ? d1 + 1 : d1;
            size_t a1 = as;
            while (a1 < n && src[a1].kind == LkAdd && sameSection(src[a1], L))
                ++a1;
            const size_t nd = d1 - i, na = a1 - as;
            for (size_t k = 0; k < std::max(nd, na); ++k) {
                DiffLine r;
                r.split = true;
                r.file = L.file;
                r.kind = LkGap;
                r.kind2 = LkGap;
                if (k < nd) {
                    const DiffLine& d = src[i + k];
                    r.kind = LkDel;
                    r.text = cellText(d);
                    r.oldNo = d.oldNo;
                    out.rowOf[i + k] = int(out.lines.size());
                }
                if (k < na) {
                    const DiffLine& a = src[as + k];
                    r.kind2 = LkAdd;
                    r.text2 = cellText(a);
                    r.newNo = a.newNo;
                    out.rowOf[as + k] = int(out.lines.size());
                }
                r.cols = visualColumns(r.text);
                r.cols2 = visualColumns(r.text2);
                if (k < nd && k < na)
                    markChange(r);
                push(std::move(r), k < nd ? i + k : as + k);
            }
            if (marker) { // after the pairs; shown across both panes
                out.rowOf[d1] = int(out.lines.size());
                push(DiffLine(src[d1]), size_t(out.srcOf.back()));
            }
            i = a1;
        } else {
            out.rowOf[i] = int(out.lines.size());
            push(DiffLine(L), i);
            ++i;
        }
    }
    return out;
}
