// Independent shared checks for the responsive inspector scaffolding.
// The all-registered-page rendered sweep is the SciRender render.sidebar_layout
// app test; these checks cover the reusable SidebarPage contract it relies on.

#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSizePolicy>
#include <QSpinBox>
#include <QString>
#include <QVBoxLayout>
#include <QWidget>

#include <iostream>

#include "render/overlays/bbox_ticks.h"
#include "render/settings/render_settings.h"
#include "ui/panel_helpers.h"
#include "ui/pages/sidebar_page.h"
#include "ui/widgets/range_editor.h"

namespace {

int violations = 0;

void report(const QString& check, const QString& detail, int width = 0, int section = -1) {
    std::cout << "page=\"(shared)\" check=\"" << check.toStdString()
              << "\" width=" << width << " detail=\"" << detail.toStdString()
              << "\" section=" << section << "\n";
    ++violations;
}

void check(bool ok, const QString& checkName, const QString& detail) {
    if (!ok) report(checkName, detail);
}

class TestSidebarPage : public sidebar::SidebarPage {
public:
    explicit TestSidebarPage(QWidget* parent = nullptr)
        : sidebar::SidebarPage(nullptr, parent) {}

    void exposeSetContent(QWidget* content, bool styled = true) { setContent(content, styled); }
};

} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);

    // RenderSettings::sidebarWidth original value can be read, changed, restored.
    RenderSettings renderSettings;
    const float originalSidebarWidth = renderSettings.getSidebarWidth();
    renderSettings.setSidebarWidth(originalSidebarWidth + 1.0f);
    check(renderSettings.getSidebarWidth() == originalSidebarWidth + 1.0f,
          QStringLiteral("render.sidebar_page.conditional_visibility_preserved"),
          QStringLiteral("RenderSettings::sidebarWidth setter/getter changed value"));
    renderSettings.setSidebarWidth(originalSidebarWidth);
    check(renderSettings.getSidebarWidth() == originalSidebarWidth,
          QStringLiteral("render.sidebar_page.conditional_visibility_preserved"),
          QStringLiteral("RenderSettings::sidebarWidth original value restoration failed"));

    TestSidebarPage page;
    QScrollArea* scroll = page.findChild<QScrollArea*>();
    check(scroll != nullptr, QStringLiteral("render.sidebar_page.responsive_form"),
          QStringLiteral("SidebarPage must contain a QScrollArea"));
    if (!scroll) return 1;

    check(scroll->widgetResizable(), QStringLiteral("render.sidebar_page.responsive_form"),
          QStringLiteral("QScrollArea::widgetResizable must stay enabled"));
    check(scroll->horizontalScrollBarPolicy() == Qt::ScrollBarAlwaysOff,
          QStringLiteral("render.sidebar_page.responsive_form"),
          QStringLiteral("ordinary pages must disable horizontal scrolling"));
    check(scroll->verticalScrollBarPolicy() == Qt::ScrollBarAsNeeded,
          QStringLiteral("render.sidebar_page.responsive_form"),
          QStringLiteral("vertical scrolling must remain as-needed"));
    check(scroll->frameShape() == QFrame::NoFrame,
          QStringLiteral("render.sidebar_page.shared_margins_spacing"),
          QStringLiteral("scroll area frame must remain disabled"));

    if (QVBoxLayout* rootLayout = qobject_cast<QVBoxLayout*>(page.layout())) {
        const QMargins margins = rootLayout->contentsMargins();
        check(margins == QMargins(0, 0, 0, 0),
              QStringLiteral("render.sidebar_page.shared_margins_spacing"),
              QStringLiteral("page root margins must remain zero"));
        const int originalSpacing = rootLayout->spacing();
        rootLayout->setSpacing(originalSpacing < 0 ? 4 : originalSpacing + 1);
        check(rootLayout->spacing() != originalSpacing,
              QStringLiteral("render.sidebar_page.shared_margins_spacing"),
              QStringLiteral("changed shared spacing must be observed; original=%1 actual=%2").arg(originalSpacing).arg(rootLayout->spacing()));
        rootLayout->setSpacing(originalSpacing);
        check(rootLayout->spacing() == originalSpacing,
              QStringLiteral("render.sidebar_page.shared_margins_spacing"),
              QStringLiteral("changed shared spacing restoration failed; original=%1 actual=%2").arg(originalSpacing).arg(rootLayout->spacing()));
    } else {
        check(false, QStringLiteral("render.sidebar_page.shared_margins_spacing"),
              QStringLiteral("page root must use QVBoxLayout scaffolding"));
    }

    auto* content = new QWidget;
    auto* contentLayout = new QVBoxLayout(content);
    auto* hiddenRow = new QWidget;
    hiddenRow->setVisible(false);
    auto* visibleRow = new QWidget;
    visibleRow->setVisible(true);
    auto* fullWidth = new QWidget;
    fullWidth->setProperty("scirenderFullWidth", true);
    fullWidth->setMinimumWidth(123);
    fullWidth->setMaximumWidth(456);
    contentLayout->addWidget(hiddenRow);
    contentLayout->addWidget(visibleRow);
    contentLayout->addWidget(fullWidth);

    page.exposeSetContent(content);
    QApplication::processEvents();

    check(scroll->widget() == content, QStringLiteral("render.sidebar_page.responsive_form"),
          QStringLiteral("setContent must insert the real content widget"));
    check(hiddenRow->isHidden(), QStringLiteral("render.sidebar_page.conditional_visibility_preserved"),
          QStringLiteral("initially hidden child must stay hidden"));
    check(!visibleRow->isHidden(), QStringLiteral("render.sidebar_page.conditional_visibility_preserved"),
          QStringLiteral("initially visible child must stay visible"));
    check(fullWidth->property("scirenderFullWidth").toBool(),
          QStringLiteral("render.sidebar_full_width.spans_form"),
          QStringLiteral("FullWidth marker must not be cleared"));
    check(fullWidth->minimumWidth() == 123 && fullWidth->maximumWidth() == 456,
          QStringLiteral("render.sidebar_full_width.custom_minimums_preserved"),
          QStringLiteral("FullWidth custom minimum/maximum must not be cleared"));

    // --- Responsive shared rows (Task 3) ---
    {
        QWidget host;
        auto* form = new QFormLayout(&host);
        auto* field = new QComboBox(&host);
        field->addItem(QStringLiteral("velocity-long-name"));
        sb::addCtlRow(form, QStringLiteral("fieldLabel"),
                      QStringLiteral("Velocity field"), field);

        check(form->rowWrapPolicy() == QFormLayout::WrapLongRows,
              QStringLiteral("render.sidebar_page.responsive_form"),
              QStringLiteral("QFormLayout rowWrapPolicy must be WrapLongRows"));
        check(form->fieldGrowthPolicy() == QFormLayout::AllNonFixedFieldsGrow,
              QStringLiteral("render.sidebar_page.responsive_form"),
              QStringLiteral("QFormLayout fieldGrowthPolicy must be AllNonFixedFieldsGrow"));
        check(field->sizePolicy().horizontalPolicy() == QSizePolicy::Expanding,
              QStringLiteral("render.sidebar_page.responsive_form"),
              QStringLiteral("shared row field must expand horizontally"));
        check(field->minimumWidth() == 0 && field->maximumWidth() == QWIDGETSIZE_MAX,
              QStringLiteral("render.sidebar_page.responsive_form"),
              QStringLiteral("shared row field must shrink/grow freely (min=0, max=QWIDGETSIZE_MAX)"));

        QLabel* lbl = host.findChild<QLabel*>(QStringLiteral("fieldLabel"));
        check(lbl != nullptr, QStringLiteral("render.sidebar_page.no_fixed_responsive_label"),
              QStringLiteral("shared row label must exist with its object name"));
        if (lbl) {
            check(lbl->minimumWidth() == 0 && lbl->maximumWidth() == QWIDGETSIZE_MAX,
                  QStringLiteral("render.sidebar_page.no_fixed_responsive_label"),
                  QStringLiteral("responsive label must not keep a fixed width"));
            check(lbl->wordWrap(),
                  QStringLiteral("render.sidebar_page.no_fixed_responsive_label"),
                  QStringLiteral("responsive label must allow word wrap"));
        }

        host.resize(480, 200);
        host.show();
        QApplication::processEvents();
        if (lbl && field->isVisible()) {
            check(lbl->y() == field->y(),
                  QStringLiteral("render.sidebar_page.responsive_form"),
                  QStringLiteral("wide inspector: label and field must share one row (labelY=%1 fieldY=%2 labelX=%3 fieldX=%4 hostW=%5 formMinW=%6 fieldHintW=%7)")
                      .arg(lbl->y()).arg(field->y()).arg(lbl->x()).arg(field->x()).arg(host.width())
                      .arg(form->minimumSize().width()).arg(field->sizeHint().width()));
        }
        host.resize(240, 200);
        QApplication::processEvents();
        const int fieldRight = field->geometry().right();
        const int hostWidth = host.width();
        check(fieldRight < hostWidth && field->width() > 0,
              QStringLiteral("render.sidebar_page.responsive_form"),
              QStringLiteral("narrow inspector: field must render within 240px (right=%1 host=%2)")
                  .arg(fieldRight).arg(hostWidth));
        if (lbl && field->isVisible()) {
            check(lbl->y() < field->y(),
                  QStringLiteral("render.sidebar_page.responsive_form"),
                  QStringLiteral("narrow inspector: label must wrap above the field"));
        }
    }
    {
        // Legacy QVBoxLayout overload must delegate to the same responsive row.
        QWidget host;
        auto* box = new QVBoxLayout(&host);
        auto* field = new QComboBox(&host);
        field->addItem(QStringLiteral("Legacy field"));
        sb::addCtlRow(box, QStringLiteral("legacyLabel"), QStringLiteral("Legacy"), field, 1);

        check(host.findChildren<QHBoxLayout*>().isEmpty(),
              QStringLiteral("render.sidebar_page.responsive_form"),
              QStringLiteral("legacy addCtlRow must not build a raw QHBoxLayout row"));
        QFormLayout* nested = host.findChild<QFormLayout*>();
        check(nested && nested->rowWrapPolicy() == QFormLayout::WrapLongRows
                  && nested->fieldGrowthPolicy() == QFormLayout::AllNonFixedFieldsGrow,
              QStringLiteral("render.sidebar_page.responsive_form"),
              QStringLiteral("legacy addCtlRow must host a responsive QFormLayout"));
        check(field->sizePolicy().horizontalPolicy() == QSizePolicy::Expanding
                  && field->minimumWidth() == 0 && field->maximumWidth() == QWIDGETSIZE_MAX,
              QStringLiteral("render.sidebar_page.responsive_form"),
              QStringLiteral("legacy addCtlRow field must expand/shrink freely"));
        QLabel* lbl = host.findChild<QLabel*>(QStringLiteral("legacyLabel"));
        check(lbl && lbl->wordWrap() && lbl->minimumWidth() == 0
                  && lbl->maximumWidth() == QWIDGETSIZE_MAX,
              QStringLiteral("render.sidebar_page.no_fixed_responsive_label"),
              QStringLiteral("legacy addCtlRow label must wrap without fixed width"));
    }

    // --- Shared kit + SidebarPage ownership (Task 4) ---
    {
        TestSidebarPage kitPage;
        auto* kitContent = new QWidget;
        auto* kitBox = new QVBoxLayout(kitContent);
        auto* spacer = new QWidget;
        kitBox->addWidget(spacer);
        auto* header = new QLabel(QStringLiteral("Shared Section"));
        header->setObjectName(QStringLiteral("sectionHeader"));
        kitBox->addWidget(header);

        auto* kitForm = new QFormLayout;
        kitBox->addLayout(kitForm);

        QComboBox* kitCombo = sb::comboRow(kitForm, QStringLiteral("kitFieldLabel"),
                                           QStringLiteral("Field"), {QStringLiteral("alpha")});
        QSpinBox* kitSpin = sb::spinRow(kitForm, QStringLiteral("kitCountLabel"),
                                        QStringLiteral("Count"));
        QDoubleSpinBox* kitDouble = sb::doubleSpinRow(kitForm, QStringLiteral("kitScaleLabel"),
                                                      QStringLiteral("Scale"));
        QCheckBox* kitCheck = sb::checkRow(kitForm, QStringLiteral("kitEnabledCheck"),
                                           QStringLiteral("Enabled"), true);
        QPushButton* kitButton = sb::buttonRow(kitForm, QStringLiteral("kitActionLabel"),
                                                QStringLiteral("Action"), QStringLiteral("Run"));
        QPushButton* kitColor = sb::colorRow(kitForm, QStringLiteral("kitColorLabel"),
                                             QStringLiteral("Color"), QColor(Qt::red));
        RangeEditor* kitRange = sb::rangeRow(kitForm, QStringLiteral("kitRangeLabel"),
                                             QStringLiteral("Range"));
        QLabel* kitReadOnly = sb::readOnlyRow(kitForm, QStringLiteral("kitStatusLabel"),
                                              QStringLiteral("Status"), QStringLiteral("ready"));
        auto kitSlider = sb::sliderRow(kitForm, QStringLiteral("kitOpacityLabel"),
                                        QStringLiteral("Opacity"), 0.5, 0.0, 1.0, 2, nullptr);
        auto* kitWide = new QWidget;
        kitWide->setMinimumWidth(180);
        sb::addFullWidthRow(kitForm, kitWide);
        auto* kitHidden = new QWidget;
        kitHidden->setVisible(false);
        kitBox->addWidget(kitHidden);

        // Pre-existing violations setContent must normalize automatically.
        kitCombo->setMinimumWidth(180);
        kitCombo->setMaximumWidth(200);
        QLabel* kitLabel = qobject_cast<QLabel*>(kitForm->labelForField(kitCombo));
        if (kitLabel) {
            kitLabel->setMinimumWidth(72);
            kitLabel->setMaximumWidth(72);
        }

        kitPage.exposeSetContent(kitContent);
        QApplication::processEvents();

        check(kitCombo && kitSpin && kitDouble && kitCheck && kitButton && kitColor
                  && kitRange && kitReadOnly && kitSlider.slider && kitSlider.valueLabel,
              QStringLiteral("render.sidebar_page.responsive_form"),
              QStringLiteral("shared kit must create every control type"));
        check(kitSlider.slider->singleStep() == 1,
              QStringLiteral("render.sidebar_page.responsive_form"),
              QStringLiteral("sliderRow default step must be 0.001 (singleStep 1)"));
        {
            auto stepped = sb::sliderRow(kitForm, QStringLiteral("kitSteppedLabel"),
                                         QStringLiteral("Stepped"), 10.0, 0.0, 100.0, 0,
                                         [](double) {}, 1.0);
            check(stepped.slider->singleStep() == 1000,
                  QStringLiteral("render.sidebar_page.responsive_form"),
                  QStringLiteral("sliderRow step 1.0 must map to singleStep 1000, got %1")
                      .arg(stepped.slider->singleStep()));
        }
        check(kitCheck->isChecked(),
              QStringLiteral("render.sidebar_page.responsive_form"),
              QStringLiteral("checkRow must apply initial checked state"));
        check(kitForm->rowWrapPolicy() == QFormLayout::WrapLongRows
                  && kitForm->fieldGrowthPolicy() == QFormLayout::AllNonFixedFieldsGrow,
              QStringLiteral("render.sidebar_page.responsive_form"),
              QStringLiteral("setContent must configure descendant QFormLayouts responsively"));
        check(kitCombo->minimumWidth() == 0 && kitCombo->maximumWidth() == QWIDGETSIZE_MAX,
              QStringLiteral("render.sidebar_page.auto_normalization"),
              QStringLiteral("setContent must auto-normalize combo widths without page help"));
        check(kitLabel && kitLabel->minimumWidth() == 0
                  && kitLabel->maximumWidth() == QWIDGETSIZE_MAX && kitLabel->wordWrap(),
              QStringLiteral("render.sidebar_page.no_fixed_responsive_label"),
              QStringLiteral("setContent must responsively normalize form labels"));
        check(kitWide->property("scirenderFullWidth").toBool(),
              QStringLiteral("render.sidebar_full_width.spans_form"),
              QStringLiteral("addFullWidthRow must mark the widget FullWidth"));
        {
            int row = -1;
            QFormLayout::ItemRole role = QFormLayout::FieldRole;
            kitForm->getWidgetPosition(kitWide, &row, &role);
            check(row >= 0 && role == QFormLayout::SpanningRole,
                  QStringLiteral("render.sidebar_full_width.spans_form"),
                  QStringLiteral("FullWidth widget must span the form"));
        }
        check(kitWide->minimumWidth() == 180,
              QStringLiteral("render.sidebar_full_width.custom_minimums_preserved"),
              QStringLiteral("FullWidth custom minimum must survive normalization"));
        check(kitHidden->isHidden(),
              QStringLiteral("render.sidebar_page.conditional_visibility_preserved"),
              QStringLiteral("setContent normalization must preserve hidden state"));
        bool dividerFound = false;
        for (QFrame* frame : kitContent->findChildren<QFrame*>())
            dividerFound = dividerFound || frame->property("isHeaderDivider").toBool();
        check(dividerFound,
              QStringLiteral("render.sidebar_page.shared_margins_spacing"),
              QStringLiteral("setContent must auto-apply panel styling (header divider)"));

        // Idempotence: re-running setContent keeps the same normalized state.
        kitPage.exposeSetContent(kitContent);
        QApplication::processEvents();
        check(kitForm->rowWrapPolicy() == QFormLayout::WrapLongRows
                  && kitCombo->minimumWidth() == 0 && kitWide->minimumWidth() == 180
                  && kitHidden->isHidden(),
              QStringLiteral("render.sidebar_page.auto_normalization"),
              QStringLiteral("setContent normalization must be idempotent"));

        kitPage.resize(280, 600);
        kitPage.show();
        QApplication::processEvents();
        check(kitCombo->width() > 0 && kitSpin->width() > 0 && kitSlider.slider->width() > 0,
              QStringLiteral("render.sidebar_page.responsive_form"),
              QStringLiteral("synthetic kit page must render controls at narrow width"));
    }

    // --- Sibling single-row forms merge (label alignment, Task 8 follow-up) ---
    {
        TestSidebarPage alignPage;
        auto* alignContent = new QWidget;
        auto* alignBox = new QVBoxLayout(alignContent);
        auto* shortField = new QComboBox(alignContent);
        shortField->addItems({QStringLiteral("Vertex"), QStringLiteral("Cell")});
        auto* longField = new QComboBox(alignContent);
        longField->addItems({QStringLiteral("pressure")});
        sb::addCtlRow(alignBox, QStringLiteral("alignFieldLabel"), QStringLiteral("Field"), shortField, 1);
        sb::addCtlRow(alignBox, QStringLiteral("alignPlacementLabel"), QStringLiteral("Placement"), longField, 1);
        alignPage.exposeSetContent(alignContent);
        alignPage.resize(300, 400);
        alignPage.show();
        QApplication::processEvents();

        const QList<QFormLayout*> forms = alignContent->findChildren<QFormLayout*>();
        check(forms.size() == 1 && forms.first()->rowCount() == 2,
              QStringLiteral("render.sidebar_page.responsive_form"),
              QStringLiteral("consecutive single-row forms must merge into one form (found %1 forms)")
                  .arg(forms.size()));
        if (forms.size() == 1 && forms.first()->rowCount() == 2) {
            QLayoutItem* li0 = forms.first()->itemAt(0, QFormLayout::LabelRole);
            QLayoutItem* li1 = forms.first()->itemAt(1, QFormLayout::LabelRole);
            QLabel* l0 = li0 ? qobject_cast<QLabel*>(li0->widget()) : nullptr;
            QLabel* l1 = li1 ? qobject_cast<QLabel*>(li1->widget()) : nullptr;
            check(l0 && l1 && l0->x() == l1->x(),
                  QStringLiteral("render.sidebar_layout.shared_alignment"),
                  QStringLiteral("merged form labels must share one column x"));
        }
    }

    // Bounding-box cage tick helpers (pure, GL-free).
    {
        using bbox_detail::formatTickValue;
        using bbox_detail::niceTicks;
        const auto ticks010 = niceTicks(0.0, 10.0);
        check(ticks010 == std::vector<double>({0, 2, 4, 6, 8, 10}),
              QStringLiteral("render.bbox_ticks.nice_step"),
              QStringLiteral("niceTicks(0,10) must be {0,2,4,6,8,10}"));
        const auto ticksHalf = niceTicks(-0.5, 0.5);
        bool halfOk = ticksHalf.size() == 5;
        if (halfOk) {
            for (std::size_t i = 1; i < ticksHalf.size(); ++i)
                halfOk = halfOk && std::abs((ticksHalf[i] - ticksHalf[i - 1]) - 0.2) < 1e-9;
            halfOk = halfOk && std::abs(ticksHalf.front() + 0.4) < 1e-9
                     && std::abs(ticksHalf.back() - 0.4) < 1e-9;
        }
        check(halfOk, QStringLiteral("render.bbox_ticks.nice_step"),
              QStringLiteral("niceTicks(-0.5,0.5) must step 0.2 across the range"));
        check(niceTicks(3.0, 3.0) == std::vector<double>({3.0}),
              QStringLiteral("render.bbox_ticks.flat_axis"),
              QStringLiteral("niceTicks(3,3) must be the single tick {3}"));
        check(niceTicks(5.0, 1.0).empty(), QStringLiteral("render.bbox_ticks.inverted"),
              QStringLiteral("niceTicks(5,1) must be empty"));
        check(formatTickValue(-0.0) == "0", QStringLiteral("render.bbox_ticks.format"),
              QStringLiteral("formatTickValue(-0) must be \"0\""));
        check(formatTickValue(2.5000001) == "2.5", QStringLiteral("render.bbox_ticks.format"),
              QStringLiteral("formatTickValue(2.5000001) must trim to \"2.5\""));
        check(formatTickValue(0.00012) == "0.00012", QStringLiteral("render.bbox_ticks.format"),
              QStringLiteral("formatTickValue(0.00012) must not use exponent notation"));
        check(formatTickValue(-456.7) == "-456.7", QStringLiteral("render.bbox_ticks.format"),
              QStringLiteral("formatTickValue(-456.7) must be \"-456.7\""));
    }

    std::cout << "render.sidebar_page shared checks run; violations=" << violations << "\n";
    return violations == 0 ? 0 : 1;
}
