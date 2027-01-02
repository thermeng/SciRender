#include "main_window.h"
#include "ui_main_window.h"
#include <QTextEdit>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QFontDatabase>
#include "animation_export_dialog.h"
#include "ui/widgets/plot_window.h"
#include "ui/panel_helpers.h"
#include "ui/uikit.h"
#include "io/stl_writer.h"
#include <cmath>
#include <QApplication>
#include <QClipboard>
#include <QMenuBar>
#include <QMenu>
#include <QProgressDialog>
#include <QMessageBox>
#include <QDialog>
#include <QFormLayout>
#include <QDialogButtonBox>
#include <QWidgetAction>
#include <QStatusBar>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QProgressBar>
#include <QScrollArea>
#include <QLabel>
#include <QToolButton>
#include <QPushButton>
#include <QSpinBox>
#include <QSlider>
#include <QDoubleSpinBox>
#include <QComboBox>
#include <QLineEdit>
#include <QFrame>
#include <QSettings>
#include <QStyleFactory>
#include <QStyleHints>
#include <QAbstractItemView>
#include <QFile>
#include <QPainter>
#include <QTextStream>
#include <QDesktopServices>
#include <QDragEnterEvent>
#include <QMimeData>
#include <QUrl>
#include <QResizeEvent>
#include <QFileDialog>
#include <QMessageBox>
#include <QShortcut>
#include <iostream>
#include <QActionGroup>
#include <QAction>
#include <QStyle>
#include <algorithm>
#include <QStyledItemDelegate>

// Render ANSI SGR-coloured log lines (from solver/quality reports) into the
// plain-text Solver Output widget while preserving exact spacing.
static void appendAnsiText(QTextEdit* edit, const QString& text) {
    if (!edit) return;
    QTextCursor cur = edit->textCursor();
    cur.movePosition(QTextCursor::End);
    bool bold = false;
    bool hasFg = false;
    QColor fg;
    QTextCharFormat fmt;
    auto rebuild = [&]() {
        fmt = QTextCharFormat();
        if (bold) fmt.setFontWeight(QFont::Bold);
        if (hasFg) fmt.setForeground(fg);
    };
    int i = 0;
    while (i < text.size()) {
        const int esc = text.indexOf(QChar('\x1b'), i);
        if (esc < 0) {
            cur.insertText(text.mid(i), fmt);
            break;
        }
        if (esc > i) cur.insertText(text.mid(i, esc - i), fmt);
        if (esc + 1 >= text.size() || text[esc + 1] != '[') {
            cur.insertText(QString(QChar('\x1b')), fmt);
            i = esc + 1;
            continue;
        }
        const int m = text.indexOf('m', esc + 2);
        if (m < 0) {
            cur.insertText(text.mid(esc), fmt);
            break;
        }
        const QString params = text.mid(esc + 2, m - (esc + 2));
        for (const QString& token : params.split(';')) {
            bool ok = false;
            const int code = token.toInt(&ok);
            if (!ok) continue;
            switch (code) {
                case 0: bold = false; hasFg = false; break;
                case 1: bold = true; break;
                case 22: bold = false; break;
                case 31: case 91: fg = QColor("#C62828"); hasFg = true; break;
                case 32: case 92: fg = QColor("#2E7D32"); hasFg = true; break;
                case 33: case 93: fg = QColor("#EF6C00"); hasFg = true; break;
                case 34: case 94: fg = QColor("#1565C0"); hasFg = true; break;
                case 35: case 95: fg = QColor("#6A1B9A"); hasFg = true; break;
                case 36: case 96: fg = QColor("#00838F"); hasFg = true; break;
                case 39: hasFg = false; break;
                default: break;
            }
        }
        rebuild();
        i = m + 1;
    }
    edit->setTextCursor(cur);
}

// Helper: Does a widget want typing/navigation keys (so viewport shortcuts
// must stay out of the way)?

static bool navFocusIsEditor(QWidget* w) {
    return w && (qobject_cast<QLineEdit*>(w) ||
                 qobject_cast<QComboBox*>(w) || qobject_cast<QSpinBox*>(w) ||
                 qobject_cast<QDoubleSpinBox*>(w));
}

// Shared panel helpers live in ui/panel_helpers (used by every session page).
using sb::kSidebarWidth;


// Nav list delegate: keeps the label left-aligned and pins the warning badge
// to the right edge of the (narrower) rail without reflowing on toggle.

#ifdef _WIN32
#endif

class NavListDelegate : public QStyledItemDelegate {
public:
    explicit NavListDelegate(QObject* parent = nullptr) : QStyledItemDelegate(parent) {}
    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        QStyleOptionViewItem opt = option;
        initStyleOption(&opt, index);
        // Draw the standard background/selection/text (label only).
        QStyle* style = opt.widget ? opt.widget->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, opt.widget);

        const bool available = index.data(Qt::UserRole + 1).toBool();
        if (available) return;

        const QString badge = QString::fromUtf8("\u26A0");
        painter->save();
        painter->setFont(opt.font);
        painter->setPen((opt.state & QStyle::State_Selected)
                            ? opt.palette.color(QPalette::HighlightedText)
                            : opt.palette.color(QPalette::WindowText));
        const QRect badgeRect = opt.rect.adjusted(0, 0, -12, 0);
        painter->drawText(badgeRect, Qt::AlignRight | Qt::AlignVCenter, badge);
        painter->restore();
    }
};

// MainWindow

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent)
    , ui(new Ui::MainWindow) {
    ui->setupUi(this);

    m_settings = new RenderSettings(this);
    m_settings->restoreStateFromSettings();

    // Viewport + toolbar + histogram split (histogram is now docked, not floating)
    auto* viewportContainer = new QWidget;
    m_viewportContainer = viewportContainer;
    auto* vbox = new QVBoxLayout(viewportContainer);
    vbox->setContentsMargins(0, 0, 0, 0);
    vbox->setSpacing(0);

    m_viewport = new ViewportWidget(m_settings->getMsaaSamples(), this);
    m_viewport->setSettings(m_settings);
    vbox->addWidget(m_viewport, 1);

    // Plot: dockable viewport constrained to original viewport location.
    // Inner QMainWindow hosts viewport + plot so plot can only dock around the
    // viewport (Left/Right/Top/Bottom of central area) ÃƒÂ¢Ã¢â€šÂ¬Ã¢â‚¬Â never before the sidebar.
    m_centralHost = new QMainWindow(this);
    m_centralHost->setObjectName("CentralHost");
    m_centralHost->setWindowFlags(Qt::Widget);
    m_centralHost->setDockNestingEnabled(true);
    m_centralHost->setDockOptions(QMainWindow::AnimatedDocks | QMainWindow::AllowNestedDocks);
    m_centralHost->setCentralWidget(viewportContainer);

    m_histContainer = new QWidget;
    m_histContainer->setMinimumSize(320, 180);
    auto* histLay = new QVBoxLayout(m_histContainer);
    histLay->setContentsMargins(0, 0, 0, 0);
    histLay->setSpacing(0);
    // PlotWindow built lazily by ensurePlotWindow() on first dock show.

    m_plotDock = new QDockWidget(tr("Plots"), m_centralHost);
    m_plotDock->setObjectName("PlotDock");
    m_plotDock->setWidget(m_histContainer);
    m_plotDock->setAllowedAreas(Qt::AllDockWidgetAreas);
    // No Floatable ÃƒÂ¢Ã¢â€šÂ¬Ã¢â‚¬Â plot must stay docked inside central host (original viewport location)
    m_plotDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetFloatable);
    m_centralHost->addDockWidget(Qt::RightDockWidgetArea, m_plotDock); // default: horizontally beside scene
    m_plotDock->hide();
    connect(m_plotDock, &QDockWidget::visibilityChanged, this, [this](bool v) {
        if (v) ensurePlotWindow();
        m_histogramVisible = v; m_settings->setLineProbeWindowOpen(v);
    });

    // Solver output: docked text panel at bottom of viewport area.
    m_outputSink = new SolverOutputSink(this);
    m_outputSink->install();

    m_solverOutputContainer = new QWidget(m_centralHost);
    auto* solLay = new QVBoxLayout(m_solverOutputContainer);
    solLay->setContentsMargins(0, 0, 0, 0);
    solLay->setSpacing(0);

    m_solverOutputText = new QTextEdit(m_solverOutputContainer);
    m_solverOutputText->setReadOnly(true);
    // Solver/quality tables are column-aligned plain text; use the platform
    // fixed-width font so spaces line up.
    m_solverOutputText->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_solverOutputText->setLineWrapMode(QTextEdit::NoWrap);
    m_solverOutputText->setContextMenuPolicy(Qt::CustomContextMenu);
    solLay->addWidget(m_solverOutputText, 1);

    m_solverOutputDock = new QDockWidget(tr("Solver Output"), m_centralHost);
    m_solverOutputDock->setObjectName("SolverOutputDock");
    m_solverOutputDock->setWidget(m_solverOutputContainer);
    m_solverOutputDock->setAllowedAreas(Qt::BottomDockWidgetArea | Qt::TopDockWidgetArea);
    m_solverOutputDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetClosable);
    m_centralHost->addDockWidget(Qt::BottomDockWidgetArea, m_solverOutputDock);

    connect(m_solverOutputText, &QWidget::customContextMenuRequested, this,
            [this](const QPoint& pos) {
        if (!m_solverOutputText) return;
        QMenu menu(this);
        QAction* copySel = menu.addAction(tr("Copy Selection"));
        copySel->setEnabled(m_solverOutputText->textCursor().hasSelection());
        QAction* copyAll = menu.addAction(tr("Copy All"));
        menu.addSeparator();
        QAction* wrap = menu.addAction(tr("Word Wrap"));
        wrap->setCheckable(true);
        wrap->setChecked(m_solverOutputText->lineWrapMode() != QTextEdit::NoWrap);
        menu.addSeparator();
        QAction* selectAll = menu.addAction(tr("Select All"));
        QAction* clear = menu.addAction(tr("Clear"));
        QAction* chosen = menu.exec(m_solverOutputText->viewport()->mapToGlobal(pos));
        if (!chosen) return;
        if (chosen == copySel) m_solverOutputText->copy();
        else if (chosen == copyAll) QApplication::clipboard()->setText(m_solverOutputText->toPlainText());
        else if (chosen == wrap) m_solverOutputText->setLineWrapMode(
            wrap->isChecked() ? QTextEdit::WidgetWidth : QTextEdit::NoWrap);
        else if (chosen == selectAll) m_solverOutputText->selectAll();
        else if (chosen == clear) m_solverOutputText->clear();
    });
    connect(m_outputSink, &SolverOutputSink::text, this, [this](const QString& t) {
        appendAnsiText(m_solverOutputText, t);
    }, Qt::QueuedConnection);

    setCentralWidget(m_centralHost);
    setDockNestingEnabled(true);
    setDockOptions(QMainWindow::AnimatedDocks | QMainWindow::AllowNestedDocks);

    // Accept drops
    setAcceptDrops(true);
    setupMenus();
    setupTopToolbar();
    if (m_topToolbar) {
        // A real toolbar of the inner host, not a widget inside the viewport
        // container: QMainWindow lays toolbars out above the dock areas, so the
        // Plots dock starts below the toolbar instead of beside it.
        m_centralHost->addToolBar(Qt::TopToolBarArea, m_topToolbar);
    }
    setupSidebar();
    setupTimers();
    setupKeyboardShortcuts();
    connectSettings();
    updateStatusBar();

    // Save state on quit
    connect(qApp, &QCoreApplication::aboutToQuit, m_settings, &RenderSettings::saveStateToSettings);
}

MainWindow::~MainWindow() {
    delete ui;
}


// Menus

void MainWindow::setupMenus() {
    auto* menuBar = this->menuBar();

    // File menu
    auto* fileMenu = ui->menuFile;
    fileMenu->addAction("&Open Mesh...", this, &MainWindow::openMesh);
    fileMenu->addAction("&Reload", this, &MainWindow::reloadMesh);
    fileMenu->addSeparator();

    auto* recentMenu = fileMenu->addMenu("Open &Recent");
    connect(recentMenu, &QMenu::aboutToShow, this, [recentMenu, this]() {
        recentMenu->clear();
        auto files = m_settings->getRecentFiles();
        if (files.isEmpty()) {
            auto* emptyAction = recentMenu->addAction("(No recent files)");
            emptyAction->setEnabled(false);
            return;
        }
        for (const auto& f : files) {
            recentMenu->addAction(f, this, [this, f]() { openRecent(f); });
        }
        recentMenu->addSeparator();
        recentMenu->addAction("Clear Recent Files", this, &MainWindow::clearRecentFiles);
    });

    m_clearAction = fileMenu->addAction("&Clear", this, &MainWindow::clearMeshes);
    if (m_clearAction) m_clearAction->setEnabled(m_settings->getHasMeshLoaded());
    fileMenu->addSeparator();
    fileMenu->addAction("&Export Solution...", this, [this]() { ensureCfdPage()->onExport(); });
    m_exportStlAction = fileMenu->addAction("&Export Remeshed Surface Mesh...", this, &MainWindow::exportStl);
    m_exportCgnsAction = fileMenu->addAction("&Export Generated CFD Mesh...", this, &MainWindow::exportCgns);
    fileMenu->addAction("&Save Case...", this, [this]() { ensureCfdPage()->onSaveCase(); });
    fileMenu->addAction("&Load Case...", this, [this]() { ensureCfdPage()->onLoadCase(); });
    fileMenu->addSeparator();
    fileMenu->addAction("E&xit", qApp, &QApplication::quit);

    // View menu
    auto* viewMenu = ui->menuView;
    m_viewMenu = viewMenu->addMenu("&Mesh View");
    connect(m_viewMenu, &QMenu::aboutToShow, this, [this]() {
        refreshViewOptions();
        syncViewToViewer();
    });
    viewMenu->addSeparator();
    viewMenu->addAction("&Mesh Info", this, [this]() { setSidebarSectionById("mesh-info"); });
    viewMenu->addAction("&Lighting", this, [this]() { setSidebarSectionById("lighting"); });
    viewMenu->addAction("&Clipping", this, [this]() { setSidebarSectionById("clipping"); });
    viewMenu->addSeparator();

    auto* cullGroup = new QActionGroup(this);
    cullGroup->setExclusive(true);
    auto* cullOff = cullGroup->addAction("Culling: Off");
    cullOff->setCheckable(true);
    cullOff->setChecked(m_settings->getCullMode() == 0);
    connect(cullOff, &QAction::triggered, m_settings, [this]() { m_settings->setCullMode(0); });

    auto* cullBack = cullGroup->addAction("Culling: Back faces");
    cullBack->setCheckable(true);
    cullBack->setChecked(m_settings->getCullMode() == 1);
    connect(cullBack, &QAction::triggered, m_settings, [this]() { m_settings->setCullMode(1); });

    auto* cullFront = cullGroup->addAction("Culling: Front faces");
    cullFront->setCheckable(true);
    cullFront->setChecked(m_settings->getCullMode() == 2);
    connect(cullFront, &QAction::triggered, m_settings, [this]() { m_settings->setCullMode(2); });

    viewMenu->addActions(cullGroup->actions());
    viewMenu->addSeparator();

    auto* shadingGroup = new QActionGroup(this);
    shadingGroup->setExclusive(true);

    auto* flatAction = shadingGroup->addAction("Flat Shading");
    flatAction->setCheckable(true);
    flatAction->setChecked(m_settings->getFlatShading());
    connect(flatAction, &QAction::triggered, m_settings, [this]() { m_settings->setFlatShading(true); });

    auto* smoothAction = shadingGroup->addAction("Smooth Shading");
    smoothAction->setCheckable(true);
    smoothAction->setChecked(!m_settings->getFlatShading());
    connect(smoothAction, &QAction::triggered, m_settings, [this]() { m_settings->setFlatShading(false); });

    m_shadingGroup = shadingGroup;
    viewMenu->addActions(shadingGroup->actions());
    viewMenu->addSeparator();

    auto* fpsAction = viewMenu->addAction("FPS HUD");
    fpsAction->setCheckable(true);
    fpsAction->setChecked(m_settings->getShowFps());
    connect(fpsAction, &QAction::toggled, m_settings, &RenderSettings::setShowFps);

    auto* gizmoMenu = viewMenu->addMenu("&Gizmo");
    auto* gizmoShow = gizmoMenu->addAction("Show Gizmo");
    gizmoShow->setCheckable(true);
    gizmoShow->setChecked(m_settings->isGizmoVisible());
    connect(gizmoShow, &QAction::toggled, m_settings, &RenderSettings::setGizmoVisible);

    auto* gizmoNeg = gizmoMenu->addAction("Show Negative Axes");
    gizmoNeg->setCheckable(true);
    gizmoNeg->setChecked(m_settings->getGizmoShowNegative());
    connect(gizmoNeg, &QAction::toggled, m_settings, &RenderSettings::setGizmoShowNegative);

    auto* gizmoSizeMenu = gizmoMenu->addMenu("Size");
    auto* gizmoSizeGroup = new QActionGroup(this);
    gizmoSizeGroup->setExclusive(true);
    const char* gizmoSizeNames[] = {"Small", "Medium", "Large"};
    for (int i = 0; i < 3; ++i) {
        auto* a = gizmoSizeGroup->addAction(gizmoSizeNames[i]);
        a->setCheckable(true);
        a->setChecked(m_settings->getGizmoSizeChoice() == i);
        connect(a, &QAction::triggered, m_settings, [this, i]() { m_settings->setGizmoSizeChoice(i); });
        gizmoSizeMenu->addAction(a);
    }

    auto* gizmoCornerMenu = gizmoMenu->addMenu("Corner");
    auto* gizmoCornerGroup = new QActionGroup(this);
    gizmoCornerGroup->setExclusive(true);
    const char* gizmoCornerNames[] = {"Bottom Left", "Bottom Right", "Top Left", "Top Right"};
    for (int i = 0; i < 4; ++i) {
        auto* a = gizmoCornerGroup->addAction(gizmoCornerNames[i]);
        a->setCheckable(true);
        a->setChecked(m_settings->getGizmoCorner() == i);
        connect(a, &QAction::triggered, m_settings, [this, i]() { m_settings->setGizmoCorner(i); });
        gizmoCornerMenu->addAction(a);
    }

    viewMenu->addSeparator();
    viewMenu->addAction("&Reset Camera", m_settings, &RenderSettings::resetCamera);

    auto addColorAction = [this, viewMenu](const QString& label, QColorDialog** dlg,
                                           QColor (RenderSettings::*getter)() const,
                                           void (RenderSettings::*setter)(const QColor&)) {
        auto* act = viewMenu->addAction(label);
        connect(act, &QAction::triggered, this, [this, dlg, getter, setter]() {
            if (!*dlg) {
                *dlg = new QColorDialog((m_settings->*getter)(), this);
                (*dlg)->setOption(QColorDialog::ShowAlphaChannel, false);
                connect(*dlg, &QColorDialog::colorSelected, m_settings, setter);
            }
            (*dlg)->open();
        });
    };
    addColorAction("&Background Color...", &m_bgColorDialog,
                   &RenderSettings::getBgColorQml, &RenderSettings::setBgColorQml);
    addColorAction("&Text Color...", &m_textColorDialog,
                   &RenderSettings::getTextColorQml, &RenderSettings::setTextColorQml);

    auto* lodAction = viewMenu->addAction("&Level of detail (LOD)");
    lodAction->setCheckable(true);
    lodAction->setChecked(m_settings->getUseLod());
    connect(lodAction, &QAction::triggered, m_settings, [this, lodAction]() { m_settings->setUseLod(lodAction->isChecked()); });

    viewMenu->addSeparator();
    auto* msaaMenu = viewMenu->addMenu("&MSAA");
    auto* msaaGroup = new QActionGroup(this);
    msaaGroup->setExclusive(true);
    const char* msaaLabels[] = {"Off", "2x", "4x"};
    int msaaSamples[] = {0, 2, 4};
    for (int i = 0; i < 3; ++i) {
        auto* a = msaaGroup->addAction(QString::fromUtf8(msaaLabels[i]));
        a->setCheckable(true);
        a->setChecked(m_settings->getMsaaSamples() == msaaSamples[i]);
        msaaMenu->addAction(a);
        connect(a, &QAction::triggered, this, [this, s = msaaSamples[i]]() { m_settings->setMsaaSamples(s); recreateViewport(); });
    }

    viewMenu->addSeparator();
    auto* solverOutputAction = viewMenu->addAction("&Solver Output");
    solverOutputAction->setCheckable(true);
    solverOutputAction->setChecked(m_solverOutputDock && m_solverOutputDock->isVisible());
    connect(solverOutputAction, &QAction::triggered, this, [this](bool checked) {
        if (m_solverOutputDock) m_solverOutputDock->setVisible(checked);
    });
    if (m_solverOutputDock) {
        connect(m_solverOutputDock, &QDockWidget::visibilityChanged, solverOutputAction, &QAction::setChecked);
    }

    // Preferences menu: runtime Qt style + light/dark theme switch (persisted).
    {
        auto* prefMenu = new QMenu("&Preferences", this);
        menuBar->insertMenu(ui->menuHelp->menuAction(), prefMenu);

        auto* themeMenu = prefMenu->addMenu("&Theme");
        auto* themeGroup = new QActionGroup(this);
        themeGroup->setExclusive(true);
        const QList<QPair<QString, QString>> themes = {
            {QStringLiteral("system"), QStringLiteral("Follow System")},
            {QStringLiteral("light"), QStringLiteral("Light")},
            {QStringLiteral("dark"), QStringLiteral("Dark")},
        };
        const QString currentTheme =
            QSettings().value("appearance/theme", QStringLiteral("system")).toString();
        for (const auto& [key, label] : themes) {
            QAction* act = themeGroup->addAction(label);
            act->setCheckable(true);
            act->setChecked(key == currentTheme);
            connect(act, &QAction::triggered, this, [key]() {
                const Qt::ColorScheme scheme = key == "dark" ? Qt::ColorScheme::Dark
                    : key == "light" ? Qt::ColorScheme::Light
                                     : Qt::ColorScheme::Unknown;
                QGuiApplication::styleHints()->setColorScheme(scheme);
                QSettings().setValue("appearance/theme", key);
                for (QWidget* w : QApplication::topLevelWidgets())
                    uikit::repolishTheme(w);
            });
            themeMenu->addAction(act);
        }
        prefMenu->addSeparator();

        auto* styleMenu = prefMenu->addMenu("&Style");
        auto* styleGroup = new QActionGroup(this);
        styleGroup->setExclusive(true);
        const QList<QPair<QString, QString>> styles = {
            {QStringLiteral("fusion"), QStringLiteral("Fusion")},
            {QStringLiteral("windows"), QStringLiteral("Windows")},
            {QStringLiteral("windowsvista"), QStringLiteral("Windows Vista")},
            {QStringLiteral("windows11"), QStringLiteral("Windows 11")},
        };
        const QStringList available = QStyleFactory::keys();
        const QString currentStyle = qApp->style()->objectName().toLower();
        for (const auto& [key, label] : styles) {
            if (!available.contains(key, Qt::CaseInsensitive)) continue;
            QAction* act = styleGroup->addAction(label);
            act->setCheckable(true);
            act->setChecked(key == currentStyle);
            connect(act, &QAction::triggered, this, [key]() {
                if (auto* style = QStyleFactory::create(key)) {
                    qApp->setStyle(style);
                    QSettings().setValue("appearance/style", key);
                    for (QWidget* w : QApplication::topLevelWidgets()) {
                        w->style()->unpolish(w);
                        w->style()->polish(w);
                        w->update();
                    }
                }
            });
            styleMenu->addAction(act);
        }
    }

    // Help menu
    auto* helpMenu = ui->menuHelp;
    helpMenu->addAction("&Keyboard Shortcuts", this, &MainWindow::showShortcuts);
    helpMenu->addAction("&About SciRender", this, &MainWindow::showAbout);
    helpMenu->addSeparator();
    helpMenu->addAction("&Documentation", this, []() { QDesktopServices::openUrl(QUrl("https://github.com/thermeng/SciRender")); });
}


// Sidebar

// One table drives the nav labels, the panel-header title, and the section
// stack order. The labels used to live in two parallel arrays (navItems in
// setupSidebar, sectionNames in setSidebarSection) that had to be kept in sync
// by hand; a single table makes drift impossible and gives each section a
// place to declare what data it needs.
//
// Capability::Always sections are usable with whatever is loaded. Every other
// section is a visualizer that needs specific dataset contents: when those are
// absent the nav label gains a warning glyph and the page shows a reason banner.
//
// The capability drives the predicate; `unavailableReason` is deliberately
// per-section rather than per-capability. Two sections can need the same data
// and still describe it in their own terms ÃƒÂ¢Ã¢â€šÂ¬Ã¢â‚¬Â Volume and Slice Plane both need a
// 3D grid with a scalar field, but only one of them is volume rendering, and
// showing the wrong feature name on a page reads as a bug.
// NavCapability + PageSpec are declared in main_window.h.

// Seeded pages in original order. Runtime indices follow this order and are
// preserved; stable ids are the durable handles for lookup/navigation.
static const PageSpec kSeedPageSpecs[] = {
    { "mesh-info",       "Mesh Info",       NavCapability::Always,        nullptr },
    { "meshing",        "Meshing",        NavCapability::StlSurface,
      QT_TRANSLATE_NOOP("MainWindow", "Meshing needs an STL surface. Load an STL via File > Open Mesh.") },
    { "cfd",             "CFD",             NavCapability::CfdMesh,
      QT_TRANSLATE_NOOP("MainWindow", "CFD needs a runnable mesh. Load a CFD mesh (.msh/.cgns) or a case via File > Open Mesh / Load Case.") },
    { "reports",         "Reports",         NavCapability::Always,        nullptr },
    { "plots",           "Plots",           NavCapability::PlotData,
      QT_TRANSLATE_NOOP("MainWindow", "Histograms need a mesh with scalar data. "
                                      "Load a mesh with scalars, for example a .vtu.") },
    { "lighting",        "Lighting",        NavCapability::Always,        nullptr },
    { "clipping",        "Clipping",        NavCapability::Always,        nullptr },
    { "scalar",          "Scalar",          NavCapability::ScalarData,
      QT_TRANSLATE_NOOP("MainWindow", "Coloring by scalar needs a scalar field. "
                                      "Load a mesh with point or cell scalars.") },
    { "probe",           "Probe",           NavCapability::Always,        nullptr },
    { "vectors",         "Vectors",         NavCapability::VectorData,
      QT_TRANSLATE_NOOP("MainWindow", "Arrow glyphs and Surface LIC need a vector field. "
                                      "Load a mesh with point or cell vectors.") },
    { "streamlines",     "Streamlines",     NavCapability::StreamlineData,
      QT_TRANSLATE_NOOP("MainWindow", "Streamlines need a 3D mesh with node-based vectors. "
                                      "Load a .vtu with a 3D velocity field.") },
    { "volume",          "Volume",          NavCapability::VolumeData,
      QT_TRANSLATE_NOOP("MainWindow", "Volume rendering needs a 3D grid with a scalar field. "
                                      "Load a .vtu, .vts or .vti volume dataset.") },
    { "plane-section",   "Plane Section",   NavCapability::VolumeData,
      QT_TRANSLATE_NOOP("MainWindow", "Plane sections need a 3D volume mesh with a scalar field. "
                                      "Load a CFD case or a .vtu with 3D cells.") },
    { "isosurface",      "Isosurface",      NavCapability::IsosurfaceData,
      QT_TRANSLATE_NOOP("MainWindow", "Isosurface extraction needs a 3D grid with a scalar "
                                      "field to contour. Load a .vtu, .vts or .vti "
                                      "volume dataset.") },
    { "post-processing", "Post Processing", NavCapability::Always,        nullptr },
    { "animation",       "Animation",       NavCapability::SequenceData,
      QT_TRANSLATE_NOOP("MainWindow", "No time-series sequence loaded. "
                                      "Open a .pvd collection to animate frames.") },
    { "screenshot",      "Screenshot",      NavCapability::Always,        nullptr },
};


// U+26A0 WARNING SIGN, drawn by NavListDelegate on the right edge of the rail.


void MainWindow::setupSidebar() {
    m_sidebarDock = ui->sidebarDock;
    m_sidebarDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
    m_sidebarDock->setAllowedAreas(Qt::LeftDockWidgetArea);
    m_sidebarDock->setTitleBarWidget(new QWidget); // hide default title bar

    m_sidebarWidget = ui->sidebarContents;
    auto* mainLayout = qobject_cast<QHBoxLayout*>(m_sidebarWidget->layout());
    if (!mainLayout) {
        mainLayout = new QHBoxLayout(m_sidebarWidget);
        mainLayout->setContentsMargins(0, 0, 0, 0);
        mainLayout->setSpacing(0);
    }

    // --- Navigation list (left edge, text-based) ---
    m_navList = new QListWidget;
    // m_navList->setStyleSheet(
    //     "QListWidget { border: none; outline: none; background: transparent; }"
    //     "QListWidget::item { padding: 10px 12px; font-size: 13px; }"
    //     "QListWidget::item:selected { background: palette(highlight); color: palette(highlightedText); }"
    //     "QListWidget::item:hover:!selected { background: palette(midlight); }");

    m_navList->setStyleSheet(
    "QListWidget { border: none; outline: none; }"
    "QListWidget::item { padding: 10px 12px; font-size: 13px; }");

    m_navList->setFrameShape(QFrame::NoFrame);
    m_navList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_navList->setSelectionMode(QAbstractItemView::SingleSelection);
    m_navList->setFocusPolicy(Qt::NoFocus);
    m_navList->setItemDelegate(new NavListDelegate(m_navList));

    m_pageSpecs.assign(kSeedPageSpecs, kSeedPageSpecs + int(sizeof(kSeedPageSpecs) / sizeof(kSeedPageSpecs[0])));

    // Calculate width dynamically based on longest text + padding. The warning
    // suffix is always reserved, so a badge appearing later never re-measures
    // (which would reflow the dock and jump the user's sidebar under the cursor).
    QFontMetrics fm(m_navList->font());
    int maxTextWidth = 0;
    for (const auto& section : m_pageSpecs) {
        maxTextWidth = qMax(maxTextWidth, fm.horizontalAdvance(QString::fromUtf8(section.title)));
    }
    const int badgeWidth = fm.horizontalAdvance(QString::fromUtf8("\u26A0"));
    m_navWidth = maxTextWidth + badgeWidth + 24; // 12px padding each side

    for (const auto& section : m_pageSpecs) {
        const QString name = QString::fromUtf8(section.title);
        auto* item = new QListWidgetItem(name, m_navList);
        item->setData(Qt::UserRole, name); // pristine label, for badge toggling
        item->setData(Qt::UserRole + 1, true); // availability badge state
        item->setData(Qt::UserRole + 2, QString::fromUtf8(section.id)); // stable id
        item->setSizeHint(QSize(m_navWidth, 36));
    }
    m_navList->setFixedWidth(m_navWidth);

    connect(m_navList, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        const int row = m_navList->row(item);
        if (row >= 0) setSidebarSection(row);
    });

    // --- Section stack with panel header ---
    m_rightPanel = ui->rightPanel;
    auto* rightLayout = qobject_cast<QVBoxLayout*>(m_rightPanel->layout());
    if (!rightLayout) {
        rightLayout = new QVBoxLayout(m_rightPanel);
        rightLayout->setContentsMargins(0, 0, 0, 0);
        rightLayout->setSpacing(0);
    }

    // Stacked widget (section pages). Every page goes through addSectionPage so
    // each one gets the availability banner prepended in a single place, rather
    // than each build*Page() repeating the wrapper it already builds internally.
    m_sectionStack = new QStackedWidget;
    m_sectionBanners.resize(int(m_pageSpecs.size()));
    m_sectionFactories.assign(m_pageSpecs.size(), nullptr);
    m_sectionBuilt.assign(m_pageSpecs.size(), 0);

    // Lazy pages: factories run on first navigation instead of building
    // all section widget trees at launch (~30 MB saved; see ensureSectionPage).
    registerPageById("mesh-info", [this]() -> sidebar::SidebarPage* { return new sidebar::MeshInfoPage(m_settings); });
    registerPageById("lighting", [this]() -> sidebar::SidebarPage* { return new sidebar::LightingPage(m_settings); });
    registerPageById("clipping", [this]() -> sidebar::SidebarPage* { return new sidebar::ClippingPage(m_settings); });
    registerPageById("scalar", [this]() -> sidebar::SidebarPage* { return new sidebar::ScalarPage(m_settings); });
    registerPageById("probe", [this]() -> sidebar::SidebarPage* { return new sidebar::ProbePage(m_settings); });
    registerPageById("vectors", [this]() -> sidebar::SidebarPage* { return new sidebar::VectorsPage(m_settings); });
    registerPageById("streamlines", [this]() -> sidebar::SidebarPage* {
        auto* slPage = new sidebar::StreamlinesPage(m_settings);
        // The page marks the backend dirty itself; MainWindow only wakes the viewport.
        connect(slPage, &sidebar::StreamlinesPage::viewportUpdateRequested,
                this, [this] { if (m_viewport) m_viewport->update(); });
        return slPage;
    });
    registerPageById("volume", [this]() -> sidebar::SidebarPage* { return new sidebar::VolumePage(m_settings); });
    registerPageById("plane-section", [this]() -> sidebar::SidebarPage* { return new sidebar::PlaneSectionPage(m_settings); });
    registerPageById("isosurface", [this]() -> sidebar::SidebarPage* { return new sidebar::IsosurfacePage(m_settings); });
    registerPageById("post-processing", [this]() -> sidebar::SidebarPage* { return new sidebar::PostProcPage(m_settings); });
    registerPageById("screenshot", [this]() -> sidebar::SidebarPage* {
        auto* ssPage = new sidebar::ScreenshotPage(m_settings);
        connect(ssPage, &sidebar::ScreenshotPage::saveRequested, this, &MainWindow::saveScreenshot);
        return ssPage;
    });
    registerPageById("animation", [this]() -> sidebar::SidebarPage* {
        auto* animPage = new sidebar::AnimationPage(m_settings);
        connect(animPage, &sidebar::AnimationPage::exportRequested, this, &MainWindow::exportAnimation);
        return animPage;
    });
    // Animation badge re-evaluates on stateChanged regardless of page build state.
    connect(m_settings, &RenderSettings::animationStateChanged,
            this, &MainWindow::refreshSidebarCapabilityBadges);
    registerPageById("plots", [this]() -> sidebar::SidebarPage* {
        auto* plotsPage = new sidebar::PlotsPage(m_settings, ensurePlotWindow(), m_histogramVisible);
        connect(plotsPage, &sidebar::PlotsPage::viewportToggleRequested, this, &MainWindow::setHistogramVisible);
        if (m_plotDock)
            connect(m_plotDock, &QDockWidget::visibilityChanged, plotsPage,
                    [plotsPage](bool v) { plotsPage->setViewportVisible(v); });
        return plotsPage;
    });
    registerPageById("cfd", [this]() -> sidebar::SidebarPage* { return ensureCfdPage(); });
    registerPageById("meshing", [this]() -> sidebar::SidebarPage* {
        // The page is a view over the CFD controller (shared mesh/session), not
        // an owner: build the CFD page first so the controller lifetime is
        // guaranteed by the cached section page.
        return new sidebar::MeshingPage(m_settings, ensureCfdPage()->controller());
    });
    registerPageById("reports", [this]() -> sidebar::SidebarPage* {
        // Reports read the CFD controller's mesh and solution state and feed
        // the shared Monitor Plot (no private chart in the page).
        auto* page = new sidebar::ReportsPage(m_settings, ensureCfdPage()->controller(),
                                              ensurePlotWindow());
        connect(page, &sidebar::ReportsPage::monitorRequested, this, &MainWindow::showMonitor);
        return page;
    });

    // Registration order may differ from the visible PageSpec order. Rebuild
    // the stacked pages in PageSpec order so row -> page -> banner all agree.
    for (int i = 0; i < int(m_pageSpecs.size()); ++i) {
        if (i >= int(m_sectionBanners.size()) || !m_sectionBanners[i]) continue;
        QWidget* wrapper = m_sectionBanners[i]->parentWidget();
        if (!wrapper) continue;
        m_sectionStack->removeWidget(wrapper);
        m_sectionStack->insertWidget(i, wrapper);
    }

    rightLayout->addWidget(m_sectionStack, 1);
    m_sectionStack->setVisible(false);

    if (qEnvironmentVariableIsSet("SCIRENDER_UI_DUMP")) {
        QTimer::singleShot(2500, this, [this] {
            QFile dump(qEnvironmentVariable("SCIRENDER_UI_DUMP"));
            if (!dump.open(QIODevice::WriteOnly | QIODevice::Text)) return;
            QTextStream ts(&dump);
            ts << "navWidth=" << m_navWidth << " sidebarWidth=" << kSidebarWidth
               << " usableContent=" << (kSidebarWidth - 20) << "\n";
            for (int i = 0; i < m_sectionStack->count(); ++i) {
                const QString pageName = (i >= 0 && i < int(m_pageSpecs.size()))
                                             ? QString::fromUtf8(m_pageSpecs[i].id)
                                             : QStringLiteral("section-%1").arg(i);
                QWidget* page = m_sectionStack->widget(i);
                QScrollArea* sa = page->findChild<QScrollArea*>();
                if (!sa) { ts << pageName << ": no scrollarea\n"; continue; }
                 QWidget* c = sa->widget();
                 int need = c->minimumSizeHint().width();
                 ts << QString("%1 %2 need=%3 over=%4\n")
                       .arg(pageName, -13).arg(need > (kSidebarWidth - 20) ? "OVERFLOW" : "ok     ")
                       .arg(need, 4).arg(qMax(0, need - (kSidebarWidth - 20)), 4);
                 if (need > (kSidebarWidth - 40)) {
                    ts << "   -- breakdown --\n";
                    for (QWidget* ch : c->findChildren<QWidget*>()) {
                        if (!ch->objectName().isEmpty() || ch->layout())
                            ts << QString("      %1 %2 min=%3 minHint=%4\n")
                                  .arg(ch->objectName().isEmpty() ? QString("<anon>") : ch->objectName(), -28)
                                  .arg(ch->metaObject()->className(), -20)
                                  .arg(ch->minimumWidth()).arg(ch->minimumSizeHint().width());
                    }
                }
            }
        });
    }

    mainLayout->addWidget(m_navList);
    mainLayout->addWidget(m_rightPanel, 1);

    m_sidebarDock->setWidget(m_sidebarWidget);
    m_sidebarDock->setMinimumWidth(m_navWidth);
    // Launch at the expanded minimum width; the user can widen it by dragging.
    m_lastExpandedSidebarWidth = m_navWidth + sb::kInspectorMinWidth;
    addDockWidget(Qt::LeftDockWidgetArea, m_sidebarDock);

    setSidebarSectionById("mesh-info");
    refreshSidebarCapabilityBadges();
}


// Prepend the "why is this unavailable" banner to a section page and register
// it. Done here rather than inside each build*Page() so the pages stay unaware
// of the badge feature and every section gets one wrapper by construction.

void MainWindow::addSectionPage(int section, QWidget* page) {
    // page may be nullptr in lazy mode; ensureSectionPage() adds it later.
    auto* wrapper = new QWidget;
    auto* wrapperLayout = new QVBoxLayout(wrapper);
    wrapperLayout->setContentsMargins(0, 0, 0, 0);
    wrapperLayout->setSpacing(0);

    auto* banner = new QLabel;
    banner->setObjectName("sectionUnavailableBanner");
    banner->setWordWrap(true);
    // Full-bleed strip: it spans the panel and carries the accent bar, while
    // padding is tuned so the text lands on the pages' content column. Every
    // badged page uses leftMargin/rightMargin 10, so border-left (3) +
    // padding-left (7) puts the first glyph at exactly 10px, level with the
    // first control below. An inset plate would instead need
    // margin 10 + border 3 + padding 8 = 21px and hang out to the right.
    //
    // Set here rather than in applyThemeAwareStylesheets(): that only runs on a
    // QEvent::PaletteChange, which never fires at startup, so anything styled
    // only there is invisible until the user switches the OS theme. The
    // palette(mid) reference is resolved by Qt at paint time, so a one-shot
    // stylesheet still follows light/dark correctly.
    banner->setStyleSheet(
        "QLabel { background: palette(mid); color: #b26a00;"
        "border-left: 3px solid #d08700;"
        "padding: 6px 10px 6px 7px; margin: 8px 0 0 0; }");
    // Hidden by default; refreshSidebarCapabilityBadges() decides per dataset.
    banner->setVisible(false);
    wrapperLayout->addWidget(banner);
    if (page) wrapperLayout->addWidget(page, 1);

    // Lazy: page widget is added by ensureSectionPage() on first navigation.
    // A spacer keeps the wrapper layout valid until then.
    auto* spacer = new QWidget;
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    wrapperLayout->addWidget(spacer, 1);

    m_sectionBanners[section] = banner;
    m_sectionStack->addWidget(wrapper);
}

void MainWindow::registerSectionFactory(int section, std::function<sidebar::SidebarPage*()> factory) {
    const int count = int(m_pageSpecs.size());
    if (section < 0 || section >= count) return;
    if ((int)m_sectionFactories.size() != count) {
        m_sectionFactories.assign(m_pageSpecs.size(), nullptr);
        m_sectionBuilt.assign(m_pageSpecs.size(), 0);
    }
    m_sectionFactories[section] = std::move(factory);
    // Eager placeholder (banner + spacer only); the real page is built on
    // first navigation via ensureSectionPage().
    addSectionPage(section, nullptr);
}

void MainWindow::registerPageById(const QString& id,
                                  std::function<sidebar::SidebarPage*()> factory) {
    const int section = findSectionById(id);
    if (section >= 0) registerSectionFactory(section, std::move(factory));
}

// shortcut: append path is unexercised until the first post-seed page is
// registered; upgrade with a synthetic append test at that point.
int MainWindow::registerPage(PageSpec spec, std::function<sidebar::SidebarPage*()> factory) {
    const int section = int(m_pageSpecs.size());
    m_pageSpecs.push_back(spec);
    m_sectionFactories.push_back(std::move(factory));
    m_sectionBuilt.push_back(0);
    m_sectionBanners.push_back(nullptr);
    addSectionPage(section, nullptr);
    if (m_navList) {
        const QString name = QString::fromUtf8(spec.title);
        auto* item = new QListWidgetItem(name, m_navList);
        item->setData(Qt::UserRole, name);
        item->setData(Qt::UserRole + 1, true);
        item->setData(Qt::UserRole + 2, QString::fromUtf8(spec.id));
        item->setSizeHint(QSize(m_navWidth, 36));
    }
    return section;
}

int MainWindow::findSectionById(const QString& id) const {
    for (int i = 0; i < int(m_pageSpecs.size()); ++i) {
        if (QString::fromUtf8(m_pageSpecs[i].id) == id) return i;
    }
    return -1;
}

void MainWindow::setSidebarSectionById(const QString& id) {
    const int section = findSectionById(id);
    if (section >= 0) setSidebarSection(section);
}

void MainWindow::ensureSectionPage(int section) {
    const int count = int(m_pageSpecs.size());
    if (section < 0 || section >= count) return;
    if ((int)m_sectionBuilt.size() != count || m_sectionBuilt[section]) return;
    if (!m_sectionFactories[section]) return;
    m_sectionBuilt[section] = 1; // mark first: factory may re-enter navigation
    auto* page = m_sectionFactories[section]();
    if (!page) return;
    const QString id = QString::fromUtf8(m_pageSpecs[section].id);
    if (id == QStringLiteral("plane-section")) m_planeSectionPage = static_cast<sidebar::PlaneSectionPage*>(page);
    if (id == QStringLiteral("streamlines")) m_streamlinesPage = static_cast<sidebar::StreamlinesPage*>(page);
    if (id == QStringLiteral("cfd")) m_cfdPage = static_cast<sidebar::CfdCasePage*>(page);
    QWidget* wrapper = m_sectionStack->widget(section);
    if (auto* lay = qobject_cast<QVBoxLayout*>(wrapper->layout())) {
        // Replace the placeholder spacer with the real page.
        if (lay->count() > 1) {
            if (QWidget* spacer = lay->itemAt(1)->widget()) {
                lay->removeWidget(spacer);
                delete spacer;
            }
        }
        lay->addWidget(page, 1);
    } else {
        wrapper->setLayout(new QVBoxLayout(wrapper));
        wrapper->layout()->addWidget(page);
    }
}

PlotWindow* MainWindow::ensurePlotWindow() {
    if (m_plotWindow) return m_plotWindow;
    m_plotWindow = new PlotWindow(m_settings, m_histContainer);
    if (auto* lay = qobject_cast<QVBoxLayout*>(m_histContainer->layout()))
        lay->addWidget(m_plotWindow, 1);
    // The CFD page may already exist (opened from the File menu or before the
    // Plots page was ever visited); wire it now and replay any live samples.
    wireCfdMonitor();
    return m_plotWindow;
}

void MainWindow::syncMonitorHistoryToPlot() {
    if (!m_plotWindow || !m_cfdPage || !m_cfdPage->controller()) return;
    m_plotWindow->clearResiduals();
    for (const auto& pt : m_cfdPage->controller()->monitorHistorySnapshot()) {
        m_plotWindow->appendResidual(pt.iteration, pt.time, pt.dim, pt.continuity,
                                     pt.momU, pt.momV, pt.momW, pt.k, pt.omega,
                                     pt.maxYPlus, pt.hasTurbulence, pt.energy, pt.hasEnergy);
    }
    // Reports likewise: replay here (not only from ReportsPage, which is
    // built lazily and may not exist yet when a case is restored).
    m_plotWindow->clearReports();
    for (const auto& pt : m_cfdPage->controller()->reportHistorySnapshot()) {
        m_plotWindow->appendReportPoint(pt.series, static_cast<float>(pt.iteration),
                                        pt.time, static_cast<float>(pt.value));
    }
}

void MainWindow::wireCfdMonitor() {
    if (m_monitorWired || !m_cfdPage || !m_plotWindow) return;
    m_monitorWired = true;
    connect(m_cfdPage->controller(), &CfdController::reportSamplesRecorded, this,
            [this](const std::vector<cfd::ReportSample>& samples) {
                if (!m_plotWindow) return;
                for (const auto& sample : samples)
                    for (const auto& value : sample.values)
                        if (std::isfinite(value.value))
                            m_plotWindow->appendReportPoint(
                                QString::fromStdString(sample.specName) + ": "
                                    + QString::fromStdString(value.label),
                                static_cast<float>(sample.iteration), sample.time,
                                static_cast<float>(value.value));
            });
    connect(m_cfdPage->controller(), &CfdController::reportHistoryCleared, this,
            [this]() { if (m_plotWindow) m_plotWindow->clearReports(); });
    connect(m_cfdPage, &sidebar::CfdCasePage::residualSeriesUpdated, m_plotWindow,
            &PlotWindow::appendResidual);
    connect(m_cfdPage, &sidebar::CfdCasePage::residualsCleared, m_plotWindow,
            &PlotWindow::clearResiduals);
    connect(m_cfdPage, &sidebar::CfdCasePage::monitorHistoryRestored,
            this, &MainWindow::syncMonitorHistoryToPlot);
    // A run started (or a case loaded) before the plot surface existed already
    // has samples in the controller; seed the plot with them.
    syncMonitorHistoryToPlot();
}

sidebar::CfdCasePage* MainWindow::ensureCfdPage() {
    if (m_cfdPage) {
        if (QMenu* um = m_cfdPage->updateMenu()) {
            if (um->menuAction()->parent() != menuBar()) {
                QAction* before = ui->menuHelp ? ui->menuHelp->menuAction() : nullptr;
                if (before) menuBar()->insertMenu(before, um);
                else menuBar()->addMenu(um);
            }
        }
        ensureControllerWiring(m_cfdPage->controller());
        return m_cfdPage;
    }
    ensureSectionPage(findSectionById("cfd"));
    if (!m_cfdPage) {
        // Fallback if the cfd factory was not registered (should not happen).
        m_cfdPage = new sidebar::CfdCasePage(m_settings);
    }
    if (QMenu* um = m_cfdPage->updateMenu()) {
        if (um->menuAction()->parent() != menuBar()) {
                QAction* before = ui->menuHelp ? ui->menuHelp->menuAction() : nullptr;
                if (before) menuBar()->insertMenu(before, um);
                else menuBar()->addMenu(um);
            }
    }
    // Wire residual history into the plot window once both exist. The plot
    // window is lazy too, so this may run again from ensurePlotWindow().
    wireCfdMonitor();
    connect(m_cfdPage, &sidebar::CfdCasePage::runningChanged, this, [this](bool running) {
        if (running) showMonitor(2);
    });
    ensureControllerWiring(m_cfdPage->controller());
    return m_cfdPage;
}


// Controller wiring: export actions and the CFD page's data-gated nav badge.
// Wired the first time the CFD page (and therefore the shared controller)
// exists; until then there is no mesh to export or run.
void MainWindow::ensureControllerWiring(CfdController* ctrl) {
    if (m_exportActionsConnected || !m_exportStlAction || !ctrl) return;
    connect(ctrl, &CfdController::meshLoaded, this, &MainWindow::syncExportActions);
    connect(ctrl, &CfdController::meshGenerationStarted, this, &MainWindow::syncExportActions);
    connect(ctrl, &CfdController::meshGenerationFinished, this, &MainWindow::syncExportActions);
    connect(ctrl, &CfdController::progress, this, &MainWindow::syncExportActions);
    connect(ctrl, &CfdController::finished, this, &MainWindow::syncExportActions);
    connect(ctrl, &CfdController::failed, this, &MainWindow::syncExportActions);
    // Keep the CFD page's availability badge in sync with controller loads,
    // case loads and generation results.
    connect(ctrl, &CfdController::meshLoaded, this, &MainWindow::refreshSidebarCapabilityBadges);
    connect(ctrl, &CfdController::caseLoaded, this, &MainWindow::refreshSidebarCapabilityBadges);
    connect(ctrl, &CfdController::meshLoaded, this, [this]() { refreshViewOptions(); syncViewToViewer(); });
    connect(ctrl, &CfdController::meshGenerationFinished, this, [this]() { refreshViewOptions(); syncViewToViewer(); });
    connect(ctrl, &CfdController::stlSourceChanged, this, [this]() { refreshViewOptions(); syncViewToViewer(); });
    connect(ctrl, &CfdController::meshGenerationStarted, this, [this]() {
        showMeshProgress(0, tr("Preparing mesh..."));
    });
    connect(ctrl, &CfdController::meshGenerationProgress, this,
            [this](int percent, const QString& stage) {
                showMeshProgress(percent, mesherStageLabel(stage));
            });
    connect(ctrl, &CfdController::meshGenerationFinished, this, [this, ctrl](bool ok) {
        if (ok) {
            const auto& res = ctrl->meshResult();
            QString msg = tr("Done");
            if (res.mesh3)
                msg = tr("Done â€” %1 cells").arg(static_cast<qlonglong>(res.mesh3->nCells()));
            else if (res.renderMesh)
                msg = tr("Done â€” %1 triangles")
                          .arg(static_cast<qlonglong>(res.renderMesh->indices.size() / 3));
            finishMeshProgress(true, msg);
        } else {
            const QString err = ctrl->lastError();
            finishMeshProgress(false, err.isEmpty() ? tr("Failed") : tr("Failed: %1").arg(err));
        }
    });
    m_exportActionsConnected = true;
    syncExportActions();
}

void MainWindow::syncExportActions() {
    auto* ctrl = m_cfdPage ? m_cfdPage->controller() : nullptr;
    const bool idle = ctrl && !ctrl->isGenerating() && !ctrl->isRunning();
    if (m_exportStlAction)
        m_exportStlAction->setEnabled(idle && ctrl && !ctrl->previewSurface().tris.empty());
    if (m_exportCgnsAction)
        m_exportCgnsAction->setEnabled(idle && ctrl && ctrl->meshResult().mesh3 != nullptr);
}


// Is this section's backing data present? Empty reason means supported.

QString MainWindow::sectionUnavailableReason(int section) const {
    const PageSpec& s = m_pageSpecs[section];

    // The predicate and the wording are separate concerns: the capability says
    // what data is needed, the table says how this page describes it.
    bool available = false;
    switch (s.capability) {
        case NavCapability::Always:
            return {};
        case NavCapability::ScalarData:
            available = m_settings->hasMeshScalars();
            break;
        case NavCapability::VectorData:
            available = m_settings->hasMeshVectors() || m_settings->hasMeshCellVectors();
            break;
        case NavCapability::StreamlineData:
            // Streamlines integrate through node vectors on a 3D domain;
            // cell-only vectors and flat/surface meshes cannot be traced.
            available = m_settings->hasMeshVectors() && m_settings->hasVolumetricMesh();
            break;
        case NavCapability::VolumeData:
            available = m_settings->hasVolumeData();
            break;
        case NavCapability::IsosurfaceData:
            available = m_settings->getIsosurfaceAvailable();
            break;
        case NavCapability::PlotData:
            available = m_settings->getHasMeshLoaded() && m_settings->hasMeshScalars();
            break;
        case NavCapability::SequenceData:
            available = m_settings->anim()->hasSequence();
            break;
        case NavCapability::StlSurface: {
            const auto* ctrl = m_cfdPage ? m_cfdPage->controller() : nullptr;
            available = ctrl && !ctrl->stlSourcePath().isEmpty();
            break;
        }
        case NavCapability::CfdMesh: {
            const auto* ctrl = m_cfdPage ? m_cfdPage->controller() : nullptr;
            available = ctrl && ctrl->hasSession();
            break;
        }
    }

    if (available || !s.unavailableReason) return {};

    // Unstructured 3D meshes (the CFD path) support volume rendering, slices
    // and isosurfaces through their cells. Reaching here for one means it has
    // no scalar field (handled by the generic reason below) or no 3D cells.
    if (m_settings->getHasMeshLoaded() &&
        (s.capability == NavCapability::VolumeData ||
         s.capability == NavCapability::IsosurfaceData)) {
        const QString type = m_settings->getMeshDataType();
        const bool unstructured =
            type.contains(QLatin1String("UNSTRUCTURED"), Qt::CaseInsensitive) ||
            type.compare(QLatin1String("CFD MESH"), Qt::CaseInsensitive) == 0;
        if (unstructured && !m_settings->hasUnstructuredVolumeCells()) {
            return tr("Volume rendering, slice planes and isosurfaces need a "
                      "3D volume mesh. The loaded mesh has no 3D cells "
                      "(2D or surface data).");
        }
    }

    return tr(s.unavailableReason);
}


// Re-evaluate every section against the current dataset: append or strip the
// warning glyph on the nav label, set the generic tooltip, and refresh the
// banner text on all pages (including hidden ones, so switching sections never
// shows a stale reason).

void MainWindow::refreshSidebarCapabilityBadges() {
    if (!m_navList) return;

    for (int section = 0; section < int(m_pageSpecs.size()); ++section) {
        auto* item = m_navList->item(section);
        if (!item) continue;

        const QString base = item->data(Qt::UserRole).toString();
        const QString reason = sectionUnavailableReason(section);
        const bool available = reason.isEmpty();

        item->setText(base);
        item->setData(Qt::UserRole + 1, available);
        item->setToolTip(available ? QString()
                                   : tr("Not available for the current dataset"));

        if (section < m_sectionBanners.size()) {
            QLabel* banner = m_sectionBanners[section];
            if (banner) {
                banner->setText(reason);
                banner->setVisible(!available);
            }
        }
    }
}








// Sidebar section switching

void MainWindow::setSidebarSection(int section) {
    if (section < 0 || section >= int(m_pageSpecs.size())) return;

    const bool wasExpanded = m_sidebarExpanded;
    const int expandedMinimumWidth = m_navWidth + sb::kInspectorMinWidth;

    if (m_activeSection == section && m_sidebarExpanded) {
        // expanded -> collapsed: remember the current expanded width.
        m_lastExpandedSidebarWidth = std::max(m_sidebarDock->width(), expandedMinimumWidth);
        m_activeSection = -1;
        m_sidebarExpanded = false;
        m_sectionStack->setVisible(false);
        m_navList->clearSelection();
        m_navList->setCurrentRow(-1);

        // Collapsed rail stays at exactly the nav width.
        m_sidebarDock->setFixedWidth(m_navWidth); // collapsed rail may stay fixed
        m_sidebarDock->resize(m_navWidth, m_sidebarDock->height());
    } else if (section >= 0) {
        ensureSectionPage(section);
        m_sidebarExpanded = true;
        m_sectionStack->setCurrentIndex(section);
        m_sectionStack->setVisible(true);
        m_navList->blockSignals(true);
        m_navList->setCurrentRow(section, QItemSelectionModel::ClearAndSelect);
        m_navList->blockSignals(false);
        m_activeSection = section;

        if (!wasExpanded) {
            // collapsed -> expanded: restore last expanded width. Unbounded
            // maximum first, so the minimum never exceeds the maximum.
            m_sidebarDock->setMaximumWidth(QWIDGETSIZE_MAX);
            m_sidebarDock->setMinimumWidth(expandedMinimumWidth);
            const int restoreWidth = std::max(m_lastExpandedSidebarWidth, expandedMinimumWidth);
            m_sidebarDock->resize(restoreWidth, m_sidebarDock->height());
            resizeDocks(QList<QDockWidget*>{m_sidebarDock}, QList<int>{restoreWidth}, Qt::Horizontal);
        }
        // Expanded -> expanded page changes keep the user's width as-is;
        // only enforce the expanded minimum.
        if (m_sidebarExpanded && m_sidebarDock->width() < expandedMinimumWidth) {
            m_sidebarDock->resize(expandedMinimumWidth, m_sidebarDock->height());
            resizeDocks(QList<QDockWidget*>{m_sidebarDock}, QList<int>{expandedMinimumWidth},
                        Qt::Horizontal);
        }
    }
    m_settings->setSidebarWidth(m_sidebarExpanded ? m_sidebarDock->width() : m_navWidth);
    updatePlaneManipulatorTarget();
}


// Timers

void MainWindow::setupTimers() {
    // Auto-rotate (30fps azimuth nudge)
    connect(&m_autoRotateTimer, &QTimer::timeout, m_settings, [this]() { m_settings->azimuth(0.6); });
    m_autoRotateTimer.setInterval(33);
    connect(m_settings, &RenderSettings::viewChanged, this, [this](ChangeFlags) {
        bool shouldRun = m_settings->getAutoRotate();
        if (shouldRun && !m_autoRotateTimer.isActive()) m_autoRotateTimer.start();
        else if (!shouldRun && m_autoRotateTimer.isActive()) m_autoRotateTimer.stop();
    });

    // FPS HUD continuous repaint
    connect(&m_fpsTimer, &QTimer::timeout, m_viewport, QOverload<>::of(&QWidget::update));
    m_fpsTimer.setInterval(16);
    connect(m_settings, &RenderSettings::viewChanged, this, [this](ChangeFlags) {
        bool shouldRun = m_settings->getShowFps();
        if (shouldRun && !m_fpsTimer.isActive()) m_fpsTimer.start();
        else if (!shouldRun && m_fpsTimer.isActive()) m_fpsTimer.stop();
    });

    // Particle animation
    connect(&m_particleTimer, &QTimer::timeout, m_viewport, QOverload<>::of(&QWidget::update));
    m_particleTimer.setInterval(16);
    connect(m_settings, &RenderSettings::viewChanged, this, [this](ChangeFlags) {
        bool shouldRun = m_settings->getShowParticles() && m_settings->getShowStreamlines();
        if (shouldRun && !m_particleTimer.isActive()) m_particleTimer.start();
        else if (!shouldRun && m_particleTimer.isActive()) m_particleTimer.stop();
    });
}


// Top toolbar (display toggles)

void MainWindow::setupTopToolbar() {
    m_topToolbar = new QToolBar(this);
    m_topToolbar->setMovable(false);
    m_topToolbar->setStyleSheet(
    "QToolBar {"
    "    border: none;"
    "    padding: 2px;"
    "    spacing: 2px;"
    "    background: palette(window);"
    "}"
    "QToolButton {"
    "    background: transparent;"
    "    border: 1px solid transparent;"
    "    border-radius: 4px;"
    "    color: palette(button-text);"
    "}"
    "QToolButton:hover {"
    "    background: palette(midlight);"
    "    border: 1px solid palette(mid);"
    "}"
    "QToolButton:pressed {"
    "    background: transparent;"
    "    border: 1px solid palette(dark);" // Gives a clean sunken/bordered click effect
    "}"
    "QToolButton:checked {"
    "    background: palette(midlight);"
    "    border: 1px solid palette(mid);"
    "    color: palette(button-text);"
    "}"
    "QToolButton:checked:hover {"
    "    background: palette(midlight);"
    "    border: 1px solid palette(dark);"
    "}"
    "QToolButton:disabled {"
    "    color: palette(shadow);"
    "}"
);

    m_topToolbar->setIconSize(QSize(32, 32));
    m_topToolbar->setFixedHeight(40);

    auto addPanelButton = [&](const QString& icon, const QString& tip, bool checked,
                              const std::function<void(QVBoxLayout*)>& populate) -> QToolButton* {
        auto* btn = new uikit::MenuPanelButton(m_topToolbar);
        btn->setIcon(uikit::themedIcon(icon));
        btn->setToolTip(tip);
        btn->setChecked(checked);

        auto* menu = new QMenu(btn);
        auto* panel = new QWidget(menu);
        panel->setFixedWidth(200);
        auto* lay = new QVBoxLayout(panel);
        lay->setContentsMargins(8, 8, 8, 8);
        lay->setSpacing(6);
        populate(lay);
        auto* widgetAction = new QWidgetAction(menu);
        widgetAction->setDefaultWidget(panel);
        menu->addAction(widgetAction);

        btn->setMenu(menu);
        m_topToolbar->addWidget(btn);
        return btn;
    };
    auto addSliderRow = [](QVBoxLayout* lay, const QString& label, double value,
                           double min, double max, int decimals,
                           const std::function<void(double)>& setter) {
        auto* row = new QWidget;
        auto* rowLay = new QHBoxLayout(row);
        rowLay->setContentsMargins(0, 0, 0, 0);
        rowLay->setSpacing(6);
        auto* name = new QLabel(label, row);
        name->setFixedWidth(72);
        rowLay->addWidget(name);
        auto* slider = new QSlider(Qt::Horizontal, row);
        slider->setRange(static_cast<int>(min * 1000), static_cast<int>(max * 1000));
        slider->setValue(static_cast<int>(value * 1000));
        rowLay->addWidget(slider, 1);
        auto* readout = new QLabel(QString::number(value, 'f', decimals), row);
        readout->setFixedWidth(38);
        readout->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        rowLay->addWidget(readout);
        lay->addWidget(row);
        QObject::connect(slider, &QSlider::valueChanged, row, [readout, setter, decimals](int raw) {
            const double v = raw / 1000.0;
            readout->setText(QString::number(v, 'f', decimals));
            setter(v);
        });
    };

    m_tbWireframe = addPanelButton(":/src/resources/icons/wireframe.svg", "Wireframe",
                                   m_settings->isWireframe(), [this, addSliderRow](QVBoxLayout* lay) {
        addSliderRow(lay, "Width", m_settings->getLineWidth(), 1.0, 10.0, 1,
                     [this](double v) { m_settings->setLineWidth(static_cast<float>(v)); });
        lay->addWidget(sb::detail::createColorButton(
            this, m_settings, "Wireframe", m_settings->getMeshColorQml(),
            &m_meshColorDialog, &RenderSettings::setMeshColorQml));
    });
    connect(m_tbWireframe, &QToolButton::toggled, m_settings, &RenderSettings::setWireframe);

    m_tbSurface = addPanelButton(":/src/resources/icons/surface.svg", "Surface",
                                 m_settings->isSurfaceVisible(), [this, addSliderRow](QVBoxLayout* lay) {
        addSliderRow(lay, "Surface", m_settings->getSurfaceOpacity(), 0.0, 1.0, 2,
                     [this](double v) { m_settings->setSurfaceOpacity(static_cast<float>(v)); });
        addSliderRow(lay, "Point", m_settings->getPointOpacity(), 0.0, 1.0, 2,
                     [this](double v) { m_settings->setPointOpacity(static_cast<float>(v)); });
        auto* peelRow = new QWidget;
        auto* peelLay = new QHBoxLayout(peelRow);
        peelLay->setContentsMargins(0, 0, 0, 0);
        peelLay->setSpacing(6);
        auto* peelLabel = new QLabel("Peel Passes", peelRow);
        peelLabel->setFixedWidth(72);
        peelLay->addWidget(peelLabel);
        auto* peelSpin = new QSpinBox(peelRow);
        peelSpin->setRange(1, 64);
        peelSpin->setValue(m_settings->getMaxPeelLayers());
        peelSpin->setToolTip("Quality ceiling only ÃƒÂ¢Ã¢â€šÂ¬Ã¢â‚¬Â raising it bounds worst-case CPU cost, not transparency.");
        peelLay->addWidget(peelSpin, 1);
        lay->addWidget(peelRow);
        connect(peelSpin, QOverload<int>::of(&QSpinBox::valueChanged), m_settings,
                &RenderSettings::setMaxPeelLayers);
        lay->addWidget(sb::detail::createColorButton(
            this, m_settings, "Surface", m_settings->getSurfaceColorQml(),
            &m_surfaceColorDialog, &RenderSettings::setSurfaceColorQml));
    });
    connect(m_tbSurface, &QToolButton::toggled, m_settings, &RenderSettings::toggleSurface);

    m_tbPoints = addPanelButton(":/src/resources/icons/points.svg", "Points",
                                m_settings->getShowPoints(), [this, addSliderRow](QVBoxLayout* lay) {
        addSliderRow(lay, "Size", m_settings->getPointSize(), 1.0, 20.0, 1,
                     [this](double v) { m_settings->setPointSize(static_cast<float>(v)); });
        auto* scalarCb = new QCheckBox("Color by scalar");
        scalarCb->setChecked(m_settings->getPointUseScalar());
        connect(scalarCb, &QCheckBox::toggled, m_settings, &RenderSettings::setPointUseScalar);
        lay->addWidget(scalarCb);
    });
    connect(m_tbPoints, &QToolButton::toggled, m_settings, &RenderSettings::setShowPoints);

    m_tbVolume = m_topToolbar->addAction(uikit::themedIcon(":/src/resources/icons/volume.svg"), "Volume");
    m_tbVolume->setCheckable(true);
    m_tbVolume->setChecked(m_settings->getShowVolume());
    m_tbVolume->setEnabled(m_settings->hasVolumeData());
    connect(m_tbVolume, &QAction::toggled, m_settings, &RenderSettings::setShowVolume);

    m_topToolbar->addSeparator();

    m_tbBounds = m_topToolbar->addAction(uikit::themedIcon(":/src/resources/icons/bounding_box.svg"), "Bounding Box");
    m_tbBounds->setCheckable(true);
    m_tbBounds->setChecked(m_settings->getShowBounds());
    connect(m_tbBounds, &QAction::toggled, m_settings, &RenderSettings::setShowBounds);

    m_topToolbar->addSeparator();

    // Ortho snaps
    const char* orthoIcons[] = {
        ":/src/resources/icons/ortho_px.svg",
        ":/src/resources/icons/ortho_nx.svg",
        ":/src/resources/icons/ortho_py.svg",
        ":/src/resources/icons/ortho_ny.svg",
        ":/src/resources/icons/ortho_pz.svg",
        ":/src/resources/icons/ortho_nz.svg"
    };
    const char* orthoTips[] = {"Ortho +X", "Ortho -X", "Ortho +Y", "Ortho -Y", "Ortho +Z", "Ortho -Z"};
    for (int i = 0; i < 6; ++i) {
        auto* act = m_topToolbar->addAction(QIcon(orthoIcons[i]), orthoTips[i]);
        connect(act, &QAction::triggered, this, [this, i]() { m_settings->snapToOrthoView(i); });
    }

    m_tbAutoRotate = m_topToolbar->addAction(uikit::themedIcon(":/src/resources/icons/auto_rotate.svg"), "Auto-Rotate");
    m_tbAutoRotate->setCheckable(true);
    m_tbAutoRotate->setChecked(m_settings->getAutoRotate());
    connect(m_tbAutoRotate, &QAction::toggled, m_settings, &RenderSettings::setAutoRotate);

    m_tbParallel = m_topToolbar->addAction(uikit::themedIcon(":/src/resources/icons/parallel_view.svg"), "Parallel View");
    m_tbParallel->setCheckable(true);
    m_tbParallel->setChecked(m_settings->getOrthographic());
    connect(m_tbParallel, &QAction::toggled, m_settings, &RenderSettings::setOrthographic);

    m_topToolbar->addSeparator();

    // Reset camera
    auto* resetAct = m_topToolbar->addAction(uikit::themedIcon(":/src/resources/icons/reset.svg"), "Reset Camera");
    connect(resetAct, &QAction::triggered, m_settings, &RenderSettings::resetCamera);

    m_topToolbar->addSeparator();

    // Mesh view switching lives in View > Mesh View (see setupMenus).
}

void MainWindow::syncTopToolbar() {
    if (m_tbWireframe) m_tbWireframe->setChecked(m_settings->isWireframe());
    if (m_tbSurface)   m_tbSurface->setChecked(m_settings->isSurfaceVisible());
    if (m_tbAutoRotate) m_tbAutoRotate->setChecked(m_settings->getAutoRotate());
    if (m_tbParallel)   m_tbParallel->setChecked(m_settings->getOrthographic());
    if (m_tbPoints)    m_tbPoints->setChecked(m_settings->getShowPoints());
    if (m_tbBounds)    m_tbBounds->setChecked(m_settings->getShowBounds());
    if (m_tbVolume) {
        m_tbVolume->setEnabled(m_settings->hasVolumeData());
        m_tbVolume->setChecked(m_settings->getShowVolume());
    }
}

void MainWindow::setupKeyboardShortcuts() {
    auto addNav = [this](const QKeySequence& ks, std::function<void()> fn) {
        auto* sc = new QShortcut(ks, this);
        sc->setContext(Qt::WindowShortcut);
        m_navShortcuts.append(sc);
        connect(sc, &QShortcut::activated, this, fn);
    };
    addNav(QKeySequence("R"),            [this]() { m_settings->resetCamera(); });
    addNav(QKeySequence("W"),            [this]() { m_settings->setWireframe(!m_settings->isWireframe()); });
    addNav(QKeySequence("S"),            [this]() { saveScreenshot(); });
    addNav(QKeySequence("Left"),         [this]() { m_settings->azimuth(-5); });
    addNav(QKeySequence("Right"),        [this]() { m_settings->azimuth(5); });
    addNav(QKeySequence("Up"),           [this]() { m_settings->elevation(5); });
    addNav(QKeySequence("Down"),         [this]() { m_settings->elevation(-5); });
    addNav(QKeySequence("Ctrl+="),       [this]() { m_settings->dolly(1.1); });
    addNav(QKeySequence("Ctrl+-"),       [this]() { m_settings->dolly(0.9); });

    // Disable navigation shortcuts while an editor widget (filter boxes, combos,
    // spin boxes) has focus so arrow keys / letters reach the editor instead of
    // orbiting or toggling the viewport. Survives viewport recreation because the
    // shortcuts live on the (never-recreated) MainWindow.
    auto refreshNavState = [this]() {
        const bool editing = navFocusIsEditor(QApplication::focusWidget());
        for (auto* sc : m_navShortcuts) sc->setEnabled(!editing);
    };
    connect(qApp, &QApplication::focusChanged, this, refreshNavState);
    refreshNavState();
}


// Connect settings signals

void MainWindow::refreshViewOptions() {
    if (!m_viewMenu) return;
    auto* ctrl = m_cfdPage ? m_cfdPage->controller() : nullptr;
    struct Item {
        int type;
        std::shared_ptr<const RenderMesh> mesh;
        QString name;
    };
    std::vector<Item> items;
    if (m_inputStlMesh)
        items.push_back({0, m_inputStlMesh, QStringLiteral("Imported STL")});
    if (ctrl && ctrl->remeshedSurfaceMesh())
        items.push_back({1, ctrl->remeshedSurfaceMesh(),
                        QStringLiteral("Remeshed Surface Mesh")});
    if (ctrl && ctrl->volumeMesh())
        items.push_back({2, ctrl->volumeMesh(), QStringLiteral("Volume Mesh")});

    const auto current = m_settings->getLoadedMeshShared();
    int target = -1;
    for (int i = 0; i < static_cast<int>(items.size()); ++i)
        if (current && items[i].mesh == current) { target = i; break; }
    if (target < 0) {
        int prevType = -1;
        const auto actions = m_viewMenu->actions();
        for (QAction* a : actions)
            if (a->isChecked()) { prevType = a->data().toInt(); break; }
        for (int i = 0; i < static_cast<int>(items.size()); ++i)
            if (items[i].type == prevType) { target = i; break; }
    }
    if (target < 0 && !items.empty()) target = 0;

    m_viewMenu->clear();
    for (int i = 0; i < static_cast<int>(items.size()); ++i) {
        QAction* act = m_viewMenu->addAction(items[i].name);
        act->setCheckable(true);
        act->setData(items[i].type);
        act->setChecked(i == target);
        connect(act, &QAction::triggered, this, [this, i]() { applyViewIndex(i); });
    }
}

void MainWindow::syncViewToViewer() {
    if (!m_viewMenu) return;
    const auto current = m_settings->getLoadedMeshShared();
    auto* ctrl = m_cfdPage ? m_cfdPage->controller() : nullptr;
    int type = -1;
    if (current && m_inputStlMesh && current == m_inputStlMesh) type = 0;
    else if (current && ctrl && ctrl->remeshedSurfaceMesh()
             && current == ctrl->remeshedSurfaceMesh()) type = 1;
    else if (current && ctrl && ctrl->volumeMesh()
             && current == ctrl->volumeMesh()) type = 2;
    if (type < 0) return;
    for (QAction* a : m_viewMenu->actions()) {
        if (a->data().toInt() == type) {
            a->setChecked(true);
            break;
        }
    }
}

void MainWindow::applyViewIndex(int index) {
    if (!m_viewMenu) return;
    const auto actions = m_viewMenu->actions();
    if (index < 0 || index >= actions.size()) return;
    const int type = actions[index]->data().toInt();
    auto* ctrl = m_cfdPage ? m_cfdPage->controller() : nullptr;
    std::shared_ptr<const RenderMesh> mesh;
    QString name;
    if (type == 0) {
        mesh = m_inputStlMesh;
        name = QStringLiteral("Imported STL");
    } else if (type == 1) {
        mesh = ctrl ? ctrl->remeshedSurfaceMesh() : nullptr;
        name = QStringLiteral("Remeshed Surface Mesh");
    } else if (type == 2) {
        mesh = ctrl ? ctrl->volumeMesh() : nullptr;
        name = QStringLiteral("Volume Mesh");
    }
    if (!mesh) { refreshViewOptions(); return; }
    m_settings->applyLoadedMesh(mesh, name, false);
}

void MainWindow::connectSettings() {
    setupMeshProgressStatusBar();
    connect(m_settings, &RenderSettings::meshLoadStateChanged, this, &MainWindow::updateStatusBar);
    connect(m_settings, &RenderSettings::meshLoadStateChanged, this, [this]() {
        refreshSidebarCapabilityBadges();
        if (m_clearAction) m_clearAction->setEnabled(m_settings->getHasMeshLoaded());
        if (!m_pendingInputStl.isEmpty()) {
            const QString want = QFileInfo(m_pendingInputStl).fileName();
            if (m_settings->getHasMeshLoaded() && m_settings->getMeshFormat() == "STL"
                && m_settings->getCurrentMeshNameQStr().compare(want, Qt::CaseInsensitive) == 0) {
                m_inputStlMesh = m_settings->getLoadedMeshShared();
            }
            m_pendingInputStl.clear();
        }
        refreshViewOptions();
        syncViewToViewer();
    });
    connect(m_settings, &RenderSettings::meshDataUpdated, this, [this]() {
        refreshSidebarCapabilityBadges();
    });

    // Mirror toolbar toggles whenever the corresponding settings change
    // (keyboard shortcuts, toolbar buttons, viewport context menu).
    connect(m_settings, &RenderSettings::viewChanged, this, [this](ChangeFlags flags) {
        syncTopToolbar();
    });

    connect(m_settings, &RenderSettings::screenshotCaptured, this, &MainWindow::onScreenshotCaptured);
}


// Status bar

void MainWindow::updateStatusBar() {
    if (!m_statusSidebar) return;
    const bool hasMesh = m_settings->getHasMeshLoaded();
    m_statusEmptyHint->setVisible(!hasMesh);
    m_statusMeshDetails->setVisible(hasMesh);
    if (!hasMesh) return;

    const QString name = m_settings->getCurrentMeshNameQStr();
    // Middle-elide so the extension stays visible; full name in the tooltip.
    const QString elided = m_statusMeshName->fontMetrics().elidedText(name, Qt::ElideMiddle, 220);
    m_statusMeshName->setText(QStringLiteral("\U0001F4C4 ") + elided);
    m_statusMeshName->setToolTip(name);
    m_statusMeshType->setText(m_settings->getMeshDataType());
    m_statusMeshPoints->setText(tr("%1 Points").arg(m_settings->getPointCount()));
    m_statusMeshTriangles->setText(tr("%1 Triangles").arg(m_settings->getTriangleCount()));
}

void MainWindow::setupMeshProgressStatusBar() {
    if (m_meshProgressWidget) return;

    // Permanent left-side mesh summary: name, type, points, triangles with
    // subtle vertical separators. Never erased by transient showMessage().
    {
        auto* sb = statusBar();
        m_statusSidebar = new QWidget(sb);
        auto* sl = new QHBoxLayout(m_statusSidebar);
        sl->setContentsMargins(0, 0, 0, 0);
        sl->setSpacing(8);

        m_statusEmptyHint = new QLabel(tr("No mesh loaded \u2014 drop a file or File > Open Mesh"),
                                       m_statusSidebar);
        m_statusEmptyHint->setToolTip(
            tr("Supported: .stl, .vtk, .obj, .vtu, .vts, .vti, .vtp, .vtr, .pvd"));
        sl->addWidget(m_statusEmptyHint);

        m_statusMeshDetails = new QWidget(m_statusSidebar);
        auto* dl = new QHBoxLayout(m_statusMeshDetails);
        dl->setContentsMargins(0, 0, 0, 0);
        dl->setSpacing(8);
        auto addSep = [this, dl]() {
            auto* sep = new QFrame(m_statusMeshDetails);
            sep->setFrameShape(QFrame::VLine);
            sep->setFrameShadow(QFrame::Plain);
            sep->setFixedHeight(14);
            sep->setStyleSheet("color: palette(mid);");
            dl->addWidget(sep);
        };
        m_statusMeshName = new QLabel(m_statusMeshDetails);
        m_statusMeshName->setMaximumWidth(220);
        dl->addWidget(m_statusMeshName);
        addSep();
        m_statusMeshType = new QLabel(m_statusMeshDetails);
        dl->addWidget(m_statusMeshType);
        addSep();
        m_statusMeshPoints = new QLabel(m_statusMeshDetails);
        dl->addWidget(m_statusMeshPoints);
        addSep();
        m_statusMeshTriangles = new QLabel(m_statusMeshDetails);
        dl->addWidget(m_statusMeshTriangles);
        m_statusMeshDetails->setVisible(false);
        sl->addWidget(m_statusMeshDetails);
        sl->addStretch(1);
        sb->addPermanentWidget(m_statusSidebar, 1);
    }

    auto* widget = new QWidget(statusBar());
    auto* lay = new QHBoxLayout(widget);
    lay->setContentsMargins(0, 0, 6, 0);
    lay->setSpacing(8);
    m_meshStateLabel = new QLabel(tr("Ready"), widget);
    m_meshStateLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    m_meshProgressBar = new QProgressBar(widget);
    m_meshProgressBar->setRange(0, 100);
    m_meshProgressBar->setFixedWidth(140);
    m_meshProgressBar->setFixedHeight(14);
    m_meshProgressBar->setTextVisible(true);
    m_meshProgressBar->setFormat(QStringLiteral("%p%"));
    lay->addWidget(m_meshStateLabel);
    lay->addWidget(m_meshProgressBar);
    widget->setVisible(false);
    m_meshProgressWidget = widget;
    statusBar()->addPermanentWidget(widget, 0);

    m_meshProgressHideTimer = new QTimer(this);
    m_meshProgressHideTimer->setSingleShot(true);
    connect(m_meshProgressHideTimer, &QTimer::timeout, this, [this]() {
        if (m_meshProgressWidget) m_meshProgressWidget->setVisible(false);
    });
}

void MainWindow::showMeshProgress(int percent, const QString& state) {
    if (!m_meshProgressWidget || !m_meshProgressBar) return;
    if (m_meshProgressHideTimer) m_meshProgressHideTimer->stop();
    m_meshStateLabel->setText(state);
    m_meshProgressBar->setValue(qBound(0, percent, 100));
    m_meshProgressWidget->show();
}

void MainWindow::finishMeshProgress(bool ok, const QString& message) {
    if (!m_meshProgressWidget || !m_meshProgressBar) return;
    m_meshStateLabel->setText(message);
    m_meshProgressBar->setValue(ok ? 100 : 0);
    m_meshProgressWidget->show();
    if (m_meshProgressHideTimer) m_meshProgressHideTimer->start(4000);
}

QString MainWindow::mesherStageLabel(const QString& stage) const {
    if (stage == "watertight gate") return tr("Validating STL...");
    if (stage == "solid normalization") return tr("Preparing Surface...");
    if (stage == "surface remesh") return tr("Remeshing Surface...");
    if (stage == "creating prisms") return tr("Creating Prisms...");
    if (stage == "filling volume") return tr("Filling Volume...");
    if (stage == "finalizing surface") return tr("Finalizing Surface...");
    if (stage == "finalizing volume") return tr("Finalizing Volume...");
    if (stage == "done") return tr("Done");
    if (stage == "refused") return tr("Preparation failed");
    if (stage.isEmpty()) return tr("Working...");
    return stage + tr("...");
}


// File dialogs / actions

void MainWindow::openMesh() {
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Open Mesh"), QString(),
        tr("Mesh files (*.stl *.vtk *.obj *.vtu *.vts *.vti *.vtp *.vtr *.vtm *.msh *.cgns *.h5 *.pvd);;All files (*)"));
    if (!path.isEmpty()) openMeshPath(path);
}

void MainWindow::openMeshPath(const QString& path) {
    // Single loader for the app: route by extension so the viewer and the CFD
    // controller each get what they can use, and the Meshing page's STL source
    // reflects the last mesh the user opened.
    const QString ext = QFileInfo(path).suffix().toLower();
    const bool loadsViewer = ext == "stl" || ext == "vtk" || ext == "obj" || ext == "vtu"
        || ext == "vts" || ext == "vti" || ext == "vtp" || ext == "vtr" || ext == "vtm"
        || ext == "pvd";
    const bool cfdOnly = ext == "msh" || ext == "cgns" || ext == "h5";
    const bool dualFormat = ext == "vtk" || ext == "vtu";
    auto* ctrl = ensureCfdPage()->controller();

    if (ext == "stl") {
        // Load the viewer first so the Meshing page can reuse the parsed mesh;
        // the STL file is then read exactly once. Remember it for the View menu.
        m_pendingInputStl = path;
        m_settings->loadMesh(path);
        m_currentFile = path;
        if (!ctrl->loadStlSource(path)) {
            QMessageBox::warning(this, tr("Open Mesh"), ctrl->lastError());
            return;
        }
    } else {
        // Any non-STL open must not leave a stale STL source behind.
        ctrl->clearStlSource();
        if (cfdOnly) {
            // The viewer/core loader cannot parse these; the CFD controller can.
            if (!ctrl->loadMesh(path)) {
                QMessageBox::warning(this, tr("Open Mesh"), ctrl->lastError());
                return;
            }
            m_settings->addRecentFile(path);
            statusBar()->showMessage(
                tr("Loaded %1 for CFD (the 3D viewer does not display this format).")
                    .arg(QFileInfo(path).fileName()), 5000);
        } else {
            m_settings->loadMesh(path);
            if (loadsViewer) m_currentFile = path;
            if (dualFormat) ctrl->loadMesh(path); // best-effort CFD view of the same file
        }
    }
    refreshSidebarCapabilityBadges();
}

void MainWindow::exportStl() {
    auto* ctrl = m_cfdPage ? m_cfdPage->controller() : nullptr;
    if (!ctrl || ctrl->previewSurface().tris.empty()) return;
    const QString binaryFilter = tr("Binary STL (*.stl)");
    const QString asciiFilter = tr("ASCII STL (*.stl)");
    QString selected = binaryFilter;
    QString path = QFileDialog::getSaveFileName(this, tr("Export Remeshed Surface Mesh"), QString(),
                                               binaryFilter + ";;" + asciiFilter, &selected);
    if (path.isEmpty()) return;
    if (!path.endsWith(QStringLiteral(".stl"), Qt::CaseInsensitive))
        path += QStringLiteral(".stl");
    const auto& surf = ctrl->previewSurface();
    std::string error;
    const bool ok = io::writeStl(path.toStdString(), surf.verts, surf.tris,
                                selected == asciiFilter ? io::StlFormat::Ascii
                                                       : io::StlFormat::Binary,
                                &error);
    if (ok)
        std::cout << "[Meshing] Exported " << QFileInfo(path).fileName().toStdString()
                  << " (" << surf.tris.size() << " triangles)\n";
    else
        std::cout << "[Meshing] Export failed: " << error << std::endl;
}

void MainWindow::exportCgns() {
    auto* ctrl = m_cfdPage ? m_cfdPage->controller() : nullptr;
    if (!ctrl || !ctrl->meshResult().mesh3) return;
    QString path = QFileDialog::getSaveFileName(this, tr("Export Generated CFD Mesh"), QString(),
                                               tr("CGNS Mesh (*.cgns)"));
    if (path.isEmpty()) return;
    if (!path.endsWith(QStringLiteral(".cgns"), Qt::CaseInsensitive))
        path += QStringLiteral(".cgns");
    ctrl->exportCgns(path);
    const QString error = ctrl->lastError();
    if (error.isEmpty())
        std::cout << "[Meshing] Exported " << QFileInfo(path).fileName().toStdString()
                  << " (" << ctrl->meshResult().mesh3->nCells() << " cells)\n";
    else
        std::cout << "[Meshing] Export failed: " << error.toStdString() << std::endl;
}

void MainWindow::openRecent(const QString& path) {
    m_currentFile = path;
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix == "scfd") {
        ensureCfdPage()->loadCaseFromPath(path);
        ensureCfdPage()->updateUpdatePolicyLabel();
    } else if (suffix == "msh" || suffix == "cgns" || suffix == "h5") {
        ensureCfdPage()->loadMeshFromPath(path);
    } else {
        if (suffix == "stl") m_pendingInputStl = path;
        m_settings->openRecent(path);
        // Keep the Meshing page's STL source in sync with the opened file.
        if (suffix == "stl") ensureCfdPage()->controller()->loadStlSource(path);
        else ensureCfdPage()->controller()->clearStlSource();
    }
}

void MainWindow::clearRecentFiles() {
    m_settings->clearRecentFiles();
}

void MainWindow::reloadMesh() {
    if (m_currentFile.isEmpty()) return;
    if (!m_settings->getHasMeshLoaded()) return;
    const bool stl = QFileInfo(m_currentFile).suffix().compare("stl", Qt::CaseInsensitive) == 0;
    if (stl) m_pendingInputStl = m_currentFile;
    m_settings->loadMesh(m_currentFile);
    // Keep the Meshing page's STL source in sync with the reloaded file. A
    // non-STL reload must not leave a stale source behind, and an STL reload
    // must not drop the generated views. While generating, the source belongs
    // to the generation, so leave it alone.
    if (m_cfdPage && m_cfdPage->controller()) {
        auto* ctrl = m_cfdPage->controller();
        if (!ctrl->isGenerating() && !ctrl->isRunning()) {
            if (stl) ctrl->loadStlSource(m_currentFile);
            else ctrl->clearStlSource();
        }
    }
}

void MainWindow::saveScreenshot() {
    QString filename = m_settings->generateScreenshotFilename();
    QString path = QFileDialog::getSaveFileName(this, "Save Screenshot", filename,
        "PNG Images (*.png);;JPEG Images (*.jpg *.jpeg);;BMP Images (*.bmp);;All files (*)");
    if (path.isEmpty()) return;
    if (QFileInfo::exists(path)) {
        auto reply = QMessageBox::question(this, "Overwrite file?",
            QString("The file \"%1\" already exists. Overwrite?").arg(path),
            QMessageBox::Yes | QMessageBox::No);
        if (reply != QMessageBox::Yes) return;
    }
    m_settings->requestScreenshot(path);
}

void MainWindow::exportAnimation() {
    AnimationController* ctrl = m_settings->anim();
    if (!ctrl || !ctrl->hasSequence()) {
        statusBar()->showMessage("Load a .pvd sequence before exporting an animation", 8000);
        return;
    }
    AnimationExportDialog dlg(ctrl, m_viewport->size(), this);
    if (dlg.exec() != QDialog::Accepted) return;
    const AnimationExportConfig cfg = dlg.config();

    auto* exporter = m_settings->animationExporter();
    exporter->setCaptureFn([this](int w, int h, int s, bool t) {
        return m_viewport->captureFrameImage(w, h, s, t);
    });

    QProgressDialog progress(QStringLiteral("Exporting animation..."),
                             QStringLiteral("Cancel"), 0,
                             cfg.lastFrame - cfg.firstFrame + 1, this);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(0);
    connect(&progress, &QProgressDialog::canceled, exporter, &AnimationExporter::cancel);
    connect(exporter, &AnimationExporter::progress, &progress,
            [&progress](int done, int total) {
                progress.setMaximum(total);
                progress.setValue(done);
            });
    QString resultMessage;
    connect(exporter, &AnimationExporter::finished, &progress,
            [&](bool, const QString& msg) { resultMessage = msg; });

    exporter->start(cfg, m_settings->backend());
    statusBar()->showMessage(resultMessage, 8000);
}

void MainWindow::onScreenshotCaptured(const QString& savedPath) {    QTimer::singleShot(0, this, [this, savedPath]() {
        if (savedPath.isEmpty()) {
            QMessageBox::warning(this, "Screenshot failed",
                "Could not capture the screenshot. The OpenGL framebuffer readback failed.\n"
                "Try a smaller window or a different graphics driver.");
        } else {
            QMessageBox::information(this, "Screenshot saved",
                QString("Screenshot saved to:\n%1").arg(savedPath));
        }
    });
}

void MainWindow::clearMeshes() {
    if (m_settings && !m_settings->getHasMeshLoaded()) return;
    if (m_viewport) {
        m_viewport->makeCurrent();
        const bool glReady = (QOpenGLContext::currentContext() != nullptr);
        // Stop the CFD solve (if running) before clearing GPU resources, so
        // background solve threads, hooks, and frame publishers cannot touch
        // deleted GPU objects after clearGpuMeshes() runs.
        if (m_cfdPage && m_cfdPage->controller()) {
            m_cfdPage->controller()->unload();
        }
        if (glReady) {
            m_settings->clearMeshes();
        } else {
            // Context is not current: clear CPU-side state only, skip GL cleanup.
            m_settings->clearMeshes(/*skipGpu=*/true);
        }
        m_viewport->doneCurrent();
    } else {
        if (m_cfdPage && m_cfdPage->controller()) {
            m_cfdPage->controller()->unload();
        }
        m_settings->clearMeshes(/*skipGpu=*/true);
    }
    syncTopToolbar();
    updateStatusBar();
    refreshSidebarCapabilityBadges();
    m_inputStlMesh.reset();
    m_pendingInputStl.clear();
    if (m_cfdPage && m_cfdPage->controller())
        m_cfdPage->controller()->clearGeneratedViewMeshes();
    refreshViewOptions();
    syncViewToViewer();
}


// Drag and drop

void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (event->mimeData()->hasUrls()) event->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent* event) {
    auto urls = event->mimeData()->urls();
    for (const auto& url : urls) {
        const QString path = url.toLocalFile();
        if (path.isEmpty()) continue;
        const QString suffix = QFileInfo(path).suffix().toLower();
        if (suffix == "scfd") {
            ensureCfdPage()->loadCaseFromPath(path);
        } else if (suffix == "msh" || suffix == "cgns" || suffix == "h5") {
            // CFD meshes are owned by the CFD page, not the general viewer.
            ensureCfdPage()->loadMeshFromPath(path);
        } else {
            if (suffix == "stl") m_pendingInputStl = path;
            m_settings->loadMesh(path);
            // Keep the Meshing page's STL source in sync with the dropped file.
            if (suffix == "stl") ensureCfdPage()->controller()->loadStlSource(path);
            else ensureCfdPage()->controller()->clearStlSource();
        }
    }
    event->acceptProposedAction();
}

void MainWindow::resizeEvent(QResizeEvent* event) {
    QMainWindow::resizeEvent(event);
}

void MainWindow::changeEvent(QEvent* ev) {
    QMainWindow::changeEvent(ev);
    if (!m_viewport) return;

    if (ev->type() == QEvent::PaletteChange) {
        applyThemeAwareStylesheets();
        return;
    }

    if (ev->type() == QEvent::Show
        || (ev->type() == QEvent::WindowStateChange && !isMinimized() && isVisible())) {
        m_viewport->forceRepaint();
    }
}

void MainWindow::applyThemeAwareStylesheets() {
    if (m_navList) {
        m_navList->setStyleSheet(
            "QListWidget { border: none; outline: none; }"
            "QListWidget::item { padding: 10px 12px; font-size: 13px; }"
            "QListWidget::item:selected { background: palette(highlight); color: palette(highlightedText); }"
            "QListWidget::item:hover:!selected { background: palette(midlight); }");
    }
    if (m_topToolbar) {
        m_topToolbar->setStyleSheet(
            "QToolBar { border: none; padding: 6px 8px; spacing: 2px; background: palette(button); }"
            "QToolButton { background: transparent; border: none; border-radius: 4px; color: palette(text); }"
            "QToolButton:hover { background: palette(midlight); }"
            "QToolButton:checked { background: palette(highlight); color: palette(highlighted-text); }");
    }

    // Section headers (object name ends with "Header") and their dividers
    for (QLabel* lbl : findChildren<QLabel*>()) {
        if (lbl->objectName().endsWith("Header")) {
            lbl->setStyleSheet("background: transparent; padding-top: 6px;");
        }
    }
    // Dividers created by createGroup and applyPanelStyling
    for (QFrame* frame : findChildren<QFrame*>()) {
        if (frame->property("isHeaderDivider").toBool()
            || frame->frameShape() == QFrame::HLine) {
            frame->setStyleSheet("background-color: palette(mid); max-height: 1px;");
        }
    }

    // Availability banners are styled in addSectionPage() at construction, not
    // here: this function only runs on QEvent::PaletteChange, which never fires
    // at startup.

    // Re-apply every remaining stylesheet so palette(...) (uikit::note, the
    // sidebar pages, ...) re-resolves against the new light/dark palette.
    uikit::repolishTheme(this);
}

void MainWindow::updatePlaneManipulatorTarget() {
    if (!m_viewport) return;
    sidebar::PlaneManipulatorTarget* target = nullptr;
    if (m_sidebarExpanded) {
        if (m_activeSection == findSectionById("streamlines")) target = m_streamlinesPage;
        else if (m_activeSection == findSectionById("plane-section")) target = m_planeSectionPage;
    }
    m_viewport->setPlaneManipulatorTarget(target, target != nullptr);
}

void MainWindow::recreateViewport() {
    // Only swap the viewport widget inside its container. Replacing the whole
    // central widget would delete m_centralHost and everything it owns (plot
    // dock, solver-output dock, toolbar), leaving the raw member pointers in
    // MainWindow dangling and crashing on the next output or palette update.
    auto* old = m_viewport;
    auto* layout = qobject_cast<QVBoxLayout*>(m_viewportContainer->layout());
    const int oldIndex = layout ? layout->indexOf(old) : -1;

    m_viewport = new ViewportWidget(m_settings->getMsaaSamples(), m_viewportContainer);
    m_viewport->setSettings(m_settings);
    updatePlaneManipulatorTarget();
    if (layout) {
        if (oldIndex >= 0) {
            layout->removeWidget(old);
            layout->insertWidget(oldIndex, m_viewport, 1);
        } else {
            layout->addWidget(m_viewport, 1);
        }
    }

    // Reconnect timers
    connect(&m_fpsTimer, &QTimer::timeout, m_viewport, QOverload<>::of(&QWidget::update));
    connect(&m_particleTimer, &QTimer::timeout, m_viewport, QOverload<>::of(&QWidget::update));

    old->setParent(nullptr);
    old->deleteLater();
    m_viewport->update();
}


// Dialogs

void MainWindow::showAbout() {
    QMessageBox::about(this, "About SciRender",
        "<h2>SciRender</h2>"
        "<p>A Qt 6 + OpenGL scientific mesh renderer for VTK XML, STL and OBJ datasets.</p>"
        "<p>GPU shaders, instanced vector glyphs, lighting, slicing, colormaps & more.</p>"
        "<p>Build: MinGW 64-bit &middot; Qt 6.11</p>");
}

void MainWindow::showShortcuts() {
    QMessageBox info(this);
    info.setWindowTitle("Keyboard Shortcuts");
    info.setText(
        "<table style='font-size:12px;'>"
        "<tr><td style='padding-right:16px;'><b>R</b></td><td>Reset camera</td></tr>"
        "<tr><td><b>W</b></td><td>Toggle wireframe</td></tr>"
        "<tr><td><b>S</b></td><td>Save screenshot</td></tr>"
        "<tr><td><b>Left/Right</b></td><td>Orbit (azimuth)</td></tr>"
        "<tr><td><b>Up/Down</b></td><td>Elevation</td></tr>"
        "<tr><td><b>Ctrl + =</b></td><td>Zoom in</td></tr>"
        "<tr><td><b>Ctrl + -</b></td><td>Zoom out</td></tr>"
        "</table>"
    );
    info.exec();
}

void MainWindow::setHistogramVisible(bool visible) {
    m_histogramVisible = visible;
    if (m_plotDock) {
        m_plotDock->setVisible(visible);
        if (visible && m_centralHost) {
            // Ensure default area is Right (horizontal beside scene) on first show
            if (m_centralHost->dockWidgetArea(m_plotDock) == Qt::NoDockWidgetArea)
                m_centralHost->addDockWidget(Qt::RightDockWidgetArea, m_plotDock);
        }
    }
    if (visible && m_plotWindow) m_plotWindow->refreshData();
}

void MainWindow::showMonitor(int mode) {
    if (!m_plotWindow) ensurePlotWindow();
    if (m_settings && m_settings->getPlotMode() != mode) m_settings->setPlotMode(mode);
    // setPlotMode only reaches PlotWindow through the Plots page (which may not
    // exist yet), so switch the canvas directly too.
    if (m_plotWindow) m_plotWindow->setMode(mode);
    setHistogramVisible(true);
}





