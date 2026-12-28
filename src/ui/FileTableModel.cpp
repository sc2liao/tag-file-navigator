#include "FileTableModel.h"

#include "core/NaturalSort.h"
#include "core/pathutil.h"

#include <QBrush>
#include <QDateTime>
#include <QDir>
#include <QLocale>

#include "TagChips.h"

#include <algorithm>
#include <numeric>
#include <vector>

namespace tagnav {

FileTableModel::FileTableModel(QObject* parent) : QAbstractTableModel(parent) {}

void FileTableModel::setRows(const QList<FileRecord>& rows) {
    QList<FileRecord> sorted;
    if (m_sortColumn >= 0 && rows.size() > 1) {
        const QList<int> order = sortedOrder(rows);
        sorted.reserve(rows.size());
        for (int i : order)
            sorted.append(rows.at(i));
    } else {
        sorted = rows;
    }
    beginResetModel();
    m_rows = std::move(sorted);
    endResetModel();
}

void FileTableModel::setTagColors(const QHash<QString, QString>& colors) {
    m_tagColors = colors;
    if (!m_rows.isEmpty())
        emit dataChanged(index(0, Tags), index(static_cast<int>(m_rows.size()) - 1, Tags));
}

void FileTableModel::sort(int column, Qt::SortOrder order) {
    m_sortColumn = column;
    m_sortOrder = order;
    if (column < 0 || m_rows.size() < 2)
        return;
    const QList<int> perm = sortedOrder(m_rows);  // perm[new row] = old row

    emit layoutAboutToBeChanged({}, QAbstractItemModel::VerticalSortHint);
    QList<FileRecord> sorted;
    sorted.reserve(m_rows.size());
    std::vector<int> newRowOf(static_cast<size_t>(m_rows.size()));
    for (int i = 0; i < perm.size(); ++i) {
        sorted.append(m_rows.at(perm.at(i)));
        newRowOf[static_cast<size_t>(perm.at(i))] = i;
    }
    m_rows = std::move(sorted);
    // Selection and current row follow their files.
    const QModelIndexList from = persistentIndexList();
    QModelIndexList to;
    to.reserve(from.size());
    for (const QModelIndex& idx : from)
        to.append(index(newRowOf[static_cast<size_t>(idx.row())], idx.column()));
    changePersistentIndexList(from, to);
    emit layoutChanged({}, QAbstractItemModel::VerticalSortHint);
}

QList<int> FileTableModel::sortedOrder(const QList<FileRecord>& rows) const {
    const int n = static_cast<int>(rows.size());
    const int column = m_sortColumn;
    const bool byName = column == Name;
    const bool byNumber = column == Size || column == Modified || column == Rating;

    // Keys once per row: a number, or lower-case text compared in natural order.
    std::vector<QString> names(static_cast<size_t>(n));
    std::vector<qint64> num;
    std::vector<QString> text;
    if (!byName)
        num.resize(static_cast<size_t>(n));
    if (!byName && !byNumber)
        text.resize(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        const FileRecord& r = rows.at(i);
        const auto k = static_cast<size_t>(i);
        names[k] = lowerCase(r.name);
        switch (column) {
        case Tags:
            text[k] = lowerCase(r.tags.join(QLatin1Char(',')));
            break;
        case Folder:
            text[k] = lowerCase(parentPath(r.absPath));
            break;
        case LibraryName:
            text[k] = lowerCase(r.libraryName);
            break;
        case Note:
            text[k] = lowerCase(r.note.left(256));
            break;
        case Size:
            num[k] = r.size;
            break;
        case Modified:
            num[k] = r.mtime;
            break;
        case Rating:
            num[k] = r.rating;
            break;
        default:
            break;
        }
    }
    // Many rows share a text key (a folder, a library, a set of tags): put the
    // distinct keys in natural order once, then sort the rows by that rank.
    if (!text.empty()) {
        QHash<QString, qint64> rank;
        std::vector<QString> distinct;
        for (const QString& t : text) {
            if (!rank.contains(t)) {
                rank.insert(t, 0);
                distinct.push_back(t);
            }
        }
        std::sort(distinct.begin(), distinct.end(),
                  [](const QString& x, const QString& y) { return naturalCompare(x, y) < 0; });
        for (size_t r = 0; r < distinct.size(); ++r)
            rank[distinct[r]] = static_cast<qint64>(r);
        for (size_t k = 0; k < text.size(); ++k)
            num[k] = rank.value(text[k]);
    }

    std::vector<int> order(static_cast<size_t>(n));
    std::iota(order.begin(), order.end(), 0);
    const bool descending = m_sortOrder == Qt::DescendingOrder;
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        const auto ka = static_cast<size_t>(a);
        const auto kb = static_cast<size_t>(b);
        int c = 0;
        if (!byName)
            c = num[ka] < num[kb] ? -1 : (num[kb] < num[ka] ? 1 : 0);
        if (c == 0)  // same key: by name, then by path
            c = naturalCompare(names[ka], names[kb]);
        if (c == 0)
            c = rows.at(a).absPath.compare(rows.at(b).absPath, Qt::CaseInsensitive);
        return descending ? c > 0 : c < 0;
    });
    return QList<int>(order.begin(), order.end());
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

    switch (role) {
    case Qt::DisplayRole:
        switch (index.column()) {
        case Name:
            return r.missing ? tr("%1  (missing)").arg(r.name) : r.name;
        case Tags:
            return r.tags.join(QStringLiteral(", "));
        case Folder:
            return QDir::toNativeSeparators(parentPath(r.absPath));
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
