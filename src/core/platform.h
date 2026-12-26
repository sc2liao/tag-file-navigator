#pragma once

#include <QHash>
#include <QString>

// Small OS-specific helpers. On non-Windows systems they return neutral values
// so the core library still builds and the unit tests can run anywhere.
namespace tagnav::platform {

// "E:/" for any path on drive E:, empty for UNC / non-Windows paths.
QString driveRootOf(const QString& path);

// True when the path is on the Windows system drive (usually C:).
// Always true on non-Windows so no "create drive library" prompt is shown.
bool isSystemDrive(const QString& path);

// Volume serial number of a drive, as hex text. Used to recognise the same USB
// disk when it comes back with a different drive letter. Empty if unknown.
QString volumeSerial(const QString& driveRoot);

// True for NTFS / ReFS, where file IDs stay stable across rename and move.
// FAT / exFAT (most USB sticks) return false.
bool hasStableFileIds(const QString& driveRoot);

// NTFS file ID ("<volume serial>:<index>"), or empty if unavailable.
QString fileKey(const QString& path);

// Local fixed and removable drives: volume serial (as in fileKey) -> "E:/".
QHash<QString, QString> localVolumes();

// Where the file with this fileKey() is now (it may have been moved or renamed
// anywhere on the same NTFS volume), or empty if it no longer exists.
// `volumes` comes from localVolumes().
QString pathForFileKey(const QString& key, const QHash<QString, QString>& volumes);

// Open the file manager with the file selected (Windows Explorer).
void showInFileManager(const QString& path);

}  // namespace tagnav::platform
