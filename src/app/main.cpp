#include <QApplication>
#include <QCoreApplication>
#include <QDebug>
#include <QFont>
#include <QIcon>
#include <QFile>
#include <QSettings>
#include <QStyleFactory>
#include <QStyleHints>
#include <QSurfaceFormat>
#include <cstdlib>
#include <iostream>
#include <string>

#include "app/cli_options.h"
#include "app/cli_runner.h"
#include "ui/main_window.h"

int main(int argc, char *argv[]) {
    // Crash handler for post-animation terminate
    std::set_terminate([](){
        qCritical() << "[CRASH] std::terminate called";
        try { std::rethrow_exception(std::current_exception()); }
        catch (const std::exception& e) { qCritical() << "  exception:" << e.what(); }
        catch (...) { qCritical() << "  unknown exception"; }
        std::abort();
    });
    if (std::getenv("SCIRENDER_DEBUG")) qDebug() << "[LAUNCH DIAGNOSTIC 1/4] Main entry executed. Allocating resources...";

    // Headless solver: no window, no OpenGL, no QApplication.
    if (cli::wantsCli(argc, argv)) {
        std::string error;
        auto options = cli::parse(argc, argv, error);
        if (!options) {
            std::cerr << error << "\n\n" << cli::usage();
            return 2;
        }
        if (options->help) {
            std::cout << cli::usage();
            return 0;
        }

        QCoreApplication app(argc, argv);
        QCoreApplication::setOrganizationName("SciRender");
        QCoreApplication::setApplicationName("SciRender");
        if (options->meshStl)
            return cli::runHeadlessMesh(*options);
        return cli::runHeadlessCase(*options);
    }

    // Stable QSettings scope (must be set before any QSettings access)
    QCoreApplication::setOrganizationName("SciRender");
    QCoreApplication::setApplicationName("SciRender");

    // Force desktop OpenGL 4.6 Core profile
    QSurfaceFormat glFormat;
    glFormat.setRenderableType(QSurfaceFormat::OpenGL);
    glFormat.setVersion(4, 6);
    glFormat.setProfile(QSurfaceFormat::CoreProfile);
    glFormat.setDepthBufferSize(24);
    glFormat.setSamples(0);
    QSurfaceFormat::setDefaultFormat(glFormat);

    if (std::getenv("SCIRENDER_DEBUG")) qDebug() << "[LAUNCH DIAGNOSTIC 2/4] Graphics API bound to desktop OpenGL 4.6 Core.";

    QApplication app(argc, argv);
    // Style: env override > saved preference (Preferences > Style) > Fusion.
    const char* styleOverride = std::getenv("SCIRENDER_STYLE");
    QString styleName = styleOverride && *styleOverride
        ? QString::fromLatin1(styleOverride)
        : QSettings().value("appearance/style", QStringLiteral("fusion")).toString();
    if (auto* style = QStyleFactory::create(styleName))
        app.setStyle(style);
    else
        app.setStyle(QStringLiteral("Fusion"));

    // Theme: Follow System (default) / Light / Dark, persisted from Preferences.
    {
        const QString theme = QSettings().value("appearance/theme", QStringLiteral("system")).toString();
        const Qt::ColorScheme scheme = theme == "dark" ? Qt::ColorScheme::Dark
            : theme == "light" ? Qt::ColorScheme::Light
                               : Qt::ColorScheme::Unknown;
        app.styleHints()->setColorScheme(scheme);
    }
    // Keep the system font, its size and its default hinting preference so
    // glyph spacing matches native Qt widgets (forcing full hinting tightened
    // some letters more than others).

    // Window icon
    {
        const QString exeIcon = QApplication::applicationDirPath() + "/app_icon.ico";
        QIcon icon(QFile::exists(exeIcon) ? exeIcon : QStringLiteral(APP_ICON_SRC));
        if (!icon.isNull()) app.setWindowIcon(icon);
    }

    if (std::getenv("SCIRENDER_DEBUG")) qDebug() << "[LAUNCH DIAGNOSTIC 3/4] Ready.";

    const char* layoutTestEnv = std::getenv("SCIRENDER_UI_LAYOUT_TEST");
    if (layoutTestEnv && std::string(layoutTestEnv) == "1") {
        MainWindow window;
        const int violations = window.runSidebarLayoutSweep();
        return violations == 0 ? 0 : 1;
    }

    MainWindow window;
    window.showMaximized();

    if (std::getenv("SCIRENDER_DEBUG")) qDebug() << "[LAUNCH DIAGNOSTIC 4/4] MainWindow created and shown.";

    int ret = 0;
    try { ret = app.exec(); }
    catch (const std::exception& e) { qCritical() << "[CRASH] app.exec exception:" << e.what(); ret = -1; }
    catch (...) { qCritical() << "[CRASH] app.exec unknown exception"; ret = -1; }
    qDebug() << "[SHUTDOWN] app.exec returned" << ret;
    return ret;
}
