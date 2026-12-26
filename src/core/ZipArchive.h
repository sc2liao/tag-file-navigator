#pragma once

#include <QString>
#include <QStringList>

#include <atomic>

namespace tagnav {

struct ZipResult {
    int added = 0;
    QStringList skipped;  // "path: reason" for files that could not be added
    bool cancelled = false;
    QString error;        // the archive could not be written; no file is left behind
};

// Writes the files into a ZIP archive. Entries are stored WITHOUT compression:
// photos, PDFs and Office files are already compressed, so this is fast and
// keeps the code small. Entries are named by file name; a clash gets " (2)",
// " (3)"... before the extension. Limits of the classic ZIP format: 4 GB in
// total and 65535 entries; a single file above 4 GB is skipped.
//
// The archive is written to "<zipPath>.part" and renamed when complete.
// progress (optional) counts processed files; cancel (optional) stops the job
// and removes the partial archive.
ZipResult writeZip(const QString& zipPath, const QStringList& files,
                   std::atomic<bool>* cancel = nullptr, std::atomic<int>* progress = nullptr);

}  // namespace tagnav
