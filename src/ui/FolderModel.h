#pragma once

#include "core/Types.h"

#include <QAbstractTableModel>
#include <QFileIconProvider>
#include <QHash>
#include <QIcon>
#include <QSortFilterProxyModel>
#include <QThread>

#include <atomic>

namespace tagnav {

// Which files of a folder the Browse tab shows (folders are always shown).
enum class TagFilter { All, Untagged, Tagged };

// Table model of ONE folder on disk (like a file manager listing), with an extra
// Tags column filled from the tagged files of all libraries.
// The folder is read on a helper thread, so a big or slow folder (network, USB)
// never freezes the window; the previous listing stays until the new one is in.
class FolderModel : public QAbstractTableModel {
    Q_OBJECT
public:
    enum Column { Name, Tags, Rating, Size, Modified, Type, ColumnCount };

    struct Entry {
        QString name;
        QString absPath;
        QString key;       // keyFor(absPath), computed once
        QString sortName;  // lower-case name, for sorting
        bool isDir = false;
        qint64 size = 0;
        qint64 mtime = 0;
    };

    explicit FolderModel(QObject* parent = nullptr);
    ~FolderModel() override;

    // Starts reading `dir`; folderReady follows. A newer request replaces an older one.
    void setFolder(const QString& dir);
    const QString& folder() const { return m_folder; }
    void refresh();  // reads the current folder again

    // Files of all online libraries (tagged, rated or with a note), keyed by keyFor(absPath).
    void setTagged(QHash<QString, FileRecord> tagged);
    // Colour of each tag, keyed by lower-case name. Names not listed have no colour.
    void setTagColors(const QHash<QString, QString>& colors);
    bool isTagged(const Entry& entry) const;  // has at least one tag

    const Entry& entryAt(int row) const { return m_entries.at(row); }
    // The library record for a tagged file, or a plain record (id 0, no tags).
    FileRecord recordFor(const Entry& entry) const;
    static QString keyFor(const QString& path);
    const QHash<QString, FileRecord>& tagged() const { return m_tagged; }
    // Sort order of two rows for a column (used by FolderFilterProxy): folders
    // first, names in natural order ("2" before "10") as in Explorer.
    bool lessThan(int rowA, int rowB, int column) const;

    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;

    // In-place rename (Name column) and drag & drop of rows onto a folder row.
    // Nothing is changed on disk here: the requests are handed to the window,
    // which runs the real file operation and keeps the tags in step.
    Qt::ItemFlags flags(const QModelIndex& index) const override;
    bool setData(const QModelIndex& index, const QVariant& value, int role) override;
    QStringList mimeTypes() const override;
    QMimeData* mimeData(const QModelIndexList& indexes) const override;
    Qt::DropActions supportedDragActions() const override;
    Qt::DropActions supportedDropActions() const override;
    bool canDropMimeData(const QMimeData* data, Qt::DropAction action, int row, int column,
                         const QModelIndex& parent) const override;
    bool dropMimeData(const QMimeData* data, Qt::DropAction action, int row, int column,
                      const QModelIndex& parent) override;

signals:
    // ok=false: `dir` is not a folder (any more); the listing shown is kept.
    // reread: the folder shown was read again and updated in place (refresh).
    void folderReady(const QString& dir, bool ok, bool reread);
    void renameRequested(const QString& absPath, const QString& newName);
    void dropRequested(const QStringList& paths, const QString& destDir, bool copy);

private:
    void applyListing(const QString& dir, quint64 generation, bool ok, QList<Entry> entries);
    // Same folder read again: rows are updated, removed and added in place, so the
    // view keeps its selection, current row and scroll position.
    bool updateInPlace(QList<Entry>& entries);
    static QStringList pathsIn(const QMimeData* data);
    QIcon iconFor(const Entry& entry) const;
    const FileRecord* taggedRecord(const Entry& entry) const;  // files only
    QStringList tagsOf(const Entry& entry) const;
    // Folders get no tags; their Tags cell summarises the tagged files below them.
    struct DirSummary {
        int files = 0;                     // tagged files below the folder
        QList<QPair<QString, int>> tags;   // tag -> number of files, most used first
    };
    void rebuildDirSummaries();
    QString summaryText(const DirSummary& s) const;
    QString summaryTip(const DirSummary& s) const;

    QString m_folder;     // the folder shown
    QString m_requested;  // the folder of the newest request (may still be read)
    QList<Entry> m_entries;
    QHash<QString, FileRecord> m_tagged;
    QHash<QString, QString> m_tagColors;        // lower-case tag -> "#RRGGBB"
    QHash<QString, DirSummary> m_dirSummaries;  // key of a child folder -> summary
    mutable QHash<QString, QIcon> m_icons;
    QFileIconProvider m_iconProvider;

    QThread m_listThread;      // reads folders
    QObject* m_lister;         // lives on m_listThread; context of the reading jobs
    std::atomic<quint64> m_generation{0};  // newest request; older jobs stop early
};

// Sort + tag filter of the Browse listing. Changing the filter only hides rows
// (the folder is not read again). Call refilter() after the tagged files change.
class FolderFilterProxy : public QSortFilterProxyModel {
public:
    explicit FolderFilterProxy(QObject* parent = nullptr);

    TagFilter tagFilter() const { return m_filter; }
    void setTagFilter(TagFilter filter);
    void refilter() { invalidateFilter(); }

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex& sourceParent) const override;
    bool lessThan(const QModelIndex& left, const QModelIndex& right) const override;

private:
    TagFilter m_filter = TagFilter::All;
};

}  // namespace tagnav
