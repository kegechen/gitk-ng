#pragma once

#include "DiffDoc.h"

#include <QAbstractScrollArea>
#include <QFont>
#include <QFontMetricsF>
#include <QHash>
#include <QRawFont>
#include <QStringList>
#include <QTimer>
#include <utility>
#include <vector>

// Custom-painted, virtualised viewer for commit headers + unified diffs, optionally shown side by
// side (old version left, new version right; see SplitDiff.h).
// Only visible lines are laid out and drawn, so 100k-line diffs scroll as
// smoothly as tiny ones and opening a commit costs O(visible lines).
class DiffView : public QAbstractScrollArea {
    Q_OBJECT
    friend class UiTest; // tests/tst_ui.cpp
public:
    explicit DiffView(QWidget* parent = nullptr);

    // horizontal padding of ref badges (SsRef* spans) beyond their text
    static constexpr int kBadgePad = 5;

    void setContent(std::vector<DiffLine> lines, std::vector<FileEntry> files, QStringList links);
    void setMessage(const QString& msg);
    void updateLine(int index, const QString& text, const QVector<DiffSpan>& spans);
    void scrollToFile(int file);
    int currentFile() const { return m_curFile; }
    const std::vector<FileEntry>& files() const { return m_files; }
    int lineCount() const { return int(m_lines.size()); }

    // ---- side-by-side layout (off: the git diff style). Combined diffs of merges (--cc) have no
    // old / new side and stay unified whatever is asked: canSideBySide() tells.
    void setSideBySide(bool on);
    bool sideBySide() const { return m_wantSplit; }
    bool sideBySideActive() const { return m_split; }
    bool canSideBySide() const { return m_canSplit; }

    bool hasSelection() const;
    QString selectedText() const;
    void selectAll();
    void copy() const;
    void refreshMetrics();

    // ---- search highlighting
    // Marks every occurrence of `terms` in the lines whose kind is in `kinds` (bits 1 << LineKind);
    // the current occurrence is drawn in a stronger colour. Kept across setContent(), which finds
    // the occurrences of the new document (none current). Returns false if nothing changed.
    bool setHighlight(const QStringList& terms, Qt::CaseSensitivity cs, quint32 kinds);
    int hitCount() const { return int(m_hits.size()); }
    int currentHit() const { return m_curHit; }
    // Makes occurrence `index` the current one (-1: none); `reveal` scrolls it into view.
    void setCurrentHit(int index, bool reveal = true);
    // To the next / previous occurrence; false (and no change) past either end.
    bool stepHit(bool forward);

signals:
    void linkActivated(const QString& link);
    void currentFileChanged(int file);
    void hitsChanged(); // the occurrences, or which one is current
    void sideBySideAvailable(bool can); // canSideBySide() changed (a new document)

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void scrollContentsBy(int dx, int dy) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void contextMenuEvent(QContextMenuEvent*) override;
    void changeEvent(QEvent*) override;
    void leaveEvent(QEvent*) override;

private:
    struct Pos {
        int line = -1;
        int col = 0;
    };
    static bool less(const Pos& a, const Pos& b) { return a.line < b.line || (a.line == b.line && a.col < b.col); }

    struct WrapSegment {
        int start = 0;
        int len = 0;
    };
    void relayout();
    void rewrap();
    void clearInteractionState();
    int stickyFileAt(int vpY) const;
    void updateScrollBars();
    int kindHeight(quint8 kind) const;
    int lineHeight(int i) const;
    int wrapTopPad(quint8 kind) const { return kind == LkSubject ? 5 : 0; }
    int wrapRowH(quint8 kind) const { return kind == LkSubject ? m_subjectLineH : m_uiH; }
    static bool isWrapped(quint8 kind) { return kind == LkSubject || kind == LkBody; }
    int lineAtY(int docY) const;
    const QFont& fontFor(quint8 kind) const;
    bool isMono(quint8 kind) const { return kind >= LkMeta; }
    bool scrollsH(int i) const;
    // Where the text of line i starts (x = 0: the viewport's left edge, before horizontal scrolling);
    // `side` picks the pane of a side-by-side row.
    qreal originX(int i, int side = 0) const;
    int gutterOf(const DiffLine& l) const { return !m_split && l.kind >= LkMeta ? m_gutterW : 0; }
    int paneW() const; // width of the left pane (the right one gets what is left after the divider)
    int sideAtX(int x) const { return m_split && x > paneW() ? 1 : 0; }
    static const QString& textOf(const DiffLine& l, int side) { return side && l.split ? l.text2 : l.text; }
    void setSplit(bool on); // switches the document between its unified and side-by-side form
    void paintSplitRow(QPainter& p, int i, int y, int sx, const Pos* s0, const Pos* s1);
    void paintCell(QPainter& p, int i, int side, int y, int sx, const Pos* s0, const Pos* s1);
    // Mono lines: `allAscii` checks whether every character is single-cell printable ASCII (safe for
    // O(1) col * m_charW coordinate math even with CJK-capable mono fonts); `plainMono` checks
    // whether m_mono covers every glyph without falling back to m_monoAlt.
    static bool allAscii(QStringView s);
    bool plainMono(QStringView s) const;
    qreal monoAdvance(QStringView s) const;
    void drawMono(QPainter& p, const QPointF& pt, const QString& s) const;
    qreal colX(int i, int col, int side = 0) const;
    int colAt(int i, qreal x, bool round, int side = 0) const;
    // The position under a point; `side` (-1: the pane the point is in) picks the pane of side-by-side rows.
    Pos posAt(const QPoint& vp, int side = -1) const;
    int linkAt(const QPoint& vp, int* lineOut = nullptr) const;
    bool selection(Pos& a, Pos& b) const;
    void paintLine(QPainter& p, int i, int y, int sx, const Pos* s0, const Pos* s1);
    void paintFileBar(QPainter& p, int file, int y, int h);
    void updateCurrentFile();
    void autoScrollStep();

    struct Hit {
        int line = 0;
        int col = 0;
        int len = 0;
        int side = 0; // side-by-side rows: 0 old (left), 1 new (right)
    };
    void findHits();
    void revealHit(const Hit& h);
    // The occurrences on line `i`: indexes [first, second) into m_hits.
    std::pair<int, int> hitsOn(int i) const;

    std::vector<DiffLine> m_lines;
    // side-by-side: m_lines holds the rows; the unified document is kept here, with the source line
    // each row stems from
    std::vector<DiffLine> m_src;
    std::vector<int> m_rowSrc;
    bool m_wantSplit = false; // asked for
    bool m_canSplit = true;   // the document has an old / new side
    bool m_split = false;     // m_lines are side-by-side rows
    int m_selSide = 0;        // the pane a selection is made in (side-by-side)
    int m_cellW = 0;          // widest cell of the side-by-side rows
    std::vector<FileEntry> m_files;
    QStringList m_links;
    std::vector<int> m_tops;
    QHash<int, QVector<WrapSegment>> m_wraps; // soft-wrapped visual lines for LkSubject / LkBody
    std::vector<int> m_wrappableLines;
    int m_wrapW = 0;
    bool m_hasWrappable = false;
    QString m_message;
    int m_contentW = 0;

    QFont m_ui, m_mono, m_monoAlt, m_subject, m_bold, m_badge;
    QFontMetricsF m_fmMono{QFont()}, m_fmMonoAlt{QFont()}, m_fmUi{QFont()}, m_fmSubject{QFont()}, m_fmBold{QFont()};
    QRawFont m_monoRaw; // glyph coverage of the mono face alone
    qreal m_charW = 7;
    int m_monoH = 18, m_uiH = 22, m_subjectLineH = 26, m_subjectH = 36, m_fileH = 44, m_fileGap = 12, m_blankH = 10, m_sepH = 18, m_noticeH = 32;
    int m_gutterW = 0, m_numW = 0, m_labelW = 70;
    const int m_pad = 16;

    Pos m_anchor, m_caret;
    bool m_selecting = false;
    int m_pressLink = -1;
    int m_hoverLink = -1;
    int m_hoverLine = -1;
    QTimer m_autoScroll;
    QPoint m_lastMouse;
    int m_curFile = -1;

    QStringList m_hlTerms;
    Qt::CaseSensitivity m_hlCase = Qt::CaseInsensitive;
    quint32 m_hlKinds = 0;
    std::vector<Hit> m_hits; // ordered by line, then column
    int m_curHit = -1;
};
