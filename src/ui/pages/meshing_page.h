#pragma once
#include "sidebar_page.h"
#include "ui/controllers/cfd_controller.h"
#include "cfd/cfd_types.h"
#include "meshgen/surface.h"

#include <QString>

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
        QLineEdit* prismMinThickness = nullptr;
        QLineEdit* prismGapFill = nullptr;
        QLineEdit* prismMaxLayerEdge = nullptr;
        QLineEdit* surfaceGrowthRate = nullptr;
        QLineEdit* volumeGrowthRate = nullptr;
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
    meshgen::SurfaceMesh m_mesherSurface;
    QString m_mesherSurfacePath; // path m_mesherSurface was parsed from
    QString m_lastStlStatusText; // last status text logged (dedupe refresh logs)
    bool m_mesherWatertight = false;
    RemeshControls m_remesh;
};

} // namespace sidebar