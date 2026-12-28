#pragma once

#include "LibraryDb.h"
#include "Types.h"

#include <QMetaObject>
#include <QObject>
#include <QThread>

#include <utility>

namespace tagnav {

// Lives on the library's own thread and owns the LibraryDb. Every public
// method here must only be called on that thread (Library does this by posting
// lambdas). One thread per library means a slow or hung USB disk can never
// block the other libraries or the UI.
class LibraryWorker : public QObject {
    Q_OBJECT
public:
    LibraryWorker(const QString& connectionName, const QString& libraryId, const QString& dbPath);
    ~LibraryWorker() override;

    void setPath(const QString& path);
    void open(bool create);
    void closeDb();
    void query(quint64 token, QueryParams params, QString libraryName);
    void loadTags();
    void tagFiles(QStringList paths, QStringList tags);
    void untag(QList<qint64> ids, QStringList tags);
    void removeFiles(QList<qint64> ids);
    void relocate(QList<QPair<qint64, QString>> moves);
    void relinkMissing(QStringList dirs);
    void renameTag(QString from, QString to);
    void deleteTag(QString name);
    void setTagColor(QString name, QString color);
    void setRating(QStringList paths, int rating);
    void setNote(QStringList paths, QString note);
    // Missing-file check plus automatic re-link of moved/renamed files.
    // verbose: also report the number of files still missing.
    void autoMaintain(bool verbose);
    // keepDays > 0: first keep the file being replaced as a dated daily copy.
    void exportTo(QString file, QString displayName, bool silent, int keepDays);

signals:
    void opened(bool ok, QString error);
    void ioFailed(QString message);  // storage vanished: library must go offline
    void queryDone(quint64 token, QList<tagnav::FileRecord> rows);
    void tagsDone(QList<tagnav::TagInfo> tags);
    void changed();                  // data was modified
    void info(QString message);

private:
    bool guard();                    // db open and file still reachable?
    void fail(const QString& err);

    LibraryDb m_db;
    // Folder search of autoMaintain is repeated only when something changed.
    int m_lastSearchedMissing = -1;
    qint64 m_lastFolderSearch = 0;  // msecs since epoch
    QString m_libId;
    QString m_path;
};

// UI-thread handle of one library: configuration, state and async operations.
// States: Online (database open), Offline (not reachable), Disabled (user choice).
class Library : public QObject {
    Q_OBJECT
public:
    enum class State { Offline, Online, Disabled };

    Library(const QString& id, const QString& name, const QString& dbPath, bool enabled,
            QObject* parent = nullptr);
    ~Library() override;

    const QString& id() const { return m_id; }
    QString name() const { return m_name; }
    QString dbPath() const { return m_dbPath; }
    QString root() const;                 // empty for non-USB-style libraries
    bool isLocal() const { return root().isEmpty(); }
    State state() const { return m_state; }
    bool enabled() const { return m_enabled; }
    bool isOpening() const { return m_opening; }
    QString lastError() const { return m_lastError; }
    QString volumeSerial() const { return m_serial; }
    // True while jobs posted to the worker thread have not finished yet.
    bool isBusy() const { return m_pending > 0; }
    static QString stateName(State s);

    void setName(const QString& name) { m_name = name; }
    void setVolumeSerial(const QString& serial) { m_serial = serial; }
    void setDbPath(const QString& path);  // e.g. USB came back with another drive letter
    void setEnabled(bool enabled);

    void createDb();                      // create file + schema, then open
    void connectDb(bool force = false);   // try to open an existing library
    void goOffline();

    // Asynchronous operations: results arrive via the signals below.
    void query(quint64 token, const QueryParams& params);
    void loadTags();
    void tagFiles(const QStringList& absPaths, const QStringList& tags);
    void untag(const QList<qint64>& ids, const QStringList& tags);
    void removeFiles(const QList<qint64>& ids);
    void relocate(const QList<QPair<qint64, QString>>& moves);  // files moved/renamed on disk
    void relinkMissing(const QStringList& dirs);
    void renameTag(const QString& from, const QString& to);
    void deleteTag(const QString& name);
    void setTagColor(const QString& name, const QString& color);
    void setRating(const QStringList& absPaths, int rating);
    void setNote(const QStringList& absPaths, const QString& note);
    void autoMaintain(bool verbose);
    // Readable JSON copy. keepDays > 0 keeps that many dated daily copies of it.
    void exportJson(const QString& file, bool silent, int keepDays = 0);

signals:
    void stateChanged();
    void queryFinished(tagnav::Library* lib, quint64 token, QList<tagnav::FileRecord> rows);
    void tagsLoaded(tagnav::Library* lib, QList<tagnav::TagInfo> tags);
    void dataChanged(tagnav::Library* lib);
    void message(QString text);
    void busyChanged(tagnav::Library* lib, bool busy);

private slots:
    void onOpened(bool ok, QString error);
    void onIoFailed(QString message);

private:
    // Runs f on the worker thread. Counts unfinished jobs so the UI can show that
    // the library is still working (big tag edits can take a while).
    template <typename F>
    void post(F&& f) {
        if (m_pending++ == 0)
            emit busyChanged(this, true);
        QMetaObject::invokeMethod(
            m_worker,
            [this, fn = std::forward<F>(f)]() mutable {
                fn();
                // Back on the UI thread. Dropped if this Library is already gone
                // (its destructor stops the worker thread first).
                QMetaObject::invokeMethod(this, [this] {
                    if (--m_pending == 0)
                        emit busyChanged(this, false);
                }, Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
    }
    void setState(State s);

    QString m_id, m_name, m_dbPath, m_serial, m_lastError;
    bool m_enabled;
    int m_pending = 0;  // jobs posted to the worker and not finished (UI thread only)
    bool m_opening = false;
    bool m_broken = false;  // file exists but cannot be opened: do not retry in a loop
    State m_state;
    QThread m_thread;
    LibraryWorker* m_worker = nullptr;
};

}  // namespace tagnav
