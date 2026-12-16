#include "DiffView.h"

#include "SplitDiff.h"
#include "Theme.h"

#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QPainter>
#include <QScrollBar>
#include <QTextLayout>
#include <QTextOption>
#include <algorithm>
#include <cmath>
#include <limits>

DiffView::DiffView(QWidget* parent) : QAbstractScrollArea(parent)
{
    setFrameShape(QFrame::NoFrame);
    setFocusPolicy(Qt::StrongFocus);
    viewport()->setMouseTracking(true);
    viewport()->setCursor(Qt::IBeamCursor);
    viewport()->setAutoFillBackground(false);
    viewport()->setAttribute(Qt::WA_OpaquePaintEvent);
    // the area outside the viewport: under the (transparent) scroll bars
    setBackgroundRole(QPalette::Base);
    setAutoFillBackground(true);
    m_autoScroll.setInterval(30);
    connect(&m_autoScroll, &QTimer::timeout, this, &DiffView::autoScrollStep);
    refreshMetrics();
}

void DiffView::refreshMetrics()
{
    m_ui = Theme::uiFont();
    m_mono = Theme::monoFont();
    m_monoAlt = Theme::monoAltFont();
    m_monoRaw = QRawFont::fromFont(m_mono);
    m_subject = m_ui;
    m_subject.setPointSizeF(m_ui.pointSizeF() * 1.3);
    m_subject.setWeight(QFont::Bold);
    m_bold = m_ui;
    m_bold.setWeight(QFont::Bold);
    m_badge = m_ui;
    m_badge.setPointSizeF(m_ui.pointSizeF() * 0.82);
    m_badge.setWeight(QFont::Bold);

    m_fmMono = QFontMetricsF(m_mono);
    m_fmMonoAlt = QFontMetricsF(m_monoAlt);
    m_fmUi = QFontMetricsF(m_ui);
    m_fmSubject = QFontMetricsF(m_subject);
    m_fmBold = QFontMetricsF(m_bold);
    m_charW = m_fmMono.horizontalAdvance(QString(160, QLatin1Char('0'))) / 160.0;
    m_monoH = int(std::ceil(m_fmMono.height() * 1.38));
    m_uiH = int(std::ceil(m_fmUi.height() * 1.55));
    m_subjectLineH = int(std::ceil(m_fmSubject.height() * 1.5));
    m_subjectH = m_subjectLineH + 10;
    m_fileGap = 12;
    m_fileH = m_fileGap + int(std::ceil(m_fmUi.height())) + 16;
    m_blankH = int(m_fmUi.height() * 0.6);
    m_sepH = int(m_fmUi.height() * 1.0);
    m_noticeH = m_uiH + 10;
    relayout();
    viewport()->update();
}

const QFont& DiffView::fontFor(quint8 kind) const
{
    switch (kind) {
    case LkSubject: return m_subject;
    case LkFileHeader: return m_bold;
    case LkField:
    case LkBody:
    case LkInfo:
    case LkNotice:
    case LkBlank:
    case LkSeparator: return m_ui;
    default: return m_mono;
    }
}

int DiffView::kindHeight(quint8 kind) const
{
    switch (kind) {
    case LkSubject: return m_subjectH;
    case LkField:
    case LkBody:
    case LkInfo: return m_uiH;
    case LkNotice: return m_noticeH;
    case LkBlank: return m_blankH;
    case LkSeparator: return m_sepH;
    case LkFileHeader: return m_fileH;
    default: return m_monoH;
    }
}

int DiffView::lineHeight(int i) const
{
    const DiffLine& L = m_lines[size_t(i)];
    if (auto it = m_wraps.constFind(i); it != m_wraps.constEnd() && it->size() > 1)
        return wrapRowH(L.kind) * int(it->size()) + wrapTopPad(L.kind) * 2;
    return kindHeight(L.kind);
}

int DiffView::paneW() const
{
    return std::max(0, (viewport()->width() - 1) / 2);
}

bool DiffView::scrollsH(int i) const
{
    const DiffLine& L = m_lines[size_t(i)];
    if (L.kind == LkFileHeader || isWrapped(L.kind))
        return false;
    // side by side, hunk headers and notes run across both panes and stay put
    return !m_split || L.split || L.kind < LkMeta;
}

qreal DiffView::originX(int i, int side) const
{
    const DiffLine& L = m_lines[size_t(i)];
    if (L.split)
        return (side ? paneW() + 1 : 0) + m_numW + 10;
    switch (L.kind) {
    case LkField: return m_pad + m_labelW;
    case LkFileHeader: return m_pad + 28;
    case LkNotice: return m_pad + 10;
    case LkSubject:
    case LkBody:
    case LkInfo:
    case LkBlank:
    case LkSeparator: return m_pad;
    default: return m_split ? m_pad : m_gutterW + 10;
    }
}

namespace {

// Calls fn(run, alt) for maximal runs the mono face can (alt=false) or cannot (alt=true) render.
template <typename F>
void forMonoRuns(const QRawFont& raw, QStringView s, F&& fn)
{
    qsizetype start = 0;
    bool runAlt = false;
    for (qsizetype i = 0; i < s.size();) {
        char32_t u = s[i].unicode();
        qsizetype n = 1;
        if (QChar::isHighSurrogate(u) && i + 1 < s.size() && s[i + 1].isLowSurrogate()) {
            u = QChar::surrogateToUcs4(char16_t(u), s[i + 1].unicode());
            n = 2;
        }
        const bool alt = u >= 0x80 && !raw.supportsCharacter(u);
        if (alt != runAlt && i > start) {
            fn(s.mid(start, i - start), runAlt);
            start = i;
        }
        runAlt = alt;
        i += n;
    }
    if (start < s.size())
        fn(s.mid(start), runAlt);
}

int colInUiText(const QString& text, const QFont& font, qreal x, bool round)
{
    const int len = int(text.size());
    if (x <= 0)
        return 0;
    const QFontMetricsF fm(font);
    qreal acc = 0;
    for (int k = 0; k < len;) {
        const int n = text.at(k).isHighSurrogate() && k + 1 < len && text.at(k + 1).isLowSurrogate() ? 2 : 1;
        const qreal cw = fm.horizontalAdvance(text.mid(k, n));
        if (round ? (acc + cw / 2 > x) : (acc + cw > x))
            return k;
        acc += cw;
        k += n;
    }
    return len;
}

} // namespace

bool DiffView::allAscii(QStringView s)
{
    for (QChar c : s) {
        const char16_t u = c.unicode();
        if (u < 0x20 || u > 0x7E)
            return false;
    }
    return true;
}

bool DiffView::plainMono(QStringView s) const
{
    for (QChar c : s) {
        const char16_t u = c.unicode();
        if (u >= 0x80 && (QChar::isSurrogate(u) || !m_monoRaw.supportsCharacter(char32_t(u))))
            return false;
    }
    return true;
}

qreal DiffView::monoAdvance(QStringView s) const
{
    if (allAscii(s))
        return s.size() * m_charW;
    if (plainMono(s))
        return m_fmMono.horizontalAdvance(s.toString());
    qreal w = 0;
    forMonoRuns(m_monoRaw, s, [&](QStringView run, bool alt) { w += (alt ? m_fmMonoAlt : m_fmMono).horizontalAdvance(run.toString()); });
    return w;
}

void DiffView::drawMono(QPainter& p, const QPointF& pt, const QString& s) const
{
    if (plainMono(s)) {
        p.drawText(pt, s);
        return;
    }
    const QFont mono = p.font(); // may carry an underline
    QFont alt = m_monoAlt;
    alt.setUnderline(mono.underline());
    qreal x = pt.x();
    forMonoRuns(m_monoRaw, s, [&](QStringView run, bool isAlt) {
        const QString r = run.toString();
        p.setFont(isAlt ? alt : mono);
        p.drawText(QPointF(x, pt.y()), r);
        x += (isAlt ? m_fmMonoAlt : m_fmMono).horizontalAdvance(r);
    });
    p.setFont(mono);
}

qreal DiffView::colX(int i, int col, int side) const
{
    const DiffLine& L = m_lines[size_t(i)];
    const QString& text = textOf(L, side);
    col = std::clamp(col, 0, int(text.size()));
    if (isMono(L.kind)) {
        if (allAscii(text))
            return col * m_charW;
        return monoAdvance(QStringView(text).left(col));
    }
    const QFontMetricsF& fm = L.kind == LkSubject ? m_fmSubject : (L.kind == LkFileHeader ? m_fmBold : m_fmUi);
    return fm.horizontalAdvance(text.left(col));
}

int DiffView::colAt(int i, qreal x, bool round, int side) const
{
    const DiffLine& L = m_lines[size_t(i)];
    const QString& text = textOf(L, side);
    const int len = int(text.size());
    if (x <= 0)
        return 0;
    const bool mono = isMono(L.kind);
    if (mono && allAscii(text)) {
        const int c = round ? int(std::lround(x / m_charW)) : int(std::floor(x / m_charW));
        return std::clamp(c, 0, len);
    }
    const QFontMetricsF fm = mono ? m_fmMono : QFontMetricsF(fontFor(L.kind));
    qreal acc = 0;
    for (int k = 0; k < len;) {
        // measure whole code points: a lone surrogate has no glyph anywhere
        const int n = text.at(k).isHighSurrogate() && k + 1 < len && text.at(k + 1).isLowSurrogate() ? 2 : 1;
        const QString cp = text.mid(k, n);
        const char32_t u = n == 2 ? QChar::surrogateToUcs4(text.at(k), text.at(k + 1)) : text.at(k).unicode();
        const bool alt = mono && u >= 0x80 && !m_monoRaw.supportsCharacter(u);
        const qreal cw = (alt ? m_fmMonoAlt : fm).horizontalAdvance(cp);
        if (round ? (acc + cw / 2 > x) : (acc + cw > x))
            return k;
        acc += cw;
        k += n;
    }
    return len;
}

void DiffView::clearInteractionState()
{
    m_autoScroll.stop();
    m_selecting = false;
    m_anchor = m_caret = Pos();
    m_hoverLink = m_hoverLine = -1;
    m_pressLink = -1;
    viewport()->setCursor(Qt::IBeamCursor);
}

int DiffView::stickyFileAt(int vpY) const
{
    const int barH = m_fileH - m_fileGap;
    if (vpY < 0 || vpY >= barH || m_lines.empty())
        return -1;
    const int sy = verticalScrollBar()->value();
    const int top = lineAtY(sy + barH);
    const int f = top >= 0 ? m_lines[size_t(top)].file : -1;
    if (f < 0)
        return -1;
    const int hl = m_files[size_t(f)].line;
    if (hl < 0 || m_tops[size_t(hl)] + m_fileGap >= sy)
        return -1;
    int y = 0;
    for (int nf = f + 1; nf < int(m_files.size()); ++nf) {
        const int nl = m_files[size_t(nf)].line;
        if (nl < 0)
            continue;
        const int ny = m_tops[size_t(nl)] + m_fileGap - sy;
        if (ny < barH)
            y = ny - barH;
        break;
    }
    return (vpY >= y && vpY < y + barH) ? f : -1;
}

void DiffView::relayout()
{
    const size_t n = m_lines.size();
    m_tops.resize(n + 1);
    m_wraps.clear();
    m_wrappableLines.clear();
    m_wrapW = std::max(80, viewport()->width() - m_pad * 2);
    m_hasWrappable = false;
    int y = 6;
    int maxNo = 0;
    bool hasDiff = false;
    qreal labelW = 0;
    for (size_t i = 0; i < n; ++i) {
        const DiffLine& L = m_lines[i];
        if (isWrapped(L.kind)) {
            m_hasWrappable = true;
            m_wrappableLines.push_back(int(i));
            if (!L.text.isEmpty()) {
                const QFont& f = fontFor(L.kind);
                const QFontMetricsF& fm = L.kind == LkSubject ? m_fmSubject : m_fmUi;
                if (fm.horizontalAdvance(L.text) > m_wrapW) {
                    QTextLayout layout(L.text, f);
                    QTextOption opt;
                    opt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
                    layout.setTextOption(opt);
                    layout.beginLayout();
                    QVector<WrapSegment> segs;
                    while (true) {
                        QTextLine line = layout.createLine();
                        if (!line.isValid())
                            break;
                        line.setLineWidth(m_wrapW);
                        segs.push_back({line.textStart(), line.textLength()});
                    }
                    layout.endLayout();
                    if (segs.size() > 1)
                        m_wraps.insert(int(i), std::move(segs));
                }
            }
        }
        m_tops[i] = y;
        y += lineHeight(int(i));
        if (L.kind >= LkMeta) {
            hasDiff = true;
            maxNo = std::max({maxNo, L.oldNo, L.newNo});
        } else if (L.kind == LkField && !L.label.isEmpty()) {
            labelW = std::max(labelW, m_fmUi.horizontalAdvance(L.label));
        }
    }
    m_tops[n] = y + 24;
    m_labelW = int(std::max<qreal>(56, labelW + 20));
    if (hasDiff) {
        int digits = 3;
        for (int v = maxNo; v >= 1000; v /= 10)
            ++digits;
        m_numW = int(std::ceil(digits * m_charW)) + 14;
        m_gutterW = m_numW * 2;
    } else {
        m_numW = m_gutterW = 0;
    }
    // content width for the horizontal scrollbar
    qreal w = 0, cw = 0;
    for (size_t i = 0; i < n; ++i) {
        const DiffLine& L = m_lines[i];
        if (L.kind == LkFileHeader || L.kind == LkBlank || L.kind == LkSeparator)
            continue;
        if (L.split) { // the panes scroll together: the widest cell of either
            cw = std::max(cw, std::max(L.cols, L.cols2) * m_charW);
            continue;
        }
        if (!scrollsH(int(i)))
            continue;
        const qreal tw = isMono(L.kind) ? L.cols * m_charW : QFontMetricsF(fontFor(L.kind)).horizontalAdvance(L.text);
        w = std::max(w, originX(int(i)) + tw);
    }
    m_contentW = int(std::ceil(w)) + m_pad * 2;
    m_cellW = int(std::ceil(cw));
    updateScrollBars();
}

void DiffView::rewrap()
{
    m_wrapW = std::max(80, viewport()->width() - m_pad * 2);
    if (m_wrappableLines.empty()) {
        updateScrollBars();
        return;
    }
    bool changed = false;
    for (int idx : m_wrappableLines) {
        const DiffLine& L = m_lines[size_t(idx)];
        const int oldH = lineHeight(idx);
        m_wraps.remove(idx);
        const QFont& f = fontFor(L.kind);
        const QFontMetricsF& fm = L.kind == LkSubject ? m_fmSubject : m_fmUi;
        if (fm.horizontalAdvance(L.text) > m_wrapW) {
            QTextLayout layout(L.text, f);
            QTextOption opt;
            opt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
            layout.setTextOption(opt);
            layout.beginLayout();
            QVector<WrapSegment> segs;
            while (true) {
                QTextLine line = layout.createLine();
                if (!line.isValid())
                    break;
                line.setLineWidth(m_wrapW);
                segs.push_back({line.textStart(), line.textLength()});
            }
            layout.endLayout();
            if (segs.size() > 1)
                m_wraps.insert(idx, std::move(segs));
        }
        if (lineHeight(idx) != oldH)
            changed = true;
    }
    if (changed) {
        const size_t n = m_lines.size();
        int y = 6;
        for (size_t i = 0; i < n; ++i) {
            m_tops[i] = y;
            y += lineHeight(int(i));
        }
        m_tops[n] = y + 24;
    }
    updateScrollBars();
}

void DiffView::updateScrollBars()
{
    const int vh = viewport()->height();
    const int vw = viewport()->width();
    const int total = m_tops.empty() ? 0 : m_tops.back();
    verticalScrollBar()->setRange(0, std::max(0, total - vh));
    verticalScrollBar()->setPageStep(std::max(1, vh - m_monoH * 2));
    verticalScrollBar()->setSingleStep(m_monoH);
    int hmax = std::max(0, m_contentW - vw);
    int hpage = vw;
    if (m_split) {
        hpage = paneW() - m_numW;
        hmax = std::max(hmax, m_numW + 10 + m_cellW + m_pad - paneW());
    }
    horizontalScrollBar()->setRange(0, hmax);
    horizontalScrollBar()->setPageStep(std::max(1, hpage));
    horizontalScrollBar()->setSingleStep(int(m_charW * 4));
}

int DiffView::lineAtY(int docY) const
{
    if (m_lines.empty())
        return -1;
    auto it = std::upper_bound(m_tops.begin(), m_tops.end() - 1, docY);
    int i = int(it - m_tops.begin()) - 1;
    return std::clamp(i, 0, int(m_lines.size()) - 1);
}

void DiffView::setContent(std::vector<DiffLine> lines, std::vector<FileEntry> files, QStringList links)
{
    const bool can = canSplitDiff(lines);
    m_split = m_wantSplit && can;
    m_selSide = 0;
    m_files = std::move(files);
    if (m_split) {
        m_src = std::move(lines);
        SplitDoc d = splitDiff(m_src);
        m_lines = std::move(d.lines);
        m_rowSrc = std::move(d.srcOf);
        for (FileEntry& f : m_files)
            if (f.line >= 0 && size_t(f.line) < d.rowOf.size())
                f.line = d.rowOf[size_t(f.line)];
    } else {
        m_lines = std::move(lines);
        m_src.clear();
        m_rowSrc.clear();
    }
    m_links = std::move(links);
    m_message.clear();
    clearInteractionState();
    m_curFile = -1;
    relayout();
    verticalScrollBar()->setValue(0);
    horizontalScrollBar()->setValue(0);
    findHits();
    viewport()->update();
    updateCurrentFile();
    emit hitsChanged();
    if (can != m_canSplit) {
        m_canSplit = can;
        emit sideBySideAvailable(can);
    }
}

void DiffView::setSideBySide(bool on)
{
    if (m_wantSplit == on)
        return;
    m_wantSplit = on;
    if ((on && m_canSplit) != m_split)
        setSplit(on && m_canSplit);
}

void DiffView::setSplit(bool on)
{
    // the line at the top of the view stays there, and the current search hit tracks its source line
    int anchor = -1, off = 0;
    if (!m_lines.empty()) {
        const int top = lineAtY(verticalScrollBar()->value());
        anchor = m_split ? m_rowSrc[size_t(top)] : top;
        off = verticalScrollBar()->value() - m_tops[size_t(top)];
    }
    int curSrcLine = -1, curHitCol = 0;
    const int prevHit = m_curHit;
    if (prevHit >= 0 && prevHit < int(m_hits.size())) {
        const Hit& h = m_hits[size_t(prevHit)];
        curSrcLine = m_split && size_t(h.line) < m_rowSrc.size() ? m_rowSrc[size_t(h.line)] : h.line;
        curHitCol = h.col;
    }
    if (on) {
        m_src = std::move(m_lines);
        SplitDoc d = splitDiff(m_src);
        m_lines = std::move(d.lines);
        m_rowSrc = std::move(d.srcOf);
        for (FileEntry& f : m_files)
            if (f.line >= 0 && size_t(f.line) < d.rowOf.size())
                f.line = d.rowOf[size_t(f.line)];
    } else {
        for (FileEntry& f : m_files)
            if (f.line >= 0 && size_t(f.line) < m_rowSrc.size())
                f.line = m_rowSrc[size_t(f.line)];
        m_lines = std::move(m_src);
        m_src.clear();
        m_rowSrc.clear();
    }
    m_split = on;
    m_selSide = 0;
    clearInteractionState();
    relayout();
    int row = std::max(0, anchor);
    if (on && anchor >= 0)
        row = std::max(0, int(std::upper_bound(m_rowSrc.begin(), m_rowSrc.end(), anchor) - m_rowSrc.begin()) - 1);
    if (!m_lines.empty()) {
        row = std::min(row, int(m_lines.size()) - 1);
        verticalScrollBar()->setValue(m_tops[size_t(row)] + std::min(off, lineHeight(row) - 1));
    }
    findHits();
    if (prevHit >= 0 && !m_hits.empty()) {
        int best = std::min(prevHit, hitCount() - 1);
        if (curSrcLine >= 0) {
            std::pair<int, int> bestDist{std::numeric_limits<int>::max(), std::numeric_limits<int>::max()};
            for (int k = 0; k < int(m_hits.size()); ++k) {
                const Hit& h = m_hits[size_t(k)];
                const int sl = m_split && size_t(h.line) < m_rowSrc.size() ? m_rowSrc[size_t(h.line)] : h.line;
                const std::pair<int, int> dist{std::abs(sl - curSrcLine), std::abs(h.col - curHitCol)};
                if (dist < bestDist) {
                    bestDist = dist;
                    best = k;
                }
            }
        }
        m_curHit = best;
    }
    viewport()->update();
    updateCurrentFile();
    emit hitsChanged();
}

void DiffView::setMessage(const QString& msg)
{
    m_lines.clear();
    m_src.clear();
    m_rowSrc.clear();
    m_files.clear();
    m_links.clear();
    m_split = false;
    m_selSide = 0;
    m_message = msg;
    clearInteractionState();
    m_curFile = -1;
    m_hits.clear();
    m_curHit = -1;
    relayout();
    verticalScrollBar()->setValue(0);
    horizontalScrollBar()->setValue(0);
    viewport()->update();
    emit currentFileChanged(-1);
    emit hitsChanged();
}

void DiffView::updateLine(int index, const QString& text, const QVector<DiffSpan>& spans)
{
    int targetRow = index;
    if (m_split) {
        if (index < 0 || index >= int(m_src.size()))
            return;
        DiffLine& S = m_src[size_t(index)];
        S.text = text;
        S.spans = spans;
        S.cols = visualColumns(text);
        auto it = std::lower_bound(m_rowSrc.begin(), m_rowSrc.end(), index);
        if (it != m_rowSrc.end() && *it == index) {
            targetRow = int(it - m_rowSrc.begin());
            if (m_lines[size_t(targetRow)].split) {
                setSplit(false);
                setSplit(true);
                return;
            }
        } else {
            setSplit(false);
            setSplit(true);
            return;
        }
    }
    if (targetRow < 0 || targetRow >= int(m_lines.size()))
        return;
    DiffLine& L = m_lines[size_t(targetRow)];
    L.text = text;
    L.spans = spans;
    L.cols = visualColumns(text);
    // Clamp selection if the edited line shrank underneath it
    if (m_anchor.line == targetRow)
        m_anchor.col = std::min(m_anchor.col, int(text.size()));
    if (m_caret.line == targetRow)
        m_caret.col = std::min(m_caret.col, int(text.size()));
    if (isWrapped(L.kind)) {
        rewrap();
    } else {
        const qreal tw = isMono(L.kind) ? monoAdvance(text) : QFontMetricsF(fontFor(L.kind)).horizontalAdvance(text);
        m_contentW = std::max(m_contentW, int(std::ceil(originX(targetRow) + tw)) + m_pad * 2);
        updateScrollBars();
    }
    if (!m_hlTerms.isEmpty()) {
        const int cur = m_curHit;
        findHits();
        m_curHit = std::min(cur, hitCount() - 1);
        emit hitsChanged();
    }
    viewport()->update();
}

void DiffView::scrollToFile(int file)
{
    if (file < 0 || file >= int(m_files.size()))
        return;
    const int line = m_files[size_t(file)].line;
    if (line < 0)
        return;
    verticalScrollBar()->setValue(m_tops[size_t(line)] + m_fileGap);
    m_curFile = file;
}

void DiffView::updateCurrentFile()
{
    int f = -1;
    if (!m_lines.empty()) {
        const int i = lineAtY(verticalScrollBar()->value() + m_fileH);
        f = m_lines[size_t(i)].file;
    }
    if (f != m_curFile) {
        m_curFile = f;
        emit currentFileChanged(f);
    }
}

// ---------------------------------------------------------------- search highlighting

bool DiffView::setHighlight(const QStringList& terms, Qt::CaseSensitivity cs, quint32 kinds)
{
    if (terms == m_hlTerms && cs == m_hlCase && kinds == m_hlKinds)
        return false;
    m_hlTerms = terms;
    m_hlCase = cs;
    m_hlKinds = kinds;
    findHits();
    viewport()->update();
    emit hitsChanged();
    return true;
}

void DiffView::findHits()
{
    m_hits.clear();
    m_curHit = -1;
    if (m_hlTerms.isEmpty() || !m_hlKinds)
        return;
    for (size_t i = 0; i < m_lines.size(); ++i) {
        const DiffLine& L = m_lines[i];
        if (L.split) {
            for (int side = 0; side < 2; ++side) {
                const quint8 kind = side ? L.kind2 : L.kind;
                const QString& text = textOf(L, side);
                // a context row reads the same on both sides: found once
                if (!(m_hlKinds & (1u << kind)) || text.isEmpty() || (side && kind == LkCtx))
                    continue;
                for (const TextRange& r : findTerms(text, m_hlTerms, m_hlCase))
                    m_hits.push_back({int(i), r.start, r.len, side});
            }
            continue;
        }
        if (!(m_hlKinds & (1u << L.kind)) || L.text.isEmpty())
            continue;
        // not the +/- markers of a diff line
        const int from = L.kind >= LkMeta ? L.prefix : 0;
        for (const TextRange& r : findTerms(L.text, m_hlTerms, m_hlCase, from))
            m_hits.push_back({int(i), r.start, r.len});
    }
}

std::pair<int, int> DiffView::hitsOn(int i) const
{
    auto lo = std::lower_bound(m_hits.begin(), m_hits.end(), i, [](const Hit& h, int line) { return h.line < line; });
    auto hi = lo;
    while (hi != m_hits.end() && hi->line == i)
        ++hi;
    return {int(lo - m_hits.begin()), int(hi - m_hits.begin())};
}

void DiffView::setCurrentHit(int index, bool reveal)
{
    if (index < 0 || index >= hitCount())
        index = -1;
    m_curHit = index;
    if (reveal && index >= 0)
        revealHit(m_hits[size_t(index)]);
    viewport()->update();
    emit hitsChanged();
}

bool DiffView::stepHit(bool forward)
{
    const int n = hitCount();
    if (n == 0)
        return false;
    const int next = m_curHit < 0 ? (forward ? 0 : n - 1) : m_curHit + (forward ? 1 : -1);
    if (next < 0 || next >= n)
        return false;
    setCurrentHit(next, true);
    return true;
}

// Scrolls only when the occurrence is not fully visible; then it lands a third of the way down
// (and, on a long line, a third of the way across) so the lines around it show too.
void DiffView::revealHit(const Hit& h)
{
    const DiffLine& L = m_lines[size_t(h.line)];
    QScrollBar* v = verticalScrollBar();
    const int vh = viewport()->height(), sy = v->value();
    int top = m_tops[size_t(h.line)], bottom = m_tops[size_t(h.line) + 1];
    if (auto it = m_wraps.constFind(h.line); it != m_wraps.constEnd()) {
        const int padTop = wrapTopPad(L.kind), rowH = wrapRowH(L.kind);
        for (int r = 0; r < it->size(); ++r) {
            const WrapSegment& seg = it->at(r);
            if (h.col < seg.start + seg.len || r == it->size() - 1) {
                top += padTop + r * rowH;
                bottom = top + rowH;
                break;
            }
        }
    }
    if (L.kind == LkFileHeader) {
        if (top + m_fileGap < sy || bottom > sy + vh)
            v->setValue(top + m_fileGap);
        return;
    }
    // inside a file section the sticky file bar covers the top of the viewport
    const int cover = L.kind >= LkMeta ? m_fileH - m_fileGap : 0;
    if (top < sy + cover || bottom > sy + vh)
        v->setValue(top - std::max(cover + m_monoH, vh / 3));
    if (!scrollsH(h.line))
        return;
    QScrollBar* hs = horizontalScrollBar();
    // the part of the viewport the text shows in: the gutter does not scroll
    int left = gutterOf(L), right = viewport()->width();
    if (L.split) {
        left = (h.side ? paneW() + 1 : 0) + m_numW;
        right = h.side ? viewport()->width() : paneW();
    }
    const qreal ox = originX(h.line, h.side);
    const qreal x0 = ox + colX(h.line, h.col, h.side), x1 = ox + colX(h.line, h.col + h.len, h.side);
    const int sx = hs->value();
    if (x0 - sx < left || x1 - sx > right - m_pad)
        hs->setValue(x1 + m_pad <= right ? 0 : int(x0 - left - (right - left) / 3));
}

void DiffView::resizeEvent(QResizeEvent* e)
{
    QAbstractScrollArea::resizeEvent(e);
    const int newWrapW = std::max(80, viewport()->width() - m_pad * 2);
    if (m_hasWrappable && newWrapW != m_wrapW) {
        rewrap();
        viewport()->update();
    } else {
        updateScrollBars();
    }
}

void DiffView::scrollContentsBy(int, int)
{
    viewport()->update();
    updateCurrentFile();
}

void DiffView::changeEvent(QEvent* e)
{
    QAbstractScrollArea::changeEvent(e);
    if (e->type() == QEvent::FontChange || e->type() == QEvent::ApplicationFontChange)
        refreshMetrics();
    else if (e->type() == QEvent::PaletteChange || e->type() == QEvent::StyleChange)
        viewport()->update();
}

// ---------------------------------------------------------------- painting

void DiffView::paintFileBar(QPainter& p, int file, int y, int h)
{
    const Theme& t = Theme::current();
    if (file < 0 || file >= int(m_files.size()))
        return;
    const FileEntry& f = m_files[size_t(file)];
    const int w = viewport()->width();
    p.fillRect(QRect(0, y, w, h), t.fileBg);
    p.setPen(t.border);
    p.drawLine(0, y, w, y);
    p.drawLine(0, y + h - 1, w, y + h - 1);

    p.setRenderHint(QPainter::Antialiasing, true);
    const QColor sc = t.statusColor(f.status);
    const qreal bs = 18;
    const QRectF badge(m_pad, y + (h - bs) / 2.0, bs, bs);
    p.setPen(Qt::NoPen);
    p.setBrush(mix(t.fileBg, sc, t.dark ? 0.28 : 0.18));
    p.drawRoundedRect(badge, 4, 4);
    p.setFont(m_badge);
    p.setPen(sc);
    p.drawText(badge, Qt::AlignCenter, QString(f.status));

    // counts on the right
    const QFontMetricsF fm(m_ui);
    qreal right = w - m_pad;
    p.setFont(m_ui);
    if (f.binary) {
        const QString b = QStringLiteral("二进制");
        const qreal bw = fm.horizontalAdvance(b);
        p.setPen(t.dim);
        p.drawText(QRectF(right - bw, y, bw, h), Qt::AlignVCenter | Qt::AlignRight, b);
        right -= bw + 10;
    } else {
        const QString del = QStringLiteral("−%1").arg(f.dels);
        const QString add = QStringLiteral("+%1").arg(f.adds);
        const qreal dw = fm.horizontalAdvance(del), aw = fm.horizontalAdvance(add);
        p.setPen(t.delFg);
        p.drawText(QRectF(right - dw, y, dw, h), Qt::AlignVCenter | Qt::AlignRight, del);
        right -= dw + 8;
        p.setPen(t.addFg);
        p.drawText(QRectF(right - aw, y, aw, h), Qt::AlignVCenter | Qt::AlignRight, add);
        right -= aw + 14;
    }

    QString text;
    if (f.line >= 0 && f.line < int(m_lines.size()))
        text = m_lines[size_t(f.line)].text;
    else
        text = f.path;
    const qreal x = m_pad + 28;
    const qreal avail = right - x;
    if (avail > 10) {
        const QFontMetricsF fb(m_bold);
        const QString shown = fb.elidedText(text, Qt::ElideMiddle, avail);
        p.setFont(m_bold);
        p.setPen(t.text);
        p.drawText(QRectF(x, y, avail, h), Qt::AlignVCenter | Qt::AlignLeft, shown);
        // search hits (path search); of an elided path, the parts still shown
        const auto [h0, h1] = f.line >= 0 ? hitsOn(f.line) : std::pair<int, int>(0, 0);
        if (h0 < h1) {
            const bool elided = shown != text;
            QVector<TextRange> ranges;
            if (!elided) {
                for (int k = h0; k < h1; ++k)
                    ranges.push_back({m_hits[size_t(k)].col, m_hits[size_t(k)].len});
            } else {
                ranges = findTerms(shown, m_hlTerms, m_hlCase);
            }
            const qreal hh = std::round(fb.height() + 2);
            for (int k = 0; k < ranges.size(); ++k) {
                const TextRange& r = ranges[k];
                const qreal hx = x + fb.horizontalAdvance(shown.left(r.start));
                const QString piece = shown.mid(r.start, r.len);
                const qreal hw = fb.horizontalAdvance(piece);
                if (hx + hw > x + avail)
                    break;
                const bool cur = elided ? (m_curHit >= h0 && m_curHit < h1) : h0 + k == m_curHit;
                p.setPen(Qt::NoPen);
                p.setBrush(cur ? t.matchCur : t.matchBg);
                p.drawRoundedRect(QRectF(hx, y + std::round((h - hh) / 2), hw, hh), 2, 2);
                p.setPen(t.text);
                p.drawText(QRectF(hx, y, hw + 4, h), Qt::AlignVCenter | Qt::AlignLeft, piece);
            }
        }
    }
    p.setRenderHint(QPainter::Antialiasing, false);
}

void DiffView::paintLine(QPainter& p, int i, int y, int sx, const Pos* s0, const Pos* s1)
{
    const Theme& t = Theme::current();
    const DiffLine& L = m_lines[size_t(i)];
    const int w = viewport()->width();
    const int h = lineHeight(i);

    if (L.split) {
        paintSplitRow(p, i, y, sx, s0, s1);
        return;
    }
    if (L.kind == LkFileHeader) {
        paintFileBar(p, L.file, y + m_fileGap, h - m_fileGap);
        return;
    }
    if (L.kind == LkBlank)
        return;
    if (L.kind == LkSeparator) {
        p.setPen(t.border);
        p.drawLine(0, y + h / 2, w, y + h / 2);
        return;
    }

    const bool diffKind = L.kind >= LkMeta;
    QColor bg, gbg;
    switch (L.kind) {
    case LkAdd: bg = t.addBg; gbg = t.addGutter; break;
    case LkDel: bg = t.delBg; gbg = t.delGutter; break;
    case LkHunk: bg = t.hunkBg; gbg = t.hunkBg; break;
    case LkNotice: bg = mix(t.base, t.accent, t.dark ? 0.16 : 0.08); break;
    default: break;
    }
    if (bg.isValid())
        p.fillRect(QRect(0, y, w, h), bg);

    const bool gutter = diffKind && !m_split; // side by side, only the rows of the panes have one
    if (gutter && m_gutterW > 0) {
        if (gbg.isValid())
            p.fillRect(QRect(0, y, m_gutterW, h), gbg);
        p.setFont(m_mono);
        p.setPen(t.gutterFg);
        if (L.oldNo > 0)
            p.drawText(QRect(0, y, m_numW - 8, h), Qt::AlignRight | Qt::AlignVCenter, QString::number(L.oldNo));
        if (L.newNo > 0)
            p.drawText(QRect(m_numW, y, m_numW - 8, h), Qt::AlignRight | Qt::AlignVCenter, QString::number(L.newNo));
        p.setPen(t.border);
        p.drawLine(m_gutterW - 1, y, m_gutterW - 1, y + h);
    }

    const QFont& f = fontFor(L.kind);
    const QFontMetricsF fm(f);
    const qreal x = originX(i) - (scrollsH(i) ? sx : 0);

    if (auto it = m_wraps.constFind(i); it != m_wraps.constEnd()) {
        const QVector<WrapSegment>& segs = *it;
        const int padTop = wrapTopPad(L.kind);
        const int rowH = wrapRowH(L.kind);
        int selC0 = -1, selC1 = -1;
        if (s0 && i >= s0->line && i <= s1->line) {
            selC0 = i == s0->line ? s0->col : 0;
            selC1 = i == s1->line ? s1->col : int(L.text.size());
        }
        const auto [h0, h1] = hitsOn(i);
        p.save();
        for (int r = 0; r < segs.size(); ++r) {
            const WrapSegment& seg = segs[r];
            const QString piece = L.text.mid(seg.start, seg.len);
            const int ry = y + padTop + r * rowH;
            const qreal baseline = ry + (rowH - fm.height()) / 2 + fm.ascent();
            if (selC0 >= 0) {
                const int a = std::max(selC0, seg.start);
                const int b = std::min(selC1, seg.start + seg.len);
                const bool tail = r == segs.size() - 1 && i != s1->line && selC1 >= seg.start + seg.len;
                if (a < b || tail) {
                    const qreal x0 = x + fm.horizontalAdvance(piece.left(std::max(0, a - seg.start)));
                    qreal x1 = x + fm.horizontalAdvance(piece.left(std::max(0, b - seg.start)));
                    if (tail)
                        x1 += fm.horizontalAdvance(QLatin1Char(' '));
                    if (x1 > x0)
                        p.fillRect(QRectF(x0, ry, x1 - x0, rowH), t.textSel);
                }
            }
            p.setFont(f);
            p.setPen(t.text);
            p.drawText(QPointF(x, baseline), piece);
            if (h0 < h1) {
                const qreal hh = std::min<qreal>(rowH - 2, std::round(fm.height() + 2));
                const qreal top = ry + std::round((rowH - hh) / 2);
                p.setRenderHint(QPainter::Antialiasing, true);
                for (int k = h0; k < h1; ++k) {
                    const Hit& hit = m_hits[size_t(k)];
                    const int a = std::max(hit.col, seg.start);
                    const int b = std::min(hit.col + hit.len, seg.start + seg.len);
                    if (a >= b)
                        continue;
                    const qreal hx0 = x + fm.horizontalAdvance(piece.left(a - seg.start));
                    const QString hitPiece = piece.mid(a - seg.start, b - a);
                    const qreal hx1 = hx0 + fm.horizontalAdvance(hitPiece);
                    p.setPen(Qt::NoPen);
                    p.setBrush(k == m_curHit ? t.matchCur : t.matchBg);
                    p.drawRoundedRect(QRectF(hx0, top, hx1 - hx0, hh), 2, 2);
                    p.setPen(t.text);
                    p.drawText(QPointF(hx0, baseline), hitPiece);
                }
                p.setRenderHint(QPainter::Antialiasing, false);
            }
        }
        p.restore();
        return;
    }

    p.save();
    if (gutter)
        p.setClipRect(QRect(m_gutterW, y, w - m_gutterW, h));

    int selC0 = -1, selC1 = -1; // the selected columns of this line
    if (s0 && i >= s0->line && i <= s1->line) {
        selC0 = i == s0->line ? s0->col : 0;
        selC1 = i == s1->line ? s1->col : int(L.text.size());
        const qreal x0 = x + colX(i, selC0);
        qreal x1 = x + colX(i, selC1);
        if (i != s1->line)
            x1 += fm.horizontalAdvance(QLatin1Char(' '));
        if (x1 > x0)
            p.fillRect(QRectF(x0, y, x1 - x0, h), t.textSel);
    }

    const qreal baseline = y + (h - fm.height()) / 2 + fm.ascent();
    if (L.kind == LkField && !L.label.isEmpty()) {
        p.setFont(m_ui);
        p.setPen(t.dim);
        p.drawText(QPointF(m_pad - sx, baseline), L.label);
    }
    p.setFont(f);

    QColor def = t.text;
    switch (L.kind) {
    case LkInfo:
    case LkMeta: def = t.metaFg; break;
    case LkHunk: def = t.hunkFg; break;
    default: break;
    }

    if (L.kind == LkNotice) {
        p.setPen(t.accent);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setBrush(t.accent);
        p.drawEllipse(QPointF(m_pad + 2 - sx, y + h / 2.0), 3, 3);
    }

    const bool mono = isMono(L.kind);
    auto draw = [&](const QPointF& pt, const QString& s) {
        if (mono)
            drawMono(p, pt, s);
        else
            p.drawText(pt, s);
    };
    if (L.spans.isEmpty()) {
        if ((L.kind == LkAdd || L.kind == LkDel) && L.prefix > 0) {
            p.setPen(L.kind == LkAdd ? t.addFg : t.delFg);
            draw(QPointF(x, baseline), L.text.left(L.prefix));
            p.setPen(def);
            draw(QPointF(x + colX(i, L.prefix), baseline), L.text.mid(L.prefix));
        } else {
            p.setPen(def);
            draw(QPointF(x, baseline), L.text);
        }
    } else {
        int at = 0;
        auto run = [&](int start, int len, const QColor& c, bool underline) {
            if (len <= 0)
                return;
            QFont uf = f;
            if (underline) {
                uf.setUnderline(true);
                p.setFont(uf);
            }
            p.setPen(c);
            draw(QPointF(x + colX(i, start), baseline), L.text.mid(start, len));
            if (underline)
                p.setFont(f);
        };
        // a ref badge behind the span (colours as in the commit list); returns the text colour
        auto badge = [&](const DiffSpan& s) {
            QColor base = t.accent;
            if (s.style == SsRefTag)
                base = t.tagColor;
            else if (s.style == SsRefOther)
                base = t.otherColor;
            QColor fill, border, fg = t.text;
            if (s.style == SsRefHead) {
                fill = border = base;
                const qreal l = 0.299 * base.redF() + 0.587 * base.greenF() + 0.114 * base.blueF();
                fg = l > 0.62 ? QColor(0x1f, 0x23, 0x28) : QColor(Qt::white);
            } else if (s.style == SsRefRemote) {
                fill = mix(t.base, base, 0.07);
                border = mix(t.base, base, 0.45);
                fg = t.dim;
            } else {
                fill = mix(t.base, base, t.dark ? 0.22 : 0.14);
                border = mix(t.base, base, 0.62);
            }
            const qreal x0 = x + colX(i, s.start) - kBadgePad, x1 = x + colX(i, s.start + s.len) + kBadgePad;
            const qreal bh = std::min<qreal>(h - 4, std::round(fm.height() + 2));
            const QRectF box(x0 + 0.5, y + std::round((h - bh) / 2) + 0.5, x1 - x0 - 1, bh - 1);
            p.setRenderHint(QPainter::Antialiasing, true);
            p.setPen(QPen(border, 1));
            p.setBrush(fill);
            p.drawRoundedRect(box, 4, 4);
            // Selected: the badge (the part the selection covers) turns a deeper blue than the
            // selection around it; its own colours on top of the selection read as not selected.
            const int a = std::max(selC0, s.start), b = std::min(selC1, s.start + s.len);
            if (selC0 >= 0 && a < b) {
                const bool whole = a == s.start && b == s.start + s.len;
                const qreal from = a == s.start ? x0 : x + colX(i, a), to = b == s.start + s.len ? x1 : x + colX(i, b);
                QColor selFill, selBorder;
                if (s.style == SsRefHead) {
                    selFill = selBorder = mix(fill, Qt::black, 0.25);
                } else {
                    selFill = mix(t.textSel, t.accent, t.dark ? 0.30 : 0.22);
                    selBorder = mix(border, t.accent, 0.6);
                    if (whole)
                        fg = t.text; // a dim name (remote branch) would fade on the blue
                }
                p.save();
                p.setClipRect(QRectF(from, y, to - from, h), Qt::IntersectClip);
                p.setPen(QPen(selBorder, 1));
                p.setBrush(selFill);
                p.drawRoundedRect(box, 4, 4);
                p.restore();
            }
            return fg;
        };
        for (const DiffSpan& s : L.spans) {
            if (s.start > at)
                run(at, s.start - at, def, false);
            QColor c = def;
            switch (s.style) {
            case SsDim: c = t.dim; break;
            case SsLink: c = t.linkFg; break;
            case SsAdd: c = t.addFg; break;
            case SsDel: c = t.delFg; break;
            case SsAccent: c = t.accent; break;
            case SsRefLocal:
            case SsRefHead:
            case SsRefRemote:
            case SsRefTag:
            case SsRefOther:
                if (!mono)
                    c = badge(s);
                break;
            default: break;
            }
            run(s.start, s.len, c, s.link >= 0 && s.link == m_hoverLink && i == m_hoverLine);
            at = s.start + s.len;
        }
        if (at < L.text.size())
            run(at, int(L.text.size()) - at, def, false);
    }

    // search hits on top of everything: their background, then their text at full contrast
    const auto [h0, h1] = hitsOn(i);
    if (h0 < h1) {
        const qreal hh = std::min<qreal>(h - 2, std::round(fm.height() + 2));
        const qreal top = y + std::round((h - hh) / 2);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setFont(f);
        for (int k = h0; k < h1; ++k) {
            const Hit& hit = m_hits[size_t(k)];
            const qreal x0 = x + colX(i, hit.col), x1 = x + colX(i, hit.col + hit.len);
            p.setPen(Qt::NoPen);
            p.setBrush(k == m_curHit ? t.matchCur : t.matchBg);
            // exactly the text: a neighbouring narrow glyph ("-" between two keywords) stays visible
            p.drawRoundedRect(QRectF(x0, top, x1 - x0, hh), 2, 2);
            p.setPen(t.text);
            draw(QPointF(x0, baseline), L.text.mid(hit.col, hit.len));
        }
    }
    p.restore();
}

// A side-by-side row: the old version's cell in the left pane, the new version's in the right one.
void DiffView::paintSplitRow(QPainter& p, int i, int y, int sx, const Pos* s0, const Pos* s1)
{
    paintCell(p, i, 0, y, sx, s0, s1);
    paintCell(p, i, 1, y, sx, s0, s1);
    p.setPen(Theme::current().border);
    p.drawLine(paneW(), y, paneW(), y + m_monoH);
}

void DiffView::paintCell(QPainter& p, int i, int side, int y, int sx, const Pos* s0, const Pos* s1)
{
    const Theme& t = Theme::current();
    const DiffLine& L = m_lines[size_t(i)];
    const quint8 kind = side ? L.kind2 : L.kind;
    const QString& text = textOf(L, side);
    const QVector<TextRange>& marks = side ? L.marks2 : L.marks;
    const int h = m_monoH;
    const int x0 = side ? paneW() + 1 : 0;
    const int w = (side ? viewport()->width() : paneW()) - x0;
    if (w <= 0)
        return;

    QColor bg, gbg, mark;
    switch (kind) {
    case LkAdd:
        bg = t.addBg;
        gbg = t.addGutter;
        mark = mix(t.addGutter, t.addFg, t.dark ? 0.30 : 0.22);
        break;
    case LkDel:
        bg = t.delBg;
        gbg = t.delGutter;
        mark = mix(t.delGutter, t.delFg, t.dark ? 0.30 : 0.22);
        break;
    case LkGap: bg = gbg = mix(t.base, t.dim, t.dark ? 0.10 : 0.07); break;
    default: break;
    }
    if (bg.isValid())
        p.fillRect(QRect(x0, y, w, h), bg);
    if (gbg.isValid())
        p.fillRect(QRect(x0, y, m_numW, h), gbg);
    const int no = side ? L.newNo : L.oldNo;
    p.setFont(m_mono);
    p.setPen(t.gutterFg);
    if (no > 0)
        p.drawText(QRect(x0, y, m_numW - 8, h), Qt::AlignRight | Qt::AlignVCenter, QString::number(no));
    p.setPen(t.border);
    p.drawLine(x0 + m_numW - 1, y, x0 + m_numW - 1, y + h);
    if (kind == LkGap)
        return;

    const QFontMetricsF fm(m_mono);
    const qreal x = originX(i, side) - sx;
    p.save();
    p.setClipRect(QRect(x0 + m_numW, y, w - m_numW, h));
    for (const TextRange& r : marks) {
        const qreal a = x + colX(i, r.start, side), b = x + colX(i, r.start + r.len, side);
        p.fillRect(QRectF(a, y, b - a, h), mark);
    }
    if (s0 && side == m_selSide && i >= s0->line && i <= s1->line) {
        const int c0 = i == s0->line ? s0->col : 0;
        const int c1 = i == s1->line ? s1->col : int(text.size());
        const qreal a = x + colX(i, c0, side);
        qreal b = x + colX(i, c1, side);
        if (i != s1->line)
            b += fm.horizontalAdvance(QLatin1Char(' '));
        if (b > a)
            p.fillRect(QRectF(a, y, b - a, h), t.textSel);
    }
    const qreal baseline = y + (h - fm.height()) / 2 + fm.ascent();
    p.setFont(m_mono);
    p.setPen(t.text);
    drawMono(p, QPointF(x, baseline), text);

    // search hits on top: their background, then their text at full contrast
    const auto [h0, h1] = hitsOn(i);
    if (h0 < h1) {
        const qreal hh = std::min<qreal>(h - 2, std::round(fm.height() + 2));
        const qreal top = y + std::round((h - hh) / 2);
        p.setRenderHint(QPainter::Antialiasing, true);
        for (int k = h0; k < h1; ++k) {
            const Hit& hit = m_hits[size_t(k)];
            if (hit.side != side)
                continue;
            const qreal a = x + colX(i, hit.col, side), b = x + colX(i, hit.col + hit.len, side);
            p.setPen(Qt::NoPen);
            p.setBrush(k == m_curHit ? t.matchCur : t.matchBg);
            p.drawRoundedRect(QRectF(a, top, b - a, hh), 2, 2);
            p.setPen(t.text);
            drawMono(p, QPointF(a, baseline), text.mid(hit.col, hit.len));
        }
    }
    p.restore();
}

void DiffView::paintEvent(QPaintEvent* e)
{
    QPainter p(viewport());
    const Theme& t = Theme::current();
    p.fillRect(e->rect(), t.base);
    if (m_lines.empty()) {
        if (!m_message.isEmpty()) {
            p.setFont(m_ui);
            p.setPen(t.dim);
            p.drawText(viewport()->rect().adjusted(24, 24, -24, -24), Qt::AlignCenter | Qt::TextWordWrap, m_message);
        }
        return;
    }
    const int sy = verticalScrollBar()->value();
    const int sx = horizontalScrollBar()->value();
    const QRect er = e->rect();
    const int yMax = er.bottom();
    Pos s0, s1;
    const bool sel = selection(s0, s1);
    const int n = int(m_lines.size());
    for (int i = std::max(0, lineAtY(sy + er.top())); i < n; ++i) {
        const int y = m_tops[size_t(i)] - sy;
        if (y > yMax)
            break;
        paintLine(p, i, y, sx, sel ? &s0 : nullptr, &s1);
    }

    // sticky file header
    const int barH = m_fileH - m_fileGap;
    const int top = lineAtY(sy + barH);
    const int f = top >= 0 ? m_lines[size_t(top)].file : -1;
    if (f >= 0) {
        const int hl = m_files[size_t(f)].line;
        if (hl >= 0 && m_tops[size_t(hl)] + m_fileGap < sy) {
            int y = 0;
            for (int nf = f + 1; nf < int(m_files.size()); ++nf) {
                const int nl = m_files[size_t(nf)].line;
                if (nl < 0)
                    continue;
                const int ny = m_tops[size_t(nl)] + m_fileGap - sy;
                if (ny < barH)
                    y = ny - barH;
                break;
            }
            paintFileBar(p, f, y, barH);
        }
    }
}

// ---------------------------------------------------------------- interaction

DiffView::Pos DiffView::posAt(const QPoint& vp, int side) const
{
    Pos r;
    if (m_lines.empty())
        return r;
    if (side < 0)
        side = sideAtX(vp.x());
    const int sy = verticalScrollBar()->value(), sx = horizontalScrollBar()->value();
    const int docY = vp.y() + sy;
    r.line = lineAtY(docY);
    if (docY < m_tops.front()) {
        r.col = 0;
        return r;
    }
    if (docY >= m_tops[m_lines.size()]) {
        r.line = int(m_lines.size()) - 1;
        r.col = int(textOf(m_lines.back(), side).size());
        return r;
    }
    const qreal x = vp.x() + (scrollsH(r.line) ? sx : 0) - originX(r.line, side);
    if (auto it = m_wraps.constFind(r.line); it != m_wraps.constEnd()) {
        const DiffLine& L = m_lines[size_t(r.line)];
        const int localY = docY - m_tops[size_t(r.line)] - wrapTopPad(L.kind);
        const int row = std::clamp(localY < 0 ? 0 : localY / wrapRowH(L.kind), 0, int(it->size()) - 1);
        const WrapSegment& seg = it->at(row);
        r.col = seg.start + colInUiText(L.text.mid(seg.start, seg.len), fontFor(L.kind), x, true);
        return r;
    }
    r.col = colAt(r.line, x, true, side);
    return r;
}

int DiffView::linkAt(const QPoint& vp, int* lineOut) const
{
    if (m_lines.empty() || stickyFileAt(vp.y()) >= 0)
        return -1;
    const int sy = verticalScrollBar()->value(), sx = horizontalScrollBar()->value();
    const int docY = vp.y() + sy;
    if (docY < m_tops.front() || docY >= m_tops[m_lines.size()])
        return -1;
    const int i = lineAtY(docY);
    const DiffLine& L = m_lines[size_t(i)];
    if (L.spans.isEmpty())
        return -1;
    const qreal x = vp.x() + (scrollsH(i) ? sx : 0) - originX(i);
    if (x < 0)
        return -1;
    const int col = colAt(i, x, false);
    if (col >= L.text.size())
        return -1;
    for (const DiffSpan& s : L.spans) {
        if (s.link >= 0 && col >= s.start && col < s.start + s.len) {
            if (lineOut)
                *lineOut = i;
            return s.link;
        }
    }
    return -1;
}

bool DiffView::selection(Pos& a, Pos& b) const
{
    if (m_anchor.line < 0 || m_caret.line < 0)
        return false;
    if (m_anchor.line == m_caret.line && m_anchor.col == m_caret.col)
        return false;
    a = m_anchor;
    b = m_caret;
    if (less(b, a))
        std::swap(a, b);
    return true;
}

bool DiffView::hasSelection() const
{
    Pos a, b;
    return selection(a, b);
}

QString DiffView::selectedText() const
{
    Pos a, b;
    if (!selection(a, b))
        return {};
    QStringList out;
    for (int i = a.line; i <= b.line && i < int(m_lines.size()); ++i) {
        const DiffLine& L = m_lines[size_t(i)];
        if (L.split && (m_selSide ? L.kind2 : L.kind) == LkGap) // no line there: nothing to copy
            continue;
        const QString& text = textOf(L, m_selSide);
        const int c0 = i == a.line ? a.col : 0;
        const int c1 = i == b.line ? b.col : int(text.size());
        QString line;
        if (L.kind == LkField && c0 == 0 && !L.label.isEmpty())
            line += L.label + QStringLiteral(": ");
        out << line + text.mid(c0, c1 - c0);
    }
    return out.join(QLatin1Char('\n'));
}

void DiffView::selectAll()
{
    if (m_lines.empty())
        return;
    m_anchor = {0, 0};
    m_caret = {int(m_lines.size()) - 1, int(textOf(m_lines.back(), m_selSide).size())};
    viewport()->update();
}

void DiffView::copy() const
{
    const QString s = selectedText();
    if (!s.isEmpty())
        QApplication::clipboard()->setText(s);
}

void DiffView::mousePressEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton) {
        QAbstractScrollArea::mousePressEvent(e);
        return;
    }
    const QPoint pt = e->position().toPoint();
    if (stickyFileAt(pt.y()) >= 0) {
        m_pressLink = -1;
        m_selecting = false;
        return;
    }
    m_pressLink = linkAt(pt);
    const bool extend = (e->modifiers() & Qt::ShiftModifier) && m_anchor.line >= 0;
    if (!extend)
        m_selSide = sideAtX(pt.x()); // side by side, a selection stays in the pane it began in
    const Pos pp = posAt(pt, m_selSide);
    if (extend)
        m_caret = pp;
    else
        m_anchor = m_caret = pp;
    m_selecting = true;
    m_lastMouse = pt;
    viewport()->update();
}

void DiffView::mouseMoveEvent(QMouseEvent* e)
{
    const QPoint pt = e->position().toPoint();
    m_lastMouse = pt;
    if (m_selecting && (e->buttons() & Qt::LeftButton)) {
        m_caret = posAt(pt, m_selSide);
        if (pt.y() < 0 || pt.y() > viewport()->height())
            m_autoScroll.start();
        else
            m_autoScroll.stop();
        viewport()->update();
        return;
    }
    int line = -1;
    const int l = linkAt(pt, &line);
    if (l != m_hoverLink || line != m_hoverLine) {
        m_hoverLink = l;
        m_hoverLine = l >= 0 ? line : -1;
        viewport()->setCursor(l >= 0 ? Qt::PointingHandCursor : Qt::IBeamCursor);
        viewport()->update();
    }
}

void DiffView::mouseReleaseEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton)
        return;
    m_selecting = false;
    m_autoScroll.stop();
    if (m_pressLink >= 0 && m_anchor.line == m_caret.line && m_anchor.col == m_caret.col) {
        const int l = linkAt(e->position().toPoint());
        if (l == m_pressLink && l < m_links.size())
            emit linkActivated(m_links.at(l));
    }
    m_pressLink = -1;
}

void DiffView::mouseDoubleClickEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton)
        return;
    const QPoint pt = e->position().toPoint();
    if (stickyFileAt(pt.y()) >= 0)
        return;
    const int side = sideAtX(pt.x());
    const Pos pp = posAt(pt, side);
    if (pp.line < 0)
        return;
    m_selSide = side;
    const QString& s = textOf(m_lines[size_t(pp.line)], side);
    auto word = [](QChar c) { return c.isLetterOrNumber() || c == u'_'; };
    int a = std::min(pp.col, int(s.size())), b = a;
    if (a < s.size() && !word(s.at(a)) && a > 0 && word(s.at(a - 1)))
        --a, --b;
    while (a > 0 && word(s.at(a - 1)))
        --a;
    while (b < s.size() && word(s.at(b)))
        ++b;
    if (a == b && b < s.size())
        ++b;
    m_anchor = {pp.line, a};
    m_caret = {pp.line, b};
    m_selecting = false;
    viewport()->update();
}

void DiffView::leaveEvent(QEvent* e)
{
    if (m_hoverLink >= 0) {
        m_hoverLink = m_hoverLine = -1;
        viewport()->update();
    }
    QAbstractScrollArea::leaveEvent(e);
}

void DiffView::autoScrollStep()
{
    const int vh = viewport()->height();
    int dy = 0;
    if (m_lastMouse.y() < 0)
        dy = -std::max(m_monoH / 2, -m_lastMouse.y());
    else if (m_lastMouse.y() > vh)
        dy = std::max(m_monoH / 2, m_lastMouse.y() - vh);
    if (!dy) {
        m_autoScroll.stop();
        return;
    }
    verticalScrollBar()->setValue(verticalScrollBar()->value() + dy);
    m_caret = posAt(m_lastMouse, m_selSide);
    viewport()->update();
}

void DiffView::keyPressEvent(QKeyEvent* e)
{
    if (e->matches(QKeySequence::Copy)) {
        copy();
        return;
    }
    if (e->matches(QKeySequence::SelectAll)) {
        selectAll();
        return;
    }
    QScrollBar* v = verticalScrollBar();
    QScrollBar* h = horizontalScrollBar();
    switch (e->key()) {
    case Qt::Key_Up: v->triggerAction(QAbstractSlider::SliderSingleStepSub); return;
    case Qt::Key_Down: v->triggerAction(QAbstractSlider::SliderSingleStepAdd); return;
    case Qt::Key_PageUp: v->triggerAction(QAbstractSlider::SliderPageStepSub); return;
    case Qt::Key_PageDown: v->triggerAction(QAbstractSlider::SliderPageStepAdd); return;
    case Qt::Key_Space:
        v->triggerAction((e->modifiers() & Qt::ShiftModifier) ? QAbstractSlider::SliderPageStepSub : QAbstractSlider::SliderPageStepAdd);
        return;
    case Qt::Key_Home: v->setValue(0); return;
    case Qt::Key_End: v->setValue(v->maximum()); return;
    case Qt::Key_Left: h->triggerAction(QAbstractSlider::SliderSingleStepSub); return;
    case Qt::Key_Right: h->triggerAction(QAbstractSlider::SliderSingleStepAdd); return;
    case Qt::Key_Escape:
        if (hasSelection()) {
            m_anchor = m_caret = Pos();
            viewport()->update();
            return;
        }
        break;
    default: break;
    }
    QAbstractScrollArea::keyPressEvent(e);
}

void DiffView::contextMenuEvent(QContextMenuEvent* e)
{
    QMenu menu(this);
    QAction* copyAct = menu.addAction(QStringLiteral("复制"), this, &DiffView::copy);
    copyAct->setShortcut(QKeySequence::Copy);
    copyAct->setEnabled(hasSelection());
    const int l = linkAt(viewport()->mapFromGlobal(e->globalPos()));
    if (l >= 0 && l < m_links.size() && m_links.at(l).startsWith(QLatin1String("commit:"))) {
        const QString hash = m_links.at(l).mid(7);
        menu.addAction(QStringLiteral("复制 SHA"), this, [hash] { QApplication::clipboard()->setText(hash); });
    }
    menu.addSeparator();
    QAction* all = menu.addAction(QStringLiteral("全选"), this, &DiffView::selectAll);
    all->setShortcut(QKeySequence::SelectAll);
    menu.exec(e->globalPos());
}
