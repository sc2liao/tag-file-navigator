#include "FolderModel.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QMimeData>

namespace tagnav {

namespace {
// Internal format only: dragging rows out to Explorer is not offered, because
// Explorer would move the files without updating their tags.
const QString kMime = QStringLiteral("application/x-tagnav-paths");
}  // namespace

FolderModel::FolderModel(QObject* parent) : QAbstractTableModel(parent) {}

QString FolderModel::keyFor(const QString& path) {
    return QDir::cleanPath(path).toLower();
}

bool FolderModel::setFolder(const QString& dirIn) {
    const QString dir = QDir::cleanPath(dirIn);
    if (dir.isEmpty() || !QFileInfo(dir).isDir())
        return false;

    QList<Entry> entries;
    const QFileInfoList list = QDir(dir).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot);
    for (const QFileInfo& fi : list) {
        if (fi.fileName().compare(QLatin1String(".tagnav"), Qt::CaseInsensitive) == 0)
            continue;  // our own database folder on USB drives
        Entry e;
        e.name = fi.fileName();
        e.absPath = QDir::cleanPath(fi.absoluteFilePath());
        e.isDir = fi.isDir();
        e.size = e.isDir ? 0 : fi.size();
        e.mtime = fi.lastModified().toSecsSinceEpoch();
        entries.append(e);
    }

    beginResetModel();
    m_folder = dir;
    m_entries = entries;
    endResetModel();
    return true;
}

void FolderModel::refresh() {
    const QString dir = m_folder;
    if (!dir.isEmpty())
        setFolder(dir);
}

void FolderModel::setTagged(const QHash<QString, FileRecord>& tagged) {
    m_tagged = tagged;
    if (!m_entries.isEmpty())
        emit dataChanged(index(0, Tags), index(static_cast<int>(m_entries.size()) - 1, Tags));
}

FileRecord FolderModel::recordFor(const Entry& entry) const {
    const auto it = m_tagged.constFind(keyFor(entry.absPath));
    if (it != m_tagged.constEnd())
        return it.value();
    FileRecord r;
    r.absPath = entry.absPath;
    r.name = entry.name;
    r.size = entry.size;
    r.mtime = entry.mtime;
    return r;
}

QStringList FolderModel::tagsOf(const Entry& entry) const {
    if (entry.isDir)
        return QStringList();
    const auto it = m_tagged.constFind(keyFor(entry.absPath));
    return it != m_tagged.constEnd() ? it.value().tags : QStringList();
}

QIcon FolderModel::iconFor(const Entry& entry) const {
    // Cache by extension so a folder with thousands of files asks Windows only once per type.
    QString key;
    if (entry.isDir) {
        key = QStringLiteral(":dir");
    } else {
        const QString suffix = QFileInfo(entry.name).suffix().toLower();
        const bool own = suffix.isEmpty() || suffix == QLatin1String("exe") ||
                         suffix == QLatin1String("lnk") || suffix == QLatin1String("ico");
        key = own ? entry.absPath : suffix;
    }
    auto it = m_icons.find(key);
    if (it == m_icons.end())
        it = m_icons.insert(key, m_iconProvider.icon(QFileInfo(entry.absPath)));
    return it.value();
}

int FolderModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(m_entries.size());
}

int FolderModel::columnCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : ColumnCount;
}

QVariant FolderModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= m_entries.size())
        return {};
    const Entry& e = m_entries.at(index.row());

    switch (role) {
    case Qt::DisplayRole:
        switch (index.column()) {
        case Name:
            return e.name;
        case Tags:
            return tagsOf(e).join(QStringLiteral(", "));
        case Size:
            return e.isDir ? QString() : QLocale().formattedDataSize(e.size);
        case Modified:
            return QDateTime::fromSecsSinceEpoch(e.mtime).toString(QStringLiteral("yyyy-MM-dd HH:mm"));
        case Type: {
            if (e.isDir)
                return tr("Folder");
            const QString suffix = QFileInfo(e.name).suffix();
            return suffix.isEmpty() ? tr("File") : tr("%1 file").arg(suffix.toUpper());
        }
        }
        break;
    case Qt::UserRole:  // sort key; folders sort before files by name
        switch (index.column()) {
        case Name:
            return (e.isDir ? QStringLiteral("0") : QStringLiteral("1")) + e.name.toLower();
        case Tags:
            return tagsOf(e).join(QLatin1Char(',')).toLower();
        case Size:
            return e.isDir ? qint64(-1) : e.size;
        case Modified:
            return e.mtime;
        case Type:
            return (e.isDir ? QStringLiteral("0") : QStringLiteral("1")) +
                   QFileInfo(e.name).suffix().toLower();
        }
        break;
    case Qt::DecorationRole:
        if (index.column() == Name)
            return iconFor(e);
        break;
    case Qt::TextAlignmentRole:
        if (index.column() == Size)
            return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
        break;
    case Qt::ToolTipRole:
        return QDir::toNativeSeparators(e.absPath);
    }
    return {};
}

QVariant FolderModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
        return {};
    switch (section) {
    case Name:
        return tr("Name");
    case Tags:
        return tr("Tags");
    case Size:
        return tr("Size");
    case Modified:
        return tr("Modified");
    case Type:
        return tr("Type");
    }
    return {};
}

Qt::ItemFlags FolderModel::flags(const QModelIndex& index) const {
    Qt::ItemFlags f = QAbstractTableModel::flags(index);
    if (!index.isValid() || index.row() >= m_entries.size())
        return f;
    f |= Qt::ItemIsDragEnabled;
    if (index.column() == Name)
        f |= Qt::ItemIsEditable;
    if (m_entries.at(index.row()).isDir)
        f |= Qt::ItemIsDropEnabled;
    return f;
}

bool FolderModel::setData(const QModelIndex& index, const QVariant& value, int role) {
    if (role != Qt::EditRole || !index.isValid() || index.column() != Name ||
        index.row() >= m_entries.size())
        return false;
    const Entry& e = m_entries.at(index.row());
    const QString name = value.toString().trimmed();
    if (!name.isEmpty() && name != e.name)
        emit renameRequested(e.absPath, name);
    return false;  // the listing is refreshed after the real rename
}

QStringList FolderModel::mimeTypes() const {
    return {kMime};
}

QMimeData* FolderModel::mimeData(const QModelIndexList& indexes) const {
    QStringList paths;
    for (const QModelIndex& idx : indexes) {
        if (!idx.isValid() || idx.row() >= m_entries.size())
            continue;
        const QString& p = m_entries.at(idx.row()).absPath;
        if (!paths.contains(p))
            paths << p;
    }
    auto* data = new QMimeData;
    data->setData(kMime, paths.join(QLatin1Char('\n')).toUtf8());
    return data;
}

Qt::DropActions FolderModel::supportedDragActions() const {
    return Qt::MoveAction | Qt::CopyAction;
}

Qt::DropActions FolderModel::supportedDropActions() const {
    return Qt::MoveAction | Qt::CopyAction;
}

QStringList FolderModel::pathsIn(const QMimeData* data) {
    if (!data || !data->hasFormat(kMime))
        return {};
    return QString::fromUtf8(data->data(kMime)).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
}

bool FolderModel::canDropMimeData(const QMimeData* data, Qt::DropAction action, int, int,
                                  const QModelIndex& parent) const {
    if (action != Qt::MoveAction && action != Qt::CopyAction)
        return false;
    if (!parent.isValid() || parent.row() >= m_entries.size() || !m_entries.at(parent.row()).isDir)
        return false;
    const QStringList paths = pathsIn(data);
    const QString dest = m_entries.at(parent.row()).absPath;
    return !paths.isEmpty() && !paths.contains(dest, Qt::CaseInsensitive);
}

bool FolderModel::dropMimeData(const QMimeData* data, Qt::DropAction action, int row, int column,
                               const QModelIndex& parent) {
    if (!canDropMimeData(data, action, row, column, parent))
        return false;
    emit dropRequested(pathsIn(data), m_entries.at(parent.row()).absPath,
                       action == Qt::CopyAction);
    // false: the view must not remove or clear the dragged rows itself.
    return false;
}

}  // namespace tagnav
