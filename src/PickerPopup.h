#pragma once

#include <QFrame>
#include <QPointer>
#include <QVector>
#include <functional>

class PickerModel;
class PickerDelegate;
class QLabel;
class QLineEdit;
class QListView;
class QModelIndex;

// One row of a PickerPopup.
struct PickerItem {
    QString text;   // filtered on; the matched characters are highlighted
    QString detail; // dimmed after the text (a path, ...), shortened in the middle; filtered on too
    QString info;   // right-aligned, dimmed
    QString tip;    // tooltip
    QString group;  // a header row starts each run of items of the same group
    bool current = false; // check mark, bold
    bool enabled = true;  // disabled: faint, cannot be chosen
    std::function<void()> action; // runs once the popup has closed
};

// A list that can grow long (the work trees, the refs of a commit, ...) as a popup instead of a
// menu: a filter box (fuzzy, as in the branch switcher), at most kMaxRows rows (the list scrolls
// beyond) that never run past the screen, a width capped to the screen; long texts are shortened
// in the middle and never widen it. Keyboard: type to filter, Up / Down / PageUp / PageDown,
// Enter chooses, Esc clears the filter or closes. Deletes itself when closed.
class PickerPopup : public QFrame {
    Q_OBJECT
    friend class UiTest; // tests/tst_ui.cpp
public:
    static constexpr int kMaxRows = 14;
    static constexpr int kMinWidth = 360, kMaxWidth = 720;

    PickerPopup(QWidget* parent, const QString& title, const QString& placeholder);

    void setItems(const QVector<PickerItem>& items);
    void showBelow(QWidget* anchor); // left edges aligned
    void showAt(const QPoint& globalPos);

protected:
    bool eventFilter(QObject* o, QEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;

private:
    void refilter();
    void moveSelection(int steps);
    void activate(const QModelIndex& index);
    bool selectable(int row) const;
    const PickerItem* itemAt(const QModelIndex& index) const;
    void popUp(); // sizes, places, shows
    void fitToScreen();

    QLabel* m_title = nullptr;
    QLineEdit* m_filter = nullptr;
    QListView* m_list = nullptr;
    PickerModel* m_model = nullptr;
    PickerDelegate* m_delegate = nullptr;
    QPointer<QWidget> m_anchor;
    QPoint m_at;        // top left when there is no anchor
    int m_listWant = 0; // list height before fitting to the screen
};
