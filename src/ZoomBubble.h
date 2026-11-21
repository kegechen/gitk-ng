#pragma once

#include <QFrame>
#include <QTimer>

class QLabel;
class QToolButton;

// Chrome-style zoom bubble: the zoom level with −, + and 重置, under the zoom icon of the top bar.
// After a zoom change it closes by itself after a moment, unless the mouse is over it; opened by
// a click on that icon ("sticky") it stays until a click elsewhere. It never takes the focus, so
// the zoom keys keep working while it shows. Its text keeps the 100 % size.
class ZoomBubble : public QFrame {
    Q_OBJECT
    friend class UiTest; // tests/tst_ui.cpp
public:
    explicit ZoomBubble(QWidget* owner);

    // Shows the current zoom under `anchor` (right edges aligned), or refreshes the one shown.
    void showFor(QWidget* anchor, bool sticky);
    bool sticky() const { return m_sticky; }
    // Moves it under `anchor` (which moved), keeping it on the screen.
    void place(QWidget* anchor);
    static constexpr int kAutoHideMs = 1600;

signals:
    void zoomRequested(int dir); // +1 / -1: a level up / down; 0: back to 100 %
    void closed();

protected:
    void enterEvent(QEnterEvent* e) override;
    void leaveEvent(QEvent* e) override;
    void paintEvent(QPaintEvent* e) override;
    void hideEvent(QHideEvent* e) override;

private:
    void refresh();
    static constexpr int kShadow = 4; // transparent margin for the shadow
    static constexpr qreal kRadius = 8;

    QLabel* m_percent = nullptr;
    QToolButton* m_minus = nullptr;
    QToolButton* m_plus = nullptr;
    QToolButton* m_reset = nullptr;
    QTimer m_hideTimer;
    bool m_sticky = false;
};
