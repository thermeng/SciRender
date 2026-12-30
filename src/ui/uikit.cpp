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
#include <QGridLayout>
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
#include <QFormLayout>
#include <QLayoutItem>
#include <QPainter>
#include <QStyle>
#include <QSvgRenderer>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <memory>

namespace uikit {

// All UI text uses the application's default font: no size scaling, weight
// overrides, tracking or alternative families, so glyph spacing stays
// consistent across every page and dialog.
namespace {

QFont scaledFont(qreal, QFont::Weight, qreal) {
    return QApplication::font();
}

QFont makeMono(qreal) {
    return QApplication::font();
}

void applyHeaderFont(QWidget* w) {
    if (!w) return;
    w->setFont(scaledFont(1.0, QFont::DemiBold, 0.0));
}

// Section caption drawn as a continuous rule with the title in a gap:
// ─────Title─────. Uses the default UI font; the rule is the Mid palette role
// so it follows light/dark. A QLabel subclass so call sites keep using
// QLabel* and setText() works.
class HeaderRule final : public QLabel {
public:
    explicit HeaderRule(const QString& text, QWidget* parent = nullptr)
        : QLabel(text, parent) {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        QFont f = font();
        f.setBold(true);
        setFont(f);
    }
    QSize sizeHint() const override {
        const QFontMetrics fm(font());
        return QSize(fm.horizontalAdvance(text()) + 40, fm.height() + 6);
    }
    // Header text may clip/shrink in a narrow panel; it must never dictate the
    // page's minimum width.
    QSize minimumSizeHint() const override { return QSize(0, sizeHint().height()); }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        const QFontMetrics fm(font());
        const QString t = text();
        const int tw = fm.horizontalAdvance(t);
        const int gap = 6;
        // First letter starts at 10% of the row width; the rule fills the rest
        // of the row (10:90 split).
        const int left = std::clamp(int(width() * 0.1), 0, std::max(0, width() - tw));
        const int right = std::min(width(), left + tw);
        // Fill a 1px rect rather than stroking a 1px pen: pen rendering snaps
        // to subpixels and makes some rules lighter/darker than others.
        const int y = height() / 2;
        // Blend the text colour instead of using QPalette::Mid: Mid can match
        // the window background in a dark palette, hiding the rule.
        QColor lineCol = palette().color(QPalette::WindowText);
        lineCol.setAlpha(110);
        if (left - gap > 0) p.fillRect(0, y, left - gap, 1, lineCol);
        if (right + gap < width()) p.fillRect(right + gap, y, width() - (right + gap), 1, lineCol);
        p.setPen(palette().color(QPalette::WindowText));
        p.drawText(QRect(left, 0, std::max(tw, width() - left), height()),
                   Qt::AlignLeft | Qt::AlignVCenter, t);
    }
};

// Swap a plain *Header QLabel from a .ui file for a HeaderRule in its layout.
bool swapHeaderLabel(QLabel* lbl, QWidget* parent) {
    if (!parent || !parent->layout() || lbl->property("uikitHeaderRule").toBool()) return false;
    auto* rule = new HeaderRule(lbl->text(), parent);
    rule->setObjectName(lbl->objectName());
    rule->setProperty("uikitFontRole", QStringLiteral("header"));
    rule->setProperty("uikitHeaderRule", true);
    // Preserve state that the original .ui label already had (e.g. a section
    // header hidden by page logic before typography ran).
    rule->setVisible(!lbl->isHidden());
    rule->setEnabled(lbl->isEnabled());
    bool placed = false;
    const std::function<bool(QLayout*)> rec = [&](QLayout* l) -> bool {
        for (int i = 0; i < l->count(); ++i) {
            QLayoutItem* it = l->itemAt(i);
            if (it->widget() == lbl) {
                if (auto* f = qobject_cast<QFormLayout*>(l)) {
                    int row = -1;
                    QFormLayout::ItemRole role = QFormLayout::FieldRole;
                    f->getWidgetPosition(lbl, &row, &role);
                    f->removeWidget(lbl);
                    if (row >= 0) f->setWidget(row, role, rule);
                } else {
                    l->replaceWidget(lbl, rule);
                }
                placed = true;
                return true;
            }
            if (it->layout() && rec(it->layout())) return true;
        }
        return false;
    };
    rec(parent->layout());
    if (!placed) { delete rule; return false; }
    lbl->hide();
    lbl->deleteLater();
    return true;
}

} // namespace

namespace {

QFont baseFont() { return scaledFont(1.0, QFont::Normal, 0.0); }
QFont labelFont() { return scaledFont(1.0, QFont::Normal, 0.0); }
QFont headerFont() { return scaledFont(1.0, QFont::DemiBold, 0.0); }
QFont noteFont() { return scaledFont(1.0, QFont::Normal, 0.0); }
QFont monoFont() { return makeMono(1.0); }

} // namespace

QFont mono(qreal factor) {
    return makeMono(factor);
}

QLabel* header(const QString& text, QWidget* parent) {
    auto* label = new HeaderRule(text, parent);
    label->setProperty("uikitFontRole", QStringLiteral("header"));
    label->setProperty("uikitHeaderRule", true);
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

QWidget* boundsGrid(QWidget* parent, QWidget* minX, QWidget* maxX,
                    QWidget* minY, QWidget* maxY,
                    QWidget* minZ, QWidget* maxZ) {
    auto* host = new QWidget(parent);
    auto* grid = new QGridLayout(host);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setSpacing(4);
    for (QWidget* w : {minX, maxX, minY, maxY, minZ, maxZ}) {
        if (!w) continue;
        w->setMinimumWidth(0);
        w->setMaximumWidth(QWIDGETSIZE_MAX);
        // Ignored horizontal policy: spin boxes otherwise keep the width of
        // their six-decimal value text and push the grid past the panel edge.
        w->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    }
    auto* minLbl = new QLabel(QObject::tr("Min"), host);
    minLbl->setAlignment(Qt::AlignHCenter);
    auto* maxLbl = new QLabel(QObject::tr("Max"), host);
    maxLbl->setAlignment(Qt::AlignHCenter);
    grid->addWidget(minLbl, 0, 1);
    grid->addWidget(maxLbl, 0, 2);
    grid->addWidget(new QLabel(QStringLiteral("X"), host), 1, 0);
    grid->addWidget(minX, 1, 1);
    grid->addWidget(maxX, 1, 2);
    grid->addWidget(new QLabel(QStringLiteral("Y"), host), 2, 0);
    grid->addWidget(minY, 2, 1);
    grid->addWidget(maxY, 2, 2);
    if (minZ && maxZ) {
        grid->addWidget(new QLabel(QStringLiteral("Z"), host), 3, 0);
        grid->addWidget(minZ, 3, 1);
        grid->addWidget(maxZ, 3, 2);
    }
    grid->setColumnStretch(1, 1);
    grid->setColumnStretch(2, 1);
    return host;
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

    // Convert plain *Header QLabels from .ui files into rule-drawn headers
    // before restyling, so every section caption shares the same look.
    for (QLabel* lbl : root->findChildren<QLabel*>()) {
        const QString role = lbl->property("uikitFontRole").toString();
        const bool isHeader = role == QLatin1String("header")
                              || lbl->objectName().endsWith(QLatin1String("Header"));
        if (isHeader) swapHeaderLabel(lbl, lbl->parentWidget());
    }

    for (QLabel* lbl : root->findChildren<QLabel*>()) {
        const QString role = lbl->property("uikitFontRole").toString();
        const bool isHeader = role == QLatin1String("header")
                              || lbl->objectName().endsWith(QLatin1String("Header"));
        QFont f = base;
        if (isHeader) f.setBold(true);
        lbl->setFont(f);
        if (lbl->styleSheet().isEmpty() &&
            !lbl->property("uikitHeaderRule").toBool()) {
            lbl->setStyleSheet(isHeader ? "background: transparent; padding-top: 8px;"
                                        : "background: transparent;");
        }
    }

    for (QLineEdit* le : root->findChildren<QLineEdit*>()) le->setFont(base);
    for (QSpinBox* sb : root->findChildren<QSpinBox*>()) sb->setFont(base);
    for (QDoubleSpinBox* sb : root->findChildren<QDoubleSpinBox*>()) sb->setFont(base);
    for (QComboBox* cb : root->findChildren<QComboBox*>()) cb->setFont(base);
    for (QCheckBox* cb : root->findChildren<QCheckBox*>()) cb->setFont(base);
    for (QRadioButton* rb : root->findChildren<QRadioButton*>()) rb->setFont(base);
    for (QPushButton* btn : root->findChildren<QPushButton*>()) btn->setFont(base);
    for (QSlider* sl : root->findChildren<QSlider*>()) sl->setFont(base);
    for (QGroupBox* gb : root->findChildren<QGroupBox*>()) gb->setFont(base);
    for (QToolButton* tb : root->findChildren<QToolButton*>())
        tb->setFont(base);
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
    // Custom-painted headers read colours in paintEvent; repaint them.
    for (QLabel* lbl : root->findChildren<QLabel*>())
        if (lbl->property("uikitHeaderRule").toBool()) lbl->update();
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


