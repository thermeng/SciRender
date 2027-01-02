#pragma once
#include "sidebar_page.h"
#include "ui/controllers/cfd_controller.h"
#include "cfd/cfd_types.h"
#include "meshgen/surface.h"

#include <QString>

#include <array>

class QLabel;
class QLineEdit;
class QComboBox;
class QCheckBox;
class QPushButton;

namespace sidebar {

// Dedicated STL -> CFD mesh page. Relocated from the CFD page: the controls,
// defaults and request semantics are unchanged, but generation runs through
// the shared CfdController so the resulting mesh/session is exactly what the
// CFD page (and the viewport) already consume. The page does not own the
// controller; MainWindow injects the one owned by the CFD page.
class MeshingPage : public SidebarPage {
    Q_OBJECT
public:
    explicit MeshingPage(RenderSettings* settings, CfdController* controller,
                         QWidget* parent = nullptr);

private:
    struct RemeshControls {
        // Surface remesher controls (mirroring the reference UI).
        QCheckBox* curvatureRefinement = nullptr;
        QLineEdit* curvaturePtsPerCircle = nullptr;
        QLineEdit* maxCurvaturePtsPerCircle = nullptr;
        QCheckBox* curvatureDeviation = nullptr;
        QLineEdit* maxChordalError = nullptr;
        QCheckBox* proximityRefinement = nullptr;
        QLineEdit* proximityPointsInGap = nullptr;
        QLineEdit* proximitySearchFloorPct = nullptr;
        QLineEdit* proximitySearchCeilingPct = nullptr;
        QComboBox* proximitySearchDirection = nullptr;
        QLineEdit* targetSurfaceSizePctSpin = nullptr;
        QLineEdit* minSurfaceSizeFraction = nullptr;
        QLineEdit* maxSizePct = nullptr;
        QCheckBox* prisms = nullptr;
        QLineEdit* prismLayers = nullptr;
        QLineEdit* prismExpansion = nullptr;
        QLineEdit* prismThickness = nullptr;
        QLineEdit* prismFirstLayer = nullptr;
        QLineEdit* prismFirstAspect = nullptr;
        QLineEdit* prismMinThickness = nullptr;
        QLineEdit* prismGapFill = nullptr;
        QLineEdit* prismMaxLayerEdge = nullptr;
        QLineEdit* volumeGrowthRate = nullptr;
        QLineEdit* gradationRate = nullptr;
        QLineEdit* minFaceQuality = nullptr;    };

    // Refresh the STL status by parsing/repairing the current path and gate
    // the controls on watertightness and the controller state.
    void refreshMesherStlStatus();
    // Enable/disable the actions whose availability depends on the STL or on
    // generation/run state.
    void syncMesherControls();
    // Build the mesher service request from the widgets.
    cfd::MesherRequest collectMesherRequest() const;

    CfdController* m_ctrl = nullptr;

    QLineEdit* m_mesherHMin = nullptr;
    QPushButton* m_mesherGenerate = nullptr;
    QCheckBox* m_mesherVolumeMesh = nullptr;
    QComboBox* m_mesherVolumeMesher = nullptr; // Prism-front / Octree backend
    QComboBox* m_mesherFillMode = nullptr; // Tetrahedral / Polyhedra core fill
    // FD-P0-3/4: Domain section controls + validity gate for Generate.
    QCheckBox* domainShowInViewport = nullptr;
    bool m_domainValid = true;
    // FD-P0-4: whether Prisms should be on while a volume mesh is active.
    bool m_primsWant = true;
    // FD-P0-3: the editable Domain section (Mode / flow direction / preset)
    // plus the visibility/reset controls.
    QComboBox* domainMode = nullptr;
    QComboBox* domainFlow = nullptr;
    QComboBox* domainPreset = nullptr;
    QWidget* domainCustomSection = nullptr;
    QLineEdit* domainCustomMinX = nullptr;
    QLineEdit* domainCustomMaxX = nullptr;
    QLineEdit* domainCustomMinY = nullptr;
    QLineEdit* domainCustomMaxY = nullptr;
    QLineEdit* domainCustomMinZ = nullptr;
    QLineEdit* domainCustomMaxZ = nullptr;
    // Volume-mesh patch names for the six domain box faces.
    QLineEdit* domainPatchNames[6] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    bool m_patchNamesEdited = false;
    // FD-P0-3: resolve the current widgets + surface and push the resolved
    // box to the viewport. Generate is disabled while the custom domain is
    // invalid (no silent Auto fallback); invalid input is logged once.
    void refreshDomainPreview();
    // FD-P0-3: switch Custom into the current Auto resolution so editing starts
    // from a valid box instead of empty fields.
    void prefillCustomFromAuto();
    // FD-P0-4: forward the visibility toggle to the shared RenderSettings.
    void applyDomainVisibility(bool show);
    // Keep the Generate label/tooltip in sync with the volume-mesh choice.
    void updateGenerateLabel();
    meshgen::SurfaceMesh m_mesherSurface;
    QString m_mesherSurfacePath; // path m_mesherSurface was parsed from
    QString m_lastStlStatusText; // last status text logged (dedupe refresh logs)
    QString m_lastDomainError;   // last invalid-domain text logged (dedupe)
    bool m_mesherWatertight = false;
    RemeshControls m_remesh;
};

} // namespace sidebar