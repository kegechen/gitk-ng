#include "HexDiff.h"

#include "Theme.h"

#include <QPaintEvent>
#include <QPainter>
#include <QScrollBar>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace HexDiff {

namespace {

// The bytes of row `r` of a string of `n` bytes.
inline qsizetype rowLen(qsizetype n, quint32 r)
{
    return std::clamp<qsizetype>(n - qsizetype(r) * kRowBytes, 0, kRowBytes);
}

} // namespace

Result compute(const QByteArray& oldData, const QByteArray& newData, int context)
{
    Result res;
    const qsizetype na = std::min(oldData.size(), kMaxCompare);
    const qsizetype nb = std::min(newData.size(), kMaxCompare);
    res.truncated = oldData.size() > kMaxCompare || newData.size() > kMaxCompare;
    const char* a = oldData.constData();
    const char* b = newData.constData();
    const quint32 rows = quint32((std::max(na, nb) + kRowBytes - 1) / kRowBytes);

    std::vector<quint32> changed;
    for (quint32 r = 0; r < rows; ++r) {
        const qsizetype la = rowLen(na, r), lb = rowLen(nb, r);
        if (la == lb && std::memcmp(a + qsizetype(r) * kRowBytes, b + qsizetype(r) * kRowBytes, size_t(la)) == 0)
            continue;
        changed.push_back(r);
        const qsizetype common = std::min(la, lb);
        for (qsizetype i = 0; i < common; ++i)
            if (a[qsizetype(r) * kRowBytes + i] != b[qsizetype(r) * kRowBytes + i])
                ++res.diffBytes;
        res.diffBytes += std::max(la, lb) - common;
    }
    res.diffRows = qint64(changed.size());

    // Between two changes (or a change and an end) the equal rows [pos, stop) are shown whole,
    // or as `context` rows on either side of a fold; folding a single row would save nothing.
    const quint32 ctx = quint32(std::max(0, context));
    quint32 pos = 0;
    for (size_t k = 0; k <= changed.size(); ++k) {
        const bool hasNext = k < changed.size();
        const quint32 stop = hasNext ? changed[k] : rows;
        const quint32 len = stop - pos;
        const quint32 head = k > 0 ? ctx : 0, tail = hasNext ? ctx : 0;
        if (len <= head + tail + 1) {
            for (quint32 r = pos; r < stop; ++r)
                res.lines.push_back({r, 1, Line::Same});
        } else {
            for (quint32 r = pos; r < pos + head; ++r)
                res.lines.push_back({r, 1, Line::Same});
            res.lines.push_back({pos + head, len - head - tail, Line::Fold});
            for (quint32 r = stop - tail; r < stop; ++r)
                res.lines.push_back({r, 1, Line::Same});
        }
        if (!hasNext)
            break;
        const quint32 r = changed[k];
        if (rowLen(na, r) > 0)
            res.lines.push_back({r, 1, Line::Old});
        if (rowLen(nb, r) > 0)
            res.lines.push_back({r, 1, Line::New});
        pos = r + 1;
    }
    return res;
}

} // namespace HexDiff

// ---------------------------------------------------------------- view

namespace {

constexpr int kHexChars = 16 * 3; // "00 01 ... 0f" with one more space in the middle (the last has none)
constexpr int kOffsetChars = 8;

QString hexText(const char* bytes, qsizetype n)
{
    static const char digits[] = "0123456789abcdef";
    QString s(kHexChars, QLatin1Char(' '));
    for (qsizetype i = 0; i < n; ++i) {
        const quint8 v = quint8(bytes[i]);
        const int at = int(i) * 3 + (i >= 8 ? 1 : 0);
        s[at] = QLatin1Char(digits[v >> 4]);
        s[at + 1] = QLatin1Char(digits[v & 15]);
    }
    return s;
}

QString asciiText(const char* bytes, qsizetype n)
{
    QString s;
    s.reserve(int(n));
    for (qsizetype i = 0; i < n; ++i) {
        const quint8 v = quint8(bytes[i]);
        s += v >= 0x20 && v < 0x7f ? QChar(v) : QLatin1Char('.');
    }
    return s;
}

} // namespace

HexDiffView::HexDiffView(QWidget* parent) : QAbstractScrollArea(parent)
{
    setFrameShape(QFrame::NoFrame);
    setFocusPolicy(Qt::StrongFocus);
    viewport()->setAutoFillBackground(false);
    viewport()->setAttribute(Qt::WA_OpaquePaintEvent);
    setBackgroundRole(QPalette::Base);
    setAutoFillBackground(true);
    refreshMetrics();
}

void HexDiffView::refreshMetrics()
{
    m_mono = Theme::monoFont();
    m_ui = Theme::uiFont();
    const QFontMetricsF fm(m_mono);
    // the advance within a drawn string (a single glyph's may be off by a fraction that adds up
    // over a row, and the marks of the changed bytes would drift off their digits)
    m_charW = fm.horizontalAdvance(QString(160, QLatin1Char('0'))) / 160.0;
    m_lineH = int(std::ceil(fm.height() * 1.38));
    m_offsetX = m_pad + int(std::ceil(2 * m_charW));
    m_hexX = m_offsetX + int(std::ceil((kOffsetChars + 2) * m_charW));
    m_asciiX = m_hexX + int(std::ceil((kHexChars + 2) * m_charW));
    m_contentW = m_asciiX + int(std::ceil(16 * m_charW)) + m_pad;
    updateScrollBars();
    viewport()->update();
}

void HexDiffView::setData(const QByteArray& oldData, const QByteArray& newData)
{
    m_old = oldData;
    m_new = newData;
    m_res = HexDiff::compute(m_old, m_new);
    updateScrollBars();
    verticalScrollBar()->setValue(0);
    horizontalScrollBar()->setValue(0);
    viewport()->update();
}

void HexDiffView::updateScrollBars()
{
    const int total = int(m_res.lines.size()) * m_lineH + 2 * m_pad;
    verticalScrollBar()->setRange(0, std::max(0, total - viewport()->height()));
    verticalScrollBar()->setPageStep(std::max(1, viewport()->height() - 2 * m_lineH));
    verticalScrollBar()->setSingleStep(m_lineH);
    horizontalScrollBar()->setRange(0, std::max(0, m_contentW - viewport()->width()));
    horizontalScrollBar()->setPageStep(std::max(1, viewport()->width()));
    horizontalScrollBar()->setSingleStep(int(m_charW * 4));
}

void HexDiffView::resizeEvent(QResizeEvent* e)
{
    QAbstractScrollArea::resizeEvent(e);
    updateScrollBars();
}

void HexDiffView::scrollContentsBy(int, int)
{
    viewport()->update();
}

void HexDiffView::changeEvent(QEvent* e)
{
    QAbstractScrollArea::changeEvent(e);
    if (e->type() == QEvent::FontChange || e->type() == QEvent::ApplicationFontChange)
        refreshMetrics();
    else if (e->type() == QEvent::PaletteChange || e->type() == QEvent::StyleChange)
        viewport()->update();
}

void HexDiffView::paintEvent(QPaintEvent* e)
{
    QPainter p(viewport());
    const Theme& t = Theme::current();
    p.fillRect(e->rect(), t.base);
    const int sy = verticalScrollBar()->value(), sx = horizontalScrollBar()->value();
    const int n = int(m_res.lines.size());
    const int first = std::max(0, (sy + e->rect().top() - m_pad) / m_lineH);
    const int last = std::min(n - 1, (sy + e->rect().bottom() - m_pad) / m_lineH);
    for (int i = first; i <= last; ++i)
        paintRow(p, m_res.lines[size_t(i)], m_pad + i * m_lineH - sy, sx);
}

void HexDiffView::paintRow(QPainter& p, const HexDiff::Line& l, int y, int sx)
{
    const Theme& t = Theme::current();
    const int w = viewport()->width();
    using Kind = HexDiff::Line::Kind;

    if (l.kind == Kind::Fold) {
        p.fillRect(QRect(0, y, w, m_lineH), t.hunkBg);
        const qsizetype from = qsizetype(l.row) * HexDiff::kRowBytes;
        // the last row may be short
        const qsizetype size = std::max(std::min(m_old.size(), HexDiff::kMaxCompare), std::min(m_new.size(), HexDiff::kMaxCompare));
        const qsizetype to = std::min((qsizetype(l.row) + l.count) * HexDiff::kRowBytes, size);
        p.setFont(m_ui);
        p.setPen(t.hunkFg);
        p.drawText(QRect(m_pad, y, std::max(0, w - 2 * m_pad), m_lineH), Qt::AlignVCenter | Qt::AlignLeft,
                   QStringLiteral("… 此处 %L1 行（%L2 字节，偏移 %3 – %4）两侧相同")
                       .arg(l.count)
                       .arg(qint64(to - from))
                       .arg(QString::number(from, 16).rightJustified(kOffsetChars, QLatin1Char('0')),
                            QString::number(to - 1, 16).rightJustified(kOffsetChars, QLatin1Char('0'))));
        return;
    }

    const qsizetype off = qsizetype(l.row) * HexDiff::kRowBytes;
    const qsizetype la = std::clamp<qsizetype>(std::min(m_old.size(), HexDiff::kMaxCompare) - off, 0, HexDiff::kRowBytes);
    const qsizetype lb = std::clamp<qsizetype>(std::min(m_new.size(), HexDiff::kMaxCompare) - off, 0, HexDiff::kRowBytes);
    const char* a = la > 0 ? m_old.constData() + off : nullptr;
    const char* b = lb > 0 ? m_new.constData() + off : nullptr;
    const bool isOld = l.kind == Kind::Old, isNew = l.kind == Kind::New;
    const char* mine = isNew ? b : a;
    const char* other = isNew ? a : b;
    const qsizetype nMine = isNew ? lb : la, nOther = isNew ? la : lb;

    if (isOld || isNew) {
        const QColor fg = isOld ? t.delFg : t.addFg;
        p.fillRect(QRect(0, y, w, m_lineH), isOld ? t.delBg : t.addBg);
        p.fillRect(QRect(-sx, y, m_hexX - int(m_charW), m_lineH), isOld ? t.delGutter : t.addGutter);
        QColor strong = fg;
        strong.setAlpha(t.dark ? 90 : 70);
        const qreal hexX = m_hexX - sx, asciiX = m_asciiX - sx;
        for (qsizetype i = 0; i < nMine; ++i) {
            if (i < nOther && mine[i] == other[i])
                continue;
            const int col = int(i) * 3 + (i >= 8 ? 1 : 0);
            p.fillRect(QRectF(hexX + col * m_charW - 1, y + 1, 2 * m_charW + 2, m_lineH - 2), strong);
            p.fillRect(QRectF(asciiX + i * m_charW, y + 1, m_charW, m_lineH - 2), strong);
        }
    }

    p.setFont(m_mono);
    const QFontMetricsF fm(m_mono);
    const qreal base = y + (m_lineH - fm.height()) / 2.0 + fm.ascent();
    if (isOld || isNew) {
        p.setPen(isOld ? t.delFg : t.addFg);
        p.drawText(QPointF(m_pad - sx, base), isOld ? QStringLiteral("-") : QStringLiteral("+"));
    }
    p.setPen(t.gutterFg);
    p.drawText(QPointF(m_offsetX - sx, base),
               QString::number(qsizetype(l.row) * HexDiff::kRowBytes, 16).rightJustified(kOffsetChars, QLatin1Char('0')));
    // a Same row is equal on both sides: drawn from the old one (as `mine`)
    p.setPen(t.text);
    p.drawText(QPointF(m_hexX - sx, base), hexText(mine, nMine));
    p.setPen(t.dim);
    p.drawText(QPointF(m_asciiX - sx, base), asciiText(mine, nMine));
}
