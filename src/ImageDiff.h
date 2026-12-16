#pragma once

#include "BlobLoader.h"

#include <QAbstractScrollArea>
#include <QBrush>
#include <QImage>
#include <QPoint>
#include <QPointer>
#include <QString>
#include <QWidget>

class HexDiffView;
class QLabel;
class QStackedWidget;
class QToolButton;

// One half of the picture comparison: a picture, or the reason there is none.
struct ImagePane {
    QImage image;
    QString title;  // "旧 · 父提交 1a2b3c4"
    QString detail; // "PNG · 256 × 128 · 12.3 KB"
    QString note;   // drawn instead of the picture
};

// The pixels where `a` and `b` differ, as a translucent mask over the larger of the two sizes
// (pixels outside the smaller picture differ; fully transparent pixels are all equal). `differing`
// gets their number. A null image comes back (and -1) when the pictures are too large to compare.
QImage diffMask(const QImage& a, const QImage& b, qint64* differing = nullptr);

// The old and the new picture side by side. Both are drawn at the same scale and scroll together.
//   Preview: the small one inside the detail pane. Always scaled down to fit (and never past
//            kPreviewMax times when it is small); no scrolling; a double click asks for the window.
//   Viewer:  the one of the comparison window: fit to the window or any zoom (wheel: around the
//            pointer; drag: pan; double click: fit <-> 100 %; keys + - 0 1).
class ImageCompare : public QAbstractScrollArea {
    Q_OBJECT
    friend class UiTest; // tests/tst_ui.cpp
public:
    enum Mode { Preview, Viewer };
    Mode mode() const { return m_mode; }
    static constexpr qreal kPreviewMax = 4;  // the zoom of a small picture in the preview
    static constexpr qreal kFitMax = 16;     // ... and in the window
    static constexpr qreal kMinZoom = 0.02, kMaxZoom = 64;

    ImageCompare(Mode mode, QWidget* parent = nullptr);

    void setPanes(const ImagePane& oldPane, const ImagePane& newPane);
    void setMask(const QImage& mask); // what diffMask() returned (null: none)
    void setMarkDiff(bool on);

    // 1.0: one picture pixel per screen pixel (100 %).
    qreal zoom() const;
    bool isFit() const { return m_fit; }
    void fit();
    void setZoom(qreal zoom, const QPoint* anchor = nullptr); // anchor: viewport point that stays put
    void zoomBy(qreal factor, const QPoint* anchor = nullptr);
    void refreshMetrics();

signals:
    void zoomChanged();
    void openRequested(); // Preview: double click

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void scrollContentsBy(int dx, int dy) override;
    void changeEvent(QEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void keyPressEvent(QKeyEvent*) override;

private:
    struct Cache {
        QSize size;
        qreal dpr = 0;
        QImage image;
    };

    qreal fitZoom() const;
    QSize paneSize(int side) const;
    QPointF boxOrigin(const QSize& pane, qreal scale) const;
    void updateScrollBars();
    void paintCaption(QPainter& p, const QRect& r, const ImagePane& pane);
    const QImage& scaledImage(int side, const QSize& size);
    const QImage& scaledMask(const QSize& size);
    void invalidateCaches();

    Mode m_mode;
    ImagePane m_panes[2];
    QImage m_mask;
    QSize m_box; // the larger of the two pictures, in picture pixels
    bool m_mark = false;
    bool m_fit = true;
    qreal m_zoom = 1;
    Cache m_cache[2], m_maskCache;
    qreal m_lastDpr = 0;
    QBrush m_checkerBrush;
    bool m_checkerDark = false;
    bool m_checkerValid = false;
    QFont m_ui, m_bold;
    int m_captionH = 40;
    const int m_pad = 14;
    bool m_panning = false;
    QPoint m_lastPos;
};

// The detail-pane view of an image file that changed (Embedded), or the same inside a window of
// its own that gives room to zoom (Window): the pictures side by side, or the hex dump of the two
// files, to switch between.
class ImageDiffView : public QWidget {
    Q_OBJECT
    friend class UiTest; // tests/tst_ui.cpp
public:
    enum Mode { Embedded, Window };
    ImageDiffView(Mode mode, QWidget* parent = nullptr);

    void showLoading(const QString& path);
    void showMessage(const QString& path, const QString& text);
    void setContent(const QString& path, const BlobPair& pair);
    QString path() const { return m_path; }
    bool isLoaded() const { return m_loaded; }
    bool showsHex() const;
    void setShowHex(bool hex);
    // Shows this comparison in the comparison window (Embedded: the "放大对比" button and a
    // double click). There is one such window; it is reused while it is open.
    ImageDiffView* openInWindow();
    void refreshMetrics();

signals:
    void closeRequested(); // Embedded: "返回差异"

protected:
    void changeEvent(QEvent*) override;
    void keyPressEvent(QKeyEvent*) override; // Window: Esc closes

private:
    void buildUi();
    void showPage();
    void updateTitle();
    void updateControls();
    void updateInfo();
    QToolButton* button(const QString& text, const QString& tip, bool checkable = false);

    Mode m_mode;
    QString m_path;
    BlobPair m_pair;
    bool m_loaded = false;
    bool m_canImages = false, m_canHex = false;
    bool m_hexReady = false;
    QPointer<ImageDiffView> m_window; // Embedded: the comparison window

    QLabel* m_title = nullptr;
    QToolButton* m_imageBtn = nullptr;
    QToolButton* m_hexBtn = nullptr;
    QToolButton* m_markBtn = nullptr;
    QToolButton* m_fitBtn = nullptr;
    QToolButton* m_actualBtn = nullptr;
    QToolButton* m_zoomOutBtn = nullptr;
    QToolButton* m_zoomInBtn = nullptr;
    QToolButton* m_openBtn = nullptr;
    QToolButton* m_closeBtn = nullptr;
    QLabel* m_info = nullptr;
    QLabel* m_hint = nullptr;
    QStackedWidget* m_stack = nullptr;
    ImageCompare* m_compare = nullptr;
    HexDiffView* m_hex = nullptr;
    QLabel* m_message = nullptr;
};
