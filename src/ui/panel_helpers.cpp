#include "panel_helpers.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAbstractSlider>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QSpinBox>
#include <algorithm>

#include "render/settings/render_settings.h"
#include "ui/widgets/range_editor.h"

namespace sb {

SliderRow createLightSlider(const QString& label, double value, double from, double to,
                            double step, int decimals, std::function<void(double)> cb,
                            const QString& labelObjName) {
    SliderRow row;
    auto* widget = new QWidget;
    auto* layout = new QHBoxLayout(widget);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    auto* lbl = new QLabel(label);
    if (!labelObjName.isEmpty()) lbl->setObjectName(labelObjName);
    lbl->setFixedWidth(kLabelWidth);
    lbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    lbl->setWordWrap(false);
    layout->addWidget(lbl);

    row.slider = new QSlider(Qt::Horizontal);
    row.slider->setMinimum(static_cast<int>(from * 1000));
    row.slider->setMaximum(static_cast<int>(to * 1000));
    row.slider->setSingleStep(static_cast<int>(step * 1000));
    row.slider->setValue(static_cast<int>(value * 1000));
    layout->addWidget(row.slider, 1, Qt::AlignVCenter);

    row.valueLabel = new QLabel(QString::number(value, 'f', decimals));
    row.valueLabel->setFixedWidth(36);
    row.valueLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    layout->addWidget(row.valueLabel, 0, Qt::AlignVCenter);

    row.callback = cb;
    auto updateLabel = [row, decimals](int raw) {
        double v = raw / 1000.0;
        row.valueLabel->setText(QString::number(v, 'f', decimals));
    };
    QObject::connect(row.slider, &QSlider::valueChanged, updateLabel);
    if (cb) {
        QObject::connect(row.slider, &QSlider::valueChanged, [cb](int raw) { cb(raw / 1000.0); });
    }
    return row;
}

void fixLayoutOverflow(QWidget* root) {
    if (!root) return;
    // Numeric value fields stay compact: authored maximums are respected,
    // unbounded numeric fields are capped at the shared spin width so they
    // do not stretch across the panel. Path/text fields keep authored
    // policy/maximum (they grow via the form growth policy).
    for (QLineEdit* le : root->findChildren<QLineEdit*>()) {
        le->setMinimumWidth(0);
        if (le->validator() && le->maximumWidth() == QWIDGETSIZE_MAX)
            le->setMaximumWidth(uikit::kSpinWidth);
    }
    for (QSpinBox* sbx : root->findChildren<QSpinBox*>()) {
        sbx->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        sbx->setMinimumWidth(0);
        if (sbx->maximumWidth() == QWIDGETSIZE_MAX)
            sbx->setMaximumWidth(uikit::kSpinWidth);
    }
    for (QDoubleSpinBox* dsb : root->findChildren<QDoubleSpinBox*>()) {
        dsb->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        dsb->setMinimumWidth(0);
        if (dsb->maximumWidth() == QWIDGETSIZE_MAX)
            dsb->setMaximumWidth(uikit::kSpinWidth);
    }
    // Combos were missed: their content-sized minimum (longest item text)
    // forced whole rows past the panel edge instead of shrinking.
    for (QComboBox* cb : root->findChildren<QComboBox*>()) {
        cb->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        cb->setMaximumWidth(QWIDGETSIZE_MAX);
        cb->setMinimumWidth(0);
        // Cap hint growth from the longest item so combo rows size (and
        // wrap) consistently regardless of item text length; the popup
        // still shows full item text.
        cb->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        cb->setMinimumContentsLength(10);
    }

    // Responsive labels: labels created by shared rows (marked
    // scirenderResponsive) and labels inside QFormLayouts wrap and take the
    // width the form gives them instead of forcing a fixed column.
    auto makeLabelResponsive = [](QLabel* lbl) {
        if (!lbl || lbl->property("scirenderFullWidth").toBool()) return;
        lbl->setWordWrap(true);
        lbl->setMinimumWidth(0);
        lbl->setMaximumWidth(QWIDGETSIZE_MAX);
    };
    for (QLabel* lbl : root->findChildren<QLabel*>()) {
        if (lbl->property("scirenderResponsive").toBool()) makeLabelResponsive(lbl);
    }
    for (QFormLayout* form : root->findChildren<QFormLayout*>()) {
        for (int row = 0; row < form->rowCount(); ++row) {
            QLayoutItem* item = form->itemAt(row, QFormLayout::LabelRole);
            if (QLabel* lbl = item ? qobject_cast<QLabel*>(item->widget()) : nullptr)
                makeLabelResponsive(lbl);
        }
    }

    // Custom-painted panels (e.g. TransferFunctionWidget) hard-code a wide
    // minimum so their drawing area stays usable. Inside a ~220px panel that
    // floor overflows, and because every page disables the horizontal
    // scrollbar the widget clips instead of shrinking. Relax those minimums to
    // something a narrow panel can still honour.
    //
    // Deliberately conservative: only leaf widgets whose intrinsic width is not
    // load-bearing are touched. Views, tabs, sliders, scroll areas and any
    // layout-owning container are skipped — squeezing a table or tab strip
    // would be a worse bug than the one being fixed.
    constexpr int kMinCustomWidth = 120;
    const auto children = root->findChildren<QWidget*>();
    for (QWidget* w : children) {
        if (w->property("scirenderFullWidth").toBool()) continue;
        if (qobject_cast<QAbstractItemView*>(w) || qobject_cast<QTabWidget*>(w) ||
            qobject_cast<QAbstractSlider*>(w) || qobject_cast<QGroupBox*>(w) ||
            qobject_cast<QFrame*>(w) || qobject_cast<QLineEdit*>(w) ||
            qobject_cast<QSpinBox*>(w) || qobject_cast<QDoubleSpinBox*>(w) ||
            qobject_cast<QComboBox*>(w) || qobject_cast<QAbstractButton*>(w) ||
            qobject_cast<QLabel*>(w) || qobject_cast<QScrollArea*>(w) ||
            w->layout())
            continue;
        // Skip anything that parents other widgets: that is a container whose
        // width is driven by its contents, not a custom-painted leaf.
        if (w->children().size() > 0) continue;
        w->setMaximumWidth(QWIDGETSIZE_MAX);
        if (w->minimumWidth() > kMinCustomWidth)
            w->setMinimumWidth(kMinCustomWidth);
    }
}

void applyPanelStyling(QWidget* root) {
    if (!root) return;

    // Establish a clear size distinction
    const int kHeaderFontSize = 11; // 11px Uppercase + Bold works well for headers
    const int kParamFontSize = 10;  // Slightly smaller muted text for parameters

    // Collect all child labels once
    const auto allLabels = root->findChildren<QLabel*>();

    // ── Phase 1: Style Parameter Labels ──────────────────────────────────────
    for (QLabel* lbl : allLabels) {
        const QString name = lbl->objectName();
        if (name.endsWith("Label") && !name.endsWith("Header")) {
            QFont f = lbl->font();
            f.setPixelSize(kParamFontSize);
            f.setBold(false);
            lbl->setFont(f);
            lbl->setStyleSheet("background: transparent;");
        }
    }

    // ── Phase 2: Identify Section Headers ────────────────────────────────────
    struct HeaderEntry {
        QVBoxLayout* layout = nullptr; // Strictly QVBoxLayout to prevent row divider bugs
        int index = -1;
        QLabel* label = nullptr;
    };
    QList<HeaderEntry> headers;

    for (QLabel* lbl : allLabels) {
        if (!lbl->objectName().endsWith("Header")) continue;

        // Find the actual layout containing this widget item (handles nested layouts)
        QLayoutItem* item = nullptr;
        QLayout* containingLayout = nullptr;

        // Search parent hierarchy if needed, or query parent widget's layout
        if (QWidget* parent = lbl->parentWidget()) {
            if (QLayout* lay = parent->layout()) {
                // Check if directly in parent layout or in one of its sub-layouts
                for (QObject* child : parent->children()) {
                    if (auto* box = qobject_cast<QVBoxLayout*>(child)) {
                        int idx = box->indexOf(lbl);
                        if (idx != -1) {
                            containingLayout = box;
                            break;
                        }
                    }
                }
                // Fallback to direct parent layout check
                if (!containingLayout) {
                    containingLayout = lay;
                }
            }
        }

        // Strictly check for Vertical Layouts so horizontal headers don't get dividers inserted
        auto* vBox = qobject_cast<QVBoxLayout*>(containingLayout);
        if (!vBox) continue;

        int idx = vBox->indexOf(lbl);
        if (idx != -1) {
            headers.append({vBox, idx, lbl});
        }
    }

    // ── Phase 3: Insert Dividers (Bottom-to-Top) ─────────────────────────────
    QMap<QVBoxLayout*, QList<int>> indicesByLayout;
    for (const auto& e : headers) {
        // Prevent duplicate dividers if a divider line already precedes this header
        bool hasDivider = false;
        if (e.index > 0) {
            if (QLayoutItem* prevItem = e.layout->itemAt(e.index - 1)) {
                if (QWidget* w = prevItem->widget()) {
                    if (w->property("isHeaderDivider").toBool()) {
                        hasDivider = true;
                    }
                }
            }
        }

        if (e.index > 0 && !hasDivider) {
            indicesByLayout[e.layout].append(e.index);
        }
    }

    // Insert separators descending by index
    for (auto it = indicesByLayout.begin(); it != indicesByLayout.end(); ++it) {
        QList<int> indices = it.value();
        std::sort(indices.begin(), indices.end(), std::greater<int>());

        for (int idx : indices) {
            auto* line = uikit::hline();
            line->setProperty("isHeaderDivider", true); // Flag to prevent duplicate insertion on re-runs
            line->setStyleSheet("background-color: palette(mid); margin-top: 8px; margin-bottom: 4px;");
            it.key()->insertWidget(idx, line);
        }
    }

    // ── Phase 4: Apply Subtle Header Typography ───────────────────────────────
    for (const auto& e : headers) {
        QFont f = e.label->font();
        f.setWeight(QFont::Medium);  // or f.setBold(true) with 10px
        f.setPixelSize(11);
        f.setLetterSpacing(QFont::AbsoluteSpacing, 0.3);
        e.label->setFont(f);
        e.label->setStyleSheet("background: transparent; padding-top: 6px;");
    }
}

QPushButton* createSwatchButton(const QString& text, const QColor& color,
                                std::function<void()> onClicked) {
    auto* btn = new QPushButton(text);
    btn->setFixedHeight(kControlHeight);
    btn->setMinimumWidth(0);
    QPixmap pix(14, 14);
    pix.fill(color);
    btn->setIcon(pix);
    btn->setIconSize(QSize(14, 14));
    if (onClicked)
        QObject::connect(btn, &QPushButton::clicked, onClicked);
    return btn;
}

void configureResponsiveForm(QFormLayout* lay) {
    if (!lay) return;
    lay->setRowWrapPolicy(QFormLayout::WrapLongRows);
    lay->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    lay->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    lay->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
}

void addCtlRow(QFormLayout* lay, const QString& labelObjName,
               const QString& text, QWidget* ctl) {
    if (!lay || !ctl) return;
    configureResponsiveForm(lay);

    QSizePolicy sp = ctl->sizePolicy();
    sp.setHorizontalPolicy(QSizePolicy::Expanding);
    ctl->setSizePolicy(sp);
    ctl->setMinimumWidth(0);
    ctl->setMaximumWidth(QWIDGETSIZE_MAX);

    auto* lbl = new QLabel(text);
    lbl->setObjectName(labelObjName);
    lbl->setProperty("scirenderResponsive", true);
    lbl->setWordWrap(true);
    lbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    lay->addRow(lbl, ctl);
}

void addCtlRow(QVBoxLayout* lay, const QString& labelObjName,
               const QString& text, QWidget* ctl, int ctlStretch) {
    Q_UNUSED(ctlStretch) // sizing is owned by the form growth policy now
    if (!lay || !ctl) return;
    // Reuse the trailing shared section form when the previous item is one
    // (consecutive rows), so label columns align within a section. Any
    // intervening header/checkbox/stretch starts a new form.
    QFormLayout* form = nullptr;
    if (lay->count() > 0) {
        QLayoutItem* last = lay->itemAt(lay->count() - 1);
        if (QWidget* w = last ? last->widget() : nullptr)
            form = qobject_cast<QFormLayout*>(w->layout());
        if (form && !form->objectName().startsWith(QStringLiteral("sbSectionForm")))
            form = nullptr;
    }
    if (!form) {
        auto* row = new QWidget;
        form = new QFormLayout(row);
        form->setObjectName(QStringLiteral("sbSectionForm"));
        form->setContentsMargins(0, 0, 0, 0);
        form->setSpacing(6);
        lay->addWidget(row);
    }
    addCtlRow(form, labelObjName, text, ctl);
}

void addSliderRow(RenderSettings* settings, QVBoxLayout* lay, const QString& labelObjName,
                  const QString& text, double value, double from,
                  double to, int decimals,
                  void (RenderSettings::*setter)(double)) {
    auto row = createLightSlider(text, value, from, to, 0.001, decimals,
                                 [settings, setter](double v) { (settings->*setter)(v); },
                                 labelObjName);
    lay->addWidget(row.slider->parentWidget());
}

QWidget* setFullWidth(QWidget* w) {
    if (w) w->setProperty("scirenderFullWidth", true);
    return w;
}

void addFullWidthRow(QFormLayout* lay, QWidget* w) {
    if (!lay || !w) return;
    configureResponsiveForm(lay);
    setFullWidth(w);
    lay->addRow(w);
}

QCheckBox* checkRow(QFormLayout* lay, const QString& objectName, const QString& text,
                    bool checked) {
    if (!lay) return nullptr;
    configureResponsiveForm(lay);
    auto* cb = new QCheckBox(text);
    cb->setObjectName(objectName);
    cb->setChecked(checked);
    QSizePolicy sp = cb->sizePolicy();
    sp.setHorizontalPolicy(QSizePolicy::Expanding);
    cb->setSizePolicy(sp);
    cb->setMinimumWidth(0);
    cb->setMaximumWidth(QWIDGETSIZE_MAX);
    lay->addRow(cb);
    return cb;
}

QComboBox* comboRow(QFormLayout* lay, const QString& labelObjName, const QString& text,
                    const QStringList& items) {
    auto* cb = new QComboBox;
    cb->addItems(items);
    addCtlRow(lay, labelObjName, text, cb);
    return cb;
}

QSpinBox* spinRow(QFormLayout* lay, const QString& labelObjName, const QString& text) {
    auto* sbx = new QSpinBox;
    addCtlRow(lay, labelObjName, text, sbx);
    return sbx;
}

QDoubleSpinBox* doubleSpinRow(QFormLayout* lay, const QString& labelObjName,
                              const QString& text) {
    auto* dsb = new QDoubleSpinBox;
    addCtlRow(lay, labelObjName, text, dsb);
    return dsb;
}

SliderRow sliderRow(QFormLayout* lay, const QString& labelObjName, const QString& text,
                    double value, double from, double to, int decimals,
                    std::function<void(double)> onValue, double step) {
    SliderRow row;
    auto* fieldWidget = new QWidget;
    auto* hl = new QHBoxLayout(fieldWidget);
    hl->setContentsMargins(0, 0, 0, 0);
    hl->setSpacing(6);

    row.slider = new QSlider(Qt::Horizontal);
    row.slider->setMinimum(static_cast<int>(from * 1000));
    row.slider->setMaximum(static_cast<int>(to * 1000));
    row.slider->setSingleStep(qMax(1, static_cast<int>(step * 1000.0)));
    row.slider->setValue(static_cast<int>(value * 1000));
    hl->addWidget(row.slider, 1, Qt::AlignVCenter);

    row.valueLabel = new QLabel(QString::number(value, 'f', decimals));
    row.valueLabel->setMinimumWidth(0);
    row.valueLabel->setMaximumWidth(QWIDGETSIZE_MAX);
    row.valueLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    hl->addWidget(row.valueLabel, 0, Qt::AlignVCenter);

    if (onValue) {
        row.callback = onValue;
        QObject::connect(row.slider, &QSlider::valueChanged, row.slider,
                         [onValue](int raw) { onValue(raw / 1000.0); });
    }
    QObject::connect(row.slider, &QSlider::valueChanged, row.slider,
                     [row, decimals](int raw) {
                         row.valueLabel->setText(QString::number(raw / 1000.0, 'f', decimals));
                     });

    addCtlRow(lay, labelObjName, text, fieldWidget);
    return row;
}

QPushButton* buttonRow(QFormLayout* lay, const QString& labelObjName, const QString& text,
                       const QString& buttonText) {
    auto* btn = new QPushButton(buttonText);
    addCtlRow(lay, labelObjName, text, btn);
    return btn;
}

QPushButton* colorRow(QFormLayout* lay, const QString& labelObjName, const QString& text,
                      const QColor& initial, std::function<void()> onClicked) {
    auto* btn = createSwatchButton(text, initial, std::move(onClicked));
    addCtlRow(lay, labelObjName, text, btn);
    return btn;
}

RangeEditor* rangeRow(QFormLayout* lay, const QString& labelObjName, const QString& text) {
    auto* re = new RangeEditor;
    addCtlRow(lay, labelObjName, text, re);
    return re;
}

QLabel* readOnlyRow(QFormLayout* lay, const QString& labelObjName, const QString& text,
                    const QString& initialText) {
    auto* lbl = new QLabel(initialText);
    lbl->setWordWrap(true);
    addCtlRow(lay, labelObjName, text, lbl);
    return lbl;
}

InspectorBuilder::InspectorBuilder(QVBoxLayout* box) : m_box(box) {}

InspectorBuilder::InspectorBuilder(QWidget* host) {
    m_box = new QVBoxLayout(host);
    m_box->setContentsMargins(0, 0, 0, 0);
    m_box->setSpacing(4);
}

QFormLayout* InspectorBuilder::form() {
    if (m_form) return m_form;
    // Join a trailing shared section form (legacy addCtlRow rows) so mixed
    // legacy/builder sections still share one label column.
    if (m_box && m_box->count() > 0) {
        QLayoutItem* last = m_box->itemAt(m_box->count() - 1);
        if (QWidget* w = last ? last->widget() : nullptr) {
            if (auto* existing = qobject_cast<QFormLayout*>(w->layout())) {
                if (existing->objectName().startsWith(QStringLiteral("sbSectionForm"))) {
                    m_form = existing;
                    return m_form;
                }
            }
        }
    }
    auto* host = new QWidget;
    m_form = new QFormLayout(host);
    m_form->setObjectName(QStringLiteral("sbSectionForm"));
    m_form->setContentsMargins(0, 0, 0, 0);
    m_form->setSpacing(6);
    if (m_box) m_box->addWidget(host);
    return m_form;
}

void InspectorBuilder::addFullWidth(QWidget* w) {
    if (w) addFullWidthRow(form(), w);
}

void InspectorBuilder::addWidget(QWidget* w) {
    m_form = nullptr;
    if (m_box && w) m_box->addWidget(w);
}

void InspectorBuilder::addHeader(const QString& objectName, const QString& text) {
    m_form = nullptr;
    auto* lbl = new QLabel(text);
    lbl->setObjectName(objectName);
    lbl->setWordWrap(true);
    if (m_box) m_box->addWidget(lbl);
}

void InspectorBuilder::addStretch() {
    m_form = nullptr;
    if (m_box) m_box->addStretch();
}

void InspectorBuilder::addButtonRow(std::initializer_list<QPushButton*> buttons) {
    m_form = nullptr;
    if (!m_box || buttons.size() == 0) return;
    auto* row = new QWidget;
    auto* lay = new QHBoxLayout(row);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(6);
    for (QPushButton* b : buttons) lay->addWidget(b, 1);
    m_box->addWidget(row);
}

QCheckBox* InspectorBuilder::checkRow(const QString& objectName, const QString& text, bool checked) {
    return sb::checkRow(form(), objectName, text, checked);
}
QComboBox* InspectorBuilder::comboRow(const QString& labelObjName, const QString& text,
                                      const QStringList& items) {
    return sb::comboRow(form(), labelObjName, text, items);
}
QSpinBox* InspectorBuilder::spinRow(const QString& labelObjName, const QString& text) {
    return sb::spinRow(form(), labelObjName, text);
}
QDoubleSpinBox* InspectorBuilder::doubleSpinRow(const QString& labelObjName, const QString& text) {
    return sb::doubleSpinRow(form(), labelObjName, text);
}
SliderRow InspectorBuilder::sliderRow(const QString& labelObjName, const QString& text,
                                      double value, double from, double to, int decimals,
                                      std::function<void(double)> onValue, double step) {
    return sb::sliderRow(form(), labelObjName, text, value, from, to, decimals,
                         std::move(onValue), step);
}
QLineEdit* InspectorBuilder::lineEditRow(const QString& labelObjName, const QString& text,
                                         const QString& tip) {
    auto* edit = new QLineEdit;
    if (!tip.isEmpty()) edit->setToolTip(tip);
    addCtlRow(form(), labelObjName, text, edit);
    return edit;
}

} // namespace sb
