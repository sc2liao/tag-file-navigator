#include "platform.h"

#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QUrl>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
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

namespace {
bool statWithQt(const QString& path, FileStat* out) {
    const QFileInfo fi(path);
    if (!fi.isFile())
        return false;
    out->size = fi.size();
    out->mtime = fi.lastModified().toSecsSinceEpoch();
    out->key.clear();
    return true;
}
}  // namespace

bool statFile(const QString& path, bool wantKey, FileStat* out) {
#ifdef Q_OS_WIN
    const QString native = QDir::toNativeSeparators(path);
    HANDLE h = CreateFileW(wide(native), 0,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return statWithQt(path, out);  // e.g. no permission to open it: no key then
    BY_HANDLE_FILE_INFORMATION info;
    const bool ok = GetFileInformationByHandle(h, &info) != 0;
    CloseHandle(h);
    if (!ok)
        return statWithQt(path, out);
    if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        return false;
    out->size = static_cast<qint64>((static_cast<quint64>(info.nFileSizeHigh) << 32) | info.nFileSizeLow);
    // FILETIME: 100 ns steps since 1601. Same seconds as QFileInfo::lastModified().
    const quint64 ft = (static_cast<quint64>(info.ftLastWriteTime.dwHighDateTime) << 32) |
                       info.ftLastWriteTime.dwLowDateTime;
    constexpr qint64 kEpochDiff = Q_INT64_C(116444736000000000);  // 1601 -> 1970
    out->mtime = ft == 0 ? 0 : (static_cast<qint64>(ft) - kEpochDiff) / 10000000;
    out->key.clear();
    if (wantKey && (info.nFileIndexHigh || info.nFileIndexLow)) {
        out->key = QStringLiteral("%1:%2%3")
                       .arg(static_cast<qulonglong>(info.dwVolumeSerialNumber), 0, 16)
                       .arg(static_cast<qulonglong>(info.nFileIndexHigh), 8, 16, QLatin1Char('0'))
                       .arg(static_cast<qulonglong>(info.nFileIndexLow), 8, 16, QLatin1Char('0'));
    }
    return true;
#else
    Q_UNUSED(wantKey);
    return statWithQt(path, out);
#endif
}

QHash<QString, QString> localVolumes() {
    QHash<QString, QString> out;
#ifdef Q_OS_WIN
    for (const QFileInfo& d : QDir::drives()) {
        const QString root = d.absoluteFilePath();  // "E:/"
        const QString native = QDir::toNativeSeparators(root);
        const UINT type = GetDriveTypeW(wide(native));
        if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE)
            continue;  // network / CD drives can be slow and have no stable ids
        DWORD serial = 0;
        if (GetVolumeInformationW(wide(native), nullptr, 0, &serial, nullptr, nullptr, nullptr, 0))
            out.insert(QString::number(static_cast<qulonglong>(serial), 16), root);
    }
#endif
    return out;
}

QString pathForFileKey(const QString& key, const QHash<QString, QString>& volumes) {
#ifdef Q_OS_WIN
    // key = "<volume serial hex>:<16 hex digits file id>" (see fileKey)
    const qsizetype colon = key.indexOf(QLatin1Char(':'));
    if (colon <= 0)
        return QString();
    const QString root = volumes.value(key.left(colon).toLower());
    if (root.isEmpty())
        return QString();
    bool ok = false;
    const qulonglong id = key.mid(colon + 1).toULongLong(&ok, 16);
    if (!ok || id == 0)
        return QString();

    // Any handle on the volume serves as the "hint" for OpenFileById.
    HANDLE vol = CreateFileW(wide(QDir::toNativeSeparators(root)), FILE_READ_ATTRIBUTES,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                             OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (vol == INVALID_HANDLE_VALUE)
        return QString();
    FILE_ID_DESCRIPTOR desc = {};
    desc.dwSize = sizeof(desc);
    desc.Type = FileIdType;
    desc.FileId.QuadPart = static_cast<LONGLONG>(id);  // includes the NTFS sequence number,
                                                       // so a reused record does not match
    HANDLE h = OpenFileById(vol, &desc, FILE_READ_ATTRIBUTES,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            FILE_FLAG_BACKUP_SEMANTICS);
    CloseHandle(vol);
    if (h == INVALID_HANDLE_VALUE)
        return QString();
    wchar_t buf[4096];
    const DWORD n = GetFinalPathNameByHandleW(h, buf, 4096, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(h);
    if (n == 0 || n >= 4096)
        return QString();
    QString path = QString::fromWCharArray(buf, static_cast<int>(n));
    if (path.startsWith(QLatin1String("\\\\?\\UNC\\")))
        return QString();
    if (path.startsWith(QLatin1String("\\\\?\\")))
        path = path.mid(4);
    return QDir::cleanPath(QDir::fromNativeSeparators(path));
#else
    Q_UNUSED(key);
    Q_UNUSED(volumes);
    return QString();
#endif
}

void showInFileManager(const QString& path) {
#ifdef Q_OS_WIN
    // The shell API instead of "explorer /select,<path>": no command line to quote
    // (commas and spaces in names), and an already open Explorer window is reused.
    const QString native = QDir::toNativeSeparators(QDir::cleanPath(path));
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool shown = false;
    if (PIDLIST_ABSOLUTE item = ILCreateFromPathW(wide(native))) {
        AllowSetForegroundWindow(ASFW_ANY);  // let Explorer come to the front
        shown = SUCCEEDED(SHOpenFolderAndSelectItems(item, 0, nullptr, 0));
        ILFree(item);
    }
    if (SUCCEEDED(init))
        CoUninitialize();
    if (shown)
        return;
#endif
    // Not on Windows, or the item is gone: open its folder at least.
    QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
}

}  // namespace tagnav::platform
