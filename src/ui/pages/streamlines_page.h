#pragma once

#include "sidebar_page.h"
#include "core/plane_geometry.h"
#include "ui/plane_manipulator_target.h"

#include <vector>

class QCheckBox;
class QColorDialog;
class QComboBox;
class QLabel;
class QLineEdit;
class QSlider;
class QSpinBox;
class QWidget;

namespace sidebar {

// Streamlines section page (flow / seed / look tabs + particle animation).
class StreamlinesPage final : public SidebarPage, public PlaneManipulatorTarget {
    Q_OBJECT
public:
    explicit StreamlinesPage(RenderSettings* settings, QWidget* parent = nullptr);

    // PlaneManipulatorTarget: the seed plane is editable while it is the
    // active seed mode and streamlines are shown.
    bool canManipulate() const override;
    PlaneGeometry plane() const override;
    void setDraftPlane(const PlaneGeometry& plane) override;
    void commitPlane() override;

signals:
    // Emitted after reintegration is marked dirty on the backend; MainWindow
    // wakes the viewport. Keeps the page free of ViewportWidget knowledge.
    void viewportUpdateRequested();

private:
    void buildContent();
    // Enables/disables the structural (recompute-triggering) controls.
    // While particles animate, replacing `paths` underneath them is
    // unsafe, so structural changes are gated off; render-only controls
    // (particle speed/size, opacity, colours) stay live.
    void updateAnimationGate();
    // Push seed-plane widgets from settings (manipulator drags included).
    void syncSeedControls();
    // Show/hide the plane rows for the current seed mode.
    void updateSeedRows();

    QComboBox* m_streamlineCombo = nullptr;
    QComboBox* m_streamlineDirectionCombo = nullptr;
    QCheckBox* m_showCb = nullptr;
    QLabel* m_animBanner = nullptr;
    std::vector<QWidget*> m_structuralControls;

    QComboBox* m_seedModeCombo = nullptr;
    QWidget* m_planeSeedGroup = nullptr;
    QComboBox* m_seedPresetCombo = nullptr;
    QLineEdit* m_seedOriginEdit = nullptr;
    QLineEdit* m_seedNormalEdit = nullptr;
    QSlider* m_seedPlanePosSlider = nullptr;
    QLabel* m_seedPlanePosValue = nullptr;
    QSpinBox* m_seedGridU = nullptr;
    QSpinBox* m_seedGridV = nullptr;
    QSpinBox* m_seedCountSpin = nullptr;
    QCheckBox* m_showSeedsCb = nullptr;
    QCheckBox* m_showPlaneManipCb = nullptr;

    QColorDialog* m_seedColorDialog = nullptr;
    QColorDialog* m_streamlineColorDialog = nullptr;
};

} // namespace sidebar
