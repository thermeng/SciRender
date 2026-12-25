#include "ui/uikit.h"

#include "ui/widgets/wheel_guard.h"

#include <QAbstractButton>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QGuiApplication>
#include <QGroupBox>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QRadioButton>
#include <QSlider>
#include <QSpinBox>
#include <QScreen>
#include <QFormLayout>
#include <QFrame>
#include <QStyle>
#include <QSvgRenderer>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <memory>

namespace uikit {

// Type scale is expressed relative to the base font so system text scaling
// moves the whole UI together. 12/13/11 are the reference sizes at a 12px base.
namespace {

constexpr qreal kLabelFactor = 13.0 / 12.0;
constexpr qreal kHeaderFactor = 13.0 / 12.0;
constexpr qreal kNoteFactor = 11.0 / 12.0;
constexpr qreal kMonoFactor = 11.0 / 12.0;
constexpr qreal kHeaderSpacing = 0.2;

QFont scaledFont(qreal factor, QFont::Weight weight, qreal letterSpacing) {
    QFont f = QApplication::font();
    if (f.pixelSize() > 0) {
        f.setPixelSize(qMax(1, qRound(f.pixelSize() * factor)));
    } else if (f.pointSizeF() > 0.0) {
        f.setPointSizeF(qMax(0.1, f.pointSizeF() * factor));
    } else {
        f.setPixelSize(12);
    }
    f.setWeight(weight);
    if (letterSpacing != 0.0)
        f.setLetterSpacing(QFont::AbsoluteSpacing, letterSpacing);
    return f;
}

QFont makeMono(qreal factor) {
    QFont f = scaledFont(factor, QFont::Normal, 0.0);
    // JetBrains Mono when installed; Consolas is the crisp native Windows
    // fallback instead of whatever Qt picks for a missing family.
    f.setFamilies({QStringLiteral("JetBrains Mono"), QStringLiteral("Consolas"),
                   QStringLiteral("Courier New")});
    f.setStyleHint(QFont::Monospace);
    f.setFixedPitch(true);
    return f;
}

void applyHeaderFont(QWidget* w) {
    if (!w) return;
    w->setFont(scaledFont(kHeaderFactor, QFont::DemiBold, kHeaderSpacing));
}

} // namespace

namespace {

QFont baseFont() { return scaledFont(1.0, QFont::Normal, 0.0); }
QFont labelFont() { return scaledFont(kLabelFactor, QFont::Normal, 0.0); }
QFont headerFont() { return scaledFont(kHeaderFactor, QFont::DemiBold, kHeaderSpacing); }
QFont noteFont() { return scaledFont(kNoteFactor, QFont::Normal, 0.0); }
QFont monoFont() { return makeMono(kMonoFactor); }

} // namespace

QFont mono(qreal factor) {
    return makeMono(factor);
}

QLabel* header(const QString& text, QWidget* parent) {
    auto* label = new QLabel(text, parent);
    label->setProperty("uikitFontRole", QStringLiteral("header"));
    label->setFont(headerFont());
    return label;
}

QLabel* note(const QString& text, QWidget* parent) {
    auto* label = new QLabel(text, parent);
    label->setWordWrap(true);
    // Palette role instead of a stylesheet: follows theme changes without a
    // repolish. Dark (not placeholder-text) keeps persistent help text
    // readable in both themes.
    label->setForegroundRole(QPalette::Dark);
    label->setProperty("uikitFontRole", QStringLiteral("note"));
    label->setFont(noteFont());
    return label;
}

QFrame* hline(QWidget* parent) {
    auto* line = new QFrame(parent);
    line->setFrameShape(QFrame::NoFrame);
    line->setFixedHeight(1);
    line->setAutoFillBackground(true);
    line->setBackgroundRole(QPalette::Mid);
    return line;
}

QFrame* vline(QWidget* parent) {
    auto* line = new QFrame(parent);
    line->setFrameShape(QFrame::NoFrame);
    line->setFixedWidth(1);
    line->setAutoFillBackground(true);
    line->setBackgroundRole(QPalette::Mid);
    return line;
}

void markNumeric(QWidget* w) {
    if (!w) return;
    if (qobject_cast<QLineEdit*>(w) || qobject_cast<QSpinBox*>(w) ||
        qobject_cast<QDoubleSpinBox*>(w))
        w->setProperty("uikitNumeric", true);
}

void applyTypography(QWidget* root) {
    if (!root) return;

    const QFont base = baseFont();
    const QFont label = labelFont();
    const QFont header = headerFont();
    const QFont note = noteFont();
    const QFont mono = monoFont();

    for (QLabel* lbl : root->findChildren<QLabel*>()) {
        const QString role = lbl->property("uikitFontRole").toString();
        const bool isNote = role == QLatin1String("note");
        const bool isHeader = role == QLatin1String("header")
                              || lbl->objectName().endsWith(QLatin1String("Header"));
        if (isNote) {
            lbl->setFont(note);
            if (lbl->styleSheet().isEmpty())
                lbl->setStyleSheet("background: transparent;");
        } else if (isHeader) {
            lbl->setFont(header);
            if (lbl->styleSheet().isEmpty())
                lbl->setStyleSheet("background: transparent; padding-top: 8px;");
        } else {
            lbl->setFont(label);
            if (lbl->styleSheet().isEmpty())
                lbl->setStyleSheet("background: transparent;");
        }
    }

    for (QLineEdit* le : root->findChildren<QLineEdit*>())
        le->setFont(le->property("uikitNumeric").toBool() ? mono : base);
    for (QSpinBox* sb : root->findChildren<QSpinBox*>()) sb->setFont(mono);
    for (QDoubleSpinBox* sb : root->findChildren<QDoubleSpinBox*>()) sb->setFont(mono);
    for (QComboBox* cb : root->findChildren<QComboBox*>()) cb->setFont(base);
    for (QCheckBox* cb : root->findChildren<QCheckBox*>()) cb->setFont(base);
    for (QRadioButton* rb : root->findChildren<QRadioButton*>()) rb->setFont(base);
    for (QPushButton* btn : root->findChildren<QPushButton*>()) btn->setFont(base);
    for (QSlider* sl : root->findChildren<QSlider*>()) sl->setFont(base);
    for (QGroupBox* gb : root->findChildren<QGroupBox*>()) gb->setFont(base);
    for (QToolButton* tb : root->findChildren<QToolButton*>()) {
        if (tb->objectName().endsWith(QLatin1String("Header")) ||
            tb->property("uikitFontRole").toString() == QLatin1String("header"))
            continue;
        tb->setFont(base);
    }
}

QFormLayout* form(QWidget* host) {
    auto* f = new QFormLayout(host);
    f->setContentsMargins(kGroupMargin, 6, kGroupMargin, kGroupMargin);
    f->setSpacing(kGroupSpacing);
    f->setFieldGrowthPolicy(QFormLayout::FieldsStayAtSizeHint);
    f->setRowWrapPolicy(QFormLayout::DontWrapRows);
    f->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    f->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    return f;
}

QGroupBox* group(const QString& title, QFormLayout** out) {
    auto* box = new QGroupBox(title);
    if (out) *out = form(box);
    else form(box);
    return box;
}

QDialogButtonBox* buttons(QDialog* dlg, bool resetDefaults,
                          std::function<bool()> beforeAccept) {
    QDialogButtonBox::StandardButtons kinds =
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel;
    if (resetDefaults) kinds |= QDialogButtonBox::RestoreDefaults;
    auto* box = new QDialogButtonBox(kinds, dlg);
    if (resetDefaults)
        box->button(QDialogButtonBox::RestoreDefaults)->setText("Reset Defaults");
    QObject::connect(box, &QDialogButtonBox::accepted, dlg, [dlg, beforeAccept]() {
        if (beforeAccept && !beforeAccept()) return;
        dlg->accept();
    });
    QObject::connect(box, &QDialogButtonBox::rejected, dlg, &QDialog::reject);
    return box;
}

void prepareDialog(QDialog* dlg, int minW, int minH) {
    dlg->setModal(true);
    if (auto* lay = dlg->layout()) {
        lay->setContentsMargins(kDialogMargin, kDialogMargin, kDialogMargin,
                                kDialogMargin);
        lay->setSpacing(kDialogSpacing);
    }
    if (minW > 0) dlg->setMinimumWidth(minW);
    if (minH > 0) dlg->setMinimumHeight(minH);
    installWheelGuard(dlg);
}

void repolishTheme(QWidget* root) {
    if (!root) return;
    for (QLabel* lbl : root->findChildren<QLabel*>()) {
        const QString ss = lbl->styleSheet();
        if (!ss.isEmpty()) lbl->setStyleSheet(ss);
    }
    for (QFrame* f : root->findChildren<QFrame*>()) {
        const QString ss = f->styleSheet();
        if (!ss.isEmpty()) f->setStyleSheet(ss);
    }
    // Buttons carry stylesheets too (the collapsible header's hover colour)
    // and are not QFrames, so they need their own pass.
    for (QAbstractButton* btn : root->findChildren<QAbstractButton*>()) {
        const QString ss = btn->styleSheet();
        if (!ss.isEmpty()) btn->setStyleSheet(ss);
    }
}

QIcon themedIcon(const QString& path) {
    static const QByteArray ink = QByteArray(
        QApplication::palette().window().color().lightness() < 128 ? "#f1f5f9" : "#0f172a");
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return QIcon(path);
    QByteArray svg = f.readAll();
    svg.replace("ICON_INK", ink);
    QSvgRenderer renderer(svg);

    // Render at device resolution: a 32px pixmap on a 1.25x display gets
    // upscaled by Qt and looks soft. QIcon keeps the DPI for each mode.
    QIcon icon;
    const qreal dpr = QGuiApplication::primaryScreen()
                          ? QGuiApplication::primaryScreen()->devicePixelRatio() : 1.0;
    for (QIcon::Mode mode : {QIcon::Normal, QIcon::Disabled, QIcon::Active}) {
        QPixmap pm(QSize(32, 32) * dpr);
        pm.setDevicePixelRatio(dpr);
        pm.fill(Qt::transparent);
        QPainter painter(&pm);
        // Render into the target rect explicitly; QSvgRenderer then scales any
        // intrinsic SVG size (32, 64, ...) to fit without touching the source.
        renderer.render(&painter, QRectF(0, 0, 32, 32));
        painter.end();
        icon.addPixmap(pm, mode);
    }
    return icon;
}

void refreshListSelection(QListWidget* list) {
    if (!list) return;
    const int current = list->currentRow();
    for (int i = 0; i < list->count(); ++i) {
        QWidget* row = list->itemWidget(list->item(i));
        if (!row) continue;
        const bool sel = i == current;
        // setItemWidget() rows paint their own selection; palette roles are
        // the Qt-native way and follow the OS theme automatically.
        row->setAutoFillBackground(true);
        row->setBackgroundRole(sel ? QPalette::Highlight : QPalette::Window);
        if (auto* name = row->findChild<QLabel*>())
            name->setForegroundRole(sel ? QPalette::HighlightedText : QPalette::WindowText);
    }
    list->viewport()->update();
}

QWidget* listRow(const QString& label, QCheckBox** outEye,
                 QPushButton** outDel, QWidget* parent) {
    auto* row = new QWidget(parent);
    row->setAttribute(Qt::WA_StyledBackground, true);

    auto* lay = new QHBoxLayout(row);
    lay->setContentsMargins(6, 5, 6, 5);
    lay->setSpacing(8);

    auto* eye = new QCheckBox(row);
    lay->addWidget(eye, 0, Qt::AlignVCenter);

    auto* name = new QLabel(label, row);
    name->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    lay->addWidget(name, 0, Qt::AlignVCenter);

    lay->addStretch(1);

    auto* del = new QPushButton(row);
    del->setFlat(true);
    del->setIcon(del->style()->standardIcon(QStyle::SP_TrashIcon));
    lay->addWidget(del, 0, Qt::AlignVCenter);

    if (outEye) *outEye = eye;
    if (outDel) *outDel = del;
    return row;
}

MenuPanelButton::MenuPanelButton(QWidget* parent) : QToolButton(parent) {
    setPopupMode(QToolButton::MenuButtonPopup);
    setIconSize(QSize(32, 32));
    setToolButtonStyle(Qt::ToolButtonIconOnly);
    setCheckable(true);
    // Qt's stylesheet sizing ignores the menu indicator, so the arrow is painted
    // on top of the icon; reserve its width on the right. Widget stylesheets make
    // QStyleSheetStyle report PM_MenuButtonIndicator as 0, so ask the app style.
    setStyleSheet(QString("QToolButton { padding-right: %1px; }")
                      .arg(QApplication::style()->pixelMetric(QStyle::PM_MenuButtonIndicator)));
}

} // namespace uikit


