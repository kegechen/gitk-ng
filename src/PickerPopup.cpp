#include "PickerPopup.h"

#include "Fuzzy.h"
#include "Theme.h"

#include <QAbstractListModel>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMouseEvent>
#include <QPainter>
#include <QScreen>
#include <QStyledItemDelegate>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <vector>

namespace {

constexpr ushort kCheckGlyph = 0xE73E; // Segoe Fluent Icons / MDL2 "CheckMark"
constexpr int kMinRows = 4;            // shrinking to fit the screen stops here
constexpr int kTextX = 28;             // the text starts after the check mark column

struct PickRow {
    enum Kind : quint8 { Header, Item, Empty } kind = Item;
    int item = -1;     // Item: index into the items
    QString text;      // Header / Empty
    QVector<int> hits; // matched character positions in the item text
};

} // namespace

class PickerModel : public QAbstractListModel {
public:
    using QAbstractListModel::QAbstractListModel;

    QVector<PickerItem> items;
    std::vector<PickRow> rows;

    int rowCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : int(rows.size()); }
    QVariant data(const QModelIndex& index, int role) const override
    {
        if (!index.isValid())
            return {};
        const PickRow& r = rows[size_t(index.row())];
        const bool item = r.kind == PickRow::Item;
        if (role == Qt::ToolTipRole && item && !items[r.item].tip.isEmpty())
            return items[r.item].tip;
        if (role == Qt::DisplayRole || role == Qt::AccessibleTextRole) // painting is custom; for a11y / tests
            return item ? items[r.item].text : r.text;
        return {};
    }
    Qt::ItemFlags flags(const QModelIndex& index) const override
    {
        if (!index.isValid())
            return Qt::NoItemFlags;
        const PickRow& r = rows[size_t(index.row())];
        return r.kind == PickRow::Item && items[r.item].enabled ? Qt::ItemIsEnabled | Qt::ItemIsSelectable : Qt::NoItemFlags;
    }
    void setRows(std::vector<PickRow> r)
    {
        beginResetModel();
        rows = std::move(r);
        endResetModel();
    }
};

class PickerDelegate : public QStyledItemDelegate {
public:
    PickerDelegate(PickerModel* model, QObject* parent) : QStyledItemDelegate(parent), m_model(model)
    {
        m_font = Theme::uiFont();
        m_bold = m_font;
        m_bold.setWeight(QFont::Bold);
        m_icon = Theme::iconFont(9);
        m_rowH = QFontMetrics(m_font).height() + 11;
    }

    int rowHeight() const { return m_rowH; }
    const QFont& font() const { return m_font; }
    const QFont& bold() const { return m_bold; }

    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex& index) const override
    {
        return QSize(0, m_model->rows[size_t(index.row())].kind == PickRow::Header ? m_rowH - 3 : m_rowH);
    }

    void paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& index) const override
    {
        const Theme& t = Theme::current();
        const PickRow& row = m_model->rows[size_t(index.row())];
        const QRect r = opt.rect.adjusted(2, 0, -2, 0);
        const QFontMetrics fm(m_font);
        p->save();
        p->setRenderHint(QPainter::Antialiasing, true);
        p->setFont(m_font);
        switch (row.kind) {
        case PickRow::Header:
            if (index.row() > 0) {
                p->setPen(t.border);
                p->drawLine(QPointF(r.left() + 6, r.top() + 0.5), QPointF(r.right() - 6, r.top() + 0.5));
            }
            p->setPen(t.dim);
            p->drawText(r.adjusted(10, 2, -8, 0), Qt::AlignVCenter | Qt::AlignLeft,
                        fm.elidedText(row.text, Qt::ElideRight, r.width() - 18));
            break;
        case PickRow::Empty:
            p->setPen(t.faint);
            p->drawText(QRect(r.left() + kTextX, r.top(), r.width() - kTextX - 8, r.height()), Qt::AlignVCenter | Qt::AlignLeft, row.text);
            break;
        case PickRow::Item: paintItem(p, opt, r, row, m_model->items[row.item]); break;
        }
        p->restore();
    }

private:
    // check mark, the text (matches highlighted), the detail dimmed after it; info on the right
    void paintItem(QPainter* p, const QStyleOptionViewItem& opt, const QRect& r, const PickRow& row, const PickerItem& it) const
    {
        const Theme& t = Theme::current();
        if (opt.state & QStyle::State_Selected) {
            p->setPen(Qt::NoPen);
            p->setBrush(t.hover);
            p->drawRoundedRect(QRectF(r).adjusted(0, 1, 0, -1), 4, 4);
        }
        if (it.current) {
            p->setFont(m_icon);
            p->setPen(t.accent);
            p->drawText(QRect(r.left() + 6, r.top(), 16, r.height()), Qt::AlignCenter, QString(QChar(kCheckGlyph)));
        }
        const QFontMetrics fm(m_font);
        int right = r.right() - 10;
        if (!it.info.isEmpty()) { // at most a third of the row
            const QString info = fm.elidedText(it.info, Qt::ElideMiddle, r.width() / 3);
            const int iw = fm.horizontalAdvance(info);
            p->setFont(m_font);
            p->setPen(t.dim);
            p->drawText(QRect(right - iw, r.top(), iw + 1, r.height()), Qt::AlignVCenter | Qt::AlignRight, info);
            right -= iw + 16;
        }
        const int x0 = r.left() + kTextX;
        int avail = right - x0;
        if (avail <= 8)
            return;
        const int used = paintText(p, r, x0, avail, row, it);
        avail -= used + 10;
        if (!it.detail.isEmpty() && avail > 40) {
            p->setFont(m_font);
            p->setPen(t.faint);
            p->drawText(QRect(x0 + used + 10, r.top(), avail, r.height()), Qt::AlignVCenter | Qt::AlignLeft,
                        fm.elidedText(it.detail, Qt::ElideMiddle, avail));
        }
    }

    // The text in runs, matched characters accent + bold; too long: plain, shortened in the
    // middle. Returns the width used.
    int paintText(QPainter* p, const QRect& r, int x0, int avail, const PickRow& row, const PickerItem& it) const
    {
        const Theme& t = Theme::current();
        const QString& s = it.text;
        const QFont& base = it.current ? m_bold : m_font;
        const QColor color = it.enabled || it.current ? t.text : t.faint;
        std::vector<bool> hit(size_t(s.size()), false);
        for (int k : row.hits)
            if (k >= 0 && k < s.size())
                hit[size_t(k)] = true;
        struct Run {
            int from, len;
            bool hit;
        };
        std::vector<Run> runs;
        for (int k = 0; k < s.size();) {
            int j = k + 1;
            while (j < s.size() && hit[size_t(j)] == hit[size_t(k)])
                ++j;
            runs.push_back({k, j - k, hit[size_t(k)]});
            k = j;
        }
        qreal total = 0;
        for (const Run& run : runs)
            total += QFontMetricsF(run.hit ? m_bold : base).horizontalAdvance(s.mid(run.from, run.len));
        const QFontMetricsF fb(base);
        const qreal baseline = r.top() + (r.height() + fb.ascent() - fb.descent()) / 2.0;
        p->setFont(base);
        p->setPen(color);
        if (total > avail) {
            const QString shown = fb.elidedText(s, Qt::ElideMiddle, avail);
            p->drawText(QPointF(x0, baseline), shown);
            return int(std::ceil(fb.horizontalAdvance(shown)));
        }
        qreal x = x0;
        for (const Run& run : runs) {
            const QFont& f = run.hit ? m_bold : base;
            const QString part = s.mid(run.from, run.len);
            p->setFont(f);
            p->setPen(run.hit ? t.accent : color);
            p->drawText(QPointF(x, baseline), part);
            x += QFontMetricsF(f).horizontalAdvance(part);
        }
        return int(std::ceil(total));
    }

    PickerModel* m_model;
    QFont m_font, m_bold, m_icon;
    int m_rowH = 28;
};

// ---------------------------------------------------------------------------

PickerPopup::PickerPopup(QWidget* parent, const QString& title, const QString& placeholder)
    : QFrame(parent, Qt::Popup | Qt::FramelessWindowHint) // no platform frame: placed by its own edges
{
    setObjectName(QStringLiteral("pickerPopup"));
    setAttribute(Qt::WA_DeleteOnClose);
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(6, 6, 6, 6);
    v->setSpacing(4);

    m_title = new QLabel(title, this);
    m_title->setObjectName(QStringLiteral("dimLabel"));
    m_title->setContentsMargins(4, 0, 4, 0);
    m_title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred); // never widens the popup
    m_title->setVisible(!title.isEmpty());
    v->addWidget(m_title);

    m_filter = new QLineEdit(this);
    m_filter->setPlaceholderText(placeholder);
    m_filter->setClearButtonEnabled(true);
    m_filter->installEventFilter(this);
    v->addWidget(m_filter);

    m_model = new PickerModel(this);
    m_list = new QListView(this);
    m_list->setObjectName(QStringLiteral("pickerList"));
    m_list->setModel(m_model);
    m_delegate = new PickerDelegate(m_model, m_list);
    m_list->setItemDelegate(m_delegate);
    m_list->setMouseTracking(true);
    m_list->setFocusPolicy(Qt::NoFocus);
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_list->setFrameShape(QFrame::NoFrame);
    v->addWidget(m_list, 1);

    connect(m_filter, &QLineEdit::textChanged, this, &PickerPopup::refilter);
    connect(m_list, &QListView::entered, this, [this](const QModelIndex& i) {
        if (i.isValid() && selectable(i.row()))
            m_list->setCurrentIndex(i);
    });
    connect(m_list, &QListView::clicked, this, &PickerPopup::activate);
}

void PickerPopup::setItems(const QVector<PickerItem>& items)
{
    m_model->items = items;
    refilter();
}

bool PickerPopup::selectable(int row) const
{
    if (row < 0 || row >= int(m_model->rows.size()))
        return false;
    const PickRow& r = m_model->rows[size_t(row)];
    return r.kind == PickRow::Item && m_model->items[r.item].enabled;
}

const PickerItem* PickerPopup::itemAt(const QModelIndex& index) const
{
    if (!index.isValid() || index.model() != m_model || index.row() >= int(m_model->rows.size()))
        return nullptr;
    const PickRow& r = m_model->rows[size_t(index.row())];
    return r.kind == PickRow::Item ? &m_model->items[r.item] : nullptr;
}

void PickerPopup::refilter()
{
    const QStringList tokens = m_filter->text().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    struct Hit {
        int item, score;
        QVector<int> hits;
    };
    // the groups in the order they first appear; items keep their order unless filtered
    QStringList groups;
    std::vector<std::vector<Hit>> found;
    QVector<int> totals;
    for (int k = 0; k < m_model->items.size(); ++k) {
        const PickerItem& it = m_model->items[k];
        qsizetype g = groups.indexOf(it.group);
        if (g < 0) {
            g = groups.size();
            groups << it.group;
            found.emplace_back();
            totals << 0;
        }
        ++totals[g];
        Hit h{k, 0, {}};
        if (!tokens.isEmpty() && (h.score = fuzzyMatch(tokens, it.text, &h.hits)) < 0) {
            // the detail / info match too (a path, a branch), after the matches in the text
            h.hits.clear();
            QVector<int> ignored;
            const int s = fuzzyMatch(tokens, it.text + QLatin1Char(' ') + it.detail + QLatin1Char(' ') + it.info, &ignored);
            if (s < 0)
                continue;
            h.score = s - 1000000;
        }
        found[size_t(g)].push_back(std::move(h));
    }
    std::vector<PickRow> rows;
    bool any = false;
    for (qsizetype g = 0; g < groups.size(); ++g) {
        std::vector<Hit>& hits = found[size_t(g)];
        if (hits.empty())
            continue;
        if (!groups[g].isEmpty()) {
            const QString n = tokens.isEmpty() ? QString::number(totals[g]) : QStringLiteral("%1 / %2").arg(hits.size()).arg(totals[g]);
            rows.push_back({PickRow::Header, -1, QStringLiteral("%1 · %2").arg(groups[g], n), {}});
        }
        if (!tokens.isEmpty()) // best match first
            std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.score > b.score; });
        for (Hit& h : hits)
            rows.push_back({PickRow::Item, h.item, QString(), std::move(h.hits)});
        any = true;
    }
    if (!any)
        rows.push_back({PickRow::Empty, -1, m_model->items.isEmpty() ? QStringLiteral("（空）") : QStringLiteral("没有匹配项"), {}});
    m_model->setRows(std::move(rows));
    m_list->scrollToTop();
    if (!tokens.isEmpty()) // Enter takes the best match
        moveSelection(1);
}

void PickerPopup::moveSelection(int steps)
{
    const int n = int(m_model->rows.size());
    if (n == 0 || steps == 0)
        return;
    const QModelIndex cur = m_list->currentIndex();
    const int dir = steps > 0 ? 1 : -1;
    int r = cur.isValid() && selectable(cur.row()) ? cur.row() : (dir > 0 ? -1 : n);
    int target = -1;
    for (int left = std::abs(steps); left > 0;) {
        r += dir;
        if (r < 0 || r >= n)
            break;
        if (selectable(r)) {
            target = r;
            --left;
        }
    }
    if (target < 0)
        return;
    m_list->setCurrentIndex(m_model->index(target));
    bool first = true; // keep the group header visible at the top of the list
    for (int k = 0; k < target && first; ++k)
        first = !selectable(k);
    if (first)
        m_list->scrollToTop();
    else
        m_list->scrollTo(m_model->index(target));
}

void PickerPopup::activate(const QModelIndex& index)
{
    const PickerItem* it = itemAt(index);
    if (!it || !it->enabled)
        return;
    const std::function<void()> fn = it->action;
    close(); // deleted later: running the action afterwards is safe, even if it opens a dialog
    if (fn)
        fn();
}

bool PickerPopup::eventFilter(QObject* o, QEvent* e)
{
    if (o == m_filter && e->type() == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(e);
        const int page = std::max(1, m_list->viewport()->height() / std::max(1, m_delegate->rowHeight()) - 1);
        switch (ke->key()) {
        case Qt::Key_Down: moveSelection(1); return true;
        case Qt::Key_Up: moveSelection(-1); return true;
        case Qt::Key_PageDown: moveSelection(page); return true;
        case Qt::Key_PageUp: moveSelection(-page); return true;
        case Qt::Key_Return:
        case Qt::Key_Enter:
            if (!m_list->currentIndex().isValid())
                moveSelection(1);
            activate(m_list->currentIndex());
            return true;
        case Qt::Key_Escape:
            if (!m_filter->text().isEmpty())
                m_filter->clear();
            else
                close();
            return true;
        default: break;
        }
    }
    return QFrame::eventFilter(o, e);
}

void PickerPopup::keyPressEvent(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Escape) {
        close();
        return;
    }
    QFrame::keyPressEvent(e);
}

void PickerPopup::mousePressEvent(QMouseEvent* e)
{
    // A click on the anchor closes the popup; don't let the replayed press reopen it.
    if (m_anchor && !rect().contains(e->position().toPoint())) {
        const QRect a(m_anchor->mapToGlobal(QPoint(0, 0)), m_anchor->size());
        if (a.contains(e->globalPosition().toPoint()))
            setAttribute(Qt::WA_NoMouseReplay);
    }
    QFrame::mousePressEvent(e);
}

void PickerPopup::showBelow(QWidget* anchor)
{
    m_anchor = anchor;
    popUp();
}

void PickerPopup::showAt(const QPoint& globalPos)
{
    m_anchor = nullptr;
    m_at = globalPos;
    popUp();
}

void PickerPopup::popUp()
{
    QScreen* scr = m_anchor ? m_anchor->screen() : QGuiApplication::screenAt(m_at);
    if (!scr)
        scr = QGuiApplication::primaryScreen();
    const QRect avail = scr ? scr->availableGeometry() : QRect(0, 0, 1280, 800);
    const QFontMetrics fm(m_delegate->font()), fb(m_delegate->bold());
    // as wide as the widest row wants (a path counts up to a part of it), within the limits
    int widest = std::max(fm.horizontalAdvance(m_filter->placeholderText()) + 2 * fm.height() + 24,
                          !m_title->isHidden() ? fm.horizontalAdvance(m_title->text()) + 8 : 0);
    QStringList groups;
    for (const PickerItem& it : std::as_const(m_model->items)) {
        if (!it.group.isEmpty() && !groups.contains(it.group)) {
            groups << it.group;
            widest = std::max(widest, fm.horizontalAdvance(it.group + QStringLiteral(" · 000 / 000")) + 20);
        }
        int w = kTextX + fb.horizontalAdvance(it.text) + 10;
        if (!it.detail.isEmpty())
            w += 10 + std::min(fm.horizontalAdvance(it.detail), 280);
        if (!it.info.isEmpty())
            w += 16 + std::min(fm.horizontalAdvance(it.info), 240);
        widest = std::max(widest, w);
    }
    const int cap = std::max(1, std::min(kMaxWidth, avail.width() - 16));
    setFixedWidth(std::min(std::max(widest + 12 /*list margins*/ + 12 /*scroll bar*/ + 4, kMinWidth), cap));

    // at most kMaxRows rows; the list scrolls beyond that, and never runs past the screen
    int contentH = 0;
    for (int r = 0; r < m_model->rowCount(); ++r)
        contentH += m_delegate->sizeHint({}, m_model->index(r)).height();
    const int rowH = m_delegate->rowHeight();
    m_listWant = std::min(std::max(contentH, rowH), rowH * kMaxRows);
    fitToScreen();
    show();
    m_filter->setFocus(Qt::PopupFocusReason);
}

// Height for the wanted list height; shrinks the list (to kMinRows at least) rather than
// running past the bottom of the screen, then moves up if it still does.
void PickerPopup::fitToScreen()
{
    QScreen* scr = m_anchor ? m_anchor->screen() : QGuiApplication::screenAt(m_at);
    if (!scr)
        scr = QGuiApplication::primaryScreen();
    const QRect avail = scr ? scr->availableGeometry() : QRect(0, 0, 1280, 800);
    const int rowH = m_delegate->rowHeight();
    QPoint at = m_anchor ? m_anchor->mapToGlobal(QPoint(0, m_anchor->height() + 4)) : m_at;
    int curListH = m_listWant;
    auto fit = [this, &curListH](int listH) {
        curListH = listH;
        m_list->setFixedHeight(listH);
        layout()->invalidate();
        layout()->activate();
        resize(width(), layout()->totalSizeHint().height());
    };
    fit(m_listWant);
    if (at.y() + height() > avail.bottom() - 8)
        fit(std::max(std::min(rowH * kMinRows, m_listWant), m_listWant - (at.y() + height() - (avail.bottom() - 8))));
    if (height() > avail.height() - 16) // a very small screen
        fit(std::max(rowH, curListH - (height() - (avail.height() - 16))));
    at.setX(std::clamp(at.x(), avail.left() + 8, std::max(avail.left() + 8, avail.right() - width() - 8)));
    at.setY(std::max(avail.top(), std::min(at.y(), avail.bottom() - height())));
    move(at);
}
