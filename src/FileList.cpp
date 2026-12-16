#include "FileList.h"

#include "Theme.h"

#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QMenu>
#include <QPainter>
#include <QProcess>
#include <QUrl>

// ---------------------------------------------------------------- model

int FileListModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : int(m_files.size());
}

static QString statusText(QChar s)
{
    switch (s.unicode()) {
    case 'A': return QStringLiteral("新增");
    case 'D': return QStringLiteral("删除");
    case 'R': return QStringLiteral("重命名");
    case 'C': return QStringLiteral("复制");
    case 'T': return QStringLiteral("类型/模式变更");
    default: return QStringLiteral("修改");
    }
}

QVariant FileListModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || size_t(index.row()) >= m_files.size())
        return {};
    const FileEntry& f = m_files[size_t(index.row())];
    if (role == Qt::DisplayRole)
        return f.path;
    if (role == Qt::ToolTipRole) {
        QString tip = QStringLiteral("<b>%1</b><br>%2").arg(f.path.toHtmlEscaped(), statusText(f.status));
        if (!f.oldPath.isEmpty() && f.oldPath != f.path)
            tip += QStringLiteral("，原路径：") + f.oldPath.toHtmlEscaped();
        if (f.binary)
            tip += QStringLiteral(" · 二进制");
        else
            tip += QStringLiteral(" · +%1 −%2").arg(f.adds).arg(f.dels);
        if (f.line < 0)
            tip += QStringLiteral("<br><i>差异过大未全部显示，点击单独加载此文件</i>");
        return tip;
    }
    return {};
}

void FileListModel::setFiles(std::vector<FileEntry> files)
{
    beginResetModel();
    m_files = std::move(files);
    endResetModel();
}

// ---------------------------------------------------------------- view

FileList::FileList(QWidget* parent) : QListView(parent), m_model(new FileListModel(this))
{
    setModel(m_model);
    setItemDelegate(new FileDelegate(this));
    setFrameShape(QFrame::NoFrame);
    setUniformItemSizes(true);
    setMouseTracking(true);
    viewport()->setAttribute(Qt::WA_Hover);
    setSelectionMode(QAbstractItemView::SingleSelection);
    setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setEditTriggers(QAbstractItemView::NoEditTriggers);
    setTextElideMode(Qt::ElideMiddle);
    connect(selectionModel(), &QItemSelectionModel::currentChanged, this, [this](const QModelIndex& cur) {
        if (!m_syncing && cur.isValid()) {
            m_emittedOnPress = true;
            emit fileActivated(cur.row());
        }
    });
    connect(this, &QListView::clicked, this, [this](const QModelIndex& idx) {
        const bool already = m_emittedOnPress;
        m_emittedOnPress = false;
        if (!already && idx.isValid())
            emit fileActivated(idx.row()); // re-click scrolls back to the file
    });
}

void FileList::setFiles(std::vector<FileEntry> files)
{
    m_syncing = true;
    m_model->setFiles(std::move(files));
    m_syncing = false;
    scrollToTop();
}

void FileList::setCurrentFile(int row)
{
    m_syncing = true;
    if (row < 0 || row >= m_model->count()) {
        selectionModel()->clear();
    } else {
        const QModelIndex idx = m_model->index(row);
        selectionModel()->setCurrentIndex(idx, QItemSelectionModel::ClearAndSelect);
        scrollTo(idx);
    }
    m_syncing = false;
}

void FileList::refreshMetrics()
{
    // uniform item sizes cache the first row's hint: force a relayout
    emit m_model->layoutAboutToBeChanged();
    emit m_model->layoutChanged();
    doItemsLayout();
    viewport()->update();
}

void FileList::changeEvent(QEvent* e)
{
    QListView::changeEvent(e);
    if (e->type() == QEvent::FontChange || e->type() == QEvent::ApplicationFontChange)
        refreshMetrics();
}

void FileList::mousePressEvent(QMouseEvent* e)
{
    m_emittedOnPress = false;
    QListView::mousePressEvent(e);
}

void FileList::contextMenuEvent(QContextMenuEvent* e)
{
    const QModelIndex idx = indexAt(e->pos());
    if (!idx.isValid())
        return;
    const FileEntry f = m_model->at(idx.row());
    const QString abs = m_root.isEmpty() ? f.path : QDir(m_root).absoluteFilePath(f.path);
    QMenu menu(this);
    menu.addAction(QStringLiteral("复制路径"), this, [f] { QApplication::clipboard()->setText(f.path); });
    menu.addAction(QStringLiteral("复制完整路径"), this, [abs] { QApplication::clipboard()->setText(QDir::toNativeSeparators(abs)); });
    menu.addSeparator();
    menu.addAction(QStringLiteral("仅显示涉及此文件的提交"), this, [this, f] { emit historyRequested(f.path); });
    menu.addSeparator();
    QAction* open = menu.addAction(QStringLiteral("用默认程序打开"), this, [abs] { QDesktopServices::openUrl(QUrl::fromLocalFile(abs)); });
    QAction* reveal = menu.addAction(QStringLiteral("在资源管理器中显示"), this, [abs] {
        QProcess::startDetached(QStringLiteral("explorer.exe"), {QStringLiteral("/select,"), QDir::toNativeSeparators(abs)});
    });
    const bool exists = QFileInfo::exists(abs);
    open->setEnabled(exists);
    reveal->setEnabled(exists);
    menu.exec(e->globalPos());
}

// ---------------------------------------------------------------- delegate

QSize FileDelegate::sizeHint(const QStyleOptionViewItem& opt, const QModelIndex&) const
{
    return {160, opt.fontMetrics.height() + 10};
}

void FileDelegate::paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& index) const
{
    if (!index.isValid())
        return;
    const Theme& t = Theme::current();
    const auto* model = static_cast<const FileListModel*>(index.model());
    if (!model || index.row() < 0 || index.row() >= model->count())
        return;
    const FileEntry& f = model->at(index.row());
    const QRect r = opt.rect;
    const bool selected = opt.state & QStyle::State_Selected;
    const bool active = opt.state & QStyle::State_Active;
    const bool hover = opt.state & QStyle::State_MouseOver;

    p->save();
    if (selected)
        p->fillRect(r, active ? t.selection : t.selectionInactive);
    else if (hover)
        p->fillRect(r, t.hover);

    p->setRenderHint(QPainter::Antialiasing, true);
    const QFontMetricsF fm(opt.font);
    const qreal bs = std::round(fm.height() * 0.92);
    const QRectF badge(r.left() + 10, r.top() + (r.height() - bs) / 2.0, bs, bs);
    const QColor sc = t.statusColor(f.status);
    p->setPen(Qt::NoPen);
    p->setBrush(mix(selected ? (active ? t.selection : t.selectionInactive) : t.base, sc, t.dark ? 0.26 : 0.16));
    p->drawRoundedRect(badge, 3.5, 3.5);
    QFont bf = opt.font;
    bf.setPointSizeF(opt.font.pointSizeF() * 0.78);
    bf.setWeight(QFont::Bold);
    p->setFont(bf);
    p->setPen(sc);
    p->drawText(badge, Qt::AlignCenter, QString(f.status));

    // counts
    qreal right = r.right() - 10;
    QFont small = opt.font;
    small.setPointSizeF(opt.font.pointSizeF() * 0.88);
    const QFontMetricsF fs(small);
    p->setFont(small);
    if (f.binary) {
        const QString b = QStringLiteral("bin");
        const qreal w = fs.horizontalAdvance(b);
        p->setPen(t.dim);
        p->drawText(QRectF(right - w, r.top(), w, r.height()), Qt::AlignVCenter | Qt::AlignRight, b);
        right -= w + 8;
    } else if (f.adds || f.dels) {
        const QString del = QStringLiteral("−%1").arg(f.dels);
        const QString add = QStringLiteral("+%1").arg(f.adds);
        const qreal dw = fs.horizontalAdvance(del), aw = fs.horizontalAdvance(add);
        if (f.dels) {
            p->setPen(t.delFg);
            p->drawText(QRectF(right - dw, r.top(), dw, r.height()), Qt::AlignVCenter | Qt::AlignRight, del);
            right -= dw + 6;
        }
        if (f.adds) {
            p->setPen(t.addFg);
            p->drawText(QRectF(right - aw, r.top(), aw, r.height()), Qt::AlignVCenter | Qt::AlignRight, add);
            right -= aw + 6;
        }
        right -= 4;
    }

    // name + directory
    const qreal x = badge.right() + 8;
    qreal avail = right - x;
    const int slash = int(f.path.lastIndexOf(QLatin1Char('/')));
    const QString name = slash >= 0 ? f.path.mid(slash + 1) : f.path;
    const QString dir = slash >= 0 ? f.path.left(slash) : QString();
    p->setFont(opt.font);
    if (avail > 8) {
        const QString en = fm.elidedText(name, Qt::ElideMiddle, avail);
        p->setPen(f.line < 0 ? t.dim : t.text);
        p->drawText(QRectF(x, r.top(), avail, r.height()), Qt::AlignVCenter | Qt::AlignLeft, en);
        const qreal nw = fm.horizontalAdvance(en) + 8;
        avail -= nw;
        if (!dir.isEmpty() && avail > 24) {
            p->setFont(small);
            p->setPen(t.faint);
            p->drawText(QRectF(x + nw, r.top(), avail, r.height()), Qt::AlignVCenter | Qt::AlignLeft,
                        fs.elidedText(dir, Qt::ElideLeft, avail));
        }
    }
    p->restore();
}
