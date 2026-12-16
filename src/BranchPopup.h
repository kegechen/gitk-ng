#pragma once

#include <QFrame>
#include <QPointer>
#include <QVector>
#include <functional>

class BranchListModel;
class BranchRowDelegate;
class QLabel;
class QLineEdit;
class QListView;
class QMenu;
class QModelIndex;
class QPoint;
class QToolButton;

struct BranchEntry {
    QString name;     // "main" / "origin/main"
    QString upstream; // local only: "origin/main"
    int ahead = 0, behind = 0;
    bool gone = false; // upstream branch deleted on the remote
    bool current = false;
    bool remote = false;
    // checked out in another work tree (its path), so it cannot be checked out here; for a
    // remote branch: its same-named local branch is
    QString otherWorktree;
    QString hash; // tip commit
    qint64 time = 0;
    // remote entries: the local branch with the same short name, if any
    bool hasLocal = false;
    QString localUpstream;
    int localAhead = 0, localBehind = 0;
    bool localCurrent = false;
    // display
    QString info; // right column ("↑2 ↓1  3 天前")
    QString tip;
};

struct WorktreeEntry {
    QString path;   // as git prints it (forward slashes)
    QString branch; // short name; empty when detached / bare
    QString head;   // commit
    bool current = false; // the work tree of this window
    bool bare = false, detached = false, locked = false;
    bool prunable = false; // its directory is gone
};

QString worktreeName(const WorktreeEntry& w); // its folder name
QString worktreeInfo(const WorktreeEntry& w); // branch (or detached HEAD / bare), locked, gone

// The network operation running in the background; one at a time.
enum class RemoteOp { None, Fetch, Pull };

// Branch switcher: filter box (fuzzy, fzf-like), a scrollable list of local branches, the
// work trees (when there are linked ones) and remote branches, and a footer with "new
// branch" / "update the current branch" (pull) / "fetch". Keyboard: type to filter, Up/Down,
// Enter switches (or opens a work tree), Ctrl+Enter previews the history of the selected branch without switching, Delete deletes the
// selected local branch, Esc clears the filter or closes.
// Row buttons on the hovered row: preview (eye) and delete (trash; local branches other than
// the current one or one checked out elsewhere); the context menu has the same, and compares the
// branch with the current one or with another one (picked by the receiver of compareRequested).
// Confirmations and results show in a strip inside the popup, so it stays open.
class BranchPopup : public QFrame {
    Q_OBJECT
    friend class UiTest; // tests/tst_ui.cpp
public:
    enum class RowButton { None, Preview, Delete };

    explicit BranchPopup(QWidget* parent);

    // Keeps the filter text; `detached` is shown as the checked row when HEAD is detached.
    void setBranches(const QVector<BranchEntry>& locals, const QVector<BranchEntry>& remotes, const QString& detached,
                     const QVector<WorktreeEntry>& worktrees = {});
    // The footer while `busy` runs: its button turns into a cancel button (disabled when not
    // `cancellable`), the other one is disabled. `text` / `tip`: the progress (or the last
    // fetch) at the right.
    void setRemoteState(RemoteOp busy, const QString& text, const QString& tip = QString(), bool cancellable = true);
    // Whether "更新当前分支" can run (not on a detached HEAD, nor with the upstream deleted), and its tooltip.
    void setPullTarget(bool enabled, const QString& tip);
    void showBelow(QWidget* anchor);

    // Message strip above the footer (`text` is rich text: escape names). With `action` set it
    // shows a button for it (Enter runs it while the strip is up); Esc or the close button
    // dismisses the strip. `danger`: red styling.
    void showPrompt(const QString& text, const QString& actionText = QString(), std::function<void()> action = {},
                    bool danger = false);
    void hidePrompt();
    // Why `b` cannot be deleted (empty: it can).
    static QString deleteBlocker(const BranchEntry& b);
    // The buttons a branch row shows when hovered, rightmost first.
    static QVector<RowButton> rowButtons(const BranchEntry& b);

signals:
    void branchChosen(const BranchEntry& b);
    void previewRequested(const BranchEntry& b); // show its history without switching
    // Compare `b` (the old side) with the current branch / HEAD, or with another branch the
    // receiver lets the user pick (`pickOther`). The popup is closed when this is emitted.
    void compareRequested(const BranchEntry& b, bool pickOther);
    void worktreeChosen(const QString& path);    // open that work tree
    void newBranchRequested();
    void fetchClicked(); // start, or cancel while busy
    void pullClicked();  // start, or cancel while busy
    void deleteRequested(const BranchEntry& b); // a deletable local branch; the receiver confirms

protected:
    bool eventFilter(QObject* o, QEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;

private:
    void refilter();
    void moveSelection(int steps);
    void activate(const QModelIndex& index);
    void activateBranch(const BranchEntry& e);
    void requestDelete(const QModelIndex& index);
    void requestDelete(const BranchEntry& e);
    void requestPreview(const QModelIndex& index);
    void requestPreview(const BranchEntry& b);
    void requestCompare(const BranchEntry& b, bool pickOther);
    void updateDesiredListHeight();
    void openWorktree(const WorktreeEntry& wt);
    void showWorktrees(); // scrolls to the work tree group and selects the first other one
    void showRowMenu(const QPoint& pos);
    QMenu* rowMenu(const QPoint& pos); // the context menu of the row at `pos` (not shown yet)
    bool selectable(int row) const;
    const BranchEntry* entryAt(const QModelIndex& index) const;
    const WorktreeEntry* worktreeAt(const QModelIndex& index) const;
    // The row button under a viewport point (buttons only show on the selected row).
    RowButton buttonAt(const QPoint& viewportPos, QModelIndex* index = nullptr) const;
    void fitToScreen();
    void updateRemoteButtons();

    QLineEdit* m_filter = nullptr;
    QListView* m_list = nullptr;
    BranchListModel* m_model = nullptr;
    BranchRowDelegate* m_delegate = nullptr;
    QToolButton* m_newBtn = nullptr;
    QToolButton* m_pullBtn = nullptr;
    QToolButton* m_fetchBtn = nullptr;
    QToolButton* m_treesBtn = nullptr; // "工作树 · N": jumps to the work tree group
    QLabel* m_fetchLabel = nullptr;
    RemoteOp m_busy = RemoteOp::None;
    bool m_cancellable = true;
    bool m_canPull = false;
    QFrame* m_prompt = nullptr;
    QLabel* m_promptText = nullptr;
    QToolButton* m_promptAction = nullptr;
    QToolButton* m_promptClose = nullptr;
    std::function<void()> m_promptFn;
    bool m_eatRelease = false;
    QPointer<QWidget> m_anchor;
    int m_listWant = 0; // list height before fitting to the screen
    int m_localCount = 0;
    QString m_detached;
};
