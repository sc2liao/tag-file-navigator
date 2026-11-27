#include "FolderModel.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QLocale>

namespace tagnav {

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

}  // namespace tagnav
