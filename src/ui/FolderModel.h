#pragma once

#include "core/Types.h"

#include <QAbstractTableModel>
#include <QFileIconProvider>
#include <QHash>
#include <QIcon>
#include <QSortFilterProxyModel>

namespace tagnav {

// Which files of a folder the Browse tab shows (folders are always shown).
enum class TagFilter { All, Untagged, Tagged };

// Table model of ONE folder on disk (like a file manager listing), with an extra
// Tags column filled from the tagged files of all libraries.
// Qt::UserRole holds a sort key for each column (used by the sort proxy).
class FolderModel : public QAbstractTableModel {
    Q_OBJECT
public:
    enum Column { Name, Tags, Rating, Size, Modified, Type, ColumnCount };

    struct Entry {
        QString name;
        QString absPath;
        bool isDir = false;
        qint64 size = 0;
        qint64 mtime = 0;
    };

    explicit FolderModel(QObject* parent = nullptr);

    // Lists `dir`. Returns false (and changes nothing) if it is not a readable folder.
    bool setFolder(const QString& dir);
    const QString& folder() const { return m_folder; }
    void refresh();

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
    void renameRequested(const QString& absPath, const QString& newName);
    void dropRequested(const QStringList& paths, const QString& destDir, bool copy);

private:
    static QStringList pathsIn(const QMimeData* data);
    QIcon iconFor(const Entry& entry) const;
    QStringList tagsOf(const Entry& entry) const;
    // Folders get no tags; their Tags cell summarises the tagged files below them.
    struct DirSummary {
        int files = 0;                     // tagged files below the folder
        QList<QPair<QString, int>> tags;   // tag -> number of files, most used first
    };
    void rebuildDirSummaries();
    QString summaryText(const DirSummary& s) const;
    QString summaryTip(const DirSummary& s) const;

    QString m_folder;
    QList<Entry> m_entries;
    QHash<QString, FileRecord> m_tagged;
    QHash<QString, QString> m_tagColors;        // lower-case tag -> "#RRGGBB"
    QHash<QString, DirSummary> m_dirSummaries;  // keyFor(child folder path) -> summary
    mutable QHash<QString, QIcon> m_icons;
    QFileIconProvider m_iconProvider;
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

private:
    TagFilter m_filter = TagFilter::All;
};

}  // namespace tagnav
