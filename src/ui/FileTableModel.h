#pragma once

#include "core/Types.h"

#include <QAbstractTableModel>
#include <QHash>

namespace tagnav {

// Read-only table model over the merged query result. Qt views only ask for the
// rows they currently show, so large result lists stay responsive.
// Qt::UserRole holds a sort key for each column (used by the sort proxy).
class FileTableModel : public QAbstractTableModel {
    Q_OBJECT
public:
    enum Column { Name, Tags, Rating, Folder, Size, Modified, LibraryName, Note, ColumnCount };

    explicit FileTableModel(QObject* parent = nullptr);

    void setRows(const QList<FileRecord>& rows);
    const FileRecord& at(int row) const { return m_rows.at(row); }
    // Colour of each tag, keyed by lower-case name. Names not listed have no colour.
    void setTagColors(const QHash<QString, QString>& colors);

    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;

private:
    QList<FileRecord> m_rows;
    QHash<QString, QString> m_tagColors;
};

}  // namespace tagnav
