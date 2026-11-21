#include "FontDialog.h"
#include "Theme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCompleter>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>

namespace {

constexpr int kVisibleItems = 14; // the lists scroll beyond this

QStringList families(QFontDatabase::WritingSystem ws = QFontDatabase::Any)
{
    QStringList out;
    for (const QString& f : QFontDatabase::families(ws))
        if (!f.startsWith(QLatin1Char('@')) && !QFontDatabase::isPrivateFamily(f)) // '@': vertical CJK variants
            out << f;
    return out;
}

// Row 0 is the default (data: empty), then the families; `chosen` is kept even when the list lacks it.
void fill(QComboBox* c, QStringList list, const QString& def, const QString& chosen)
{
    const QSignalBlocker block(c);
    if (!chosen.isEmpty() && !list.contains(chosen))
        list.prepend(chosen);
    c->clear();
    c->addItem(QStringLiteral("默认（%1）").arg(def), QString());
    for (const QString& f : std::as_const(list))
        c->addItem(f, f);
    c->setCurrentIndex(std::max(0, c->findData(chosen)));
}

QLabel* sampleLabel(const QString& text, QWidget* parent)
{
    auto* l = new QLabel(text, parent);
    l->setObjectName(QStringLiteral("fontSample"));
    l->setTextFormat(Qt::PlainText);
    l->setFrameShape(QFrame::StyledPanel);
    l->setMargin(8);
    l->setMinimumHeight(56);
    return l;
}

} // namespace

FontDialog::FontDialog(QWidget* parent) : QDialog(parent)
{
    setWindowTitle(QStringLiteral("字体"));
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(18, 16, 18, 14);
    v->setSpacing(10);

    auto* form = new QFormLayout;
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);
    v->addLayout(form);

    m_ui = makeCombo();
    // only faces with Chinese glyphs: the UI text is Chinese, and a fallback face is slow to set up
    fill(m_ui, families(QFontDatabase::SimplifiedChinese), Theme::defaultUiFamily(), Theme::uiChoice());
    form->addRow(QStringLiteral("界面字体"), m_ui);
    m_uiSample = sampleLabel(QStringLiteral("提交说明 Commit message 0123456789 · 分支 main · 3 天前"), this);
    form->addRow(QString(), m_uiSample);

    m_mono = makeCombo();
    m_monoOnly = new QCheckBox(QStringLiteral("只列出等宽字体"), this);
    const QString mono = Theme::monoChoice();
    m_monoOnly->setChecked(mono.isEmpty() || QFontDatabase::isFixedPitch(mono));
    connect(m_monoOnly, &QCheckBox::toggled, this, &FontDialog::fillMono);
    fillMono();
    form->addRow(QStringLiteral("等宽字体"), m_mono);
    form->addRow(QString(), m_monoOnly);
    m_monoSample = sampleLabel(QStringLiteral("@@ -12,7 +12,9 @@ int main()\n+    return fib(10); // 中文注释 0O 1lI {}[]"), this);
    form->addRow(QString(), m_monoSample);

    auto* hint = new QLabel(QStringLiteral("等宽字体用于差异和提交号。字号随缩放（Ctrl+= / Ctrl+-）一起调整。\n"
                                           "等宽字体不含中文时，差异里的中文用界面字体显示。"),
                            this);
    hint->setObjectName(QStringLiteral("dimLabel"));
    hint->setWordWrap(true);
    v->addWidget(hint);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::RestoreDefaults, this);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("确定"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    buttons->button(QDialogButtonBox::RestoreDefaults)->setText(QStringLiteral("恢复默认"));
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(buttons->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, this, [this] {
        m_ui->setCurrentIndex(0);
        m_mono->setCurrentIndex(0);
    });
    v->addWidget(buttons);

    updateSamples();
}

QComboBox* FontDialog::makeCombo()
{
    auto* c = new QComboBox(this);
    c->setEditable(true); // type to search: any part of the name
    c->setInsertPolicy(QComboBox::NoInsert);
    c->setMaxVisibleItems(kVisibleItems);
    c->setMinimumContentsLength(30);
    c->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    QCompleter* comp = c->completer();
    if (!comp) {
        comp = new QCompleter(c->model(), c);
        c->setCompleter(comp);
    }
    comp->setCaseSensitivity(Qt::CaseInsensitive);
    comp->setFilterMode(Qt::MatchContains);
    comp->setCompletionMode(QCompleter::PopupCompletion);
    comp->setMaxVisibleItems(kVisibleItems);
    // text that names no font: back to the current one
    connect(c->lineEdit(), &QLineEdit::editingFinished, c, [c] {
        const int i = c->findText(c->lineEdit()->text(), Qt::MatchFixedString);
        c->setCurrentIndex(i >= 0 ? i : c->currentIndex());
        c->lineEdit()->setText(c->currentText());
    });
    connect(c, &QComboBox::currentIndexChanged, this, &FontDialog::updateSamples);
    return c;
}

void FontDialog::fillMono()
{
    const QString keep = m_mono->count() ? monoFamily() : Theme::monoChoice();
    QStringList list = families();
    if (m_monoOnly->isChecked())
        list.erase(std::remove_if(list.begin(), list.end(), [](const QString& f) { return !QFontDatabase::isFixedPitch(f); }),
                   list.end());
    fill(m_mono, list, Theme::defaultMonoFamily(), keep);
    updateSamples();
}

QString FontDialog::uiFamily() const
{
    return m_ui->currentData().toString();
}

QString FontDialog::monoFamily() const
{
    return m_mono->currentData().toString();
}

void FontDialog::updateSamples()
{
    if (!m_uiSample || !m_monoSample)
        return;
    QFont ui(uiFamily().isEmpty() ? Theme::defaultUiFamily() : uiFamily());
    ui.setPointSizeF(Theme::uiFont().pointSizeF());
    m_uiSample->setFont(ui);
    QFont mono(monoFamily().isEmpty() ? Theme::defaultMonoFamily() : monoFamily());
    mono.setStyleHint(QFont::Monospace);
    mono.setPointSizeF(Theme::monoFont().pointSizeF());
    m_monoSample->setFont(mono);
}
