#include "ui/cfd_bc_dialog.h"

#include "ui/uikit.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleValidator>
#include <QEvent>
#include <QFont>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSizePolicy>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

#include <algorithm>

namespace {

struct BcTypeInfo {
    cfd::BCType type;
    const char* label;
};

// Presentation order matches how a case is usually set up: walls and symmetry
// first, then the flow boundaries.
const BcTypeInfo kBcTypes[] = {
    {cfd::BCType::WallNoSlip, "No-slip Wall"},
    {cfd::BCType::SlipWall, "Slip Wall"},
    {cfd::BCType::Symmetry, "Symmetry"},
    {cfd::BCType::VelocityInlet, "Velocity Inlet"},
    {cfd::BCType::PressureOutlet, "Pressure Outlet"},
    {cfd::BCType::Outlet, "Outlet"},
    {cfd::BCType::MovingWall, "Moving Wall"},
};
constexpr int kBcTypeCount = int(sizeof(kBcTypes) / sizeof(kBcTypes[0]));

int indexOfType(cfd::BCType type) {
    for (int i = 0; i < kBcTypeCount; ++i)
        if (kBcTypes[i].type == type) return i;
    return 0;
}

cfd::BCType typeAt(int index) {
    if (index < 0 || index >= kBcTypeCount) index = 0;
    return kBcTypes[index].type;
}

QString labelForType(cfd::BCType type) {
    return QString::fromUtf8(kBcTypes[indexOfType(type)].label);
}

// Conditions that take no parameters still deserve a line explaining what the
// solver will do, so the pane never reads as "broken".
const char* hintForType(cfd::BCType type) {
    switch (type) {
        case cfd::BCType::WallNoSlip:
            return "No-slip wall: velocity is fixed to zero at the surface.";
        case cfd::BCType::SlipWall:
            return "Slip wall: no shear stress and no flow through the surface.";
        case cfd::BCType::Symmetry:
            return "Symmetry plane: zero normal velocity, mirrored across the patch.";
        case cfd::BCType::Outlet:
            return "Outlet: fully developed outflow (zero-gradient).";
        default:
            return "";
    }
}

// Numeric fields are validated line edits (not spin boxes) so a stray scroll
// wheel cannot change a boundary value; editingFinished clamps and reformats.
QLineEdit* numericLine(double lo, double hi, double val, int dec, QWidget* parent) {
    auto* le = new QLineEdit(parent);
    auto* v = new QDoubleValidator(lo, hi, dec, le);
    v->setNotation(QDoubleValidator::ScientificNotation);
    le->setValidator(v);
    le->setText(QString::number(val, 'f', dec));
    le->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    le->setMinimumWidth(70);
    le->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    uikit::markNumeric(le);
    QObject::connect(le, &QLineEdit::editingFinished, le, [le, lo, hi, dec]() {
        bool ok = false;
        double d = le->text().toDouble(&ok);
        if (!ok) d = lo;
        le->setText(QString::number(std::clamp(d, lo, hi), 'f', dec));
    });
    return le;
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

void setLine(QLineEdit* le, double v) {
    if (le) le->setText(QString::number(v, 'g', 6));
}

} // namespace

CfdBoundaryConditionsDialog::CfdBoundaryConditionsDialog(std::vector<cfd::PatchBC> patchBCs,
                                                          std::vector<std::size_t> faceCounts,
                                                          bool turbulenceEnabled,
                                                          bool energyEnabled,
                                                          QWidget* parent)
    : QDialog(parent), m_bcs(std::move(patchBCs)), m_faceCounts(std::move(faceCounts)),
      m_turbulenceEnabled(turbulenceEnabled), m_energyEnabled(energyEnabled) {
    setWindowTitle("Boundary Conditions");

    buildTable();

    auto* detail = new QWidget(this);
    buildDetail(detail);

    auto* root = new QVBoxLayout(this);
    root->addWidget(m_table, 1);
    root->addWidget(detail, 0);

    auto* allNoSlip = new QPushButton("All: No-slip", this);
    auto* allSlip = new QPushButton("All: Slip", this);
    auto* allSymmetry = new QPushButton("All: Symmetry", this);
    auto* buttons = uikit::buttons(this, false);

    auto* footer = new QHBoxLayout;
    footer->setSpacing(6);
    footer->addWidget(uikit::note("Presets", this));
    for (QPushButton* b : {allNoSlip, allSlip, allSymmetry}) footer->addWidget(b);
    footer->addStretch(1);
    footer->addWidget(buttons);
    root->addLayout(footer);

    // ── Wiring ───────────────────────────────────────────────────────────────
    connect(m_table, &QTableWidget::currentCellChanged, this,
            [this](int row, int, int, int) { if (row >= 0) selectRow(row); });

    connect(m_typeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) {
                if (m_syncing) return;
                commitCurrent();
                refreshConditionCell(m_current);
                updateConditionVisibility();
            });

    connect(m_velocitySpecCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) {
                if (m_syncing) return;
                commitCurrent();
                updateConditionVisibility();
            });

    connect(m_suppressBackflow, &QCheckBox::toggled, this, [this](bool) {
        if (m_syncing) return;
        commitCurrent();
        updateConditionVisibility();
    });

    connect(m_thermalSpecified, &QCheckBox::toggled, this, [this](bool) {
        if (m_syncing) return;
        commitCurrent();
        updateConditionVisibility();
    });

    for (QLineEdit* le : {m_u, m_v, m_w, m_normalVelocity, m_pressure, m_backflowU,
                          m_backflowV, m_backflowW, m_backflowK, m_backflowOmega,
                          m_intensity, m_viscosityRatio, m_temperature}) {
        connect(le, &QLineEdit::editingFinished, this, [this]() {
            if (!m_syncing) commitCurrent();
        });
    }

    connect(allNoSlip, &QPushButton::clicked, this, [this] { applyToAll(cfd::BCType::WallNoSlip); });
    connect(allSlip, &QPushButton::clicked, this, [this] { applyToAll(cfd::BCType::SlipWall); });
    connect(allSymmetry, &QPushButton::clicked, this, [this] { applyToAll(cfd::BCType::Symmetry); });

    if (!m_bcs.empty()) m_table->setCurrentCell(0, 0);
    uikit::prepareDialog(this, 560, 380);
}

void CfdBoundaryConditionsDialog::applyTableTheme() {
    if (!m_table) return;
    // Explicit selection colors: without this the selected row keeps
    // WindowText (dark) on the dark Highlight background.
    m_table->setStyleSheet(
        "QTableWidget::item:selected {"
        " background: palette(highlight);"
        " color: palette(highlightedText); }");
}

void CfdBoundaryConditionsDialog::buildTable() {
    m_table = new QTableWidget(this);
    m_table->setColumnCount(2);
    m_table->setHorizontalHeaderLabels({"Patch", "Condition"});
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_table->horizontalHeader()->setHighlightSections(false);
    m_table->verticalHeader()->setVisible(false);
    m_table->verticalHeader()->setDefaultSectionSize(24);
    m_table->setShowGrid(false);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setMinimumHeight(120);
    m_table->setRowCount(int(m_bcs.size()));
    applyTableTheme();

    for (int row = 0; row < int(m_bcs.size()); ++row) {
        auto* nameItem = new QTableWidgetItem(QString::fromStdString(m_bcs[row].patchName));
        nameItem->setFlags(nameItem->flags() & ~Qt::ItemIsEditable);
        m_table->setItem(row, 0, nameItem);

        auto* condItem = new QTableWidgetItem;
        condItem->setFlags(condItem->flags() & ~Qt::ItemIsEditable);
        m_table->setItem(row, 1, condItem);
        refreshConditionCell(row);
    }
}

void CfdBoundaryConditionsDialog::buildDetail(QWidget* detail) {
    auto* lay = new QVBoxLayout(detail);
    lay->setContentsMargins(0, 6, 0, 0);
    lay->setSpacing(5);

    m_patchTitle = new QLabel(detail);
    m_patchMeta = uikit::note(QString(), detail);

    auto* headRow = new QHBoxLayout;
    headRow->setSpacing(8);
    headRow->addWidget(m_patchTitle);
    headRow->addWidget(m_patchMeta, 0, Qt::AlignBottom);
    headRow->addStretch(1);
    lay->addLayout(headRow);

    // A labelled row helper: label in a fixed column, control expands.
    const auto addRow = [detail, lay](const QString& label, QWidget* w) {
        auto* row = new QHBoxLayout;
        row->setSpacing(6);
        auto* lbl = new QLabel(label, detail);
        lbl->setMinimumWidth(110);
        row->addWidget(lbl);
        row->addWidget(w, 1);
        lay->addLayout(row);
        return row;
    };

    // ── Condition ──
    m_typeCombo = new QComboBox(detail);
    for (const BcTypeInfo& info : kBcTypes) m_typeCombo->addItem(QString::fromUtf8(info.label));
    addRow("Condition", m_typeCombo);

    // ── Velocity (inlet / moving wall) ──
    m_velocitySection = new QWidget(detail);
    auto* velocityLay = new QVBoxLayout(m_velocitySection);
    velocityLay->setContentsMargins(0, 0, 0, 0);
    velocityLay->setSpacing(5);

    m_velocitySpecCombo = new QComboBox(m_velocitySection);
    m_velocitySpecCombo->addItem("Components");
    m_velocitySpecCombo->addItem("Normal to boundary");
    {
        auto* specRow = new QWidget(m_velocitySection);
        auto* specLay = new QHBoxLayout(specRow);
        specLay->setContentsMargins(0, 0, 0, 0);
        specLay->setSpacing(6);
        auto* lbl = new QLabel("Specification", specRow);
        lbl->setMinimumWidth(110);
        specLay->addWidget(lbl);
        specLay->addWidget(m_velocitySpecCombo, 1);
        velocityLay->addWidget(specRow);
    }

    m_u = numericLine(-1e6, 1e6, 0.0, 4, m_velocitySection);
    m_v = numericLine(-1e6, 1e6, 0.0, 4, m_velocitySection);
    m_w = numericLine(-1e6, 1e6, 0.0, 4, m_velocitySection);
    m_componentsBox = new QWidget(m_velocitySection);
    {
        auto* row = new QHBoxLayout(m_componentsBox);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(6);
        const char* axis[3] = {"U_x", "U_y", "U_z"};
        QLineEdit* edits[3] = {m_u, m_v, m_w};
        auto* lbl = new QLabel("Velocity", m_componentsBox);
        lbl->setMinimumWidth(110);
        row->addWidget(lbl);
        for (int c = 0; c < 3; ++c) {
            row->addWidget(new QLabel(QString::fromUtf8(axis[c]), m_componentsBox));
            row->addWidget(edits[c], 1);
        }
    }
    velocityLay->addWidget(m_componentsBox);

    m_normalBox = new QWidget(m_velocitySection);
    {
        auto* row = new QHBoxLayout(m_normalBox);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(6);
        auto* lbl = new QLabel("Magnitude", m_normalBox);
        lbl->setMinimumWidth(110);
        row->addWidget(lbl);
        m_normalVelocity = numericLine(-1e6, 1e6, 1.0, 4, m_normalBox);
        row->addWidget(m_normalVelocity, 1);
    }
    m_normalBox->setVisible(false);
    velocityLay->addWidget(m_normalBox);

    // Turbulence inlet values (velocity inlet only)
    m_turbulenceBox = new QWidget(m_velocitySection);
    auto* turbLay = new QHBoxLayout(m_turbulenceBox);
    turbLay->setContentsMargins(0, 0, 0, 0);
    turbLay->setSpacing(6);
    {
        auto* lbl = new QLabel("Turbulence", m_turbulenceBox);
        lbl->setMinimumWidth(110);
        turbLay->addWidget(lbl);
        turbLay->addWidget(new QLabel("Intensity (%)", m_turbulenceBox));
        m_intensity = numericLine(0.0, 100.0, 5.0, 2, m_turbulenceBox);
        turbLay->addWidget(m_intensity, 1);
        turbLay->addWidget(new QLabel("Viscosity ratio", m_turbulenceBox));
        m_viscosityRatio = numericLine(-1e6, 1e6, 1.0, 4, m_turbulenceBox);
        turbLay->addWidget(m_viscosityRatio, 1);
    }
    m_turbulenceBox->setVisible(m_turbulenceEnabled);
    velocityLay->addWidget(m_turbulenceBox);
    lay->addWidget(m_velocitySection);

    // ── Pressure & backflow (pressure outlet) ──
    m_pressureSection = new QWidget(detail);
    auto* pressureLay = new QVBoxLayout(m_pressureSection);
    pressureLay->setContentsMargins(0, 0, 0, 0);
    pressureLay->setSpacing(5);

    m_pressure = numericLine(-1e6, 1e6, 0.0, 4, m_pressureSection);
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(6);
        auto* lbl = new QLabel("Static pressure", m_pressureSection);
        lbl->setMinimumWidth(110);
        row->addWidget(lbl);
        row->addWidget(m_pressure, 1);
        pressureLay->addLayout(row);
    }

    m_suppressBackflow = new QCheckBox("Suppress backflow", m_pressureSection);
    pressureLay->addWidget(m_suppressBackflow);

    m_backflowBox = new QWidget(m_pressureSection);
    auto* backflowLay = new QVBoxLayout(m_backflowBox);
    backflowLay->setContentsMargins(0, 0, 0, 0);
    backflowLay->setSpacing(5);

    m_backflowU = numericLine(-1e6, 1e6, 0.0, 4, m_backflowBox);
    m_backflowV = numericLine(-1e6, 1e6, 0.0, 4, m_backflowBox);
    m_backflowW = numericLine(-1e6, 1e6, 0.0, 4, m_backflowBox);
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(6);
        const char* axis[3] = {"U_x", "U_y", "U_z"};
        QLineEdit* edits[3] = {m_backflowU, m_backflowV, m_backflowW};
        auto* lbl = new QLabel("Backflow velocity", m_backflowBox);
        lbl->setMinimumWidth(110);
        row->addWidget(lbl);
        for (int c = 0; c < 3; ++c) {
            row->addWidget(new QLabel(QString::fromUtf8(axis[c]), m_backflowBox));
            row->addWidget(edits[c], 1);
        }
        backflowLay->addLayout(row);
    }

    m_backflowK = numericLine(-1e6, 1e6, 0.0, 4, m_backflowBox);
    m_backflowOmega = numericLine(-1e6, 1e6, 0.0, 4, m_backflowBox);
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(6);
        auto* lbl = new QLabel("Backflow turbulence", m_backflowBox);
        lbl->setMinimumWidth(110);
        row->addWidget(lbl);
        row->addWidget(new QLabel("Turbulent k", m_backflowBox));
        row->addWidget(m_backflowK, 1);
        row->addWidget(new QLabel("Omega", m_backflowBox));
        row->addWidget(m_backflowOmega, 1);
        backflowLay->addLayout(row);
    }
    pressureLay->addWidget(m_backflowBox);
    lay->addWidget(m_pressureSection);

    // ── Temperature (passive energy) ──
    m_thermalSection = new QWidget(detail);
    auto* thermalLay = new QVBoxLayout(m_thermalSection);
    thermalLay->setContentsMargins(0, 0, 0, 0);
    thermalLay->setSpacing(5);
    m_thermalSpecified = new QCheckBox("Prescribed temperature", m_thermalSection);
    thermalLay->addWidget(m_thermalSpecified);
    m_temperature = numericLine(-1e6, 1e6, 300.0, 4, m_thermalSection);
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(6);
        auto* lbl = new QLabel("Temperature", m_thermalSection);
        lbl->setMinimumWidth(110);
        row->addWidget(lbl);
        row->addWidget(m_temperature, 1);
        thermalLay->addLayout(row);
    }
    lay->addWidget(m_thermalSection);

    // ── Explanation for conditions with no parameters ──
    m_hint = uikit::note(QString(), detail);
    lay->addWidget(m_hint);

    lay->addStretch(1);
}

void CfdBoundaryConditionsDialog::selectRow(int row) {
    if (row < 0 || row >= int(m_bcs.size())) return;
    m_current = row;
    loadCurrent();
}

void CfdBoundaryConditionsDialog::loadCurrent() {
    if (m_current < 0 || m_current >= int(m_bcs.size())) return;

    m_syncing = true;
    const cfd::PatchBC& bc = m_bcs[m_current];
    const std::size_t faces = m_current < int(m_faceCounts.size()) ? m_faceCounts[m_current] : 0;

    m_patchTitle->setText(QString::fromStdString(bc.patchName));
    m_patchMeta->setText(QString("· %1 faces").arg(faces));
    m_typeCombo->setCurrentIndex(indexOfType(bc.type));
    setLine(m_u, bc.u);
    setLine(m_v, bc.v);
    setLine(m_w, bc.w);
    m_velocitySpecCombo->setCurrentIndex(
        bc.velocitySpec == cfd::VelocitySpec::Normal ? 1 : 0);
    setLine(m_normalVelocity, bc.normalVelocity);
    setLine(m_pressure, bc.pressure);
    m_suppressBackflow->setChecked(bc.suppressBackflow);
    setLine(m_backflowU, bc.backflowU);
    setLine(m_backflowV, bc.backflowV);
    setLine(m_backflowW, bc.backflowW);
    setLine(m_backflowK, bc.backflowK);
    setLine(m_backflowOmega, bc.backflowOmega);
    setLine(m_intensity, bc.turbulenceIntensity * 100.0);
    setLine(m_viscosityRatio, bc.turbulentViscosityRatio);
    m_thermalSpecified->setChecked(bc.temperature.has_value());
    setLine(m_temperature, bc.temperature.value_or(300.0));
    m_syncing = false;

    updateConditionVisibility();
}

void CfdBoundaryConditionsDialog::commitCurrent() {
    if (m_current < 0 || m_current >= int(m_bcs.size())) return;

    cfd::PatchBC& bc = m_bcs[m_current];
    bc.type = typeAt(m_typeCombo->currentIndex());
    bc.u = lineVal(m_u, 0.0);
    bc.v = lineVal(m_v, 0.0);
    bc.w = lineVal(m_w, 0.0);
    bc.velocitySpec = (m_velocitySpecCombo->currentIndex() == 1)
        ? cfd::VelocitySpec::Normal : cfd::VelocitySpec::Components;
    bc.normalVelocity = lineVal(m_normalVelocity, 1.0);
    bc.pressure = lineVal(m_pressure, 0.0);
    bc.suppressBackflow = m_suppressBackflow->isChecked();
    bc.backflowU = lineVal(m_backflowU, 0.0);
    bc.backflowV = lineVal(m_backflowV, 0.0);
    bc.backflowW = lineVal(m_backflowW, 0.0);
    bc.backflowK = lineVal(m_backflowK, 0.0);
    bc.backflowOmega = lineVal(m_backflowOmega, 0.0);
    bc.turbulenceIntensity = lineVal(m_intensity, 5.0) / 100.0;
    bc.turbulentViscosityRatio = lineVal(m_viscosityRatio, 1.0);
    if (m_thermalSpecified && m_thermalSpecified->isChecked())
        bc.temperature = lineVal(m_temperature, 300.0);
    else
        bc.temperature.reset();
}

void CfdBoundaryConditionsDialog::refreshConditionCell(int row) {
    if (row < 0 || row >= int(m_bcs.size())) return;
    if (QTableWidgetItem* item = m_table->item(row, 1))
        item->setText(labelForType(m_bcs[row].type));
}

void CfdBoundaryConditionsDialog::updateConditionVisibility() {
    const cfd::BCType type = typeAt(m_typeCombo->currentIndex());
    const bool hasVelocity =
        (type == cfd::BCType::VelocityInlet || type == cfd::BCType::MovingWall);
    const bool hasPressure = (type == cfd::BCType::PressureOutlet);

    const bool isVelocityInlet = (type == cfd::BCType::VelocityInlet);
    const bool normalMode = isVelocityInlet && m_velocitySpecCombo->currentIndex() == 1;
    if (QWidget* specRow = m_velocitySpecCombo->parentWidget())
        specRow->setVisible(isVelocityInlet);
    m_componentsBox->setVisible(!normalMode);
    m_normalBox->setVisible(normalMode);

    m_velocitySection->setVisible(hasVelocity);
    m_pressureSection->setVisible(hasPressure);
    if (m_backflowBox) m_backflowBox->setVisible(hasPressure && m_suppressBackflow->isChecked());
    if (m_turbulenceBox) m_turbulenceBox->setVisible(m_turbulenceEnabled && hasVelocity && type == cfd::BCType::VelocityInlet);
    if (m_backflowK) m_backflowK->setEnabled(m_turbulenceEnabled);
    if (m_backflowOmega) m_backflowOmega->setEnabled(m_turbulenceEnabled);

    if (m_thermalSection) m_thermalSection->setVisible(m_energyEnabled);
    if (m_thermalSpecified) {
        const bool inert = (type == cfd::BCType::Symmetry || type == cfd::BCType::Outlet ||
                            type == cfd::BCType::PressureOutlet);
        m_thermalSpecified->setEnabled(!inert);
        m_temperature->setEnabled(!inert && m_thermalSpecified->isChecked());
    }

    const QString hint = QString::fromUtf8(hintForType(type));
    m_hint->setText(hint);
    m_hint->setVisible(!hint.isEmpty());
}

void CfdBoundaryConditionsDialog::applyToAll(cfd::BCType type) {
    for (cfd::PatchBC& bc : m_bcs) bc.type = type;
    for (int row = 0; row < int(m_bcs.size()); ++row) refreshConditionCell(row);
    loadCurrent(); // reflect the new condition for the selected patch
}

void CfdBoundaryConditionsDialog::changeEvent(QEvent* ev) {
    QDialog::changeEvent(ev);
    // palette()-based stylesheets (uikit::note / hline / the table selection
    // rule) cache their resolved colour, so re-apply them when the OS
    // light/dark theme flips while the dialog is open.
    if (ev->type() == QEvent::PaletteChange) {
        applyTableTheme();
        uikit::repolishTheme(this);
    }
}
