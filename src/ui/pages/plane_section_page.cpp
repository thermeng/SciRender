#include "plane_section_page.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSizePolicy>
#include <QStandardItemModel>
#include <QVBoxLayout>
#include <QWidget>

#include <cmath>

#include "ui_plane_section_page.h"
#include "render/settings/render_settings.h"
#include "ui/panel_helpers.h"
#include "ui/uikit.h"

#include <glm/geometric.hpp>

namespace sidebar {
namespace {

QString formatTriplet(const glm::vec3& v) {
    return QString("[%1, %2, %3]").arg(v.x, 0, 'f', 3).arg(v.y, 0, 'f', 3).arg(v.z, 0, 'f', 3);
}

bool parseTriplet(const QString& text, glm::vec3& out) {
    QString cleaned = text;
    cleaned.remove(QRegularExpression(R"([\[\]\s])"));
    const QStringList parts = cleaned.split(',', Qt::SkipEmptyParts);
    if (parts.size() != 3) return false;
    bool okX = false, okY = false, okZ = false;
    const glm::vec3 parsed(parts[0].toFloat(&okX), parts[1].toFloat(&okY), parts[2].toFloat(&okZ));
    if (!okX || !okY || !okZ) return false;
    if (!std::isfinite(parsed.x) || !std::isfinite(parsed.y) || !std::isfinite(parsed.z)) return false;
    out = parsed;
    return true;
}

} // namespace

PlaneSectionPage::PlaneSectionPage(RenderSettings* settings, QWidget* parent)
    : SidebarPage(settings, parent) {
    auto* content = new QWidget;
    Ui::PlaneSectionPage ui;
    ui.setupUi(content);
    sb::fixLayoutOverflow(content);

    auto* s = S();
    m_showCb = ui.showSliceCb;
    m_optionsGroup = ui.optionsGroup;
    m_fallbackLabel = ui.fallbackLabel;

    // Master visibility is a pure UI override: off hides every section, on
    // restores each section's own enabled state. It never touches per-section
    // enabled state (no surprise-toggle).
    m_showCb->setToolTip(
        "Master visibility for all plane sections. Off hides every section; "
        "on restores each section's own enabled state.");

    const bool hasVol = s->hasVolumeData();
    const bool exact = s->hasExactSectionData();
    // Master toggle is synced with RenderSettings; default true means sections
    // are visible unless the user turns them off.
    m_showCb->setEnabled(hasVol && exact);
    m_showCb->setChecked(s->getShowPlaneSections() && hasVol && exact);

    connect(m_showCb, &QCheckBox::toggled, this, [this](bool on) {
        S()->setShowPlaneSections(on);
        refreshDetail();   // re-apply detail enabled state based on master toggle
        refreshStatus();
    });

    auto* optLayout = qobject_cast<QVBoxLayout*>(ui.optionsGroup->layout());

    // Let the options group absorb free space so the list stretches to fill
    // the available page height (same as the Probe page value table).
    if (auto* outerLay = qobject_cast<QVBoxLayout*>(content->layout())) {
        outerLay->setStretchFactor(m_optionsGroup, 1);
    }

    // --- Detail panel ---
    m_detailPanel = new QWidget;
    auto* detailLay = new QVBoxLayout(m_detailPanel);
    detailLay->setContentsMargins(0, 6, 0, 0);
    detailLay->setSpacing(4);

    m_presetCombo = new QComboBox;
    m_presetCombo->addItems({ "X", "Y", "Z", "Custom" });
    sb::addCtlRow(detailLay, "planeDetailPresetLabel", "Preset", m_presetCombo, 1);

    m_originEdit = new QLineEdit;
    m_originEdit->setPlaceholderText("[x, y, z]");
    sb::addCtlRow(detailLay, "planeDetailOriginLabel", "Origin", m_originEdit, 1);

    m_normalEdit = new QLineEdit;
    m_normalEdit->setPlaceholderText("[x, y, z]");
    sb::addCtlRow(detailLay, "planeDetailNormalLabel", "Normal", m_normalEdit, 1);

    m_fieldCombo = new QComboBox;
    m_fieldCombo->setMinimumWidth(0);
    sb::addCtlRow(detailLay, "planeDetailFieldLabel", "Field", m_fieldCombo, 1);

    m_opacitySlider = new QSlider(Qt::Horizontal);
    m_opacitySlider->setRange(0, 100);
    m_opacitySlider->setMinimumWidth(0);
    m_opacityVal = new QLabel("100%");
    m_opacityVal->setMinimumWidth(36);
    m_opacityVal->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto* opRow = new QWidget;
    auto* opLay = new QHBoxLayout(opRow);
    opLay->setContentsMargins(0, 0, 0, 0);
    opLay->setSpacing(4);
    opLay->addWidget(m_opacitySlider, 1);
    opLay->addWidget(m_opacityVal);
    sb::addCtlRow(detailLay, "planeDetailAlphaLabel", "Alpha", opRow, 1);

    m_colorbarCb = new QCheckBox("Show Colorbar");
    detailLay->addWidget(m_colorbarCb);

    m_updateBtn = new QPushButton("Update");
    m_updateBtn->setEnabled(false);
    detailLay->addWidget(m_updateBtn);

    m_statusLabel = uikit::note("");
    m_statusLabel->setVisible(false);
    detailLay->addWidget(m_statusLabel);

    detailLay->addStretch();
    optLayout->addWidget(m_detailPanel);

    // --- Manage list row: label + Add button ---
    auto* manageRow = new QWidget;
    auto* manageLay = new QHBoxLayout(manageRow);
    manageLay->setContentsMargins(0, 0, 0, 0);
    manageLay->setSpacing(6);
    auto* manageLabel = new QLabel("Manage List");
    manageLabel->setObjectName("planeManageLabel");
    manageLay->addWidget(manageLabel, 1);
    m_addBtn = new QPushButton("Add Plane Section");
    manageLay->addWidget(m_addBtn);
    optLayout->addWidget(manageRow);

    // --- List (last so it stretches to fill remaining space) ---
    m_list = new QListWidget;
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    m_list->setMinimumHeight(0);
    m_list->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    m_list->setFrameShape(QFrame::StyledPanel);
    m_list->setLineWidth(1);
    applyListTheme();
    optLayout->addWidget(m_list);
    optLayout->setStretchFactor(m_list, 1);

    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) {
        setSelectedIndex(row);
    });

    // --- Wiring ---
    connect(m_addBtn, &QPushButton::clicked, this, &PlaneSectionPage::addSection);

    connect(m_presetCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int preset) {
        writeDraftFromWidgets();
        if (preset == 0) m_draft.normal = glm::vec3(1.0f, 0.0f, 0.0f);
        else if (preset == 1) m_draft.normal = glm::vec3(0.0f, 1.0f, 0.0f);
        else if (preset == 2) m_draft.normal = glm::vec3(0.0f, 0.0f, 1.0f);
        {
            QSignalBlocker b(*m_normalEdit);
            m_normalEdit->setText(formatTriplet(m_draft.normal));
        }
        m_updateBtn->setEnabled(m_selectedIndex >= 0 && m_dirty && m_inputValid);
        refreshStatus();
    });

    connect(m_originEdit, &QLineEdit::textChanged, this, &PlaneSectionPage::writeDraftFromWidgets);
    connect(m_normalEdit, &QLineEdit::textChanged, this, &PlaneSectionPage::writeDraftFromWidgets);
    connect(m_fieldCombo, &QComboBox::currentTextChanged, this, &PlaneSectionPage::writeDraftFromWidgets);
    connect(m_opacitySlider, &QSlider::valueChanged, this, [this](int v) {
        writeDraftFromWidgets();
        m_opacityVal->setText(QString::number(v) + "%");
    });
    connect(m_colorbarCb, &QCheckBox::toggled, this, &PlaneSectionPage::writeDraftFromWidgets);

    connect(m_updateBtn, &QPushButton::clicked, this, &PlaneSectionPage::commitUpdate);

    connect(s, &RenderSettings::viewChanged, this, [this](ChangeFlags) { syncFromSettings(); });
    connect(s, &RenderSettings::meshLoadStateChanged, this, [this]() { syncFromSettings(); });
    connect(s, &RenderSettings::meshDataUpdated, this, [this]() { syncFromSettings(); });

    setContent(content);
    syncFromSettings();
}

void PlaneSectionPage::setSelectedIndex(int row) {
    if (row == m_selectedIndex) {
        refreshDetail();
        return;
    }
    m_selectedIndex = row;
    refreshSelectionVisuals();
    refreshDetail();
}

void PlaneSectionPage::refreshSelectionVisuals() {
    if (!m_list) return;
    for (int i = 0; i < m_rowWidgets.size(); ++i) {
        auto* row = m_rowWidgets[i];
        const bool sel = i == m_selectedIndex;
        // setItemWidget() means the row widget paints its own selection.
        // AutoFillBackground + palette roles is the Qt-native way; no
        // hardcoded colors, follows OS light/dark theme automatically.
        row->setAutoFillBackground(true);
        row->setBackgroundRole(sel ? QPalette::Highlight : QPalette::Window);
        if (auto* name = row->findChild<QLabel*>()) {
            name->setForegroundRole(sel ? QPalette::HighlightedText : QPalette::WindowText);
        }
    }
    m_list->viewport()->update();
}

void PlaneSectionPage::applyListTheme() {
    if (!m_list) return;
    // No border rule here — the native panel frame (setFrameShape) is what
    // gives the list its visible boundary; a stylesheet border would erase it.
    m_list->setStyleSheet(
        "QListWidget { outline: none; }"
        "QListWidget::item { border: none; padding: 0; }");
}

void PlaneSectionPage::changeEvent(QEvent* ev) {
    QWidget::changeEvent(ev);
    if (ev->type() == QEvent::PaletteChange) applyListTheme();
}

void PlaneSectionPage::rebuildList() {
    auto* s = S();
    if (!m_list || !s) return;

    m_list->blockSignals(true);
    m_list->clear();
    m_rowWidgets.clear();

    const int count = s->planeSectionCount();
    for (int i = 0; i < count; ++i) {
        const PlaneSection& p = s->planeSectionAt(i);

        auto* item = new QListWidgetItem;
        item->setSizeHint(QSize(3, 26));
        m_list->addItem(item);

        QCheckBox* eye = nullptr;
        QPushButton* del = nullptr;
        auto* row = uikit::listRow(QString("Section %1").arg(i + 1), &eye, &del);
        eye->setChecked(p.enabled);
        eye->setToolTip(p.enabled ? "Hide this Plane Section" : "Show this Plane Section");
        eye->setProperty("sectionIndex", i);
        connect(eye, &QCheckBox::toggled, this, [this, eye](bool on) {
            toggleSectionEye(eye->property("sectionIndex").toInt(), on);
        });

        del->setToolTip("Delete this Plane Section");
        del->setProperty("sectionIndex", i);
        connect(del, &QPushButton::clicked, this, [this, del]() {
            deleteSection(del->property("sectionIndex").toInt());
        });

        m_list->setItemWidget(item, row);
        m_rowWidgets.append(row);
    }

    // Restore selection (clamped). No per-section enabled changes here; that
    // happens only via the eye button or the committed draft.
    int target = m_selectedIndex;
    if (target < 0 || target >= count) target = (count > 0) ? 0 : -1;
    m_selectedIndex = target;
    m_list->setCurrentRow(m_selectedIndex); // blocked: no currentRowChanged signal
    m_list->blockSignals(false);

    refreshSelectionVisuals();
    if (m_dirty) refreshStatus();   // keep staged draft untouched
    else refreshDetail();
}

void PlaneSectionPage::writeDraftFromWidgets() {
    if (m_selectedIndex < 0) return;

    glm::vec3 o, n;
    const bool oValid = parseTriplet(m_originEdit->text(), o);
    const bool nValid = parseTriplet(m_normalEdit->text(), n);
    const bool normalNonZero = nValid && glm::length(n) > 1e-6f;
    m_inputValid = oValid && nValid && normalNonZero;

    // Keep previous valid values when input is invalid: never silently commit.
    if (oValid) m_draft.origin = o;
    if (nValid && normalNonZero) m_draft.normal = n;

    m_draft.preset = m_presetCombo->currentIndex();
    m_draft.field = m_fieldCombo->currentText();
    m_draft.opacity = m_opacitySlider->value() / 100.0f;
    m_draft.showColorbar = m_colorbarCb->isChecked();

    m_dirty = true;
    m_updateBtn->setEnabled(m_selectedIndex >= 0 && m_dirty && m_inputValid);
    refreshStatus();
}

void PlaneSectionPage::commitUpdate() {
    if (!m_dirty) return;
    if (m_selectedIndex < 0 || !m_inputValid) return;
    auto* s = S();
    PlaneSection sec;
    sec.enabled = m_draft.enabled;
    sec.preset = m_draft.preset;
    sec.origin = m_draft.origin;
    sec.normal = m_draft.normal;
    sec.field = m_draft.field.toStdString();
    sec.opacity = m_draft.opacity;
    sec.showColorbar = m_draft.showColorbar;
    s->updatePlaneSection(m_selectedIndex, sec);

    m_dirty = false;
    m_inputValid = true;
    m_updateBtn->setEnabled(false);
    m_updateBtn->setText("Update");
    refreshStatus();
}

bool PlaneSectionPage::canManipulateSelectedSection() const {
    auto* s = S();
    if (!s->getShowPlaneSections() || !s->hasVolumeData() || !s->hasExactSectionData()) return false;
    if (m_selectedIndex < 0 || m_selectedIndex >= s->planeSectionCount()) return false;
    return s->planeSectionAt(m_selectedIndex).enabled;
}

void PlaneSectionPage::setManipulatorDraftOriginNormal(int index, const glm::vec3& origin,
                                                       const glm::vec3& normal) {
    if (index != m_selectedIndex || m_selectedIndex < 0) return;
    const bool normalOk = glm::length(normal) > 1e-6f;
    if (!normalOk) return;
    m_draft.origin = origin;
    m_draft.normal = normal;
    m_draft.preset = 3; // Custom
    m_dirty = true;
    m_inputValid = true;
    {
        QSignalBlocker bo(*m_originEdit), bn(*m_normalEdit), bp(*m_presetCombo);
        m_originEdit->setText(formatTriplet(origin));
        m_normalEdit->setText(formatTriplet(normal));
        m_presetCombo->setCurrentIndex(3);
    }
    m_updateBtn->setEnabled(m_selectedIndex >= 0 && m_dirty && m_inputValid);
    refreshStatus();
}

void PlaneSectionPage::commitManipulatorDraft(int index) {
    if (index != m_selectedIndex) return;
    commitUpdate();
}

void PlaneSectionPage::refreshDetail() {
    auto* s = S();
    const bool has = m_selectedIndex >= 0 && m_selectedIndex < s->planeSectionCount();
    setDetailEnabled(has);
    m_statusLabel->setVisible(has);
    if (!has) {
        {
            QSignalBlocker bo(*m_originEdit), bn(*m_normalEdit), bp(*m_presetCombo),
                bf(*m_fieldCombo), bop(*m_opacitySlider), bc(*m_colorbarCb);
            m_originEdit->clear();
            m_normalEdit->clear();
            m_presetCombo->setCurrentIndex(0);
            m_fieldCombo->clear();
            m_fieldCombo->addItems(s->getAvailableScalars());
            m_opacitySlider->setValue(100);
            m_opacityVal->setText("35%");
            m_colorbarCb->setChecked(false);
        }
        m_draft = Draft{};
        m_dirty = false;
        m_inputValid = true;
        m_updateBtn->setEnabled(false);
        m_updateBtn->setText("Update");
        return;
    }

    const PlaneSection& p = s->planeSectionAt(m_selectedIndex);

    // Keep staged edits: if the user has un-committed changes, do not reload
    // from settings (that would discard the draft).
    if (m_dirty) {
        refreshStatus();
        return;
    }

    m_draft.enabled = p.enabled;
    m_draft.preset = p.preset;
    m_draft.origin = p.origin;
    m_draft.normal = p.normal;
    m_draft.field = QString::fromStdString(p.field);
    m_draft.opacity = p.opacity;
    m_draft.showColorbar = p.showColorbar;
    m_inputValid = glm::length(p.normal) > 1e-6f;
    m_dirty = false;

    {
        QSignalBlocker bo(*m_originEdit), bn(*m_normalEdit), bp(*m_presetCombo),
            bf(*m_fieldCombo), bop(*m_opacitySlider), bc(*m_colorbarCb);
        m_originEdit->setText(formatTriplet(p.origin));
        m_normalEdit->setText(formatTriplet(p.normal));
        m_presetCombo->setCurrentIndex(p.preset);
        m_fieldCombo->clear();
        m_fieldCombo->addItems(s->getAvailableScalars());
        const QString cur = QString::fromStdString(p.field);
        int idx = cur.isEmpty() ? -1 : m_fieldCombo->findText(cur);
        m_fieldCombo->setCurrentIndex(idx); // -1 shows empty when field unset
        const int pct = qRound(p.opacity * 100.0f);
        m_opacitySlider->setValue(pct);
        m_opacityVal->setText(QString::number(pct) + "%");
        m_colorbarCb->setChecked(p.showColorbar);
    }

    m_updateBtn->setEnabled(false);
    m_updateBtn->setText("Update");
    refreshStatus();
}

void PlaneSectionPage::refreshStatus() {
    auto* s = S();
    if (!m_statusLabel || m_selectedIndex < 0) {
        m_statusLabel->setVisible(false);
        return;
    }
    const int count = s->planeSectionCount();
    if (m_selectedIndex >= count) {
        m_statusLabel->setVisible(false);
        return;
    }
    const PlaneSection& p = s->planeSectionAt(m_selectedIndex);

    // Show only a minimal visibility status; no technical debug info.
    QString status;
    if (!S()->getShowPlaneSections())
        status = "Hidden: master off";
    else if (!p.enabled)
        status = "Hidden: section off";
    else if (p.opacity <= 0.0f)
        status = "Hidden: alpha 0%";
    else if (!s->hasVolumeData())
        status = "Hidden: no volume";
    else
        status = "Visible";

    m_statusLabel->setText(status);
    m_statusLabel->setVisible(true);
}

void PlaneSectionPage::setDetailEnabled(bool on) {
    // Master toggle gates everything: visible but not usable when off.
    bool effective = on && S()->getShowPlaneSections();
    m_presetCombo->setEnabled(effective);
    m_originEdit->setEnabled(effective);
    m_normalEdit->setEnabled(effective);
    m_fieldCombo->setEnabled(effective);
    m_opacitySlider->setEnabled(effective);
    m_opacityVal->setEnabled(effective);
    m_colorbarCb->setEnabled(effective);
    m_updateBtn->setEnabled(effective && m_dirty && m_inputValid);
}

void PlaneSectionPage::updateFallbackUi() {
    if (!m_fallbackLabel) return;
    auto* s = S();
    const bool meshLoaded = s->getHasMeshLoaded();
    const bool hasVol = s->hasVolumeData();
    const bool exact = s->hasExactSectionData();

    if (!(meshLoaded && !exact)) {
        m_fallbackLabel->setVisible(false);
    } else if (hasVol) {
        m_fallbackLabel->setText(
            "Custom plane orientation requires a 3D volume mesh with unstructured cells. "
            "Axis-aligned slices remain available for this dataset.");
        m_fallbackLabel->setVisible(true);
    } else {
        m_fallbackLabel->setText(
            "Plane sections require a 3D volume mesh with volume cells. "
            "This dataset has no volume cells.");
        m_fallbackLabel->setVisible(true);
    }

    m_addBtn->setEnabled(hasVol && exact && s->getShowPlaneSections());
    if (auto* model = qobject_cast<QStandardItemModel*>(m_presetCombo->model()))
        if (QStandardItem* it = model->item(3))
            it->setEnabled(exact); // Custom preset disabled when ineligible

    // If the selected section uses Custom while it's ineligible, fall back to X
    // so a disabled preset never stays selected.
    const int sel = m_selectedIndex;
    if (sel >= 0 && !exact && m_presetCombo->currentIndex() == 3) {
        QSignalBlocker block(*m_presetCombo);
        m_presetCombo->setCurrentIndex(0);
        PlaneSection sec = s->planeSectionAt(sel);
        sec.preset = 0;
        s->updatePlaneSection(sel, sec);
    }
}

void PlaneSectionPage::syncFromSettings() {
    auto* s = S();
    const bool hasVol = s->hasVolumeData();
    const bool exact = s->hasExactSectionData();

    if (m_showCb) {
        const QSignalBlocker block(*m_showCb);
        m_showCb->setEnabled(hasVol && exact);
        m_showCb->setChecked(s->getShowPlaneSections() && hasVol && exact);
    }
    // Master toggle off: gate the entire page (visible but not usable).
    bool masterOn = s->getShowPlaneSections() && hasVol && exact;
    if (m_optionsGroup) m_optionsGroup->setEnabled(masterOn);
    m_addBtn->setEnabled(masterOn);

    rebuildList();
    updateFallbackUi();

    if (m_selectedIndex >= 0 && !m_dirty)
        refreshDetail();
    else
        refreshStatus();
}

void PlaneSectionPage::addSection() {
    auto* s = S();
    PlaneSection sec;
    const auto scalars = s->getAvailableScalars();
    if (!scalars.isEmpty()) sec.field = scalars.first().toStdString();
    // The new section lands at index planeSectionCount(); rebuildList (run
    // synchronously via viewChanged) restores selection to it. Discard any
    // staged edits of the previously selected section.
    m_selectedIndex = s->planeSectionCount();
    m_dirty = false;
    m_inputValid = true;
    s->addPlaneSection(sec);
}

void PlaneSectionPage::deleteSection(int row) {
    auto* s = S();
    // Discard any staged edits; rebuildList re-selects a remaining row.
    m_dirty = false;
    m_inputValid = true;
    s->removePlaneSection(row); // viewChanged -> syncFromSettings -> rebuildList
}

void PlaneSectionPage::toggleSectionEye(int row, bool on) {
    auto* s = S();
    s->setPlaneSectionEnabled(row, on); // immediate
    if (m_selectedIndex == row) m_draft.enabled = on;
    // visibility change is reflected by rebuildList -> refreshDetail/status
}

} // namespace sidebar
