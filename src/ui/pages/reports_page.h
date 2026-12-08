#pragma once

#include "sidebar_page.h"

#include "cfd/reports.h"

#include <QSet>
#include <vector>

class CfdController;
class PlotWindow;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QListWidget;
class QPushButton;
class QTableWidget;

namespace sidebar {

// Boundary reports page: pick patches, build force / coefficient / integral
// reports, and read them either once or as a live per-iteration history.
// All math lives in cfd::evaluateReports; this page only collects input,
// calls the controller and displays the samples. History goes to the shared
// Monitor Plot (PlotWindow), not a private chart.
class ReportsPage : public SidebarPage {
    Q_OBJECT
public:
    ReportsPage(RenderSettings* settings, CfdController* controller, PlotWindow* plotWindow,
                QWidget* parent = nullptr);

signals:
    // The page wants the shared plot dock shown on a monitor canvas
    // (3 = reports). MainWindow owns the dock, so it decides to show it.
    void monitorRequested(int mode);

private:
    void refreshPatches();
    void refreshFieldCombo();
    void updateControlGating();
    void addReport();
    void clearReports();
    void evaluateNow();
    void rebuildTable();
    // Rebuild the report monitor from the controller's durable history (the
    // same data the case file stores).
    void replayControllerHistory();
    std::vector<std::string> selectedPatches() const;

    CfdController* m_ctrl = nullptr;
    PlotWindow* m_plotWindow = nullptr;

    QListWidget* m_patchList = nullptr;
    QComboBox* m_typeCombo = nullptr;
    QComboBox* m_fieldCombo = nullptr;
    QWidget* m_refGroup = nullptr;
    QDoubleSpinBox* m_rhoSpin = nullptr;
    QDoubleSpinBox* m_uRefSpin = nullptr;
    QDoubleSpinBox* m_aRefSpin = nullptr;
    QDoubleSpinBox* m_lRefSpin = nullptr;
    QPushButton* m_addBtn = nullptr;
    QPushButton* m_evalBtn = nullptr;
    QPushButton* m_exportBtn = nullptr;
    QPushButton* m_clearBtn = nullptr;
    QCheckBox* m_recordCb = nullptr;
    QLabel* m_statusLabel = nullptr;
    QTableWidget* m_table = nullptr;

    std::vector<cfd::ReportSpec> m_specs;
    std::vector<cfd::ReportSample> m_latest;
    QSet<QString> m_reportSeries; // monitor series this page created
};

} // namespace sidebar
