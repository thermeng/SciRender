#pragma once

#include <QMainWindow>
#include <QDockWidget>
#include <QStackedWidget>
#include <QToolBar>
#include <QListWidget>
#include <QTimer>
#include <QLabel>
#include <QToolButton>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QMenu>
#include <QShortcut>
#include <QActionGroup>
#include <QList>
#include <QVector>
#include <functional>
#include <vector>
#include <memory>

#include "solver_output_sink.h"
#include <QTextEdit>
#include <QCheckBox>

class QColorDialog;
#include "viewport_widget.h"
#include "render/settings/render_settings.h"
#include "ui/pages/lighting_page.h"
#include "ui/pages/clipping_page.h"
#include "ui/pages/scalar_page.h"
#include "ui/pages/vectors_page.h"
#include "ui/pages/streamlines_page.h"
#include "ui/pages/plane_section_page.h"
#include "ui/pages/postproc_page.h"
#include "ui/pages/volume_page.h"
#include "ui/pages/isosurface_page.h"
#include "ui/pages/probe_page.h"
#include "ui/pages/mesh_info_page.h"
#include "ui/pages/meshing_page.h"
#include "ui/pages/screenshot_page.h"
#include "ui/pages/animation_page.h"
#include "ui/pages/plots_page.h"
#include "ui/pages/cfd_case_page.h"
#include "ui/pages/reports_page.h"

class PlotWindow;
class QProgressBar;

namespace Ui {
    class MainWindow;
}

// What dataset contents a sidebar page needs. Always pages are usable with
// whatever is loaded; every other page is a visualizer that needs specific
// dataset contents and shows a reason banner when they are absent.
enum class NavCapability {
    Always,
    ScalarData,      // surface coloring by a scalar field
    VectorData,      // arrow glyphs / surface LIC
    StreamlineData,  // point vectors only (integration walks the grid)
    VolumeData,      // 3D grid + scalar field
    IsosurfaceData,  // 3D grid + scalar field, marching cubes
    PlotData,        // a mesh with scalar data to histogram
    SequenceData,    // a loaded .pvd time-series
    StlSurface,      // an STL surface available to the Meshing page
    CfdMesh,         // a runnable CFD mesh/session in the shared controller
};

// One registered sidebar page. `id` is the stable slug used for lookup and
// navigation; `title` is the nav label. `unavailableReason` is deliberately
// per-page rather than per-capability (Volume and Plane Section both need a
// 3D grid, but only one of them is volume rendering).
struct PageSpec {
    const char* id;
    const char* title;
    NavCapability capability;
    const char* unavailableReason; // null when always available
};

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    // Test scaffolding: render every registered sidebar page at responsive
    // inspector widths and report (not fix) layout contract violations.
    int runSidebarLayoutSweep();

private slots:
    void openMesh();
    void openRecent(const QString& path);
    void clearRecentFiles();
    void reloadMesh();
    void saveScreenshot();
    void exportAnimation();
    void exportStl();
    void exportCgns();
    void syncExportActions();
    void clearMeshes();
    void showAbout();
    void showShortcuts();
    void setSidebarSection(int section);
    void onScreenshotCaptured(const QString& path);

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void changeEvent(QEvent* event) override;

private:
    void setupMenus();
    void openMeshPath(const QString& path);
    void refreshViewOptions();
    void syncViewToViewer();
    void applyViewIndex(int index);
    void ensureControllerWiring(CfdController* ctrl);
    void setupTopToolbar();
    void setupSidebar();
    void setupNavList();
    void setupTimers();
    void setupKeyboardShortcuts();
    void connectSettings();
    void updateStatusBar();
    void syncTopToolbar();
    void setupMeshProgressStatusBar();
    void showMeshProgress(int percent, const QString& state);
    void finishMeshProgress(bool ok, const QString& message);
    QString mesherStageLabel(const QString& stage) const;
    void recreateViewport();
    void updatePlaneManipulatorTarget();
    // Show the plot dock on the given monitor canvas (2 residuals, 3 reports).
    void showMonitor(int mode);
    void applyThemeAwareStylesheets();

    ::RenderSettings* m_settings = nullptr;
    ViewportWidget* m_viewport = nullptr;
    QWidget* m_viewportContainer = nullptr; // lives inside m_centralHost, survives MSAA switches

    Ui::MainWindow* ui = nullptr;

    // Top toolbar (display toggles)
    QToolBar* m_topToolbar = nullptr;
    QToolButton* m_tbWireframe = nullptr;
    QToolButton* m_tbSurface = nullptr;
    QToolButton* m_tbPoints = nullptr;
    QAction* m_tbBounds = nullptr;
    QAction* m_tbVolume = nullptr;
    QAction* m_tbAutoRotate = nullptr;
    QAction* m_tbParallel = nullptr;
    QColorDialog* m_meshColorDialog = nullptr;
    QColorDialog* m_surfaceColorDialog = nullptr;
    QColorDialog* m_bgColorDialog = nullptr;
    QColorDialog* m_textColorDialog = nullptr;
    QAction* m_clearAction = nullptr;
    QAction* m_exportStlAction = nullptr;
    QAction* m_exportCgnsAction = nullptr;
    bool m_exportActionsConnected = false;
    QToolButton* m_tbUpdatePolicy = nullptr;
    QComboBox* m_viewCombo = nullptr;
    std::shared_ptr<const RenderMesh> m_inputStlMesh;
    QString m_pendingInputStl;
    // Drop-down panel attached to the update-policy button (mode + value).
    QMenu* m_updateMenu = nullptr;
    QWidget* m_updatePanel = nullptr;
    QWidget* m_updateTriggerRow = nullptr;
    QComboBox* m_updateModeCombo = nullptr;
    QDoubleSpinBox* m_updateValueSpin = nullptr;
    QLabel* m_updateValueLabel = nullptr;
    // Generation progress surfaced in the status bar (right aligned).
    QWidget* m_meshProgressWidget = nullptr;
    QLabel* m_meshStateLabel = nullptr;
    QProgressBar* m_meshProgressBar = nullptr;
    QTimer* m_meshProgressHideTimer = nullptr;

    // Sidebar
    QDockWidget* m_sidebarDock = nullptr;
    QWidget* m_sidebarWidget = nullptr;
    QWidget* m_rightPanel = nullptr;
    QStackedWidget* m_sectionStack = nullptr;
    sidebar::CfdCasePage* m_cfdPage = nullptr;
    sidebar::PlaneSectionPage* m_planeSectionPage = nullptr;
    sidebar::StreamlinesPage* m_streamlinesPage = nullptr;
    int m_activeSection = -1;
    bool m_sidebarExpanded = false;
    static constexpr int kSidebarWidth = 300; // keep in sync with sb::kSidebarWidth
    static constexpr int kNavWidth = 140;

    // Navigation list (replaces icon strip)
    QListWidget* m_navList = nullptr;
    QVector<int> m_navRowToSection;   // maps list row -> nav section index (-1 for group headers)
    QVector<int> m_navSectionToRow;   // maps nav section index -> list row
    int m_navWidth = 140; // Dynamic width calculated from text content
    int m_lastExpandedSidebarWidth = m_navWidth + kSidebarWidth; // total dock width when expanded

    // Availability badges: a nav section whose backing data is missing gets a
    // warning glyph shown on the right edge of its nav label. `m_sectionBanners` holds the
    // inline reason banner injected at the top of each visualizer page.
    void refreshSidebarCapabilityBadges();
    QString sectionUnavailableReason(int section) const;
    void addSectionPage(int section, QWidget* page);
    // Lazy section construction: factories run on first navigation instead
    // of building all pages (and their widget trees) at launch.
    void registerSectionFactory(int section, std::function<sidebar::SidebarPage*()> factory);
    void registerPageById(const QString& id, std::function<sidebar::SidebarPage*()> factory);
    int registerPage(PageSpec spec, std::function<sidebar::SidebarPage*()> factory);
    int findSectionById(const QString& id) const;
    void setSidebarSectionById(const QString& id);
    void ensureSectionPage(int section);
    sidebar::CfdCasePage* ensureCfdPage();
    // Toolbar "Update: ..." control: label follows the controller's result
    // update policy; the popup edits it and is blocked while a run is active.
    void updateUpdatePolicyLabel();
    void syncUpdatePolicyControls();
    PlotWindow* ensurePlotWindow();
    // Both the CFD page and the plot surface are built lazily and in either
    // order, so their monitor wiring is established here once both exist.
    void wireCfdMonitor();
    // Replay the controller's captured monitor samples into the plot surface.
    // Needed when the plot is opened after a run/case load has already started.
    void syncMonitorHistoryToPlot();
    QVector<QLabel*> m_sectionBanners;                  // indexed by section
    std::vector<std::function<sidebar::SidebarPage*()>> m_sectionFactories;
    std::vector<char> m_sectionBuilt;
    std::vector<PageSpec> m_pageSpecs;                  // indexed by section, registration order

    // Panel header
    QWidget* m_panelHeader = nullptr;
    QLabel* m_panelTitle = nullptr;
    QToolButton* m_closeBtn = nullptr;

    // Navigation shortcuts (lives on MainWindow so it survives viewport rebuilds);
    // disabled while an editor widget has focus (see setupKeyboardShortcuts).
    QList<QShortcut*> m_navShortcuts;

    // Timers
    QTimer m_autoRotateTimer;
    QTimer m_fpsTimer;
    QTimer m_particleTimer;

    QString m_currentFile;

    // Solver output — docked text panel at bottom of viewport area
    SolverOutputSink* m_outputSink = nullptr;
    QDockWidget* m_solverOutputDock = nullptr;
    QWidget* m_solverOutputContainer = nullptr;
    QTextEdit* m_solverOutputText = nullptr;
    QCheckBox* m_solverWrapCheck = nullptr;

    // Plots — dockable viewport constrained to original viewport location (draggable inside central host only)
    PlotWindow* m_plotWindow = nullptr;
    QDockWidget* m_plotDock = nullptr;
    QMainWindow* m_centralHost = nullptr; // inner host that owns viewport + plot dock, keeps plot from docking before sidebar
    QWidget* m_histContainer = nullptr;
    bool m_histogramVisible = false;
    bool m_monitorWired = false;   // CFD monitor signals hooked to the plot surface
    void setHistogramVisible(bool visible);

    // Theme
    QActionGroup* m_shadingGroup = nullptr;
};


