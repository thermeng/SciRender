#include "sidebar_page.h"

#include <QFormLayout>
#include <QScrollArea>
#include <QVBoxLayout>

#include "ui/panel_helpers.h"
#include "ui/widgets/wheel_guard.h"

namespace sidebar {

SidebarPage::SidebarPage(RenderSettings* settings, QWidget* parent)
    : QWidget(parent), s(settings) {
    scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->addWidget(scroll);
}

SidebarPage::~SidebarPage() = default;

void SidebarPage::setContent(QWidget* content, bool styled) {
    Q_UNUSED(styled) // normalization/styling are always applied; see header
    if (content) {
        sb::fixLayoutOverflow(content);
        for (QFormLayout* form : content->findChildren<QFormLayout*>())
            sb::configureResponsiveForm(form);
        sb::applyPanelStyling(content);
        uikit::applyTypography(content);
        // Every sidebar page: wheel over a spin/combo field must scroll the
        // page, not silently change the value (the CFD page already did
        // this locally; centrally here covers all pages).
        installWheelGuard(content);
    }
    scroll->setWidget(content);
}

} // namespace sidebar
