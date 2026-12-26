#include "FolderModel.h"

#include <QBrush>
#include <algorithm>
#include <QDateTime>
#include <QFont>
#include <QPalette>
#include <QGuiApplication>
#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QMimeData>

#include "TagChips.h"

#include <utility>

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

FolderFilterProxy::FolderFilterProxy(QObject* parent) : QSortFilterProxyModel(parent) {}

void FolderFilterProxy::setTagFilter(TagFilter filter) {
    if (m_filter == filter)
        return;
    m_filter = filter;
    invalidateFilter();
}

bool FolderFilterProxy::filterAcceptsRow(int sourceRow, const QModelIndex& sourceParent) const {
    Q_UNUSED(sourceParent);
    if (m_filter == TagFilter::All)
        return true;
    const auto* model = qobject_cast<const FolderModel*>(sourceModel());
    if (!model || sourceRow < 0 || sourceRow >= model->rowCount())
        return true;
    const FolderModel::Entry& e = model->entryAt(sourceRow);
    if (e.isDir)
        return true;  // folders stay, so the user can still navigate
    const bool tagged = model->isTagged(e);
    return m_filter == TagFilter::Tagged ? tagged : !tagged;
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
    rebuildDirSummaries();
    endResetModel();
    return true;
}

void FolderModel::refresh() {
    const QString dir = m_folder;
    if (!dir.isEmpty())
        setFolder(dir);
}

void FolderModel::setTagged(QHash<QString, FileRecord> tagged) {
    m_tagged = std::move(tagged);  // moved, not copied: this can be many thousands of files
    rebuildDirSummaries();
    if (!m_entries.isEmpty())
        emit dataChanged(index(0, Tags), index(static_cast<int>(m_entries.size()) - 1, Rating));
}

void FolderModel::setTagColors(const QHash<QString, QString>& colors) {
    m_tagColors = colors;
    if (!m_entries.isEmpty())
        emit dataChanged(index(0, Tags), index(static_cast<int>(m_entries.size()) - 1, Tags));
}

bool FolderModel::isTagged(const Entry& entry) const {
    return !tagsOf(entry).isEmpty();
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

void FolderModel::rebuildDirSummaries() {
    m_dirSummaries.clear();
    if (m_folder.isEmpty())
        return;
    QString prefix = keyFor(m_folder);
    if (!prefix.endsWith(QLatin1Char('/')))
        prefix += QLatin1Char('/');

    // One pass over all tagged files: each file below this folder counts for the
    // child folder it sits in (directly or deeper).
    QHash<QString, QHash<QString, QPair<QString, int>>> counts;  // child -> lower tag -> (tag, n)
    for (auto it = m_tagged.constBegin(); it != m_tagged.constEnd(); ++it) {
        const QString& key = it.key();
        if (!key.startsWith(prefix) || it.value().tags.isEmpty())
            continue;  // outside, or only rated / with a note
        const qsizetype slash = key.indexOf(QLatin1Char('/'), prefix.size());
        if (slash < 0)
            continue;  // a file directly in this folder, not below a child folder
        const QString child = key.left(slash);
        ++m_dirSummaries[child].files;
        auto& tagCounts = counts[child];
        for (const QString& t : it.value().tags) {
            auto& slot = tagCounts[t.toLower()];
            if (slot.first.isEmpty())
                slot.first = t;
            ++slot.second;
        }
    }
    for (auto it = counts.constBegin(); it != counts.constEnd(); ++it) {
        QList<QPair<QString, int>> list = it.value().values();
        std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) {
            if (a.second != b.second)
                return a.second > b.second;
            return a.first.compare(b.first, Qt::CaseInsensitive) < 0;
        });
        m_dirSummaries[it.key()].tags = list;
    }
}

QString FolderModel::summaryText(const DirSummary& s) const {
    constexpr int kShown = 4;
    QStringList parts;
    for (int i = 0; i < s.tags.size() && i < kShown; ++i)
        parts << QStringLiteral("%1 (%2)").arg(s.tags.at(i).first).arg(s.tags.at(i).second);
    QString text = parts.join(QStringLiteral(", "));
    if (s.tags.size() > kShown)
        text += tr(", +%1 more").arg(s.tags.size() - kShown);
    return text;
}

QString FolderModel::summaryTip(const DirSummary& s) const {
    QStringList lines;
    lines << tr("Folders have no tags. Files inside (incl. subfolders) with tags: %1").arg(s.files);
    for (const auto& t : s.tags)
        lines << tr("  %1: %n file(s)", nullptr, t.second).arg(t.first);
    return lines.join(QLatin1Char('\n'));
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
            if (e.isDir) {
                const auto it = m_dirSummaries.constFind(keyFor(e.absPath));
                return it != m_dirSummaries.constEnd() ? summaryText(it.value()) : QString();
            }
            return tagsOf(e).join(QStringLiteral(", "));
        case Rating: {
            if (e.isDir)
                return QString();
            const auto it = m_tagged.constFind(keyFor(e.absPath));
            return it != m_tagged.constEnd() ? QString(it.value().rating, QChar(0x2605)) : QString();
        }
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
        case Rating: {
            const auto it = m_tagged.constFind(keyFor(e.absPath));
            return e.isDir || it == m_tagged.constEnd() ? -1 : it.value().rating;
        }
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
    case tagchips::ChipsRole:
        if (index.column() == Tags && !e.isDir)
            return tagchips::chipsFor(tagsOf(e), m_tagColors);
        break;
    case Qt::TextAlignmentRole:
        if (index.column() == Size)
            return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
        break;
    case Qt::ForegroundRole:  // folder summaries are dimmed: they are not the folder's own tags
        if (index.column() == Tags && e.isDir)
            return QBrush(QGuiApplication::palette().color(QPalette::Disabled, QPalette::Text));
        break;
    case Qt::FontRole:
        if (index.column() == Tags && e.isDir) {
            QFont f;
            f.setItalic(true);
            return f;
        }
        break;
    case Qt::ToolTipRole:
        if (index.column() == Tags && e.isDir) {
            const auto it = m_dirSummaries.constFind(keyFor(e.absPath));
            if (it != m_dirSummaries.constEnd())
                return summaryTip(it.value());
        }
        if (!e.isDir) {
            const auto it = m_tagged.constFind(keyFor(e.absPath));
            if (it != m_tagged.constEnd() && !it.value().note.isEmpty())
                return QDir::toNativeSeparators(e.absPath) + QStringLiteral("\n\n") + it.value().note;
        }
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
    case Rating:
        return tr("Rating");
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
