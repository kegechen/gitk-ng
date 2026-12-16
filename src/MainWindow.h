#pragma once

#include "BranchPopup.h"
#include "CommitModel.h"
#include "DiffLoader.h"

#include <QElapsedTimer>
#include <QHash>
#include <QMainWindow>
#include <QPointer>
#include <QProcess>
#include <QTimer>

class BlobLoader;
struct BlobPair;
class CommitView;
class CommitDelegate;
class DiffView;
class ImageDiffView;
class QStackedWidget;
class ElideLabel;
class FileList;
class FontDialog;
class LogLoader;
class PickerPopup;
struct PickerItem;
class QAction;
class QFileSystemWatcher;
class QFrame;
class QLabel;
class QLineEdit;
class QMenu;
class QMessageBox;
class QSettings;
class QSplitter;
class QToolButton;
class ZoomBubble;
class WinDirWatcher;
namespace Git {
struct Result;
}

// The persistent settings. GITK_NG_SETTINGS=<file.ini> stores them in that file instead of
// the registry (tests, portable use).
QSettings& appSettings();

struct RepoInfo {
    QString workDir;   // where git commands run
    QString root;      // work tree top level
    QString gitDir;    // .git (per worktree)
    QString commonDir; // shared refs/objects dir
    bool valid() const { return !gitDir.isEmpty(); }
    static RepoInfo discover(const QString& start);
};

// Stable per-repository key used to find an already running window.
quint32 repoKey(const QString& root);
// Brings a gitk-ng window (any process) showing that work tree to the front. Windows only.
bool activateRunningWindow(const QString& root);
qint64 msSinceProcessStart();
// Records a named startup milestone (written to $GITK_NG_TRACE). Thread-safe.
void traceMark(const char* what);

struct LaunchOptions {
    RepoInfo repo;
    QStringList revs;  // revision arguments / log options from the command line
    QStringList paths; // pathspec after "--"
    QString select;    // --select-commit=<rev>
    bool quitAfterLoad = false;
};

// The two sides of a comparison of branches: the range diff names them (instead of bare hashes)
// and says how many commits each has that the other lacks.
struct RangeNames {
    QString oldName, newName;
    QByteArray oldHash, newHash; // the tips compared
    int onlyOld = -1, onlyNew = -1; // commits only that side has (-1: not known yet)
};

class MainWindow : public QMainWindow {
    Q_OBJECT
    friend class UiTest; // tests/tst_ui.cpp
public:
    explicit MainWindow(const LaunchOptions& opts);
    ~MainWindow() override;

    void activateFromOtherInstance();
    static constexpr unsigned kActivateMessage = 0x8000 + 0x21; // WM_APP + 0x21

protected:
    void closeEvent(QCloseEvent* e) override;
    bool event(QEvent* e) override;
    bool nativeEvent(const QByteArray& type, void* message, qintptr* result) override;
    bool eventFilter(QObject* o, QEvent* e) override;

private:
    enum class Scope { All, Local, Head };
    enum class SearchMode { Text, Pickaxe, Path };
    enum class ThemeMode { System, Light, Dark };

    // ---- setup
    void buildUi();
    QWidget* buildTopBar();
    QWidget* buildDiffBar();
    QWidget* buildFilesBar();
    QMenu* buildMoreMenu();
    void restoreLayout();
    void loadSettings();
    void saveSettings();
    void applyTheme();
    void applyThemeChrome();
    void updateWindowTitle();
    void updateScopeButton();
    void updateNavButtons();
    void refreshGlyphIcons();

    // ---- zoom: Ctrl + = / - / 0, Ctrl + wheel (Ctrl + wheel click: 100 %), the More menu; levels as in Chrome, kept in the
    // settings. A bubble under the zoom icon of the top bar shows the level (see ZoomBubble).
    void applyZoom(int percent);
    void zoomBy(int steps);
    void zoomChanged(int before); // this window follows the new fonts
    void refreshFonts(int zoomBefore); // every window: after a zoom or font change

    // ---- fonts (More menu → 字体…): the UI and monospace families, kept in the settings
    void showFontDialog();
    void applyFonts(const QString& ui, const QString& mono); // empty: the default
    void updateZoomButton();
    void showZoomBubble(bool sticky);
    bool zoomEvent(QObject* o, QEvent* e); // application-wide event filter

    // ---- loading
    QStringList logArgs() const;
    QStringList scopeRevs() const;
    QStringList logPaths() const;
    void reload(bool keepSelection);
    void onBatch(const RawBatch& batch);
    void onLogFinished(bool ok, const QString& err, int count);
    void clearForReload();
    void loadRefs();
    void loadStatus(bool fromCheck);
    void applyRefs();
    void trySelectPending();
    void fallbackSelect();
    void scheduleCheck(int delayMs = 350);
    void checkForChanges();
    void setupWatcher();
    void writeTrace(int count);
    void setBaseStatus(const QString& s);
    void updatePerf();

    // ---- selection / diff
    void onCurrentRowChanged();
    void requestDiffForCurrent();
    void refreshActiveDiff();
    void scheduleDiffLoadingPlaceholder(const QString& key);
    DiffRequest requestForRow(int row) const;
    void onDiffLoaded(const DiffResultPtr& r);
    // The diff between two versions (`hash` empty: the work tree). `names` set: they are branches.
    void showRangeDiff(const QByteArray& base, const QByteArray& hash, const RangeNames& names = {});
    // Whether the comparison `r` is the one of branches in m_rangeNames.
    bool rangeNamed(const DiffRequest& r) const;
    int buildDocument(const DiffResult& r, std::vector<DiffLine>& lines, QStringList& links);
    // Re-renders the shown result in place (expand / collapse in the commit header).
    void rebuildDocument();
    void onLinkActivated(const QString& link);
    void onFileActivated(int row);
    // The text diff of the file in row `row` of the file list.
    void showFileText(int row);

    // ---- pictures / hex dump of a file (the detail pane shows them instead of the text diff)
    static bool isImagePath(const QString& path);
    // Shows both versions of `f` (a file of the shown diff); `force`: read again if already shown.
    void showBlobDiff(const FileEntry& f, bool force = false);
    void onBlobsLoaded(int generation, const BlobPair& pair);
    // Back to the text diff (no-op when it shows).
    void showTextDiff();
    bool blobShown() const;
    ImageDiffView* imageView();
    void selectRow(int row, bool center = true);
    bool selectHash(const QByteArray& hash);
    void navigateHistory(int delta);
    void updateDiffBar(const DiffResult* r);
    int currentRow() const;

    // ---- search
    void runSearch(bool jump = true);
    void findNext(bool forward);
    void jumpToFirstMatch();
    void updateMatchLabel();
    void setSearchMode(SearchMode m);
    // Marks the keywords of the shown search in the detail pane (message / header, the -S string
    // in the added and removed lines, a path search in the file headers). `reveal`: makes the
    // first occurrence (the last one when stepping back from the next commit) current and
    // scrolls to it. Returns whether the marked keywords changed.
    bool applySearchHighlight(bool reveal);
    // The search changed: re-renders the shown commit and marks the keywords, from the first.
    void searchToDetail();
    // The detail pane shows the diff of the current row (not still loading, not a comparison).
    bool shownIsCurrent() const;

    // ---- actions
    void showCommitMenu(const QPoint& pos);
    // The context menu of commit `row` (popped up at `globalPos`). Many refs on the commit: the
    // checkout / delete entries open a searchable picker there instead of listing them all.
    void fillCommitMenu(QMenu* menu, int row, const QPoint& globalPos);
    // A searchable, size-limited list instead of a menu that could outgrow the screen; below
    // `anchor`, or at `at` without one. Replaces the picker already open.
    void openPicker(const QString& title, const QString& placeholder, const QVector<PickerItem>& items, QWidget* anchor,
                    const QPoint& at = {});
    void runGitOp(const QStringList& args, const QString& what);
    bool writeBusy() const { return m_writeOps > 0 || m_pullStarting || m_remoteOp == RemoteOp::Pull; }
    void pushBusyCursor();
    void popBusyCursor();
    bool confirm(const QString& title, const QString& text, bool danger = false);
    // A warning box; `text` (and `output`, the informative text) are limited as in setOutputText.
    void warn(const QString& title, const QString& text, const QString& output = {});
    // Long output (hook messages, hundreds of conflicting files) must not make a message box
    // outgrow the screen: the box shows its first lines, the whole text goes to the scrollable
    // details. `tail` is appended after the shortened text (a hint that has to stay visible).
    static void setOutputText(QMessageBox* box, const QString& text, bool informative = true, const QString& tail = {});
    void setPathFilter(const QString& path);
    void openOtherRepo();
    void showAbout();
    void exportPatch(const QByteArray& hash);
    void createBranch(const QByteArray& hash, bool checkoutByDefault = false);
    // ---- branch switcher (click on the branch chip)
    void showBranchMenu();
    // Reads the branches and work trees; opens the popup (`open`) or refreshes the one already shown.
    void queryBranches(bool open);
    void fillBranchPopup(bool open, const Git::Result& refs, const QVector<WorktreeEntry>& worktrees);
    void onBranchChosen(const BranchEntry& b);
    void explainWorktreeBusy(const QString& branch, const QString& path);
    // Opens a work tree of this repository in its own window (or brings that window up).
    void openWorktreeWindow(const QString& path);
    // The menu of the repository path: copy / Explorer / the work trees / another repository.
    void fillRepoMenu(QMenu* menu, const QVector<WorktreeEntry>* trees = nullptr);
    void openRepoMenu();
    // The work trees in a picker under the repository path; choosing one opens its window.
    void showWorktreePicker(const QVector<WorktreeEntry>& trees);
    // Branch preview: the log shows that branch only; HEAD, the work tree and the local changes
    // are left alone. A bar under the top bar offers switching to it, or leaving the preview.
    void previewBranch(const BranchEntry& b);
    // Branch comparison (the popup's context menu): `b` against HEAD, or against a branch picked in
    // a picker where the popup was. The detail pane shows the diff of the two tips.
    void onBranchCompare(const BranchEntry& b, bool pickOther);
    void compareBranches(const RangeNames& sides);
    void exitBranchPreview(bool reloadLog = true);
    bool previewing() const { return !m_preview.name.isEmpty(); }
    void updatePreviewBar();
    // Deleting a local branch from the popup: confirm in its strip (naming commits that are not
    // in HEAD), delete, then offer an undo that recreates it at the old tip (with its upstream).
    void confirmBranchDelete(const BranchEntry& b);
    void deleteBranch(const BranchEntry& b);
    void restoreBranch(const BranchEntry& b);
    // Switches to local `branch`; with `track` set, creates it tracking that remote branch first.
    // `ffTo`: fast-forward to this ref after switching. Offers to stash conflicting local changes.
    void switchBranch(const QString& branch, const QString& track, const QString& ffTo, bool allowStash = true);
    // ---- fetch / pull: one network operation at a time, in the background; cancellable,
    // progress in the status bar (and the branch popup)
    void startFetch();
    // 更新当前分支: `git pull --rebase --autostash` from its upstream (without one: from the
    // branch of the same name on origin). The result names the commits that came in; a rebase
    // that stops on a conflict is offered to be aborted.
    void startPull();
    void startRemoteProc(RemoteOp op, const QStringList& args);
    // The pull got past its fetch: the rebase (or fast-forward) has begun. It cannot be
    // cancelled then — killing git pull would not stop its child processes (Windows), and a
    // rebase cut short leaves the repository half-way, the changes parked in the autostash.
    bool pullIntegrating() const;
    void cancelRemoteOp(); // refused while pullIntegrating()
    // Waiting on the remote: connecting, logging in, a transfer under way. Not once the refs are
    // written (the pull integrating, housekeeping): silence is no hang then.
    bool waitingOnRemote() const;
    // How long the remote has said nothing (seconds), while waitingOnRemote(); else 0.
    int remoteQuietSecs() const;
    // Every second while a fetch / pull runs: the progress, and the timeout — the remote silent
    // for kRemoteTimeoutSecs stops it as failed, with the likely causes.
    void onRemoteTick();
    static constexpr int kRemoteQuietNoticeSecs = 15; // from then on the progress says so
    static constexpr int kRemoteTimeoutSecs = 120;
    void onRemoteOutput();
    // `why`: the cause when git itself did not say it (it did not start, it timed out)
    void onRemoteFinished(QProcess* p, bool ok, const QString& why);
    void finishFetch(bool ok, double secs, const QString& err);
    void finishPull(bool ok, double secs, const QString& err);
    void reportPull(const QString& text, bool problem, const QString& details = {});
    void updateRemoteStatus();
    QString lastFetchText() const;
    // A rebase stopped half-way in this work tree (`git am` not counted).
    bool rebaseInProgress() const;
    // Explains the stopped rebase (`text`: plain text; `details`: what git said) and offers
    // `git rebase --abort`.
    void offerRebaseAbort(const QString& text, const QString& details);
    void abortRebase();
    void createTag(const QByteArray& hash);
    void flashStatus(const QString& msg);
    void copyText(const QString& text, const QString& what);

    LaunchOptions m_opts;
    QString m_dir;

    // models / views
    CommitModel* m_model = nullptr;
    CommitView* m_list = nullptr;
    CommitDelegate* m_delegate = nullptr;
    DiffView* m_diff = nullptr;
    FileList* m_files = nullptr;
    DiffLoader* m_loader = nullptr;
    // the detail pane: the text diff (with its bar), or the pictures of one file
    QStackedWidget* m_diffStack = nullptr;
    QWidget* m_textPage = nullptr;
    ImageDiffView* m_imageDiff = nullptr; // created when first needed
    BlobLoader* m_blobs = nullptr;
    int m_blobGen = 0;
    QString m_blobCtx;  // blobContext() of the diff the shown file belongs to
    QString m_blobPath; // that file
    QSplitter* m_vsplit = nullptr;
    QSplitter* m_hsplit = nullptr;

    // top bar
    QWidget* m_repoLabel = nullptr;      // full work-tree path; click: copy / open in Explorer
    QPointer<BranchPopup> m_branchPopup;
    QPointer<PickerPopup> m_picker;
    QToolButton* m_branchChip = nullptr; // click: branch switcher
    QToolButton* m_backBtn = nullptr;
    QToolButton* m_fwdBtn = nullptr;
    QToolButton* m_scopeBtn = nullptr; // its menu also has --first-parent
    QAction* m_fpAct = nullptr;
    QToolButton* m_pathChip = nullptr;
    // branch preview (created on first use)
    BranchEntry m_preview; // name empty: not previewing
    QFrame* m_previewBar = nullptr;
    QLabel* m_previewText = nullptr;
    QToolButton* m_previewSwitch = nullptr;
    QToolButton* m_previewExit = nullptr;
    QLineEdit* m_search = nullptr;
    QAction* m_searchModeAct = nullptr;
    QMenu* m_searchModeMenu = nullptr;
    QLabel* m_matchLabel = nullptr;
    QToolButton* m_prevBtn = nullptr;
    QToolButton* m_nextBtn = nullptr;
    QToolButton* m_zoomBtn = nullptr; // not 100 %: the zoom level, a click opens its bubble
    QPointer<ZoomBubble> m_zoomBubble;
    QPointer<FontDialog> m_fontDialog;
    int m_wheelZoom = 0;              // Ctrl + wheel: the part of a notch not used yet
    QToolButton* m_refreshBtn = nullptr;
    QToolButton* m_themeBtn = nullptr;
    QToolButton* m_moreBtn = nullptr;
    QAction* m_orderDate = nullptr;
    QAction* m_orderTopo = nullptr;
    QAction* m_themeActs[3] = {};

    // diff bar
    QLabel* m_diffTitle = nullptr;
    QToolButton* m_wsBtn = nullptr;
    QToolButton* m_ctxBtn = nullptr;
    QToolButton* m_mergeBtn = nullptr;
    QToolButton* m_sbsBtn = nullptr;
    QLabel* m_filesTitle = nullptr;

    // status
    ElideLabel* m_status = nullptr; // shortened to its room: never widens the window
    QLabel* m_perf = nullptr;
    QString m_baseStatus;
    QTimer m_flashTimer;

    // fetch / pull (the process of either)
    QPointer<QProcess> m_fetchProc;
    RemoteOp m_remoteOp = RemoteOp::None;
    bool m_pullStarting = false;
    int m_pullGen = 0;
    bool m_pullIntegratingLatch = false;
    bool m_remoteRefsDoneLatch = false;
    int m_writeOps = 0;
    int m_busyCursors = 0;
    QString m_pullBranch;    // the branch being updated
    QString m_pullFrom;      // where its commits come from ("origin/main")
    QByteArray m_pullBefore; // its tip before
    QElapsedTimer m_fetchClock;
    qint64 m_fetchHeard = 0; // m_fetchClock at the last output
    QTimer m_fetchTick;
    QString m_fetchPhase;
    QByteArray m_fetchOut; // stdout and stderr
    QLabel* m_fetchLabel = nullptr;
    QToolButton* m_fetchCancel = nullptr;

    // loading state
    QPointer<LogLoader> m_logLoader;
    int m_loadGen = 0;
    QElapsedTimer m_loadClock;
    qint64 m_firstBatchMs = -1;
    qint64 m_firstPaintMs = -1;
    qint64 m_firstPaintSinceStart = -1;
    qint64 m_loadMs = -1;
    bool m_loading = false;
    bool m_logDone = false;
    bool m_initialLoad = true;
    bool m_clearOnFirstBatch = false;
    int m_loadedCount = 0;
    QPointer<QProcess> m_refsProc, m_statusProc, m_checkProc, m_searchProc, m_selectProc, m_branchProc, m_worktreeProc, m_delCheckProc, m_repoMenuProc;
    bool m_branchQueryOpen = false;
    QByteArray m_refsRaw;
    bool m_refsReady = false;
    bool m_statusReady = false;
    QByteArray m_headHash;
    QString m_headName;
    bool m_detached = false;
    bool m_hasStaged = false, m_hasUnstaged = false;
    QByteArray m_pendingSelect; // hash to select once it is loaded
    bool m_waitSelectRev = false;
    bool m_userMoved = false;
    bool m_programmatic = false;
    int m_restoreTop = -1;

    // auto refresh
    QFileSystemWatcher* m_watcher = nullptr;
    WinDirWatcher* m_winWatcher = nullptr;
    QTimer m_checkTimer;
    qint64 m_lastActivateCheck = -100000;
    QElapsedTimer m_uptime;

    // diff state
    QTimer m_diffTimer;
    DiffRequest m_curReq;
    QString m_curKey;
    QString m_shownKey;
    int m_context = 3;
    bool m_ignoreWs = false;
    bool m_sideBySide = false; // the diff shown side by side (old | new) instead of git diff style
    bool m_mergeFirstParent = false;
    QString m_fileOnly;        // diff limited to a single file (huge commits)
    bool m_keepFileList = false;
    int m_pendingScrollFile = -1;
    DiffResultPtr m_shownResult;
    // commit header: long child / ref lists are folded; the state resets per commit
    QByteArray m_foldHash;
    bool m_kidsExpanded = false;
    bool m_refsExpanded = false;
    // the names of the range comparison last started (applies while its hashes match the diff)
    RangeNames m_rangeNames;
    QVector<BranchEntry> m_branches; // local, then remote, as the popup lists them (for the picker of a comparison)

    // navigation history
    QVector<QByteArray> m_history;
    int m_histPos = -1;
    bool m_navigating = false;

    // options
    Scope m_scope = Scope::All;
    bool m_firstParent = false;
    bool m_topoOrder = false;
    ThemeMode m_themeMode = ThemeMode::System;
    QString m_pathFilter;

    // search
    SearchMode m_searchMode = SearchMode::Text;
    QTimer m_searchTimer;
    bool m_searchBusy = false;
    bool m_bodySearchBusy = false; // text mode: `git log --grep` over the message bodies
    QString m_searchError;
    SearchMode m_resultMode = SearchMode::Text; // the mode of the search the list shows
    bool m_hitFromEnd = false; // stepped back to the previous commit: land on its last occurrence
};
