#pragma once

#include "core/Types.h"

#include <QAbstractTableModel>
#include <QFileIconProvider>
#include <QHash>
#include <QIcon>

namespace tagnav {

// Table model of ONE folder on disk (like a file manager listing), with an extra
// Tags column filled from the tagged files of all libraries.
// Qt::UserRole holds a sort key for each column (used by the sort proxy).
class FolderModel : public QAbstractTableModel {
    Q_OBJECT
public:
    enum Column { Name, Tags, Size, Modified, Type, ColumnCount };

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

    // Tagged files of all online libraries, keyed by keyFor(absPath).
    void setTagged(const QHash<QString, FileRecord>& tagged);

    const Entry& entryAt(int row) const { return m_entries.at(row); }
    // The library record for a tagged file, or a plain record (id 0, no tags).
    FileRecord recordFor(const Entry& entry) const;
    static QString keyFor(const QString& path);

    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;

private:
    QIcon iconFor(const Entry& entry) const;
    QStringList tagsOf(const Entry& entry) const;

    QString m_folder;
    QList<Entry> m_entries;
    QHash<QString, FileRecord> m_tagged;
    mutable QHash<QString, QIcon> m_icons;
    QFileIconProvider m_iconProvider;
};

}  // namespace tagnav
