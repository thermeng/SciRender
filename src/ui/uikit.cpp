#include "ui/uikit.h"

#include "ui/widgets/wheel_guard.h"

#include <QApplication>
#include <QCheckBox>
#include <QGuiApplication>
#include <QScreen>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QIcon>
#include <QLabel>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QStyle>
#include <QSvgRenderer>
#include <QHBoxLayout>

namespace uikit {

QFont mono(int pixelSize) {
    QFont f("JetBrains Mono");
    f.setStyleHint(QFont::Monospace);
    f.setPixelSize(pixelSize);
    return f;
}

QLabel* header(const QString& text, QWidget* parent) {
    auto* label = new QLabel(text, parent);
    QFont f = label->font();
    f.setPixelSize(11);
    f.setWeight(QFont::Medium);
    f.setLetterSpacing(QFont::AbsoluteSpacing, 0.3);
    label->setFont(f);
    return label;
}
/*
QLabel* note(const QString& text, QWidget* parent) {
    auto* label = new QLabel(text, parent);
    label->setWordWrap(true);
    label->setStyleSheet("color: palette(mid);");
    QFont f = label->font();
    f.setPixelSize(10);
    label->setFont(f);
    return label;
}
*/
QLabel* note(const QString& text, QWidget* parent) {
    auto* label = new QLabel(text, parent);
    label->setWordWrap(true);
    // Use placeholder-text for accessible secondary text contrast in dark/light themes
    label->setStyleSheet("color: palette(placeholder-text);");
    QFont f = label->font();
    f.setPixelSize(10);
    label->setFont(f);
    return label;
}

QFrame* hline(QWidget* parent) {
    auto* line = new QFrame(parent);
    line->setFrameShape(QFrame::NoFrame);
    line->setFixedHeight(1);
    line->setStyleSheet("background-color: palette(mid); border: none;");
    return line;
}

QFrame* vline(QWidget* parent) {
    auto* line = new QFrame(parent);
    line->setFrameShape(QFrame::NoFrame);
    line->setFixedWidth(1);
    line->setStyleSheet("background-color: palette(mid); border: none;");
    return line;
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


