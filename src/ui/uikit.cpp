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
#include <QListWidget>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QStyle>
#include <QSvgRenderer>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <memory>

namespace uikit {

void makeCollapsibleSections(QVBoxLayout* layout, const QStringList& headerNames) {
    if (!layout) return;

    struct SectionRange {
        int headerIndex = -1;
        int endIndex = -1; // exclusive
    };
    QList<SectionRange> ranges;
    for (int i = 0; i < layout->count(); ++i) {
        auto* label = qobject_cast<QLabel*>(layout->itemAt(i)->widget());
        if (!label || !headerNames.contains(label->objectName())) continue;
        if (!ranges.isEmpty()) ranges.last().endIndex = i;
        ranges.append({i, layout->count()});
    }

    // Process back-to-front so earlier indices stay valid while moving items.
    for (int s = ranges.size() - 1; s >= 0; --s) {
        const int headerIndex = ranges[s].headerIndex;
        const int endIndex = ranges[s].endIndex;
        auto* label = qobject_cast<QLabel*>(layout->itemAt(headerIndex)->widget());
        if (!label) continue;

        // Header owns its items: bordered group frame, header button on top,
        // body widget (indented) holding every following layout item.
        auto* frame = new QFrame(label->parentWidget());
        frame->setObjectName(QStringLiteral("collapsibleGroup"));
        // ID-scoped: plain "QFrame" would also match QLabel/QToolButton
        // descendants (QLabel derives from QFrame) and box every label.
        frame->setStyleSheet(
            "#collapsibleGroup { border: 1px solid palette(mid); border-radius: 4px; background: transparent; }");
        auto* frameLayout = new QVBoxLayout(frame);
        frameLayout->setContentsMargins(6, 4, 6, 6);
        frameLayout->setSpacing(4);

        auto* button = new QToolButton(frame);
        button->setObjectName(label->objectName());
        button->setText(label->text().trimmed());
        button->setCheckable(true);
        button->setChecked(true);
        button->setArrowType(Qt::DownArrow);
        button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        button->setStyleSheet(
            "QToolButton { background: transparent; border: none; text-align: left; padding: 1px 0; }"
            "QToolButton:hover { color: palette(highlight); }");
        QFont f = button->font();
        f.setPixelSize(11);
        f.setWeight(QFont::Medium);
        f.setLetterSpacing(QFont::AbsoluteSpacing, 0.3);
        button->setFont(f);
        frameLayout->addWidget(button);

        auto* body = new QWidget(frame);
        auto* bodyLayout = new QVBoxLayout(body);
        bodyLayout->setContentsMargins(8, 0, 0, 0); // indent owned items
        bodyLayout->setSpacing(4);
        frameLayout->addWidget(body);

        // Move following items into the body, last-to-first at index 0.
        // insertWidget/insertLayout reparent into the body (insertItem does
        // not), which is what makes body visibility own the rows.
        for (int idx = endIndex - 1; idx > headerIndex; --idx) {
            QLayoutItem* item = layout->takeAt(idx);
            if (!item) continue;
            if (QWidget* w = item->widget())
                bodyLayout->insertWidget(0, w);
            else if (QLayout* l = item->layout()) {
                // Rebuild the row as a fresh widget in the body and move
                // its widgets over, recursively flattening nested layouts:
                // insertLayout on a taken layout warns (already has a
                // parent) and silently drops its widgets.
                auto* sub = new QWidget(body);
                auto* subLay = new QHBoxLayout(sub);
                subLay->setContentsMargins(0, 0, 0, 0);
                subLay->setSpacing(l->spacing());
                std::function<void(QLayout*, QHBoxLayout*)> flatten =
                    [&flatten](QLayout* src, QHBoxLayout* dst) {
                        while (src->count() > 0) {
                            QLayoutItem* subItem = src->takeAt(0);
                            if (!subItem) break;
                            if (QWidget* sw = subItem->widget()) {
                                dst->addWidget(sw);
                            } else if (QLayout* sl = subItem->layout()) {
                                auto* nest = new QWidget(dst->parentWidget());
                                auto* nestLay = new QHBoxLayout(nest);
                                nestLay->setContentsMargins(0, 0, 0, 0);
                                nestLay->setSpacing(sl->spacing());
                                flatten(sl, nestLay);
                                delete sl;
                                dst->addWidget(nest);
                            } else {
                                dst->addSpacerItem(static_cast<QSpacerItem*>(subItem));
                            }
                            // Taken QLayoutItems are intentionally leaked:
                            // deleting them after their layout was deleted
                            // dereferences freed layout state.
                        }
                    };
                flatten(l, subLay);
                delete l;
                bodyLayout->insertWidget(0, sub);
            }
            else
                bodyLayout->insertItem(0, item);
            // Taken item intentionally leaked (see flatten note above).
        }

        layout->replaceWidget(label, frame);
        delete label;

        QObject::connect(button, &QToolButton::toggled, button,
                         [body, button](bool on) {
                             body->setVisible(on);
                             button->setArrowType(on ? Qt::DownArrow : Qt::RightArrow);
                         });
    }
}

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


