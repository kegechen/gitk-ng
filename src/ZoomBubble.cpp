#include "ZoomBubble.h"

#include "Theme.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QScreen>
#include <QToolButton>
#include <algorithm>

namespace {

QToolButton* bubbleButton(QWidget* parent, const QString& text, const QString& tip)
{
    auto* b = new QToolButton(parent);
    b->setText(text);
    b->setToolTip(tip);
    b->setAutoRaise(true);
    b->setFocusPolicy(Qt::NoFocus);
    b->setCursor(Qt::PointingHandCursor);
    return b;
}

} // namespace

ZoomBubble::ZoomBubble(QWidget* owner)
    : QFrame(owner, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus | Qt::NoDropShadowWindowHint)
{
    setObjectName(QStringLiteral("zoomBubble"));
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_TranslucentBackground); // rounded corners and a soft shadow, painted
    setFocusPolicy(Qt::NoFocus);
    // not zoomed itself: it would grow under the mouse. Set on each child, as a new application
    // font and style sheet reach them past this window's own font.
    QFont f = Theme::uiFont();
    f.setPointSizeF(Theme::kBasePt);
    setFont(f);

    auto* h = new QHBoxLayout(this);
    h->setContentsMargins(14 + kShadow, 7 + kShadow, 8 + kShadow, 7 + kShadow);
    h->setSpacing(2);
    m_percent = new QLabel(this);
    m_percent->setFont(f);
    m_percent->setMinimumWidth(QFontMetrics(f).horizontalAdvance(QStringLiteral("200%")) + 14);
    h->addWidget(m_percent);
    m_minus = bubbleButton(this, QString(QChar(0xE738)), QStringLiteral("缩小（Ctrl+-）"));
    m_plus = bubbleButton(this, QString(QChar(0xE710)), QStringLiteral("放大（Ctrl+=）"));
    for (QToolButton* b : {m_minus, m_plus})
        b->setFont(Theme::iconFont(9));
    h->addWidget(m_minus);
    h->addWidget(m_plus);
    h->addSpacing(8);
    m_reset = bubbleButton(this, QStringLiteral("重置"), QStringLiteral("恢复为 100%（Ctrl+0）"));
    m_reset->setObjectName(QStringLiteral("zoomReset"));
    m_reset->setFont(f);
    h->addWidget(m_reset);
    connect(m_minus, &QToolButton::clicked, this, [this] { emit zoomRequested(-1); });
    connect(m_plus, &QToolButton::clicked, this, [this] { emit zoomRequested(1); });
    connect(m_reset, &QToolButton::clicked, this, [this] { emit zoomRequested(0); });

    m_hideTimer.setSingleShot(true);
    m_hideTimer.setInterval(kAutoHideMs);
    connect(&m_hideTimer, &QTimer::timeout, this, [this] {
        if (!underMouse())
            hide();
    });
}

void ZoomBubble::refresh()
{
    const int z = Theme::zoom();
    m_percent->setText(QStringLiteral("%1%").arg(z));
    m_minus->setEnabled(z > Theme::minZoom());
    m_plus->setEnabled(z < Theme::maxZoom());
    m_reset->setEnabled(z != 100);
}

void ZoomBubble::showFor(QWidget* anchor, bool sticky)
{
    m_sticky = sticky;
    refresh();
    adjustSize();
    place(anchor);
    show();
    raise();
    if (m_sticky)
        m_hideTimer.stop();
    else
        m_hideTimer.start();
}

void ZoomBubble::place(QWidget* anchor)
{
    QPoint p = anchor->mapToGlobal(QPoint(anchor->width() - width() + kShadow, anchor->height() + 4 - kShadow));
    if (const QScreen* s = anchor->screen()) {
        const QRect a = s->availableGeometry();
        p.setX(std::clamp(p.x(), a.left(), std::max(a.left(), a.right() - width())));
        p.setY(std::clamp(p.y(), a.top(), std::max(a.top(), a.bottom() - height())));
    }
    move(p);
}

void ZoomBubble::enterEvent(QEnterEvent* e)
{
    m_hideTimer.stop();
    QFrame::enterEvent(e);
}

void ZoomBubble::leaveEvent(QEvent* e)
{
    if (!m_sticky)
        m_hideTimer.start();
    QFrame::leaveEvent(e);
}

void ZoomBubble::paintEvent(QPaintEvent*)
{
    const Theme& t = Theme::current();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    const QRectF panel = QRectF(rect()).adjusted(kShadow, kShadow, -kShadow, -kShadow);
    for (int i = kShadow; i > 0; --i) { // soft shadow, a little lower than the panel
        p.setBrush(QColor(0, 0, 0, t.dark ? 22 : 9));
        p.drawRoundedRect(panel.adjusted(-i, -i + 1, i, i + 1), kRadius + i, kRadius + i);
    }
    p.setBrush(t.menu);
    p.setPen(QPen(t.border, 1));
    p.drawRoundedRect(panel.adjusted(0.5, 0.5, -0.5, -0.5), kRadius, kRadius);
}

void ZoomBubble::hideEvent(QHideEvent* e)
{
    m_hideTimer.stop();
    QFrame::hideEvent(e);
    emit closed();
}
