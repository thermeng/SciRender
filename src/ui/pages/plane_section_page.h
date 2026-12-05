#pragma once

#include <QWidget>
#include <glm/vec3.hpp>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSlider;
class RenderSettings;

#include "sidebar_page.h"
#include "core/plane_geometry.h"
#include "ui/plane_manipulator_target.h"

namespace sidebar {

// Dynamic (N-section) plane editor: a list of sections plus a staged detail
// editor for the selected section. List flow modelled on IsosurfacePage.
// Plane identity is index only; selection is by list index and refreshed on
// add/remove. Detail edits stage in a local draft and commit on Update.
// Hide/unhide and add/remove apply immediately via the settings API.
class PlaneSectionPage final : public SidebarPage, public PlaneManipulatorTarget {
    Q_OBJECT
public:
    explicit PlaneSectionPage(RenderSettings* settings, QWidget* parent = nullptr);

    // PlaneManipulatorTarget: the selected, enabled section is the editable one.
    bool canManipulate() const override;
    PlaneGeometry plane() const override;
    void setDraftPlane(const PlaneGeometry& plane) override;
    void commitPlane() override;

private:
    // Working copy of the selected section's detail values.
    struct Draft {
        bool enabled = true;
        int preset = 0; // 0=X,1=Y,2=Z,3=Custom
        glm::vec3 origin{0.0f, 0.0f, 0.0f};
        glm::vec3 normal{1.0f, 0.0f, 0.0f};
        QString field;
        float opacity = 1.0f;
        bool showColorbar = false;
    };

    // Rebuild the list from the current settings, preserving selection.
    void rebuildList();
    void setSelectedIndex(int row);
    void refreshSelectionVisuals();
    // Populate the detail panel (and draft) for the selected section.
    void refreshDetail();
    // Recompute the muted status line for the selected section.
    void refreshStatus();
    // (Re)apply the native-theme list stylesheet (palette roles).
    void applyListTheme();
    // Read the detail widgets into m_draft.
    void writeDraftFromWidgets();
    // Commit m_draft to the selected section via updatePlaneSection.
    void commitUpdate();
    void addSection();
    void deleteSection(int row);
    void toggleSectionEye(int row, bool on);
    void setDetailEnabled(bool on);
    void updateFallbackUi();
    void syncFromSettings();

    QListWidget* m_list = nullptr;
    QWidget* m_detailPanel = nullptr;
    QLabel* m_statusLabel = nullptr;

    // Row widgets (parallel to list items) used to paint selection state via
    // the dynamic "selected" property.
    QVector<QWidget*> m_rowWidgets;

    QComboBox* m_presetCombo = nullptr;
    QLineEdit* m_originEdit = nullptr;
    QLineEdit* m_normalEdit = nullptr;
    QComboBox* m_fieldCombo = nullptr;
    QSlider* m_opacitySlider = nullptr;
    QLabel* m_opacityVal = nullptr;
    QCheckBox* m_colorbarCb = nullptr;
    QPushButton* m_addBtn = nullptr;
    QPushButton* m_updateBtn = nullptr;

    QCheckBox* m_showCb = nullptr;
    QWidget* m_optionsGroup = nullptr;
    QLabel* m_fallbackLabel = nullptr;

    Draft m_draft{};
    int m_selectedIndex = -1;
    bool m_dirty = false;
    bool m_inputValid = true; // current detail widgets parse + non-zero normal

protected:
    void changeEvent(QEvent* ev) override;
};

} // namespace sidebar
