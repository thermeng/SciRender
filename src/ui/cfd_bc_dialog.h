#pragma once

#include <QDialog>

#include <cstddef>
#include <vector>

#include "cfd/cfd_types.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QTableWidget;
class QWidget;

// Patch-by-patch boundary-condition editor.
//
// The old editor put the condition type and its parameters into editable table
// cells, so every row had a different height and the parameter labels shrank to
// cryptic tokens ("bu", "bv", "k"). This dialog splits the two jobs: the left
// table lists every patch and its assigned condition for a one-glance overview,
// the right pane edits the selected patch with properly labelled fields. Each
// row is uniform, and only the fields that matter for the chosen condition are
// shown.
class CfdBoundaryConditionsDialog : public QDialog {
    Q_OBJECT
public:
    CfdBoundaryConditionsDialog(std::vector<cfd::PatchBC> patchBCs,
                                std::vector<std::size_t> faceCounts,
                                bool turbulenceEnabled = false,
                                bool energyEnabled = false,
                                QWidget* parent = nullptr);

    // Resolved per-patch conditions after the dialog is accepted.
    const std::vector<cfd::PatchBC>& patchBCs() const { return m_bcs; }

protected:
    void changeEvent(QEvent* ev) override;

private:
    void buildTable();
    void buildDetail(QWidget* detail);
    void applyTableTheme();

    void selectRow(int row);
    void loadCurrent();
    void commitCurrent();
    void refreshConditionCell(int row);
    void updateConditionVisibility();
    void applyToAll(cfd::BCType type);

    std::vector<cfd::PatchBC> m_bcs;
    std::vector<std::size_t> m_faceCounts;
    bool m_turbulenceEnabled = false;
    bool m_energyEnabled = false;

    int m_current = -1;
    bool m_syncing = false; // guards widget signals while loading a patch

    QTableWidget* m_table = nullptr;
    QLabel* m_patchTitle = nullptr;
    QLabel* m_patchMeta = nullptr;

    QComboBox* m_typeCombo = nullptr;

    QWidget* m_velocitySection = nullptr;
    QComboBox* m_velocitySpecCombo = nullptr;
    QWidget* m_componentsBox = nullptr;
    QWidget* m_normalBox = nullptr;
    QLineEdit* m_normalVelocity = nullptr;
    QLineEdit* m_u = nullptr;
    QLineEdit* m_v = nullptr;
    QLineEdit* m_w = nullptr;
    QLineEdit* m_intensity = nullptr;       // inlet turbulence intensity (%)
    QLineEdit* m_viscosityRatio = nullptr;  // turbulent viscosity ratio
    QWidget* m_turbulenceBox = nullptr;

    QWidget* m_pressureSection = nullptr;
    QLineEdit* m_pressure = nullptr;
    QCheckBox* m_suppressBackflow = nullptr;
    QWidget* m_backflowBox = nullptr;
    QLineEdit* m_backflowU = nullptr;
    QLineEdit* m_backflowV = nullptr;
    QLineEdit* m_backflowW = nullptr;
    QLineEdit* m_backflowK = nullptr;
    QLineEdit* m_backflowOmega = nullptr;

    QWidget* m_thermalSection = nullptr;
    QCheckBox* m_thermalSpecified = nullptr;
    QLineEdit* m_temperature = nullptr;

    QLabel* m_hint = nullptr;
};
