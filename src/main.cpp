#include "core/certificatechain.h"
#include "ui/launchoptions.h"
#include "ui/mainwindow.h"

#include <QApplication>
#include <QFile>
#include <QProcessEnvironment>
#include <QSslKey>
#include <QStandardPaths>
#include <QTimer>

#include <iostream>

int main(int argc, char** argv)
{
    QCoreApplication::setAttribute(Qt::AA_MacDontSwapCtrlAndMeta);
    QApplication app(argc, argv);
    QCoreApplication::setApplicationName("QATENtion");
    QCoreApplication::setOrganizationName("qatention");
    QCoreApplication::setApplicationVersion(QATENTION_VERSION);
    aten::Profiles profiles(
        QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) +
        "/profiles.json");
    const auto launch = parseLaunchOptions(
        app.arguments(),
        QProcessEnvironment::systemEnvironment(),
        profiles);
    if (launch.exitRequested) {
        std::cout << launch.message.toStdString();
        return launch.exitCode;
    }
    if (!launch.error.isEmpty()) {
        std::cerr << launch.error.toStdString() << "\n";
        return 1;
    }
    for (const auto& warning: launch.warnings) {
        std::cerr << "Warning: " << warning.toStdString() << "\n";
    }
    const bool smoke = launch.smokeTest;
    aten::DebugLog log(
        QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) +
        "/logs/qatention.log");
    MainWindow window(&profiles, &log, smoke);
    window.show();
    if (smoke) {
        if (!QSslSocket::supportsSsl() || !aten::CertificateChain::available())
        {
            return 2;
        }
        try {
            QSslSocket socket;
            aten::configureClientTls(&socket);
        } catch (const std::exception&) {
            return 2;
        }
        QTimer::singleShot(
            0,
            &window,
            [&]
            {
                const auto path =
                    qEnvironmentVariable("QATENTION_SMOKE_MAIN_SCREENSHOT");
                if (!path.isEmpty() && !window.grab().save(path)) {
                    app.exit(3);
                    return;
                }
                window.connectionDialog();
                app.quit();
            });
    } else if (launch.hasOverrides) {
        QTimer::singleShot(
            0,
            &window,
            [&window, launch]
            {
                window.applyLaunch(
                    launch.options,
                    launch.profileName,
                    launch.connect);
            });
    } else {
        QTimer::singleShot(0, &window, &MainWindow::connectionDialog);
    }
    return app.exec();
}
