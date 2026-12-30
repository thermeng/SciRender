#include "vectors_page.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDoubleValidator>
#include <QFormLayout>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QVBoxLayout>

#include <algorithm>

#include "ui_vectors_page.h"
#include "ui/render_settings.h"
#include "ui/panel_helpers.h"
#include "ui/uikit.h"

namespace sidebar {

namespace {

// Numeric controls are validated line edits (not spin boxes) so a stray scroll
// wheel cannot change a value; editingFinished clamps and reformats.
void configLine(QLineEdit* le, double lo, double hi, double val, int dec) {
    auto* v = new QDoubleValidator(lo, hi, dec, le);
    v->setNotation(QDoubleValidator::ScientificNotation);
    le->setValidator(v);
    le->setText(QString::number(val, 'f', dec));
    uikit::markNumeric(le);
    le->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    QObject::connect(le, &QLineEdit::editingFinished, le, [le, lo, hi, dec]() {
        bool ok = false;
        double d = le->text().toDouble(&ok);
        if (!ok) d = lo;
        le->setText(QString::number(std::clamp(d, lo, hi), 'f', dec));
    });
}

double lineVal(const QLineEdit* le, double fallback) {
    if (!le) return fallback;
    bool ok = false;
    double d = le->text().toDouble(&ok);
    if (!ok) return fallback;
    if (const auto* v = qobject_cast<const QDoubleValidator*>(le->validator()))
        return std::clamp(d, v->bottom(), v->top());
    return d;
}

void replaceFormWidget(QLayout* lay, QWidget* oldW, QWidget* newW) {
    if (auto* form = qobject_cast<QFormLayout*>(lay)) {
        int row = -1;
        QFormLayout::ItemRole role = QFormLayout::FieldRole;
        form->getWidgetPosition(oldW, &row, &role);
        form->removeWidget(oldW);
        if (row >= 0) form->setWidget(row, role, newW);
    }
    oldW->deleteLater();
}

} // namespace

VectorsPage::VectorsPage(RenderSettings* settings, QWidget* parent)
    : SidebarPage(settings, parent) {
    auto* page = new QWidget;
    Ui::VectorsPage vectorsUi;
    vectorsUi.setupUi(page);
    sb::fixLayoutOverflow(page);

    auto* s = S();

    // Shared label column width so combos align across the separate forms.
    for (QLabel* lbl : {vectorsUi.visModeLabel, vectorsUi.vectorFieldLabel,
                        vectorsUi.placementLabel, vectorsUi.scaleLabel,
                        vectorsUi.strideLabel, vectorsUi.magnitudeLabel,
                        vectorsUi.colorLabel, vectorsUi.colorByLabel,
                        vectorsUi.licStepsLabel, vectorsUi.licStepSizeLabel,
                        vectorsUi.licFreqLabel, vectorsUi.licGrainLabel})
        lbl->setFixedWidth(100);

    // Unified visualization mode: Off / Glyph / Surface LIC (single active field)
    auto* visModeCombo = vectorsUi.visModeCombo;
    m_vectorVisModeCombo = visModeCombo;
    visModeCombo->addItems({"Off", "Glyph", "Surface LIC"});
    visModeCombo->setCurrentIndex(s->getVectorVisMode());
    visModeCombo->setEnabled(!s->getAvailableVectors().isEmpty());
    connect(visModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            s, &RenderSettings::setVectorVisMode);

    // Legacy checkbox removed from the UI; the unified Mode combo drives it.
    m_vecShowCb = nullptr;

    m_vectorCombo = vectorsUi.vectorCombo;
    m_vectorCombo->addItems(s->getAvailableVectors());
    m_vectorCombo->setCurrentText(s->getVectorField());
    connect(m_vectorCombo, &QComboBox::activated, s, [this, s](int) {
        s->setActiveVectorField(m_vectorCombo->currentText());
    });

    m_vectorPlacementCombo = vectorsUi.placementCombo;
    m_vectorPlacementCombo->addItems(s->getVectorPlacementOptions());
    m_vectorPlacementCombo->setCurrentIndex(s->getVectorPlacement());
    connect(m_vectorPlacementCombo, &QComboBox::currentIndexChanged, s, [s](int idx) {
        s->setVectorPlacement(idx);
    });

    {
        auto* slider = vectorsUi.scaleSlider;
        auto* valueLabel = vectorsUi.scaleValue;
        slider->setRange(static_cast<int>(0.01 * 1000), static_cast<int>(5.0 * 1000));
        slider->setValue(static_cast<int>(s->getVectorScale() * 1000));
        connect(slider, &QSlider::valueChanged, this, [valueLabel, s](int raw) {
            double v = raw / 1000.0;
            valueLabel->setText(QString::number(v, 'f', 2));
            s->setVectorScale(v);
        });
    }

    auto* scaleMagCb = vectorsUi.scaleMagCb;
    scaleMagCb->setChecked(s->getVectorScaleByMagnitude());
    connect(scaleMagCb, &QCheckBox::toggled, s, &RenderSettings::setVectorScaleByMagnitude);

    {
        auto* slider = vectorsUi.strideSlider;
        auto* valueLabel = vectorsUi.strideValue;
        slider->setRange(static_cast<int>(1 * 1000), static_cast<int>(20 * 1000));
        slider->setValue(static_cast<int>(s->getVectorStride() * 1000));
        connect(slider, &QSlider::valueChanged, this, [valueLabel](int raw) {
            double v = raw / 1000.0;
            valueLabel->setText(QString::number(v, 'f', 0));
        });
        connect(slider, &QSlider::sliderReleased, this, [slider, s]() {
            int v = static_cast<int>(slider->value() / 1000.0);
            if (v < 1) v = 1;
            s->setVectorStride(v);
        });
    }

    auto* licGroup = vectorsUi.licGroup;
    auto* optionsGroup = vectorsUi.optionsGroup;
    auto* fieldGroup = vectorsUi.fieldGroup;
    m_vectorFieldGroup = fieldGroup;
    m_vectorGlyphGroup = optionsGroup;
    m_vectorLicGroup = licGroup;
    // Mode-driven group enable: Glyph=1, LIC=2 — Field is shared (enabled for any non-Off mode)
    connect(visModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &VectorsPage::syncModeSections);

    {
        auto* edit = vectorsUi.licStepsSpin;
        configLine(edit, 4.0, 128.0, s->getLicSteps(), 0);
        edit->setToolTip(
            "Number of LIC steps in each direction (the kernel has 1+2*steps taps).\n"
            "A longer kernel integrates the noise over a longer path and gives\n"
            "smoother, more continuous streaks.");
        connect(edit, &QLineEdit::editingFinished, this, [s, edit]() {
            s->setLicSteps(static_cast<int>(std::round(lineVal(edit, 24.0))));
        });
    }
    {
        auto* edit = vectorsUi.licStepSizeSpin;
        configLine(edit, 0.001, 20.0, s->getLicStepSize(), 3);
        edit->setToolTip(
            "LIC step length in screen pixels.\n"
            "Adapts with view distance so streak density stays constant when you zoom.\n"
            "Raise for longer, smoother streaks; lower for finer detail.");
        connect(edit, &QLineEdit::editingFinished, this, [s, edit]() {
            s->setLicStepSize(lineVal(edit, 2.0));
        });
    }
    {
        auto* edit = vectorsUi.licFreqSpin;
        configLine(edit, 0.5, 64.0, s->getLicNoiseFreq(), 2);
        edit->setToolTip(
            "Frequency of the input noise texture.\n"
            "Higher = finer noise = finer streaks, but the kernel (2*Steps*StepSize)\n"
            "has to grow with it to keep the same look.");
        connect(edit, &QLineEdit::editingFinished, this, [s, edit]() {
            s->setLicNoiseFreq(lineVal(edit, 8.0));
        });
    }

    auto* licGrainCombo = vectorsUi.licGrainCombo;
    // The 3D noise texture is capped at 128^3 (2 MB). Offering 256/512 would
    // silently render at 128, so only the supported sizes are exposed.
    licGrainCombo->addItems({"64", "128"});
    licGrainCombo->setCurrentText(QString::number(s->getLicNoiseGrain()));
    connect(licGrainCombo, &QComboBox::activated, this, [s](int idx) {
        s->setLicNoiseGrain(idx == 0 ? 64 : 128);
    });

    auto* licEnhancedCb = vectorsUi.licEnhancedCb;
    licEnhancedCb->setChecked(s->getLicEnhanced());
    connect(licEnhancedCb, &QCheckBox::toggled, s, &RenderSettings::setLicEnhanced);

    auto* licOnlyCb = vectorsUi.licOnlyCb;
    licOnlyCb->setChecked(s->getLicOnly());
    connect(licOnlyCb, &QCheckBox::toggled, s, &RenderSettings::setLicOnly);

    auto* magCombo = vectorsUi.magCombo;
    magCombo->addItems({"Linear", "Square root", "Logarithmic"});
    magCombo->setCurrentIndex(s->getVectorMagTransform());
    connect(magCombo, &QComboBox::activated, s, [s](int idx) { s->setVectorMagTransform(idx); });

    replaceFormWidget(vectorsUi.optionsGroup->layout(), vectorsUi.vectorColorBtn,
        sb::detail::createColorButton(this, s, "Vector", s->getVectorColorQml(),
                                      &m_vectorColorDialog, &RenderSettings::setVectorColorQml));

    auto* colorModeCombo = new QComboBox;
    colorModeCombo->addItems({"Solid Color", "Magnitude", "X Component", "Y Component", "Z Component"});
    colorModeCombo->setCurrentIndex(s->getVectorColorMode());
    connect(colorModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            s, &RenderSettings::setVectorColorMode);
    replaceFormWidget(vectorsUi.optionsGroup->layout(), vectorsUi.vectorColorModeCombo, colorModeCombo);

    // All colorbar properties live in the Colorbar Style dialog.

    qobject_cast<QVBoxLayout*>(page->layout())->addStretch();

    // Mesh (re)load gating: was a branch of the meshLoadStateChanged lambda in
    // MainWindow::connectSettings.
    connect(s, &RenderSettings::meshLoadStateChanged, this, [this, s]() {
        const bool hasVectors = s->hasMeshVectors();
        const bool hasCellVectors = s->hasMeshCellVectors();
        if (m_vectorVisModeCombo) {
            bool hasAny = hasVectors || hasCellVectors;
            m_vectorVisModeCombo->setEnabled(hasAny);
        }
        syncModeSections(s->getVectorVisMode());
        if (m_vecShowCb) {
            m_vecShowCb->setEnabled(hasVectors || hasCellVectors);
            if (!(hasVectors || hasCellVectors)) m_vecShowCb->setChecked(false);
        }
    });

    // Field combos: was a branch of the meshDataUpdated lambda.
    connect(s, &RenderSettings::meshDataUpdated, this, &VectorsPage::refreshPageFields);

    // Vis-mode / placement sync from code paths: was in the viewChanged handler.
    connect(s, &RenderSettings::viewChanged, this, [this, s](ChangeFlags) {
        if (m_vectorVisModeCombo) {
            m_vectorVisModeCombo->blockSignals(true);
            m_vectorVisModeCombo->setCurrentIndex(s->getVectorVisMode());
            m_vectorVisModeCombo->blockSignals(false);
        }
        syncModeSections(s->getVectorVisMode());
        if (m_vecShowCb) m_vecShowCb->setChecked(s->getShowVectors());
    });

    syncModeSections(s->getVectorVisMode());
    setContent(page);
}

void VectorsPage::syncModeSections(int mode) {
    auto* s = S();
    const bool hasVec = s && (s->hasMeshVectors() || s->hasMeshCellVectors()
                              || !s->getAvailableVectors().isEmpty());
    if (m_vectorFieldGroup) {
        m_vectorFieldGroup->setVisible(mode != 0);
        m_vectorFieldGroup->setEnabled(hasVec && mode != 0);
    }
    if (m_vectorGlyphGroup) {
        m_vectorGlyphGroup->setVisible(mode == 1);
        m_vectorGlyphGroup->setEnabled(mode == 1);
    }
    if (m_vectorLicGroup) {
        m_vectorLicGroup->setVisible(mode == 2);
        m_vectorLicGroup->setEnabled(mode == 2);
    }
}

void VectorsPage::refreshPageFields() {
    auto* s = S();
    const QStringList vectors = s->getAvailableVectors();
    if (m_vectorCombo) {
        m_vectorCombo->blockSignals(true);
        m_vectorCombo->clear();
        m_vectorCombo->addItems(vectors);
        m_vectorCombo->setCurrentText(s->getVectorField());
        m_vectorCombo->blockSignals(false);
    }
    if (m_vectorPlacementCombo) {
        m_vectorPlacementCombo->blockSignals(true);
        m_vectorPlacementCombo->setCurrentIndex(s->getVectorPlacement());
        m_vectorPlacementCombo->setEnabled(s->hasMeshCellVectors());
        m_vectorPlacementCombo->blockSignals(false);
    }
    if (m_vectorVisModeCombo) {
        bool hasField = !s->getVectorField().isEmpty();
        // Keep LIC option available only when field selected; otherwise force Off
        if (!hasField && m_vectorVisModeCombo->currentIndex() == 2) {
            m_vectorVisModeCombo->setCurrentIndex(0);
        }
    }
}

} // namespace sidebar
