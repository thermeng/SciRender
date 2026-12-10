// Rendered layout contract sweep for every registered sidebar page.
// This file intentionally reports violations; it does not repair layouts.

#include "main_window.h"

#include <QApplication>
#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMap>
#include <QMargins>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QString>
#include <QStringList>
#include <QTextStream>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>
#include <QtGlobal>

#include <exception>
#include <functional>
#include <memory>
#include <vector>

#include "ui/pages/sidebar_page.h"
#include "ui/panel_helpers.h"
#include "ui/uikit.h"
#include "ui/widgets/plot_window.h"

namespace {

// Check names are part of the test contract; keep them stable.
const QString kShellExpandedWidthNotFixed = QStringLiteral("render.sidebar_shell.expanded_width_not_fixed");
const QString kShellMinimumWidthAllowsResize = QStringLiteral("render.sidebar_shell.minimum_width_allows_resize");
const QString kShellMaximumWidthIsUnbounded = QStringLiteral("render.sidebar_shell.maximum_width_is_unbounded");
const QString kShellPageSwitchPreservesWidth = QStringLiteral("render.sidebar_shell.page_switch_preserves_width");
const QString kShellCollapsedWidth = QStringLiteral("render.sidebar_shell.collapsed_width");
const QString kShellCollapseRestorePreservesWidth = QStringLiteral("render.sidebar_shell.collapse_restore_preserves_width");

const QString kPageResponsiveForm = QStringLiteral("render.sidebar_page.responsive_form");
const QString kPageSharedMarginsSpacing = QStringLiteral("render.sidebar_page.shared_margins_spacing");
const QString kPageNoFixedResponsiveLabel = QStringLiteral("render.sidebar_page.no_fixed_responsive_label");
const QString kPageAutoNormalization = QStringLiteral("render.sidebar_page.auto_normalization");
const QString kPageConditionalVisibilityPreserved = QStringLiteral("render.sidebar_page.conditional_visibility_preserved");

const QString kFullWidthSpansForm = QStringLiteral("render.sidebar_full_width.spans_form");
const QString kFullWidthCustomMinimumsPreserved = QStringLiteral("render.sidebar_full_width.custom_minimums_preserved");

const QString kRegistrationStableId = QStringLiteral("render.sidebar_registration.stable_id");
const QString kRegistrationExistingOrder = QStringLiteral("render.sidebar_registration.existing_order");
const QString kRegistrationRegisteredNames = QStringLiteral("render.sidebar_registration.registered_names");

const QString kLayoutNoHorizontalOverflow = QStringLiteral("render.sidebar_layout.no_horizontal_overflow");
const QString kLayoutMinimumWidth = QStringLiteral("render.sidebar_layout.minimum_width");
const QString kLayoutDefaultWidth = QStringLiteral("render.sidebar_layout.default_width");
const QString kLayoutWideWidth = QStringLiteral("render.sidebar_layout.wide_width");
const QString kLayoutSharedAlignment = QStringLiteral("render.sidebar_layout.shared_alignment");
const QString kLayoutPaletteChange = QStringLiteral("render.sidebar_layout.palette_change");

const QString kShellPage = QStringLiteral("(shell)");
const QString kSyntheticPage = QStringLiteral("(synthetic)");
const QString kRegistrationPage = QStringLiteral("(registration)");

constexpr int kInspectorMinWidth = 240;
constexpr int kInspectorDefaultWidth = sb::kSidebarWidth;
constexpr int kInspectorWideWidth = 480;
const int kInspectorWidths[] = {kInspectorMinWidth, kInspectorDefaultWidth, kInspectorWideWidth};

const QStringList kOriginalTitles = {
    QStringLiteral("Mesh Info"),
    QStringLiteral("Lighting"),
    QStringLiteral("Clipping"),
    QStringLiteral("Scalar"),
    QStringLiteral("Probe"),
    QStringLiteral("Vectors"),
    QStringLiteral("Streamlines"),
    QStringLiteral("Volume"),
    QStringLiteral("Plane Section"),
    QStringLiteral("Isosurface"),
    QStringLiteral("Post Processing"),
    QStringLiteral("Screenshot"),
    QStringLiteral("Animation"),
    QStringLiteral("Plots"),
    QStringLiteral("CFD"),
    QStringLiteral("Reports"),
};

struct SweepReport {
    int violations = 0;
    QSet<QString> checksRun;
    QList<int> pagesInspected;
    bool quiet = false; // synthetic regression scenarios reuse checks without nested output
};

template <typename F>
void restoreStep(F&& f) noexcept {
    try { f(); } catch (...) { /* restoration is best-effort per phase; later phases still run */ }
}

template <typename F>
void restoreStepInjected(int phase, F&& f, const std::function<void(int)>& injector) noexcept {
    restoreStep([&] {
        if (injector) injector(phase);
        f();
    });
}

template <typename F>
void checkNoThrow(F&& f) noexcept {
    restoreStep(std::forward<F>(f)); // diagnostic construction + check + print are protected too
}

struct ScopeRestore {
    std::function<void()> restore;
    bool active = true;

    explicit ScopeRestore(std::function<void()> fn) : restore(std::move(fn)) {}
    ~ScopeRestore() noexcept { restoreNow(); }
    void dismiss() noexcept { active = false; }
    void restoreNow() noexcept {
        if (!active || !restore) return;
        active = false;
        restoreStep(restore);
    }
};

QString escapeValue(QString value) {
    value.replace(QStringLiteral("\\"), QStringLiteral("\\\\"));
    value.replace(QStringLiteral("\""), QStringLiteral("\\\""));
    value.replace(QStringLiteral("\n"), QStringLiteral("\\n"));
    value.replace(QStringLiteral("\r"), QStringLiteral("\\r"));
    return value;
}

void printViolation(const QString& page, const QString& check, int width,
                    const QString& detail, int section) {
    QTextStream out(stdout);
    out << "page=\"" << escapeValue(page) << "\""
        << " check=\"" << escapeValue(check) << "\""
        << " width=" << width
        << " detail=\"" << escapeValue(detail) << "\""
        << " section=" << section << "\n";
    out.flush();
}

void check(SweepReport& report, bool condition, const QString& page,
           const QString& checkName, int width, const QString& detail, int section) {
    report.checksRun.insert(checkName);
    if (condition) return;
    if (!report.quiet) printViolation(page, checkName, width, detail, section);
    ++report.violations;
}

QString registeredTitle(QListWidget* navList, int section) {
    if (!navList || section < 0 || section >= navList->count()) return QString();
    QListWidgetItem* item = navList->item(section);
    if (!item) return QString();
    const QString pristine = item->data(Qt::UserRole).toString();
    return pristine.isEmpty() ? item->text() : pristine;
}

QString marginsString(const QMargins& m) {
    return QStringLiteral("left=%1 top=%2 right=%3 bottom=%4")
        .arg(m.left()).arg(m.top()).arg(m.right()).arg(m.bottom());
}

bool isFullWidth(const QWidget* w) {
    return w && w->property("scirenderFullWidth").toBool();
}

bool isResponsiveField(const QWidget* w) {
    if (!w) return false;
    if (qobject_cast<const QCheckBox*>(w)) return true;
    if (qobject_cast<const QComboBox*>(w)) return true;
    if (qobject_cast<const QSpinBox*>(w)) return true;
    if (qobject_cast<const QDoubleSpinBox*>(w)) return true;
    if (qobject_cast<const QLineEdit*>(w)) return true;
    if (qobject_cast<const QSlider*>(w)) return true;
    if (qobject_cast<const QPushButton*>(w)) return true;
    if (qobject_cast<const QAbstractItemView*>(w)) return true;
    if (qobject_cast<const QGroupBox*>(w)) return true;
    if (qobject_cast<const QFrame*>(w)) return true;
    if (w->property("scirenderResponsive").toBool()) return true;
    return false;
}

QWidgetList responsiveFields(QWidget* root) {
    QWidgetList fields;
    if (!root) return fields;
    if (isResponsiveField(root)) fields.append(root);
    for (QWidget* w : root->findChildren<QWidget*>()) {
        if (isResponsiveField(w)) fields.append(w);
    }
    return fields;
}

bool layoutContainsResponsiveField(QLayout* layout) {
    if (!layout) return false;
    for (int i = 0; i < layout->count(); ++i) {
        QLayoutItem* item = layout->itemAt(i);
        if (!item) continue;
        if (QWidget* w = item->widget()) {
            if (isResponsiveField(w)) return true;
        }
        if (QLayout* child = item->layout()) {
            if (layoutContainsResponsiveField(child)) return true;
        }
    }
    return false;
}

QList<QHBoxLayout*> horizontalRows(QWidget* root) {
    QList<QHBoxLayout*> rows;
    if (!root) return rows;
    if (QHBoxLayout* row = qobject_cast<QHBoxLayout*>(root->layout())) rows.append(row);
    rows.append(root->findChildren<QHBoxLayout*>());
    return rows;
}

bool hboxHasLabelAndField(QHBoxLayout* row) {
    if (!row) return false;
    bool hasLabel = false;
    bool hasField = false;
    for (int i = 0; i < row->count(); ++i) {
        QLayoutItem* item = row->itemAt(i);
        QWidget* w = item ? item->widget() : nullptr;
        if (qobject_cast<QLabel*>(w)) hasLabel = true;
        if (isResponsiveField(w)) hasField = true;
    }
    return hasLabel && hasField;
}

// Layouts used as QFormLayout fields are composite fields (e.g. slider +
// value), not raw label+field rows. Raw rows live directly in section
// layouts.
QSet<QLayout*> formFieldLayouts(QWidget* root) {
    QSet<QLayout*> fields;
    if (!root) return fields;
    for (QFormLayout* form : root->findChildren<QFormLayout*>()) {
        for (int row = 0; row < form->rowCount(); ++row) {
            QLayoutItem* item = form->itemAt(row, QFormLayout::FieldRole);
            if (!item) continue;
            if (QLayout* fieldLayout = item->layout())
                fields.insert(fieldLayout);
            else if (QWidget* fieldWidget = item->widget()) {
                // Field hosted inside a widget (e.g. slider+value composite,
                // or a single-row wrapper form's field): the widget's own
                // layout is the composite, wherever it sits.
                if (QLayout* inner = fieldWidget->layout())
                    fields.insert(inner);
            }
        }
    }
    return fields;
}

bool isFormCompositeLayout(QWidget* root, QHBoxLayout* row) {
    if (formFieldLayouts(root).contains(row)) return true;
    if (!row) return false;
    // Composite if any ancestor widget is a direct QFormLayout field
    // (e.g. slider+value inside a wrapper form field widget).
    QSet<QWidget*> fieldWidgets;
    for (QFormLayout* form : root->findChildren<QFormLayout*>()) {
        for (int r = 0; r < form->rowCount(); ++r) {
            QLayoutItem* item = form->itemAt(r, QFormLayout::FieldRole);
            if (QWidget* w = item ? item->widget() : nullptr)
                fieldWidgets.insert(w);
        }
    }
    for (QObject* ancestor = row->parent(); ancestor; ancestor = ancestor->parent()) {
        if (auto* aw = qobject_cast<QWidget*>(ancestor)) {
            if (fieldWidgets.contains(aw)) return true;
        }
    }
    return false;
}

QList<QHBoxLayout*> rawResponsiveRows(QWidget* root) {
    const QSet<QLayout*> compositeFields = formFieldLayouts(root);
    QList<QHBoxLayout*> responsive;
    for (QHBoxLayout* row : horizontalRows(root)) {
        if (compositeFields.contains(row) || isFormCompositeLayout(root, row)) continue;
        // Layouts inside item-view row widgets (uikit::listRow composites
        // hosted by QListWidget/QTreeWidget items) are not page rows.
        bool insideItemView = false;
        for (QObject* a = row->parent(); a; a = a->parent()) {
            if (qobject_cast<QAbstractItemView*>(a)) { insideItemView = true; break; }
        }
        if (insideItemView) continue;
        if (hboxHasLabelAndField(row)) responsive.append(row);
    }
    return responsive;
}

bool pageHasResponsiveRows(QWidget* root) { return !rawResponsiveRows(root).isEmpty(); }

QList<QFormLayout*> formLayouts(QWidget* root) {
    QList<QFormLayout*> forms;
    if (!root) return forms;
    if (QFormLayout* form = qobject_cast<QFormLayout*>(root->layout())) forms.append(form);
    forms.append(root->findChildren<QFormLayout*>());
    return forms;
}

QList<QLabel*> responsiveLabels(QWidget* root) {
    QList<QLabel*> labels;
    if (!root) return labels;

    for (QFormLayout* form : formLayouts(root)) {
        const QWidgetList fields = responsiveFields(form->parentWidget());
        for (QWidget* field : fields) {
            if (QWidget* label = form->labelForField(field)) {
                if (QString(label->metaObject()->className()) == QStringLiteral("QLabel")
                    || qobject_cast<QLabel*>(label)) {
                    if (auto* qlabel = qobject_cast<QLabel*>(label)) labels.append(qlabel);
                }
            }
        }
    }

    // QFormLayout::labelForField can return nullptr for fields nested inside
    // shared layouts; raw horizontal label+field rows are still responsive.
    // Composite field layouts (slider + value) are not raw rows.
    const QSet<QLayout*> compositeFields = formFieldLayouts(root);
    for (QHBoxLayout* row : horizontalRows(root)) {
        if (compositeFields.contains(row) || isFormCompositeLayout(root, row)) continue;
        bool insideItemView = false;
        for (QObject* a = row->parent(); a; a = a->parent()) {
            if (qobject_cast<QAbstractItemView*>(a)) { insideItemView = true; break; }
        }
        if (insideItemView) continue;
        if (!hboxHasLabelAndField(row)) continue;
        for (int i = 0; i < row->count(); ++i) {
            QLayoutItem* item = row->itemAt(i);
            QWidget* w = item ? item->widget() : nullptr;
            if (auto* label = qobject_cast<QLabel*>(w)) labels.append(label);
        }
    }

    QList<QLabel*> uniqueLabels;
    for (QLabel* label : labels) {
        if (label && !uniqueLabels.contains(label)) uniqueLabels.append(label);
    }
    return uniqueLabels;
}

QList<QWidget*> fullWidthWidgets(QWidget* root) {
    QList<QWidget*> widgets;
    if (!root) return widgets;
    if (isFullWidth(root)) widgets.append(root);
    for (QWidget* w : root->findChildren<QWidget*>()) {
        if (isFullWidth(w)) widgets.append(w);
    }
    return widgets;
}

QFormLayout* containingFormLayout(QWidget* widget, const QList<QFormLayout*>& forms) {
    if (!widget) return nullptr;
    for (QFormLayout* form : forms) {
        int row = -1;
        QFormLayout::ItemRole role = QFormLayout::FieldRole;
        form->getWidgetPosition(widget, &row, &role);
        if (row >= 0) return form;
    }
    return nullptr;
}

void checkResponsiveForm(SweepReport& report, const QString& pageName, QWidget* scanRoot,
                         int width, int section) {
    const QList<QFormLayout*> forms = formLayouts(scanRoot);
    const bool hasResponsiveRows = pageHasResponsiveRows(scanRoot);

    if (forms.isEmpty()) {
        check(report, !hasResponsiveRows, pageName, kPageResponsiveForm, width,
              QStringLiteral("responsive label+field rows require QFormLayout; no QFormLayout found"), section);
        return;
    }

    check(report, rawResponsiveRows(scanRoot).isEmpty(), pageName, kPageResponsiveForm, width,
          QStringLiteral("raw QHBoxLayout responsive label+field rows are mixed with QFormLayout; responsive rows require QFormLayout"), section);

    for (QFormLayout* form : forms) {
        check(report, form->rowWrapPolicy() == QFormLayout::WrapLongRows, pageName,
              kPageResponsiveForm, width,
              QStringLiteral("QFormLayout rowWrapPolicy=%1; expected WrapLongRows (%2)")
                  .arg(static_cast<int>(form->rowWrapPolicy()))
                  .arg(static_cast<int>(QFormLayout::WrapLongRows)),
              section);
        check(report, form->fieldGrowthPolicy() == QFormLayout::AllNonFixedFieldsGrow, pageName,
              kPageResponsiveForm, width,
              QStringLiteral("QFormLayout fieldGrowthPolicy=%1; expected AllNonFixedFieldsGrow (%2)")
                  .arg(static_cast<int>(form->fieldGrowthPolicy()))
                  .arg(static_cast<int>(QFormLayout::AllNonFixedFieldsGrow)),
              section);
    }
}

void checkNoFixedResponsiveLabels(SweepReport& report, const QString& pageName,
                                  QWidget* scanRoot, int width, int section) {
    const QList<QLabel*> labels = responsiveLabels(scanRoot);
    if (labels.isEmpty()) {
        // No responsive labels on this page; requirement does not apply. Still
        // register the implemented check rather than silently skipping page.
        check(report, !pageHasResponsiveRows(scanRoot), pageName, kPageNoFixedResponsiveLabel,
              width, QStringLiteral("responsive rows contain no checkable QLabel"), section);
        return;
    }
    for (QLabel* label : labels) {
        const QString name = label->objectName().isEmpty() ? QStringLiteral("<anonymous>") : label->objectName();
        check(report, label->minimumWidth() == 0, pageName, kPageNoFixedResponsiveLabel,
              width, QStringLiteral("label %1 minimumWidth=%2; expected 0").arg(name).arg(label->minimumWidth()),
              section);
        check(report, label->maximumWidth() == QWIDGETSIZE_MAX, pageName, kPageNoFixedResponsiveLabel,
              width, QStringLiteral("label %1 maximumWidth=%2; expected QWIDGETSIZE_MAX").arg(name).arg(label->maximumWidth()),
              section);
        check(report, !(label->minimumWidth() == label->maximumWidth() && label->minimumWidth() != 0),
              pageName, kPageNoFixedResponsiveLabel, width,
              QStringLiteral("label %1 fixed width minimumWidth==maximumWidth==%2")
                  .arg(name).arg(label->minimumWidth()),
              section);
    }
}

void checkAutoNormalization(SweepReport& report, const QString& pageName,
                            QWidget* scanRoot, int width, int section) {
    if (!scanRoot) {
        check(report, false, pageName, kPageAutoNormalization, width,
              QStringLiteral("no content to inspect"), section);
        return;
    }

    QWidgetList widgets = scanRoot->findChildren<QWidget*>();
    widgets.prepend(scanRoot);
    for (QWidget* w : widgets) {
        if (!w) continue;
        if (w->objectName().startsWith(QStringLiteral("qt_"))) continue; // Qt-internal widgets
        if (isFullWidth(w)) continue;
        const QString name = w->objectName().isEmpty() ? QString::fromLatin1(w->metaObject()->className())
                                                       : w->objectName();
        // Compact icon/browse buttons may keep a small minimum width.
        const bool compactButtonOK = qobject_cast<QPushButton*>(w) && w->minimumWidth() <= 40;
        if (w->minimumWidth() != 0 && !compactButtonOK) {
            check(report, false, pageName, kPageAutoNormalization, width,
                  QStringLiteral("%1 %2 minimumWidth=%3; expected 0 or FullWidth")
                      .arg(QString::fromLatin1(w->metaObject()->className()), name)
                      .arg(w->minimumWidth()),
                  section);
        }
        // Numeric value fields may carry the shared bounded width
        // (uikit::kSpinWidth=110; allow headroom to 130). Compact icon
        // buttons (e.g. PVD browse "...") may carry a <=40px fixed width.
        const bool boundedNumericOK = (qobject_cast<QSpinBox*>(w)
                                           || qobject_cast<QDoubleSpinBox*>(w)
                                           || qobject_cast<QLineEdit*>(w))
            && w->maximumWidth() <= 130;
        const bool compactButtonMaxOK = qobject_cast<QPushButton*>(w) && w->maximumWidth() <= 40;
        if (w->maximumWidth() != QWIDGETSIZE_MAX && !boundedNumericOK && !compactButtonMaxOK) {
            check(report, false, pageName, kPageAutoNormalization, width,
                  QStringLiteral("%1 %2 maximumWidth=%3; expected QWIDGETSIZE_MAX, bounded numeric width, or FullWidth")
                      .arg(QString::fromLatin1(w->metaObject()->className()), name)
                      .arg(w->maximumWidth()),
                  section);
        }
        if (w->minimumWidth() == w->maximumWidth() && w->minimumWidth() != 0 && !compactButtonMaxOK) {
            check(report, false, pageName, kPageAutoNormalization, width,
                  QStringLiteral("%1 %2 fixed width minimumWidth==maximumWidth==%3; FullWidth not marked")
                      .arg(QString::fromLatin1(w->metaObject()->className()), name)
                      .arg(w->minimumWidth()),
                  section);
        }
    }
    report.checksRun.insert(kPageAutoNormalization);
}

struct LayoutSignature {
    QString page;
    int section = -1;
    bool valid = false;
    QMargins margins;
    int spacing = -1;
    int horizontalSpacing = -1;
    int verticalSpacing = -1;

    QString key() const {
        if (!valid) return QStringLiteral("invalid");
        return QStringLiteral("%1;%2;%3;%4;%5;%6;%7")
            .arg(margins.left()).arg(margins.top()).arg(margins.right()).arg(margins.bottom()).arg(spacing)
            .arg(horizontalSpacing).arg(verticalSpacing);
    }
};

QList<QWidget*> snapshotWidgets(QWidget* root) {
    QList<QWidget*> widgets;
    if (!root) return widgets;
    widgets.append(root);
    for (QWidget* w : root->findChildren<QWidget*>()) {
        if (qobject_cast<QScrollBar*>(w)) continue;
        widgets.append(w);
    }
    return widgets;
}

QList<bool> snapshotHidden(const QList<QWidget*>& widgets) {
    QList<bool> hidden;
    for (QWidget* w : widgets) hidden.append(w ? w->isHidden() : false);
    return hidden;
}

bool hiddenStateMatches(const QList<QWidget*>& widgets, const QList<bool>& hiddenBefore) {
    if (widgets.size() != hiddenBefore.size()) return false;
    for (int i = 0; i < widgets.size(); ++i) {
        QWidget* w = widgets.at(i);
        if ((w ? w->isHidden() : false) != hiddenBefore.at(i)) return false;
    }
    return true;
}

void checkFullWidth(SweepReport& report, const QString& pageName, QWidget* scanRoot,
                    int width, int section) {
    const QList<QFormLayout*> forms = formLayouts(scanRoot);
    const QList<QWidget*> fullWidth = fullWidthWidgets(scanRoot);

    if (fullWidth.isEmpty()) {
        // No production FullWidth markers currently exist. Keep the checks
        // implemented without treating "not applicable" as a failed ordinary row.
        report.checksRun.insert(kFullWidthSpansForm);
        report.checksRun.insert(kFullWidthCustomMinimumsPreserved);
        return;
    }

    for (QWidget* w : fullWidth) {
        QFormLayout* form = containingFormLayout(w, forms);
        bool spans = false;
        QString detail = QStringLiteral("FullWidth widget is not inside a QFormLayout");
        if (form) {
            int row = -1;
            QFormLayout::ItemRole role = QFormLayout::FieldRole;
            form->getWidgetPosition(w, &row, &role);
            spans = row >= 0 && role == QFormLayout::SpanningRole;
            detail = QStringLiteral("FullWidth row role=%1; expected SpanningRole (%2), row=%3")
                         .arg(static_cast<int>(role))
                         .arg(static_cast<int>(QFormLayout::SpanningRole))
                         .arg(row);
        }
        check(report, spans, pageName, kFullWidthSpansForm, width, detail, section);
        // Custom minimum/maximum preservation is checked against a pre-render
        // snapshot after rendering at all inspector widths.
    }
}

// With a FullWidth sibling, total scrollbar range alone cannot say who caused
// overflow. Re-render without only FullWidth roots and restore every explicit
// hidden state + scroll value; ordinary siblings are still checked.
bool ordinaryHorizontalScrollClear(QScrollArea* scroll, QWidget* content,
                                   const std::function<void(int)>& restoreFaultInjector = {}) {
    if (!scroll || !scroll->horizontalScrollBar()) return false;
    QScrollBar* hScroll = scroll->horizontalScrollBar();
    if (hScroll->maximum() == 0) return true;

    QList<QWidget*> fullWidthRoots;
    for (QWidget* w : fullWidthWidgets(content)) {
        bool nestedInFullWidth = false;
        for (QWidget* ancestor = w ? w->parentWidget() : nullptr; ancestor; ancestor = ancestor->parentWidget()) {
            if (ancestor == content) break;
            if (isFullWidth(ancestor)) { nestedInFullWidth = true; break; }
        }
        if (w && !nestedInFullWidth) fullWidthRoots.append(w);
    }
    if (fullWidthRoots.isEmpty()) return false;

    QList<bool> savedHidden;
    for (QWidget* w : fullWidthRoots) savedHidden.append(w->isHidden());
    const int savedScrollValue = hScroll->value();

    bool ordinaryClear = false;
    {
        auto restoreHidden = [&](int phase) noexcept {
            for (int i = 0; i < fullWidthRoots.size(); ++i) {
                restoreStepInjected(phase, [&, i] {
                    if (fullWidthRoots.at(i)) fullWidthRoots.at(i)->setVisible(!savedHidden.at(i));
                }, restoreFaultInjector);
            }
        };
        auto restoreScroll = [&](int phase) noexcept {
            restoreStepInjected(phase, [&] { if (hScroll) hScroll->setValue(savedScrollValue); }, restoreFaultInjector);
        };
        ScopeRestore restoreProbe([&]() noexcept {
            restoreHidden(1);                                      // hidden restore
            restoreStepInjected(2, [] { QApplication::processEvents(); }, restoreFaultInjector); // render
            restoreStepInjected(3, [&] { if (content && content->layout()) content->layout()->activate(); }, restoreFaultInjector); // activate
            restoreStepInjected(4, [] { QApplication::processEvents(); }, restoreFaultInjector); // render
            restoreScroll(5);                                      // scroll restore
            restoreStepInjected(6, [] { QApplication::processEvents(); }, restoreFaultInjector); // render
            restoreHidden(7);                                      // restore hidden again after re-render
            restoreScroll(8);                                      // restore scroll again after re-render
            restoreStepInjected(9, [&] { if (content && content->layout()) content->layout()->activate(); }, restoreFaultInjector); // activate
            restoreStepInjected(10, [] { QApplication::processEvents(); }, restoreFaultInjector); // render
            restoreHidden(11);                                     // final explicit hidden
            restoreScroll(12);                                     // final scroll value
            restoreStepInjected(13, [] { QApplication::processEvents(); }, restoreFaultInjector); // final render
            restoreHidden(14);                                     // explicit hidden after final render
            restoreScroll(15);                                     // scroll after final render
        });

        try {
            for (QWidget* w : fullWidthRoots) w->setVisible(false);
            QApplication::processEvents();
            if (content && content->layout()) content->layout()->activate();
            QApplication::processEvents();
            ordinaryClear = hScroll->maximum() == 0;
        } catch (...) {
            ordinaryClear = false; // ScopeRestore restores hidden/scroll + re-renders; no rethrow needed for inspection
        }
    }
    return ordinaryClear;
}

// Name + minimum hint of the widest descendant widget (diagnostics for
// minimum-width overflow violations).
QString widestWidgetDetail(QWidget* root) {
    if (!root) return QStringLiteral("widest=none");
    QWidget* best = nullptr;
    int bestHint = -1;
    for (QWidget* w : root->findChildren<QWidget*>()) {
        if (!w || w->objectName().startsWith(QStringLiteral("qt_"))) continue;
        if (qobject_cast<QScrollBar*>(w)) continue;
        if (w->layout()) continue; // containers aggregate; leaves drive minimums
        const int hint = w->minimumSizeHint().width();
        if (hint > bestHint) { bestHint = hint; best = w; }
    }
    if (!best) return QStringLiteral("widest=none");
    const QString name = best->objectName().isEmpty()
        ? QString::fromLatin1(best->metaObject()->className()) : best->objectName();
    return QStringLiteral("widest=%1:%2 hint=%3").arg(QString::fromLatin1(best->metaObject()->className()), name)
        .arg(bestHint);
}

void checkRenderedWidth(SweepReport& report, const QString& pageName, QScrollArea* scroll,
                        QWidget* content, int inspectorWidth, const QString& widthCheckName,
                        bool renderedWidthReached, bool renderedContentFits, bool horizontalScrollClear,
                        int section) {
    QWidget* viewport = scroll ? scroll->viewport() : nullptr;
    QScrollBar* hScroll = scroll ? scroll->horizontalScrollBar() : nullptr;
    QScrollBar* vScroll = scroll ? scroll->verticalScrollBar() : nullptr;
    const int viewportWidth = viewport ? viewport->width() : -1;
    const int contentMinimumWidth = content ? content->minimumSizeHint().width() : -1;
    const int contentSizeHintWidth = content ? content->sizeHint().width() : -1;
    const int layoutMinimumWidth = (content && content->layout()) ? content->layout()->minimumSize().width() : -1;
    const int contentMinimumDeclaredWidth = content ? content->minimumWidth() : -1;
    const int contentMaximumDeclaredWidth = content ? content->maximumWidth() : -1;
    const bool fixedWidth = content && content->minimumWidth() == content->maximumWidth() && content->minimumWidth() != 0;
    const bool widgetResizable = scroll && scroll->widgetResizable();
    const bool fullWidth = !fullWidthWidgets(content).isEmpty();
    const int horizontalMaximum = hScroll ? hScroll->maximum() : -1;
    const int horizontalValue = hScroll ? hScroll->value() : -1;
    const int horizontalPageStep = hScroll ? hScroll->pageStep() : -1;
    const int verticalMaximum = vScroll ? vScroll->maximum() : -1;

    const QString baseDetail = QStringLiteral(
            "viewportWidth=%1 contentMinimumSizeHint=%2 contentSizeHint=%3 layoutMinimum=%4 "
            "minimumWidth=%5 maximumWidth=%6 fixedWidth=%7 widgetResizable=%8 hScrollMax=%9 hScrollValue=%10 "
            "hScrollPageStep=%11 vScrollMax=%12 FullWidth=%13 renderedWidthReached=%14 renderedContentFits=%15")
        .arg(viewportWidth).arg(contentMinimumWidth).arg(contentSizeHintWidth).arg(layoutMinimumWidth)
        .arg(contentMinimumDeclaredWidth).arg(contentMaximumDeclaredWidth).arg(fixedWidth ? 1 : 0)
        .arg(widgetResizable ? 1 : 0).arg(horizontalMaximum).arg(horizontalValue).arg(horizontalPageStep)
        .arg(verticalMaximum).arg(fullWidth ? 1 : 0).arg(renderedWidthReached ? 1 : 0)
        .arg(renderedContentFits ? 1 : 0)
        + QStringLiteral(" ") + widestWidgetDetail(content);

    check(report, renderedWidthReached && renderedContentFits && horizontalScrollClear,
          pageName, widthCheckName, inspectorWidth, baseDetail, section);
}

bool horizontalOverflowContractOK(QScrollArea* scroll, QWidget* content) {
    if (!scroll || !scroll->horizontalScrollBar()) return false;
    const bool fullWidth = !fullWidthWidgets(content).isEmpty();
    QScrollBar* hScroll = scroll->horizontalScrollBar();
    QWidget* viewport = scroll->viewport();
    const int viewportWidth = viewport ? viewport->width() : 0;
    const int contentMinimumWidth = content ? content->minimumSizeHint().width() : 0;
    const bool totalContentFits = !content || contentMinimumWidth <= viewportWidth;
    const bool horizontalScrollClear = hScroll->maximum() == 0;
    const bool ordinaryClear = ordinaryHorizontalScrollClear(scroll, content);
    const bool renderedContentFits = !content || (fullWidth ? ordinaryClear : totalContentFits || horizontalScrollClear);
    const bool horizontalPolicyOK = scroll->horizontalScrollBarPolicy() == Qt::ScrollBarAlwaysOff;
    const bool verticalPolicyOK = scroll->verticalScrollBarPolicy() == Qt::ScrollBarAsNeeded;
    return scroll->widgetResizable() && horizontalPolicyOK && verticalPolicyOK
        && renderedContentFits && ordinaryClear;
}

void checkNoHorizontalOverflow(SweepReport& report, const QString& pageName, QScrollArea* scroll,
                               QWidget* content, int inspectorWidth, int section) {
    const bool fullWidth = !fullWidthWidgets(content).isEmpty();
    if (!scroll) {
        check(report, false, pageName, kLayoutNoHorizontalOverflow, inspectorWidth,
              QStringLiteral("no QScrollArea; cannot verify rendered horizontal overflow"), section);
        return;
    }
    QScrollBar* hScroll = scroll->horizontalScrollBar();
    QWidget* viewport = scroll->viewport();
    const int viewportWidth = viewport ? viewport->width() : 0;
    const int contentMinimumWidth = content ? content->minimumSizeHint().width() : 0;
    const int contentLayoutMinimumWidth = (content && content->layout()) ? content->layout()->minimumSize().width() : 0;
    const bool horizontalScrollClear = hScroll && hScroll->maximum() == 0;
    const bool ordinaryClear = ordinaryHorizontalScrollClear(scroll, content);
    const bool totalContentFits = !content || contentMinimumWidth <= viewportWidth;
    const bool renderedContentFits = !content || (fullWidth ? ordinaryClear : totalContentFits || horizontalScrollClear);
    const bool horizontalPolicyOK = scroll->horizontalScrollBarPolicy() == Qt::ScrollBarAlwaysOff;
    const bool verticalPolicyOK = scroll->verticalScrollBarPolicy() == Qt::ScrollBarAsNeeded;
    const bool widgetResizable = scroll->widgetResizable();

    QString detail = QStringLiteral(
            "contentMinimumSizeHint=%1 contentSizeHint=%2 layoutMinimum=%3 viewportWidth=%4 "
            "minimumWidth=%5 maximumWidth=%6 hScrollMax=%7 hScrollValue=%8 hScrollPageStep=%9 "
            "vScrollMax=%10 horizontalPolicy=%11 verticalPolicy=%12 widgetResizable=%13 FullWidth=%14 ordinary=%15 "
            "ordinaryScrollClear=%16 ordinaryContentFits=%17 horizontalScrollClear=%18 sizeHint=%19 layoutMinimum=%20")
        .arg(contentMinimumWidth)
        .arg(content ? content->sizeHint().width() : -1)
        .arg(contentLayoutMinimumWidth)
        .arg(viewportWidth)
        .arg(content ? content->minimumWidth() : -1)
        .arg(content ? content->maximumWidth() : -1)
        .arg(hScroll ? hScroll->maximum() : -1)
        .arg(hScroll ? hScroll->value() : -1)
        .arg(hScroll ? hScroll->pageStep() : -1)
        .arg(scroll->verticalScrollBar() ? scroll->verticalScrollBar()->maximum() : -1)
        .arg(static_cast<int>(scroll->horizontalScrollBarPolicy()))
        .arg(static_cast<int>(scroll->verticalScrollBarPolicy()))
        .arg(widgetResizable ? 1 : 0)
        .arg(fullWidth ? 1 : 0)
        .arg(!fullWidth ? 1 : 0)
        .arg(ordinaryClear ? 1 : 0)
        .arg(renderedContentFits ? 1 : 0)
        .arg(horizontalScrollClear ? 1 : 0)
        .arg(content ? content->sizeHint().width() : -1)
        .arg(contentLayoutMinimumWidth);

    check(report, horizontalOverflowContractOK(scroll, content),
          pageName, kLayoutNoHorizontalOverflow, inspectorWidth, detail, section);
}

bool sharedMarginsSpacingContractOK(const QList<LayoutSignature>& signatures,
                                   QString explicitlySuppliedBaselineKey = QString()) {
    QList<LayoutSignature> valid;
    for (const LayoutSignature& signature : signatures) {
        if (signature.valid) valid.append(signature);
    }
    if (valid.isEmpty()) return true; // scenario-specific no-content branch checked elsewhere

    const QString referenceKey = explicitlySuppliedBaselineKey.isEmpty()
        ? valid.first().key()
        : explicitlySuppliedBaselineKey;
    for (const LayoutSignature& signature : valid) {
        if (signature.key() != referenceKey) return false;
        if (signature.margins.left() != signature.margins.right()) return false;
        if (signature.margins.top() != signature.margins.bottom()) return false;
        if (signature.horizontalSpacing != signature.verticalSpacing) return false;
        if (signature.spacing >= 0 && signature.horizontalSpacing >= 0
            && signature.spacing != signature.horizontalSpacing) return false;
        if (signature.spacing >= 0 && signature.verticalSpacing >= 0
            && signature.spacing != signature.verticalSpacing) return false;
    }
    return true;
}

bool formLayoutContractOK(QFormLayout* form) {
    if (!form) return false;
    const QMargins margins = form->contentsMargins();
    const bool alignmentOK = form->labelAlignment() == (Qt::AlignLeft | Qt::AlignVCenter)
        || form->labelAlignment() == Qt::AlignLeft
        || form->labelAlignment() == (Qt::AlignLeft | Qt::AlignTop);
    const bool formAlignmentOK = (form->formAlignment() & Qt::AlignLeft) && (form->formAlignment() & Qt::AlignTop);
    const bool spacingOK = form->horizontalSpacing() == form->verticalSpacing()
        && (form->horizontalSpacing() < 0 || form->spacing() == form->horizontalSpacing());
    return form->rowWrapPolicy() == QFormLayout::WrapLongRows
        && form->fieldGrowthPolicy() == QFormLayout::AllNonFixedFieldsGrow
        && alignmentOK && formAlignmentOK
        && margins.left() == margins.right() && margins.top() == margins.bottom()
        && spacingOK;
}

bool formLayoutContractOK(QFormLayout* form, int explicitlySuppliedSpacing) {
    return formLayoutContractOK(form) && form && form->spacing() == explicitlySuppliedSpacing;
}

void checkSharedAlignment(SweepReport& report, const QString& pageName, QWidget* scanRoot,
                          int width, int section) {
    const QList<QFormLayout*> forms = formLayouts(scanRoot);
    if (forms.isEmpty()) {
        check(report, !pageHasResponsiveRows(scanRoot), pageName, kLayoutSharedAlignment, width,
              QStringLiteral("responsive rows require shared QFormLayout alignment; no QFormLayout found"), section);
        return;
    }
    check(report, rawResponsiveRows(scanRoot).isEmpty(), pageName, kLayoutSharedAlignment, width,
          QStringLiteral("raw QHBoxLayout responsive label+field rows are mixed with QFormLayout; shared alignment requires QFormLayout"), section);
    for (QFormLayout* form : forms) {
        const QMargins margins = form->contentsMargins();
        check(report, formLayoutContractOK(form),
              pageName, kLayoutSharedAlignment, width,
              QStringLiteral("labelAlignment=%1 formAlignment=%2 margins={%3} horizontalSpacing=%4 verticalSpacing=%5 spacing=%6")
                  .arg(static_cast<int>(form->labelAlignment()))
                  .arg(static_cast<int>(form->formAlignment()))
                  .arg(marginsString(margins))
                  .arg(form->horizontalSpacing())
                  .arg(form->verticalSpacing())
                  .arg(form->spacing()),
              section);
    }
}

class SweepSidebarPage : public sidebar::SidebarPage {
public:
    explicit SweepSidebarPage(QWidget* parent = nullptr) : sidebar::SidebarPage(nullptr, parent) {}
    void exposeSetContent(QWidget* content, bool styled = true) { setContent(content, styled); }
};

void checkSyntheticSharedPage(SweepReport& report) {
    const QString pageName = kSyntheticPage;

    // Auto normalization on an ordinary shared page + responsive controls.
    {
        SweepSidebarPage page;
        auto* content = new QWidget;
        auto* layout = new QVBoxLayout(content);
        auto* combo = new QComboBox;
        combo->addItem(QStringLiteral("A very long field name that would previously force overflow"));
        combo->setMinimumWidth(123);
        combo->setMaximumWidth(456);
        combo->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        layout->addWidget(combo);

        auto* hidden = new QWidget;
        hidden->setVisible(false);
        layout->addWidget(hidden);
        auto* visible = new QWidget;
        visible->setVisible(true);
        layout->addWidget(visible);

        page.exposeSetContent(content);
        QApplication::processEvents();

        // render.sidebar_page.auto_normalization is evaluated per real page;
        // this synthetic check verifies the shared hook exists on a future page
        // without asserting a production fix in Task 1.
        check(report, combo->minimumWidth() == 0 || isFullWidth(combo),
              pageName, kPageAutoNormalization, kInspectorMinWidth,
              QStringLiteral("synthetic ordinary combo minimumWidth=%1").arg(combo->minimumWidth()), -1);
        check(report, combo->maximumWidth() == QWIDGETSIZE_MAX || isFullWidth(combo),
              pageName, kPageAutoNormalization, kInspectorMinWidth,
              QStringLiteral("synthetic ordinary combo maximumWidth=%1").arg(combo->maximumWidth()), -1);
        check(report, hidden->isHidden() && !visible->isHidden(), pageName,
              kPageConditionalVisibilityPreserved, kInspectorMinWidth,
              QStringLiteral("setContent must not restore/clear conditional visibility"), -1);
    }

    // makeCollapsibleSections hidden-state restoration (real shared helper).
    {
        QWidget host;
        auto* layout = new QVBoxLayout(&host);
        auto* header = new QLabel(QStringLiteral("Section"), &host);
        header->setObjectName(QStringLiteral("testHeader"));
        auto* row1 = new QWidget(&host);
        auto* row2 = new QWidget(&host);
        layout->addWidget(header);
        layout->addWidget(row1);
        layout->addWidget(row2);
        host.show();
        row1->setVisible(true);
        row2->setVisible(false);
        QApplication::processEvents();

        uikit::makeCollapsibleSections(layout, {QStringLiteral("testHeader")});
        QApplication::processEvents();
        QToolButton* button = host.findChild<QToolButton*>(QStringLiteral("testHeader"));
        check(report, button != nullptr, pageName, kPageConditionalVisibilityPreserved,
              kInspectorMinWidth, QStringLiteral("makeCollapsibleSections did not create header button"), -1);
        if (button) {
            button->setChecked(false);
            QApplication::processEvents();
            // Header owns its items: body hidden => rows not visible, while
            // their own explicit hidden flags stay untouched.
            check(report, !row1->isVisible() && !row2->isVisible(), pageName,
                  kPageConditionalVisibilityPreserved, kInspectorMinWidth,
                  QStringLiteral("collapse must hide owned rows via body"), -1);
            button->setChecked(true);
            QApplication::processEvents();
            check(report, row1->isVisible() && row2->isHidden(), pageName,
                  kPageConditionalVisibilityPreserved, kInspectorMinWidth,
                  QStringLiteral("expand must restore body; rows keep own visibility flags"), -1);
        }
    }

    // Explicitly supplied shared baseline + uniform regression, not a canonical
    // value inferred from whichever signature currently occurs most often.
    LayoutSignature baseline;
    baseline.page = QStringLiteral("synthetic-a");
    baseline.valid = true;
    baseline.margins = QMargins(4, 4, 4, 4);
    baseline.spacing = 4;
    baseline.horizontalSpacing = 4;
    baseline.verticalSpacing = 4;
    LayoutSignature baselineB = baseline;
    baselineB.page = QStringLiteral("synthetic-b");
    const QList<LayoutSignature> baselineSigs = {baseline, baselineB};
    check(report, sharedMarginsSpacingContractOK(baselineSigs, baseline.key()), pageName,
          kPageSharedMarginsSpacing, kInspectorMinWidth,
          QStringLiteral("explicitly supplied shared margins/spacing baseline"), -1);
    QList<LayoutSignature> uniformlyChanged = baselineSigs;
    for (LayoutSignature& sig : uniformlyChanged) {
        sig.spacing += 1;
        sig.horizontalSpacing += 1;
        sig.verticalSpacing += 1;
    }
    check(report, !sharedMarginsSpacingContractOK(uniformlyChanged, baseline.key()), pageName,
          kPageSharedMarginsSpacing, kInspectorMinWidth,
          QStringLiteral("uniform changed spacing rejected against explicitly supplied shared baseline"), -1);

    // Explicit QFormLayout shared spacing/alignment baseline + regression.
    QWidget formHost;
    auto* form = new QFormLayout(&formHost);
    form->setContentsMargins(4, 4, 4, 4);
    form->setSpacing(4);
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    const int originalSpacing = form->spacing();
    check(report, formLayoutContractOK(form, originalSpacing), pageName, kLayoutSharedAlignment,
          kInspectorMinWidth, QStringLiteral("explicitly supplied QFormLayout shared baseline"), -1);
    form->setSpacing(originalSpacing + 1);
    check(report, !formLayoutContractOK(form, originalSpacing), pageName, kLayoutSharedAlignment,
          kInspectorMinWidth, QStringLiteral("changed QFormLayout spacing rejected against explicitly supplied shared baseline"), -1);

    // Mixed regression: a real QFormLayout does not permit responsive raw
    // QHBoxLayout siblings. Reproduce + run actual checks with nested output
    // suppressed, then verify they reject.
    QWidget mixedHost;
    auto* mixedLayout = new QVBoxLayout(&mixedHost);
    auto* mixedForm = new QFormLayout;
    mixedForm->setContentsMargins(4, 4, 4, 4);
    mixedForm->setSpacing(4);
    mixedForm->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    mixedForm->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    mixedForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    mixedForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    mixedForm->addRow(QStringLiteral("Form field"), new QComboBox);
    mixedLayout->addLayout(mixedForm);
    QApplication::processEvents();

    check(report, formLayoutContractOK(mixedForm), pageName, kPageResponsiveForm,
          kInspectorMinWidth, QStringLiteral("mixed scenario QFormLayout is otherwise valid"), -1);
    {
        SweepReport cleanFormReport;
        cleanFormReport.quiet = true;
        checkResponsiveForm(cleanFormReport, pageName, &mixedHost, kInspectorMinWidth, -1);
        check(report, cleanFormReport.violations == 0, pageName, kPageResponsiveForm,
              kInspectorMinWidth, QStringLiteral("same QFormLayout without raw row must be clean; violations=%1").arg(cleanFormReport.violations), -1);
    }
    {
        SweepReport cleanAlignmentReport;
        cleanAlignmentReport.quiet = true;
        checkSharedAlignment(cleanAlignmentReport, pageName, &mixedHost, kInspectorMinWidth, -1);
        check(report, cleanAlignmentReport.violations == 0, pageName, kLayoutSharedAlignment,
              kInspectorMinWidth, QStringLiteral("same QFormLayout without raw row must have shared alignment; violations=%1").arg(cleanAlignmentReport.violations), -1);
    }

    auto* rawRow = new QWidget;
    auto* rawLayout = new QHBoxLayout(rawRow);
    rawLayout->setContentsMargins(0, 0, 0, 0);
    rawLayout->addWidget(new QLabel(QStringLiteral("Raw field")));
    rawLayout->addWidget(new QComboBox);
    mixedLayout->addWidget(rawRow);
    QApplication::processEvents();

    check(report, formLayoutContractOK(mixedForm), pageName, kPageResponsiveForm,
          kInspectorMinWidth, QStringLiteral("raw QHBoxLayout sibling leaves QFormLayout itself valid"), -1);
    check(report, !rawResponsiveRows(&mixedHost).isEmpty(), pageName, kPageResponsiveForm,
          kInspectorMinWidth, QStringLiteral("raw responsive sibling reproduced"), -1);

    SweepReport mixedFormReport;
    mixedFormReport.quiet = true;
    checkResponsiveForm(mixedFormReport, pageName, &mixedHost, kInspectorMinWidth, -1);
    check(report, mixedFormReport.violations == 1, pageName, kPageResponsiveForm,
          kInspectorMinWidth, QStringLiteral("only raw-row violation rejected on otherwise valid QFormLayout; violations=%1").arg(mixedFormReport.violations), -1);

    SweepReport mixedAlignmentReport;
    mixedAlignmentReport.quiet = true;
    checkSharedAlignment(mixedAlignmentReport, pageName, &mixedHost, kInspectorMinWidth, -1);
    check(report, mixedAlignmentReport.violations == 1, pageName, kLayoutSharedAlignment,
          kInspectorMinWidth, QStringLiteral("only raw-row violation rejected on otherwise valid QFormLayout; violations=%1").arg(mixedAlignmentReport.violations), -1);

    // Focused exceptional-exit restoration check, including restoration itself
    // throwing; restoration must not mask/skip later phases or escape.
    bool scopeRestoreRan = false;
    try {
        ScopeRestore guard([&] { scopeRestoreRan = true; throw 2; });
        throw 1;
    } catch (...) {
    }
    check(report, scopeRestoreRan, pageName, kPageConditionalVisibilityPreserved,
          kInspectorMinWidth, QStringLiteral("ScopeRestore restoration runs on exceptional exit; restoration throw cannot escape"), -1);

    bool checkNoThrowRan = false;
    bool checkNoThrowLaterRan = false;
    checkNoThrow([&] {
        checkNoThrowRan = true;
        const QString diagnostic = QStringLiteral("throwing diagnostic construction %1").arg(1);
        check(report, true, pageName, kPageConditionalVisibilityPreserved, kInspectorMinWidth, diagnostic, -1);
        throw 1; // injection after real diagnostic construction + check invocation
    });
    checkNoThrow([&] { checkNoThrowLaterRan = true; });
    check(report, checkNoThrowRan && checkNoThrowLaterRan, pageName, kPageConditionalVisibilityPreserved,
          kInspectorMinWidth, QStringLiteral("checkNoThrow diagnostic construction + checks + catch-path printing non-throwing"), -1);

    int restorationStepsRun = 0;
    restoreStep([&] { ++restorationStepsRun; throw 1; });
    restoreStep([&] { ++restorationStepsRun; });
    check(report, restorationStepsRun == 2, pageName, kPageConditionalVisibilityPreserved,
          kInspectorMinWidth, QStringLiteral("restoreStep exception in one phase cannot skip later phase"), -1);
}

void checkSyntheticFullWidth(SweepReport& report) {
    QWidget host;
    auto* form = new QFormLayout(&host);
    auto* custom = new QWidget;
    custom->setProperty("scirenderFullWidth", true);
    custom->setMinimumWidth(123);
    custom->setMaximumWidth(456);
    custom->setMinimumHeight(1);
    form->addRow(custom); // QFormLayout::addRow(QWidget*) spans all columns.

    int row = -1;
    QFormLayout::ItemRole role = QFormLayout::FieldRole;
    form->getWidgetPosition(custom, &row, &role);
    check(report, row >= 0 && role == QFormLayout::SpanningRole, kSyntheticPage,
          kFullWidthSpansForm, kInspectorMinWidth,
          QStringLiteral("QFormLayout::addRow(QWidget*) FullWidth row role=%1 row=%2")
              .arg(static_cast<int>(role)).arg(row),
          -1);

    sb::fixLayoutOverflow(&host);
    check(report, custom->minimumWidth() == 123 && custom->maximumWidth() == 456,
          kSyntheticPage, kFullWidthCustomMinimumsPreserved, kInspectorMinWidth,
          QStringLiteral("FullWidth custom minimums changed to min=%1 max=%2")
              .arg(custom->minimumWidth()).arg(custom->maximumWidth()),
          -1);

    // Regression: one FullWidth child must not exempt an overflowing ordinary
    // sibling. Build actual mixed rendered content, not a property-only check.
    std::unique_ptr<QScrollArea> scrollGuard(new QScrollArea);
    QScrollArea* scroll = scrollGuard.get();
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    std::unique_ptr<QWidget> mixedGuard(new QWidget);
    QWidget* mixed = mixedGuard.get();
    auto* mixedLayout = new QVBoxLayout(mixed);
    mixedLayout->setContentsMargins(0, 0, 0, 0);
    std::unique_ptr<QLineEdit> ordinarySiblingGuard(new QLineEdit);
    QLineEdit* ordinarySibling = ordinarySiblingGuard.get();
    ordinarySibling->setMinimumWidth(4 * kInspectorMinWidth);
    ordinarySibling->setMaximumWidth(QWIDGETSIZE_MAX);
    ordinarySibling->setText(QStringLiteral("overflowing ordinary sibling"));
    std::unique_ptr<QWidget> fullWidthSiblingGuard(new QWidget);
    QWidget* fullWidthSibling = fullWidthSiblingGuard.get();
    fullWidthSibling->setProperty("scirenderFullWidth", true);
    fullWidthSibling->setMinimumWidth(1);
    mixedLayout->addWidget(ordinarySiblingGuard.release());
    mixedLayout->addWidget(fullWidthSiblingGuard.release());
    scroll->setWidget(mixedGuard.release()); // QScrollArea owns mixed; scrollGuard owns scroll
    scroll->resize(kInspectorMinWidth, 240);
    scroll->show();
    QApplication::processEvents();
    mixedLayout->activate();
    QApplication::processEvents();

    QScrollBar* mixedHScroll = scroll->horizontalScrollBar();
    const bool mixedReproduced = !fullWidthWidgets(mixed).isEmpty()
        && mixedHScroll && mixedHScroll->maximum() > 0
        && !ordinaryHorizontalScrollClear(scroll, mixed);
    check(report, mixedReproduced, kSyntheticPage, kLayoutNoHorizontalOverflow,
          kInspectorMinWidth, QStringLiteral("mixed FullWidth + overflowing ordinary sibling setup"), -1);
    check(report, !horizontalOverflowContractOK(scroll, mixed), kSyntheticPage,
          kLayoutNoHorizontalOverflow, kInspectorMinWidth,
          QStringLiteral("FullWidth child incorrectly exempts ordinary sibling overflow"), -1);

    // Adversarial restoration matrix: inject one exception at each independent
    // restoration phase (hidden, scroll, render, activate, re-render, final
    // restore) and verify later phases + original state; nothing rethrows.
    if (mixedReproduced && mixedLayout && scroll->horizontalScrollBar()) {
        QScrollBar* hScroll = scroll->horizontalScrollBar();
        QList<QWidget*> tracked = snapshotWidgets(mixed);
        const QList<bool> originalHidden = snapshotHidden(tracked);
        const int originalScrollValue = hScroll->value();
        auto resetScenario = [&]() noexcept {
            restoreStep([&] {
                for (int i = 0; i < tracked.size(); ++i) {
                    if (tracked.at(i)) tracked.at(i)->setVisible(!originalHidden.at(i));
                }
            });
            restoreStep([&] { QApplication::processEvents(); });
            restoreStep([&] { mixedLayout->activate(); });
            restoreStep([&] { QApplication::processEvents(); });
            restoreStep([&] { hScroll->setValue(originalScrollValue); });
        };

        check(report, hScroll->maximum() > 0, kSyntheticPage, kPageConditionalVisibilityPreserved,
              kInspectorMinWidth, QStringLiteral("adversarial probe requires rendered overflow"), -1);
        for (int targetPhase = 1; targetPhase <= 15; ++targetPhase) {
            resetScenario();
            QSet<int> phasesSeen;
            bool injected = false;
            bool noThrow = true;
            std::function<void(int)> injector = [&](int phase) {
                phasesSeen.insert(phase);
                if (phase == targetPhase && !injected) {
                    injected = true;
                    throw phase;
                }
            };
            try {
                ordinaryHorizontalScrollClear(scroll, mixed, injector);
            } catch (...) {
                noThrow = false;
            }

            bool laterPhasesRun = true;
            for (int laterPhase = targetPhase + 1; laterPhase <= 15; ++laterPhase) {
                if (!phasesSeen.contains(laterPhase)) laterPhasesRun = false;
            }
            const bool hiddenRestored = hiddenStateMatches(tracked, originalHidden);
            const bool scrollRestored = hScroll->value() == originalScrollValue;
            check(report, noThrow && injected && laterPhasesRun && hiddenRestored && scrollRestored,
                  kSyntheticPage, kPageConditionalVisibilityPreserved, kInspectorMinWidth,
                  QStringLiteral("injected restoration phase=%1 noThrow=%2 later=%3 hidden=%4 scroll=%5 phases=%6")
                      .arg(targetPhase).arg(noThrow ? 1 : 0).arg(laterPhasesRun ? 1 : 0)
                      .arg(hiddenRestored ? 1 : 0).arg(scrollRestored ? 1 : 0)
                      .arg(phasesSeen.size()),
                  -1);
        }
    }
    // scrollGuard unconditionally deletes scroll (and its mixed child) on every
    // normal + exceptional exit; no raw `delete` is needed.
}

} // namespace

int MainWindow::runSidebarLayoutSweep() {
    SweepReport report;

    if (!m_sidebarDock || !m_sectionStack || !m_navList) {
        check(report, false, kShellPage, kLayoutNoHorizontalOverflow, 0,
              QStringLiteral("sidebar shell pointers are not initialized"), m_activeSection);
        return report.violations;
    }

    QWidget* const originalWindow = window();
    QDockWidget* const originalSidebarDock = m_sidebarDock;
    QStackedWidget* const originalSectionStack = m_sectionStack;
    QListWidget* const originalNavList = m_navList;

    const int originalMinimumWidth = m_sidebarDock->minimumWidth();
    const int originalMaximumWidth = m_sidebarDock->maximumWidth();
    const int originalWidth = m_sidebarDock->width();
    const int originalHeight = m_sidebarDock->height();
    const int originalActiveSection = m_activeSection;
    const bool originalExpanded = m_sidebarExpanded;
    const int originalCurrentIndex = m_sectionStack->currentIndex();
    const bool originalStackVisible = !m_sectionStack->isHidden();
    const bool originalDockVisible = !m_sidebarDock->isHidden();
    const std::vector<char> originalBuilt = m_sectionBuilt;
    sidebar::CfdCasePage* const originalCfdPage = m_cfdPage;
    sidebar::StreamlinesPage* const originalStreamlinesPage = m_streamlinesPage;
    sidebar::PlaneSectionPage* const originalPlaneSectionPage = m_planeSectionPage;
    PlotWindow* const originalPlotWindow = m_plotWindow;
    const bool originalMonitorWired = m_monitorWired;
    const float originalSettingsSidebarWidth = m_settings ? m_settings->getSidebarWidth() : 0.0f;

    QModelIndex originalNavCurrentIndex;
    QItemSelection originalNavSelection;
    QList<QMap<int, QVariant>> originalNavItemData;
    const QList<int> navRoles = {
        Qt::DisplayRole, Qt::UserRole, Qt::UserRole + 1, Qt::UserRole + 2, Qt::ToolTipRole,
    };
    for (int row = 0; row < m_navList->count(); ++row) {
        QMap<int, QVariant> saved;
        if (QListWidgetItem* item = m_navList->item(row)) {
            for (int role : navRoles) saved.insert(role, item->data(role));
        }
        originalNavItemData.append(saved);
    }
    const QString originalNavStyleSheet = m_navList->styleSheet();
    const QString originalTopToolbarStyleSheet = m_topToolbar ? m_topToolbar->styleSheet() : QString();
    QList<QPointer<QWidget>> originalStyleSheetWidgets;
    QList<QString> originalStyleSheetValues;
    originalStyleSheetWidgets.append(this);
    originalStyleSheetValues.append(styleSheet());
    for (QWidget* w : findChildren<QWidget*>()) {
        originalStyleSheetWidgets.append(w);
        originalStyleSheetValues.append(w->styleSheet());
    }
    QList<QString> originalBannerText;
    QList<bool> originalBannerHidden;
    for (QLabel* banner : m_sectionBanners) {
        originalBannerText.append(banner ? banner->text() : QString());
        originalBannerHidden.append(banner ? banner->isHidden() : true);
    }
    if (QItemSelectionModel* selectionModel = m_navList->selectionModel()) {
        originalNavCurrentIndex = selectionModel->currentIndex();
        originalNavSelection = selectionModel->selection();
    }

    const int originalWindowMinimumWidth = originalWindow ? originalWindow->minimumWidth() : 0;
    const int originalWindowMaximumWidth = originalWindow ? originalWindow->maximumWidth() : QWIDGETSIZE_MAX;
    const int originalWindowWidth = originalWindow ? originalWindow->width() : 0;
    const int originalWindowHeight = originalWindow ? originalWindow->height() : 0;
    const bool originalWindowVisible = originalWindow ? !originalWindow->isHidden() : true;

    int pageCount = m_sectionStack->count();
    if (pageCount == 0) pageCount = m_navList->count();

    auto flushLayout = [&](QWidget* root) {
        QApplication::processEvents();
        if (root) {
            if (QLayout* lay = root->layout()) lay->activate();
            for (QScrollArea* scroll : root->findChildren<QScrollArea*>()) {
                if (QWidget* content = scroll->widget()) {
                    if (QLayout* contentLayout = content->layout()) contentLayout->activate();
                }
                if (QWidget* viewport = scroll->viewport()) viewport->update();
            }
            root->update();
        }
        QApplication::processEvents();
    };

    auto applyTotalWidth = [&](int totalWidth) {
        QDockWidget* dock = m_sidebarDock;
        if (!dock) return;
        if (QWidget* win = window()) win->show();
        dock->show();
        dock->setMaximumWidth(QWIDGETSIZE_MAX);
        dock->setMinimumWidth(qMin(m_navWidth, totalWidth));
        dock->setMinimumWidth(m_navWidth);
        dock->resize(totalWidth, dock->height());
        if (auto* mainWindow = qobject_cast<QMainWindow*>(window())) {
            mainWindow->resizeDocks(QList<QDockWidget*>{dock}, QList<int>{totalWidth}, Qt::Horizontal);
        }
        if (QWidget* win = window()) {
            win->resize(qMax(win->width(), totalWidth + kInspectorDefaultWidth),
                        win->height());
        }
        flushLayout(dock);
    };

    auto showSection = [&](int section) {
        if (m_activeSection == section && m_sidebarExpanded) return;
        setSidebarSection(section); // currently also applies shell width; applyTotalWidth restores test width
    };

    auto restoreState = [&]() noexcept {
        // Unconditional phases: a failure in one restoration cannot prevent
        // later phases. restoreStep itself never rethrows.
        restoreStep([&] {
            const int count = m_sectionStack ? m_sectionStack->count() : 0;
            for (int section = 0; section < count; ++section) {
                const bool originallyBuilt = section < originalBuilt.size() && originalBuilt.at(section) != 0;
                const bool currentlyBuilt = section < m_sectionBuilt.size() && m_sectionBuilt.at(section) != 0;
                if (originallyBuilt || !currentlyBuilt || !m_sectionStack) continue;

                QWidget* wrapper = m_sectionStack->widget(section);
                QVBoxLayout* layout = wrapper ? qobject_cast<QVBoxLayout*>(wrapper->layout()) : nullptr;
                if (!layout) continue;

                QWidget* current = layout->count() > 1 ? layout->itemAt(1)->widget() : nullptr;
                if (current) {
                    layout->removeWidget(current);
                    current->setParent(nullptr);
                    delete current;
                }
                auto* spacer = new QWidget;
                spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
                layout->insertWidget(1, spacer, 1);
            }
        });

        restoreStep([&] { m_sectionBuilt = originalBuilt; });
        restoreStep([&] {
            m_cfdPage = originalCfdPage;
            m_streamlinesPage = originalStreamlinesPage;
            m_planeSectionPage = originalPlaneSectionPage;
        });

        restoreStep([&] {
            if (!originalPlotWindow && m_plotWindow) {
                if (m_histContainer) {
                    if (QLayout* histLayout = m_histContainer->layout()) histLayout->removeWidget(m_plotWindow);
                }
                m_plotWindow->setParent(nullptr);
                delete m_plotWindow;
            }
        });
        restoreStep([&] {
            m_plotWindow = originalPlotWindow;
            m_monitorWired = originalMonitorWired;
        });

        restoreStep([&] {
            m_sidebarDock = originalSidebarDock;
            m_sectionStack = originalSectionStack;
            m_navList = originalNavList;
            m_activeSection = originalActiveSection;
            m_sidebarExpanded = originalExpanded;
            if (m_settings) m_settings->setSidebarWidth(originalSettingsSidebarWidth);
        });

        restoreStep([&] {
            if (!m_sectionStack) return;
            m_sectionStack->setCurrentIndex(originalCurrentIndex);
            m_sectionStack->setVisible(originalStackVisible);
        });

        restoreStep([&] {
            if (!m_navList) return;
            QSignalBlocker blocker(m_navList);
            for (int row = 0; row < originalNavItemData.size() && row < m_navList->count(); ++row) {
                QListWidgetItem* item = m_navList->item(row);
                if (!item) continue;
                const QMap<int, QVariant>& saved = originalNavItemData.at(row);
                for (int role : navRoles) item->setData(role, saved.value(role));
            }
            m_navList->setStyleSheet(originalNavStyleSheet);
            if (m_topToolbar) m_topToolbar->setStyleSheet(originalTopToolbarStyleSheet);
            if (QItemSelectionModel* selectionModel = m_navList->selectionModel()) {
                selectionModel->clear();
                selectionModel->clearCurrentIndex();
                if (!originalNavSelection.isEmpty())
                    selectionModel->select(originalNavSelection, QItemSelectionModel::Select);
                if (originalNavCurrentIndex.isValid())
                    selectionModel->setCurrentIndex(originalNavCurrentIndex, QItemSelectionModel::NoUpdate);
            }
        });

        restoreStep([&] {
            for (int i = 0; i < m_sectionBanners.size(); ++i) {
                QLabel* banner = m_sectionBanners.at(i);
                if (!banner) continue;
                if (i < originalBannerText.size()) banner->setText(originalBannerText.at(i));
                if (i < originalBannerHidden.size()) banner->setVisible(!originalBannerHidden.at(i));
            }
        });

        restoreStep([&] {
            for (int i = 0; i < originalStyleSheetWidgets.size(); ++i) {
                QWidget* w = originalStyleSheetWidgets.at(i); // QPointer converts to null if destroyed
                if (!w) continue;
                if (i < originalStyleSheetValues.size()) w->setStyleSheet(originalStyleSheetValues.at(i));
            }
        });

        restoreStep([&] {
            if (!m_sidebarDock) return;
            m_sidebarDock->setMaximumWidth(QWIDGETSIZE_MAX);
            m_sidebarDock->setMinimumWidth(originalMinimumWidth);
            m_sidebarDock->setMaximumWidth(originalMaximumWidth);
            m_sidebarDock->resize(originalWidth, originalHeight);
            m_sidebarDock->setVisible(originalDockVisible);
            if (auto* mainWindow = qobject_cast<QMainWindow*>(window())) {
                mainWindow->resizeDocks(QList<QDockWidget*>{m_sidebarDock}, QList<int>{originalWidth}, Qt::Horizontal);
            }
        });

        restoreStep([&] {
            if (!originalWindow) return;
            originalWindow->setMinimumWidth(originalWindowMinimumWidth);
            originalWindow->setMaximumWidth(originalWindowMaximumWidth);
            originalWindow->resize(originalWindowWidth, originalWindowHeight);
            originalWindow->setVisible(originalWindowVisible);
        });

        restoreStep([&] { flushLayout(m_sidebarDock); });
    };

    ScopeRestore restoreGuard(restoreState);

    // ---------------- Shell checks ----------------
    QString shellPage = kShellPage;
    int shellSection = m_activeSection;
    int shellWidth = originalWidth;

    try {
        if (!m_sidebarExpanded) setSidebarSection(m_activeSection >= 0 ? m_activeSection : 0);
        shellSection = m_activeSection;
        flushLayout(m_sidebarDock);

        shellWidth = m_sidebarDock->width();
        check(report, m_sidebarDock->minimumWidth() != m_sidebarDock->maximumWidth(),
              shellPage, kShellExpandedWidthNotFixed, shellWidth,
              QStringLiteral("expanded minimumWidth=%1 maximumWidth=%2; setFixedWidth makes them equal")
                  .arg(m_sidebarDock->minimumWidth()).arg(m_sidebarDock->maximumWidth()),
              shellSection);
        check(report, m_sidebarDock->minimumWidth() < m_sidebarDock->maximumWidth(),
              shellPage, kShellMinimumWidthAllowsResize, shellWidth,
              QStringLiteral("expanded minimumWidth=%1 maximumWidth=%2; no resize range")
                  .arg(m_sidebarDock->minimumWidth()).arg(m_sidebarDock->maximumWidth()),
              shellSection);
        // QMainWindow clamps a dock maximum set before show to
        // QWIDGETSIZE_MAX>>5 (524287); plain widgets keep the full value.
        // Either is effectively unbounded for a dock.
        check(report, m_sidebarDock->maximumWidth() >= (QWIDGETSIZE_MAX >> 5),
              shellPage, kShellMaximumWidthIsUnbounded, shellWidth,
              QStringLiteral("expanded maximumWidth=%1; expected >=%2 (Qt dock clamp) or QWIDGETSIZE_MAX=%3")
                  .arg(m_sidebarDock->maximumWidth()).arg(QWIDGETSIZE_MAX >> 5).arg(QWIDGETSIZE_MAX),
              shellSection);

        // Page switch preserves an explicitly chosen expanded width.
        const int rememberedSection = m_activeSection >= 0 ? m_activeSection : 0;
        const int otherSection = pageCount > 1 ? (rememberedSection + 1) % pageCount : rememberedSection;
        const int requestedWidth = m_navWidth + kInspectorWideWidth;
        if (QWidget* win = window()) {
            win->setMinimumWidth(1);
            win->resize(qMax(win->width(), requestedWidth + kInspectorDefaultWidth), win->height());
        }
        applyTotalWidth(requestedWidth); // uses currently selected page
        // applyTotalWidth doesn't call setSidebarSection; width is already expanded.
        const int widthBeforeSwitch = m_sidebarDock->width();
        setSidebarSection(otherSection); // production currently resets width; test checks
        flushLayout(m_sidebarDock);
        check(report, m_sidebarDock->width() == widthBeforeSwitch,
              shellPage, kShellPageSwitchPreservesWidth, widthBeforeSwitch,
              QStringLiteral("width before page switch=%1 after=%2 requested=%3")
                  .arg(widthBeforeSwitch).arg(m_sidebarDock->width()).arg(requestedWidth),
              otherSection);

        applyTotalWidth(requestedWidth);
        const int widthBeforeCollapse = m_sidebarDock->width();
        const int activeBeforeCollapse = m_activeSection >= 0 ? m_activeSection : 0;
        setSidebarSection(m_activeSection); // collapse current page
        flushLayout(m_sidebarDock);
        check(report, m_sidebarDock->width() == m_navWidth,
              shellPage, kShellCollapsedWidth, m_navWidth,
              QStringLiteral("collapsed width=%1 minimumWidth=%2 maximumWidth=%3 expected=m_navWidth=%4")
                  .arg(m_sidebarDock->width()).arg(m_sidebarDock->minimumWidth())
                  .arg(m_sidebarDock->maximumWidth()).arg(m_navWidth),
              m_activeSection);

        setSidebarSection(activeBeforeCollapse); // restore expanded, same remembered page
        flushLayout(m_sidebarDock);
        check(report, m_sidebarDock->width() == widthBeforeCollapse,
              shellPage, kShellCollapseRestorePreservesWidth, widthBeforeCollapse,
              QStringLiteral("width before collapse=%1 restored=%2 collapsedRequestedRestore=m_navWidth+kInspectorWideWidth")
                  .arg(widthBeforeCollapse).arg(m_sidebarDock->width()),
              activeBeforeCollapse);
    } catch (const std::exception& e) {
        check(report, false, shellPage, kLayoutNoHorizontalOverflow, shellWidth,
              QStringLiteral("shell checks exception: %1").arg(QString::fromStdString(e.what())), shellSection);
    } catch (...) {
        check(report, false, shellPage, kLayoutNoHorizontalOverflow, shellWidth,
              QStringLiteral("shell checks unknown exception"), shellSection);
    }

    // ---------------- Registration checks ----------------
    try {
        QStringList actualTitles;
        QStringList actualIds;
        for (int section = 0; section < m_sectionStack->count(); ++section) {
            actualTitles.append(registeredTitle(m_navList, section));
            if (section < m_navList->count()) {
                QListWidgetItem* item = m_navList->item(section);
                actualIds.append(item ? item->data(Qt::UserRole + 2).toString() : QString());
            }
        }

        QStringList sortedActual = actualTitles;
        QStringList sortedExpected = kOriginalTitles;
        sortedActual.sort();
        sortedExpected.sort();

        check(report, actualTitles.size() == kOriginalTitles.size() && actualTitles == kOriginalTitles,
              kRegistrationPage, kRegistrationExistingOrder, m_sidebarDock->width(),
              QStringLiteral("actualTitlesInOrder={%1}; expected={%2}").arg(actualTitles.join(QStringLiteral("|")),
                                                                            kOriginalTitles.join(QStringLiteral("|"))),
              -1);
        check(report, actualTitles.size() == kOriginalTitles.size() && sortedActual == sortedExpected,
              kRegistrationPage, kRegistrationRegisteredNames, m_sidebarDock->width(),
              QStringLiteral("actualTitles={%1}; expected={%2}").arg(sortedActual.join(QStringLiteral("|")),
                                                                     sortedExpected.join(QStringLiteral("|"))),
              -1);

        QSet<QString> uniqueIds;
        for (int section = 0; section < actualIds.size(); ++section) {
            const QString id = actualIds.at(section);
            const bool idOK = !id.isEmpty() && !uniqueIds.contains(id);
            check(report, idOK, registeredTitle(m_navList, section), kRegistrationStableId,
                  m_sidebarDock->width(),
                  QStringLiteral("stable id Qt::UserRole+2 is %1; registration is numeric; ids={%2}")
                      .arg(id.isEmpty() ? QStringLiteral("<empty>") : id, actualIds.join(QStringLiteral("|"))),
                  section);
            uniqueIds.insert(id);
        }
    } catch (const std::exception& e) {
        check(report, false, kRegistrationPage, kRegistrationRegisteredNames, m_sidebarDock->width(),
              QStringLiteral("registration checks exception: %1").arg(QString::fromStdString(e.what())), -1);
    } catch (...) {
        check(report, false, kRegistrationPage, kRegistrationRegisteredNames, m_sidebarDock->width(),
              QStringLiteral("registration checks unknown exception"), -1);
    }

    // ---------------- All registered pages ----------------
    QList<LayoutSignature> sharedSignatures;
    QList<LayoutSignature> pageRootSignatures;

    for (int section = 0; section < pageCount; ++section) {
        const QString pageName = registeredTitle(m_navList, section);
        const int currentWidth = m_sidebarDock->width();

        try {
            ensureSectionPage(section);
            showSection(section);

            QWidget* wrapper = m_sectionStack->widget(section);
            QScrollArea* scroll = wrapper ? wrapper->findChild<QScrollArea*>() : nullptr;
            QWidget* content = scroll ? scroll->widget() : nullptr;
            QWidget* scanRoot = content ? content : wrapper;

            // Snapshot original per-page hidden/FullWidth/custom state before
            // any test resize, palette event, layout activation, or rendering.
            const QList<QWidget*> trackedWidgets = snapshotWidgets(wrapper);
            const QList<bool> hiddenBefore = snapshotHidden(trackedWidgets);
            QList<QString> styleSheetsBefore;
            for (QWidget* w : trackedWidgets) styleSheetsBefore.append(w ? w->styleSheet() : QString());
            QList<QWidget*> fullWidthBefore = fullWidthWidgets(scanRoot);
            QList<int> fullWidthMinimumsBefore;
            QList<int> fullWidthMaximumsBefore;
            for (QWidget* w : fullWidthBefore) {
                fullWidthMinimumsBefore.append(w ? w->minimumWidth() : 0);
                fullWidthMaximumsBefore.append(w ? w->maximumWidth() : 0);
            }
            QScrollBar* savedHScroll = scroll ? scroll->horizontalScrollBar() : nullptr;
            QScrollBar* savedVScroll = scroll ? scroll->verticalScrollBar() : nullptr;
            const int savedHScrollValue = savedHScroll ? savedHScroll->value() : 0;
            const int savedVScrollValue = savedVScroll ? savedVScroll->value() : 0;

            ScopeRestore restorePerPage([&] {
                for (int i = 0; i < trackedWidgets.size(); ++i) {
                    QWidget* w = trackedWidgets.at(i);
                    if (!w) continue;
                    w->setVisible(!hiddenBefore.at(i));
                    if (i < styleSheetsBefore.size()) w->setStyleSheet(styleSheetsBefore.at(i));
                }
                for (int i = 0; i < fullWidthBefore.size(); ++i) {
                    QWidget* w = fullWidthBefore.at(i);
                    if (!w) continue;
                    w->setMinimumWidth(fullWidthMinimumsBefore.at(i));
                    w->setMaximumWidth(fullWidthMaximumsBefore.at(i));
                }
                if (savedHScroll) savedHScroll->setValue(savedHScrollValue);
                if (savedVScroll) savedVScroll->setValue(savedVScrollValue);
            });

            applyTotalWidth(m_navWidth + kInspectorDefaultWidth);
            flushLayout(m_sectionStack);

            check(report, scroll != nullptr, pageName, kPageResponsiveForm,
                  kInspectorDefaultWidth, QStringLiteral("registered page has no QScrollArea"), section);
            check(report, content != nullptr, pageName, kPageResponsiveForm,
                  kInspectorDefaultWidth, QStringLiteral("QScrollArea has no content; placeholder remains"), section);
            check(report, m_sectionBuilt.size() > section && m_sectionBuilt.at(section) != 0,
                  pageName, kPageResponsiveForm, kInspectorDefaultWidth,
                  QStringLiteral("ensureSectionPage did not mark/build real page"), section);

            checkResponsiveForm(report, pageName, scanRoot, kInspectorDefaultWidth, section);
            checkNoFixedResponsiveLabels(report, pageName, scanRoot, kInspectorDefaultWidth, section);
            checkAutoNormalization(report, pageName, scanRoot, kInspectorDefaultWidth, section);
            checkFullWidth(report, pageName, scanRoot, kInspectorDefaultWidth, section);

            // Regression: layout-item rows moved into collapsible bodies
            // must stay alive, visible, and inside their owning group
            // (Run/Step/Cancel/Pause buttons live in the Run group frame).
            if (pageName == QStringLiteral("CFD")) {
                auto* runHeaderBtn = scanRoot->findChild<QToolButton*>(QStringLiteral("runHeader"));
                QWidget* runFrame = nullptr;
                for (QObject* a = runHeaderBtn ? runHeaderBtn->parent() : nullptr; a; a = a->parent()) {
                    if (a->objectName() == QStringLiteral("collapsibleGroup")) { runFrame = qobject_cast<QWidget*>(a); break; }
                }
                for (const char* btnName : {"initBtn", "runBtn", "cancelBtn", "pauseBtn", "stepBtn"}) {
                    QWidget* btn = scanRoot->findChild<QWidget*>(QString::fromUtf8(btnName));
                    bool inRunGroup = false;
                    for (QObject* a = btn ? btn->parent() : nullptr; a && !inRunGroup; a = a->parent())
                        inRunGroup = (a == runFrame);
                    check(report, btn != nullptr && btn->isVisible() && inRunGroup, pageName,
                          kPageConditionalVisibilityPreserved, kInspectorDefaultWidth,
                          QStringLiteral("CFD run-control button %1 missing, hidden, or outside Run group").arg(btnName),
                          section);
                }
            }

            QWidget* pageRoot = scroll ? scroll->parentWidget() : wrapper;
            if (QLayout* pageRootLayout = pageRoot ? pageRoot->layout() : nullptr) {
                const QMargins pageRootMargins = pageRootLayout->contentsMargins();
                check(report, pageRootMargins == QMargins(0, 0, 0, 0), pageName,
                      kPageSharedMarginsSpacing, kInspectorDefaultWidth,
                      QStringLiteral("page-root margins={%1}; expected shared zero margins").arg(marginsString(pageRootMargins)),
                      section);
                LayoutSignature pageSignature{pageName, section, true, pageRootMargins, pageRootLayout->spacing(),
                                              pageRootLayout->spacing(), pageRootLayout->spacing()};
                pageRootSignatures.append(pageSignature); // shared spacing verdict is aggregate cross-page equality below
            } else {
                check(report, false, pageName, kPageSharedMarginsSpacing, kInspectorDefaultWidth,
                      QStringLiteral("no page-root layout margins/spacing to inspect"), section);
                pageRootSignatures.append(LayoutSignature{pageName, section, false});
            }

            if (QVBoxLayout* rootLayout = scanRoot ? qobject_cast<QVBoxLayout*>(scanRoot->layout()) : nullptr) {
                // Content-root margins/spacing are checked across pages below.
                LayoutSignature signature{pageName, section, true, rootLayout->contentsMargins(), rootLayout->spacing(),
                                          rootLayout->spacing(), rootLayout->spacing()};
                sharedSignatures.append(signature);
            } else if (scanRoot && scanRoot->layout()) {
                LayoutSignature signature{pageName, section, true, scanRoot->layout()->contentsMargins(), scanRoot->layout()->spacing(),
                                          scanRoot->layout()->spacing(), scanRoot->layout()->spacing()};
                sharedSignatures.append(signature);
            } else {
                check(report, false, pageName, kPageSharedMarginsSpacing, kInspectorDefaultWidth,
                      QStringLiteral("no content-root layout margins/spacing to inspect"), section);
                sharedSignatures.append(LayoutSignature{pageName, section, false});
            }

            // Render at minimum/default/wide inspector widths (plus m_navWidth).
            for (int inspectorWidth : kInspectorWidths) {
                applyTotalWidth(m_navWidth + inspectorWidth);
                flushLayout(m_sectionStack);
                if (scroll && scroll->viewport()) scroll->viewport()->repaint();
                QApplication::processEvents();

                const bool renderedWidthReached = m_sidebarDock->width() == m_navWidth + inspectorWidth;
                const int viewportWidth = scroll && scroll->viewport() ? scroll->viewport()->width() : 0;
                const int contentMinimumWidth = content ? content->minimumSizeHint().width() : 0;
                const bool fullWidthAnywhere = !fullWidthWidgets(content).isEmpty();
                const bool horizontalScrollClear = scroll && scroll->horizontalScrollBar()
                    && scroll->horizontalScrollBar()->maximum() == 0;
                const bool ordinaryClear = ordinaryHorizontalScrollClear(scroll, content);
                const bool renderedContentFits = !content
                    || (fullWidthAnywhere ? ordinaryClear : contentMinimumWidth <= viewportWidth || horizontalScrollClear);
                const QString widthCheckName = inspectorWidth == kInspectorMinWidth ? kLayoutMinimumWidth
                    : inspectorWidth == kInspectorDefaultWidth ? kLayoutDefaultWidth
                    : kLayoutWideWidth;

                checkRenderedWidth(report, pageName, scroll, content, inspectorWidth, widthCheckName,
                                   renderedWidthReached, renderedContentFits, ordinaryClear, section);
                checkNoHorizontalOverflow(report, pageName, scroll, content, inspectorWidth, section);

                if (inspectorWidth == kInspectorWideWidth) {
                    checkSharedAlignment(report, pageName, scanRoot, inspectorWidth, section);
                }

                if (inspectorWidth == kInspectorDefaultWidth) {
                    // Re-run shared checks after actual rendering at default width.
                    checkResponsiveForm(report, pageName, scanRoot, inspectorWidth, section);
                    checkNoFixedResponsiveLabels(report, pageName, scanRoot, inspectorWidth, section);
                }
            }

            // Palette change must not hide/show, clear, or resize responsive
            // content; hard-coded styles are re-polished without layout changes.
            applyTotalWidth(m_navWidth + kInspectorDefaultWidth);
            flushLayout(m_sectionStack);
            const int paletteMinimumWidth = m_sidebarDock->minimumWidth();
            const int paletteMaximumWidth = m_sidebarDock->maximumWidth();
            const int paletteWidth = m_sidebarDock->width();
            const int paletteSection = m_activeSection;
            const bool paletteExpanded = m_sidebarExpanded;
            const QList<bool> hiddenBeforePalette = snapshotHidden(trackedWidgets);
            QScrollBar* paletteHScroll = scroll ? scroll->horizontalScrollBar() : nullptr;
            const int paletteHScrollMaximumBefore = paletteHScroll ? paletteHScroll->maximum() : 0;
            const int paletteHScrollValueBefore = paletteHScroll ? paletteHScroll->value() : 0;

            // Deliver PaletteChange explicitly; no rendered/conditional state
            // may change and no explicitly sized custom widget may be cleared.
            QEvent paletteEvent(QEvent::PaletteChange);
            QApplication::sendEvent(this, &paletteEvent);
            QApplication::processEvents();

            const bool paletteMinimumOK = m_sidebarDock->minimumWidth() == paletteMinimumWidth;
            const bool paletteMaximumOK = m_sidebarDock->maximumWidth() == paletteMaximumWidth;
            const bool paletteWidthOK = m_sidebarDock->width() == paletteWidth;
            const bool paletteSectionOK = m_activeSection == paletteSection;
            const bool paletteExpandedOK = m_sidebarExpanded == paletteExpanded;
            const bool paletteHiddenOK = hiddenStateMatches(trackedWidgets, hiddenBeforePalette);
            bool paletteLayoutPreserved = paletteMinimumOK && paletteMaximumOK && paletteWidthOK
                && paletteSectionOK && paletteExpandedOK && paletteHiddenOK;
            bool paletteScrollOK = !paletteHScroll
                || (paletteHScroll->maximum() == paletteHScrollMaximumBefore
                    && paletteHScroll->value() == paletteHScrollValueBefore);
            check(report, paletteLayoutPreserved && paletteScrollOK, pageName, kLayoutPaletteChange,
                  kInspectorDefaultWidth,
                  QStringLiteral("palette change preserves layout/hidden/section/expanded/scroll; layout=%1 scroll=%2 hScrollMax=%3 min=%4 max=%5 width=%6 section=%7 expanded=%8 hidden=%9")
                      .arg(paletteLayoutPreserved ? 1 : 0).arg(paletteScrollOK ? 1 : 0)
                      .arg(paletteHScroll ? paletteHScroll->maximum() : -1)
                      .arg(paletteMinimumOK ? 1 : 0).arg(paletteMaximumOK ? 1 : 0).arg(paletteWidthOK ? 1 : 0)
                      .arg(paletteSectionOK ? 1 : 0).arg(paletteExpandedOK ? 1 : 0).arg(paletteHiddenOK ? 1 : 0),
                  section);

            // (Pre-restore hidden-state comparison intentionally omitted:
            // inspection itself may transiently toggle widgets; the
            // post-restore check below is the restoration invariant.)
            check(report, fullWidthBefore.size() == fullWidthWidgets(scanRoot).size(),
                  pageName, kFullWidthCustomMinimumsPreserved, kInspectorDefaultWidth,
                  QStringLiteral("FullWidth child count changed"), section);
            for (int i = 0; i < fullWidthBefore.size(); ++i) {
                QWidget* w = fullWidthBefore.at(i);
                if (!w) continue;
                check(report, w->minimumWidth() == fullWidthMinimumsBefore.at(i)
                          && w->maximumWidth() == fullWidthMaximumsBefore.at(i),
                      pageName, kFullWidthCustomMinimumsPreserved, kInspectorDefaultWidth,
                      QStringLiteral("FullWidth custom minimums changed min %1->%2 max %3->%4")
                          .arg(fullWidthMinimumsBefore.at(i)).arg(w->minimumWidth())
                          .arg(fullWidthMaximumsBefore.at(i)).arg(w->maximumWidth()),
                      section);
            }

            restorePerPage.restoreNow();
            check(report, hiddenStateMatches(trackedWidgets, hiddenBefore), pageName,
                  kPageConditionalVisibilityPreserved, kInspectorDefaultWidth,
                  QStringLiteral("original explicit hidden-state restoration failed"), section);
            bool fullWidthRestored = fullWidthBefore.size() == fullWidthWidgets(scanRoot).size();
            for (int i = 0; i < fullWidthBefore.size() && fullWidthRestored; ++i) {
                QWidget* w = fullWidthBefore.at(i);
                if (!w) continue;
                if (w->minimumWidth() != fullWidthMinimumsBefore.at(i)
                    || w->maximumWidth() != fullWidthMaximumsBefore.at(i)) fullWidthRestored = false;
            }
            check(report, fullWidthRestored, pageName, kFullWidthCustomMinimumsPreserved,
                  kInspectorDefaultWidth, QStringLiteral("original FullWidth custom minimums restoration failed"), section);

            report.pagesInspected.append(section);
        } catch (const std::exception& e) {
            check(report, false, pageName, kLayoutNoHorizontalOverflow, currentWidth,
                  QStringLiteral("page inspection exception: %1").arg(QString::fromStdString(e.what())), section);
            check(report, false, pageName, kPageResponsiveForm, currentWidth,
                  QStringLiteral("page inspection did not complete"), section);
        } catch (...) {
            check(report, false, pageName, kLayoutNoHorizontalOverflow, currentWidth,
                  QStringLiteral("page inspection unknown exception"), section);
            check(report, false, pageName, kPageResponsiveForm, currentWidth,
                  QStringLiteral("page inspection did not complete"), section);
        }
    }

    try {
    if (!pageRootSignatures.isEmpty()) {
        const bool pageRootSharedOK = sharedMarginsSpacingContractOK(pageRootSignatures);
        check(report, pageRootSharedOK, kRegistrationPage, kPageSharedMarginsSpacing,
              kInspectorDefaultWidth,
              QStringLiteral("page-root margins + spacing shared across all registered pages; contractOK=%1").arg(pageRootSharedOK ? 1 : 0),
              -1);
    }

    // Shared margins/spacing across ordinary pages. Cross-page equality +
    // intrinsic shared invariants; never infer a passing baseline from whichever
    // value happens to occur most often. Scenario-specific no-content pages are
    // checked separately; no production style is changed.
    if (!sharedSignatures.isEmpty()) {
        QList<LayoutSignature> validSignatures;
        for (const LayoutSignature& sig : sharedSignatures) {
            if (sig.valid) validSignatures.append(sig);
        }
        const bool contractOK = sharedMarginsSpacingContractOK(sharedSignatures);
        QString referenceKey = validSignatures.isEmpty() ? QString() : validSignatures.first().key();
        for (const LayoutSignature& sig : sharedSignatures) {
            const bool intrinsicOK = sig.margins.left() == sig.margins.right()
                && sig.margins.top() == sig.margins.bottom()
                && sig.horizontalSpacing == sig.verticalSpacing
                && (sig.spacing < 0 || sig.horizontalSpacing < 0 || sig.spacing == sig.horizontalSpacing)
                && (sig.spacing < 0 || sig.verticalSpacing < 0 || sig.spacing == sig.verticalSpacing);
            // Per-page verdict: a differing page fails itself, not every page.
            const bool pageOK = sig.valid && sig.key() == referenceKey && intrinsicOK;
            check(report, pageOK,
                  sig.page, kPageSharedMarginsSpacing, kInspectorDefaultWidth,
                  QStringLiteral("shared content root margins/spacing key={%1}; reference={%2}; margins={%3} spacing=%4 horizontalSpacing=%5 verticalSpacing=%6 contractOK=%7")
                      .arg(sig.key(), referenceKey, marginsString(sig.margins)).arg(sig.spacing)
                      .arg(sig.horizontalSpacing).arg(sig.verticalSpacing).arg(contractOK ? 1 : 0),
                  sig.section);
        }
    }

    checkSyntheticSharedPage(report);
    checkSyntheticFullWidth(report);
    } catch (const std::exception& e) {
        check(report, false, kSyntheticPage, kPageSharedMarginsSpacing, kInspectorDefaultWidth,
              QStringLiteral("shared/synthetic checks exception: %1").arg(QString::fromStdString(e.what())), -1);
    } catch (...) {
        check(report, false, kSyntheticPage, kPageSharedMarginsSpacing, kInspectorDefaultWidth,
              QStringLiteral("shared/synthetic checks unknown exception"), -1);
    }

    restoreState();
    restoreGuard.dismiss();

    try {
    const bool shellPointerOK = m_sidebarDock == originalSidebarDock
        && m_sectionStack == originalSectionStack && m_navList == originalNavList;
    // Qt clamps a dock maximum set before show to QWIDGETSIZE_MAX>>5; the
    // snapshot may hold the unclamped default. Accept the clamped value.
    const bool shellSizeOK = m_sidebarDock->minimumWidth() == originalMinimumWidth
        && (m_sidebarDock->maximumWidth() == originalMaximumWidth
            || (originalMaximumWidth >= (QWIDGETSIZE_MAX >> 5)
                && m_sidebarDock->maximumWidth() >= (QWIDGETSIZE_MAX >> 5)))
        && m_sidebarDock->width() == originalWidth
        && (!m_sidebarDock->isHidden()) == originalDockVisible;
    const bool shellStateOK = m_activeSection == originalActiveSection
        && m_sidebarExpanded == originalExpanded
        && m_sectionStack->currentIndex() == originalCurrentIndex
        && (!m_sectionStack->isHidden()) == originalStackVisible
        && m_sectionBuilt == originalBuilt
        && m_plotWindow == originalPlotWindow
        && m_monitorWired == originalMonitorWired
        && m_cfdPage == originalCfdPage
        && m_streamlinesPage == originalStreamlinesPage
        && m_planeSectionPage == originalPlaneSectionPage;
    const bool shellWindowOK = (!originalWindow ||
        (originalWindow->minimumWidth() == originalWindowMinimumWidth
         && originalWindow->maximumWidth() == originalWindowMaximumWidth
         && originalWindow->width() == originalWindowWidth
         && originalWindow->height() == originalWindowHeight
         && (!originalWindow->isHidden()) == originalWindowVisible));
    const bool shellRestored = shellPointerOK && shellSizeOK && shellStateOK && shellWindowOK;
    bool navRestored = m_navList->styleSheet() == originalNavStyleSheet;
    const bool settingsRestored = !m_settings || m_settings->getSidebarWidth() == originalSettingsSidebarWidth;
    if (m_topToolbar) navRestored = navRestored && m_topToolbar->styleSheet() == originalTopToolbarStyleSheet;
    for (int i = 0; i < originalStyleSheetWidgets.size(); ++i) {
        QWidget* w = originalStyleSheetWidgets.at(i);
        const QString originalValue = i < originalStyleSheetValues.size() ? originalStyleSheetValues.at(i) : QString();
        if (!w) {
            if (!originalValue.isEmpty()) navRestored = false;
            continue;
        }
        if (w->styleSheet() != originalValue) navRestored = false;
    }
    if (QItemSelectionModel* selectionModel = m_navList->selectionModel()) {
        navRestored = navRestored && selectionModel->currentIndex() == originalNavCurrentIndex
            && selectionModel->selection() == originalNavSelection;
    }
    for (int row = 0; row < originalNavItemData.size() && navRestored; ++row) {
        QListWidgetItem* item = m_navList->item(row);
        if (!item) { navRestored = false; break; }
        for (int role : navRoles) {
            if (item->data(role) != originalNavItemData.at(row).value(role)) {
                navRestored = false;
                break;
            }
        }
    }
    for (int i = 0; i < m_sectionBanners.size() && navRestored; ++i) {
        QLabel* banner = m_sectionBanners.at(i);
        if (!banner) continue;
        if (i < originalBannerText.size() && banner->text() != originalBannerText.at(i)) navRestored = false;
        if (i < originalBannerHidden.size() && banner->isHidden() != originalBannerHidden.at(i)) navRestored = false;
    }
    checkNoThrow([&] {
        check(report, shellRestored && navRestored && settingsRestored, kShellPage, kPageConditionalVisibilityPreserved,
              originalWidth,
              QStringLiteral("original minimumWidth/maximumWidth/width/section/expanded/stack/nav/lazy state restored; shell=%1 nav=%2 settings=%3 (ptr=%4 size=%5 state=%6 win=%7 min=%8/%9 max=%10/%11 w=%12/%13 vis=%14)")
                  .arg(shellRestored ? 1 : 0).arg(navRestored ? 1 : 0).arg(settingsRestored ? 1 : 0)
                  .arg(shellPointerOK ? 1 : 0).arg(shellSizeOK ? 1 : 0).arg(shellStateOK ? 1 : 0).arg(shellWindowOK ? 1 : 0)
                  .arg(m_sidebarDock->minimumWidth()).arg(originalMinimumWidth)
                  .arg(m_sidebarDock->maximumWidth()).arg(originalMaximumWidth)
                  .arg(m_sidebarDock->width()).arg(originalWidth)
                  .arg((!m_sidebarDock->isHidden()) == originalDockVisible ? 1 : 0),
              originalActiveSection);
    });
    } catch (const std::exception& e) {
        restoreState();
        checkNoThrow([&] {
            check(report, false, kShellPage, kPageConditionalVisibilityPreserved, originalWidth,
                  QStringLiteral("restoration verification exception: %1").arg(QString::fromStdString(e.what())),
                  originalActiveSection);
        });
    } catch (...) {
        restoreState();
        checkNoThrow([&] {
            check(report, false, kShellPage, kPageConditionalVisibilityPreserved, originalWidth,
                  QStringLiteral("restoration verification unknown exception"), originalActiveSection);
        });
    }

    QTextStream(stdout) << "SIDEBAR_LAYOUT_SWEEP pages=" << report.pagesInspected.size()
                        << " checks=" << report.checksRun.size()
                        << " violations=" << report.violations << "\n";
    QTextStream(stdout).flush();

    return report.violations;
}
