#include "FileTableModel.h"

#include <QBrush>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QLocale>

#include "TagChips.h"

namespace tagnav {

FileTableModel::FileTableModel(QObject* parent) : QAbstractTableModel(parent) {}

void FileTableModel::setRows(const QList<FileRecord>& rows) {
    beginResetModel();
    m_rows = rows;
    endResetModel();
}

void FileTableModel::setTagColors(const QHash<QString, QString>& colors) {
    m_tagColors = colors;
    if (!m_rows.isEmpty())
        emit dataChanged(index(0, Tags), index(static_cast<int>(m_rows.size()) - 1, Tags));
}

int FileTableModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(m_rows.size());
}

int FileTableModel::columnCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : ColumnCount;
}

QVariant FileTableModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= m_rows.size())
        return {};
    const FileRecord& r = m_rows.at(index.row());
    const QString folder = QDir::toNativeSeparators(QFileInfo(r.absPath).path());

    switch (role) {
    case Qt::DisplayRole:
        switch (index.column()) {
        case Name:
            return r.missing ? tr("%1  (missing)").arg(r.name) : r.name;
        case Tags:
            return r.tags.join(QStringLiteral(", "));
        case Folder:
            return folder;
        case Size:
            return QLocale().formattedDataSize(r.size);
        case Modified:
            return QDateTime::fromSecsSinceEpoch(r.mtime).toString(QStringLiteral("yyyy-MM-dd HH:mm"));
        case LibraryName:
            return r.libraryName;
        case Rating:
            return QString(r.rating, QChar(0x2605));  // black stars
        case Note:
            return r.note.section(QLatin1Char('\n'), 0, 0);
        }
        break;
    case Qt::UserRole:  // sort key
        switch (index.column()) {
        case Name:
            return r.name.toLower();
        case Tags:
            return r.tags.join(QLatin1Char(',')).toLower();
        case Folder:
            return folder.toLower();
        case Size:
            return r.size;
        case Modified:
            return r.mtime;
        case LibraryName:
            return r.libraryName.toLower();
        case Rating:
            return r.rating;
        case Note:
            return r.note.toLower();
        }
        break;
    case Qt::ForegroundRole:
        if (r.missing)
            return QBrush(Qt::gray);
        break;
    case tagchips::ChipsRole:
        if (index.column() == Tags)
            return tagchips::chipsFor(r.tags, m_tagColors);
        break;
    case Qt::ToolTipRole:
        if (!r.note.isEmpty())
            return QDir::toNativeSeparators(r.absPath) + QStringLiteral("\n\n") + r.note;
        return QDir::toNativeSeparators(r.absPath);
    case Qt::TextAlignmentRole:
        if (index.column() == Size)
            return QVariant::fromValue(Qt::AlignRight | Qt::AlignVCenter);
        break;
    }
    return {};
}

QVariant FileTableModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
        return {};
    switch (section) {
    case Name:
        return tr("Name");
    case Tags:
        return tr("Tags");
    case Folder:
        return tr("Folder");
    case Size:
        return tr("Size");
    case Modified:
        return tr("Modified");
    case LibraryName:
        return tr("Library");
    case Rating:
        return tr("Rating");
    case Note:
        return tr("Note");
    }
    return {};
}

}  // namespace tagnav
