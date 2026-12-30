#pragma once

#include <QFont>
#include <QIcon>
#include <QSizePolicy>
#include <QString>
#include <QToolButton>
#include <QWidget>

#include <functional>

class QCheckBox;
class QListWidget;
class QPushButton;
class QDialog;
class QDialogButtonBox;
class QFormLayout;
class QFrame;
class QGroupBox;
class QLabel;
class QVBoxLayout;

// One place for the visual rules shared by every dialog and code-built sidebar
// page. Fusion supplies the chrome; these helpers only normalize the parts the
// project has historically re-created per dialog: spacing, label typography,
// the mono face for numeric values, and the Ok/Cancel (plus Reset Defaults)
// button row.
namespace uikit {

inline constexpr int kLabelWidth = 72;
inline constexpr int kSpinWidth = 110;
inline constexpr int kComboWidth = 150;

inline constexpr int kDialogMargin = 12;
inline constexpr int kDialogSpacing = 10;
inline constexpr int kGroupMargin = 8;
inline constexpr int kGroupSpacing = 4;

// The only non-default face in the app: fixed-pitch digits so residual and
// coefficient columns do not wander as values change width. `factor` is
// relative to the base font (11/12 by default), so it follows text scaling.
QFont mono(qreal factor = 11.0 / 12.0);

// Mark a numeric editor so the sidebar typography pass uses the mono face.
// Only line edits and spin boxes are marked; combos stay proportional.
void markNumeric(QWidget* w);

// Apply the central sidebar type scale to an existing widget tree. Labels are
// role-based (header/note/label, with *Header as a .ui compatibility marker);
// numeric editors use mono, other controls use the base face. Call after the
// content tree is fully built.
void applyTypography(QWidget* root);

// Section caption: the shared header face (DemiBold, title case, tracked).
// Used by header() and by the collapsible section buttons so the two can
// never drift apart.
QLabel* header(const QString& text, QWidget* parent = nullptr);
// Muted line: palette Dark, wrapped, one step smaller than body text. Use
// for captions and hints, not for values the user must read as data.
QLabel* note(const QString& text, QWidget* parent = nullptr);
// 1 px rules. Palette-driven so they follow light/dark without a stylesheet.
QFrame* hline(QWidget* parent = nullptr);
QFrame* vline(QWidget* parent = nullptr);

// Fixed-width numeric field with the mono face. Works for any widget type.
template <typename W>
W* numeric(W* w, int width = kSpinWidth) {
    w->setFixedWidth(width);
    w->setFont(mono());
    markNumeric(w);
    return w;
}

// Sidebar rows are ~200px wide after the fixed 72px label. Dialog-width
// controls overflow there, so sidebar fields stretch to the remaining space.
template <typename W>
W* sidebarControl(W* w, int minWidth = 60) {
    w->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    w->setMinimumWidth(minWidth);
    w->setMaximumWidth(QWIDGETSIZE_MAX);
    return w;
}

template <typename W>
W* sidebarNumeric(W* w, int minWidth = 60) {
    sidebarControl(w, minWidth);
    w->setFont(mono());
    markNumeric(w);
    return w;
}

// The one form preset: right-aligned labels, fixed fields, no row wrapping.
QFormLayout* form(QWidget* host);

// Bounds grid: "Min"/"Max" column headers, X/Y (and optional Z) row labels.
// Used for domain bounds (3D) and plot axis bounds (2D) so the input blocks
// look identical everywhere.
QWidget* boundsGrid(QWidget* parent, QWidget* minX, QWidget* maxX,
                    QWidget* minY, QWidget* maxY,
                    QWidget* minZ = nullptr, QWidget* maxZ = nullptr);
// Group box plus its form. `out` receives the form (may be null).
QGroupBox* group(const QString& title, QFormLayout** out = nullptr);

// Ok/Cancel, with an optional third "Reset Defaults" button. Accepted/rejected
// are wired here so no dialog re-implements it. `beforeAccept` returns false to
// keep the dialog open (validation).
QDialogButtonBox* buttons(QDialog* dlg, bool resetDefaults = false,
                          std::function<bool()> beforeAccept = {});

// Margins, spacing, modality and the wheel guard. Call after the dialog's
// layout exists and all children are built. minW/minH <= 0 leave that
// dimension alone.
void prepareDialog(QDialog* dlg, int minW = 560, int minH = 0);

// Re-apply every non-empty stylesheet under `root`. Stylesheets that use
// palette(...) cache the resolved colour at polish time, so after a light/dark
// theme switch the widgets would otherwise keep the old colour. Re-setting the
// same sheet forces a repolish and a fresh resolve.
void repolishTheme(QWidget* root);

// Rasterise an SVG at 32px, replacing the ICON_INK placeholder with the
// palette's ink colour. QSvgRenderer paints "currentColor" black, which is
// invisible on a dark toolbar.
QIcon themedIcon(const QString& path);

// Compact sidebar list row: [checkbox] [label] [trash] — checkbox toggles
// visibility natively (OS themed checkmark), trash is a flat icon button.
// Returns the row widget; *outEye and *outDel receive the controls so callers
// set labels/tooltips and their own callbacks. The eye checkbox is checkable.
QWidget* listRow(const QString& label, QCheckBox** outEye = nullptr,
                 QPushButton** outDel = nullptr, QWidget* parent = nullptr);

// Paint listRow selection with native palette roles (Highlight background +
// HighlightedText label), so custom row widgets follow the OS light/dark
// theme exactly like native item text. Call after (re)building rows and on
// currentRowChanged.
void refreshListSelection(QListWidget* list);

// Toolbar icon button with a popup menu. Native QToolButton chrome and
// MenuButtonPopup behaviour; the icon toggles the mode, the arrow opens the
// panel. Use this for future mode buttons that carry a settings menu.
class MenuPanelButton : public QToolButton {
public:
    explicit MenuPanelButton(QWidget* parent = nullptr);
};

} // namespace uikit