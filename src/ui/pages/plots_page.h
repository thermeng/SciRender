#pragma once

#include <QMap>

#include "sidebar_page.h"
#include "ui/widgets/plot_window.h" // complete type: declarations name PlotWindow::MonitorId

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QSlider;
class QVBoxLayout;
class QSpinBox;
class QStackedWidget;
class QToolButton;
class PlotWindow;

namespace sidebar {

// Plots page (mode tiles, per-mode field/placement selectors, P0/P1 endpoints,
// export buttons). PlotWindow is injected: the page drives the canvas directly
// (setMode, scheduleRecompute, exports) but dock visibility stays on MainWindow,
// which relays visibility ticks via setViewportVisible() and connects
// viewportToggleRequested → setHistogramVisible.
class PlotsPage : public SidebarPage {
    Q_OBJECT
public:
    explicit PlotsPage(RenderSettings* settings, PlotWindow* plotWindow,
                       bool viewportVisible, QWidget* parent = nullptr);

public slots:
    void setViewportVisible(bool visible);

signals:
    void viewportToggleRequested(bool visible);

private:
    void refreshFieldCombos();
    void updatePlacementCombo(QComboBox* combo, bool lineMode);
    void initLineProbeFromMeshBounds();
    void rebuildPinList();
    void syncMonitorControls(PlotWindow::MonitorId id);
    void rebuildMonitorSeries(PlotWindow::MonitorId id);
    void syncFromSettings();
    void applyViewportState();

    PlotWindow* m_plotWindow = nullptr;
    QPushButton* m_openBtn = nullptr;
    QStackedWidget* m_paramStack = nullptr;
    QComboBox* m_histFieldCombo = nullptr;
    QComboBox* m_histPlacementCombo = nullptr;
    QSpinBox* m_histBinsSpin = nullptr;
    QComboBox* m_lineFieldCombo = nullptr;
    QComboBox* m_linePlacementCombo = nullptr;
    QSpinBox* m_samplesSpin = nullptr;
    QDoubleSpinBox* m_p0x = nullptr;
    QDoubleSpinBox* m_p0y = nullptr;
    QDoubleSpinBox* m_p0z = nullptr;
    QDoubleSpinBox* m_p1x = nullptr;
    QDoubleSpinBox* m_p1y = nullptr;
    QDoubleSpinBox* m_p1z = nullptr;
    QCheckBox* m_showLineCb = nullptr;
    QCheckBox* m_compareCb = nullptr;
    QCheckBox* m_lineAutoBoundsCb = nullptr;
    QDoubleSpinBox* m_lineXMinSpin = nullptr;
    QDoubleSpinBox* m_lineXMaxSpin = nullptr;
    QDoubleSpinBox* m_lineYMinSpin = nullptr;
    QDoubleSpinBox* m_lineYMaxSpin = nullptr;
    QWidget* m_pinGroup = nullptr;      // "Pinned Lines" block, hidden while empty
    QListWidget* m_pinList = nullptr;   // checkable rows: check=visible, edit/remove buttons below
    bool m_lineAutoSeeded = true;       // mesh-load re-seeds P0/P1 to bbox until the user moves them
    // Widgets of one sidebar monitor pane (Residuals index 0, Reports index 1),
    // built by one parameterized builder and synced from RenderSettings prefs.
    struct MonitorPaneControls {
        QCheckBox* logCb = nullptr;
        QCheckBox* legendCb = nullptr;
        QCheckBox* gridCb = nullptr;
        QCheckBox* minorCb = nullptr;
        QSlider* opacitySlider = nullptr;
        QLabel* opacityLabel = nullptr;
        QComboBox* xCombo = nullptr;
        QComboBox* histCombo = nullptr;
        QSpinBox* nSpin = nullptr;
        QCheckBox* autoYCb = nullptr;
        QCheckBox* autoXCb = nullptr;
        QDoubleSpinBox* xminSpin = nullptr;
        QDoubleSpinBox* xmaxSpin = nullptr;
        QDoubleSpinBox* yminSpin = nullptr;
        QDoubleSpinBox* ymaxSpin = nullptr;
        QVBoxLayout* seriesLay = nullptr;
        QMap<QString, QCheckBox*> seriesChecks;
    };
    MonitorPaneControls m_monControls[2];
};

} // namespace sidebar
