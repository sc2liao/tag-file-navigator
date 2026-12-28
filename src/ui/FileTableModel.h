#pragma once

#include "core/Types.h"

#include <QAbstractTableModel>
#include <QHash>

namespace tagnav {

// Read-only table model over the merged query result. Qt views only ask for the
// rows they currently show, so large result lists stay responsive.
// The model sorts itself (QTableView::setSortingEnabled calls sort()): the sort
// keys are worked out once per sort instead of in every comparison, which keeps
// a sort of 100 000 rows well under a second. Names sort in natural order
// ("2" before "10"), as in Explorer.
class FileTableModel : public QAbstractTableModel {
    Q_OBJECT
public:
    enum Column { Name, Tags, Rating, Folder, Size, Modified, LibraryName, Note, ColumnCount };

    explicit FileTableModel(QObject* parent = nullptr);

    // Replaces all rows (a model reset), sorted by the current sort column.
    void setRows(const QList<FileRecord>& rows);
    const FileRecord& at(int row) const { return m_rows.at(row); }
    // Colour of each tag, keyed by lower-case name. Names not listed have no colour.
    void setTagColors(const QHash<QString, QString>& colors);

    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
    void sort(int column, Qt::SortOrder order = Qt::AscendingOrder) override;

private:
    // Row numbers of `rows` in sorted order.
    QList<int> sortedOrder(const QList<FileRecord>& rows) const;

    QList<FileRecord> m_rows;
    QHash<QString, QString> m_tagColors;
    int m_sortColumn = Name;
    Qt::SortOrder m_sortOrder = Qt::AscendingOrder;
};

}  // namespace tagnav
