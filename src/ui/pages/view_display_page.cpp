#include "view_display_page.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLayout>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QVBoxLayout>

#include "ui_view_display_page.h"
#include "render/settings/render_settings.h"
#include "ui/panel_helpers.h"

namespace sidebar {

ViewDisplayPage::ViewDisplayPage(RenderSettings* settings, QWidget* parent)
    : SidebarPage(settings, parent) {
    auto* content = new QWidget;
    Ui::ViewDisplayPage viewUi;
    viewUi.setupUi(content);
    sb::fixLayoutOverflow(content);

    auto* s = S();

    viewUi.defectsCb->setChecked(s->getShowQualityOverlay());
    connect(viewUi.defectsCb, &QCheckBox::toggled, s, &RenderSettings::setShowQualityOverlay);
    m_defectsCb = viewUi.defectsCb;

    auto* gizmoCb = viewUi.gizmoCb;
    gizmoCb->setChecked(s->isGizmoVisible());
    connect(gizmoCb, &QCheckBox::toggled, s, &RenderSettings::setGizmoVisible);
    m_gizmoCb = gizmoCb;

    auto* gizmoNegCb = viewUi.gizmoShowNegativeCb;
    if (gizmoNegCb) {
        gizmoNegCb->setChecked(s->getGizmoShowNegative());
        connect(gizmoNegCb, &QCheckBox::toggled, s, &RenderSettings::setGizmoShowNegative);
    }
    m_gizmoShowNegativeCb = gizmoNegCb;

    auto* gizmoSizeCombo = viewUi.gizmoSizeCombo;
    gizmoSizeCombo->setCurrentIndex(s->getGizmoSizeChoice());
    connect(gizmoSizeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            s, &RenderSettings::setGizmoSizeChoice);
    m_gizmoSizeCombo = gizmoSizeCombo;

    auto* gizmoCornerCombo = viewUi.gizmoCornerCombo;
    gizmoCornerCombo->setCurrentIndex(s->getGizmoCorner());
    connect(gizmoCornerCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            s, &RenderSettings::setGizmoCorner);
    m_gizmoCornerCombo = gizmoCornerCombo;

    auto* fpsCb = viewUi.fpsCb;
    fpsCb->setChecked(s->getShowFps());
    connect(fpsCb, &QCheckBox::toggled, s, &RenderSettings::setShowFps);
    m_fpsCb = fpsCb;

    qobject_cast<QVBoxLayout*>(content->layout())->addStretch();

    // Keep quick-bar / shortcut toggles mirrored in the checkboxes.
    connect(s, &RenderSettings::viewChanged, this, [this](ChangeFlags) { syncPage(); });

    setContent(content);
}

void ViewDisplayPage::syncPage() {
    auto* s = S();
    if (m_defectsCb)   m_defectsCb->setChecked(s->getShowQualityOverlay());
    if (m_gizmoCb)     m_gizmoCb->setChecked(s->isGizmoVisible());
    if (m_gizmoShowNegativeCb) m_gizmoShowNegativeCb->setChecked(s->getGizmoShowNegative());
    if (m_gizmoSizeCombo)   m_gizmoSizeCombo->setCurrentIndex(s->getGizmoSizeChoice());
    if (m_gizmoCornerCombo) m_gizmoCornerCombo->setCurrentIndex(s->getGizmoCorner());
    if (m_fpsCb)       m_fpsCb->setChecked(s->getShowFps());
}

} // namespace sidebar
