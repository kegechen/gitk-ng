#include "ImageDiff.h"

#include "HexDiff.h"
#include "Theme.h"

#include <QApplication>
#include <QButtonGroup>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QScreen>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>

namespace {

// A scaled copy is kept for pictures drawn smaller than they are, up to this many pixels; a larger
// target (a big picture at 60 %) is drawn from the original: still fast, and smooth enough.
constexpr qint64 kCachePixels = 4'000'000;

QString sizeText(qint64 n)
{
    if (n < 1024)
        return QStringLiteral("%L1 B").arg(n);
    if (n < (1 << 20))
        return QStringLiteral("%1 KB").arg(n / 1024.0, 0, 'f', 1);
    return QStringLiteral("%1 MB").arg(n / 1048576.0, 0, 'f', 1);
}

QString percentText(qreal zoom)
{
    const qreal pct = zoom * 100;
    return QStringLiteral("%1%").arg(pct, 0, 'f', pct < 10 ? 1 : 0);
}

ImagePane makePane(const QString& prefix, const BlobData& d)
{
    ImagePane p;
    p.title = d.label.isEmpty() ? prefix : prefix + QStringLiteral(" · ") + d.label;
    if (!d.present) {
        p.note = QStringLiteral("此版本中没有该文件");
    } else if (!d.error.isEmpty()) {
        p.note = QStringLiteral("无法读取：") + d.error;
    } else if (d.tooLarge) {
        p.note = QStringLiteral("文件超过 %1 MB，没有加载").arg(BlobLoader::kMaxBytes >> 20);
    } else if (d.image.isNull()) {
        p.detail = sizeText(d.data.size());
        p.note = QStringLiteral("无法显示为图片：") + d.imageError;
    } else {
        p.image = d.image;
        p.detail = QStringLiteral("%1 · %2 × %3 · %4").arg(d.format).arg(d.image.width()).arg(d.image.height()).arg(sizeText(d.data.size()));
    }
    return p;
}

// A one-line label that gives way in a tight row: it shows as much of its text as fits.
class ElidedLabel : public QLabel {
public:
    ElidedLabel(Qt::TextElideMode mode, bool bold, QWidget* parent) : QLabel(parent), m_mode(mode)
    {
        if (bold) { // only the weight is set: the family and size still follow the app font (zoom)
            QFont f = font();
            f.setWeight(QFont::Bold);
            setFont(f);
        }
    }
    QSize minimumSizeHint() const override { return {0, QLabel::minimumSizeHint().height()}; }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setPen(palette().windowText().color());
        const QRect r = contentsRect();
        p.drawText(r, int(alignment() & Qt::AlignHorizontal_Mask) | Qt::AlignVCenter,
                   fontMetrics().elidedText(text(), m_mode, r.width()));
    }

private:
    Qt::TextElideMode m_mode;
};

// The mask scaled down so that every differing pixel stays visible: a target pixel is marked when
// any picture pixel under it is, and a mark is made three pixels wide.
QImage poolMask(const QImage& mask, const QSize& target)
{
    QImage out(target, QImage::Format_ARGB32_Premultiplied);
    if (out.isNull() || mask.isNull() || target.isEmpty())
        return QImage();
    out.fill(0);
    const qreal sx = target.width() / qreal(mask.width()), sy = target.height() / qreal(mask.height());
    QRgb mark = 0;
    const int tw = target.width(), th = target.height();
    for (int y = 0; y < mask.height(); ++y) {
        const QRgb* row = reinterpret_cast<const QRgb*>(mask.constScanLine(y));
        QRgb* dst = reinterpret_cast<QRgb*>(out.scanLine(std::min(th - 1, int(y * sy))));
        for (int x = 0; x < mask.width(); ++x)
            if (row[x]) {
                mark = row[x];
                dst[std::min(tw - 1, int(x * sx))] = row[x];
            }
    }
    if (!mark)
        return out;
    QImage fat = out;
    QVector<QRgb*> fatRows(th);
    for (int y = 0; y < th; ++y)
        fatRows[y] = reinterpret_cast<QRgb*>(fat.scanLine(y));
    for (int y = 0; y < th; ++y) {
        const QRgb* row = reinterpret_cast<const QRgb*>(out.constScanLine(y));
        const int y0 = std::max(0, y - 1), y1 = std::min(th - 1, y + 1);
        for (int x = 0; x < tw; ++x) {
            if (!row[x])
                continue;
            const int x0 = std::max(0, x - 1), x1 = std::min(tw - 1, x + 1);
            for (int dy = y0; dy <= y1; ++dy) {
                QRgb* d = fatRows[dy];
                for (int dx = x0; dx <= x1; ++dx)
                    d[dx] = mark;
            }
        }
    }
    return fat;
}

} // namespace

// ---------------------------------------------------------------- diff mask

QImage diffMask(const QImage& a, const QImage& b, qint64* differing)
{
    const QSize box(std::max(a.width(), b.width()), std::max(a.height(), b.height()));
    qint64 count = 0;
    QImage mask;
    if (!box.isEmpty()) {
        // two thin, long pictures make a huge box (20000 × 300 and 300 × 20000: 20000 × 20000):
        // beyond the limit, or when there is no memory for it, there is no mask (-1 differing)
        constexpr qint64 kMaxMaskPixels = 48ll << 20;
        if (qint64(box.width()) * box.height() <= kMaxMaskPixels)
            mask = QImage(box, QImage::Format_ARGB32_Premultiplied);
        if (mask.isNull()) {
            if (differing)
                *differing = -1;
            return mask;
        }
        const QImage A = (a.isNull() || a.format() == QImage::Format_ARGB32) ? a : a.convertToFormat(QImage::Format_ARGB32);
        const QImage B = (b.isNull() || b.format() == QImage::Format_ARGB32) ? b : b.convertToFormat(QImage::Format_ARGB32);
        if ((!a.isNull() && A.isNull()) || (!b.isNull() && B.isNull())) {
            if (differing)
                *differing = -1;
            return QImage();
        }
        const QRgb mark = qPremultiply(qRgba(255, 45, 149, 170));
        for (int y = 0; y < box.height(); ++y) {
            const QRgb* pa = y < A.height() ? reinterpret_cast<const QRgb*>(A.constScanLine(y)) : nullptr;
            const QRgb* pb = y < B.height() ? reinterpret_cast<const QRgb*>(B.constScanLine(y)) : nullptr;
            QRgb* pm = reinterpret_cast<QRgb*>(mask.scanLine(y));
            for (int x = 0; x < box.width(); ++x) {
                bool diff = true; // outside either picture
                if (pa && pb && x < A.width() && x < B.width()) {
                    const QRgb u = pa[x], v = pb[x];
                    diff = u != v && !(qAlpha(u) == 0 && qAlpha(v) == 0);
                }
                pm[x] = diff ? mark : 0;
                count += diff;
            }
        }
    }
    if (differing)
        *differing = count;
    return mask;
}

// ---------------------------------------------------------------- ImageCompare

ImageCompare::ImageCompare(Mode mode, QWidget* parent) : QAbstractScrollArea(parent), m_mode(mode)
{
    setFrameShape(QFrame::NoFrame);
    setFocusPolicy(mode == Viewer ? Qt::StrongFocus : Qt::NoFocus);
    viewport()->setAutoFillBackground(false);
    viewport()->setAttribute(Qt::WA_OpaquePaintEvent);
    setBackgroundRole(QPalette::Base);
    setAutoFillBackground(true);
    if (mode == Preview) {
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        viewport()->setCursor(Qt::PointingHandCursor);
        viewport()->setToolTip(QStringLiteral("双击：在独立窗口中放大对比"));
    }
    refreshMetrics();
}

void ImageCompare::refreshMetrics()
{
    m_ui = Theme::uiFont();
    m_bold = m_ui;
    m_bold.setWeight(QFont::Bold);
    m_captionH = int(std::ceil(QFontMetricsF(m_bold).height() + QFontMetricsF(m_ui).height())) + 16;
    invalidateCaches();
    updateScrollBars();
    viewport()->update();
}

void ImageCompare::invalidateCaches()
{
    m_cache[0] = m_cache[1] = Cache();
    m_maskCache = Cache();
}

void ImageCompare::setPanes(const ImagePane& oldPane, const ImagePane& newPane)
{
    m_panes[0] = oldPane;
    m_panes[1] = newPane;
    m_box = QSize(std::max(oldPane.image.width(), newPane.image.width()), std::max(oldPane.image.height(), newPane.image.height()));
    m_mask = QImage();
    m_fit = true;
    m_zoom = 1;
    invalidateCaches();
    updateScrollBars();
    horizontalScrollBar()->setValue(0);
    verticalScrollBar()->setValue(0);
    viewport()->update();
    emit zoomChanged();
}

void ImageCompare::setMask(const QImage& mask)
{
    m_mask = mask;
    m_maskCache = Cache();
    viewport()->update();
}

void ImageCompare::setMarkDiff(bool on)
{
    m_mark = on;
    viewport()->update();
}

QSize ImageCompare::paneSize(int side) const
{
    const int vw = viewport()->width();
    return QSize(side == 0 ? vw / 2 : vw - vw / 2, std::max(0, viewport()->height() - m_captionH));
}

qreal ImageCompare::fitZoom() const
{
    if (m_box.isEmpty())
        return 1;
    const QSize pane = paneSize(0);
    const qreal availW = std::max(1, pane.width() - 2 * m_pad), availH = std::max(1, pane.height() - 2 * m_pad);
    const qreal z = std::min(availW / m_box.width(), availH / m_box.height()) * devicePixelRatioF();
    return std::clamp(z, kMinZoom, m_mode == Preview ? kPreviewMax : kFitMax);
}

qreal ImageCompare::zoom() const
{
    return m_fit ? fitZoom() : m_zoom;
}

void ImageCompare::fit()
{
    m_fit = true;
    updateScrollBars();
    horizontalScrollBar()->setValue(0);
    verticalScrollBar()->setValue(0);
    viewport()->update();
    emit zoomChanged();
}

QPointF ImageCompare::boxOrigin(const QSize& pane, qreal scale) const
{
    const qreal bw = m_box.width() * scale, bh = m_box.height() * scale;
    const qreal x = bw + 2 * m_pad <= pane.width() ? (pane.width() - bw) / 2 : m_pad - horizontalScrollBar()->value();
    const qreal y = bh + 2 * m_pad <= pane.height() ? (pane.height() - bh) / 2 : m_pad - verticalScrollBar()->value();
    return QPointF(std::floor(x), std::floor(y));
}

void ImageCompare::setZoom(qreal z, const QPoint* anchor)
{
    if (m_mode != Viewer)
        return;
    z = std::clamp(z, kMinZoom, kMaxZoom);
    const qreal dpr = devicePixelRatioF();
    const qreal oldScale = zoom() / dpr, newScale = z / dpr;
    // the picture point under the anchor stays under it
    const QPoint at = anchor ? *anchor : QPoint(viewport()->width() / 4, m_captionH + paneSize(0).height() / 2);
    const int side = at.x() < viewport()->width() / 2 ? 0 : 1;
    const QPointF rel = QPointF(at.x() - (side == 0 ? 0 : viewport()->width() / 2), at.y() - m_captionH);
    const QPointF picPt = (rel - boxOrigin(paneSize(side), oldScale)) / oldScale;
    m_fit = false;
    m_zoom = z;
    updateScrollBars();
    horizontalScrollBar()->setValue(int(std::lround(m_pad - (rel.x() - picPt.x() * newScale))));
    verticalScrollBar()->setValue(int(std::lround(m_pad - (rel.y() - picPt.y() * newScale))));
    viewport()->update();
    emit zoomChanged();
}

void ImageCompare::zoomBy(qreal factor, const QPoint* anchor)
{
    const qreal before = zoom();
    qreal z = before * factor;
    if ((before < 1 && z > 1) || (before > 1 && z < 1)) // passing 100 %: stop there
        z = 1;
    setZoom(z, anchor);
}

void ImageCompare::updateScrollBars()
{
    if (m_mode != Viewer) {
        horizontalScrollBar()->setRange(0, 0);
        verticalScrollBar()->setRange(0, 0);
        return;
    }
    const qreal sc = zoom() / devicePixelRatioF();
    const QSize pane = paneSize(0);
    const int w = int(std::ceil(m_box.width() * sc + 2 * m_pad - pane.width() - 0.5));
    const int h = int(std::ceil(m_box.height() * sc + 2 * m_pad - pane.height() - 0.5));
    horizontalScrollBar()->setRange(0, std::max(0, w));
    verticalScrollBar()->setRange(0, std::max(0, h));
    horizontalScrollBar()->setPageStep(std::max(1, pane.width()));
    verticalScrollBar()->setPageStep(std::max(1, pane.height()));
    horizontalScrollBar()->setSingleStep(40);
    verticalScrollBar()->setSingleStep(40);
    if (!m_panning)
        viewport()->setCursor(w > 0 || h > 0 ? Qt::OpenHandCursor : Qt::ArrowCursor);
}

const QImage& ImageCompare::scaledImage(int side, const QSize& size)
{
    Cache& c = m_cache[side];
    const qreal dpr = devicePixelRatioF();
    if (c.image.isNull() || c.size != size || c.dpr != dpr) {
        QImage s = m_panes[side].image.scaled(QSize(std::max(1, qRound(size.width() * dpr)), std::max(1, qRound(size.height() * dpr))),
                                              Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        s.setDevicePixelRatio(dpr);
        c.size = size;
        c.dpr = dpr;
        c.image = std::move(s);
    }
    return c.image;
}

const QImage& ImageCompare::scaledMask(const QSize& size)
{
    Cache& c = m_maskCache;
    const qreal dpr = devicePixelRatioF();
    if (c.image.isNull() || c.size != size || c.dpr != dpr) {
        QImage s = poolMask(m_mask, QSize(std::max(1, qRound(size.width() * dpr)), std::max(1, qRound(size.height() * dpr))));
        s.setDevicePixelRatio(dpr);
        c.size = size;
        c.dpr = dpr;
        c.image = std::move(s);
    }
    return c.image;
}

void ImageCompare::resizeEvent(QResizeEvent* e)
{
    QAbstractScrollArea::resizeEvent(e);
    updateScrollBars();
    if (m_fit)
        emit zoomChanged();
}

void ImageCompare::scrollContentsBy(int, int)
{
    viewport()->update();
}

void ImageCompare::changeEvent(QEvent* e)
{
    QAbstractScrollArea::changeEvent(e);
    if (e->type() == QEvent::FontChange || e->type() == QEvent::ApplicationFontChange) {
        refreshMetrics();
    } else if (e->type() == QEvent::PaletteChange || e->type() == QEvent::StyleChange) {
        m_checkerValid = false;
        viewport()->update();
    }
}

void ImageCompare::paintCaption(QPainter& p, const QRect& r, const ImagePane& pane)
{
    const Theme& t = Theme::current();
    const QFontMetricsF fb(m_bold), fu(m_ui);
    const QRectF title(r.left() + m_pad, 7, std::max(1, r.width() - 2 * m_pad), fb.height());
    p.setFont(m_bold);
    p.setPen(t.text);
    p.drawText(title, Qt::AlignVCenter | Qt::AlignLeft, fb.elidedText(pane.title, Qt::ElideRight, title.width()));
    const QRectF detail(title.left(), title.bottom() + 1, title.width(), fu.height());
    p.setFont(m_ui);
    p.setPen(t.dim);
    p.drawText(detail, Qt::AlignVCenter | Qt::AlignLeft, fu.elidedText(pane.detail, Qt::ElideRight, detail.width()));
}

void ImageCompare::paintEvent(QPaintEvent*)
{
    QPainter p(viewport());
    const Theme& t = Theme::current();
    const int vw = viewport()->width(), vh = viewport()->height();
    p.fillRect(viewport()->rect(), t.base);
    const qreal dpr = devicePixelRatioF();
    if (m_lastDpr > 0 && !qFuzzyCompare(dpr, m_lastDpr)) {
        m_lastDpr = dpr;
        invalidateCaches();
        QTimer::singleShot(0, this, [this] {
            updateScrollBars();
            if (m_fit)
                emit zoomChanged();
        });
    } else {
        m_lastDpr = dpr;
    }
    const qreal z = zoom();
    const qreal sc = z / dpr;
    const bool shrunk = z < 0.9999;

    for (int side = 0; side < 2; ++side) {
        const ImagePane& pane = m_panes[side];
        const QRect col(side == 0 ? 0 : vw / 2, 0, side == 0 ? vw / 2 : vw - vw / 2, vh);
        paintCaption(p, col, pane);
        const QRect area(col.left(), m_captionH, col.width(), std::max(0, vh - m_captionH));
        p.save();
        p.setClipRect(area);
        if (pane.image.isNull()) {
            p.setFont(m_ui);
            p.setPen(t.dim);
            p.drawText(area.adjusted(m_pad, m_pad, -m_pad, -m_pad), Qt::AlignCenter | Qt::TextWordWrap, pane.note);
            p.restore();
            continue;
        }
        const QPointF o = boxOrigin(area.size(), sc);
        const QPoint topLeft(area.left() + int(o.x()), area.top() + int(o.y()));
        const QSize size(std::max(1, qRound(pane.image.width() * sc)), std::max(1, qRound(pane.image.height() * sc)));
        const QRect dst(topLeft, size);
        const QRect vis = dst.intersected(area);
        if (pane.image.hasAlphaChannel() && !vis.isEmpty()) { // transparency shows as a checker board
            if (!m_checkerValid || m_checkerDark != t.dark) {
                QImage tile(16, 16, QImage::Format_RGB32);
                tile.fill(mix(t.base, t.text, 0.06));
                const QColor dark = mix(t.base, t.text, 0.14);
                QPainter tp(&tile);
                tp.fillRect(0, 8, 8, 8, dark);
                tp.fillRect(8, 0, 8, 8, dark);
                m_checkerBrush = QBrush(tile);
                m_checkerDark = t.dark;
                m_checkerValid = true;
            }
            p.setBrushOrigin(dst.topLeft());
            p.fillRect(vis, m_checkerBrush);
        }
        const qint64 physPixels = qint64(std::max(1, qRound(size.width() * dpr))) * std::max(1, qRound(size.height() * dpr));
        if (shrunk && physPixels <= kCachePixels) {
            p.drawImage(dst.topLeft(), scaledImage(side, size));
        } else if (!vis.isEmpty()) {
            p.setRenderHint(QPainter::SmoothPixmapTransform, shrunk); // magnified: square pixels
            const qreal invX = pane.image.width() / qreal(size.width());
            const qreal invY = pane.image.height() / qreal(size.height());
            const QRectF srcRect((vis.left() - dst.left()) * invX, (vis.top() - dst.top()) * invY,
                                 vis.width() * invX, vis.height() * invY);
            p.drawImage(QRectF(vis), pane.image, srcRect);
        }
        if (m_mark && !m_mask.isNull()) {
            const QSize ms(std::max(1, qRound(m_mask.width() * sc)), std::max(1, qRound(m_mask.height() * sc)));
            const QRect mDst(topLeft, ms);
            const QRect mVis = mDst.intersected(area);
            const qint64 maskPhys = qint64(std::max(1, qRound(ms.width() * dpr))) * std::max(1, qRound(ms.height() * dpr));
            if (shrunk && maskPhys <= kCachePixels) {
                p.drawImage(topLeft, scaledMask(ms));
            } else if (!mVis.isEmpty()) {
                p.setRenderHint(QPainter::SmoothPixmapTransform, false);
                const qreal invX = m_mask.width() / qreal(ms.width());
                const qreal invY = m_mask.height() / qreal(ms.height());
                const QRectF srcRect((mVis.left() - mDst.left()) * invX, (mVis.top() - mDst.top()) * invY,
                                     mVis.width() * invX, mVis.height() * invY);
                p.drawImage(QRectF(mVis), m_mask, srcRect);
            }
        }
        p.setRenderHint(QPainter::SmoothPixmapTransform, false);
        p.setPen(t.border);
        p.setBrush(Qt::NoBrush);
        if (!vis.isEmpty())
            p.drawRect(dst.adjusted(-1, -1, 0, 0).intersected(area.adjusted(-2, -2, 2, 2)));
        p.restore();
    }
    p.setPen(t.border);
    p.drawLine(vw / 2, 0, vw / 2, vh);
    p.drawLine(0, m_captionH - 1, vw, m_captionH - 1);
}

void ImageCompare::wheelEvent(QWheelEvent* e)
{
    const int dy = e->angleDelta().y();
    if (m_mode != Viewer || dy == 0) {
        e->ignore();
        return;
    }
    const QPoint pos = e->position().toPoint();
    zoomBy(std::pow(1.25, dy / 120.0), &pos);
    e->accept();
}

void ImageCompare::mousePressEvent(QMouseEvent* e)
{
    if (m_mode == Viewer && e->button() == Qt::LeftButton) {
        m_panning = true;
        m_lastPos = e->pos();
        viewport()->setCursor(Qt::ClosedHandCursor);
        e->accept();
        return;
    }
    QAbstractScrollArea::mousePressEvent(e);
}

void ImageCompare::mouseMoveEvent(QMouseEvent* e)
{
    if (!m_panning) {
        QAbstractScrollArea::mouseMoveEvent(e);
        return;
    }
    const QPoint d = e->pos() - m_lastPos;
    m_lastPos = e->pos();
    horizontalScrollBar()->setValue(horizontalScrollBar()->value() - d.x());
    verticalScrollBar()->setValue(verticalScrollBar()->value() - d.y());
}

void ImageCompare::mouseReleaseEvent(QMouseEvent* e)
{
    if (m_panning && e->button() == Qt::LeftButton) {
        m_panning = false;
        updateScrollBars(); // the cursor
        return;
    }
    QAbstractScrollArea::mouseReleaseEvent(e);
}

void ImageCompare::mouseDoubleClickEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton) {
        QAbstractScrollArea::mouseDoubleClickEvent(e);
        return;
    }
    if (m_mode == Preview) {
        emit openRequested();
        return;
    }
    const QPoint pos = e->pos();
    if (m_fit || std::abs(zoom() - 1) > 1e-6)
        setZoom(1, &pos);
    else
        fit();
}

void ImageCompare::keyPressEvent(QKeyEvent* e)
{
    if (m_mode == Viewer && !(e->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
        switch (e->key()) {
        case Qt::Key_Plus:
        case Qt::Key_Equal: zoomBy(1.25); return;
        case Qt::Key_Minus: zoomBy(0.8); return;
        case Qt::Key_0: fit(); return;
        case Qt::Key_1: setZoom(1); return;
        default: break;
        }
    }
    QAbstractScrollArea::keyPressEvent(e);
}

// ---------------------------------------------------------------- ImageDiffView

ImageDiffView::ImageDiffView(Mode mode, QWidget* parent)
    : QWidget(parent, mode == Window ? Qt::Window : Qt::Widget), m_mode(mode)
{
    if (mode == Window) {
        setAttribute(Qt::WA_DeleteOnClose);
        setAutoFillBackground(true);
        setBackgroundRole(QPalette::Base);
    }
    buildUi();
    showLoading(QString());
}

QToolButton* ImageDiffView::button(const QString& text, const QString& tip, bool checkable)
{
    auto* b = new QToolButton(this);
    b->setText(text);
    b->setToolTip(tip);
    b->setAutoRaise(true);
    b->setCheckable(checkable);
    b->setFocusPolicy(Qt::NoFocus);
    return b;
}

void ImageDiffView::buildUi()
{
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);

    auto* bar = new QWidget(this);
    bar->setObjectName(QStringLiteral("paneBar"));
    bar->setAttribute(Qt::WA_StyledBackground);
    auto* h = new QHBoxLayout(bar);
    h->setContentsMargins(12, 3, 6, 3);
    h->setSpacing(4);
    m_title = new ElidedLabel(Qt::ElideMiddle, true, bar);
    h->addWidget(m_title, 1);

    m_imageBtn = button(QStringLiteral("图像"), QStringLiteral("并排显示旧、新两个版本的图片"), true);
    m_hexBtn = button(QStringLiteral("十六进制"), QStringLiteral("按字节对比两个版本的文件内容（相同偏移处对齐，只列出不同的行）"), true);
    auto* group = new QButtonGroup(this);
    group->addButton(m_imageBtn);
    group->addButton(m_hexBtn);
    h->addWidget(m_imageBtn);
    h->addWidget(m_hexBtn);

    m_markBtn = button(QStringLiteral("标出差异"), QStringLiteral("把两个版本里颜色不同的像素标成粉红色"), true);
    h->addWidget(m_markBtn);
    if (m_mode == Window) {
        m_fitBtn = button(QStringLiteral("适应窗口"), QStringLiteral("缩放到刚好放进窗口（0）"), true);
        m_actualBtn = button(QStringLiteral("100%"), QStringLiteral("实际大小：一个图片像素对应一个屏幕像素（1）"), true);
        m_zoomOutBtn = button(QStringLiteral("−"), QStringLiteral("缩小（-，或滚轮）"));
        m_zoomInBtn = button(QStringLiteral("+"), QStringLiteral("放大（+，或滚轮）"));
        for (QToolButton* b : {m_fitBtn, m_actualBtn, m_zoomOutBtn, m_zoomInBtn})
            h->addWidget(b);
    } else {
        m_openBtn = button(QStringLiteral("放大对比"), QStringLiteral("在独立窗口中打开，可以缩放、拖动，看清细节（也可以双击图片）"));
        m_closeBtn = button(QStringLiteral("返回差异"), QStringLiteral("回到这次提交的文本差异"));
        h->addWidget(m_openBtn);
        h->addWidget(m_closeBtn);
    }
    v->addWidget(bar);

    auto* infoRow = new QWidget(this);
    auto* ih = new QHBoxLayout(infoRow);
    ih->setContentsMargins(12, 4, 12, 4);
    ih->setSpacing(16);
    m_info = new ElidedLabel(Qt::ElideRight, false, infoRow);
    m_hint = new ElidedLabel(Qt::ElideRight, false, infoRow);
    m_hint->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    ih->addWidget(m_info, 1);
    ih->addWidget(m_hint);
    v->addWidget(infoRow);

    m_stack = new QStackedWidget(this);
    m_compare = new ImageCompare(m_mode == Window ? ImageCompare::Viewer : ImageCompare::Preview, m_stack);
    m_hex = new HexDiffView(m_stack);
    m_message = new QLabel(m_stack);
    m_message->setAlignment(Qt::AlignCenter);
    m_message->setWordWrap(true);
    m_stack->addWidget(m_compare);
    m_stack->addWidget(m_hex);
    m_stack->addWidget(m_message);
    v->addWidget(m_stack, 1);

    // the two are exclusive: a switch either way toggles this one
    connect(m_hexBtn, &QToolButton::toggled, this, [this] {
        if (m_loaded)
            showPage();
    });
    connect(m_markBtn, &QToolButton::toggled, m_compare, &ImageCompare::setMarkDiff);
    connect(m_compare, &ImageCompare::zoomChanged, this, [this] {
        updateControls();
        updateInfo();
    });
    connect(m_compare, &ImageCompare::openRequested, this, &ImageDiffView::openInWindow);
    if (m_mode == Window) {
        connect(m_fitBtn, &QToolButton::clicked, m_compare, &ImageCompare::fit);
        connect(m_actualBtn, &QToolButton::clicked, this, [this] { m_compare->setZoom(1); });
        connect(m_zoomOutBtn, &QToolButton::clicked, this, [this] { m_compare->zoomBy(0.8); });
        connect(m_zoomInBtn, &QToolButton::clicked, this, [this] { m_compare->zoomBy(1.25); });
    } else {
        connect(m_openBtn, &QToolButton::clicked, this, &ImageDiffView::openInWindow);
        connect(m_closeBtn, &QToolButton::clicked, this, &ImageDiffView::closeRequested);
    }
}

void ImageDiffView::showLoading(const QString& path)
{
    showMessage(path, path.isEmpty() ? QString() : QStringLiteral("正在读取 %1 …").arg(path));
}

void ImageDiffView::showMessage(const QString& path, const QString& text)
{
    m_path = path;
    m_loaded = false;
    m_canImages = m_canHex = false;
    m_pair = BlobPair();
    m_hexReady = false;
    m_hex->setData(QByteArray(), QByteArray());
    m_compare->setPanes(ImagePane(), ImagePane());
    m_compare->setMask(QImage());
    m_message->setText(text);
    m_stack->setCurrentWidget(m_message);
    updateTitle();
    updateControls();
    updateInfo();
    if (m_mode == Embedded && m_window && m_window->isVisible())
        m_window->showMessage(path, text);
}

// The same version of the file read again.
static bool sameSide(const BlobData& x, const BlobData& y)
{
    return x.present == y.present && x.tooLarge == y.tooLarge && x.label == y.label && x.error == y.error && x.data == y.data;
}

void ImageDiffView::setContent(const QString& path, const BlobPair& pair)
{
    const bool samePath = m_loaded && path == m_path;
    // read again (the work tree was checked) and nothing changed: the view stays as the user left it
    // (zoom and position of the comparison, the scroll position of the hex dump)
    if (samePath && sameSide(pair.oldSide, m_pair.oldSide) && sameSide(pair.newSide, m_pair.newSide))
        return;
    const bool wasHex = showsHex();
    m_path = path;
    m_pair = pair;
    m_loaded = true;
    m_hexReady = false;
    m_hex->setData(QByteArray(), QByteArray());
    const BlobData &a = pair.oldSide, &b = pair.newSide;
    m_canImages = !a.image.isNull() || !b.image.isNull();
    const auto readable = [](const BlobData& d) { return !d.present || (d.error.isEmpty() && !d.tooLarge); };
    m_canHex = readable(a) && readable(b) && (a.present || b.present);
    m_compare->setPanes(makePane(QStringLiteral("旧"), a), makePane(QStringLiteral("新"), b));
    m_compare->setMask(pair.mask);
    {
        const QSignalBlocker b1(m_markBtn), b2(m_imageBtn), b3(m_hexBtn);
        if (!samePath) // the same file again (refreshed): the choices stay
            m_markBtn->setChecked(false);
        m_compare->setMarkDiff(m_markBtn->isChecked());
        // pictures if there are any; the hex dump when there are none, or when it was showing
        const bool hex = m_canHex && (!m_canImages || (samePath && wasHex));
        m_hexBtn->setChecked(hex);
        m_imageBtn->setChecked(!hex);
    }
    showPage();
    // an open comparison window follows the file shown here
    if (m_mode == Embedded && m_window && m_window->isVisible())
        m_window->setContent(m_path, m_pair);
}

bool ImageDiffView::showsHex() const
{
    return m_stack->currentWidget() == m_hex;
}

void ImageDiffView::setShowHex(bool hex)
{
    if (hex && !m_canHex)
        return;
    if (hex)
        m_hexBtn->setChecked(true);
    else
        m_imageBtn->setChecked(true);
}

// Shows what the buttons ask for, as far as it is possible.
void ImageDiffView::showPage()
{
    QWidget* page = m_message;
    if (m_loaded) {
        if (m_hexBtn->isChecked() && m_canHex) {
            if (!m_hexReady) { // computed when first asked for
                m_hex->setData(m_pair.oldSide.data, m_pair.newSide.data);
                m_hexReady = true;
            }
            page = m_hex;
        } else if (m_canImages) {
            page = m_compare;
        } else {
            QStringList why;
            for (const BlobData* d : {&m_pair.oldSide, &m_pair.newSide}) {
                const QString who = d == &m_pair.oldSide ? QStringLiteral("旧") : QStringLiteral("新");
                if (!d->present)
                    continue;
                if (!d->error.isEmpty())
                    why << QStringLiteral("%1：无法读取（%2）").arg(who, d->error);
                else if (d->tooLarge)
                    why << QStringLiteral("%1：文件超过 %2 MB，没有加载").arg(who).arg(BlobLoader::kMaxBytes >> 20);
                else
                    why << QStringLiteral("%1：%2").arg(who, d->imageError);
            }
            m_message->setText(QStringLiteral("无法显示图片\n\n") + why.join(QLatin1Char('\n')));
        }
    }
    m_stack->setCurrentWidget(page);
    updateTitle();
    updateControls();
    updateInfo();
}

void ImageDiffView::updateTitle()
{
    m_title->setText(m_path);
    m_title->setToolTip(m_path);
    if (m_mode == Window)
        setWindowTitle(m_path.isEmpty() ? QStringLiteral("图片对比") : QStringLiteral("图片对比 — ") + m_path);
}

void ImageDiffView::updateControls()
{
    const bool image = m_stack->currentWidget() == m_compare;
    // "图像" stays available without pictures: it tells why there are none
    m_imageBtn->setEnabled(m_loaded);
    m_hexBtn->setEnabled(m_loaded && m_canHex);
    m_markBtn->setVisible(image);
    const bool tooBig = m_pair.mask.isNull() && m_pair.diffPixels < 0;
    m_markBtn->setEnabled(!m_pair.mask.isNull());
    m_markBtn->setToolTip(!m_pair.mask.isNull() ? QStringLiteral("把两个版本里颜色不同的像素标成粉红色")
                          : tooBig              ? QStringLiteral("图片太大，没有比较像素差异")
                                                : QStringLiteral("两侧都是图片时才能标出差异"));
    if (m_mode == Window) {
        for (QToolButton* b : {m_fitBtn, m_actualBtn, m_zoomOutBtn, m_zoomInBtn})
            b->setVisible(image);
        const QSignalBlocker b1(m_fitBtn), b2(m_actualBtn);
        m_fitBtn->setChecked(m_compare->isFit());
        m_actualBtn->setChecked(!m_compare->isFit() && std::abs(m_compare->zoom() - 1) < 1e-6);
        m_zoomOutBtn->setEnabled(m_compare->zoom() > ImageCompare::kMinZoom + 1e-9);
        m_zoomInBtn->setEnabled(m_compare->zoom() < ImageCompare::kMaxZoom - 1e-9);
    } else {
        m_openBtn->setVisible(m_loaded && m_canImages);
    }
}

void ImageDiffView::updateInfo()
{
    const Theme& t = Theme::current();
    const BlobData &oldSide = m_pair.oldSide, &newSide = m_pair.newSide;
    QString info, hint;
    if (m_loaded && showsHex()) {
        const HexDiff::Result& r = m_hex->result();
        if (r.diffBytes == 0) {
            info = QStringLiteral("两个版本的文件内容完全相同（%L1 字节）").arg(newSide.data.size());
        } else {
            info = QStringLiteral("旧 %L1 字节 → 新 %L2 字节 · %L3 个字节不同，涉及 %L4 行")
                       .arg(oldSide.data.size())
                       .arg(newSide.data.size())
                       .arg(r.diffBytes)
                       .arg(r.diffRows);
        }
        if (r.truncated)
            info += QStringLiteral(" · 只比较了前 %1 MB").arg(HexDiff::kMaxCompare >> 20);
        hint = QStringLiteral("每行 16 字节，- 旧版本，+ 新版本，深色为不同的字节");
    } else if (m_loaded && m_stack->currentWidget() == m_compare) {
        const QImage &a = oldSide.image, &b = newSide.image;
        if (!a.isNull() && !b.isNull()) {
            const qint64 total = qint64(std::max(a.width(), b.width())) * std::max(a.height(), b.height());
            const qint64 n = m_pair.diffPixels;
            if (n < 0) {
                info = QStringLiteral("图片太大，没有比较像素差异");
            } else if (n == 0) {
                info = oldSide.data == newSide.data ? QStringLiteral("两个版本完全相同")
                                                    : QStringLiteral("像素完全相同（文件字节不同：多半只是元数据或压缩方式变了）");
            } else {
                const qreal pct = 100.0 * n / double(total);
                info = QStringLiteral("%L1 个像素不同（%2%）").arg(n).arg(pct, 0, 'f', pct < 0.1 ? 3 : 1);
            }
            if (a.size() != b.size())
                info += QStringLiteral(" · 尺寸 %1 × %2 → %3 × %4").arg(a.width()).arg(a.height()).arg(b.width()).arg(b.height());
        } else if (!oldSide.present && !b.isNull()) {
            info = QStringLiteral("新增的图片");
        } else if (!newSide.present && !a.isNull()) {
            info = QStringLiteral("删除的图片");
        }
        const qreal z = m_compare->zoom();
        if (m_mode == Window) {
            hint = QStringLiteral("缩放 %1 · 滚轮缩放，拖动平移，双击切换适应窗口 / 100%").arg(percentText(z));
        } else {
            const QString scale = z < 0.9999   ? QStringLiteral("已缩小到 %1 · ").arg(percentText(z))
                                  : z > 1.0001 ? QStringLiteral("已放大到 %1 · ").arg(percentText(z))
                                               : QString();
            hint = scale + QStringLiteral("双击图片在独立窗口中放大对比");
        }
    }
    QPalette pal = m_info->palette();
    pal.setColor(QPalette::WindowText, t.dim);
    m_info->setPalette(pal);
    m_hint->setPalette(pal);
    m_info->setText(info);
    m_hint->setText(hint);
    m_info->setToolTip(info); // when it does not fit
    m_hint->setToolTip(hint);
    m_info->parentWidget()->setVisible(!info.isEmpty() || !hint.isEmpty());
}

ImageDiffView* ImageDiffView::openInWindow()
{
    if (!m_loaded || m_mode == Window)
        return nullptr;
    ImageDiffView* w = m_window;
    const bool fresh = !w;
    if (fresh) {
        // owned by the main window: stays above it, closes with it, no taskbar entry of its own
        w = new ImageDiffView(Window, window());
        m_window = w;
    }
    w->setContent(m_path, m_pair);
    w->setShowHex(showsHex());
    if (fresh) {
        QRect avail(0, 0, 1600, 900);
        if (const QScreen* s = window()->screen())
            avail = s->availableGeometry();
        const QSize size = QSize(1280, 860).boundedTo(QSize(int(avail.width() * 0.9), int(avail.height() * 0.9)));
        w->resize(size);
        QRect r(QPoint(), size);
        r.moveCenter(window()->frameGeometry().center());
        r.moveTo(std::clamp(r.x(), avail.left(), std::max(avail.left(), avail.right() - r.width())),
                 std::clamp(r.y(), avail.top(), std::max(avail.top(), avail.bottom() - r.height())));
        w->move(r.topLeft());
        w->winId();
        Theme::applyWindowFrame(w); // dark title bar before the first frame
    }
    if (w->isMinimized())
        w->showNormal();
    else
        w->show();
    w->raise();
    w->activateWindow();
    w->m_compare->setFocus();
    return w;
}

void ImageDiffView::refreshMetrics()
{
    m_compare->refreshMetrics();
    m_hex->refreshMetrics();
    if (m_window)
        m_window->refreshMetrics();
}

void ImageDiffView::changeEvent(QEvent* e)
{
    QWidget::changeEvent(e);
    if ((e->type() == QEvent::PaletteChange || e->type() == QEvent::StyleChange) && m_info) { // (m_info: built)
        updateInfo();
        if (m_mode == Window && testAttribute(Qt::WA_WState_Created))
            Theme::applyWindowFrame(this);
    }
}

void ImageDiffView::keyPressEvent(QKeyEvent* e)
{
    if (m_mode == Window && e->key() == Qt::Key_Escape && e->modifiers() == Qt::NoModifier) {
        close();
        return;
    }
    QWidget::keyPressEvent(e);
}
