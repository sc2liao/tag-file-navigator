#include "core/DriveWatcher.h"
#include "core/LibraryManager.h"
#include "core/fileops.h"
#include "ui/MainWindow.h"

#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QLocalServer>
#include <QLocalSocket>
#include <QTimer>

#include <memory>

namespace {

// One running copy per user: a second start (e.g. from Explorer's "Send to"
// menu) hands its files to the first one and quits.
QString serverName() {
    const QByteArray user = qgetenv("USERNAME") + qgetenv("USER");
    return QStringLiteral("TagNavigator-") +
           QString::fromLatin1(QCryptographicHash::hash(user, QCryptographicHash::Sha1).toHex().left(12));
}

// Files and folders given on the command line.
QStringList pathArguments() {
    QStringList out;
    const QStringList args = QCoreApplication::arguments().mid(1);
    for (const QString& a : args) {
        const QFileInfo fi(a);
        if (fi.exists())
            out << QDir::cleanPath(fi.absoluteFilePath());
    }
    return out;
}

// True if another copy is running and took the paths.
bool sendToRunningInstance(const QStringList& paths) {
    QLocalSocket socket;
    socket.connectToServer(serverName());
    if (!socket.waitForConnected(500))
        return false;
    tagnav::platform::allowOtherToForeground();  // so it may bring its window to the front
    socket.write(paths.join(QLatin1Char('\n')).toUtf8());
    socket.write("\n\n");  // end of message
    socket.flush();
    socket.waitForBytesWritten(2000);
    socket.waitForReadyRead(2000);  // the other side answers "ok"
    socket.disconnectFromServer();
    return true;
}

}  // namespace

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("TagNavigator"));
    QApplication::setApplicationName(QStringLiteral("TagNavigator"));
    QApplication::setApplicationVersion(QStringLiteral(TAGNAV_VERSION));

    const QStringList startPaths = pathArguments();
    if (sendToRunningInstance(startPaths))
        return 0;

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

    QLocalServer server;
    server.setSocketOptions(QLocalServer::UserAccessOption);
    if (!server.listen(serverName())) {
        QLocalServer::removeServer(serverName());  // stale socket file (not Windows)
        server.listen(serverName());
    }
    QObject::connect(&server, &QLocalServer::newConnection, &window, [&server, &window] {
        while (QLocalSocket* socket = server.nextPendingConnection()) {
            QObject::connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
            auto buffer = std::make_shared<QByteArray>();
            QObject::connect(socket, &QLocalSocket::readyRead, &window, [socket, buffer, &window] {
                *buffer += socket->readAll();
                if (!buffer->endsWith("\n\n"))
                    return;  // message not complete yet
                socket->write("ok");
                socket->flush();
                QStringList paths;
                const QList<QByteArray> lines = buffer->split('\n');
                for (const QByteArray& line : lines)
                    if (!line.isEmpty())
                        paths << QString::fromUtf8(line);
                buffer->clear();
                window.handleExternalPaths(paths);
            });
        }
    });

    manager.load();
    window.show();
    if (!startPaths.isEmpty())
        QTimer::singleShot(500, &window, [&window, startPaths] { window.handleExternalPaths(startPaths); });
    return app.exec();
}
