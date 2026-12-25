#pragma once

// Shared helpers for sidebar panel pages. These used to live as static
// functions at the top of main_window.cpp; every session page uses them.

#include <algorithm>
#include <cmath>
#include <functional>
#include <QColor>
#include <QStringList>
#include <QColorDialog>
#include <QPushButton>

#include "ui/uikit.h"

class QLabel;
class QLineEdit;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QSpinBox;
class QVBoxLayout;
class QWidget;
class QSlider;
class QPushButton;
class QColorDialog;
class RangeEditor;
class RenderSettings;

namespace sb {

// Layout constants shared by every sidebar page.
inline constexpr int kSidebarWidth = 300;
inline constexpr int kInspectorMinWidth = 240; // expanded inspector content minimum
inline constexpr int kNavWidthApprox = 140;
inline constexpr int kLabelWidth = uikit::kLabelWidth;
inline constexpr int kControlHeight = 24;

// Filter sliders (Scalar + Volume pages) use a fixed 0..1000 tick range
// normalized over the field's data range. Absolute value*1000 ticks overflow
// int once |value| exceeds ~2.1e6 (e.g. pressure in Pa); normalization is
// magnitude-independent. The line edits still carry the exact absolute value.
inline int filterTickForValue(double v, double lo, double hi) {
    const double span = hi - lo;
    if (!(span > 0.0)) return 0;
    return static_cast<int>(std::lround(std::clamp((v - lo) / span * 1000.0, 0.0, 1000.0)));
}
inline double filterValueForTick(int tick, double lo, double hi) {
    return lo + (hi - lo) * (std::clamp(tick, 0, 1000) / 1000.0);
}

// Labeled slider row (LightSlider equivalent): fixed-width label on the left,
// H slider in the middle, right-aligned numeric value label on the right.
struct SliderRow {
    QSlider* slider = nullptr;
    QLabel* valueLabel = nullptr;
    std::function<void(double)> callback;
};
SliderRow createLightSlider(const QString& label, double value, double from, double to,
                            double step, int decimals, std::function<void(double)> cb,
                            const QString& labelObjName = {});

// Fix layout overflow by making labels and value widgets flexible. .ui files
// have fixed 72px labels + 36-52px value widgets that overflow when the
// sidebar width < 220px.
void fixLayoutOverflow(QWidget* root);

// Apply section divider layout. Typography is role-based and applied by
// uikit::applyTypography (called by SidebarPage::setContent).
void applyPanelStyling(QWidget* root);

// Swatch button (color swatch + label).
QPushButton* createSwatchButton(const QString& text, const QColor& color,
                                std::function<void()> onClicked);

// Responsive inspector form policy: long rows wrap (label above field when
// narrow), non-fixed fields grow. Idempotent; safe to call per row.
void configureResponsiveForm(QFormLayout* lay);

// Row helpers for code-built pages.
void addCtlRow(QFormLayout* lay, const QString& labelObjName, const QString& text,
               QWidget* ctl);
// Section overload: hosts one responsive form row in a wrapper widget.
// ctlStretch is retained for source compatibility and ignored (form growth
// policy now owns field sizing).
void addCtlRow(QVBoxLayout* lay, const QString& labelObjName, const QString& text,
               QWidget* ctl, int ctlStretch = 0);
void addSliderRow(RenderSettings* settings, QVBoxLayout* lay, const QString& labelObjName,
                  const QString& text, double value, double from, double to, int decimals,
                  void (RenderSettings::*setter)(double));

// Shared inspector component kit (Task 4). Each wrapper creates its control
// and adds it as a responsive form row; callers keep ownership via Qt
// parenting and wire their own signals/settings. FullWidth content spans
// the form and is exempt from width normalization.
QWidget* setFullWidth(QWidget* w);
void addFullWidthRow(QFormLayout* lay, QWidget* w);
QCheckBox* checkRow(QFormLayout* lay, const QString& objectName, const QString& text,
                    bool checked = false);
QComboBox* comboRow(QFormLayout* lay, const QString& labelObjName, const QString& text,
                    const QStringList& items = {});
QSpinBox* spinRow(QFormLayout* lay, const QString& labelObjName, const QString& text);
QDoubleSpinBox* doubleSpinRow(QFormLayout* lay, const QString& labelObjName, const QString& text);
SliderRow sliderRow(QFormLayout* lay, const QString& labelObjName, const QString& text,
                    double value, double from, double to, int decimals,
                    std::function<void(double)> onValue = {}, double step = 0.001);
QPushButton* buttonRow(QFormLayout* lay, const QString& labelObjName, const QString& text,
                       const QString& buttonText);
QPushButton* colorRow(QFormLayout* lay, const QString& labelObjName, const QString& text,
                      const QColor& initial, std::function<void()> onClicked = {});
RangeEditor* rangeRow(QFormLayout* lay, const QString& labelObjName, const QString& text);
QLabel* readOnlyRow(QFormLayout* lay, const QString& labelObjName, const QString& text,
                    const QString& initialText = {});

// Section-aware builder: the only supported way to build code-built
// inspector sections. Consecutive rows share one QFormLayout (aligned
// label column); addWidget/addHeader/addStretch break the run. Pages
// must not create raw layouts or field widgets themselves (enforced by
// tests/render/sidebar_layout_contract.cmake).
class InspectorBuilder {
public:
    explicit InspectorBuilder(QVBoxLayout* box);
    explicit InspectorBuilder(QWidget* host); // creates the section QVBoxLayout (margins 0, spacing 4)
    void addFullWidth(QWidget* w);
    void addWidget(QWidget* w);
    void addHeader(const QString& objectName, const QString& text);
    void addStretch();
    void addButtonRow(std::initializer_list<QPushButton*> buttons);
    void newSection() { m_form = nullptr; }
    QCheckBox* checkRow(const QString& objectName, const QString& text, bool checked = false);
    QComboBox* comboRow(const QString& labelObjName, const QString& text,
                        const QStringList& items = {});
    QSpinBox* spinRow(const QString& labelObjName, const QString& text);
    QDoubleSpinBox* doubleSpinRow(const QString& labelObjName, const QString& text);
    SliderRow sliderRow(const QString& labelObjName, const QString& text,
                        double value, double from, double to, int decimals,
                        std::function<void(double)> onValue = {}, double step = 0.001);
    QLineEdit* lineEditRow(const QString& labelObjName, const QString& text,
                           const QString& tip = {});
private:
    QFormLayout* form();
    QVBoxLayout* m_box = nullptr;
    QFormLayout* m_form = nullptr;
};

namespace detail {

// Swatch button backed by a lazily-created QColorDialog. Shared by all pages;
// templated on the RenderSettings setter pointer so it can live in a header.
template <typename Setter>
QPushButton* createColorButton(QWidget* owner, RenderSettings* settings,
                               const QString& name, QColor initialColor,
                               QColorDialog** dialogPtr, Setter setterMember) {
    auto* btn = createSwatchButton(name, initialColor, nullptr);
    QPushButton::connect(btn, &QPushButton::clicked, btn,
        [owner, btn, name, initialColor, dialogPtr, settings, setterMember]() {
            if (!*dialogPtr) {
                *dialogPtr = new QColorDialog(initialColor, owner);
                (*dialogPtr)->setOption(QColorDialog::ShowAlphaChannel, false);
                QObject::connect(*dialogPtr, &QColorDialog::colorSelected, settings, setterMember);
                QObject::connect(*dialogPtr, &QColorDialog::colorSelected, btn, [btn](const QColor& c) {
                    QPixmap pix(14, 14); pix.fill(c); btn->setIcon(pix);
                });
            }
            (*dialogPtr)->open();
        });
    return btn;
}

} // namespace detail

} // namespace sb
