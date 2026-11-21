#pragma once

#include "DiffDoc.h"

#include <QAbstractScrollArea>
#include <QFont>
#include <QRawFont>
#include <QStringList>
#include <QTimer>
#include <utility>
#include <vector>

// Custom-painted, virtualised viewer for commit headers + unified diffs.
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

    void relayout();
    void updateScrollBars();
    int kindHeight(quint8 kind) const;
    int lineAtY(int docY) const;
    const QFont& fontFor(quint8 kind) const;
    bool isMono(quint8 kind) const { return kind >= LkMeta; }
    bool scrollsH(quint8 kind) const { return kind != LkFileHeader; }
    qreal originX(int i) const;
    // Mono lines: characters the mono face lacks are drawn with m_monoAlt explicitly instead of
    // leaving them to Qt's font merging (whose first use costs 0.4-0.9 s, see Theme::uiFont).
    bool plainMono(QStringView s) const;
    qreal monoAdvance(QStringView s) const;
    void drawMono(QPainter& p, const QPointF& pt, const QString& s) const;
    qreal colX(int i, int col) const;
    int colAt(int i, qreal x, bool round) const;
    Pos posAt(const QPoint& vp) const;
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
    };
    void findHits();
    void revealHit(const Hit& h);
    // The occurrences on line `i`: indexes [first, second) into m_hits.
    std::pair<int, int> hitsOn(int i) const;

    std::vector<DiffLine> m_lines;
    std::vector<FileEntry> m_files;
    QStringList m_links;
    std::vector<int> m_tops;
    QString m_message;
    int m_contentW = 0;

    QFont m_ui, m_mono, m_monoAlt, m_subject, m_bold, m_badge;
    QRawFont m_monoRaw; // glyph coverage of the mono face alone
    qreal m_charW = 7;
    int m_monoH = 18, m_uiH = 22, m_subjectH = 36, m_fileH = 44, m_fileGap = 12, m_blankH = 10, m_sepH = 18, m_noticeH = 32;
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
