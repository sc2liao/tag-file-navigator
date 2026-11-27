#include "core/DriveWatcher.h"
#include "core/LibraryManager.h"
#include "ui/MainWindow.h"

#include <QApplication>

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("TagNavigator"));
    QApplication::setApplicationName(QStringLiteral("TagNavigator"));
    QApplication::setApplicationVersion(QStringLiteral("0.1.0"));

    qRegisterMetaType<QList<tagnav::FileRecord>>();
    qRegisterMetaType<QList<tagnav::TagInfo>>();
    qRegisterMetaType<tagnav::QueryParams>();

    tagnav::LibraryManager manager;
    tagnav::DriveWatcher watcher;
    QObject::connect(&watcher, &tagnav::DriveWatcher::drivesChanged, &manager,
                     &tagnav::LibraryManager::driveEvent);
    QObject::connect(&watcher, &tagnav::DriveWatcher::tick, &manager,
                     &tagnav::LibraryManager::tick);

    tagnav::MainWindow window(&manager);
    manager.load();
    window.show();
    return app.exec();
}
