#pragma once

#include "Library.h"
#include "Types.h"

#include <QHash>
#include <QObject>
#include <QSet>
#include <QTimer>

#include <functional>

namespace tagnav {

// Owns all libraries of this computer, routes edits to the right one and merges
// query results and tag lists from every Online library.
//
// Libraries are never joined inside SQLite (no ATTACH): each is queried on its
// own thread and the lists are merged here, so a USB disk disappearing can only
// ever remove its own rows.
class LibraryManager : public QObject {
    Q_OBJECT
public:
    explicit LibraryManager(QObject* parent = nullptr);
    ~LibraryManager() override;  // writes the backups that are still due

    // Reads the library list from the per-computer settings (creating the default
    // "Local disk" library on first run) and starts connecting.
    void load();

    QList<Library*> libraries() const { return m_libs; }
    Library* localLibrary() const { return m_local; }
    Library* findById(const QString& id) const;

    // Adds an existing library file (create=false, validated first) or creates a
    // new one (create=true). Returns nullptr and sets err on failure.
    Library* addLibrary(const QString& dbPath, const QString& name, bool create, QString* err);
    // Creates "<driveRoot>/.tagnav/tags.db" so tags travel with that drive.
    Library* createDriveLibrary(const QString& driveRoot, QString* err);
    void removeLibrary(Library* lib);  // forgets it; never deletes the database file

    // Which library stores tags for this file: a drive library whose root contains
    // the path, otherwise the local library.
    Library* libraryForPath(const QString& absPath) const;

    // Detection. `tick` runs every few seconds as a safety net; `driveEvent`
    // runs on a Windows device-change notification and also tries to find a
    // known USB disk that came back under a different drive letter.
    void tick();
    void driveEvent();

    // View. The search runs in memory over the files already read, so a new
    // search is answered at once (resultsChanged is emitted before returning).
    void setQuery(const QueryParams& params);
    void reload();  // reads every online library again
    QStringList knownTags() const;
    // Tags of all online libraries, merged by name (case-insensitive), with counts.
    QList<TagInfo> mergedTags() const;

    // Edits (asynchronous). tagFiles returns false and sets err if a target
    // library is not available.
    bool tagFiles(const QStringList& absPaths, const QStringList& tags, QString* err);
    void untag(const QList<FileRecord>& rows, const QStringList& tags);
    void removeFiles(const QList<FileRecord>& rows);
    // Star rating (0 clears) / note ("" clears). Like tagFiles, a file gets a row
    // in its library if needed. Return false and set err if a library is offline.
    bool setRating(const QStringList& absPaths, int rating, QString* err);
    bool setNote(const QStringList& absPaths, const QString& note, QString* err);

    // Files or folders were moved, renamed (copied=false) or copied (copied=true)
    // on disk: make the tags follow. Each pair is (old path, new path); a folder
    // pair covers every tagged file below it. A file that lands under another
    // library's root moves to that library.
    void pathsMoved(const QList<QPair<QString, QString>>& moves, bool copied);
    // Files or folders were deleted on disk: drop the tags of everything below them.
    void pathsDeleted(const QStringList& paths);

    // Undo helpers, by file path: add back / take off the given tags of each file.
    void restoreTags(const QList<QPair<QString, QStringList>>& pathTags);
    void removeTagsByPath(const QList<QPair<QString, QStringList>>& pathTags);
    // Tags of every tagged file at or below the given paths (for undo snapshots).
    QList<QPair<QString, QStringList>> tagsUnder(const QStringList& paths) const;
    // Rating and note of each file at or below the paths that has one of them.
    QList<FileMeta> metaUnder(const QStringList& paths) const;
    // Sets rating and note of each file exactly as given (zero / empty clear them).
    void restoreMeta(const QList<FileMeta>& metas);

    // Tag management in every online library. Returns the names of enabled
    // libraries that are offline now (they are not changed).
    QStringList renameTag(const QString& from, const QString& to);
    QStringList deleteTag(const QString& name);
    // Colour of a tag in every online library ("" clears it).
    QStringList setTagColor(const QString& name, const QString& color);

    // Check for missing files and find moved/renamed ones again (all online
    // libraries). verbose: report the missing count (the "Check files" menu).
    void checkAll();
    void maintainAll(bool verbose);
    // Called when the user comes back to the window: runs maintainAll at most
    // every couple of minutes, so changes made in Explorer are picked up.
    void maintainSoon();
    void relinkAll(const QStringList& dirs);

    void saveSettings();
    // Folder holding the automatic JSON backups of the local libraries. A backup
    // is written at most every 10 minutes after a change and on exit; the last
    // version of each of the previous days is kept next to it.
    QString backupDir() const { return m_backupDir; }
    void flushBackups();  // writes the backups that are due now
    // True while any library is still working on posted jobs.
    bool isBusy() const;

signals:
    void librariesChanged();
    void resultsChanged(const QList<tagnav::FileRecord>& rows);
    void tagsChanged(const QList<tagnav::TagInfo>& tags);
    // Every tagged file of every online library, unfiltered (for the folder browser).
    void allFilesChanged(const QList<tagnav::FileRecord>& rows);
    void message(const QString& text);
    void busyChanged(bool busy);

private slots:
    void onStateChanged();
    void onQueryFinished(tagnav::Library* lib, quint64 token, QList<tagnav::FileRecord> rows);
    void onTagsLoaded(tagnav::Library* lib, QList<tagnav::TagInfo> tags);
    void onDataChanged(tagnav::Library* lib);

private:
    Library* createLibrary(const QString& id, const QString& name, const QString& path, bool enabled);
    void refreshStates(bool relocate);
    void tryRelocate(Library* lib);
    void loadLibrary(Library* lib);  // all its files and tags, answered asynchronously
    void reloadChanged();            // the libraries that reported a change
    void schedulePublish();
    void publish();                  // emits what changed since the last publish
    QList<FileRecord> allRows() const;
    void emitResults(const QList<FileRecord>& all);
    void writeBackups();
    QString backupFileFor(const Library* lib) const;
    bool usable(const Library* lib) const;
    QStringList offlineNames() const;
    // Hands each library its share of the paths. Returns false and sets err if a
    // library that should get some of them is not available (the others still do).
    bool forEachLibrary(const QStringList& absPaths,
                        const std::function<void(Library*, const QStringList&)>& apply, QString* err);
    static QString safeFileName(const QString& s);

    QList<Library*> m_libs;
    Library* m_local = nullptr;

    QueryParams m_params;
    QHash<QString, QList<FileRecord>> m_allResults;  // library id -> all its files
    QHash<QString, QList<TagInfo>> m_tags;           // library id -> tags
    QHash<QString, quint64> m_loadToken;             // library id -> latest load request
    quint64 m_tokenCounter = 0;
    QSet<QString> m_changed;    // libraries to read again when m_reloadTimer fires
    QSet<QString> m_backupDue;  // local libraries changed since their last backup
    bool m_rowsDirty = false;   // what publish() still has to emit
    bool m_tagsDirty = false;
    QTimer m_reloadTimer;
    QTimer m_publishTimer;
    QTimer m_backupTimer;
    QTimer m_maintainTimer;     // periodic automatic re-link
    qint64 m_lastMaintain = 0;  // msecs since epoch
    QString m_backupDir;
};

}  // namespace tagnav
