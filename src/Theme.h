#pragma once

#include <QColor>
#include <QFont>

class QWidget;

struct Theme {
    bool dark = false;
    QColor window, base, panel, menu, text, dim, faint, border, accent, accentFg, accentSoft;
    QColor selection, selectionInactive, hover, pressed;
    QColor matchBg, matchBar, matchCur; // search hits; matchCur: the current hit
    QColor addBg, addGutter, addFg, delBg, delGutter, delFg;
    QColor hunkBg, hunkFg, fileBg, metaFg, gutterFg, linkFg, textSel;
    QColor tagColor, stashColor, otherColor, unstagedColor, stagedColor, headColor;
    QColor scroll, scrollHover;
    QColor lanes[8];

    const QColor& lane(int i) const { return lanes[i & 7]; }
    QColor statusColor(QChar status) const;

    static const Theme& current();
    static void apply(bool dark);
    static bool systemPrefersDark();
    static void applyWindowFrame(QWidget* w);

    // Every font is a single family that covers the text drawn with it on the startup path.
    // A family list, or a glyph the face lacks, makes Qt build the system fallback list, which
    // populates the whole font database first: 0.4-0.9 s on the GUI thread with a few hundred
    // fonts installed. See warmUpFontFallbacks().
    static QFont uiFont();
    static QFont monoFont();
    // UI face at the mono size: draws the characters the mono face lacks (CJK etc.) in diffs.
    static QFont monoAltFont();
    // The families of uiFont() / monoFont(): chosen ones (empty: the default), see the font
    // settings. A chosen family without CJK makes Chinese text take the slow fallback path.
    static void setFontChoice(const QString& ui, const QString& mono);
    static QString uiChoice();
    static QString monoChoice();
    static QString defaultUiFamily();
    static QString defaultMonoFamily();
    static QFont iconFont(qreal pt = 10.5);
    // The text size at 100 % zoom (UI and mono fonts).
    static constexpr qreal kBasePt = 9.5;

    // Zoom in percent, one of the levels 75 … 200 (as in Chrome). Every font above scales with it.
    static int zoom();
    static void setZoom(int percent); // snaps to the nearest level
    // The next level up (dir > 0) or down from `percent`; the last one at either end.
    static int zoomStep(int percent, int dir);
    static int minZoom();
    static int maxZoom();

    // Populates the font database on a worker thread so a later glyph fallback (emoji, rare
    // scripts) is cheap. Holds Qt's font mutex for ~0.5 s, so call it when the UI is idle.
    static void warmUpFontFallbacks();
    static void waitFontWarmUp(); // before QApplication is destroyed
};

QColor mix(const QColor& a, const QColor& b, qreal t);
