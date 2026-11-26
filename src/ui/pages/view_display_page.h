#pragma once

#include "sidebar_page.h"

class QColorDialog;
class QCheckBox;
class QComboBox;

namespace sidebar {

// View & Display section page. Syncs itself from RenderSettings::viewChanged so
// toolbar toggles and keyboard shortcuts stay mirrored here.
class ViewDisplayPage : public SidebarPage {
    Q_OBJECT
public:
    explicit ViewDisplayPage(RenderSettings* settings, QWidget* parent = nullptr);

private:
    void syncPage();

    QCheckBox* m_defectsCb = nullptr;
    QCheckBox* m_gizmoCb = nullptr;
    QCheckBox* m_gizmoShowNegativeCb = nullptr;
    QComboBox* m_gizmoSizeCombo = nullptr;
    QComboBox* m_gizmoCornerCombo = nullptr;
    QCheckBox* m_fpsCb = nullptr;

};

} // namespace sidebar
