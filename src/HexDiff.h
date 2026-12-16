#pragma once

#include <QAbstractScrollArea>
#include <QByteArray>
#include <QFont>
#include <vector>

// Offset-aligned hex comparison of two byte strings, 16 bytes to a row. Rows that are equal are
// folded away except for `context` rows around a change; of a changed row both versions are
// listed (old, then new), like the - / + lines of a text diff.
namespace HexDiff {

constexpr int kRowBytes = 16;
// Only this many bytes of either side are compared (the rows are listed in memory).
constexpr qsizetype kMaxCompare = 8 << 20;

struct Line {
    enum Kind : quint8 {
        Same, // a row both sides have
        Old,  // a changed row, as in the old version (absent when that ends before the row)
        New,  // the same row in the new version
        Fold, // `count` equal rows left out, from `row` on
    };
    quint32 row = 0;
    quint32 count = 1;
    Kind kind = Same;
};

struct Result {
    std::vector<Line> lines;
    qint64 diffBytes = 0; // offsets where the sides differ; the bytes of the longer one past the shorter count
    qint64 diffRows = 0;
    bool truncated = false; // the sides are longer than kMaxCompare
};

Result compute(const QByteArray& oldData, const QByteArray& newData, int context = 1);

} // namespace HexDiff

// Virtualised viewer of a HexDiff::Result.
class HexDiffView : public QAbstractScrollArea {
    Q_OBJECT
    friend class UiTest; // tests/tst_ui.cpp
public:
    explicit HexDiffView(QWidget* parent = nullptr);

    void setData(const QByteArray& oldData, const QByteArray& newData);
    const HexDiff::Result& result() const { return m_res; }
    void refreshMetrics();

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void scrollContentsBy(int dx, int dy) override;
    void changeEvent(QEvent*) override;

private:
    void updateScrollBars();
    void paintRow(QPainter& p, const HexDiff::Line& l, int y, int sx);

    QByteArray m_old, m_new;
    HexDiff::Result m_res;
    QFont m_mono, m_ui;
    qreal m_charW = 7;
    int m_lineH = 18;
    int m_markW = 0, m_offsetX = 0, m_hexX = 0, m_asciiX = 0, m_contentW = 0; // in pixels
    const int m_pad = 12;
};
