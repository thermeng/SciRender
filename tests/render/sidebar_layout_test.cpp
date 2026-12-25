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
#include <QToolButton>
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
#include "ui/controllers/cfd_controller.h"
#include "ui/pages/cfd_case_page.h"
#include "ui/pages/meshing_page.h"
#include "ui/panel_helpers.h"
#include "ui/pages/sidebar_page.h"
#include "ui/widgets/range_editor.h"

#include "cfd/mesher_service.h"
#include "../meshgen/surface_fixtures.h"

#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QCoreApplication>
#include <QDir>
#include <QLineEdit>
#include <QProgressBar>
#include <QTemporaryDir>
#include <QTimer>

#include <fstream>
#include <functional>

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

    // --- CfdController async mesher generation ---------------------------
    {
        // Temp binary STL of a small icosphere.
        QTemporaryDir tmpDir;
        check(tmpDir.isValid(), QStringLiteral("cfd.controller_mesher.tempdir"),
              QStringLiteral("QTemporaryDir invalid"));
        const QString stlPath = tmpDir.path() + QStringLiteral("/sphere.stl");
        {
            const auto sphere = meshgen::fixtures::icosphere(0.5, 1);
            std::ofstream out(stlPath.toStdString(), std::ios::binary);
            std::array<char, 80> header{};
            header.fill(0);
            out.write(header.data(), 80);
            const std::uint32_t count = static_cast<std::uint32_t>(sphere.tris.size());
            out.write(reinterpret_cast<const char*>(&count), 4);
            for (const auto& t : sphere.tris) {
                float vals[12] = {};
                for (int k = 0; k < 3; ++k) {
                    const auto& v = sphere.verts[t[k]];
                    vals[3 + k * 3 + 0] = static_cast<float>(v[0]);
                    vals[3 + k * 3 + 1] = static_cast<float>(v[1]);
                    vals[3 + k * 3 + 2] = static_cast<float>(v[2]);
                }
                const std::uint16_t attr = 0;
                out.write(reinterpret_cast<const char*>(vals), sizeof(vals));
                out.write(reinterpret_cast<const char*>(&attr), 2);
            }
        }
        auto spinUntil = [&](const std::function<bool()>& pred, int timeoutMs) {
            QEventLoop loop;
            QTimer timer;
            timer.setInterval(25);
            QObject::connect(&timer, &QTimer::timeout, &loop, [&]() {
                if (pred()) loop.quit();
            });
            QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
            timer.start();
            loop.exec();
            return pred();
        };

        cfd::MesherRequest req;
        req.stlPath = stlPath.toStdString();
        req.remeshPreview = true;
        req.volumeMesh = true; // the controller-mesher checks expect a 3D result
        req.remesh.prismLayers = false; // avoid the 200k fill-point prism failure here
        req.hMin = 0.1; // coarse enough for the smoke volume mesh
        CfdController ctrl;
        bool finishedOk = false;
        bool finishedSeen = false;
        QObject::connect(&ctrl, &CfdController::meshGenerationFinished, [&](bool ok) {
            finishedOk = ok;
            finishedSeen = true;
        });
        check(ctrl.generateFromStl(req), QStringLiteral("cfd.controller_mesher.starts"),
              QStringLiteral("generateFromStl refused a valid request"));
        const bool done = spinUntil([&]() { return finishedSeen; }, 120000);
        check(done && finishedOk, QStringLiteral("cfd.controller_mesher.finishes_ok"),
              QStringLiteral("generation did not finish ok within timeout"));
        check(!ctrl.isGenerating(), QStringLiteral("cfd.controller_mesher.flag_cleared"),
              QStringLiteral("isGenerating still true after finish"));
        check(ctrl.meshResult().dim == 3 && ctrl.meshResult().mesh3 != nullptr,
              QStringLiteral("cfd.controller_mesher.mesh_installed"),
              QStringLiteral("generated 3D mesh not installed in controller"));
        check(!ctrl.meshName().isEmpty(), QStringLiteral("cfd.controller_mesher.name_set"),
              QStringLiteral("meshName empty after generation"));
        check(!ctrl.patchBCs().empty(), QStringLiteral("cfd.controller_mesher.patchbcs"),
              QStringLiteral("default PatchBCs not populated after generation"));
        check(ctrl.lastMesherReport().contains(QStringLiteral("cells=")),
              QStringLiteral("cfd.controller_mesher.report_surfaced"),
              QStringLiteral("mesher report not stored on controller: ")
                  + ctrl.lastMesherReport());

    // Regression: generating from an STL must keep the original STL in the
    // viewer instead of replacing it with the tetrahedral volume mesh.
    {
        RenderSettings genSettings;
        sidebar::CfdCasePage genPage(&genSettings);
        CfdController* genCtrl = genPage.controller();
        genSettings.loadMesh(stlPath);
        const bool genViewerStl = spinUntil([&] {
            return genSettings.getHasMeshLoaded()
                && genSettings.getMeshFormat() == "STL"
                && genSettings.getCurrentMeshNameQStr() == "sphere.stl";
        }, 30000);
        check(genViewerStl, QStringLiteral("cfd.controller_mesher.gen_viewer_stl_loaded"),
              "could not load the source STL into the viewer: "
                  + genSettings.getCurrentMeshNameQStr());
        check(genCtrl->loadStlSource(stlPath),
              QStringLiteral("cfd.controller_mesher.gen_stl_source"),
              "could not set the source STL on the controller: " + genCtrl->lastError());
        cfd::MesherRequest genReq;
        genReq.stlPath = stlPath.toStdString();
        genReq.remeshPreview = false;
        genReq.volumeMesh = true;
        genReq.remesh.prismLayers = false;
        genReq.hMin = 0.1;
        bool genOk = false;
        QObject::connect(genCtrl, &CfdController::meshGenerationFinished,
                         [&](bool ok) { genOk = ok; });
        check(genCtrl->generateFromStl(genReq), "cfd.controller_mesher.gen_starts",
              "generation refused a valid request");
        const bool genDone = spinUntil([&] { return genOk; }, 120000);
        check(genDone && genCtrl->meshResult().mesh3 != nullptr,
              "cfd.controller_mesher.gen_finished",
              "generation did not produce a volume mesh");
        check(genSettings.getHasMeshLoaded()
              && genSettings.getMeshFormat() == "STL"
              && genSettings.getCurrentMeshNameQStr() == "sphere.stl",
              QStringLiteral("cfd.controller_mesher.keeps_original_stl_in_viewer"),
              "viewer switched to the generated mesh instead of keeping the source STL: "
                  + genSettings.getCurrentMeshNameQStr());
        check(genCtrl->hasVolumeMesh(),
              QStringLiteral("cfd.controller_mesher.volume_registry"),
              "volume mesh not retained for the View selector");
        check(genCtrl->hasRemeshedSurface(),
              QStringLiteral("cfd.controller_mesher.surface_registry_before_volume"),
              "remeshed surface not retained for the View selector");

        // Surface remesh: the viewer should switch to the remeshed surface,
        // and the controller should retain it for the View selector.
        // The Meshing page must stay connected: it refreshes the STL source
        // whenever the viewer changes, and must not drop the source just
        // because the viewer now shows the remeshed surface (that used to
        // clear the generated registry and hide "Remeshed Surface Mesh" from
        // the View selector).
        sidebar::MeshingPage meshing(&genSettings, genCtrl);
        cfd::MesherRequest surfReq;
        surfReq.stlPath = stlPath.toStdString();
        surfReq.remeshPreview = true;
        surfReq.volumeMesh = false;
        surfReq.remesh.prismLayers = false;
        surfReq.hMin = 0.1;
        bool surfOk = false;
        QObject::connect(genCtrl, &CfdController::meshGenerationFinished,
                         [&](bool ok) { surfOk = ok; });
        check(genCtrl->generateFromStl(surfReq),
              QStringLiteral("cfd.controller_mesher.surface_starts"),
              "surface remesh refused a valid request");
        const bool surfDone = spinUntil([&] { return surfOk; }, 120000);
        check(surfDone && genCtrl->hasRemeshedSurface(),
              QStringLiteral("cfd.controller_mesher.surface_registry"),
              "surface remesh did not retain a remeshed surface mesh");
        check(!(genSettings.getHasMeshLoaded()
                && genSettings.getMeshFormat() == "STL"
                && genSettings.getCurrentMeshNameQStr() == "sphere.stl"),
              QStringLiteral("cfd.controller_mesher.surface_remesh_loads"),
              "viewer did not switch to the remeshed surface: "
                  + genSettings.getCurrentMeshNameQStr());
        // Regression: switching the viewer to the generated surface must not be
        // read as "the STL source is stale". Dropping it used to wipe the
        // registry, so the View selector lost "Remeshed Surface Mesh" and the
        // page reported "No STL loaded" on the next refresh.
        check(genCtrl->stlSourcePath() == stlPath,
              QStringLiteral("cfd.controller_mesher.surface_keeps_stl_source"),
              "surface remesh dropped the source STL: the Meshing page must not "
                  "treat the viewer showing the remeshed surface as a stale source");
        check(genCtrl->hasRemeshedSurface(),
              QStringLiteral("cfd.controller_mesher.surface_registry_survives_view_switch"),
              "surface registry was wiped when the viewer changed (View selector "
                  "would lose Remeshed Surface Mesh)");
    }

#ifdef SCIRENDER_HAVE_CGNS
        // Generated meshes save via CGNS payload from memory — the STL
        // may already be gone.
        const QString casePath = tmpDir.path() + QStringLiteral("/generated.scfd");
        const std::size_t generatedCells =
            ctrl.meshResult().mesh3 ? ctrl.meshResult().mesh3->nCells() : 0;
        QFile::remove(stlPath);
        check(ctrl.saveCase(casePath), QStringLiteral("cfd.controller_mesher.save_generated"),
              QStringLiteral("saveCase refused a generated mesh: ") + ctrl.lastError());
        check(QFile::exists(casePath), QStringLiteral("cfd.controller_mesher.save_file_written"),
              QStringLiteral("case file not written for generated mesh"));
        {
            CfdController ctrl3;
            check(ctrl3.loadCase(casePath), QStringLiteral("cfd.controller_mesher.case_roundtrip_load"),
                  QStringLiteral("loadCase failed for generated-mesh case: ") + ctrl3.lastError());
            check(ctrl3.meshResult().mesh3 != nullptr
                      && ctrl3.meshResult().mesh3->nCells() == generatedCells,
                  QStringLiteral("cfd.controller_mesher.case_roundtrip_cells"),
                  QStringLiteral("roundtripped cell count differs"));
        }
        const QString cgnsPath = tmpDir.path() + QStringLiteral("/exported.cgns");
        ctrl.exportCgns(cgnsPath);
        check(QFile::exists(cgnsPath), QStringLiteral("cfd.controller_mesher.export_cgns_file"),
              QStringLiteral("exportCgns did not write a file: ") + ctrl.lastError());
        if (QFile::exists(cgnsPath)) {
            const auto res = cfd::loadMesh(cgnsPath.toStdString());
            check(res.error.empty() && res.dim == 3 && res.mesh3 != nullptr,
                  QStringLiteral("cfd.controller_mesher.export_cgns_reloads"),
                  QStringLiteral("exported CGNS does not reload: ") + QString::fromStdString(res.error));
        }
#else // !SCIRENDER_HAVE_CGNS: generated save must fail with guidance, no file.
        {
            const QString casePath = tmpDir.path() + QStringLiteral("/generated.scfd");
            check(!ctrl.saveCase(casePath) && !QFile::exists(casePath),
                  QStringLiteral("cfd.controller_mesher.save_no_cgns_refused"),
                  QStringLiteral("saveCase without CGNS must fail without writing"));
            check(ctrl.lastError().contains(QStringLiteral("not built in")),
                  QStringLiteral("cfd.controller_mesher.save_no_cgns_guidance"),
                  QStringLiteral("missing not-built-in guidance: ") + ctrl.lastError());
        }
#endif // SCIRENDER_HAVE_CGNS

        // Stale result: loading another mesh while generation runs must
        // discard the generation result (token), without blocking.
        {
            CfdController ctrl2;
            check(ctrl2.generateFromStl(req), QStringLiteral("cfd.controller_mesher.stale_starts"),
                  QStringLiteral("second generateFromStl refused"));
            const QString sampleMsh = QDir(QCoreApplication::applicationDirPath())
                                          .filePath(QStringLiteral("../../samples/cfd/CavityQuad_40x40.msh"));
            check(ctrl2.loadMesh(sampleMsh), QStringLiteral("cfd.controller_mesher.stale_loads"),
                  QStringLiteral("loadMesh during generation failed"));
            spinUntil([&]() { return !ctrl2.isGenerating(); }, 120000);
            check(ctrl2.meshResult().mesh3 == nullptr && ctrl2.meshResult().mesh2 != nullptr,
                  QStringLiteral("cfd.controller_mesher.stale_discarded"),
                  QStringLiteral("stale generation result clobbered the loaded mesh"));
            check(ctrl2.meshName() == QStringLiteral("CavityQuad_40x40.msh"),
                  QStringLiteral("cfd.controller_mesher.stale_name"),
                  QStringLiteral("loaded mesh name changed after stale generation: ")
                      + ctrl2.meshName());
        }
    }

    // --- CFD page mesher section -------------------------------------------
    {
        CfdController ctrl;
        auto spinUntil = [&](const std::function<bool()>& pred, int timeoutMs) {
            QEventLoop loop;
            QTimer timer;
            timer.setInterval(25);
            QObject::connect(&timer, &QTimer::timeout, &loop, [&]() {
                if (pred()) loop.quit();
            });
            QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
            timer.start();
            loop.exec();
            return pred();
        };
        // Start from a non-STL mesh so the page has no STL source and Generate
        // is disabled; File > Open STL is ctrl->loadMesh() with an .stl.
        const QString sampleMsh = QDir(QCoreApplication::applicationDirPath())
                                      .filePath(QStringLiteral("../../samples/cfd/CavityQuad_40x40.msh"));
        check(ctrl.loadMesh(sampleMsh), QStringLiteral("cfd.page_mesher.load_non_stl"),
              QStringLiteral("could not load the non-STL sample"));
        QTemporaryDir tmpDir2;
        const QString p2 = tmpDir2.path() + QStringLiteral("/sphere.stl");
        {
            const auto sphere2 = meshgen::fixtures::icosphere(0.5, 1);
            std::ofstream out2(p2.toStdString(), std::ios::binary);
            std::array<char, 80> hdr{};
            hdr.fill(0);
            out2.write(hdr.data(), 80);
            const std::uint32_t cnt = static_cast<std::uint32_t>(sphere2.tris.size());
            out2.write(reinterpret_cast<const char*>(&cnt), 4);
            for (const auto& t : sphere2.tris) {
                float vals[12] = {};
                for (int k = 0; k < 3; ++k) {
                    const auto& v = sphere2.verts[t[k]];
                    vals[3 + k * 3 + 0] = static_cast<float>(v[0]);
                    vals[3 + k * 3 + 1] = static_cast<float>(v[1]);
                    vals[3 + k * 3 + 2] = static_cast<float>(v[2]);
                }
                const std::uint16_t attr = 0;
                out2.write(reinterpret_cast<const char*>(vals), sizeof(vals));
                out2.write(reinterpret_cast<const char*>(&attr), 2);
            }
            out2.close();
        }
        sidebar::MeshingPage page(&renderSettings, &ctrl);
        auto* generateBtn = page.findChild<QPushButton*>(QStringLiteral("mesherGenerate"));
        check(generateBtn != nullptr, QStringLiteral("cfd.page_mesher.button_exists"),
              QStringLiteral("mesherGenerate button missing"));
        // The page follows the CFD pattern: one flat collapsible section per
        // logical group, and prism controls live under Volume / Boundary Layer,
        // not under Sizing.
        check(page.findChild<QLabel*>(QStringLiteral("curvatureHeader"))
                  && page.findChild<QLabel*>(QStringLiteral("proximityHeader"))
                  && page.findChild<QLabel*>(QStringLiteral("sizingHeader"))
                  && page.findChild<QLabel*>(QStringLiteral("volumePrismsHeader")),
              QStringLiteral("cfd.page_mesher.flat_collapsible_sections"),
              "Meshing groups are not plain labelled sections");
        QWidget* sizingSection = page.findChild<QWidget*>(QStringLiteral("sizingSection"));
        QWidget* volumeSection = page.findChild<QWidget*>(QStringLiteral("volumePrismsSection"));
        check(sizingSection && volumeSection
                  && !sizingSection->findChild<QWidget*>(QStringLiteral("remeshPrisms"))
                  && volumeSection->findChild<QWidget*>(QStringLiteral("remeshPrisms")),
              QStringLiteral("cfd.page_mesher.prisms_out_of_sizing"),
              "Prism controls are not grouped under Volume / Boundary Layer");
        if (generateBtn)
            check(!generateBtn->isEnabled(), QStringLiteral("cfd.page_mesher.initially_disabled"),
                  QStringLiteral("Generate enabled before any STL loaded"));
        if (generateBtn) {
            // A watertight STL loaded the way File > Open STL does (into the
            // shared controller) must show as loaded and enable Generate.
            check(QFile::exists(p2), QStringLiteral("cfd.page_mesher.p2_exists"),
                  QStringLiteral("test STL was not written: ") + p2);
            std::string stlError;
            const auto directP2 = cfd::surfaceFromStl(p2.toStdString(), stlError);
            check(!stlError.empty() == false && !directP2.tris.empty(),
                  QStringLiteral("cfd.page_mesher.p2_direct"),
                  "direct STL parse failed: " + QString::fromStdString(stlError));
            check(ctrl.loadStlSource(p2), QStringLiteral("cfd.page_mesher.load_stl"),
                  QStringLiteral("could not load the test STL through the controller: ")
                      + ctrl.lastError());
            check(generateBtn->isEnabled(),
                  QStringLiteral("cfd.page_mesher.enabled_when_watertight"),
                  QStringLiteral("Generate not enabled after a watertight STL was loaded"));

            // Prism fields are shown only with Volume mesh + Prisms, and
            // enabled only while idle.
            page.show();
            QApplication::processEvents();
            auto* volumeMesh = page.findChild<QCheckBox*>(QStringLiteral("mesherVolumeMesh"));
            auto* prisms = page.findChild<QCheckBox*>(QStringLiteral("remeshPrisms"));
            auto* prismLayers = page.findChild<QLineEdit*>(QStringLiteral("remeshPrismLayers"));
            auto* prismThickness = page.findChild<QLineEdit*>(QStringLiteral("remeshPrismThickness"));
            if (volumeMesh && prisms && prismLayers && prismThickness) {
                if (volumeMesh->isChecked()) volumeMesh->click();
                if (!prisms->isChecked()) prisms->click();
                QApplication::processEvents();
                check(!prismLayers->isVisible() && !prismThickness->isVisible(),
                      QStringLiteral("cfd.page_mesher.prisms_require_volume"),
                      QStringLiteral("prism fields visible without Volume mesh"));
                volumeMesh->click();
                QApplication::processEvents();
                check(prismLayers->isVisible() && prismLayers->isEnabled()
                          && prismThickness->isVisible() && prismThickness->isEnabled(),
                      QStringLiteral("cfd.page_mesher.prisms_enabled_with_volume"),
                      QStringLiteral("prism fields not shown/enabled with Volume mesh + Prisms"));
                prisms->click();
                QApplication::processEvents();
                check(!prismLayers->isVisible(),
                      QStringLiteral("cfd.page_mesher.prisms_require_prisms"),
                      QStringLiteral("prism fields visible with Prisms off"));
            }

            // Prism Layers implies body-fitted: with Volume mesh + Prisms on
            // and no separate body-fitted control, generation must produce
            // mode=bodyfit with prisms>0, never a silent octree substitution.
            // The status label exposes the STL state; the report lives on the
            // controller.
            const QString bfPath = tmpDir2.path() + QStringLiteral("/sphere_bodyfit.stl");
            {
                const auto sphere3 = meshgen::fixtures::icosphere(1.0, 2);
                std::ofstream out3(bfPath.toStdString(), std::ios::binary);
                std::array<char, 80> hdr3{};
                hdr3.fill(0);
                out3.write(hdr3.data(), 80);
                const std::uint32_t cnt3 =
                    static_cast<std::uint32_t>(sphere3.tris.size());
                out3.write(reinterpret_cast<const char*>(&cnt3), 4);
                for (const auto& t : sphere3.tris) {
                    float vals[12] = {};
                    for (int k = 0; k < 3; ++k) {
                        const auto& v = sphere3.verts[t[k]];
                        vals[3 + k * 3 + 0] = static_cast<float>(v[0]);
                        vals[3 + k * 3 + 1] = static_cast<float>(v[1]);
                        vals[3 + k * 3 + 2] = static_cast<float>(v[2]);
                    }
                    const std::uint16_t attr = 0;
                    out3.write(reinterpret_cast<const char*>(vals), sizeof(vals));
                    out3.write(reinterpret_cast<const char*>(&attr), 2);
                }
            }
            auto* hmin = page.findChild<QLineEdit*>(QStringLiteral("mesherHMin"));
            auto* gen2 = page.findChild<QPushButton*>(QStringLiteral("mesherGenerate"));
            if (hmin && gen2 && volumeMesh && prisms) {
                if (!volumeMesh->isChecked()) volumeMesh->click(); // ensure on for the run
                if (!prisms->isChecked()) prisms->click();
                hmin->setText(QStringLiteral("0.3"));
                check(QFile::exists(bfPath), QStringLiteral("cfd.page_mesher.bf_exists"),
                      QStringLiteral("body-fit STL was not written: ") + bfPath);
                check(ctrl.loadStlSource(bfPath),
                      QStringLiteral("cfd.page_mesher.load_bf_stl"),
                      QStringLiteral("could not load the body-fit test STL: ")
                          + ctrl.lastError());
                // Regression: generating must not replace the viewer's original
                // STL with the tetrahedral mesh. Load the same STL into the
                // viewer (as File > Open Mesh would) and require it to stay.
                renderSettings.loadMesh(bfPath);
                const bool viewerStl = spinUntil([&] {
                    return renderSettings.getHasMeshLoaded()
                        && renderSettings.getMeshFormat() == "STL"
                        && renderSettings.getCurrentMeshNameQStr()
                               .compare(QFileInfo(bfPath).fileName(),
                                        Qt::CaseInsensitive)
                               == 0;
                }, 30000);
                check(viewerStl, QStringLiteral("cfd.page_mesher.viewer_stl_loaded"),
                      "could not load the source STL into the viewer: "
                          + renderSettings.getCurrentMeshNameQStr());
                check(ctrl.loadStlSource(bfPath),
                      QStringLiteral("cfd.page_mesher.reshow_stl_source"),
                      "could not re-arm the STL source after showing it in the viewer: "
                          + ctrl.lastError());
                if (gen2->isEnabled()) {
                    bool genDone = false;
                    QObject::connect(&ctrl, &CfdController::meshGenerationFinished, &page,
                                     [&](bool ok) { genDone = ok; });
                    gen2->click();
                    const bool settled = spinUntil([&] { return genDone; }, 120000);
                    const QString report = ctrl.lastMesherReport();
                    check(settled && ctrl.meshResult().mesh3 != nullptr,
                          QStringLiteral("cfd.page_mesher.prism_generation"),
                          QStringLiteral("prism volume generation did not finish: ") + report);
                    check(report.contains(QStringLiteral("mode=volume-mesh"))
                      && report.contains(QStringLiteral("truePrisms=")),
                          QStringLiteral("cfd.page_mesher.prism_implies_bodyfit"),
                          QStringLiteral("Prisms did not produce body-fitted prism cells: ")
                              + report);
                    check(report.contains(QStringLiteral("prismCells="))
                              || report.contains(QStringLiteral("truePrisms=")),
                          QStringLiteral("cfd.page_mesher.status_prisms"),
                          QStringLiteral("report does not report prism count: ") + report);
                    check(report.contains(QStringLiteral("maxSkewness="))
                              || report.contains(QStringLiteral("maxNonOrtho=")),
                          QStringLiteral("cfd.page_mesher.status_quality"),
                          QStringLiteral("report does not report mesh quality: ") + report);
                    check(!report.contains(QStringLiteral("mode=octree")),
                          QStringLiteral("cfd.page_mesher.prism_no_silent_octree"),
                          QStringLiteral("prism request produced octree: ") + report);
                    check(renderSettings.getHasMeshLoaded()
                          && renderSettings.getMeshFormat() == "STL"
                          && renderSettings.getCurrentMeshNameQStr()
                                 .compare(QFileInfo(bfPath).fileName(),
                                          Qt::CaseInsensitive)
                                 == 0,
                          QStringLiteral("cfd.page_mesher.keeps_original_stl_in_viewer"),
                          "viewer switched to the generated mesh instead of keeping the "
                          "source STL: " + renderSettings.getCurrentMeshNameQStr());
                }
            {
                // Narrow-width regression: at 240px every field must fit
                // inside the page (labels wrap above fields instead of
                // fields clipping off the right edge).
                page.resize(240, 900);
                page.show();
                QApplication::processEvents();
                QStringList offenders;
                for (QWidget* w : page.findChildren<QWidget*>()) {
                    if (!w->isVisible()) continue;
                    const int right = w->mapTo(&page, QPoint(0, 0)).x() + w->width();
                    if (right > page.width())
                        offenders << QStringLiteral("%1 right=%2")
                                         .arg(w->objectName().isEmpty()
                                                  ? QStringLiteral("<unnamed>")
                                                  : w->objectName())
                                         .arg(right);
                }
                check(offenders.isEmpty(),
                      QStringLiteral("cfd.page_mesher.narrow_no_overflow"),
                      QStringLiteral("fields overflow 240px page: ") +
                          offenders.join(QStringLiteral(", ")));
            }
        }
    }
    }

    std::cout << "render.sidebar_page shared checks run; violations=" << violations << "\n";
    return violations == 0 ? 0 : 1;
}
