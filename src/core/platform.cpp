#include "platform.h"

#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QUrl>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace tagnav::platform {

QString driveRootOf(const QString& path) {
    const QString p = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    if (p.size() >= 2 && p.at(1) == QLatin1Char(':') && p.at(0).isLetter())
        return p.left(2).toUpper() + QLatin1Char('/');
    return QString();
}

bool isSystemDrive(const QString& path) {
#ifdef Q_OS_WIN
    const QString drive = driveRootOf(path);
    if (drive.isEmpty())
        return true;  // UNC etc.: treat as "not a removable drive"
    QString sys = qEnvironmentVariable("SystemDrive", QStringLiteral("C:"));
    return drive.left(2).compare(sys.left(2), Qt::CaseInsensitive) == 0;
#else
    Q_UNUSED(path);
    return true;
#endif
}

#ifdef Q_OS_WIN
namespace {
const wchar_t* wide(const QString& s) {
    return reinterpret_cast<const wchar_t*>(s.utf16());
}
}  // namespace
#endif

QString volumeSerial(const QString& driveRoot) {
#ifdef Q_OS_WIN
    const QString native = QDir::toNativeSeparators(driveRoot);
    DWORD serial = 0;
    if (!GetVolumeInformationW(wide(native), nullptr, 0, &serial, nullptr, nullptr,
                               nullptr, 0))
        return QString();
    return QString::number(static_cast<qulonglong>(serial), 16);
#else
    Q_UNUSED(driveRoot);
    return QString();
#endif
}

bool hasStableFileIds(const QString& driveRoot) {
#ifdef Q_OS_WIN
    const QString native = QDir::toNativeSeparators(driveRoot);
    wchar_t fsName[MAX_PATH + 1] = {0};
    if (!GetVolumeInformationW(wide(native), nullptr, 0, nullptr, nullptr, nullptr,
                               fsName, MAX_PATH))
        return false;
    const QString fs = QString::fromWCharArray(fsName);
    return fs.compare(QLatin1String("NTFS"), Qt::CaseInsensitive) == 0 ||
           fs.compare(QLatin1String("ReFS"), Qt::CaseInsensitive) == 0;
#else
    Q_UNUSED(driveRoot);
    return false;
#endif
}

QString fileKey(const QString& path) {
#ifdef Q_OS_WIN
    const QString native = QDir::toNativeSeparators(path);
    HANDLE h = CreateFileW(wide(native), 0,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return QString();
    BY_HANDLE_FILE_INFORMATION info;
    QString key;
    if (GetFileInformationByHandle(h, &info) && (info.nFileIndexHigh || info.nFileIndexLow)) {
        key = QStringLiteral("%1:%2%3")
                  .arg(static_cast<qulonglong>(info.dwVolumeSerialNumber), 0, 16)
                  .arg(static_cast<qulonglong>(info.nFileIndexHigh), 8, 16, QLatin1Char('0'))
                  .arg(static_cast<qulonglong>(info.nFileIndexLow), 8, 16, QLatin1Char('0'));
    }
    CloseHandle(h);
    return key;
#else
    Q_UNUSED(path);
    return QString();
#endif
}

void showInFileManager(const QString& path) {
#ifdef Q_OS_WIN
    const QString native = QDir::toNativeSeparators(path);
    QProcess::startDetached(QStringLiteral("explorer.exe"),
                            {QStringLiteral("/select,%1").arg(native)});
#else
    QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
#endif
}

}  // namespace tagnav::platform
