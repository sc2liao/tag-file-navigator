#pragma once

#include <QList>
#include <QMetaType>
#include <QString>
#include <QStringList>

namespace tagnav {

// One tagged file as shown in the result list.
struct FileRecord {
    qint64 id = 0;           // row id inside its library database
    QString libraryId;       // which library it came from
    QString libraryName;
    QString relPath;         // path as stored in the database
    QString absPath;         // resolved on this computer (drive letter included)
    QString name;
    qint64 size = 0;
    qint64 mtime = 0;        // seconds since epoch
    bool missing = false;    // file was not found at last check
    QStringList tags;
    int rating = 0;          // 0 = no rating, 1..5 stars
    QString note;            // free text, may be empty
};

struct TagInfo {
    QString name;
    int count = 0;
    QString color;  // "#RRGGBB", or empty for no color
};

// Rating and note of one file, by path (undo snapshots, moves between libraries).
struct FileMeta {
    QString path;
    int rating = 0;
    QString note;
};

enum class MatchMode { All, Any };

struct QueryParams {
    QStringList tags;           // must have (all or any, see mode)
    QStringList excludeTags;    // must NOT have any of these
    MatchMode mode = MatchMode::All;
    QString nameFilter;         // matches the file name or the note
    int minRating = 0;          // only files with at least this many stars
};

}  // namespace tagnav

Q_DECLARE_METATYPE(tagnav::FileRecord)
Q_DECLARE_METATYPE(tagnav::TagInfo)
Q_DECLARE_METATYPE(tagnav::QueryParams)
