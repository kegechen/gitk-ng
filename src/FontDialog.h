#pragma once

#include <QDialog>

class QCheckBox;
class QComboBox;
class QLabel;

// Settings → 字体: the UI face and the monospace face (diffs, hashes). Both lists are
// searchable (type any part of a name) and scroll within a bounded popup.
class FontDialog : public QDialog {
    Q_OBJECT
public:
    explicit FontDialog(QWidget* parent);

    QString uiFamily() const;   // empty: the default
    QString monoFamily() const; // empty: the default

private:
    friend class UiTest; // tests/tst_ui.cpp

    QComboBox* makeCombo();
    void fillMono();
    void updateSamples();

    QComboBox* m_ui = nullptr;
    QComboBox* m_mono = nullptr;
    QCheckBox* m_monoOnly = nullptr;
    QLabel* m_uiSample = nullptr;
    QLabel* m_monoSample = nullptr;
};
