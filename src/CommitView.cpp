#include "CommitView.h"

#include "CommitModel.h"
#include "DiffDoc.h"
#include "Theme.h"

#include <QHeaderView>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <cmath>

// ---------------------------------------------------------------- CommitView

CommitView::CommitView(QWidget* parent) : QTableView(parent)
{
    setMouseTracking(true);
    setShowGrid(false);
    setWordWrap(false);
    setCornerButtonEnabled(false);
    setTabKeyNavigation(false);
    setFrameShape(QFrame::NoFrame);
    setSelectionBehavior(QAbstractItemView::SelectRows);
    setSelectionMode(QAbstractItemView::ExtendedSelection);
    setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setEditTriggers(QAbstractItemView::NoEditTriggers);
    setFocusPolicy(Qt::StrongFocus);
    verticalHeader()->hide();
    verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    verticalHeader()->setMinimumSectionSize(1);
    horizontalHeader()->setHighlightSections(false);
    horizontalHeader()->setSectionsClickable(false);
    horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    horizontalHeader()->setStretchLastSection(false);
    horizontalHeader()->setMinimumSectionSize(40);
}

void CommitView::updateRow(int row)
{
    if (row < 0)
        return;
    const int y = rowViewportPosition(row);
    if (y < -rowHeight(row) || y > viewport()->height())
        return;
    viewport()->update(QRect(0, y, viewport()->width(), rowHeight(row)));
}

void CommitView::mouseMoveEvent(QMouseEvent* e)
{
    const int r = rowAt(int(e->position().y()));
    if (r != m_hover) {
        const int old = m_hover;
        m_hover = r;
        updateRow(old);
        updateRow(r);
    }
    QTableView::mouseMoveEvent(e);
}

void CommitView::leaveEvent(QEvent* e)
{
    const int old = m_hover;
    m_hover = -1;
    updateRow(old);
    QTableView::leaveEvent(e);
}

// ---------------------------------------------------------------- CommitDelegate

CommitDelegate::CommitDelegate(CommitModel* model, CommitView* view)
    : QStyledItemDelegate(view), m_model(model), m_view(view)
{
    updateMetrics(view->font());
}

void CommitDelegate::updateMetrics(const QFont& font)
{
    m_font = font;
    m_italic = font;
    m_italic.setItalic(true);
    m_badgeFont = font;
    m_badgeFont.setPointSizeF(font.pointSizeF() * 0.86);
    m_badgeFont.setWeight(QFont::Bold);
    m_avatarFont = font;
    m_avatarFont.setPointSizeF(font.pointSizeF() * 0.72);
    m_avatarFont.setWeight(QFont::Bold);
    m_mono = Theme::monoFont();
    m_mono.setPointSizeF(font.pointSizeF() * 0.95);
    const QFontMetrics fm(font);
    m_rowH = fm.height() + 10;
    m_laneW = std::max(12.0, std::round(m_rowH * 0.55));
    m_nodeR = std::max(3.5, m_laneW * 0.27);
    m_lineW = std::max(1.6, m_rowH / 14.0);
}

QSize CommitDelegate::sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const
{
    return {120, m_rowH};
}

static void drawConn(QPainter* p, qreal x1, qreal y1, qreal x2, qreal y2)
{
    if (std::abs(x1 - x2) < 0.5) {
        p->drawLine(QPointF(x1, y1), QPointF(x2, y2));
        return;
    }
    QPainterPath path(QPointF(x1, y1));
    const qreal ym = (y1 + y2) / 2;
    path.cubicTo(QPointF(x1, ym), QPointF(x2, ym), QPointF(x2, y2));
    p->drawPath(path);
}

qreal CommitDelegate::paintGraph(QPainter* p, const QRect& r, int row) const
{
    const Theme& t = Theme::current();
    const GraphLayout& g = m_model->graph();
    const qreal x0 = r.left() + 6;
    if (row >= g.rowCount())
        return x0 + m_laneW + 6;
    const GraphRow& gr = g.row(row);
    const GraphSeg* segs = g.segs(gr);
    auto X = [&](int lane) { return x0 + lane * m_laneW + m_laneW / 2; };
    const qreal top = r.top(), bot = r.top() + r.height(), mid = (top + bot) / 2;

    p->setRenderHint(QPainter::Antialiasing, true);
    p->setBrush(Qt::NoBrush);
    QPen pen;
    pen.setWidthF(m_lineW);
    pen.setCapStyle(Qt::FlatCap);
    for (int i = 0; i < gr.segCount; ++i) {
        const GraphSeg& s = segs[i];
        pen.setColor(t.lane(s.color));
        pen.setStyle(s.kind == SegStub ? Qt::DotLine : Qt::SolidLine);
        p->setPen(pen);
        switch (s.kind) {
        case SegFull: p->drawLine(QPointF(X(s.from), top), QPointF(X(s.from), bot)); break;
        case SegTop: drawConn(p, X(s.from), top, X(s.to), mid); break;
        case SegBottom: drawConn(p, X(s.from), mid, X(s.to), bot); break;
        case SegStub: p->drawLine(QPointF(X(s.from), mid), QPointF(X(s.from), bot - 2)); break;
        }
    }

    const CommitInfo& c = m_model->at(row);
    const QPointF ctr(X(gr.col), mid);
    const QColor nc = t.lane(gr.color);
    const QColor bg = t.base;
    if (c.isPseudo()) {
        const QColor lc = (c.flags & CfUnstaged) ? t.unstagedColor : t.stagedColor;
        p->setPen(QPen(lc, m_lineW, Qt::SolidLine));
        p->setBrush(bg);
        p->drawEllipse(ctr, m_nodeR + 0.5, m_nodeR + 0.5);
        p->setBrush(lc);
        p->setPen(Qt::NoPen);
        p->drawEllipse(ctr, m_nodeR * 0.4, m_nodeR * 0.4);
    } else if (c.flags & CfBoundary) {
        p->setPen(QPen(nc, m_lineW));
        p->setBrush(bg);
        p->drawEllipse(ctr, m_nodeR, m_nodeR);
    } else {
        const bool isHead = !m_view->headHash().isEmpty() && c.hash == m_view->headHash();
        if (isHead) {
            p->setPen(QPen(nc, m_lineW));
            p->setBrush(bg);
            p->drawEllipse(ctr, m_nodeR + 2.5, m_nodeR + 2.5);
        }
        const qreal rad = (c.flags & CfMerge) ? m_nodeR * 0.8 : m_nodeR;
        p->setPen(QPen(bg, 1.5));
        p->setBrush(nc);
        p->drawEllipse(ctr, rad + 0.75, rad + 0.75);
    }
    return x0 + std::max<int>(gr.width, 1) * m_laneW + 6;
}

static QColor contrastText(const QColor& bg)
{
    const qreal l = 0.299 * bg.redF() + 0.587 * bg.greenF() + 0.114 * bg.blueF();
    return l > 0.62 ? QColor(0x1f, 0x23, 0x28) : QColor(Qt::white);
}

qreal CommitDelegate::paintRefs(QPainter* p, const QRect& r, int row, qreal x, qreal limit) const
{
    const QVector<RefInfo>* refs = m_model->refsAt(row);
    if (!refs || refs->isEmpty())
        return x;
    const Theme& t = Theme::current();
    const GraphLayout& g = m_model->graph();
    const QColor laneColor = row < g.rowCount() ? t.lane(g.row(row).color) : t.accent;
    QFont small = m_badgeFont;
    small.setWeight(QFont::Normal);
    const QFontMetricsF fm(m_badgeFont), fms(small);
    const qreal h = std::round(fm.height() + 3);
    const qreal y = r.top() + (r.height() - h) / 2;
    p->setRenderHint(QPainter::Antialiasing, true);

    int shown = 0;
    for (int i = 0; i < refs->size(); ++i) {
        const RefInfo& ref = refs->at(i);
        const QString remotes = ref.remotes.join(QLatin1Char(' '));
        const qreal iconW = ref.kind == RefInfo::Tag ? 10 : 0;
        const qreal tw = fm.horizontalAdvance(ref.name);
        const qreal rw = remotes.isEmpty() ? 0 : fms.horizontalAdvance(remotes) + 11;
        const qreal w = std::ceil(tw + rw + iconW + 12);
        if (x + w > limit && shown > 0) {
            const QString more = QStringLiteral("+%1").arg(refs->size() - i);
            const qreal mw = fm.horizontalAdvance(more) + 10;
            p->setPen(QPen(t.border, 1));
            p->setBrush(t.panel);
            p->drawRoundedRect(QRectF(x + 0.5, y + 0.5, mw - 1, h - 1), h / 2, h / 2);
            p->setFont(m_badgeFont);
            p->setPen(t.dim);
            p->drawText(QRectF(x, y, mw, h), Qt::AlignCenter, more);
            return x + mw + 4;
        }
        QColor base = laneColor;
        switch (ref.kind) {
        case RefInfo::Tag: base = t.tagColor; break;
        case RefInfo::Stash: base = t.stashColor; break;
        case RefInfo::Other: base = t.otherColor; break;
        case RefInfo::DetachedHead: base = t.headColor; break;
        default: break;
        }
        QColor fill, border, fg = t.text;
        if (ref.current || ref.kind == RefInfo::DetachedHead) {
            fill = base;
            border = base;
            fg = contrastText(base);
        } else if (ref.kind == RefInfo::Remote) {
            fill = mix(t.base, base, 0.07);
            border = mix(t.base, base, 0.45);
            fg = t.dim;
        } else {
            fill = mix(t.base, base, t.dark ? 0.22 : 0.14);
            border = mix(t.base, base, 0.62);
        }
        const QRectF br(x + 0.5, y + 0.5, w - 1, h - 1);
        p->setPen(QPen(border, 1));
        p->setBrush(fill);
        p->drawRoundedRect(br, 4, 4);
        qreal tx = x + 6;
        if (ref.kind == RefInfo::Tag) {
            // small tag glyph
            const qreal cy = y + h / 2;
            QPainterPath tag;
            tag.moveTo(tx, cy - 3.5);
            tag.lineTo(tx + 4.5, cy - 3.5);
            tag.lineTo(tx + 7.5, cy);
            tag.lineTo(tx + 4.5, cy + 3.5);
            tag.lineTo(tx, cy + 3.5);
            tag.closeSubpath();
            p->setPen(Qt::NoPen);
            p->setBrush(ref.current ? fg : base);
            p->drawPath(tag);
            p->setBrush(fill);
            p->drawEllipse(QPointF(tx + 4.2, cy), 1.1, 1.1);
            tx += iconW;
        }
        p->setFont(m_badgeFont);
        p->setPen(fg);
        p->drawText(QRectF(tx, y, tw + 1, h), Qt::AlignVCenter | Qt::AlignLeft, ref.name);
        if (!remotes.isEmpty()) {
            const qreal dx = tx + tw + 5;
            p->setPen(QPen(ref.current ? fg : border, 1));
            p->drawLine(QPointF(dx, y + 3), QPointF(dx, y + h - 3));
            p->setFont(small);
            QColor rc = ref.current ? fg : t.dim;
            p->setPen(rc);
            p->drawText(QRectF(dx + 5, y, rw, h), Qt::AlignVCenter | Qt::AlignLeft, remotes);
        }
        x += w + 4;
        ++shown;
    }
    return x + 2;
}

namespace {

// Search hits behind `text`, drawn from `x` and cut off at column `limit` (an elided text).
void markHits(QPainter* p, const QFontMetricsF& fm, const QString& text, const QVector<TextRange>& hits, int limit, qreal x,
              const QRect& r, const QRectF& clip)
{
    p->setPen(Qt::NoPen);
    p->setBrush(Theme::current().matchBg);
    for (const TextRange& h : hits) {
        const int end = std::min(h.start + h.len, limit);
        if (end <= h.start)
            break;
        const qreal hx = x + fm.horizontalAdvance(text.left(h.start));
        const qreal hw = fm.horizontalAdvance(text.mid(h.start, end - h.start));
        const QRectF hr = QRectF(hx - 1, r.top() + 4, hw + 2, r.height() - 8).intersected(clip);
        if (!hr.isEmpty())
            p->drawRoundedRect(hr, 3, 3);
    }
}

// The column up to which `shown` (fm.elidedText(text, Qt::ElideRight, ...)) shows `text`.
int shownLength(const QString& text, const QString& shown)
{
    return shown == text ? int(text.size()) : std::max(0, int(shown.size()) - 1);
}

} // namespace

void CommitDelegate::paintSubject(QPainter* p, const QRect& r, int row, qreal x) const
{
    const Theme& t = Theme::current();
    const CommitInfo& c = m_model->at(row);
    const QFont& f = c.isPseudo() ? m_italic : m_font;
    const QFontMetricsF fm(f);
    const QRectF tr(x, r.top(), r.right() - x - 6, r.height());
    if (tr.width() <= 4)
        return;
    QColor fg = t.text;
    if (c.flags & CfBoundary)
        fg = t.faint;
    else if (c.isPseudo())
        fg = (c.flags & CfUnstaged) ? t.unstagedColor : t.stagedColor;

    const QString shown = fm.elidedText(c.subject, Qt::ElideRight, tr.width());
    const SearchSpec& s = m_model->search();
    if (s.mode == SearchSpec::Text && m_model->isMatch(row)) // every occurrence of every keyword
        markHits(p, fm, c.subject, findTerms(c.subject, s.tokens, Qt::CaseInsensitive), shownLength(c.subject, shown), x, r, tr);
    p->setFont(f);
    p->setPen(fg);
    p->drawText(tr, Qt::AlignVCenter | Qt::AlignLeft, shown);
}

void CommitDelegate::paintAuthor(QPainter* p, const QRect& r, int row) const
{
    const Theme& t = Theme::current();
    const CommitInfo& c = m_model->at(row);
    if (c.isPseudo())
        return;
    const Person& who = m_model->person(row);
    const qreal d = std::min<qreal>(r.height() - 9, 18 * m_font.pointSizeF() / Theme::kBasePt); // grows with the zoom
    const QRectF av(r.left() + 8, r.top() + (r.height() - d) / 2, d, d);
    const QColor ac = t.lane(int(qHash(who.name) % 8));
    p->setRenderHint(QPainter::Antialiasing, true);
    p->setPen(Qt::NoPen);
    p->setBrush(mix(t.base, ac, t.dark ? 0.55 : 0.75));
    p->drawEllipse(av);
    const QString initial = who.name.isEmpty() ? QStringLiteral("?") : who.name.left(who.name.at(0).isHighSurrogate() ? 2 : 1).toUpper();
    p->setFont(m_avatarFont);
    p->setPen(Qt::white);
    p->drawText(av, Qt::AlignCenter, initial);
    const QRectF tr(av.right() + 7, r.top(), r.right() - av.right() - 12, r.height());
    const QFontMetricsF fm(m_font);
    const QString shown = fm.elidedText(who.name, Qt::ElideRight, tr.width());
    const SearchSpec& s = m_model->search();
    if (s.mode == SearchSpec::Text && m_model->isMatch(row))
        markHits(p, fm, who.name, findTerms(who.name, s.tokens, Qt::CaseInsensitive), shownLength(who.name, shown), tr.left(), r, tr);
    p->setFont(m_font);
    p->setPen(t.text);
    p->drawText(tr, Qt::AlignVCenter | Qt::AlignLeft, shown);
}

void CommitDelegate::paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& index) const
{
    const Theme& t = Theme::current();
    const int row = index.row();
    if (row < 0 || row >= m_model->count())
        return;
    const QRect r = opt.rect;
    const bool selected = opt.state & QStyle::State_Selected;
    QColor bg = t.base;
    if (selected)
        bg = m_view->hasFocus() ? t.selection : t.selectionInactive;
    else if (row == m_view->hoverRow())
        bg = t.hover;
    p->fillRect(r, bg);

    p->save();
    const CommitInfo& c = m_model->at(row);
    switch (index.column()) {
    case CommitModel::ColSubject: {
        if (m_model->isMatch(row))
            p->fillRect(QRect(r.left(), r.top() + 3, 3, r.height() - 6), t.matchBar);
        qreal x = paintGraph(p, r, row);
        const qreal limit = x + std::max<qreal>(90, (r.right() - x) * 0.62);
        x = paintRefs(p, r, row, x, limit);
        paintSubject(p, r, row, x);
        break;
    }
    case CommitModel::ColAuthor:
        paintAuthor(p, r, row);
        break;
    case CommitModel::ColDate:
        if (c.time) {
            p->setFont(m_font);
            p->setPen(t.dim);
            p->drawText(r.adjusted(8, 0, -6, 0), Qt::AlignVCenter | Qt::AlignLeft, CommitModel::formatDate(c.time));
        }
        break;
    case CommitModel::ColSha:
        if (!c.isPseudo()) {
            const SearchSpec& s = m_model->search();
            if (s.mode == SearchSpec::Text && m_model->isMatch(row)) {
                // a SHA keyword matches a prefix of the hash (see CommitModel::computeMatch)
                int n = 0;
                for (const QString& tok : s.tokens)
                    if (tok.size() >= 4 && c.hash.startsWith(tok.toLatin1().toLower()))
                        n = std::max(n, int(tok.size()));
                if (n)
                    markHits(p, QFontMetricsF(m_mono), QString::fromLatin1(c.hash.left(8)), {{0, n}}, 8, r.left() + 8, r,
                             QRectF(r.adjusted(4, 0, -4, 0)));
            }
            p->setFont(m_mono);
            p->setPen(t.dim);
            p->drawText(r.adjusted(8, 0, -6, 0), Qt::AlignVCenter | Qt::AlignLeft, QString::fromLatin1(c.hash.left(8)));
        }
        break;
    }
    p->restore();
}
