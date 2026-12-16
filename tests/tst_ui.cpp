// In-process UI tests. The app runs on Qt's offscreen platform: windows are rendered in memory
// only, input is delivered straight to the widgets, and nothing touches the real desktop, mouse
// or keyboard. Screenshots (QWidget::grab) go to $GITK_NG_TEST_OUT (default: <exe dir>/test-out).
//
// The git fixture is built from scratch in a temporary directory with `git fast-import`.

#include "BlobLoader.h"
#include "BranchPopup.h"
#include "CommitView.h"
#include "DiffView.h"
#include "FileList.h"
#include "FontDialog.h"
#include "Fuzzy.h"
#include "HexDiff.h"
#include "ImageDiff.h"
#include "MainWindow.h"
#include "PickerPopup.h"
#include "SplitDiff.h"
#include "Theme.h"
#include "ZoomBubble.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QComboBox>
#include <QCompleter>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScreen>
#include <QScrollBar>
#include <QSettings>
#include <QShortcut>
#include <QSignalSpy>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyleFactory>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <QWheelEvent>
#include <memory>

#ifdef Q_OS_WIN
#include <windows.h>
#include <tlhelp32.h>
#endif

namespace {

QTemporaryDir* g_tmp = nullptr;

QByteArray git(const QString& dir, const QStringList& args, const QByteArray& input = {})
{
    QProcess p;
    p.setWorkingDirectory(dir);
    p.start(QStringLiteral("git"), args);
    if (!input.isEmpty()) {
        p.write(input);
        p.closeWriteChannel();
    }
    p.waitForFinished(60000);
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0)
        qWarning("git %s failed: %s", qPrintable(args.join(QLatin1Char(' '))), p.readAllStandardError().constData());
    return p.readAllStandardOutput().trimmed();
}

#ifdef Q_OS_WIN
// The processes `pid` started, and the ones they started.
QVector<quint32> descendants(quint32 pid)
{
    QVector<QPair<quint32, quint32>> all; // pid, parent
    if (HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W e;
        e.dwSize = sizeof(e);
        for (BOOL more = Process32FirstW(snap, &e); more; more = Process32NextW(snap, &e))
            all.append({quint32(e.th32ProcessID), quint32(e.th32ParentProcessID)});
        CloseHandle(snap);
    }
    QVector<quint32> tree{pid};
    for (qsizetype k = 0; k < tree.size(); ++k)
        for (const auto& [p, parent] : all)
            if (parent == tree[k] && !tree.contains(p))
                tree.append(p);
    return tree.mid(1);
}

bool alive(quint32 pid)
{
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h)
        return false;
    const bool running = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    CloseHandle(h);
    return running;
}
#endif

// fast-import stream builder (data lengths are in bytes)
struct Stream {
    QByteArray s;
    int mark = 0;
    qint64 time = 1700000000;
    void data(const QByteArray& d) { s += "data " + QByteArray::number(d.size()) + "\n" + d + "\n"; }
    int commit(const QByteArray& ref, int from, const QString& msg, const QByteArray& file)
    {
        s += "commit " + ref + "\nmark :" + QByteArray::number(++mark) + "\n";
        s += "committer tester <tester@example.com> " + QByteArray::number(time += 60) + " +0800\n";
        data(msg.toUtf8());
        if (from)
            s += "from :" + QByteArray::number(from) + "\n";
        s += "M 644 inline " + file + "\n";
        data(file + " @" + QByteArray::number(mark) + "\n");
        return mark;
    }
    void reset(const QByteArray& ref, int from) { s += "reset " + ref + "\nfrom :" + QByteArray::number(from) + "\n\n"; }
};

QString outDir()
{
    QString d = qEnvironmentVariable("GITK_NG_TEST_OUT");
    if (d.isEmpty())
        d = QCoreApplication::applicationDirPath() + QStringLiteral("/test-out");
    QDir().mkpath(d);
    return d;
}

void shot(QWidget* w, const QString& name)
{
    const QString path = outDir() + QLatin1Char('/') + name + QStringLiteral(".png");
    if (!w->grab().save(path))
        qWarning("could not save %s", qPrintable(path));
}

// A w x h picture in `bg` with filled squares, as PNG bytes.
QByteArray pngOf(int w, int h, const QColor& bg, const QVector<std::pair<QRect, QColor>>& squares = {})
{
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(bg);
    {
        QPainter p(&img);
        for (const auto& [r, c] : squares)
            p.fillRect(r, c);
    }
    QByteArray out;
    QBuffer buf(&out);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "PNG");
    return out;
}

void writeFile(const QString& path, const QByteArray& data)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size())
        qWarning("could not write %s", qPrintable(path));
}

} // namespace

class UiTest : public QObject {
    Q_OBJECT

    QString m_work;
    QByteArray m_base, m_kid1;
    MainWindow* w = nullptr;

    // ---- helpers (friend access to the widgets' internals)
    DiffView* diff() const { return w->m_diff; }

    // Text of the header lines of field `label` (continuation lines have no label).
    QStringList section(const QString& label) const
    {
        QStringList out;
        bool in = false;
        for (const DiffLine& l : diff()->m_lines) {
            if (l.kind != LkField) {
                if (in)
                    break;
                continue;
            }
            if (!l.label.isEmpty()) {
                if (in)
                    break;
                in = l.label == label;
            }
            if (in)
                out << l.text.trimmed();
        }
        return out;
    }
    int commitLinks(const QString& label) const
    {
        int n = 0;
        bool in = false;
        for (const DiffLine& l : diff()->m_lines) {
            if (l.kind != LkField)
                continue;
            if (!l.label.isEmpty())
                in = l.label == label;
            if (in)
                for (const DiffSpan& s : l.spans)
                    if (s.link >= 0 && diff()->m_links.at(s.link).startsWith(QLatin1String("commit:")))
                        ++n;
        }
        return n;
    }
    // A viewport point on the (first) link to `target`, found through the view's own hit test.
    QPoint linkPoint(const QString& target) const
    {
        DiffView* v = diff();
        const int link = int(v->m_links.indexOf(target));
        if (link < 0)
            return {-1, -1};
        for (size_t i = 0; i < v->m_lines.size(); ++i) {
            for (const DiffSpan& s : v->m_lines[i].spans) {
                if (s.link != link)
                    continue;
                QScrollBar* sb = v->verticalScrollBar();
                const int top = v->m_tops[i], bottom = v->m_tops[i + 1];
                if (top < sb->value() || bottom > sb->value() + v->viewport()->height())
                    sb->setValue(top - 40);
                const int y = (top + bottom) / 2 - sb->value();
                for (int x = 0; x < v->viewport()->width(); ++x)
                    if (v->linkAt(QPoint(x, y)) == link)
                        return {x + 3, y};
                return {-1, -1};
            }
        }
        return {-1, -1};
    }
    bool clickLink(const QString& target)
    {
        const QPoint pt = linkPoint(target);
        if (pt.x() < 0)
            return false;
        QTest::mouseClick(diff()->viewport(), Qt::LeftButton, {}, pt);
        return true;
    }
    // ---- branch popup
    BranchPopup* openPopup()
    {
        QTest::mouseClick(w->m_branchChip, Qt::LeftButton);
        if (!QTest::qWaitFor([&] { return w->m_branchPopup && w->m_branchPopup->isVisible(); }, 10000))
            return nullptr;
        return w->m_branchPopup;
    }
    static QModelIndex popupRow(BranchPopup* p, const QString& name)
    {
        QAbstractItemModel* model = p->m_list->model();
        for (int r = 0; r < model->rowCount(); ++r)
            if (model->index(r, 0).data().toString() == name)
                return model->index(r, 0);
        return {};
    }
    static void hoverAt(BranchPopup* p, const QPoint& pos)
    {
        QWidget* vp = p->m_list->viewport();
        QMouseEvent ev(QEvent::MouseMove, QPointF(pos), vp->mapToGlobal(QPointF(pos)), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(vp, &ev);
    }
    // A row button, found through the popup's own hit test after hovering the row (-1: none).
    static QPoint buttonPoint(BranchPopup* p, const QModelIndex& idx, BranchPopup::RowButton want)
    {
        const QRect r = p->m_list->visualRect(idx);
        hoverAt(p, QPoint(r.left() + 40, r.center().y()));
        for (int x = r.right(); x > r.left(); --x)
            if (p->buttonAt(QPoint(x, r.center().y())) == want)
                return QPoint(x - 10, r.center().y());
        return QPoint(-1, -1);
    }
    static QString promptText(BranchPopup* p) { return p->m_prompt->isVisible() ? p->m_promptText->text() : QString(); }
    // ---- pickers
    // Opens the work tree picker through the repository path menu (built, not popped up).
    PickerPopup* openWorktreePicker(const QString& entryText)
    {
        QMenu repoMenu;
        w->fillRepoMenu(&repoMenu);
        QAction* a = repoMenu.findChild<QAction*>(QStringLiteral("worktrees"));
        if (!a || a->text() != entryText) {
            qWarning("work tree entry: %s", a ? qPrintable(a->text()) : "none");
            return nullptr;
        }
        a->trigger();
        if (!QTest::qWaitFor([&] { return w->m_picker && w->m_picker->isVisible(); }, 5000))
            return nullptr;
        return w->m_picker;
    }
    // The rows shown (headers too).
    static QStringList pickerTexts(PickerPopup* p)
    {
        QStringList out;
        QAbstractItemModel* model = p->m_list->model();
        for (int r = 0; r < model->rowCount(); ++r)
            out << model->index(r, 0).data().toString();
        return out;
    }
    static QString rectText(const QRect& r) { return QStringLiteral("%1,%2 %3x%4").arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height()); }
    QVector<MainWindow*> mainWindows() const
    {
        QVector<MainWindow*> out;
        for (QWidget* top : QApplication::topLevelWidgets())
            if (auto* m = qobject_cast<MainWindow*>(top))
                out << m;
        return out;
    }

    bool showCommit(const QByteArray& hash)
    {
        if (!w->selectHash(hash))
            return false;
        return waitShown(hash);
    }
    // The detail pane shows `hash` (loaded, not still waiting for it).
    bool waitShown(const QByteArray& hash)
    {
        return QTest::qWaitFor(
            [&] {
                return w->m_shownResult && w->m_shownKey == w->m_curKey && w->m_shownResult->req.hash == hash &&
                       diff()->lineCount() > 0;
            },
            15000);
    }
    QByteArray currentHash() const { return w->currentRow() >= 0 ? w->m_model->at(w->currentRow()).hash : QByteArray(); }
    // The text of search hit `k` in the detail pane.
    QString hitText(int k) const
    {
        const auto& h = diff()->m_hits[size_t(k)];
        return diff()->m_lines[size_t(h.line)].text.mid(h.col, h.len);
    }
    quint8 hitKind(int k) const { return diff()->m_lines[size_t(diff()->m_hits[size_t(k)].line)].kind; }
    // The current hit lies inside the viewport (below the sticky file bar in a file section).
    bool currentHitVisible() const
    {
        DiffView* v = diff();
        if (v->currentHit() < 0)
            return false;
        const auto& h = v->m_hits[size_t(v->currentHit())];
        const int sy = v->verticalScrollBar()->value(), vh = v->viewport()->height();
        const int cover = hitKind(v->currentHit()) >= LkMeta ? v->m_fileH - v->m_fileGap : 0;
        if (v->m_tops[size_t(h.line)] < sy + cover && hitKind(v->currentHit()) != LkFileHeader)
            return false;
        return v->m_tops[size_t(h.line) + 1] <= sy + vh;
    }
    // The search corner of the top bar: the counter shows its whole text between the search box
    // and the prev button, the search box keeps its placeholder width. Empty when all is well.
    QString searchBarProblem() const
    {
        const QLabel* l = w->m_matchLabel;
        const int need = l->fontMetrics().horizontalAdvance(l->text());
        const QRect g = l->geometry();
        QString err;
        if (l->contentsRect().width() < need)
            err += QStringLiteral("counter %1px < text %2px; ").arg(l->contentsRect().width()).arg(need);
        if (g.left() <= w->m_search->geometry().right() || g.right() >= w->m_prevBtn->geometry().left())
            err += QStringLiteral("counter overlaps its neighbours; ");
        if (w->m_search->width() < w->m_search->minimumWidth())
            err += QStringLiteral("search box %1px < %2px; ").arg(w->m_search->width()).arg(w->m_search->minimumWidth());
        // its placeholder whole (the brief one in a tight bar), beside the mode icon and clear button
        const QFontMetrics sf(w->m_search->font());
        const int ph = sf.horizontalAdvance(w->m_search->placeholderText());
        if (ph > w->m_search->width() - 2 * sf.height() - 20)
            err += QStringLiteral("placeholder %1px in a %2px box; ").arg(ph).arg(w->m_search->width());
        if (w->m_moreBtn->geometry().right() >= l->parentWidget()->width())
            err += QStringLiteral("bar overflows; ");
        return err;
    }
    void typeSearch(const QString& text)
    {
        w->m_search->setFocus();
        w->m_search->selectAll();
        QTest::keyClicks(w->m_search, text);
    }
    bool searchSettled(int matches)
    {
        return QTest::qWaitFor(
            [&] {
                return !w->m_searchTimer.isActive() && !w->m_searchBusy && !w->m_bodySearchBusy &&
                       w->m_model->matchCount() == matches;
            },
            10000);
    }

private slots:
    void initTestCase()
    {
        // ---- fixture: root -> BASE; BASE has 15 kid/* children + main; 6 branches, 6 pushed,
        //      2 remote-only branches and 5 tags all point at BASE
        const QString root = g_tmp->path();
        m_work = root + QStringLiteral("/work");
        QDir().mkpath(m_work);
        git(root, {QStringLiteral("init"), QStringLiteral("-q"), QStringLiteral("--bare"), QStringLiteral("origin.git")});
        git(m_work, {QStringLiteral("init"), QStringLiteral("-q"), QStringLiteral("-b"), QStringLiteral("main")});
        git(m_work, {QStringLiteral("config"), QStringLiteral("user.name"), QStringLiteral("tester")});
        git(m_work, {QStringLiteral("config"), QStringLiteral("user.email"), QStringLiteral("tester@example.com")});
        Stream st;
        const int r = st.commit("refs/heads/main", 0, QStringLiteral("初始提交"), "a.txt");
        const int base = st.commit("refs/heads/main", r, QStringLiteral("基线：很多子提交和引用都指向这里"), "base.txt");
        for (int i = 1; i <= 15; ++i)
            st.commit("refs/heads/kid/" + QByteArray::number(i), base,
                      QStringLiteral("feat: kid %1\n\n正文里的细节，关键字 BODYONLY-kid%1\n").arg(i), "k" + QByteArray::number(i) + ".txt");
        const int next = st.commit("refs/heads/main", base, QStringLiteral("main: 继续开发"), "main.txt");
        st.commit("refs/heads/feature/bar", next, QStringLiteral("feat: bar"), "bar.txt");
        for (int i = 1; i <= 6; ++i)
            st.reset("refs/heads/b/" + QByteArray::number(i), base);
        for (int i = 0; i <= 4; ++i)
            st.reset("refs/tags/v1." + QByteArray::number(i), base);
        git(m_work, {QStringLiteral("fast-import"), QStringLiteral("--quiet")}, st.s);
        git(m_work, {QStringLiteral("reset"), QStringLiteral("-q"), QStringLiteral("--hard"), QStringLiteral("main")});
        git(m_work, {QStringLiteral("remote"), QStringLiteral("add"), QStringLiteral("origin"), root + QStringLiteral("/origin.git")});
        QStringList push{QStringLiteral("push"), QStringLiteral("-q"), QStringLiteral("origin"), QStringLiteral("main")};
        for (int i = 1; i <= 6; ++i)
            push << QStringLiteral("b/%1").arg(i);
        push << QStringLiteral("b/1:refs/heads/r/1") << QStringLiteral("b/1:refs/heads/r/2");
        git(m_work, push);
        git(m_work, {QStringLiteral("fetch"), QStringLiteral("-q"), QStringLiteral("origin")});
        m_base = git(m_work, {QStringLiteral("rev-parse"), QStringLiteral("b/1")});
        m_kid1 = git(m_work, {QStringLiteral("rev-parse"), QStringLiteral("kid/1")});
        QCOMPARE(m_base.size(), qsizetype(40));

        // ---- the app, as main.cpp sets it up
        Theme::setZoom(100);
        Theme::apply(false);
        QApplication::setFont(Theme::uiFont());
        LaunchOptions opts;
        opts.repo = RepoInfo::discover(m_work);
        QVERIFY(opts.repo.valid());
        w = new MainWindow(opts);
        w->resize(1500, 950);
        w->show();
        QVERIFY(QTest::qWaitForWindowExposed(w));
        QVERIFY(QTest::qWaitFor([&] { return w->m_logDone && w->m_refsReady && w->m_model->count() >= 19; }, 20000));
    }

    void cleanupTestCase()
    {
        delete w;
        w = nullptr;
    }

    // Many children: 3 shown, the rest behind an expand link; the link toggles both ways.
    void childrenFold()
    {
        QVERIFY(showCommit(m_base));
        QCOMPARE(commitLinks(QStringLiteral("子提交")), 3);
        QStringList kids = section(QStringLiteral("子提交"));
        QCOMPARE(kids.size(), qsizetype(4));
        QCOMPARE(kids.last(), QStringLiteral("展开全部 16 个子提交"));
        shot(w, QStringLiteral("01_commit_folded"));
        shot(diff(), QStringLiteral("01_header_folded"));

        QVERIFY(clickLink(QStringLiteral("kids:")));
        QCOMPARE(commitLinks(QStringLiteral("子提交")), 16);
        kids = section(QStringLiteral("子提交"));
        QCOMPARE(kids.last(), QStringLiteral("收起子提交"));
        shot(diff(), QStringLiteral("02_kids_expanded"));

        QVERIFY(clickLink(QStringLiteral("kids:")));
        QCOMPARE(commitLinks(QStringLiteral("子提交")), 3);
    }

    // Refs are grouped by kind; long groups show 3 names + an expand link.
    void refsFold()
    {
        QVERIFY(showCommit(m_base));
        const QString br = section(QStringLiteral("分支")).join(QLatin1Char('\n'));
        const QString rm = section(QStringLiteral("远程")).join(QLatin1Char('\n'));
        const QString tg = section(QStringLiteral("标签")).join(QLatin1Char('\n'));
        QVERIFY2(br.contains(QStringLiteral("展开全部 6 个")) && !br.contains(QStringLiteral("b/6")), qPrintable(br));
        QVERIFY2(rm.contains(QStringLiteral("展开全部 8 个")) && rm.contains(QStringLiteral("origin/")), qPrintable(rm));
        QVERIFY2(tg.contains(QStringLiteral("展开全部 5 个")) && !tg.contains(QStringLiteral("v1.4")), qPrintable(tg));
        QVERIFY(section(QStringLiteral("引用")).isEmpty()); // the old single-line list is gone

        QVERIFY(clickLink(QStringLiteral("refs:")));
        const QString br2 = section(QStringLiteral("分支")).join(QLatin1Char('\n'));
        const QString rm2 = section(QStringLiteral("远程")).join(QLatin1Char('\n'));
        const QString tg2 = section(QStringLiteral("标签")).join(QLatin1Char('\n'));
        for (int i = 1; i <= 6; ++i)
            QVERIFY2(br2.contains(QStringLiteral("b/%1").arg(i)) && rm2.contains(QStringLiteral("origin/b/%1").arg(i)), qPrintable(br2 + rm2));
        QVERIFY(rm2.contains(QStringLiteral("origin/r/1")) && rm2.contains(QStringLiteral("origin/r/2")));
        QVERIFY(tg2.contains(QStringLiteral("v1.0")) && tg2.contains(QStringLiteral("v1.4")));
        QVERIFY(br2.endsWith(QStringLiteral("收起")));
        QCOMPARE(commitLinks(QStringLiteral("子提交")), 3); // children stay folded
        shot(diff(), QStringLiteral("03_refs_expanded"));

        // narrow pane: an expanded group wraps instead of running off to the right
        const QList<int> sizes = w->m_hsplit->sizes();
        w->m_hsplit->setSizes({560, sizes.value(0) + sizes.value(1) - 560}); // [diff, files]
        QTest::qWait(50);
        QVERIFY(clickLink(QStringLiteral("refs:"))); // collapse
        QVERIFY(clickLink(QStringLiteral("refs:"))); // expand again at the new width
        QVERIFY2(section(QStringLiteral("远程")).size() >= 2, qPrintable(section(QStringLiteral("远程")).join(QLatin1Char('|'))));
        shot(diff(), QStringLiteral("04_refs_wrapped_narrow"));
        w->m_hsplit->setSizes(sizes);
    }

    // The fold state is per commit: another commit starts folded again.
    void foldResetsPerCommit()
    {
        QVERIFY(showCommit(m_base));
        if (commitLinks(QStringLiteral("子提交")) == 3)
            QVERIFY(clickLink(QStringLiteral("kids:")));
        QCOMPARE(commitLinks(QStringLiteral("子提交")), 16);
        QVERIFY(showCommit(m_kid1));
        QCOMPARE(section(QStringLiteral("分支")).join(QString()), QStringLiteral("kid/1")); // short group: no link
        QVERIFY(showCommit(m_base));
        QCOMPARE(commitLinks(QStringLiteral("子提交")), 3);
    }

    // The checked-out branch gets a filled badge and a "当前" note; its remote twin is listed too.
    void currentBranchBadge()
    {
        QVERIFY(showCommit(git(m_work, {QStringLiteral("rev-parse"), QStringLiteral("main")})));
        const QString br = section(QStringLiteral("分支")).join(QLatin1Char('|'));
        QVERIFY2(br.startsWith(QLatin1String("main")) && br.trimmed().endsWith(QStringLiteral("当前")), qPrintable(br));
        QCOMPARE(section(QStringLiteral("远程")).join(QString()), QStringLiteral("origin/main"));
        bool head = false;
        for (const DiffLine& l : diff()->m_lines)
            if (l.label == QStringLiteral("分支"))
                for (const DiffSpan& s : l.spans)
                    head = head || (s.style == SsRefHead && l.text.mid(s.start, s.len) == QLatin1String("main"));
        QVERIFY(head);
        shot(diff(), QStringLiteral("05_current_branch"));

        // Selected, a badge turns a deeper blue than the selection around it: its own colours on
        // top of the selection read as not selected.
        DiffView* d = diff();
        int li = -1;
        DiffSpan rs;
        for (int k = 0; k < int(d->m_lines.size()) && li < 0; ++k)
            if (d->m_lines[size_t(k)].label == QStringLiteral("远程"))
                for (const DiffSpan& s : d->m_lines[size_t(k)].spans)
                    if (s.style == SsRefRemote) {
                        li = k;
                        rs = s;
                        break;
                    }
        QVERIFY(li >= 0);
        d->verticalScrollBar()->setValue(0);
        d->horizontalScrollBar()->setValue(0);
        // inside the badge, in its padding before the name
        auto padColor = [&] {
            const QImage img = d->viewport()->grab().toImage();
            const qreal dpr = img.devicePixelRatio();
            const qreal x = d->originX(li) + d->colX(li, rs.start) - DiffView::kBadgePad / 2.0;
            const qreal y = (d->m_tops[size_t(li)] + d->m_tops[size_t(li) + 1]) / 2.0;
            return img.pixelColor(QPoint(int(x * dpr), int(y * dpr)));
        };
        auto alike = [](const QColor& a, const QColor& b) {
            return std::abs(a.red() - b.red()) <= 3 && std::abs(a.green() - b.green()) <= 3 && std::abs(a.blue() - b.blue()) <= 3;
        };
        const Theme& t = Theme::current();
        const QColor plain = padColor();
        QVERIFY2(alike(plain, mix(t.base, t.accent, 0.07)), qPrintable(plain.name()));
        d->m_anchor = {li - 1, 2}; // from inside the current branch's badge (分支 main 当前) on
        d->m_caret = {li + 1, 0};
        const QColor picked = padColor();
        QVERIFY2(alike(picked, mix(t.textSel, t.accent, t.dark ? 0.30 : 0.22)), qPrintable(picked.name()));
        shot(d, QStringLiteral("05b_badge_selected"));
        d->m_anchor = d->m_caret = {};
        d->viewport()->update();
    }

    // Search: several words AND-ed, commit bodies included (background git log --grep). The
    // detail pane marks every keyword occurrence; Enter / F3 step through them, then on to the
    // next matching commit; the pane scrolls to the current occurrence.
    void searchBody()
    {
        const QByteArray kid12 = git(m_work, {QStringLiteral("rev-parse"), QStringLiteral("kid/12")});
        typeSearch(QStringLiteral("bodyonly-kid12"));
        QVERIFY(searchSettled(1));
        QVERIFY(waitShown(kid12)); // the only match is selected...
        QCOMPARE(diff()->hitCount(), 1); // ...and its body line is marked (case-insensitive)
        QCOMPARE(hitKind(0), quint8(LkBody));
        QCOMPARE(hitText(0), QStringLiteral("BODYONLY-kid12"));
        QCOMPARE(diff()->currentHit(), 0);
        QVERIFY2(w->m_matchLabel->text() == QStringLiteral("1/1 · 第 1/1 处"), qPrintable(w->m_matchLabel->text()));
        QTest::keyClick(w->m_search, Qt::Key_Return); // the only occurrence of the only match: stays
        QCOMPARE(currentHash(), kid12);
        QCOMPARE(diff()->currentHit(), 0);

        typeSearch(QStringLiteral("BODYONLY kid"));
        QVERIFY(searchSettled(15));
        QCOMPARE(currentHash(), kid12); // still a match: stays selected
        // subject "feat: kid 12", branch kid/12, body "BODYONLY-kid12" (two keywords)
        QCOMPARE(diff()->hitCount(), 4);
        QCOMPARE(hitText(0), QStringLiteral("kid"));
        QCOMPARE(hitKind(0), quint8(LkSubject));
        QCOMPARE(hitText(1), QStringLiteral("kid"));
        QCOMPARE(hitKind(1), quint8(LkField));
        QCOMPARE(hitText(2), QStringLiteral("BODYONLY"));
        QCOMPARE(hitText(3), QStringLiteral("kid"));
        QCOMPARE(hitKind(3), quint8(LkBody));
        QCOMPARE(diff()->currentHit(), 0);
        const int ord = w->m_model->matchOrdinal(w->currentRow());
        QCOMPARE(w->m_matchLabel->text(), QStringLiteral("%1/15 · 第 1/4 处").arg(ord));
        QTest::qWait(50); // layout requests (the match label grows)
        shot(w, QStringLiteral("06_search_body"));
        // the counter shows whole also in a tight bar (the repository path gives way) and zoomed in
        const QSize keep = w->size();
        for (int width : {1280, 1100, 0}) { // 0: as narrow as the window gets
            w->resize(width, keep.height());
            QTest::qWait(50);
            const QString err = searchBarProblem();
            QVERIFY2(err.isEmpty(), qPrintable(QStringLiteral("width %1: ").arg(w->width()) + err));
        }
        // a long branch name is shortened in the chip (whole in its tooltip): the narrowest window
        // still has room for the counter
        const QString head = w->m_headName;
        w->m_headName = QStringLiteral("feat/ohos-sender-adaptation-with-a-much-longer-name");
        w->updateWindowTitle();
        QVERIFY2(w->m_branchChip->text().contains(QStringLiteral("…")), qPrintable(w->m_branchChip->text()));
        QVERIFY(w->m_branchChip->toolTip().contains(w->m_headName));
        w->resize(0, keep.height());
        QTest::qWait(50);
        QVERIFY2(searchBarProblem().isEmpty(), qPrintable(searchBarProblem()));
        QVERIFY2(w->width() <= 1280, qPrintable(QString::number(w->width()))); // 1920 px at 150 %
        shot(w->m_matchLabel->parentWidget(), QStringLiteral("06l_search_bar_long_branch"));
        w->m_headName = head;
        w->updateWindowTitle();
        w->m_matchLabel->setText(QStringLiteral("12345/23456 · 第 123/456 处…")); // long counts
        QTest::qWait(50);
        QVERIFY2(searchBarProblem().isEmpty(), qPrintable(searchBarProblem()));
        shot(w->m_matchLabel->parentWidget(), QStringLiteral("06i_search_bar_narrow_long"));
        w->updateMatchLabel();
        w->applyZoom(125);
        QTest::qWait(50);
        QVERIFY2(searchBarProblem().isEmpty(), qPrintable(QStringLiteral("zoomed, width %1: ").arg(w->width()) + searchBarProblem()));
        shot(w, QStringLiteral("06j_search_zoomed"));
        w->applyZoom(100);
        w->resize(keep);
        QTest::qWait(50);
        QVERIFY2(searchBarProblem().isEmpty(), qPrintable(searchBarProblem()));
        shot(w->m_matchLabel->parentWidget(), QStringLiteral("06k_search_bar"));

        // Enter steps through the occurrences of this commit...
        QTest::keyClick(w->m_search, Qt::Key_Return);
        QTest::keyClick(w->m_search, Qt::Key_Return);
        QCOMPARE(diff()->currentHit(), 2);
        QCOMPARE(currentHash(), kid12);
        QCOMPARE(w->m_matchLabel->text(), QStringLiteral("%1/15 · 第 3/4 处").arg(ord));
        QTest::qWait(50); // layout requests (the match label grows)
        shot(diff(), QStringLiteral("06b_search_step"));
        w->findNext(false);
        QCOMPARE(diff()->currentHit(), 1);
        w->findNext(true);
        w->findNext(true);
        QCOMPARE(diff()->currentHit(), 3);
        // ...then goes on to the next matching commit, at its first occurrence
        w->findNext(true);
        const QByteArray next = currentHash();
        QVERIFY(next != kid12);
        QVERIFY(w->m_model->isMatch(w->currentRow()));
        QCOMPARE(w->m_model->matchOrdinal(w->currentRow()), ord % 15 + 1);
        QVERIFY(waitShown(next));
        QCOMPARE(diff()->currentHit(), 0);
        // back: the previous commit, at its last occurrence
        QTest::keyClick(w->m_search, Qt::Key_Return, Qt::ShiftModifier);
        QCOMPARE(currentHash(), kid12);
        QVERIFY(waitShown(kid12));
        QCOMPARE(diff()->currentHit(), 3);
        QCOMPARE(w->m_matchLabel->text(), QStringLiteral("%1/15 · 第 4/4 处").arg(ord));

        // a short detail pane: the occurrence below the fold is scrolled into view
        const QList<int> vsizes = w->m_vsplit->sizes();
        w->m_vsplit->setSizes({vsizes.value(0) + vsizes.value(1) - 160, 160});
        QTest::qWait(50);
        diff()->verticalScrollBar()->setValue(0);
        w->findNext(false);
        w->findNext(false);
        w->findNext(false);
        QCOMPARE(diff()->currentHit(), 0); // the subject, at the top
        QCOMPARE(diff()->verticalScrollBar()->value(), 0);
        w->findNext(true);
        w->findNext(true);
        QCOMPARE(diff()->currentHit(), 2); // the body line
        QVERIFY(diff()->verticalScrollBar()->value() > 0);
        QVERIFY(currentHitVisible());
        QTest::qWait(50); // layout requests (the match label grows)
        shot(w, QStringLiteral("06c_search_reveal"));

        // -S: the string in the added / removed lines, case-sensitive
        const QByteArray kid7 = git(m_work, {QStringLiteral("rev-parse"), QStringLiteral("kid/7")});
        w->setSearchMode(MainWindow::SearchMode::Pickaxe);
        typeSearch(QStringLiteral("k7.txt"));
        QVERIFY(searchSettled(1));
        QVERIFY(waitShown(kid7));
        QVERIFY(QTest::qWaitFor([&] { return diff()->hitCount() == 1; }, 5000));
        QCOMPARE(hitKind(0), quint8(LkAdd));
        QCOMPARE(hitText(0), QStringLiteral("k7.txt"));
        QCOMPARE(diff()->currentHit(), 0);
        QVERIFY(diff()->verticalScrollBar()->value() > 0);
        QVERIFY(currentHitVisible());
        QTest::qWait(50); // layout requests (the match label grows)
        shot(w, QStringLiteral("06d_search_pickaxe"));

        // path search: the file header
        const QByteArray kid9 = git(m_work, {QStringLiteral("rev-parse"), QStringLiteral("kid/9")});
        w->setSearchMode(MainWindow::SearchMode::Path);
        typeSearch(QStringLiteral("K9"));
        QVERIFY(searchSettled(1));
        QVERIFY(waitShown(kid9));
        QVERIFY(QTest::qWaitFor([&] { return diff()->hitCount() == 1; }, 5000));
        QCOMPARE(hitKind(0), quint8(LkFileHeader));
        QCOMPARE(hitText(0), QStringLiteral("k9"));
        QVERIFY(currentHitVisible());
        QTest::qWait(50); // layout requests (the match label grows)
        shot(diff(), QStringLiteral("06e_search_path"));

        w->m_vsplit->setSizes(vsizes);
        w->setSearchMode(MainWindow::SearchMode::Text);

        // a ref name that matched but is folded away: its group shows whole, so it is marked
        typeSearch(QStringLiteral("b/5"));
        QVERIFY(searchSettled(1));
        QVERIFY(waitShown(m_base));
        QVERIFY(QTest::qWaitFor([&] { return diff()->hitCount() == 2; }, 5000));
        QVERIFY2(section(QStringLiteral("分支")).join(QLatin1Char(' ')).contains(QStringLiteral("b/6")),
                 qPrintable(section(QStringLiteral("分支")).join(QLatin1Char('|'))));
        QCOMPARE(hitText(0), QStringLiteral("b/5"));
        QCOMPARE(hitText(1), QStringLiteral("b/5")); // origin/b/5
        QTest::qWait(50);
        shot(diff(), QStringLiteral("06g_search_folded_ref"));
        w->m_search->clear(); // folds back
        QVERIFY(QTest::qWaitFor([&] { return w->m_model->matchCount() == 0; }, 5000));
        QVERIFY(section(QStringLiteral("分支")).join(QLatin1Char(' ')).contains(QStringLiteral("展开全部 6 个")));

        typeSearch(QStringLiteral("BODYONLY kid"));
        QVERIFY(searchSettled(15));
        QVERIFY(showCommit(kid12));
        QVERIFY(QTest::qWaitFor([&] { return diff()->hitCount() == 4; }, 5000));
        w->m_themeMode = MainWindow::ThemeMode::Dark;
        w->applyTheme();
        w->findNext(true);
        QTest::qWait(50); // layout requests (the match label grows)
        shot(w, QStringLiteral("06f_search_dark"));
        w->m_themeMode = MainWindow::ThemeMode::Light;
        w->applyTheme();

        // author + SHA prefix: marked in the list's author / SHA columns and in the header
        typeSearch(QStringLiteral("tester ") + QString::fromLatin1(kid12.left(5)));
        QVERIFY(searchSettled(1));
        QVERIFY(waitShown(kid12));
        QVERIFY2(diff()->hitCount() >= 3, qPrintable(QString::number(diff()->hitCount()))); // name, e-mail, SHA
        QTest::qWait(50);
        shot(w, QStringLiteral("06h_search_author_sha"));

        w->m_search->clear();
        QVERIFY(QTest::qWaitFor([&] { return w->m_model->matchCount() == 0; }, 5000));
        QCOMPARE(diff()->hitCount(), 0);
        QVERIFY(w->m_matchLabel->text().isEmpty());
    }

    // Branch switcher: opens from the chip, fuzzy-filters as you type, Esc clears then closes,
    // Enter switches to the best match.
    void branchPopup()
    {
        QTest::mouseClick(w->m_branchChip, Qt::LeftButton);
        QVERIFY(QTest::qWaitFor([&] { return w->m_branchPopup && w->m_branchPopup->isVisible(); }, 10000));
        BranchPopup* p = w->m_branchPopup;
        shot(p, QStringLiteral("07_branch_popup"));
        QTest::keyClicks(p->m_filter, QStringLiteral("kd15"));
        QCOMPARE(p->m_list->currentIndex().data().toString(), QStringLiteral("kid/15"));
        shot(p, QStringLiteral("08_branch_filter"));
        p->m_filter->clear();
        QTest::keyClicks(p->m_filter, QStringLiteral("fb"));
        QCOMPARE(p->m_list->currentIndex().data().toString(), QStringLiteral("feature/bar"));
        QTest::keyClick(p->m_filter, Qt::Key_Escape);
        QVERIFY(p->m_filter->text().isEmpty());
        QVERIFY(p->isVisible());
        QTest::keyClick(p->m_filter, Qt::Key_Escape);
        QVERIFY(QTest::qWaitFor([&] { return !w->m_branchPopup; }, 5000));

        QTest::mouseClick(w->m_branchChip, Qt::LeftButton);
        QVERIFY(QTest::qWaitFor([&] { return w->m_branchPopup && w->m_branchPopup->isVisible(); }, 10000));
        QTest::keyClicks(w->m_branchPopup->m_filter, QStringLiteral("kd15"));
        QTest::keyClick(w->m_branchPopup->m_filter, Qt::Key_Return);
        QVERIFY(QTest::qWaitFor([&] { return w->m_headName == QLatin1String("kid/15"); }, 15000));
        QCOMPARE(git(m_work, {QStringLiteral("branch"), QStringLiteral("--show-current")}), QByteArray("kid/15"));
    }

    // Deleting local branches from the popup (HEAD is kid/15 now): the current branch and one
    // checked out in another work tree are refused; others get a trash button on the hovered row,
    // a context menu entry and the Delete key. The confirmation, the result and an undo show in
    // a strip inside the popup, which stays open.
    void branchDelete()
    {
        git(m_work, {QStringLiteral("worktree"), QStringLiteral("add"), QStringLiteral("-q"), g_tmp->path() + QStringLiteral("/wt"), QStringLiteral("b/6")});
        git(m_work, {QStringLiteral("branch"), QStringLiteral("-q"), QStringLiteral("-u"), QStringLiteral("origin/b/2"), QStringLiteral("b/2")});
        BranchPopup* p = openPopup();
        QVERIFY(p);
        QWidget* vp = p->m_list->viewport();
        auto rowOf = [&](const QString& name) { return popupRow(p, name); };
        auto hover = [&](const QPoint& pos) { hoverAt(p, pos); };
        auto trashPoint = [&](const QModelIndex& idx) { return buttonPoint(p, idx, BranchPopup::RowButton::Delete); };
        auto promptText = [&] { return UiTest::promptText(p); };
        auto branchExists = [&](const QString& b) {
            return !git(m_work, {QStringLiteral("branch"), QStringLiteral("--list"), b}).isEmpty();
        };

        // the current branch: no button, Delete explains why, nothing is asked
        QTest::keyClicks(p->m_filter, QStringLiteral("kid/15"));
        QCOMPARE(p->m_list->currentIndex().data().toString(), QStringLiteral("kid/15"));
        QCOMPARE(trashPoint(p->m_list->currentIndex()).x(), -1);
        QTest::keyClick(p->m_filter, Qt::Key_Delete);
        QVERIFY2(promptText().contains(QStringLiteral("当前所在的分支")), qPrintable(promptText()));
        QVERIFY(!p->m_promptFn);
        QTest::keyClick(p->m_filter, Qt::Key_Escape); // closes the strip only
        QVERIFY(!p->m_prompt->isVisible());
        QCOMPARE(p->m_filter->text(), QStringLiteral("kid/15"));

        // checked out in another work tree
        p->m_filter->clear();
        QTest::keyClicks(p->m_filter, QStringLiteral("b/6"));
        QCOMPARE(p->m_list->currentIndex().data().toString(), QStringLiteral("b/6"));
        QCOMPARE(trashPoint(p->m_list->currentIndex()).x(), -1);
        QTest::keyClick(p->m_filter, Qt::Key_Delete);
        QVERIFY2(promptText().contains(QStringLiteral("工作树")), qPrintable(promptText()));
        QTest::keyClick(p->m_filter, Qt::Key_Escape);
        p->m_filter->clear();

        // trash button: b/2 is merged into HEAD and pushed
        QModelIndex idx = rowOf(QStringLiteral("b/2"));
        QVERIFY(idx.isValid());
        p->m_list->scrollTo(idx);
        const QPoint trash = trashPoint(idx);
        QVERIFY(trash.x() > 0);
        hover(trash);
        QVERIFY(p->buttonAt(trash) == BranchPopup::RowButton::Delete);
        shot(p, QStringLiteral("09_branch_trash_hover"));
        QTest::mouseClick(vp, Qt::LeftButton, {}, trash);
        QVERIFY(QTest::qWaitFor([&] { return bool(p->m_promptFn); }, 10000));
        QVERIFY(p->isVisible()); // the click did not switch branches
        QVERIFY2(promptText().contains(QStringLiteral("删除本地分支 <b>b/2</b>")) && promptText().contains(QStringLiteral("都已在当前分支中")),
                 qPrintable(promptText()));
        QCOMPARE(p->m_promptAction->text(), QStringLiteral("删除"));
        shot(p, QStringLiteral("10_branch_delete_confirm"));
        QTest::keyClick(p->m_filter, Qt::Key_Return); // Enter confirms while the strip is up
        QVERIFY(QTest::qWaitFor([&] { return promptText().contains(QStringLiteral("已删除分支")) && !rowOf(QStringLiteral("b/2")).isValid(); }, 10000));
        QVERIFY(!branchExists(QStringLiteral("b/2")));
        QCOMPARE(w->m_branchPopup.data(), p);
        QVERIFY(p->isVisible());
        QCOMPARE(git(m_work, {QStringLiteral("branch"), QStringLiteral("--show-current")}), QByteArray("kid/15"));
        shot(p, QStringLiteral("11_branch_deleted_undo"));

        // undo: recreated at the old tip, tracking its upstream again
        QTest::mouseClick(p->m_promptAction, Qt::LeftButton);
        QVERIFY(QTest::qWaitFor([&] { return promptText().contains(QStringLiteral("已恢复分支")) && rowOf(QStringLiteral("b/2")).isValid(); }, 10000));
        QCOMPARE(git(m_work, {QStringLiteral("rev-parse"), QStringLiteral("b/2")}), m_base);
        QCOMPARE(git(m_work, {QStringLiteral("rev-parse"), QStringLiteral("--abbrev-ref"), QStringLiteral("b/2@{upstream}")}), QByteArray("origin/b/2"));
        QTest::mouseClick(p->m_promptClose, Qt::LeftButton);
        QVERIFY(!p->m_prompt->isVisible());

        // Context menu. It is built but not popped up: when a menu window hides, the offscreen
        // platform deactivates the application and Qt then closes every popup (a desktop
        // platform keeps the branch popup open, as with nested menus).
        idx = rowOf(QStringLiteral("kid/15"));
        p->m_list->scrollTo(idx);
        std::unique_ptr<QMenu> menu(p->rowMenu(p->m_list->visualRect(idx).center()));
        QVERIFY(menu);
        QAction* del = menu->findChild<QAction*>(QStringLiteral("deleteBranch"));
        QVERIFY(del && !del->isEnabled()); // disabled on the current branch
        QVERIFY(del->text().contains(QStringLiteral("当前分支")));

        // ... enabled on feature/bar, whose 2 commits HEAD does not have: a stronger warning
        idx = rowOf(QStringLiteral("feature/bar"));
        p->m_list->scrollTo(idx);
        menu.reset(p->rowMenu(p->m_list->visualRect(idx).center()));
        QVERIFY(menu);
        del = menu->findChild<QAction*>(QStringLiteral("deleteBranch"));
        QVERIFY(del && del->isEnabled());
        menu->adjustSize();
        shot(menu.get(), QStringLiteral("12_branch_menu"));
        del->trigger();
        menu.reset();
        QVERIFY(QTest::qWaitFor([&] { return bool(p->m_promptFn); }, 10000));
        QVERIFY2(promptText().contains(QStringLiteral("有 2 个提交不在当前分支中")) && promptText().contains(QStringLiteral("reflog")),
                 qPrintable(promptText()));
        QCOMPARE(p->m_promptAction->text(), QStringLiteral("仍然删除"));
        shot(p, QStringLiteral("13_branch_delete_unmerged"));
        QTest::mouseClick(p->m_promptAction, Qt::LeftButton);
        QVERIFY(QTest::qWaitFor([&] { return !rowOf(QStringLiteral("feature/bar")).isValid(); }, 10000));
        QVERIFY(!branchExists(QStringLiteral("feature/bar")));
        QVERIFY(p->isVisible());

        QTest::keyClick(p->m_filter, Qt::Key_Escape); // strip
        QTest::keyClick(p->m_filter, Qt::Key_Escape); // popup
        QVERIFY(QTest::qWaitFor([&] { return !w->m_branchPopup; }, 5000));
    }

    // Preview (HEAD is kid/15): Ctrl+Enter or the eye button shows that branch's history only,
    // without switching; a bar names both branches and offers switching or leaving.
    void branchPreview()
    {
        const QByteArray kid3 = git(m_work, {QStringLiteral("rev-parse"), QStringLiteral("kid/3")});
        const int all = git(m_work, {QStringLiteral("rev-list"), QStringLiteral("--all"), QStringLiteral("--count")}).toInt(); // the --all log
        BranchPopup* p = openPopup();
        QVERIFY(p);
        QVERIFY(buttonPoint(p, popupRow(p, QStringLiteral("kid/15")), BranchPopup::RowButton::Preview).x() < 0); // current
        QTest::keyClicks(p->m_filter, QStringLiteral("kid/3"));
        QCOMPARE(p->m_list->currentIndex().data().toString(), QStringLiteral("kid/3"));
        const QPoint eye = buttonPoint(p, p->m_list->currentIndex(), BranchPopup::RowButton::Preview);
        QVERIFY(eye.x() > 0);
        hoverAt(p, eye);
        shot(p, QStringLiteral("14_branch_preview_hover"));
        QTest::keyClick(p->m_filter, Qt::Key_Return, Qt::ControlModifier);
        QVERIFY(QTest::qWaitFor([&] { return !w->m_branchPopup; }, 5000));
        QVERIFY(w->previewing());
        QCOMPARE(w->m_preview.name, QStringLiteral("kid/3"));
        // kid/3, BASE, root; no local-changes rows
        QVERIFY(QTest::qWaitFor([&] { return w->m_logDone && w->m_statusReady && w->m_model->count() == 3; }, 15000));
        QVERIFY(QTest::qWaitFor([&] { return w->currentRow() >= 0 && w->m_model->at(w->currentRow()).hash == kid3; }, 5000));
        QVERIFY(QTest::qWaitFor([&] { return w->m_shownResult && w->m_shownResult->req.hash == kid3 && w->m_shownKey == w->m_curKey; }, 10000));
        QCOMPARE(w->m_scopeBtn->text(), QStringLiteral("预览：kid/3"));
        QVERIFY(w->m_previewBar && w->m_previewBar->isVisible());
        QVERIFY2(w->m_previewText->text().contains(QStringLiteral("<b>kid/3</b>")) && w->m_previewText->text().contains(QStringLiteral("<b>kid/15</b>")),
                 qPrintable(w->m_previewText->text()));
        QCOMPARE(w->m_previewSwitch->text(), QStringLiteral("切换到此分支"));
        QCOMPARE(git(m_work, {QStringLiteral("branch"), QStringLiteral("--show-current")}), QByteArray("kid/15"));
        shot(w, QStringLiteral("15_branch_preview"));

        // a remote branch through its eye button; then leave the preview
        p = openPopup();
        QVERIFY(p);
        QTest::keyClicks(p->m_filter, QStringLiteral("origin/r/1"));
        QCOMPARE(p->m_list->currentIndex().data().toString(), QStringLiteral("origin/r/1"));
        const QPoint eye2 = buttonPoint(p, p->m_list->currentIndex(), BranchPopup::RowButton::Preview);
        QVERIFY(eye2.x() > 0);
        QTest::mouseClick(p->m_list->viewport(), Qt::LeftButton, {}, eye2);
        QVERIFY(QTest::qWaitFor([&] { return !w->m_branchPopup; }, 5000));
        QVERIFY(w->m_preview.remote && w->m_preview.name == QLatin1String("origin/r/1"));
        QVERIFY(QTest::qWaitFor([&] { return w->m_logDone && w->m_model->count() == 2; }, 15000));
        QCOMPARE(w->m_previewSwitch->text(), QStringLiteral("检出为本地分支 r/1"));
        QTest::mouseClick(w->m_previewExit, Qt::LeftButton);
        QVERIFY(!w->previewing());
        QVERIFY(!w->m_previewBar->isVisible());
        QCOMPARE(w->m_scopeBtn->text(), QStringLiteral("全部引用"));
        QVERIFY(QTest::qWaitFor([&] { return w->m_logDone && w->m_model->count() == all; }, 15000));

        // switching from the bar ends the preview
        p = openPopup();
        QVERIFY(p);
        QTest::keyClicks(p->m_filter, QStringLiteral("kid/3"));
        QTest::keyClick(p->m_filter, Qt::Key_Return, Qt::ControlModifier);
        QVERIFY(QTest::qWaitFor([&] { return w->previewing() && w->m_logDone && w->m_model->count() == 3; }, 15000));
        QTest::mouseClick(w->m_previewSwitch, Qt::LeftButton);
        QVERIFY(QTest::qWaitFor([&] { return !w->previewing() && w->m_headName == QLatin1String("kid/3"); }, 15000));
        QCOMPARE(git(m_work, {QStringLiteral("branch"), QStringLiteral("--show-current")}), QByteArray("kid/3"));
        QVERIFY(QTest::qWaitFor([&] { return w->m_logDone && w->m_model->count() == all; }, 15000));
    }

    // Branch comparison (HEAD is kid/3): the context menu of a branch compares it (old side) with
    // the current branch, or with another one picked from a list. The detail pane shows the diff of
    // the two tips, names the branches and counts the commits each has that the other lacks; the
    // sides can be swapped, and "返回当前提交" leaves the comparison.
    void branchCompare()
    {
        const QByteArray mainTip = git(m_work, {QStringLiteral("rev-parse"), QStringLiteral("main")});
        const QByteArray kid3 = git(m_work, {QStringLiteral("rev-parse"), QStringLiteral("kid/3")});
        QCOMPARE(git(m_work, {QStringLiteral("branch"), QStringLiteral("--show-current")}), QByteArray("kid/3"));
        BranchPopup* p = openPopup();
        QVERIFY(p);
        // the context menu of a row, built but not popped up (see branchDelete)
        auto menuOf = [&](const QString& name) {
            const QModelIndex idx = popupRow(p, name);
            if (!idx.isValid())
                return std::unique_ptr<QMenu>();
            p->m_list->scrollTo(idx);
            return std::unique_ptr<QMenu>(p->rowMenu(p->m_list->visualRect(idx).center()));
        };
        auto action = [](const std::unique_ptr<QMenu>& m, const char* name) { return m ? m->findChild<QAction*>(QString::fromLatin1(name)) : nullptr; };
        // the comparison shown: of these tips, with the header fully built
        auto shownRange = [&](const QByteArray& base, const QByteArray& hash) {
            return QTest::qWaitFor(
                [&] {
                    return w->m_shownResult && w->m_shownKey == w->m_curKey && w->m_shownResult->req.kind == DiffRequest::Range &&
                           w->m_shownResult->req.base == base && w->m_shownResult->req.hash == hash && diff()->lineCount() > 0;
                },
                15000);
        };

        // the current branch is not compared with itself; the other entry is there
        auto menu = menuOf(QStringLiteral("kid/3"));
        QVERIFY(menu);
        QVERIFY(action(menu, "compareCurrent") && !action(menu, "compareCurrent")->isEnabled());
        QVERIFY(action(menu, "compareOther") && action(menu, "compareOther")->isEnabled());

        // main (old) against the current branch kid/3 (new)
        menu = menuOf(QStringLiteral("main"));
        QAction* cur = action(menu, "compareCurrent");
        QVERIFY(cur && cur->isEnabled());
        QCOMPARE(cur->text(), QStringLiteral("与当前分支比较"));
        menu->adjustSize();
        shot(menu.get(), QStringLiteral("20_branch_compare_menu"));
        cur->trigger();
        menu.reset(); // before the popup (its parent) is deleted
        QVERIFY(QTest::qWaitFor([&] { return !w->m_branchPopup; }, 5000));
        QVERIFY(shownRange(mainTip, kid3));
        QVERIFY(w->rangeNamed(w->m_shownResult->req));
        QVERIFY2(w->m_diffTitle->text().contains(QStringLiteral("<b>main</b> → <b>kid/3</b>")), qPrintable(w->m_diffTitle->text()));
        QVERIFY2(section(QStringLiteral("旧")).join(QLatin1Char(' ')).contains(QStringLiteral("main")), qPrintable(section(QStringLiteral("旧")).join(QLatin1Char('|'))));
        QVERIFY2(section(QStringLiteral("新")).join(QLatin1Char(' ')).contains(QStringLiteral("kid/3")), qPrintable(section(QStringLiteral("新")).join(QLatin1Char('|'))));
        QCOMPARE(diff()->m_lines.front().text, QStringLiteral("比较两个分支"));
        QCOMPARE(w->m_files->fileModel()->count(), 2); // main.txt gone, k3.txt new
        // what each side has that the other lacks: main's own commit, and kid/3's
        QVERIFY(QTest::qWaitFor([&] { return !section(QStringLiteral("提交")).isEmpty(); }, 10000));
        QCOMPARE(section(QStringLiteral("提交")).value(0), QStringLiteral("main 独有 1 个提交，kid/3 独有 1 个提交"));
        QVERIFY(linkPoint(QStringLiteral("swap:")).x() >= 0 && linkPoint(QStringLiteral("back:")).x() >= 0);
        shot(w, QStringLiteral("21_branch_compare"));

        // swap the sides: no second query, the counts turn around too
        QVERIFY(clickLink(QStringLiteral("swap:")));
        QVERIFY(shownRange(kid3, mainTip));
        QVERIFY(w->m_diffTitle->text().contains(QStringLiteral("<b>kid/3</b> → <b>main</b>")));
        QVERIFY(QTest::qWaitFor([&] { return section(QStringLiteral("提交")).value(0) == QStringLiteral("kid/3 独有 1 个提交，main 独有 1 个提交"); }, 5000));

        // back to the commit selected in the list
        QVERIFY(clickLink(QStringLiteral("back:")));
        QVERIFY(QTest::qWaitFor([&] { return w->m_shownResult && w->m_shownKey == w->m_curKey && w->m_shownResult->req.kind == DiffRequest::Commit; }, 10000));

        // against a branch picked from a list: all others, the local ones first, not itself
        p = openPopup();
        QVERIFY(p);
        menu = menuOf(QStringLiteral("kid/3"));
        QAction* other = action(menu, "compareOther");
        QVERIFY(other && other->isEnabled());
        other->trigger();
        menu.reset();
        QVERIFY(QTest::qWaitFor([&] { return !w->m_branchPopup && w->m_picker && w->m_picker->isVisible(); }, 5000));
        PickerPopup* pk = w->m_picker;
        const QStringList texts = pickerTexts(pk);
        QVERIFY2(!texts.contains(QStringLiteral("kid/3")) && texts.contains(QStringLiteral("main")) && texts.contains(QStringLiteral("origin/b/2")),
                 qPrintable(texts.join(QLatin1Char('|'))));
        QVERIFY(texts.indexOf(QStringLiteral("main")) < texts.indexOf(QStringLiteral("origin/b/2")));
        QVERIFY(texts.value(0).startsWith(QStringLiteral("本地分支")));
        QVERIFY(texts.filter(QStringLiteral("远程分支")).size() == 1);
        shot(pk, QStringLiteral("22_branch_compare_picker"));
        QTest::keyClicks(pk->m_filter, QStringLiteral("origin/b/2"));
        QCOMPARE(pk->m_list->currentIndex().data().toString(), QStringLiteral("origin/b/2"));
        QTest::keyClick(pk->m_filter, Qt::Key_Return);
        QVERIFY(shownRange(kid3, m_base)); // origin/b/2 is BASE: kid/3 is one commit ahead of it
        QVERIFY(w->m_diffTitle->text().contains(QStringLiteral("<b>kid/3</b> → <b>origin/b/2</b>")));
        QCOMPARE(w->m_files->fileModel()->count(), 1); // k3.txt removed
        QVERIFY(QTest::qWaitFor([&] { return section(QStringLiteral("提交")).value(0) == QStringLiteral("kid/3 独有 1 个提交，origin/b/2 独有 0 个提交"); }, 10000));

        // two commits compared from the commit list are not branches: no names, no counts
        w->showRangeDiff(m_base, kid3);
        QVERIFY(shownRange(m_base, kid3));
        QVERIFY(!w->rangeNamed(w->m_shownResult->req));
        QCOMPARE(diff()->m_lines.front().text, QStringLiteral("比较两个版本"));
        QVERIFY(section(QStringLiteral("提交")).isEmpty());
        QVERIFY(clickLink(QStringLiteral("back:")));
        QVERIFY(QTest::qWaitFor([&] { return w->m_shownResult && w->m_shownKey == w->m_curKey && w->m_shownResult->req.kind == DiffRequest::Commit; }, 10000));

        // a branch name may hold "%2": the count line must not substitute into it
        git(m_work, {QStringLiteral("branch"), QStringLiteral("pct%2"), QStringLiteral("main")});
        auto dropPct = qScopeGuard([&] { git(m_work, {QStringLiteral("branch"), QStringLiteral("-q"), QStringLiteral("-D"), QStringLiteral("pct%2")}); });
        p = openPopup();
        QVERIFY(p);
        QVERIFY(QTest::qWaitFor([&] { return popupRow(p, QStringLiteral("pct%2")).isValid(); }, 10000));
        menu = menuOf(QStringLiteral("pct%2"));
        QVERIFY(action(menu, "compareCurrent") && action(menu, "compareCurrent")->isEnabled());
        action(menu, "compareCurrent")->trigger();
        menu.reset();
        QVERIFY(shownRange(mainTip, kid3));
        QVERIFY(QTest::qWaitFor([&] { return !section(QStringLiteral("提交")).isEmpty(); }, 10000));
        QCOMPARE(section(QStringLiteral("提交")).value(0), QStringLiteral("pct%2 独有 1 个提交，kid/3 独有 1 个提交")); // same tip as main
        QVERIFY(clickLink(QStringLiteral("back:")));
        QVERIFY(QTest::qWaitFor([&] { return w->m_shownResult && w->m_shownKey == w->m_curKey && w->m_shownResult->req.kind == DiffRequest::Commit; }, 10000));
    }

    // Work trees (b/6 is checked out in <tmp>/wt): listed in the popup and opened in a window of
    // their own; choosing a branch checked out there offers that work tree instead of failing.
    void worktrees()
    {
        BranchPopup* p = openPopup();
        QVERIFY(p);
        QVector<QModelIndex> trees;
        QAbstractItemModel* model = p->m_list->model();
        bool header = false;
        for (int r = 0; r < model->rowCount(); ++r) {
            const QModelIndex idx = model->index(r, 0);
            if (p->worktreeAt(idx))
                trees << idx;
            header = header || idx.data().toString().startsWith(QStringLiteral("工作树 · 2"));
        }
        QCOMPARE(trees.size(), qsizetype(2));
        QVERIFY(header);
        const WorktreeEntry here = *p->worktreeAt(trees[0]); // copies: the popup goes away below
        const WorktreeEntry other = *p->worktreeAt(trees[1]);
        QVERIFY(here.current && !other.current);
        QCOMPARE(here.branch, QStringLiteral("kid/3"));
        QCOMPARE(other.branch, QStringLiteral("b/6"));
        QCOMPARE(QFileInfo(other.path).canonicalFilePath(), QFileInfo(g_tmp->path() + QStringLiteral("/wt")).canonicalFilePath());
        // the footer button jumps to the group (from a filtered list, too) and selects the other tree
        QVERIFY(p->m_treesBtn->isVisible());
        QCOMPARE(p->m_treesBtn->text(), QStringLiteral("工作树 · 2"));
        QTest::keyClicks(p->m_filter, QStringLiteral("kid"));
        QTest::mouseClick(p->m_treesBtn, Qt::LeftButton);
        QVERIFY(p->m_filter->text().isEmpty());
        QVERIFY(p->worktreeAt(p->m_list->currentIndex()) && !p->worktreeAt(p->m_list->currentIndex())->current);
        QVERIFY(p->m_list->viewport()->rect().contains(p->m_list->visualRect(p->m_list->currentIndex())));
        shot(p, QStringLiteral("16_worktree_list"));

        // this window's own work tree: nothing to open
        p->m_list->setCurrentIndex(popupRow(p, here.path)); // the list was rebuilt meanwhile
        QTest::keyClick(p->m_filter, Qt::Key_Return);
        QVERIFY2(promptText(p).contains(QStringLiteral("当前窗口")), qPrintable(promptText(p)));
        QTest::keyClick(p->m_filter, Qt::Key_Escape);

        // b/6 lives in the other work tree: Enter explains and offers it
        QTest::keyClicks(p->m_filter, QStringLiteral("b/6"));
        QCOMPARE(p->m_list->currentIndex().data().toString(), QStringLiteral("b/6"));
        QTest::keyClick(p->m_filter, Qt::Key_Return);
        QVERIFY2(promptText(p).contains(QStringLiteral("已在工作树")), qPrintable(promptText(p)));
        QCOMPARE(p->m_promptAction->text(), QStringLiteral("打开该工作树"));
        QVERIFY(p->isVisible());
        QCOMPARE(git(m_work, {QStringLiteral("branch"), QStringLiteral("--show-current")}), QByteArray("kid/3"));
        shot(p, QStringLiteral("17_branch_in_worktree"));
        QCOMPARE(mainWindows().size(), qsizetype(1));
        QTest::keyClick(p->m_filter, Qt::Key_Return); // the strip's action
        QVERIFY(QTest::qWaitFor([&] { return !w->m_branchPopup && mainWindows().size() == 2; }, 10000));
        QPointer<MainWindow> nw;
        for (MainWindow* m : mainWindows())
            if (m != w)
                nw = m;
        QVERIFY(nw);
        QVERIFY(QTest::qWaitFor([&] { return nw->m_logDone && nw->m_statusReady; }, 20000));
        QCOMPARE(nw->m_headName, QStringLiteral("b/6"));
        QCOMPARE(QFileInfo(nw->m_opts.repo.root).canonicalFilePath(), QFileInfo(other.path).canonicalFilePath());
        shot(nw, QStringLiteral("18_worktree_window"));

        // opening it again brings that window up instead of another one
        w->openWorktreeWindow(nw->m_opts.repo.root);
        QCOMPARE(mainWindows().size(), qsizetype(2));

        // the repository path menu offers them in a picker (the menu is built, not popped up)
        PickerPopup* pk = openWorktreePicker(QStringLiteral("工作树 · 2…"));
        QVERIFY(pk);
        QCOMPARE(pickerTexts(pk), QStringList({QStringLiteral("work"), QStringLiteral("wt")}));
        QVERIFY(!pk->selectable(0)); // this window's
        QVERIFY(pk->selectable(1));
        QTest::keyClicks(pk->m_filter, QStringLiteral("b/6")); // the branch matches too
        QCOMPARE(pickerTexts(pk), QStringList({QStringLiteral("wt")}));
        QCOMPARE(pk->m_list->currentIndex().data().toString(), QStringLiteral("wt"));
        shot(pk, QStringLiteral("19_repo_worktree_picker"));
        QTest::keyClick(pk->m_filter, Qt::Key_Return); // already open: activates it
        QVERIFY(QTest::qWaitFor([&] { return !w->m_picker; }, 5000));
        QCOMPARE(mainWindows().size(), qsizetype(2));
        nw->close();
        QVERIFY(QTest::qWaitFor([&] { return !nw; }, 5000));
    }

    // 更新当前分支 (git pull --rebase --autostash): the upstream's new commits come in, the local
    // commit is rebased on top of them, the uncommitted change survives; the result says what
    // happened. A rebase conflict stops half-way and offers aborting it, which restores all.
    // In clones of their own, so the fixture of the other tests stays as it is.
    void pullBranch()
    {
        const QString root = g_tmp->path();
        const QString remote = root + QStringLiteral("/pull-origin.git");
        const QString mine = root + QStringLiteral("/pull-mine"), theirs = root + QStringLiteral("/pull-theirs");
        git(root, {QStringLiteral("clone"), QStringLiteral("-q"), QStringLiteral("--bare"), root + QStringLiteral("/origin.git"), remote});
        for (const QString& d : {mine, theirs}) {
            git(root, {QStringLiteral("clone"), QStringLiteral("-q"), QStringLiteral("-c"), QStringLiteral("core.autocrlf=false"),
                       QStringLiteral("-b"), QStringLiteral("main"), remote, d});
            git(d, {QStringLiteral("config"), QStringLiteral("user.name"), QStringLiteral("tester")});
            git(d, {QStringLiteral("config"), QStringLiteral("user.email"), QStringLiteral("tester@example.com")});
        }
        auto write = [](const QString& dir, const QString& file, const QByteArray& text) {
            QFile f(dir + QLatin1Char('/') + file);
            if (!f.open(QIODevice::WriteOnly) || f.write(text) != text.size())
                qWarning("could not write %s", qPrintable(f.fileName()));
        };
        auto commit = [&](const QString& dir, const QString& file, const QByteArray& text) {
            write(dir, file, text);
            git(dir, {QStringLiteral("add"), file});
            git(dir, {QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("add ") + file});
        };
        auto changes = [&] {
            return git(mine, {QStringLiteral("status"), QStringLiteral("--porcelain"), QStringLiteral("--untracked-files=no")});
        };
        commit(theirs, QStringLiteral("t1.txt"), "t1\n");
        commit(theirs, QStringLiteral("t2.txt"), "t2\n");
        git(theirs, {QStringLiteral("push"), QStringLiteral("-q"), QStringLiteral("origin"), QStringLiteral("main")});
        commit(mine, QStringLiteral("m.txt"), "mine\n");
        write(mine, QStringLiteral("a.txt"), "changed, not committed\n");
        QCOMPARE(changes(), QByteArray("M a.txt"));

        LaunchOptions opts;
        opts.repo = RepoInfo::discover(mine);
        QVERIFY(opts.repo.valid());
        std::unique_ptr<MainWindow> pw(new MainWindow(opts));
        pw->resize(1200, 800);
        pw->show();
        QVERIFY(QTest::qWaitForWindowExposed(pw.get()));
        QVERIFY(QTest::qWaitFor([&] { return pw->m_logDone && pw->m_refsReady && pw->m_statusReady; }, 20000));
        auto open = [&]() -> BranchPopup* {
            QTest::mouseClick(pw->m_branchChip, Qt::LeftButton);
            if (!QTest::qWaitFor([&] { return pw->m_branchPopup && pw->m_branchPopup->isVisible(); }, 10000))
                return nullptr;
            return pw->m_branchPopup;
        };
        auto close = [&](BranchPopup* p) {
            if (p->m_prompt->isVisible())
                QTest::keyClick(p->m_filter, Qt::Key_Escape); // the strip
            QTest::keyClick(p->m_filter, Qt::Key_Escape);
            return QTest::qWaitFor([&] { return !pw->m_branchPopup; }, 5000);
        };

        // from the popup: 2 commits come in, the local one goes on top, a.txt is still changed
        BranchPopup* p = open();
        QVERIFY(p);
        QVERIFY(p->m_pullBtn->isEnabled());
        QVERIFY2(p->m_pullBtn->toolTip().contains(QStringLiteral("origin/main")), qPrintable(p->m_pullBtn->toolTip()));
        QVERIFY2(p->m_fetchBtn->toolTip().contains(QStringLiteral("不改动本地分支")), qPrintable(p->m_fetchBtn->toolTip()));
        shot(p, QStringLiteral("17b_pull_footer"));
        QTest::mouseClick(p->m_pullBtn, Qt::LeftButton);
        QVERIFY(QTest::qWaitFor([&] { return promptText(p).contains(QStringLiteral("已更新分支")); }, 30000));
        QVERIFY2(promptText(p).contains(QStringLiteral("拉取了 2 个新提交")) && promptText(p).contains(QStringLiteral("本地的 1 个提交已变基")),
                 qPrintable(promptText(p)));
        QVERIFY(pw->m_remoteOp == RemoteOp::None);
        QCOMPARE(p->m_pullBtn->text(), QStringLiteral("更新当前分支"));
        QCOMPARE(git(mine, {QStringLiteral("rev-list"), QStringLiteral("--count"), QStringLiteral("HEAD..origin/main")}), QByteArray("0"));
        QCOMPARE(git(mine, {QStringLiteral("rev-list"), QStringLiteral("--count"), QStringLiteral("origin/main..HEAD")}), QByteArray("1"));
        QCOMPARE(changes(), QByteArray("M a.txt"));
        QVERIFY(git(mine, {QStringLiteral("stash"), QStringLiteral("list")}).isEmpty());
        shot(p, QStringLiteral("17c_pull_done"));
        QVERIFY(close(p));

        // from the More menu, nothing new: said in the status bar
        QAction* pull = pw->findChild<QAction*>(QStringLiteral("pull"));
        QVERIFY(pull);
        pull->trigger();
        auto statusSays = [&](const QString& s) {
            for (QLabel* l : pw->findChildren<QLabel*>())
                if (l->text().contains(s) || l->toolTip().contains(s))
                    return true;
            return false;
        };
        // ...naming what it compared, so that it is plain the remote was asked
        QVERIFY(QTest::qWaitFor([&] { return statusSays(QStringLiteral("已是最新")); }, 30000));
        QVERIFY(statusSays(QStringLiteral("origin/main 的最新提交")) && statusSays(QStringLiteral("本地有 1 个提交尚未推送")));

        // from the toolbar refresh button: reloads and pulls with rebase
        commit(theirs, QStringLiteral("r.txt"), "refresh pull\n");
        git(theirs, {QStringLiteral("push"), QStringLiteral("-q"), QStringLiteral("origin"), QStringLiteral("main")});
        QTest::mouseClick(pw->m_refreshBtn, Qt::LeftButton);
        QVERIFY(QTest::qWaitFor([&] { return statusSays(QStringLiteral("拉取了 1 个新提交")); }, 30000));
        QVERIFY(statusSays(QStringLiteral("本地的 1 个提交已变基")));
        QVERIFY(pw->m_remoteOp == RemoteOp::None);
        QCOMPARE(git(mine, {QStringLiteral("rev-list"), QStringLiteral("--count"), QStringLiteral("HEAD..origin/main")}), QByteArray("0"));
        QCOMPARE(git(mine, {QStringLiteral("rev-list"), QStringLiteral("--count"), QStringLiteral("origin/main..HEAD")}), QByteArray("1"));
        QCOMPARE(changes(), QByteArray("M a.txt"));

        // a conflict (both add m.txt): the rebase stops; aborting it puts everything back
        commit(theirs, QStringLiteral("m.txt"), "theirs\n");
        git(theirs, {QStringLiteral("push"), QStringLiteral("-q"), QStringLiteral("origin"), QStringLiteral("main")});
        const QByteArray tip = git(mine, {QStringLiteral("rev-parse"), QStringLiteral("HEAD")});
        p = open();
        QVERIFY(p);
        QTest::mouseClick(p->m_pullBtn, Qt::LeftButton);
        QVERIFY(QTest::qWaitFor([&] { return promptText(p).contains(QStringLiteral("变基遇到冲突")); }, 30000));
        QVERIFY2(promptText(p).contains(QStringLiteral("m.txt")), qPrintable(promptText(p)));
        QCOMPARE(p->m_promptAction->text(), QStringLiteral("中止变基"));
        QVERIFY(pw->rebaseInProgress());
        shot(p, QStringLiteral("17d_pull_conflict"));
        QTest::mouseClick(p->m_promptAction, Qt::LeftButton);
        QVERIFY(QTest::qWaitFor([&] { return promptText(p).contains(QStringLiteral("已中止变基")); }, 15000));
        QVERIFY(!pw->rebaseInProgress());
        QCOMPARE(git(mine, {QStringLiteral("branch"), QStringLiteral("--show-current")}), QByteArray("main"));
        QCOMPARE(git(mine, {QStringLiteral("rev-parse"), QStringLiteral("HEAD")}), tip);
        QCOMPARE(changes(), QByteArray("M a.txt")); // the autostash is back
        QVERIFY(close(p));

        // the upstream deleted on the remote: nothing to pull, the button says why
        git(mine, {QStringLiteral("push"), QStringLiteral("-q"), QStringLiteral("origin"), QStringLiteral("HEAD:refs/heads/gone")});
        git(mine, {QStringLiteral("switch"), QStringLiteral("-q"), QStringLiteral("-c"), QStringLiteral("gone"), QStringLiteral("--track"),
                   QStringLiteral("origin/gone")});
        git(mine, {QStringLiteral("push"), QStringLiteral("-q"), QStringLiteral("origin"), QStringLiteral("--delete"), QStringLiteral("gone")});
        p = open();
        QVERIFY(p);
        QVERIFY(!p->m_pullBtn->isEnabled());
        QVERIFY2(p->m_pullBtn->toolTip().contains(QStringLiteral("已在远程删除")), qPrintable(p->m_pullBtn->toolTip()));

        // once the rebase has begun, a pull cannot be cancelled (it would go on without us)
        auto* fake = new QProcess(pw.get());
        pw->m_fetchProc = fake;
        pw->m_remoteOp = RemoteOp::Pull;
        pw->m_fetchOut = "Created autostash: 1234567\n";
        pw->cancelRemoteOp();
        QVERIFY(pw->m_fetchProc == fake);
        QVERIFY(!pw->m_fetchCancel->isEnabled());
        QCOMPARE(p->m_pullBtn->text(), QStringLiteral("取消更新"));
        QVERIFY(!p->m_pullBtn->isEnabled());
        pw->m_fetchOut = "Receiving objects:  50% (1/2)\r"; // still fetching: it can
        pw->updateRemoteStatus();
        QVERIFY(pw->m_fetchCancel->isEnabled());
        QVERIFY(p->m_pullBtn->isEnabled());
        pw->cancelRemoteOp();
        QVERIFY(!pw->m_fetchProc);
        QVERIFY(pw->m_remoteOp == RemoteOp::None);
        QVERIFY(!p->m_pullBtn->isEnabled()); // the upstream is still gone
        // the More menu checks it, too (reported in the open popup)
        pull->trigger();
        QVERIFY(QTest::qWaitFor([&] { return promptText(p).contains(QStringLiteral("已在远程删除")); }, 15000));
        QVERIFY(pw->m_remoteOp == RemoteOp::None);

        // A remote that never answers (the ext:: command waits for input that never comes):
        // after a while the progress says so; at the timeout the pull is stopped, together with
        // the processes it started, and reported as failed, with the likely causes.
        git(mine, {QStringLiteral("switch"), QStringLiteral("-q"), QStringLiteral("main")});
        git(mine, {QStringLiteral("config"), QStringLiteral("protocol.ext.allow"), QStringLiteral("always")});
        git(mine, {QStringLiteral("remote"), QStringLiteral("set-url"), QStringLiteral("origin"),
                   QStringLiteral("ext::git hash-object --stdin")});
        pull->trigger();
        QVERIFY(QTest::qWaitFor([&] { return pw->m_fetchProc && pw->m_fetchProc->state() == QProcess::Running; }, 15000));
        QVERIFY(pw->waitingOnRemote());
        pw->m_fetchHeard -= 1000 * (MainWindow::kRemoteQuietNoticeSecs + 1);
        pw->updateRemoteStatus();
        QVERIFY2(pw->m_fetchLabel->text().contains(QStringLiteral("秒无响应")), qPrintable(pw->m_fetchLabel->text()));
        QVERIFY2(p->m_fetchLabel->text().contains(QStringLiteral("秒无响应")), qPrintable(p->m_fetchLabel->text()));
        QVERIFY(p->m_fetchLabel->toolTip().contains(QStringLiteral("超时")));
        shot(p, QStringLiteral("17e_pull_quiet"));
#ifdef Q_OS_WIN
        QVector<quint32> started; // git fetch, git remote-ext, the command
        QVERIFY(QTest::qWaitFor([&] {
            started = descendants(quint32(pw->m_fetchProc->processId()));
            return started.size() >= 3;
        }, 15000));
#endif
        pw->m_fetchHeard -= 1000 * MainWindow::kRemoteTimeoutSecs;
        pw->onRemoteTick();
        QVERIFY(!pw->m_fetchProc);
        QVERIFY(pw->m_remoteOp == RemoteOp::None);
        QVERIFY2(promptText(p).contains(QStringLiteral("更新分支 “main” 失败")) && promptText(p).contains(QStringLiteral("超时")),
                 qPrintable(promptText(p)));
#ifdef Q_OS_WIN
        for (quint32 pid : started)
            QVERIFY2(QTest::qWaitFor([&] { return !alive(pid); }, 5000), qPrintable(QString::number(pid)));
#endif
        shot(p, QStringLiteral("17f_pull_timeout"));

        // a failed fetch shows in the strip as well (not only in a tooltip): the cause in plain
        // words first, then what git said
        git(mine, {QStringLiteral("remote"), QStringLiteral("set-url"), QStringLiteral("origin"), root + QStringLiteral("/no-such.git")});
        QTest::mouseClick(p->m_fetchBtn, Qt::LeftButton);
        QVERIFY(QTest::qWaitFor([&] { return promptText(p).contains(QStringLiteral("获取远程更新失败")); }, 30000));
        QVERIFY2(promptText(p).contains(QStringLiteral("远程没有这个仓库")) &&
                     promptText(p).contains(QStringLiteral("does not appear to be a git repository")),
                 qPrintable(promptText(p)));
        QCOMPARE(p->m_fetchLabel->text(), QStringLiteral("获取失败"));
        shot(p, QStringLiteral("17g_fetch_failed"));
        QVERIFY(close(p));
    }

    // Lists that can grow long are searchable pickers that stay inside the screen: many work
    // trees with long names, the refs of a commit with many of them; long messages are shortened
    // (status bar, message boxes); --first-parent moved from the top bar into the scope menu.
    void bounded()
    {
        const QRect avail = w->screen()->availableGeometry();
        auto inside = [&](QWidget* p) {
            const QRect g = p->frameGeometry();
            return avail.contains(g) ? QString() : QStringLiteral("%1 outside %2").arg(rectText(g), rectText(avail));
        };

        // ---- 30 more work trees, with long names
        const QString longPart = QStringLiteral("feature-with-a-really-long-descriptive-worktree-name-");
        for (int i = 1; i <= 30; ++i)
            git(m_work, {QStringLiteral("worktree"), QStringLiteral("add"), QStringLiteral("-q"), QStringLiteral("--detach"),
                         QStringLiteral("--no-checkout"), g_tmp->path() + QStringLiteral("/%1%2").arg(longPart).arg(i), QStringLiteral("HEAD")});
        PickerPopup* pk = openWorktreePicker(QStringLiteral("工作树 · 32…"));
        QVERIFY(pk);
        QCOMPARE(pk->m_title->text(), QStringLiteral("本仓库的工作树 · 32"));
        const QStringList texts = pickerTexts(pk);
        QCOMPARE(texts.size(), qsizetype(32));
        // main work tree first, the rest in natural order (2 before 10)
        QCOMPARE(texts.at(0), QStringLiteral("work"));
        QCOMPARE(texts.at(1), longPart + QStringLiteral("1"));
        QCOMPARE(texts.at(2), longPart + QStringLiteral("2"));
        QCOMPARE(texts.at(10), longPart + QStringLiteral("10"));
        QCOMPARE(texts.at(30), longPart + QStringLiteral("30"));
        QCOMPARE(texts.at(31), QStringLiteral("wt"));
        QVERIFY2(pk->width() <= PickerPopup::kMaxWidth, qPrintable(QString::number(pk->width())));
        QVERIFY2(inside(pk).isEmpty(), qPrintable(inside(pk)));
        QVERIFY(pk->m_list->height() <= pk->m_list->sizeHintForRow(0) * PickerPopup::kMaxRows);
        QVERIFY(pk->m_list->verticalScrollBar()->maximum() > 0); // the rest scrolls
        // a long name is shortened inside the row; the whole path is in the tooltip
        for (int r = 0; r < pk->m_list->model()->rowCount(); ++r) {
            const QModelIndex idx = pk->m_list->model()->index(r, 0);
            if (idx.data().toString().startsWith(longPart))
                QVERIFY(idx.data(Qt::ToolTipRole).toString().startsWith(QDir::toNativeSeparators(g_tmp->path() + QLatin1Char('/') + longPart)));
        }
        shot(pk, QStringLiteral("21_worktree_picker_many"));
        QTest::keyClicks(pk->m_filter, QStringLiteral("17"));
        QCOMPARE(pk->m_list->currentIndex().data().toString(), longPart + QStringLiteral("17"));
        shot(pk, QStringLiteral("21b_worktree_picker_filter"));
        QTest::keyClick(pk->m_filter, Qt::Key_Escape); // clears the filter
        QCOMPARE(pickerTexts(pk).size(), qsizetype(32));
        QTest::keyClick(pk->m_filter, Qt::Key_Escape); // closes
        QVERIFY(QTest::qWaitFor([&] { return !w->m_picker; }, 5000));

        // ... the branch switcher stays inside the screen with them, too
        BranchPopup* bp = openPopup();
        QVERIFY(bp);
        QVERIFY2(bp->width() <= 760, qPrintable(QString::number(bp->width())));
        QVERIFY2(inside(bp).isEmpty(), qPrintable(inside(bp)));
        QTest::keyClick(bp->m_filter, Qt::Key_Escape);
        QVERIFY(QTest::qWaitFor([&] { return !w->m_branchPopup; }, 5000));

        // ---- BASE carries b/1..6, origin/r/1, r/2 and 5 tags: pickers, opened where the menu was
        int baseRow = -1;
        for (int r = 0; r < w->m_model->count() && baseRow < 0; ++r)
            if (w->m_model->at(r).hash == m_base)
                baseRow = r;
        QVERIFY(baseRow >= 0);
        const QPoint low(avail.left() + 300, avail.bottom() - 60); // near the bottom of the screen
        QMenu menu;
        w->fillCommitMenu(&menu, baseRow, low);
        QAction* checkout = menu.findChild<QAction*>(QStringLiteral("checkoutPicker"));
        QVERIFY(checkout);
        QCOMPARE(checkout->text(), QStringLiteral("检出分支…（8 个）"));
        checkout->trigger();
        QVERIFY(QTest::qWaitFor([&] { return w->m_picker && w->m_picker->isVisible(); }, 5000));
        pk = w->m_picker;
        QCOMPARE(pickerTexts(pk), QStringList({QStringLiteral("本地分支 · 6"), QStringLiteral("b/1"), QStringLiteral("b/2"), QStringLiteral("b/3"),
                                              QStringLiteral("b/4"), QStringLiteral("b/5"), QStringLiteral("b/6"),
                                              QStringLiteral("远程分支（检出为跟踪它的本地分支） · 2"), QStringLiteral("r/1"), QStringLiteral("r/2")}));
        QVERIFY2(inside(pk).isEmpty(), qPrintable(inside(pk))); // moved up from the bottom
        QTest::keyClicks(pk->m_filter, QStringLiteral("r2"));
        QCOMPARE(pk->m_list->currentIndex().data().toString(), QStringLiteral("r/2"));
        shot(pk, QStringLiteral("22_checkout_picker"));
        QTest::keyClick(pk->m_filter, Qt::Key_Escape);
        QTest::keyClick(pk->m_filter, Qt::Key_Escape);
        QVERIFY(QTest::qWaitFor([&] { return !w->m_picker; }, 5000));

        QAction* del = menu.findChild<QAction*>(QStringLiteral("deletePicker"));
        QVERIFY(del);
        QCOMPARE(del->text(), QStringLiteral("删除引用…（11 个）"));
        del->trigger();
        QVERIFY(QTest::qWaitFor([&] { return w->m_picker && w->m_picker->isVisible(); }, 5000));
        pk = w->m_picker;
        QVERIFY(pickerTexts(pk).contains(QStringLiteral("标签 · 5")));
        QTest::keyClicks(pk->m_filter, QStringLiteral("v1.3"));
        QCOMPARE(pk->m_list->currentIndex().data().toString(), QStringLiteral("v1.3"));
        shot(pk, QStringLiteral("22b_delete_ref_picker"));
        pk->close();
        QVERIFY(QTest::qWaitFor([&] { return !w->m_picker; }, 5000));
        QCOMPARE(git(m_work, {QStringLiteral("tag"), QStringLiteral("--list"), QStringLiteral("v1.3")}), QByteArray("v1.3"));

        // ... a commit with one branch keeps the plain menu entries
        int kidRow = -1;
        for (int r = 0; r < w->m_model->count() && kidRow < 0; ++r)
            if (w->m_model->at(r).hash == m_kid1)
                kidRow = r;
        QVERIFY(kidRow >= 0);
        QMenu few;
        w->fillCommitMenu(&few, kidRow, low);
        QVERIFY(!few.findChild<QAction*>(QStringLiteral("checkoutPicker")) && !few.findChild<QAction*>(QStringLiteral("deletePicker")));
        bool plain = false;
        for (QAction* a : few.actions())
            plain = plain || a->text() == QStringLiteral("检出分支 “kid/1”");
        QVERIFY(plain);

        // ---- a long status message is shortened, never widens the window
        const int width = w->width();
        const QString saved = QStringLiteral("补丁已保存到 ") + QStringLiteral("D:\\very\\deep\\folder").repeated(60) + QStringLiteral("\\x.patch");
        w->flashStatus(saved);
        QTest::qWait(50);
        QCOMPARE(w->width(), width);
        QVERIFY2(w->minimumSizeHint().width() < 1400, qPrintable(QString::number(w->minimumSizeHint().width())));
        QLabel* status = nullptr;
        for (QLabel* l : w->findChildren<QLabel*>())
            if (l->toolTip() == saved)
                status = l;
        QVERIFY(status);
        QVERIFY(status->text().contains(QChar(0x2026)) && status->text().endsWith(QStringLiteral("x.patch")));

        // ---- a message box with hundreds of lines of git output stays inside the screen
        QStringList files;
        for (int i = 0; i < 400; ++i)
            files << QStringLiteral("\tsrc/some/deeply/nested/folder/file_%1.cpp").arg(i);
        const QString out = QStringLiteral("error: Your local changes to the following files would be overwritten by checkout:\n") +
                            files.join(QLatin1Char('\n')) +
                            QStringLiteral("\nPlease commit your changes or stash them before you switch branches.\nAborting");
        QMessageBox box(QMessageBox::Warning, QStringLiteral("切换分支"), QStringLiteral("切换到分支 x 失败"), QMessageBox::Ok, w);
        MainWindow::setOutputText(&box, out, true, QStringLiteral("可以先把修改贮藏起来（git stash）再切换。"));
        QVERIFY(box.informativeText().count(QLatin1Char('\n')) < 20);
        QVERIFY2(box.informativeText().contains(QStringLiteral("还有 392 行")) && box.informativeText().endsWith(QStringLiteral("再切换。")),
                 qPrintable(box.informativeText()));
        QCOMPARE(box.detailedText(), out);
        box.show();
        QVERIFY(QTest::qWaitForWindowExposed(&box));
        QVERIFY2(box.height() < avail.height() / 2 && box.width() < avail.width(), qPrintable(rectText(box.geometry())));
        shot(&box, QStringLiteral("23_long_output_box"));
        QPushButton* details = nullptr;
        for (QPushButton* b : box.findChildren<QPushButton*>())
            if (b->text() == QStringLiteral("显示详细信息…"))
                details = b;
        QVERIFY(details);
        QTest::mouseClick(details, Qt::LeftButton);
        QTest::qWait(50);
        QVERIFY2(box.height() < avail.height() && box.width() < avail.width(), qPrintable(rectText(box.geometry())));
        QVERIFY(!details->text().contains(QStringLiteral("Details")));
        shot(&box, QStringLiteral("23b_long_output_details"));
        box.close();
        // a single very long line
        QMessageBox wide(QMessageBox::Warning, QStringLiteral("t"), QString(), QMessageBox::Ok, w);
        MainWindow::setOutputText(&wide, QStringLiteral("fatal: ") + QString(3000, QLatin1Char('x')), false);
        wide.show();
        QVERIFY(QTest::qWaitForWindowExposed(&wide));
        QVERIFY2(wide.width() < avail.width(), qPrintable(QString::number(wide.width())));
        wide.close();

        // ---- --first-parent: in the scope menu, named on the button while on
        QVERIFY(w->m_scopeBtn->menu()->actions().contains(w->m_fpAct));
        for (QToolButton* b : w->findChildren<QToolButton*>())
            QVERIFY(b->text() != QStringLiteral("仅第一父"));
        w->m_fpAct->trigger();
        QCOMPARE(w->m_scopeBtn->text(), QStringLiteral("全部引用 · 仅第一父"));
        QVERIFY(QTest::qWaitFor([&] { return w->m_logDone; }, 15000));
        w->m_fpAct->trigger();
        QCOMPARE(w->m_scopeBtn->text(), QStringLiteral("全部引用"));
        QVERIFY(QTest::qWaitFor([&] { return w->m_logDone; }, 15000));
    }

    // The top-right corner of the window with the zoom bubble over it, as on the screen.
    QImage zoomShot() const
    {
        QImage img = w->grab().toImage();
        if (ZoomBubble* b = w->m_zoomBubble; b && b->isVisible()) {
            QPainter p(&img);
            p.drawPixmap(b->pos() - w->mapToGlobal(QPoint(0, 0)), b->grab());
        }
        return img.copy(QRect(img.width() - 560, 0, 560, 140));
    }

    static void ctrlWheel(QWidget* target, int dy)
    {
        const QPointF pos(target->width() / 2, target->height() / 2);
        QWheelEvent e(pos, target->mapToGlobal(pos), QPoint(), QPoint(0, dy), Qt::NoButton, Qt::ControlModifier,
                      Qt::NoScrollPhase, false);
        QApplication::sendEvent(target, &e);
    }

    void zoom()
    {
        // a key on both a QShortcut and a menu action made Qt run neither of them
        QTest::failOnWarning(QRegularExpression(QStringLiteral("[Aa]mbiguous")));
        int ambiguous = 0;
        for (QShortcut* sc : w->findChildren<QShortcut*>())
            connect(sc, &QShortcut::activatedAmbiguously, w, [&ambiguous] { ++ambiguous; });
        w->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(w));
        QCOMPARE(Theme::zoom(), 100);
        QVERIFY(!w->m_zoomBtn->isVisible()); // only while zoomed (or its bubble shows)
        QHeaderView* hh = w->m_list->horizontalHeader();
        const int dateW = hh->sectionSize(CommitModel::ColDate);
        const qreal glyphPt = w->m_refreshBtn->font().pointSizeF();

        // Ctrl + = / + / -
        w->m_list->setFocus();
        QTest::keyClick(w->m_list, Qt::Key_Equal, Qt::ControlModifier);
        QCOMPARE(Theme::zoom(), 110);
        QTest::keyClick(w->m_list, Qt::Key_Plus, Qt::ControlModifier);
        QCOMPARE(Theme::zoom(), 125);
        QCOMPARE(QApplication::font().pointSizeF(), Theme::kBasePt * 1.25);
        QCOMPARE(w->m_matchLabel->font().pointSizeF(), Theme::kBasePt * 1.25); // also below the style sheet
        QPointer<ZoomBubble> b = w->m_zoomBubble.data();
        QVERIFY(b && b->isVisible() && !b->sticky());
        QCOMPARE(b->m_percent->text(), QStringLiteral("125%"));
        QVERIFY(w->m_zoomBtn->isVisible());
        QCOMPARE(QApplication::activeWindow(), w); // the bubble takes neither activation nor focus
        QTest::qWait(50);                           // the bar lays out anew: the bubble follows its icon
        const QRect icon(w->m_zoomBtn->mapToGlobal(QPoint(0, 0)), w->m_zoomBtn->size());
        const QRect panel = b->geometry().adjusted(b->kShadow, b->kShadow, -b->kShadow, -b->kShadow);
        QVERIFY2(qAbs(panel.right() - icon.right()) <= 1 && panel.top() > icon.bottom() && panel.top() < icon.bottom() + 12,
                 qPrintable(QStringLiteral("icon %1,%2 %3x%4 bubble %5,%6")
                                .arg(icon.x()).arg(icon.y()).arg(icon.width()).arg(icon.height()).arg(panel.x()).arg(panel.y())));
        QVERIFY2(searchBarProblem().isEmpty(), qPrintable(searchBarProblem()));
        zoomShot().save(outDir() + QStringLiteral("/20_zoom_bubble.png"));
        for (QWidget* t : {static_cast<QWidget*>(b->m_percent), static_cast<QWidget*>(b->m_reset)}) // not zoomed itself
            QCOMPARE(t->font().pointSizeF(), Theme::kBasePt);
        QTest::keyClick(w->m_list, Qt::Key_Minus, Qt::ControlModifier);
        QCOMPARE(Theme::zoom(), 110);
        QCOMPARE(b->m_percent->text(), QStringLiteral("110%"));

        // F5 / Ctrl + F5 have a twin in the More menu as well
        QTest::keyClick(w->m_list, Qt::Key_F5);
        QVERIFY(!w->m_logDone);
        QVERIFY(QTest::qWaitFor([&] { return w->m_logDone && w->m_statusReady; }, 20000));
        QTest::keyClick(w->m_list, Qt::Key_F5, Qt::ControlModifier);
        QVERIFY(!w->m_logDone);
        QVERIFY(QTest::qWaitFor([&] { return w->m_logDone && w->m_statusReady; }, 20000));
        // the menu lists the keys, but only while it is open
        QAction* zoomIn = nullptr;
        for (QMenu* sub : w->m_moreBtn->menu()->findChildren<QMenu*>())
            for (QAction* a : sub->actions())
                if (a->text() == QStringLiteral("放大"))
                    zoomIn = a;
        QVERIFY(zoomIn);
        QCOMPARE(zoomIn->shortcut(), QKeySequence(Qt::CTRL | Qt::Key_Equal));
        QCOMPARE(zoomIn->shortcutContext(), Qt::WidgetShortcut);

        // it goes by itself; the icon stays while zoomed
        QVERIFY(QTest::qWaitFor([&] { return !b->isVisible(); }, ZoomBubble::kAutoHideMs + 3000));
        QVERIFY(w->m_zoomBtn->isVisible());
        QCOMPARE(w->m_zoomBtn->text(), QString(QChar(0xE8A3)));
        zoomShot().save(outDir() + QStringLiteral("/20b_zoom_icon.png"));

        // a click on the icon opens it until a click elsewhere
        QTest::mouseClick(w->m_zoomBtn, Qt::LeftButton);
        QVERIFY(b->isVisible() && b->sticky());
        QTest::qWait(ZoomBubble::kAutoHideMs + 300);
        QVERIFY(b->isVisible());
        QTest::keyClick(w->m_list, Qt::Key_Equal, Qt::ControlModifier); // the keys still work
        QCOMPARE(Theme::zoom(), 125);
        QVERIFY(b->isVisible() && b->sticky());
        QTest::mouseClick(b->m_plus, Qt::LeftButton);
        QCOMPARE(Theme::zoom(), 150);
        QTest::mouseClick(b->m_minus, Qt::LeftButton);
        QCOMPARE(Theme::zoom(), 125);
        QVERIFY(b->m_reset->isEnabled());
        QTest::qWait(50);
        zoomShot().save(outDir() + QStringLiteral("/20c_zoom_bubble_sticky.png"));
        QTest::mouseClick(b->m_reset, Qt::LeftButton);
        QCOMPARE(Theme::zoom(), 100);
        QVERIFY(b->isVisible());
        QVERIFY(!b->m_reset->isEnabled());
        QVERIFY(w->m_zoomBtn->isVisible()); // its anchor, while it shows
        QTest::mouseClick(w->m_zoomBtn, Qt::LeftButton); // the icon closes it again
        QVERIFY(!b->isVisible());
        QVERIFY(!w->m_zoomBtn->isVisible()); // 100 %: no icon
        w->applyZoom(110);
        QVERIFY(b->isVisible() && !b->sticky());
        QTest::mouseClick(w->m_zoomBtn, Qt::LeftButton); // the passing one: the icon makes it stay
        QVERIFY(b->isVisible() && b->sticky());
        QTest::mouseClick(diff()->viewport(), Qt::LeftButton, {}, QPoint(40, 40)); // a click elsewhere
        QVERIFY(!b->isVisible());

        // Ctrl + wheel: a level per notch (smaller steps add up), and no scrolling
        w->applyZoom(100);
        QVERIFY(QTest::qWaitFor([&] { return !b->isVisible(); }, ZoomBubble::kAutoHideMs + 3000));
        const int scroll = diff()->verticalScrollBar()->value();
        ctrlWheel(diff()->viewport(), 120);
        QCOMPARE(Theme::zoom(), 110);
        QVERIFY(b->isVisible() && !b->sticky());
        ctrlWheel(w->m_list->viewport(), 120);
        QCOMPARE(Theme::zoom(), 125);
        ctrlWheel(w->m_files->viewport(), -60);
        QCOMPARE(Theme::zoom(), 125);
        ctrlWheel(w->m_files->viewport(), -60);
        QCOMPARE(Theme::zoom(), 110);
        ctrlWheel(diff()->viewport(), 40); // turned around: starts afresh
        ctrlWheel(diff()->viewport(), -120);
        QCOMPARE(Theme::zoom(), 100);
        QCOMPARE(diff()->verticalScrollBar()->value(), scroll);
        for (int i = 0; i < 6; ++i)
            ctrlWheel(diff()->viewport(), -120);
        QCOMPARE(Theme::zoom(), Theme::minZoom()); // the last level at either end
        QVERIFY(!b->m_minus->isEnabled() && b->m_plus->isEnabled());
        QCOMPARE(w->m_zoomBtn->text(), QString(QChar(0xE71F))); // zoomed out
        QTest::qWait(50);
        QVERIFY2(searchBarProblem().isEmpty(), qPrintable(searchBarProblem()));
        zoomShot().save(outDir() + QStringLiteral("/20d_zoom_min.png"));
        for (QWidget* t : {static_cast<QWidget*>(b->m_percent), static_cast<QWidget*>(b->m_reset)}) // not zoomed itself
            QCOMPARE(t->font().pointSizeF(), Theme::kBasePt);
        for (int i = 0; i < 12; ++i)
            ctrlWheel(diff()->viewport(), 120);
        QCOMPARE(Theme::zoom(), Theme::maxZoom());
        QVERIFY(b->m_minus->isEnabled() && !b->m_plus->isEnabled());
        // the top-bar icons and the columns beside the subject grow along
        QCOMPARE(w->m_refreshBtn->font().pointSizeF(), glyphPt * 2);
        const int dateText = QFontMetrics(Theme::uiFont()).horizontalAdvance(QStringLiteral("2023-11-15 06:31"));
        QVERIFY2(hh->sectionSize(CommitModel::ColDate) >= dateText + 20,
                 qPrintable(QStringLiteral("%1 < %2").arg(hh->sectionSize(CommitModel::ColDate)).arg(dateText)));
        QTest::qWait(50);
        shot(w, QStringLiteral("20e_zoom_max"));

        // zoomed, the window still fits a screen 1920 px wide at 150 % (1280) / 125 % (1536)
        for (int z : {125, 150}) {
            w->applyZoom(z);
            QTest::qWait(50); // the new minimum size
            w->resize(0, w->height()); // as narrow as it gets
            QTest::qWait(50);
            const int limit = z == 125 ? 1280 : 1536;
            QVERIFY2(w->width() <= limit, qPrintable(QStringLiteral("%1 %: %2 px").arg(z).arg(w->width())));
            QVERIFY2(searchBarProblem().isEmpty(), qPrintable(searchBarProblem()));
            QVERIFY(!w->m_search->placeholderText().contains(QStringLiteral("正文"))); // the brief one
            if (z == 125)
                shot(w->m_matchLabel->parentWidget(), QStringLiteral("20f_zoom_narrow_bar"));
        }
        // Ctrl + a click of the wheel: back to 100 %
        QTest::mouseClick(diff()->viewport(), Qt::MiddleButton, Qt::ControlModifier, QPoint(40, 40));
        QCOMPARE(Theme::zoom(), 100);
        w->resize(1500, w->height());
        QTest::qWait(50);
        QVERIFY2(searchBarProblem().isEmpty(), qPrintable(searchBarProblem()));
        QVERIFY(w->m_search->placeholderText().contains(QStringLiteral("正文"))); // room for the full one
        QCOMPARE(w->m_refreshBtn->font().pointSizeF(), glyphPt);
        QVERIFY2(qAbs(hh->sectionSize(CommitModel::ColDate) - dateW) <= 3,
                 qPrintable(QStringLiteral("%1 != %2").arg(hh->sectionSize(CommitModel::ColDate)).arg(dateW)));

        // kept in the settings right away
        w->applyZoom(150);
        QCOMPARE(appSettings().value(QStringLiteral("zoom")).toInt(), 150);
        w->saveSettings();
        QCOMPARE(appSettings().value(QStringLiteral("zoom")).toInt(), 150);
        QVERIFY(!appSettings().contains(QStringLiteral("fontDelta")));
        w->applyZoom(100);
        QCOMPARE(appSettings().value(QStringLiteral("zoom")).toInt(), 100);
        QCOMPARE(ambiguous, 0);
    }

    void fonts()
    {
        auto openDialog = [&]() -> FontDialog* {
            QAction* act = w->m_moreBtn->menu()->findChild<QAction*>(QStringLiteral("fonts"));
            if (!act || act->text() != QStringLiteral("字体…"))
                return nullptr;
            act->trigger();
            if (!QTest::qWaitFor([&] { return w->m_fontDialog && w->m_fontDialog->isVisible(); }, 5000))
                return nullptr;
            return w->m_fontDialog;
        };
        auto press = [](FontDialog* d, QDialogButtonBox::StandardButton b) {
            QTest::mouseClick(d->findChild<QDialogButtonBox*>()->button(b), Qt::LeftButton);
        };
        QVERIFY(Theme::uiChoice().isEmpty() && Theme::monoChoice().isEmpty());
        FontDialog* d = openDialog();
        QVERIFY(d);
        QCOMPARE(d->uiFamily(), QString()); // the defaults
        QCOMPARE(d->monoFamily(), QString());
        QCOMPARE(d->m_ui->currentText(), QStringLiteral("默认（%1）").arg(Theme::defaultUiFamily()));
        QCOMPARE(d->m_mono->currentText(), QStringLiteral("默认（%1）").arg(Theme::defaultMonoFamily()));

        // monospace faces only, unless unticked
        const int monoCount = d->m_mono->count();
        QVERIFY(monoCount > 1);
        for (int i = 1; i < monoCount; ++i)
            QVERIFY2(QFontDatabase::isFixedPitch(d->m_mono->itemText(i)), qPrintable(d->m_mono->itemText(i)));
        d->m_monoOnly->setChecked(false);
        QVERIFY(d->m_mono->count() > monoCount);
        d->m_monoOnly->setChecked(true);
        QCOMPARE(d->m_mono->count(), monoCount);

        // the drop-down list is bounded and scrolls
        d->m_mono->showPopup();
        QWidget* popup = d->m_mono->view()->window();
        QVERIFY(QTest::qWaitFor([&] { return popup->isVisible(); }, 3000));
        const int rowH = d->m_mono->view()->sizeHintForRow(0);
        QVERIFY2(popup->height() <= rowH * 14 + 40, qPrintable(QStringLiteral("%1 > 14 x %2").arg(popup->height()).arg(rowH)));
        QVERIFY(w->screen()->availableGeometry().contains(popup->frameGeometry()));
        d->m_mono->hidePopup();

        // search: any part of a name
        QString mono;
        for (int i = 1; i < monoCount && mono.isEmpty(); ++i)
            if (d->m_mono->itemText(i) != Theme::defaultMonoFamily() && d->m_mono->itemText(i).size() > 4)
                mono = d->m_mono->itemText(i);
        QVERIFY(!mono.isEmpty());
        const QString part = mono.mid(1, 3).toLower();
        d->m_mono->lineEdit()->selectAll();
        QTest::keyClicks(d->m_mono->lineEdit(), part);
        QCompleter* comp = d->m_mono->completer();
        QVERIFY(comp->completionCount() >= 1);
        bool listed = false;
        for (int i = 0; comp->setCurrentRow(i); ++i)
            listed = listed || comp->currentCompletion() == mono;
        QVERIFY2(listed, qPrintable(part + QStringLiteral(" → ") + mono));
        comp->popup()->hide();
        d->m_mono->setCurrentIndex(d->m_mono->findData(mono));
        QCOMPARE(d->monoFamily(), mono);
        QCOMPARE(d->m_monoSample->font().family(), mono); // the sample follows

        // a UI face with Chinese glyphs, when there is another one
        QString ui;
        for (int i = 1; i < d->m_ui->count() && ui.isEmpty(); ++i)
            if (d->m_ui->itemText(i) != Theme::defaultUiFamily())
                ui = d->m_ui->itemText(i);
        if (!ui.isEmpty())
            d->m_ui->setCurrentIndex(d->m_ui->findData(ui));
        shot(d, QStringLiteral("24_font_dialog"));
        press(d, QDialogButtonBox::Ok);
        QVERIFY(QTest::qWaitFor([&] { return !w->m_fontDialog; }, 5000));

        // applied right away, everywhere, and kept
        QCOMPARE(Theme::monoChoice(), mono);
        QCOMPARE(Theme::monoFont().family(), mono);
        QCOMPARE(diff()->m_mono.family(), mono);
        QCOMPARE(appSettings().value(QStringLiteral("monoFont")).toString(), mono);
        if (!ui.isEmpty()) {
            QCOMPARE(QApplication::font().family(), ui);
            QCOMPARE(w->m_matchLabel->font().family(), ui); // also below the style sheet
            QCOMPARE(appSettings().value(QStringLiteral("uiFont")).toString(), ui);
        }
        QCOMPARE(QApplication::font().pointSizeF(), Theme::kBasePt); // the size stays with the zoom
        QTest::qWait(50);
        shot(w, QStringLiteral("24b_fonts_applied"));

        // shown again with the choices; 恢复默认 brings the defaults back
        d = openDialog();
        QVERIFY(d);
        QCOMPARE(d->monoFamily(), mono);
        QCOMPARE(d->uiFamily(), ui);
        press(d, QDialogButtonBox::RestoreDefaults);
        QCOMPARE(d->monoFamily(), QString());
        QCOMPARE(d->uiFamily(), QString());
        press(d, QDialogButtonBox::Ok);
        QVERIFY(QTest::qWaitFor([&] { return !w->m_fontDialog; }, 5000));
        QCOMPARE(Theme::monoFont().family(), Theme::defaultMonoFamily());
        QCOMPARE(QApplication::font().family(), Theme::defaultUiFamily());
        QVERIFY(!appSettings().contains(QStringLiteral("monoFont")) && !appSettings().contains(QStringLiteral("uiFont")));

        // a face that is not installed (settings from another machine): the default
        Theme::setFontChoice(QStringLiteral("No Such Font 4711"), QStringLiteral("No Such Mono 4711"));
        QVERIFY(Theme::uiChoice().isEmpty() && Theme::monoChoice().isEmpty());
    }

    // Side-by-side diff: the same document in two columns (old | new). Changed lines are paired,
    // the surplus faces an empty cell, a selection / copy stays in one pane, a search hit is on
    // the side it is found on, a merge's combined diff stays unified; the unified form comes back.
    void sideBySide()
    {
        const QByteArray patch =
            "diff --git a/f.txt b/f.txt\n"
            "index 111..222 100644\n"
            "--- a/f.txt\n"
            "+++ b/f.txt\n"
            "@@ -1,5 +1,7 @@\n"
            " keep one\n"
            "-int x = 1;\n"
            "-gone\n"
            "+int x = 22;\n"
            " keep two\n"
            "+added tail\n"
            "+added tail 2\n"
            "+" + QByteArray(160, 'x') + "\n"
            " keep three\n";
        ParsedDiff pd;
        parseDiff(patch, 0, pd, 1000);
        QCOMPARE(pd.lines.size(), size_t(11));

        DiffView v;
        v.resize(1000, 400);
        v.show();
        QVERIFY(QTest::qWaitForWindowExposed(&v));
        v.setContent(pd.lines, pd.files, {});
        QVERIFY(!v.sideBySide() && !v.sideBySideActive()); // the git diff style is the default
        QCOMPARE(v.lineCount(), 11);
        const int plainRange = v.horizontalScrollBar()->maximum();

        v.setSideBySide(true);
        QVERIFY(v.sideBySideActive());
        QCOMPARE(v.lineCount(), 10);
        QCOMPARE(v.files().at(0).line, 0);
        const auto& rows = v.m_lines;
        QVERIFY(rows[2].split && rows[2].kind == LkCtx && rows[2].kind2 == LkCtx);
        QCOMPARE(rows[2].text, QStringLiteral("keep one"));
        QCOMPARE(rows[2].text2, QStringLiteral("keep one"));
        // a changed line faces its new version, the changed characters marked
        QCOMPARE(rows[3].kind, quint8(LkDel));
        QCOMPARE(rows[3].kind2, quint8(LkAdd));
        QCOMPARE(rows[3].text, QStringLiteral("int x = 1;"));
        QCOMPARE(rows[3].text2, QStringLiteral("int x = 22;"));
        QCOMPARE(rows[3].oldNo, 2);
        QCOMPARE(rows[3].newNo, 2);
        QCOMPARE(rows[3].marks.size(), qsizetype(1));
        QCOMPARE(rows[3].marks[0].start, 8);
        QCOMPARE(rows[3].marks[0].len, 1);
        QCOMPARE(rows[3].marks2[0].len, 2);
        // a removed line with no partner: an empty cell on the right
        QCOMPARE(rows[4].kind, quint8(LkDel));
        QCOMPARE(rows[4].kind2, quint8(LkGap));
        QCOMPARE(rows[4].oldNo, 3);
        QCOMPARE(rows[4].newNo, 0);
        QCOMPARE(rows[5].oldNo, 4);
        QCOMPARE(rows[5].newNo, 3);
        // added lines with no partner: an empty cell on the left
        QCOMPARE(rows[6].kind, quint8(LkGap));
        QCOMPARE(rows[6].kind2, quint8(LkAdd));
        QCOMPARE(rows[6].newNo, 4);
        QCOMPARE(rows[9].oldNo, 5);
        QCOMPARE(rows[9].newNo, 7);
        // the long cell scrolls both panes
        QVERIFY(v.horizontalScrollBar()->maximum() > plainRange);
        v.grab(); // paints

        // a selection stays in the pane it began in; empty cells have nothing to copy
        v.m_selSide = 0;
        v.m_anchor = {3, 0};
        v.m_caret = {5, 8};
        QCOMPARE(v.selectedText(), QStringLiteral("int x = 1;\ngone\nkeep two"));
        v.m_selSide = 1;
        v.m_anchor = {5, 0};
        v.m_caret = {7, 12};
        QCOMPARE(v.selectedText(), QStringLiteral("keep two\nadded tail\nadded tail 2"));
        v.m_selSide = 0;
        v.m_anchor = {5, 0};
        v.m_caret = {7, 0};
        QCOMPARE(v.selectedText(), QStringLiteral("keep two"));
        // a click picks the pane by its x
        const int midY = v.m_tops[3] + v.m_monoH / 2 - v.verticalScrollBar()->value();
        QTest::mouseClick(v.viewport(), Qt::LeftButton, {}, QPoint(v.viewport()->width() - 40, midY));
        QCOMPARE(v.m_selSide, 1);
        QTest::mouseClick(v.viewport(), Qt::LeftButton, {}, QPoint(v.paneW() - 40, midY));
        QCOMPARE(v.m_selSide, 0);

        // hits: on the side of the line they are found on; a context row once
        v.setHighlight({QStringLiteral("added")}, Qt::CaseInsensitive, 1u << LkAdd);
        QCOMPARE(v.hitCount(), 2);
        QCOMPARE(v.m_hits[0].side, 1);
        QCOMPARE(v.m_hits[0].line, 6);
        v.setHighlight({QStringLiteral("gone")}, Qt::CaseInsensitive, 1u << LkDel);
        QCOMPARE(v.hitCount(), 1);
        QCOMPARE(v.m_hits[0].side, 0);
        QCOMPARE(v.m_hits[0].line, 4);
        v.setHighlight({QStringLiteral("keep")}, Qt::CaseInsensitive, 1u << LkCtx);
        QCOMPARE(v.hitCount(), 3);
        v.setCurrentHit(2);
        v.grab();
        v.setHighlight({}, Qt::CaseInsensitive, 0);
        QCOMPARE(v.hitCount(), 0);
        shot(&v, QStringLiteral("07_side_by_side_view"));

        // back to the git diff style: the document as it was
        v.setSideBySide(false);
        QVERIFY(!v.sideBySideActive());
        QCOMPARE(v.lineCount(), 11);
        QCOMPARE(v.files().at(0).line, 0);
        QCOMPARE(v.m_lines[3].text, QStringLiteral("-int x = 1;"));
        QCOMPARE(v.m_lines[5].text, QStringLiteral("+int x = 22;"));
        QCOMPARE(v.horizontalScrollBar()->maximum(), plainRange);

        // a combined diff (two +/- columns) has no old / new side: it stays unified
        v.setSideBySide(true);
        std::vector<DiffLine> merged = pd.lines;
        merged[3].prefix = 2;
        QSignalSpy avail(&v, &DiffView::sideBySideAvailable);
        v.setContent(merged, pd.files, {});
        QVERIFY(!v.canSideBySide() && !v.sideBySideActive());
        QCOMPARE(v.lineCount(), 11);
        QCOMPARE(avail.count(), 1);
        QVERIFY(!avail.at(0).at(0).toBool());
        v.setContent(pd.lines, pd.files, {});
        QVERIFY(v.canSideBySide() && v.sideBySideActive()); // asked for, and possible again
        QCOMPARE(avail.count(), 2);
        v.setSideBySide(false);

        // a file without final newline: the old line still faces the new one, the note follows
        {
            ParsedDiff nd;
            parseDiff("diff --git a/n.txt b/n.txt\n--- a/n.txt\n+++ b/n.txt\n@@ -1 +1 @@\n-old end\n\\ No newline at end of file\n+new end\n", 0, nd, 100);
            QCOMPARE(nd.lines.size(), size_t(5));
            const SplitDoc sd = splitDiff(nd.lines);
            QCOMPARE(sd.lines.size(), size_t(4)); // bar, hunk, the pair, the note
            QVERIFY(sd.lines[2].split && sd.lines[2].kind == LkDel && sd.lines[2].kind2 == LkAdd);
            QCOMPARE(sd.lines[2].text, QStringLiteral("old end"));
            QCOMPARE(sd.lines[2].text2, QStringLiteral("new end"));
            QVERIFY(!sd.lines[3].split && sd.lines[3].kind == LkMeta);
            QCOMPARE(sd.rowOf[2], 2); // old line, new line (src 4) and the note (src 3)
            QCOMPARE(sd.rowOf[4], 2);
            QCOMPARE(sd.rowOf[3], 3);
            QCOMPARE(sd.srcOf[3], 2); // never goes back: the rows' sources stay in order
        }
        // lines that only share their indentation are not marked character by character
        {
            std::vector<DiffLine> l(2);
            l[0].kind = LkDel;
            l[0].prefix = 1;
            l[0].text = QStringLiteral("-    beta");
            l[1].kind = LkAdd;
            l[1].prefix = 1;
            l[1].text = QStringLiteral("+    zulu");
            const SplitDoc sd = splitDiff(l);
            QCOMPARE(sd.lines.size(), size_t(1));
            QVERIFY(sd.lines[0].marks.isEmpty() && sd.lines[0].marks2.isEmpty());
        }

        // the button of the diff bar, on a real commit; the choice stays across commits
        QVERIFY(showCommit(m_kid1));
        QVERIFY(!diff()->sideBySideActive());
        QVERIFY(w->m_sbsBtn->isEnabled());
        w->m_sbsBtn->click();
        QVERIFY(diff()->sideBySideActive());
        QVERIFY(w->m_sideBySide);
        bool added = false;
        for (const DiffLine& l : diff()->m_lines)
            added = added || (l.split && l.kind == LkGap && l.kind2 == LkAdd && l.text2.startsWith(QLatin1String("k1.txt")));
        QVERIFY(added);
        shot(w, QStringLiteral("07_side_by_side"));
        QVERIFY(showCommit(m_base));
        QVERIFY(diff()->sideBySideActive());
        w->m_sbsBtn->click();
        QVERIFY(!diff()->sideBySideActive());
        QVERIFY(!w->m_sideBySide);
    }

    // Image files: clicking one shows the two pictures (scaled to fit) instead of the text diff;
    // a hex dump can be switched to; the comparison window zooms and follows; another commit
    // brings the text diff back. A binary non-image file links to its hex dump.
    void imageDiff()
    {
        const QString repo = g_tmp->path() + QStringLiteral("/images");
        QDir().mkpath(repo);
        git(repo, {QStringLiteral("init"), QStringLiteral("-q"), QStringLiteral("-b"), QStringLiteral("main")});
        git(repo, {QStringLiteral("config"), QStringLiteral("user.name"), QStringLiteral("tester")});
        git(repo, {QStringLiteral("config"), QStringLiteral("user.email"), QStringLiteral("tester@example.com")});
        auto commit = [&](const QString& msg) {
            git(repo, {QStringLiteral("add"), QStringLiteral("-A")});
            git(repo, {QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), msg});
            return git(repo, {QStringLiteral("rev-parse"), QStringLiteral("HEAD")});
        };
        const QColor red(220, 40, 40), blue(30, 60, 200), green(20, 160, 60), yellow(240, 220, 0);
        QByteArray bin(64, '\0');
        for (int i = 0; i < bin.size(); ++i)
            bin[i] = char(i);
        writeFile(repo + QStringLiteral("/pic.png"), pngOf(64, 48, red, {{QRect(5, 5, 10, 10), blue}}));
        writeFile(repo + QStringLiteral("/data.bin"), bin);
        writeFile(repo + QStringLiteral("/notes.txt"), "hello\n");
        const QByteArray first = commit(QStringLiteral("图片：初版"));
        // a 10 x 10 square more; 3 bytes changed; a large picture added
        writeFile(repo + QStringLiteral("/pic.png"), pngOf(64, 48, red, {{QRect(5, 5, 10, 10), blue}, {QRect(40, 20, 10, 10), green}}));
        bin[10] = 'x';
        bin[11] = 'y';
        bin[40] = 'z';
        writeFile(repo + QStringLiteral("/data.bin"), bin);
        writeFile(repo + QStringLiteral("/big.png"), pngOf(2400, 1600, blue, {{QRect(200, 200, 800, 600), yellow}}));
        writeFile(repo + QStringLiteral("/notes.txt"), "hello\nworld\n");
        const QByteArray second = commit(QStringLiteral("图片：改一块，加大图"));
        // not staged: a 4 x 4 square more
        writeFile(repo + QStringLiteral("/pic.png"),
                  pngOf(64, 48, red, {{QRect(5, 5, 10, 10), blue}, {QRect(40, 20, 10, 10), green}, {QRect(20, 30, 4, 4), yellow}}));

        LaunchOptions opts;
        opts.repo = RepoInfo::discover(repo);
        QVERIFY(opts.repo.valid());
        MainWindow* const fixture = w;
        auto* rw = new MainWindow(opts);
        w = rw; // the helpers work on w
        const auto restore = qScopeGuard([&] {
            w = fixture;
            delete rw;
        });
        rw->resize(1500, 950);
        rw->show();
        QVERIFY(QTest::qWaitForWindowExposed(rw));
        QVERIFY(QTest::qWaitFor([&] { return rw->m_logDone && rw->m_statusReady && rw->m_model->pseudoCount() > 0; }, 20000));
        QVERIFY(MainWindow::isImagePath(QStringLiteral("a/b.PNG")) && MainWindow::isImagePath(QStringLiteral("x.jpg")));
        QVERIFY(!MainWindow::isImagePath(QStringLiteral("data.bin")) && !MainWindow::isImagePath(QStringLiteral("dir.png/Makefile")));

        auto fileRow = [&](const QString& path) {
            for (int r = 0; r < rw->m_files->fileModel()->count(); ++r)
                if (rw->m_files->fileModel()->at(r).path == path)
                    return r;
            return -1;
        };
        auto clickFile = [&](const QString& path) {
            const int r = fileRow(path);
            if (r < 0)
                return false;
            const QRect rect = rw->m_files->visualRect(rw->m_files->fileModel()->index(r));
            QTest::mouseClick(rw->m_files->viewport(), Qt::LeftButton, {}, rect.center());
            return true;
        };
        auto pictureShown = [&](const QString& path) {
            return QTest::qWaitFor(
                [&] { return rw->blobShown() && rw->m_imageDiff->isLoaded() && rw->m_imageDiff->path() == path; }, 15000);
        };

        // ---- a changed picture of a commit
        QVERIFY(showCommit(second));
        QVERIFY(clickFile(QStringLiteral("pic.png")));
        QVERIFY(pictureShown(QStringLiteral("pic.png")));
        ImageDiffView* v = rw->m_imageDiff;
        QCOMPARE(rw->m_diffStack->currentWidget(), static_cast<QWidget*>(v));
        QVERIFY(v->m_pair.oldSide.present && v->m_pair.newSide.present);
        QCOMPARE(v->m_pair.oldSide.format, QStringLiteral("PNG"));
        QCOMPARE(v->m_pair.newSide.image.size(), QSize(64, 48));
        QCOMPARE(v->m_pair.diffPixels, qint64(100));
        QCOMPARE(v->m_pair.oldSide.label, QStringLiteral("父提交 ") + QString::fromLatin1(first.left(10)));
        QCOMPARE(v->m_compare->mode(), ImageCompare::Preview);
        QVERIFY(qFuzzyCompare(v->m_compare->zoom(), ImageCompare::kPreviewMax)); // small: magnified, but only so much
        QVERIFY(v->m_openBtn->isVisible() && !v->showsHex());
        QVERIFY2(v->m_info->text().contains(QStringLiteral("100 个像素不同")), qPrintable(v->m_info->text()));
        shot(rw, QStringLiteral("30_image_diff"));
        v->m_markBtn->click();
        QVERIFY(v->m_compare->m_mark);
        shot(v, QStringLiteral("31_image_diff_marked"));

        // the hex dump, and back
        v->m_hexBtn->click();
        QVERIFY(v->showsHex());
        QVERIFY(v->m_hex->result().diffBytes > 0);
        QVERIFY(!v->m_markBtn->isVisible());
        shot(v, QStringLiteral("32_image_hex"));
        v->m_imageBtn->click();
        QVERIFY(!v->showsHex() && v->m_compare->isVisible());

        // ---- the comparison window: zoom, pan, follow the detail pane, Esc
        v->m_openBtn->click();
        QPointer<ImageDiffView> win = v->m_window;
        QVERIFY(win && win->isVisible());
        QVERIFY(win->m_mode == ImageDiffView::Window && win->path() == QStringLiteral("pic.png"));
        QCOMPARE(win->m_compare->mode(), ImageCompare::Viewer);
        QVERIFY(win->m_compare->isFit());
        QVERIFY(clickFile(QStringLiteral("big.png"))); // an added file
        QVERIFY(pictureShown(QStringLiteral("big.png")));
        QVERIFY(!v->m_pair.oldSide.present && v->m_pair.newSide.present);
        QVERIFY(v->m_compare->zoom() < 1); // large: scaled down to fit the pane
        QCOMPARE(win->path(), QStringLiteral("big.png")); // the window follows
        ImageCompare* c = win->m_compare;
        const qreal fit = c->zoom();
        QVERIFY(fit < 1);
        QWidget* vp = c->viewport();
        const QPoint mid(vp->width() * 3 / 4, vp->height() / 2);
        QWheelEvent wheel(QPointF(mid), vp->mapToGlobal(QPointF(mid)), QPoint(), QPoint(0, 120), Qt::NoButton, Qt::NoModifier,
                          Qt::NoScrollPhase, false);
        QApplication::sendEvent(vp, &wheel);
        QVERIFY2(c->zoom() > fit && !c->isFit(), qPrintable(QString::number(c->zoom())));
        QTest::mouseDClick(vp, Qt::LeftButton, {}, mid); // -> 100 %
        QVERIFY(qFuzzyCompare(c->zoom(), 1.0));
        QVERIFY(c->horizontalScrollBar()->maximum() > 0 && c->verticalScrollBar()->maximum() > 0);
        const int sx = c->horizontalScrollBar()->value();
        QTest::mousePress(vp, Qt::LeftButton, {}, mid);
        QMouseEvent drag(QEvent::MouseMove, QPointF(mid - QPoint(60, 0)), vp->mapToGlobal(QPointF(mid - QPoint(60, 0))), Qt::NoButton,
                         Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &drag);
        QTest::mouseRelease(vp, Qt::LeftButton, {}, mid - QPoint(60, 0));
        QCOMPARE(c->horizontalScrollBar()->value(), std::min(sx + 60, c->horizontalScrollBar()->maximum()));
        shot(win, QStringLiteral("33_image_window_100"));
        QTest::keyClick(c, Qt::Key_0); // fit again
        QVERIFY(c->isFit());
        shot(win, QStringLiteral("34_image_window_fit"));
        QTest::keyClick(win, Qt::Key_Escape);
        QVERIFY(QTest::qWaitFor([&] { return !win; }, 5000));

        // ---- back to the text diff, at that file; a binary file links to its hex dump
        QVERIFY(clickFile(QStringLiteral("pic.png")));
        QVERIFY(pictureShown(QStringLiteral("pic.png")));
        v->m_closeBtn->click();
        QCOMPARE(rw->m_diffStack->currentWidget(), rw->m_textPage);
        QCOMPARE(rw->m_files->currentIndex().row(), fileRow(QStringLiteral("pic.png")));
        const int binIdx = fileRow(QStringLiteral("data.bin"));
        const int picIdx = fileRow(QStringLiteral("pic.png"));
        QVERIFY(diff()->m_links.contains(QStringLiteral("blob:%1").arg(picIdx)));
        bool linked = false;
        for (const DiffLine& l : diff()->m_lines)
            linked |= l.file == binIdx && l.text.contains(QStringLiteral("查看十六进制对比"));
        QVERIFY(linked);
        shot(diff(), QStringLiteral("36_binary_links"));
        QVERIFY(clickLink(QStringLiteral("blob:%1").arg(binIdx)));
        QVERIFY(pictureShown(QStringLiteral("data.bin")));
        QVERIFY(v->showsHex() && !v->m_canImages && !v->m_openBtn->isVisible());
        QCOMPARE(v->m_hex->result().diffBytes, qint64(3));
        QCOMPARE(rw->m_files->currentIndex().row(), binIdx);
        shot(v, QStringLiteral("35_binary_hex"));
        v->m_imageBtn->click(); // tells why there is no picture
        QVERIFY2(v->m_message->text().contains(QStringLiteral("不是 Qt 能识别的图片")), qPrintable(v->m_message->text()));
        // a binary file in the file list: its hex dump at once (no link to click)
        QVERIFY(clickFile(QStringLiteral("notes.txt")));
        QCOMPARE(rw->m_diffStack->currentWidget(), rw->m_textPage);
        QVERIFY(clickFile(QStringLiteral("data.bin")));
        QVERIFY(pictureShown(QStringLiteral("data.bin")));
        QVERIFY(v->showsHex());

        // ---- a text file brings the text diff back; so does another commit
        QVERIFY(clickFile(QStringLiteral("pic.png")));
        QVERIFY(pictureShown(QStringLiteral("pic.png")));
        QVERIFY(clickFile(QStringLiteral("notes.txt")));
        QCOMPARE(rw->m_diffStack->currentWidget(), rw->m_textPage);
        QVERIFY(clickFile(QStringLiteral("pic.png")));
        QVERIFY(pictureShown(QStringLiteral("pic.png")));
        QVERIFY(showCommit(first));
        QCOMPARE(rw->m_diffStack->currentWidget(), rw->m_textPage);
        QVERIFY(clickFile(QStringLiteral("pic.png"))); // added in the root commit
        QVERIFY(pictureShown(QStringLiteral("pic.png")));
        QVERIFY(!v->m_pair.oldSide.present && v->m_pair.mask.isNull());

        // ---- the changes not staged: index -> work tree
        int unstaged = -1;
        for (int r = 0; r < rw->m_model->pseudoCount(); ++r)
            if (rw->m_model->at(r).flags & CfUnstaged)
                unstaged = r;
        QVERIFY(unstaged >= 0);
        rw->selectRow(unstaged, false);
        QVERIFY(QTest::qWaitFor(
            [&] { return rw->m_shownResult && rw->m_shownKey == rw->m_curKey && rw->m_shownResult->req.kind == DiffRequest::Unstaged; },
            15000));
        QCOMPARE(rw->m_diffStack->currentWidget(), rw->m_textPage);
        QVERIFY(clickFile(QStringLiteral("pic.png")));
        QVERIFY(pictureShown(QStringLiteral("pic.png")));
        QCOMPARE(v->m_pair.oldSide.label, QStringLiteral("索引"));
        QCOMPARE(v->m_pair.newSide.label, QStringLiteral("工作区"));
        QCOMPARE(v->m_pair.diffPixels, qint64(16));

        // the work tree is checked again (the window is activated, a ref changed...) and the file
        // did not change: the open window keeps its zoom, and the file stays the current one
        v->m_openBtn->click();
        QPointer<ImageDiffView> w2 = v->m_window;
        QVERIFY(w2 && w2->isVisible());
        w2->m_compare->setZoom(3);
        QVERIFY(!w2->m_compare->isFit() && qFuzzyCompare(w2->m_compare->zoom(), 3.0));
        QSignalSpy loaded(rw->m_blobs, &BlobLoader::loaded);
        rw->m_shownKey.clear();
        rw->requestDiffForCurrent();
        QVERIFY(loaded.wait(15000));
        QVERIFY(QTest::qWaitFor([&] { return rw->m_shownKey == rw->m_curKey; }, 5000));
        QVERIFY(w2 && !w2->m_compare->isFit() && qFuzzyCompare(w2->m_compare->zoom(), 3.0));
        QVERIFY(rw->blobShown() && rw->m_imageDiff->path() == QStringLiteral("pic.png"));
        QCOMPARE(rw->m_files->currentIndex().row(), fileRow(QStringLiteral("pic.png")));
        QTest::keyClick(w2, Qt::Key_Escape);
        QVERIFY(QTest::qWaitFor([&] { return !w2; }, 5000));
        // F3 with a picture shown goes back to the text diff (that is where the occurrences are)
        QVERIFY(showCommit(second));
        QVERIFY(clickFile(QStringLiteral("pic.png")));
        QVERIFY(pictureShown(QStringLiteral("pic.png")));
        rw->m_search->setText(QStringLiteral("大图"));
        rw->runSearch();
        QVERIFY(QTest::qWaitFor([&] { return rw->m_model->matchCount() > 0; }, 10000));
        rw->findNext(true);
        QVERIFY(!rw->blobShown());
        rw->m_search->clear();
    }

    // Long single-line commit subject and body wrap automatically to viewport width:
    // no horizontal scrolling needed, selection copies without bogus newlines, and resizing re-wraps.
    void commitMessageWrap()
    {
        DiffView view;
        view.resize(420, 320);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        const QString longSubj = QStringLiteral("这是一个非常长的单行提交标题用于验证自动换行功能是否能够正确地在视图宽度内折行显示避免水平滚动");
        const QString longBody = QStringLiteral("这是一段很长的单行提交描述信息，里面包含中文标点、English words 以及关键词 TARGET_WORD，用来确认提交正文在一行写很长时也会自动换行，并且选中复制不会多出换行符。");
        std::vector<DiffLine> lines;
        DiffLine s;
        s.kind = LkSubject;
        s.text = longSubj;
        lines.push_back(s);
        DiffLine b;
        b.kind = LkBody;
        b.text = longBody;
        lines.push_back(b);
        view.setContent(std::move(lines), {}, {});

        QVERIFY(view.m_wraps.contains(0));
        QVERIFY(view.m_wraps.value(0).size() > 1);
        QVERIFY(view.lineHeight(0) > view.kindHeight(LkSubject));
        QVERIFY(view.m_wraps.contains(1));
        QVERIFY(view.m_wraps.value(1).size() > 1);
        QVERIFY(view.lineHeight(1) > view.kindHeight(LkBody));
        QCOMPARE(view.horizontalScrollBar()->maximum(), 0);

        // drag across the wrapped body lines: copies a single logical line with no extra '\n'
        const auto& bodySegs = view.m_wraps.value(1);
        const int y0 = view.m_tops[1] + view.wrapRowH(LkBody) / 2;
        const int y1 = view.m_tops[1] + (int(bodySegs.size()) - 1) * view.wrapRowH(LkBody) + view.wrapRowH(LkBody) / 2;
        const QPoint p0(view.m_pad, y0);
        const QPoint p1(view.viewport()->width() - view.m_pad, y1);
        QTest::mousePress(view.viewport(), Qt::LeftButton, Qt::NoModifier, p0);
        QTest::mouseMove(view.viewport(), p1);
        QTest::mouseRelease(view.viewport(), Qt::LeftButton, Qt::NoModifier, p1);
        QCOMPARE(view.selectedText(), longBody);

        // search highlighting on wrapped body works and paints cleanly
        view.setHighlight({QStringLiteral("TARGET_WORD")}, Qt::CaseInsensitive, (1u << LkSubject) | (1u << LkBody));
        QCOMPARE(view.hitCount(), 1);
        view.setCurrentHit(0, true);
        QVERIFY(!view.grab().isNull());

        // resizing wider reduces the number of wrapped rows
        const int narrowRows = int(view.m_wraps.value(1).size());
        view.resize(1200, 320);
        QVERIFY(QTest::qWaitFor([&] {
            const int wideRows = view.m_wraps.contains(1) ? int(view.m_wraps.value(1).size()) : 1;
            return wideRows < narrowRows;
        }, 5000));
    }

    // Regression tests covering P0/P1 review fixes: fuzzy long-string matching, diff path parsing,
    // subdir single-file diff with spaces/globs, Range diff options retention, and history skipping.
    void reviewRegressions()
    {
        // 1. Fuzzy matching on long strings (>= 36 chars), nullptr hits, and rollback on failure
        {
            const QString longBranch = QStringLiteral("feature/user-authentication-service/v2");
            QVector<int> hits;
            QVERIFY(fuzzyMatch({QStringLiteral("f2")}, longBranch, &hits) >= 0);
            QCOMPARE(hits.size(), 2);
            QVERIFY(fuzzyMatch({QStringLiteral("f2")}, longBranch, nullptr) >= 0);
            hits = {99};
            QCOMPARE(fuzzyMatch({QStringLiteral("feat"), QStringLiteral("zzzz")}, longBranch, &hits), -1);
            QCOMPARE(hits, QVector<int>({99}));
        }

        // 2. DiffDoc: trailing tab on spaced paths, escaped quote / one-sided quote, empty context line
        {
            const QByteArray patch =
                "diff --git a/docs/read me.txt b/docs/read me.txt\n"
                "--- a/docs/read me.txt\t\n"
                "+++ b/docs/read me.txt\t\n"
                "@@ -1,3 +1,3 @@\n"
                " line1\n"
                "\n"
                "-old\n"
                "+new\n"
                "diff --git \"a/q\\\"1.txt\" \"b/q\\\"2.txt\"\n"
                "new file mode 100644\n"
                "--- /dev/null\n"
                "+++ \"b/q\\\"2 with space.txt\"\t\n"
                "diff --git a/plain.txt \"b/new\\tname.txt\"\n"
                "rename from plain.txt\n"
                "rename to \"new\\tname.txt\"\n";
            ParsedDiff d;
            parseDiff(patch, 0, d, 1000);
            QCOMPARE(d.files.size(), size_t(3));
            QCOMPARE(d.files[0].path, QStringLiteral("docs/read me.txt"));
            QCOMPARE(d.files[0].oldPath, QStringLiteral("docs/read me.txt"));
            QCOMPARE(d.files[0].adds, 1);
            QCOMPARE(d.files[0].dels, 1);
            QCOMPARE(d.files[1].path, QStringLiteral("q\"2 with space.txt"));
            QCOMPARE(d.files[2].path, QStringLiteral("new\tname.txt"));
        }

        // 3. DiffLoader from a subdirectory with spaced & bracket-glob filenames
        {
            const QString repo = g_tmp->path() + QStringLiteral("/subspec");
            const QString sub = repo + QStringLiteral("/src/users/[id]");
            QDir().mkpath(sub);
            git(repo, {QStringLiteral("init"), QStringLiteral("-q"), QStringLiteral("-b"), QStringLiteral("main")});
            git(repo, {QStringLiteral("config"), QStringLiteral("user.name"), QStringLiteral("tester")});
            git(repo, {QStringLiteral("config"), QStringLiteral("user.email"), QStringLiteral("tester@example.com")});
            auto write = [](const QString& p, const QByteArray& b) {
                QFile f(p);
                QVERIFY(f.open(QIODevice::WriteOnly));
                f.write(b);
            };
            write(sub + QStringLiteral("/page file.txt"), "hello world\n");
            git(repo, {QStringLiteral("add"), QStringLiteral("-A")});
            git(repo, {QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("init")});
            const QByteArray head = git(repo, {QStringLiteral("rev-parse"), QStringLiteral("HEAD")});

            DiffLoader loader(repo + QStringLiteral("/src"));
            DiffResultPtr got;
            QObject::connect(&loader, &DiffLoader::loaded, &loader, [&](DiffResultPtr r) { got = r; });
            DiffRequest req;
            req.kind = DiffRequest::Commit;
            req.hash = head;
            req.path = QStringLiteral("src/users/[id]/page file.txt");
            loader.request(req);
            QVERIFY(QTest::qWaitFor([&] { return bool(got); }, 10000));
            QVERIFY2(got->error.isEmpty(), qPrintable(got->error));
            QCOMPARE(got->diff.files.size(), size_t(1));
            QCOMPARE(got->diff.files[0].path, QStringLiteral("src/users/[id]/page file.txt"));
        }

        // 4. Range diff retains Range mode when toggling ignore-whitespace / context
        {
            const QByteArray a = m_base;
            const QByteArray b = m_kid1;
            w->showRangeDiff(a, b);
            QVERIFY(QTest::qWaitFor([&] {
                return w->m_shownResult && w->m_shownResult->req.kind == DiffRequest::Range &&
                       w->m_shownResult->req.base == a && w->m_shownResult->req.hash == b;
            }, 10000));
            w->m_wsBtn->click();
            QVERIFY(QTest::qWaitFor([&] {
                return w->m_shownResult && w->m_shownResult->req.kind == DiffRequest::Range &&
                       w->m_shownResult->req.ignoreWs && w->m_shownResult->req.base == a && w->m_shownResult->req.hash == b;
            }, 10000));
            w->m_wsBtn->click();
            QVERIFY(QTest::qWaitFor([&] {
                return w->m_shownResult && w->m_shownResult->req.kind == DiffRequest::Range && !w->m_shownResult->req.ignoreWs;
            }, 10000));
        }

        // 5. Navigation history skips commits absent from the current model
        {
            w->m_history = {m_base, QByteArrayLiteral("0000000000000000000000000000000000000000"), m_kid1};
            w->m_histPos = 2;
            w->navigateHistory(-1);
            QCOMPARE(w->m_histPos, 0);
            QCOMPARE(w->m_model->at(w->currentRow()).hash, m_base);
        }

        // 6. CommitModel: search matches merged remote names (RefInfo::remotes)
        {
            CommitModel cm;
            RawCommit rc;
            rc.hash = QByteArray(40, 'a');
            rc.subject = QStringLiteral("initial");
            cm.appendBatch({rc});
            RefInfo local;
            local.kind = RefInfo::Local;
            local.name = QStringLiteral("main");
            local.remotes = {QStringLiteral("origin")};
            cm.setRefs({{rc.hash, {local}}});
            SearchSpec sp;
            sp.mode = SearchSpec::Text;
            sp.text = QStringLiteral("origin/main");
            sp.tokens = {sp.text};
            cm.setSearch(sp);
            QCOMPARE(cm.matchCount(), 1);
        }
    }

    // The README screenshots: GITK_NG_README_REPO=<a repository made by tools/make_demo_repo.py>,
    // written to $GITK_NG_README_OUT (default: the test output). Skipped without it.
    void readmeShots()
    {
        const QString repo = qEnvironmentVariable("GITK_NG_README_REPO");
        if (repo.isEmpty())
            QSKIP("GITK_NG_README_REPO is not set");
        QString out = qEnvironmentVariable("GITK_NG_README_OUT");
        if (out.isEmpty())
            out = outDir();
        QDir().mkpath(out);
        LaunchOptions opts;
        opts.repo = RepoInfo::discover(repo);
        QVERIFY(opts.repo.valid());
        MainWindow* const fixture = w;
        auto* rw = new MainWindow(opts);
        w = rw; // the helpers work on w
        const auto restore = qScopeGuard([&] {
            w = fixture;
            delete rw;
        });
        rw->resize(1360, 840);
        rw->show();
        QVERIFY(QTest::qWaitForWindowExposed(rw));
        QVERIFY(QTest::qWaitFor([&] { return rw->m_logDone && rw->m_refsReady && rw->m_statusReady && rw->m_firstPaintMs >= 0; }, 20000));
        QTest::qWait(50);
        rw->m_firstPaintSinceStart = -1; // that is the age of the test process, not a startup time
        rw->updatePerf();
        auto save = [&](const QImage& img, const QString& name) { QVERIFY(img.save(out + QLatin1Char('/') + name + QStringLiteral(".png"))); };
        auto withPopup = [&](QWidget* popup) {
            QImage img = rw->grab().toImage();
            QPainter p(&img);
            p.drawPixmap(popup->mapToGlobal(QPoint(0, 0)) - rw->mapToGlobal(QPoint(0, 0)), popup->grab());
            return img;
        };

        // a commit with a code diff
        QVERIFY(showCommit(git(repo, {QStringLiteral("rev-parse"), QStringLiteral("feature/cache~1")})));
        QTest::qWait(200);
        save(rw->grab().toImage(), QStringLiteral("main"));

        // the branch switcher
        BranchPopup* bp = openPopup();
        QVERIFY(bp);
        QTest::qWait(200);
        save(withPopup(bp), QStringLiteral("branches"));
        QTest::keyClick(bp->m_filter, Qt::Key_Escape);
        QVERIFY(QTest::qWaitFor([&] { return !rw->m_branchPopup; }, 5000));

        // search: matches in the list and in the diff
        rw->m_search->setFocus();
        QKeyEvent typed(QEvent::KeyPress, 0, Qt::NoModifier, QStringLiteral("缓存")); // keyClicks() takes ASCII only
        QApplication::sendEvent(rw->m_search, &typed);
        QVERIFY(QTest::qWaitFor([&] { return !rw->m_searchTimer.isActive() && !rw->m_searchBusy && !rw->m_bodySearchBusy; }, 10000));
        QVERIFY(rw->m_model->matchCount() > 0);
        QTest::qWait(500);
        save(rw->grab().toImage(), QStringLiteral("search"));
        w->m_search->clear();

        // the dark theme
        rw->m_list->setFocus();
        rw->m_themeActs[2]->trigger();
        QVERIFY(showCommit(git(repo, {QStringLiteral("rev-parse"), QStringLiteral("main~4")})));
        QTest::qWait(200);
        save(rw->grab().toImage(), QStringLiteral("dark"));
        rw->m_themeActs[1]->trigger();
    }
};

int main(int argc, char* argv[])
{
    QTemporaryDir tmp;
    g_tmp = &tmp;
    // offscreen, with a desktop-sized screen; settings in a throwaway ini (never the registry)
    const QString cfg = tmp.filePath(QStringLiteral("screens.json"));
    {
        QFile f(cfg);
        f.open(QIODevice::WriteOnly);
        f.write(R"({"screens":[{"name":"test","x":0,"y":0,"width":1920,"height":1080,"logicalDpi":96,"dpr":1}]})");
    }
    // platform arguments are ':'-separated, so no drive letter: relative to the temp dir
    QDir::setCurrent(tmp.path());
    qputenv("QT_QPA_PLATFORM", "offscreen:configfile=screens.json");
    qputenv("GITK_NG_SETTINGS", tmp.filePath(QStringLiteral("settings.ini")).toUtf8());
    qputenv("GIT_TERMINAL_PROMPT", "0");
    qputenv("LC_ALL", "C");
    qputenv("LANGUAGE", "C");
    // Git for Windows may enable core.fsmonitor system-wide: `git status` would then leave a
    // daemon behind for each throw-away repository (for good, when an aborted run keeps the dir)
    qputenv("GIT_CONFIG_COUNT", "1");
    qputenv("GIT_CONFIG_KEY_0", "core.fsmonitor");
    qputenv("GIT_CONFIG_VALUE_0", "false");
    qputenv("QT_FORCE_STDERR_LOGGING", "1"); // warnings to the pipe, not OutputDebugString
    // the offscreen plugin's FreeType font database only scans <Qt>/lib/fonts by default
    if (!qEnvironmentVariableIsSet("QT_QPA_FONTDIR"))
        qputenv("QT_QPA_FONTDIR", (qEnvironmentVariable("SystemRoot", QStringLiteral("C:/Windows")) + QStringLiteral("/Fonts")).toUtf8());

    QApplication::setHighDpiScaleFactorRoundingPolicy(Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
    QApplication app(argc, argv);
    QDir::setCurrent(QCoreApplication::applicationDirPath()); // config read; let the temp dir go
    QApplication::setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    QApplication::setEffectEnabled(Qt::UI_AnimateCombo, false);
    int rc;
    {
        UiTest t;
        rc = QTest::qExec(&t, argc, argv);
    }
    Theme::waitFontWarmUp();
    return rc;
}

#include "tst_ui.moc"
