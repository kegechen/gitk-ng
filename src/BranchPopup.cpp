#include "BranchPopup.h"

#include "Fuzzy.h"
#include "Theme.h"

#include <QAbstractListModel>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QUrl>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QProcess>
#include <QScreen>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QToolButton>
#include <QToolTip>
#include <QVBoxLayout>
#include <algorithm>
#include <vector>

namespace {

enum RowKind : quint8 { RowHeader, RowBranch, RowWorktree, RowDetached, RowEmpty };

struct Row {
    RowKind kind = RowBranch;
    int entry = -1;    // RowBranch: index into the entries; RowWorktree: into the work trees
    QString text;      // other kinds
    QVector<int> hits; // matched character positions in the branch name
};

using RowButton = BranchPopup::RowButton;

constexpr ushort kCheckGlyph = 0xE73E;  // Segoe Fluent Icons / MDL2 "CheckMark"
constexpr ushort kDeleteGlyph = 0xE74D; // "Delete" (trash can)
constexpr ushort kViewGlyph = 0xE890;   // "View" (eye)
constexpr ushort kFolderGlyph = 0xE8B7; // "Folder"
constexpr ushort kCloseGlyph = 0xE711;  // "Cancel"
constexpr int kButtonW = 26;

// Row button `slot` (0: rightmost) of a row (row rect as the view reports it).
QRect rowButtonRect(const QRect& row, int slot)
{
    return QRect(row.right() - 2 - 6 - kButtonW + 1 - slot * (kButtonW + 2), row.top() + 3, kButtonW, row.height() - 6);
}

} // namespace

QString worktreeName(const WorktreeEntry& w)
{
    const QString p = QDir::cleanPath(w.path);
    const qsizetype slash = p.lastIndexOf(QLatin1Char('/'));
    return slash >= 0 && slash + 1 < p.size() ? p.mid(slash + 1) : p;
}

QString worktreeInfo(const WorktreeEntry& w)
{
    QStringList s;
    if (w.bare)
        s << QStringLiteral("裸仓库");
    else if (w.branch.isEmpty())
        s << QStringLiteral("分离 HEAD @ %1").arg(w.head.left(8));
    else
        s << w.branch;
    if (w.locked)
        s << QStringLiteral("已锁定");
    if (w.prunable)
        s << QStringLiteral("目录已不存在");
    return s.join(QStringLiteral("  "));
}

// ---------------------------------------------------------------------------

class BranchListModel : public QAbstractListModel {
public:
    using QAbstractListModel::QAbstractListModel;

    std::vector<Row> rows;
    QVector<BranchEntry> entries;
    QVector<WorktreeEntry> worktrees;

    int rowCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : int(rows.size()); }
    QVariant data(const QModelIndex& index, int role) const override
    {
        if (!index.isValid())
            return {};
        const Row& r = rows[size_t(index.row())];
        if (role == Qt::ToolTipRole) {
            if (r.kind == RowBranch)
                return entries[r.entry].tip;
            if (r.kind == RowWorktree) {
                const WorktreeEntry& w = worktrees[r.entry];
                QString tip = QDir::toNativeSeparators(w.path) + QLatin1Char('\n') + worktreeInfo(w);
                tip += w.current ? QStringLiteral("\n当前窗口打开的就是这个工作树") : QStringLiteral("\n点击在新窗口中打开");
                return tip;
            }
        }
        if (role == Qt::DisplayRole || role == Qt::AccessibleTextRole) { // painting is custom; for a11y / tests
            if (r.kind == RowBranch)
                return entries[r.entry].name;
            if (r.kind == RowWorktree)
                return worktrees[r.entry].path;
            return r.text;
        }
        return {};
    }
    Qt::ItemFlags flags(const QModelIndex& index) const override
    {
        if (index.isValid() && (rows[size_t(index.row())].kind == RowBranch || rows[size_t(index.row())].kind == RowWorktree))
            return Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        return Qt::NoItemFlags;
    }
    void setRows(std::vector<Row> r)
    {
        beginResetModel();
        rows = std::move(r);
        endResetModel();
    }
};

class BranchRowDelegate : public QStyledItemDelegate {
public:
    BranchRowDelegate(BranchListModel* model, QObject* parent) : QStyledItemDelegate(parent), m_model(model)
    {
        m_font = Theme::uiFont();
        m_bold = m_font;
        m_bold.setWeight(QFont::Bold);
        m_icon = Theme::iconFont(9);
        m_rowH = QFontMetrics(m_font).height() + 11;
    }

    int rowHeight() const { return m_rowH; }
    // the row button under the mouse
    int hoverRow = -1;
    RowButton hoverButton = RowButton::None;

    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex& index) const override
    {
        const Row& r = m_model->rows[size_t(index.row())];
        return QSize(0, r.kind == RowHeader ? m_rowH - 3 : m_rowH);
    }

    void paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& index) const override
    {
        const Theme& t = Theme::current();
        const Row& row = m_model->rows[size_t(index.row())];
        const QRect r = opt.rect.adjusted(2, 0, -2, 0);
        p->save();
        p->setRenderHint(QPainter::Antialiasing, true);
        switch (row.kind) {
        case RowHeader:
            if (index.row() > 0) {
                p->setPen(t.border);
                p->drawLine(QPointF(r.left() + 6, r.top() + 0.5), QPointF(r.right() - 6, r.top() + 0.5));
            }
            p->setFont(m_font);
            p->setPen(t.dim);
            p->drawText(r.adjusted(10, 2, -8, 0), Qt::AlignVCenter | Qt::AlignLeft, row.text);
            break;
        case RowDetached:
        case RowEmpty:
            if (row.kind == RowDetached) {
                p->setFont(m_icon);
                p->setPen(t.accent);
                p->drawText(QRect(r.left() + 6, r.top(), 16, r.height()), Qt::AlignCenter, QString(QChar(kCheckGlyph)));
            }
            p->setFont(m_font);
            p->setPen(row.kind == RowDetached ? t.text : t.faint);
            p->drawText(QRect(r.left() + 28, r.top(), r.width() - 36, r.height()), Qt::AlignVCenter | Qt::AlignLeft, row.text);
            break;
        case RowBranch:
            paintBranch(p, opt, r, index.row(), row, m_model->entries[row.entry]);
            break;
        case RowWorktree:
            paintWorktree(p, opt, r, m_model->worktrees[row.entry]);
            break;
        }
        p->restore();
    }

private:
    void paintSelection(QPainter* p, const QStyleOptionViewItem& opt, const QRect& r) const
    {
        if (opt.state & QStyle::State_Selected) {
            p->setPen(Qt::NoPen);
            p->setBrush(Theme::current().hover);
            p->drawRoundedRect(QRectF(r).adjusted(0, 1, 0, -1), 4, 4);
        }
    }

    // folder name, then the full path dimmed; the branch on the right
    void paintWorktree(QPainter* p, const QStyleOptionViewItem& opt, const QRect& r, const WorktreeEntry& w) const
    {
        const Theme& t = Theme::current();
        paintSelection(p, opt, r);
        p->setFont(m_icon);
        p->setPen(w.current ? t.accent : t.dim);
        p->drawText(QRect(r.left() + 6, r.top(), 16, r.height()), Qt::AlignCenter, QString(QChar(w.current ? kCheckGlyph : kFolderGlyph)));
        const QFontMetrics fm(m_font);
        const QString info = worktreeInfo(w);
        const int right = r.right() - 10;
        const int iw = fm.horizontalAdvance(info);
        p->setFont(m_font);
        p->setPen(w.prunable ? t.delFg : t.dim);
        p->drawText(QRect(right - iw, r.top(), iw + 1, r.height()), Qt::AlignVCenter | Qt::AlignRight, info);
        const int x0 = r.left() + 28;
        int avail = right - iw - 16 - x0;
        if (avail <= 8)
            return;
        const QFont& nf = w.current ? m_bold : m_font;
        const QFontMetrics fn(nf);
        const QString name = fn.elidedText(worktreeName(w), Qt::ElideMiddle, avail);
        p->setFont(nf);
        p->setPen(w.prunable ? t.faint : t.text);
        p->drawText(QRect(x0, r.top(), avail, r.height()), Qt::AlignVCenter | Qt::AlignLeft, name);
        const int used = fn.horizontalAdvance(name) + 10;
        avail -= used;
        if (avail > 40) {
            p->setFont(m_font);
            p->setPen(t.faint);
            p->drawText(QRect(x0 + used, r.top(), avail, r.height()), Qt::AlignVCenter | Qt::AlignLeft,
                        fm.elidedText(QDir::toNativeSeparators(w.path), Qt::ElideMiddle, avail));
        }
    }

    void paintBranch(QPainter* p, const QStyleOptionViewItem& opt, const QRect& r, int rowIndex, const Row& row,
                     const BranchEntry& e) const
    {
        const Theme& t = Theme::current();
        const bool selected = opt.state & QStyle::State_Selected;
        paintSelection(p, opt, r);
        if (e.current) {
            p->setFont(m_icon);
            p->setPen(t.accent);
            p->drawText(QRect(r.left() + 6, r.top(), 16, r.height()), Qt::AlignCenter, QString(QChar(kCheckGlyph)));
        }
        int right = r.right() - 10;
        if (selected) {
            const QVector<RowButton> buttons = BranchPopup::rowButtons(e);
            for (int slot = 0; slot < buttons.size(); ++slot) {
                const bool del = buttons[slot] == RowButton::Delete;
                const QRect br = rowButtonRect(opt.rect, slot);
                const bool hot = rowIndex == hoverRow && hoverButton == buttons[slot];
                if (hot) {
                    p->setPen(Qt::NoPen);
                    p->setBrush(del ? mix(t.hover, t.delFg, t.dark ? 0.30 : 0.16) : mix(t.hover, t.accent, t.dark ? 0.30 : 0.16));
                    p->drawRoundedRect(QRectF(br), 4, 4);
                }
                p->setFont(m_icon);
                p->setPen(hot ? (del ? t.delFg : t.accent) : t.dim);
                p->drawText(br, Qt::AlignCenter, QString(QChar(del ? kDeleteGlyph : kViewGlyph)));
                right = br.left() - 6;
            }
        }
        const QFontMetrics fm(m_font);
        const int iw = e.info.isEmpty() ? 0 : fm.horizontalAdvance(e.info);
        if (iw) {
            p->setFont(m_font);
            p->setPen(t.dim);
            p->drawText(QRect(right - iw, r.top(), iw + 1, r.height()), Qt::AlignVCenter | Qt::AlignRight, e.info);
        }
        const int x0 = r.left() + 28;
        const int avail = right - (iw ? iw + 16 : 0) - x0;
        if (avail <= 8)
            return;

        // name runs: remote prefix dimmed, matched characters accent + bold
        const QString& s = e.name;
        const int prefix = e.remote ? int(s.indexOf(QLatin1Char('/'))) + 1 : 0;
        std::vector<bool> hit(size_t(s.size()), false);
        for (int k : row.hits)
            if (k >= 0 && k < s.size())
                hit[size_t(k)] = true;
        auto attr = [&](int k) { return hit[size_t(k)] ? 2 : k < prefix ? 1 : 0; };
        const QFont& base = e.current ? m_bold : m_font;
        struct Run {
            int from, len, a;
        };
        std::vector<Run> runs;
        for (int k = 0; k < s.size();) {
            const int a = attr(k);
            int j = k + 1;
            while (j < s.size() && attr(j) == a)
                ++j;
            runs.push_back({k, j - k, a});
            k = j;
        }
        qreal total = 0;
        for (const Run& run : runs)
            total += QFontMetricsF(run.a == 2 ? m_bold : base).horizontalAdvance(s.mid(run.from, run.len));
        const QFontMetricsF fb(base);
        const qreal baseline = r.top() + (r.height() + fb.ascent() - fb.descent()) / 2.0;
        if (total > avail) { // too long: plain, elided in the middle
            p->setFont(base);
            p->setPen(t.text);
            p->drawText(QPointF(x0, baseline), fb.elidedText(s, Qt::ElideMiddle, avail));
            return;
        }
        qreal x = x0;
        for (const Run& run : runs) {
            const QFont& f = run.a == 2 ? m_bold : base;
            const QString part = s.mid(run.from, run.len);
            p->setFont(f);
            p->setPen(run.a == 2 ? t.accent : run.a == 1 ? t.dim : t.text);
            p->drawText(QPointF(x, baseline), part);
            x += QFontMetricsF(f).horizontalAdvance(part);
        }
    }

    BranchListModel* m_model;
    QFont m_font, m_bold, m_icon;
    int m_rowH = 28;
};

// ---------------------------------------------------------------------------

BranchPopup::BranchPopup(QWidget* parent) : QFrame(parent, Qt::Popup)
{
    setObjectName(QStringLiteral("branchPopup"));
    setAttribute(Qt::WA_DeleteOnClose);
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(6, 6, 6, 6);
    v->setSpacing(4);

    m_filter = new QLineEdit(this);
    m_filter->setPlaceholderText(QStringLiteral("筛选分支（模糊匹配：fb 可匹配 feature/bar）"));
    m_filter->setClearButtonEnabled(true);
    m_filter->installEventFilter(this);
    v->addWidget(m_filter);

    m_model = new BranchListModel(this);
    m_list = new QListView(this);
    m_list->setObjectName(QStringLiteral("branchList"));
    m_list->setModel(m_model);
    m_delegate = new BranchRowDelegate(m_model, m_list);
    m_list->setItemDelegate(m_delegate);
    m_list->setMouseTracking(true);
    m_list->setFocusPolicy(Qt::NoFocus);
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_list->setFrameShape(QFrame::NoFrame);
    m_list->setContextMenuPolicy(Qt::CustomContextMenu);
    m_list->viewport()->installEventFilter(this);
    v->addWidget(m_list, 1);

    // confirmation / result strip (hidden until needed)
    m_prompt = new QFrame(this);
    m_prompt->setObjectName(QStringLiteral("popupPrompt"));
    auto* ph = new QHBoxLayout(m_prompt);
    ph->setContentsMargins(10, 5, 5, 5);
    ph->setSpacing(4);
    m_promptText = new QLabel(m_prompt);
    QSizePolicy wrapPolicy(QSizePolicy::Ignored, QSizePolicy::Preferred); // wraps, never widens the popup
    wrapPolicy.setHeightForWidth(true);
    m_promptText->setSizePolicy(wrapPolicy);
    m_promptText->setTextFormat(Qt::RichText);
    m_promptText->setWordWrap(true);
    ph->addWidget(m_promptText, 1);
    m_promptAction = new QToolButton(m_prompt);
    m_promptAction->setObjectName(QStringLiteral("promptAction"));
    m_promptClose = new QToolButton(m_prompt);
    m_promptClose->setObjectName(QStringLiteral("promptClose"));
    for (QToolButton* b : {m_promptAction, m_promptClose}) {
        b->setFocusPolicy(Qt::NoFocus);
        ph->addWidget(b, 0, Qt::AlignVCenter);
    }
    m_prompt->hide();
    v->addWidget(m_prompt);

    auto* sep = new QFrame(this);
    sep->setObjectName(QStringLiteral("popupSep"));
    sep->setFixedHeight(1);
    v->addWidget(sep);

    auto* foot = new QHBoxLayout;
    foot->setContentsMargins(0, 0, 0, 0);
    foot->setSpacing(2);
    m_newBtn = new QToolButton(this);
    m_newBtn->setText(QStringLiteral("新建分支…"));
    m_newBtn->setToolTip(QStringLiteral("基于当前 HEAD 新建分支并检出"));
    m_pullBtn = new QToolButton(this);
    m_pullBtn->setText(QStringLiteral("更新当前分支"));
    m_pullBtn->setEnabled(false); // until the branches are known
    m_fetchBtn = new QToolButton(this);
    m_fetchBtn->setText(QStringLiteral("获取远程更新"));
    m_fetchBtn->setToolTip(QStringLiteral("git fetch --all --prune\n只更新远程跟踪分支（origin/…），不改动本地分支；"
                                          "要把当前分支更新到最新，用“更新当前分支”\n在后台运行，不影响继续浏览；可随时取消"));
    m_treesBtn = new QToolButton(this);
    m_treesBtn->setToolTip(QStringLiteral("本仓库的工作树（git worktree）：跳到列表里的工作树分组"));
    m_treesBtn->hide(); // only with linked work trees
    for (QToolButton* b : {m_newBtn, m_pullBtn, m_fetchBtn, m_treesBtn}) {
        b->setAutoRaise(true);
        b->setFocusPolicy(Qt::NoFocus);
        foot->addWidget(b);
    }
    m_fetchLabel = new QLabel(this);
    m_fetchLabel->setObjectName(QStringLiteral("dimLabel"));
    m_fetchLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_fetchLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred); // long progress text must not widen the popup
    foot->addWidget(m_fetchLabel, 1);
    foot->addSpacing(4);
    v->addLayout(foot);

    connect(m_filter, &QLineEdit::textChanged, this, &BranchPopup::refilter);
    connect(m_list, &QListView::entered, this, [this](const QModelIndex& i) {
        if (i.isValid() && selectable(i.row()))
            m_list->setCurrentIndex(i);
    });
    connect(m_list, &QListView::clicked, this, &BranchPopup::activate);
    connect(m_list, &QListView::customContextMenuRequested, this, &BranchPopup::showRowMenu);
    connect(m_promptAction, &QToolButton::clicked, this, [this] {
        const std::function<void()> fn = std::move(m_promptFn); // it may show the next prompt
        hidePrompt();
        if (fn)
            fn();
    });
    connect(m_promptClose, &QToolButton::clicked, this, &BranchPopup::hidePrompt);
    connect(m_newBtn, &QToolButton::clicked, this, [this] {
        close(); // deleted later: emitting afterwards is safe
        emit newBranchRequested();
    });
    connect(m_pullBtn, &QToolButton::clicked, this, &BranchPopup::pullClicked);
    connect(m_fetchBtn, &QToolButton::clicked, this, &BranchPopup::fetchClicked);
    connect(m_treesBtn, &QToolButton::clicked, this, &BranchPopup::showWorktrees);
}

void BranchPopup::showWorktrees()
{
    if (!m_filter->text().isEmpty())
        m_filter->clear(); // refilters: every work tree shows again
    int header = -1, first = -1;
    for (int r = 0; r < int(m_model->rows.size()); ++r) {
        const Row& row = m_model->rows[size_t(r)];
        if (row.kind != RowWorktree)
            continue;
        if (header < 0)
            header = r - 1;
        if (!m_model->worktrees[row.entry].current) {
            first = r;
            break;
        }
    }
    if (first < 0)
        return;
    m_list->setCurrentIndex(m_model->index(first));
    m_list->scrollTo(m_model->index(std::max(header, 0)), QAbstractItemView::PositionAtTop);
    m_filter->setFocus();
}

void BranchPopup::setBranches(const QVector<BranchEntry>& locals, const QVector<BranchEntry>& remotes, const QString& detached,
                              const QVector<WorktreeEntry>& worktrees)
{
    m_model->entries = locals + remotes;
    m_model->worktrees = worktrees;
    m_localCount = int(locals.size());
    m_detached = detached;
    m_treesBtn->setText(QStringLiteral("工作树 · %1").arg(worktrees.size()));
    m_treesBtn->setVisible(worktrees.size() > 1);
    refilter();
    if (isVisible()) {
        updateDesiredListHeight();
        fitToScreen();
    }
}

void BranchPopup::setRemoteState(RemoteOp busy, const QString& text, const QString& tip, bool cancellable)
{
    m_busy = busy;
    m_cancellable = cancellable;
    updateRemoteButtons();
    m_fetchLabel->setText(text);
    m_fetchLabel->setToolTip(tip);
}

void BranchPopup::setPullTarget(bool enabled, const QString& tip)
{
    m_canPull = enabled;
    m_pullBtn->setToolTip(tip);
    updateRemoteButtons();
}

void BranchPopup::updateRemoteButtons()
{
    m_fetchBtn->setText(m_busy == RemoteOp::Fetch ? QStringLiteral("取消获取") : QStringLiteral("获取远程更新"));
    m_pullBtn->setText(m_busy == RemoteOp::Pull ? QStringLiteral("取消更新") : QStringLiteral("更新当前分支"));
    m_fetchBtn->setEnabled(m_busy == RemoteOp::None || (m_busy == RemoteOp::Fetch && m_cancellable));
    m_pullBtn->setEnabled(m_busy == RemoteOp::Pull ? m_cancellable : m_busy == RemoteOp::None && m_canPull);
}

bool BranchPopup::selectable(int row) const
{
    if (row < 0 || row >= int(m_model->rows.size()))
        return false;
    const RowKind k = m_model->rows[size_t(row)].kind;
    return k == RowBranch || k == RowWorktree;
}

const BranchEntry* BranchPopup::entryAt(const QModelIndex& index) const
{
    if (!index.isValid() || index.model() != m_model || index.row() >= int(m_model->rows.size()))
        return nullptr;
    const Row& r = m_model->rows[size_t(index.row())];
    return r.kind == RowBranch ? &m_model->entries[r.entry] : nullptr;
}

const WorktreeEntry* BranchPopup::worktreeAt(const QModelIndex& index) const
{
    if (!index.isValid() || index.model() != m_model || index.row() >= int(m_model->rows.size()))
        return nullptr;
    const Row& r = m_model->rows[size_t(index.row())];
    return r.kind == RowWorktree ? &m_model->worktrees[r.entry] : nullptr;
}

QVector<BranchPopup::RowButton> BranchPopup::rowButtons(const BranchEntry& b)
{
    QVector<RowButton> out;
    if (deleteBlocker(b).isEmpty())
        out << RowButton::Delete;
    if (b.remote || !b.current) // previewing the checked-out branch shows nothing new
        out << RowButton::Preview;
    return out;
}

QString BranchPopup::deleteBlocker(const BranchEntry& b)
{
    if (b.remote)
        return QStringLiteral("远程分支不在这里删除");
    if (b.current)
        return QStringLiteral("不能删除当前所在的分支 %1，请先切换到其他分支").arg(b.name);
    if (!b.otherWorktree.isEmpty())
        return QStringLiteral("分支 %1 已在另一个工作树中检出（%2），不能删除")
            .arg(b.name, QDir::toNativeSeparators(b.otherWorktree));
    return {};
}

BranchPopup::RowButton BranchPopup::buttonAt(const QPoint& viewportPos, QModelIndex* index) const
{
    const QModelIndex idx = m_list->indexAt(viewportPos);
    const BranchEntry* e = entryAt(idx);
    if (!e || idx != m_list->currentIndex())
        return RowButton::None;
    const QVector<RowButton> buttons = rowButtons(*e);
    const QRect row = m_list->visualRect(idx);
    for (int slot = 0; slot < buttons.size(); ++slot) {
        if (rowButtonRect(row, slot).contains(viewportPos)) {
            if (index)
                *index = idx;
            return buttons[slot];
        }
    }
    return RowButton::None;
}

void BranchPopup::requestPreview(const QModelIndex& index)
{
    const BranchEntry* e = entryAt(index);
    if (e)
        requestPreview(*e);
}

void BranchPopup::requestPreview(const BranchEntry& b)
{
    const BranchEntry copy = b;
    close(); // deleted later: emitting afterwards is safe
    emit previewRequested(copy);
}

void BranchPopup::requestCompare(const BranchEntry& b, bool pickOther)
{
    close(); // deleted later: emitting afterwards is safe
    emit compareRequested(b, pickOther);
}

void BranchPopup::openWorktree(const WorktreeEntry& wt)
{
    if (wt.current) {
        showPrompt(QStringLiteral("当前窗口打开的就是这个工作树。"));
        return;
    }
    if (wt.prunable) {
        showPrompt(QStringLiteral("工作树目录 %1 已不存在，可以用 <code>git worktree prune</code> 清理这条记录。")
                       .arg(QDir::toNativeSeparators(wt.path).toHtmlEscaped()),
                   {}, {}, true);
        return;
    }
    const QString path = wt.path;
    close();
    emit worktreeChosen(path);
}

void BranchPopup::requestDelete(const QModelIndex& index)
{
    const BranchEntry* e = entryAt(index);
    if (e)
        requestDelete(*e);
}

void BranchPopup::requestDelete(const BranchEntry& e)
{
    if (e.remote)
        return;
    if (const QString why = deleteBlocker(e); !why.isEmpty()) {
        showPrompt(why.toHtmlEscaped());
        return;
    }
    const BranchEntry b = e;
    emit deleteRequested(b);
}

void BranchPopup::showRowMenu(const QPoint& pos)
{
    if (QMenu* menu = rowMenu(pos))
        menu->popup(m_list->viewport()->mapToGlobal(pos));
}

QMenu* BranchPopup::rowMenu(const QPoint& pos)
{
    const QModelIndex idx = m_list->indexAt(pos);
    const BranchEntry* e = entryAt(idx);
    const WorktreeEntry* wt = worktreeAt(idx);
    if (!e && !wt)
        return nullptr;
    m_list->setCurrentIndex(idx);
    auto* menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    if (wt) {
        const WorktreeEntry w = *wt;
        const QString native = QDir::toNativeSeparators(w.path);
        QAction* open = menu->addAction(w.current ? QStringLiteral("已在当前窗口打开") : QStringLiteral("在新窗口中打开"), this,
                                        [this, w] { openWorktree(w); });
        open->setObjectName(QStringLiteral("openWorktree"));
        open->setEnabled(!w.current && !w.prunable);
        menu->addAction(QStringLiteral("在资源管理器中打开"), this, [path = w.path] {
            QDesktopServices::openUrl(QUrl::fromLocalFile(path));
        })->setEnabled(!w.prunable);
        menu->addAction(QStringLiteral("复制路径"), this, [native] { QGuiApplication::clipboard()->setText(native); });
        return menu;
    }
    const BranchEntry b = *e;
    QString switchText;
    if (!b.otherWorktree.isEmpty())
        switchText = QStringLiteral("打开它所在的工作树");
    else if (!b.remote)
        switchText = b.current ? QStringLiteral("已是当前分支") : QStringLiteral("切换到此分支");
    else
        switchText = b.hasLocal ? QStringLiteral("切换到本地分支 %1").arg(b.name.section(QLatin1Char('/'), 1))
                                : QStringLiteral("检出为本地跟踪分支");
    QAction* sw = !b.otherWorktree.isEmpty()
                      ? menu->addAction(switchText, this,
                                        [this, path = b.otherWorktree] {
                                            close();
                                            emit worktreeChosen(path);
                                        })
                      : menu->addAction(switchText, this, [this, b] { activateBranch(b); });
    sw->setObjectName(QStringLiteral("switchBranch"));
    sw->setEnabled(!b.current);
    QAction* pv = menu->addAction(QStringLiteral("预览提交历史（不切换）\tCtrl+Enter"), this,
                                  [this, b] { requestPreview(b); });
    pv->setObjectName(QStringLiteral("previewBranch"));
    pv->setEnabled(rowButtons(b).contains(RowButton::Preview));
    // the branch is the old side, the other one the new side (as "与 HEAD 比较" of a commit)
    QAction* cmpHere = menu->addAction(m_detached.isEmpty() ? QStringLiteral("与当前分支比较") : QStringLiteral("与当前 HEAD 比较"), this,
                                       [this, b] { requestCompare(b, false); });
    cmpHere->setObjectName(QStringLiteral("compareCurrent"));
    cmpHere->setEnabled(!b.current); // itself
    QAction* cmpOther = menu->addAction(QStringLiteral("与其他分支比较…"), this, [this, b] { requestCompare(b, true); });
    cmpOther->setObjectName(QStringLiteral("compareOther"));
    cmpOther->setEnabled(m_model->entries.size() > 1); // a lone branch has no other
    menu->addAction(QStringLiteral("复制分支名"), this, [b] { QGuiApplication::clipboard()->setText(b.name); });
    if (!b.remote) {
        menu->addSeparator();
        QString delText = QStringLiteral("删除分支…\tDelete");
        if (b.current)
            delText = QStringLiteral("删除分支（当前分支不能删除）");
        else if (!b.otherWorktree.isEmpty())
            delText = QStringLiteral("删除分支（已在其他工作树检出）");
        QAction* del = menu->addAction(delText, this, [this, b] { requestDelete(b); });
        del->setObjectName(QStringLiteral("deleteBranch"));
        del->setEnabled(deleteBlocker(b).isEmpty());
    }
    return menu;
}

void BranchPopup::showPrompt(const QString& text, const QString& actionText, std::function<void()> action, bool danger)
{
    m_promptFn = std::move(action);
    const bool act = bool(m_promptFn);
    m_promptText->setText(text);
    m_promptAction->setText(actionText.isEmpty() ? QStringLiteral("确定") : actionText);
    m_promptAction->setToolTip(act ? QStringLiteral("回车") : QString());
    m_promptAction->setVisible(act);
    // a confirmation gets a "cancel" button; messages (also those offering an undo) a close glyph
    const bool confirmation = act && danger;
    m_promptClose->setFont(confirmation ? font() : Theme::iconFont(8));
    m_promptClose->setText(confirmation ? QStringLiteral("取消") : QString(QChar(kCloseGlyph)));
    m_promptClose->setToolTip(QStringLiteral("Esc"));
    for (QWidget* w : {static_cast<QWidget*>(m_prompt), static_cast<QWidget*>(m_promptAction)}) {
        w->setProperty("danger", danger);
        w->style()->unpolish(w);
        w->style()->polish(w);
    }
    m_prompt->show();
    if (isVisible()) {
        fitToScreen();
        m_filter->setFocus(Qt::PopupFocusReason);
    }
}

void BranchPopup::hidePrompt()
{
    m_promptFn = {};
    if (m_prompt->isHidden())
        return;
    m_prompt->hide();
    if (isVisible())
        fitToScreen();
}

void BranchPopup::refilter()
{
    const QStringList tokens = m_filter->text().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    struct Hit {
        int entry, score;
        QVector<int> hits;
    };
    auto collect = [&](int from, int to) {
        std::vector<Hit> out;
        for (int k = from; k < to; ++k) {
            Hit h{k, 0, {}};
            if (!tokens.isEmpty() && (h.score = fuzzyMatch(tokens, m_model->entries[k].name, &h.hits)) < 0)
                continue;
            out.push_back(std::move(h));
        }
        if (!tokens.isEmpty()) // best match first; the list order (most recent commit first) breaks ties
            std::stable_sort(out.begin(), out.end(), [](const Hit& a, const Hit& b) { return a.score > b.score; });
        return out;
    };
    const int total = int(m_model->entries.size());
    std::vector<Hit> local = collect(0, m_localCount);
    std::vector<Hit> remote = collect(m_localCount, total);
    const int remoteCount = total - m_localCount;
    auto count = [&](size_t shown, int all) {
        return tokens.isEmpty() ? QString::number(all) : QStringLiteral("%1 / %2").arg(shown).arg(all);
    };

    std::vector<Row> rows;
    if (tokens.isEmpty() || !local.empty()) {
        rows.push_back({RowHeader, -1, QStringLiteral("本地分支 · %1").arg(count(local.size(), m_localCount)), {}});
        if (tokens.isEmpty() && !m_detached.isEmpty())
            rows.push_back({RowDetached, -1, m_detached, {}});
        for (Hit& h : local)
            rows.push_back({RowBranch, h.entry, QString(), std::move(h.hits)});
    }
    // work trees: only when there are linked ones; matched by folder name and branch
    std::vector<int> trees;
    const int treeCount = int(m_model->worktrees.size());
    if (treeCount > 1) {
        for (int k = 0; k < treeCount; ++k) {
            const WorktreeEntry& w = m_model->worktrees[k];
            QVector<int> ignored;
            if (tokens.isEmpty() || fuzzyMatch(tokens, worktreeName(w) + QLatin1Char(' ') + w.branch, &ignored) >= 0)
                trees.push_back(k);
        }
    }
    if (!trees.empty()) {
        rows.push_back({RowHeader, -1, QStringLiteral("工作树 · %1（点击在新窗口中打开）").arg(count(trees.size(), treeCount)), {}});
        for (int k : trees)
            rows.push_back({RowWorktree, k, QString(), {}});
    }
    if (!remote.empty()) {
        rows.push_back({RowHeader, -1, QStringLiteral("远程分支 · %1（选中后检出为本地跟踪分支，无需联网）").arg(count(remote.size(), remoteCount)), {}});
        for (Hit& h : remote)
            rows.push_back({RowBranch, h.entry, QString(), std::move(h.hits)});
    }
    if (!tokens.isEmpty() && local.empty() && remote.empty() && trees.empty())
        rows.push_back({RowEmpty, -1, QStringLiteral("没有匹配的分支"), {}});
    m_delegate->hoverRow = -1;
    m_delegate->hoverButton = RowButton::None;
    m_model->setRows(std::move(rows));
    m_list->scrollToTop();
    if (!tokens.isEmpty()) // Enter switches to the best match
        moveSelection(1);
}

void BranchPopup::moveSelection(int steps)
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
    const QModelIndex idx = m_model->index(target);
    m_list->setCurrentIndex(idx);
    // keep the group header visible when reaching the top of the list
    bool firstOfList = true;
    for (int k = 0; k < target; ++k)
        firstOfList = firstOfList && !selectable(k);
    if (firstOfList)
        m_list->scrollToTop();
    else
        m_list->scrollTo(idx);
}

void BranchPopup::activate(const QModelIndex& index)
{
    if (const WorktreeEntry* wt = worktreeAt(index)) {
        openWorktree(*wt);
        return;
    }
    const BranchEntry* entry = entryAt(index);
    if (entry)
        activateBranch(*entry);
}

void BranchPopup::activateBranch(const BranchEntry& entry)
{
    const BranchEntry e = entry;
    if (!e.otherWorktree.isEmpty()) {
        // git refuses to check out a branch that another work tree has checked out
        const QString local = e.remote ? e.name.section(QLatin1Char('/'), 1) : e.name;
        const QString path = e.otherWorktree;
        // the folder name only: a long path does not wrap well in the strip, and the work tree
        // group of the list shows it
        showPrompt(QStringLiteral("%1分支 <b>%2</b> 已在工作树 <b>%3</b> 中检出，不能在这里再检出一次。"
                                  "可以打开那个工作树，或按 Ctrl+Enter 只预览它的提交。")
                       .arg(e.remote ? QStringLiteral("对应的本地") : QString(), local.toHtmlEscaped(),
                            QFileInfo(path).fileName().toHtmlEscaped()),
                   QStringLiteral("打开该工作树"), [this, path] {
                       close();
                       emit worktreeChosen(path);
                   });
        return;
    }
    close(); // deleted later: emitting afterwards is safe, even if the slot opens a dialog
    emit branchChosen(e);
}

bool BranchPopup::eventFilter(QObject* o, QEvent* e)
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
            if (ke->modifiers() & Qt::ControlModifier) { // preview without switching
                if (!m_list->currentIndex().isValid())
                    moveSelection(1);
                if (const BranchEntry* b = entryAt(m_list->currentIndex()); b && rowButtons(*b).contains(RowButton::Preview))
                    requestPreview(m_list->currentIndex());
                return true;
            }
            if (m_prompt->isVisible() && m_promptFn) { // the strip's action has the keyboard
                m_promptAction->click();
                return true;
            }
            if (!m_list->currentIndex().isValid())
                moveSelection(1);
            activate(m_list->currentIndex());
            return true;
        case Qt::Key_Delete:
            // only when the filter has nothing to delete forward
            if (ke->modifiers() == Qt::NoModifier && !m_filter->hasSelectedText() &&
                m_filter->cursorPosition() == m_filter->text().size() && entryAt(m_list->currentIndex())) {
                requestDelete(m_list->currentIndex());
                return true;
            }
            break;
        case Qt::Key_Escape:
            if (m_prompt->isVisible())
                hidePrompt();
            else if (!m_filter->text().isEmpty())
                m_filter->clear();
            else
                close();
            return true;
        default: break;
        }
    } else if (o == m_list->viewport()) {
        auto setHot = [this](int row, RowButton b) {
            if (m_delegate->hoverRow != row || m_delegate->hoverButton != b) {
                m_delegate->hoverRow = row;
                m_delegate->hoverButton = b;
                m_list->viewport()->update();
            }
        };
        switch (e->type()) {
        case QEvent::MouseMove: {
            // the hovered row is the selected one, also after the keyboard moved the selection away
            const QPoint pos = static_cast<QMouseEvent*>(e)->position().toPoint();
            const QModelIndex idx = m_list->indexAt(pos);
            if (idx.isValid() && selectable(idx.row()) && idx != m_list->currentIndex())
                m_list->setCurrentIndex(idx);
            const RowButton b = buttonAt(pos);
            setHot(b == RowButton::None ? -1 : idx.row(), b);
            break;
        }
        case QEvent::Leave: setHot(-1, RowButton::None); break;
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonDblClick: {
            auto* me = static_cast<QMouseEvent*>(e);
            QModelIndex idx;
            const RowButton b = me->button() == Qt::LeftButton ? buttonAt(me->position().toPoint(), &idx) : RowButton::None;
            if (b != RowButton::None) {
                m_eatRelease = true; // no "clicked": that would switch to the branch
                if (e->type() == QEvent::MouseButtonPress) {
                    if (b == RowButton::Delete)
                        requestDelete(idx);
                    else
                        requestPreview(idx);
                }
                return true;
            }
            break;
        }
        case QEvent::MouseButtonRelease:
            if (m_eatRelease) {
                m_eatRelease = false;
                return true;
            }
            break;
        case QEvent::ToolTip: {
            auto* he = static_cast<QHelpEvent*>(e);
            QModelIndex idx;
            const RowButton b = buttonAt(he->pos(), &idx);
            if (b != RowButton::None) {
                const BranchEntry* entry = entryAt(idx);
                const int slot = int(rowButtons(*entry).indexOf(b));
                const QString text = b == RowButton::Delete
                                         ? QStringLiteral("删除分支 %1（Delete）").arg(entry->name)
                                         : QStringLiteral("预览 %1 的提交历史，不切换分支（Ctrl+Enter）").arg(entry->name);
                QToolTip::showText(he->globalPos(), text, m_list->viewport(), rowButtonRect(m_list->visualRect(idx), slot));
                return true;
            }
            break;
        }
        default: break;
        }
    }
    return QFrame::eventFilter(o, e);
}

void BranchPopup::keyPressEvent(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Escape) {
        if (m_prompt->isVisible())
            hidePrompt();
        else if (!m_filter->text().isEmpty())
            m_filter->clear();
        else
            close();
        return;
    }
    QFrame::keyPressEvent(e);
}

void BranchPopup::mousePressEvent(QMouseEvent* e)
{
    // A click on the branch chip closes the popup; don't let the replayed press reopen it.
    if (m_anchor && !rect().contains(e->position().toPoint())) {
        const QRect chip(m_anchor->mapToGlobal(QPoint(0, 0)), m_anchor->size());
        if (chip.contains(e->globalPosition().toPoint()))
            setAttribute(Qt::WA_NoMouseReplay);
    }
    QFrame::mousePressEvent(e);
}

void BranchPopup::updateDesiredListHeight()
{
    int contentH = 0;
    for (int r = 0; r < m_model->rowCount(); ++r)
        contentH += m_delegate->sizeHint({}, m_model->index(r)).height();
    const int rowH = m_delegate->rowHeight();
    m_listWant = std::min(std::max(contentH, rowH), rowH * 16);
}

void BranchPopup::showBelow(QWidget* anchor)
{
    m_anchor = anchor;
    QScreen* scr = anchor ? anchor->screen() : screen();
    if (!scr)
        scr = QGuiApplication::primaryScreen();
    const QRect avail = scr ? scr->availableGeometry() : QRect(0, 0, 1280, 800);
    const QFontMetrics fm(Theme::uiFont());
    QFont bold = Theme::uiFont();
    bold.setWeight(QFont::Bold);
    const QFontMetrics fb(bold);
    int widest = fm.horizontalAdvance(QStringLiteral("远程分支 · 0000（选中后检出为本地跟踪分支，无需联网）")) + 20;
    for (const BranchEntry& e : std::as_const(m_model->entries)) {
        const int infoW = e.info.isEmpty() ? 0 : fm.horizontalAdvance(e.info) + 16;
        // the selected row also shows its buttons (preview / delete)
        const int buttons = int(rowButtons(e).size()) * (kButtonW + 2) + 6;
        widest = std::max(widest, 28 + fb.horizontalAdvance(e.name) + infoW + buttons + 14);
    }
    for (const WorktreeEntry& wt : std::as_const(m_model->worktrees)) {
        // name, the start of the path, info
        const int pathW = std::min(fm.horizontalAdvance(QDir::toNativeSeparators(wt.path)), 260);
        widest = std::max(widest, 28 + fb.horizontalAdvance(worktreeName(wt)) + 10 + pathW + 16 +
                                      fm.horizontalAdvance(worktreeInfo(wt)) + 10);
    }
    // the footer: its buttons, with room beside them for "上次获取：12 分钟前"
    int footW = fm.horizontalAdvance(QStringLiteral("上次获取：59 分钟前")) + 4 + 12 /*margins*/;
    for (QToolButton* b : {m_newBtn, m_pullBtn, m_fetchBtn, m_treesBtn})
        if (!b->isHidden())
            footW += b->sizeHint().width() + 2;
    const int cap = std::max(1, std::min(760, avail.width() - 16));
    const int w = std::min(std::max(std::max(widest + 12 /*list margins*/ + 12 /*scroll bar*/ + 4, footW), 400), cap);

    // at most ~16 rows; the list scrolls beyond that, and never runs past the screen bottom
    updateDesiredListHeight();
    setFixedWidth(w);
    fitToScreen();
    show();
    m_filter->setFocus(Qt::PopupFocusReason);
}

// Height for the wanted list height plus the message strip; shrinks the list (to 5 rows at
// least) rather than running past the bottom of the screen.
void BranchPopup::fitToScreen()
{
    QScreen* scr = m_anchor ? m_anchor->screen() : screen();
    if (!scr)
        scr = QGuiApplication::primaryScreen();
    const QRect avail = scr ? scr->availableGeometry() : QRect(0, 0, 1280, 800);
    const int rowH = m_delegate->rowHeight();
    QPoint at = m_anchor ? m_anchor->mapToGlobal(QPoint(0, m_anchor->height() + 4)) : pos();
    int curListH = m_listWant;
    auto fit = [this, &curListH](int listH) {
        curListH = listH;
        m_list->setFixedHeight(listH);
        layout()->invalidate();
        layout()->activate();
        const int h = layout()->hasHeightForWidth() ? layout()->totalHeightForWidth(width()) : layout()->totalSizeHint().height();
        resize(width(), h);
    };
    fit(m_listWant);
    if (at.y() + height() > avail.bottom() - 8)
        fit(std::max(std::min(rowH * 5, m_listWant), m_listWant - (at.y() + height() - (avail.bottom() - 8))));
    if (height() > avail.height() - 16)
        fit(std::max(rowH, curListH - (height() - (avail.height() - 16))));
    at.setX(std::clamp(at.x(), avail.left() + 8, std::max(avail.left() + 8, avail.right() - width() - 8)));
    at.setY(std::max(avail.top(), std::min(at.y(), avail.bottom() - height())));
    move(at);
}
