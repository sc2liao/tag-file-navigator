#include "FolderModel.h"

#include "core/NaturalSort.h"
#include "core/pathutil.h"

#include <QBrush>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QLocale>
#include <QMimeData>
#include <QPalette>
#include <QSet>
#include <QTimeZone>

#include "TagChips.h"

#include <algorithm>
#include <utility>

namespace tagnav {

namespace {
// Internal format only: dragging rows out to Explorer is not offered, because
// Explorer would move the files without updating their tags.
const QString kMime = QStringLiteral("application/x-tagnav-paths");

// Reads one folder (runs on the listing thread). Gives up early, returning
// false, once a newer request has been made (`generation` moved on).
bool readFolder(const QString& dir, const std::atomic<quint64>& generation, quint64 mine,
                QList<FolderModel::Entry>* out) {
    if (dir.isEmpty() || !QFileInfo(dir).isDir())
        return false;
    const QString base = dir.endsWith(QLatin1Char('/')) ? dir : dir + QLatin1Char('/');
    // Same entries as QDir::entryInfoList(AllEntries | NoDotAndDotDot): hidden and
    // system files are not shown. The iterator's file info comes with the
    // directory listing, so size, type and time cost no extra disk access.
    QDirIterator it(dir, QDir::AllEntries | QDir::NoDotAndDotDot);
    int n = 0;
    while (it.hasNext()) {
        if ((++n & 255) == 0 && generation.load() != mine)
            return false;
        const QFileInfo fi = it.nextFileInfo();
        const QString name = fi.fileName();
        if (name.compare(QLatin1String(".tagnav"), Qt::CaseInsensitive) == 0)
            continue;  // our own database folder on USB drives
        FolderModel::Entry e;
        e.name = name;
        e.absPath = base + name;  // `dir` is clean, so this is too
        e.key = lowerCase(e.absPath);
        e.sortName = lowerCase(name);
        e.isDir = fi.isDir();
        e.size = e.isDir ? 0 : fi.size();
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
        e.mtime = fi.lastModified(QTimeZone::UTC).toSecsSinceEpoch();
#else
        e.mtime = fi.lastModified().toSecsSinceEpoch();
#endif
        out->append(std::move(e));
    }
    return true;
}

QStringView suffixOf(const QString& name) {
    const qsizetype dot = name.lastIndexOf(QLatin1Char('.'));
    return dot < 0 ? QStringView() : QStringView(name).mid(dot + 1);
}

template <typename T>
int compareValues(T a, T b) {
    return a < b ? -1 : (b < a ? 1 : 0);
}
}  // namespace

FolderModel::FolderModel(QObject* parent) : QAbstractTableModel(parent), m_lister(new QObject) {
    m_lister->moveToThread(&m_listThread);
    connect(&m_listThread, &QThread::finished, m_lister, &QObject::deleteLater);
    m_listThread.setObjectName(QStringLiteral("FolderListing"));
    m_listThread.start();
}

FolderModel::~FolderModel() {
    ++m_generation;  // a listing in progress stops at its next few entries
    m_listThread.quit();
    // A folder on a network drive that stopped answering can block for long.
    if (!m_listThread.wait(2000)) {
        m_listThread.terminate();
        m_listThread.wait();
    }
}

QString FolderModel::keyFor(const QString& path) {
    return lowerCase(QDir::cleanPath(path));
}

void FolderModel::setFolder(const QString& dirIn) {
    const QString dir = QDir::cleanPath(dirIn);
    const quint64 generation = ++m_generation;
    m_requested = dir;
    QMetaObject::invokeMethod(
        m_lister,
        [this, dir, generation] {
            QList<Entry> entries;
            const bool ok = readFolder(dir, m_generation, generation, &entries);
            if (generation != m_generation.load())
                return;  // replaced by a newer request
            // `this` lives on the UI thread: applyListing runs there. If the model is
            // destroyed first, the posted call is dropped with it.
            QMetaObject::invokeMethod(
                this,
                [this, dir, generation, ok, entries = std::move(entries)]() mutable {
                    applyListing(dir, generation, ok, std::move(entries));
                },
                Qt::QueuedConnection);
        },
        Qt::QueuedConnection);
}

void FolderModel::refresh() {
    const QString dir = m_requested.isEmpty() ? m_folder : m_requested;
    if (!dir.isEmpty())
        setFolder(dir);
}

void FolderModel::applyListing(const QString& dir, quint64 generation, bool ok,
                               QList<Entry> entries) {
    if (generation != m_generation.load())
        return;  // a newer request is under way; its result follows
    if (!ok) {
        m_requested = m_folder;  // so refresh() does not ask for the bad folder again
        emit folderReady(dir, false, false);
        return;
    }
    const bool sameFolder = !m_folder.isEmpty() && keyFor(m_folder) == keyFor(dir);
    if (!sameFolder || !updateInPlace(entries)) {
        beginResetModel();
        m_folder = dir;
        m_entries = std::move(entries);
        rebuildDirSummaries();
        endResetModel();
    } else {
        m_folder = dir;
    }
    emit folderReady(dir, true, sameFolder);
}

bool FolderModel::updateInPlace(QList<Entry>& entries) {
    QHash<QString, qsizetype> fresh;  // key -> index in `entries`
    fresh.reserve(entries.size());
    for (qsizetype i = 0; i < entries.size(); ++i)
        fresh.insert(entries.at(i).key, i);
    QSet<QString> old;
    old.reserve(m_entries.size());
    for (const Entry& e : std::as_const(m_entries))
        old.insert(e.key);
    // Names that differ only in case (possible in case-sensitive folders): reset instead.
    if (fresh.size() != entries.size() || old.size() != m_entries.size())
        return false;

    // 1. Rows that are gone, in blocks from the end so the row numbers stay valid.
    for (int row = static_cast<int>(m_entries.size()) - 1; row >= 0;) {
        if (fresh.contains(m_entries.at(row).key)) {
            --row;
            continue;
        }
        int first = row;
        while (first > 0 && !fresh.contains(m_entries.at(first - 1).key))
            --first;
        beginRemoveRows(QModelIndex(), first, row);
        m_entries.remove(first, row - first + 1);
        endRemoveRows();
        row = first - 1;
    }
    // 2. Rows that stay: new size, time or spelling.
    for (int row = 0; row < m_entries.size(); ++row) {
        Entry& e = m_entries[row];
        const Entry& now = entries.at(fresh.value(e.key));
        if (e.name != now.name || e.isDir != now.isDir || e.size != now.size || e.mtime != now.mtime) {
            e = now;
            emit dataChanged(index(row, 0), index(row, ColumnCount - 1));
        }
    }
    // 3. New entries at the end (the sort proxy puts them in place).
    QList<Entry> added;
    for (Entry& e : entries) {
        if (!old.contains(e.key))
            added.append(std::move(e));
    }
    if (!added.isEmpty()) {
        const int first = static_cast<int>(m_entries.size());
        beginInsertRows(QModelIndex(), first, first + static_cast<int>(added.size()) - 1);
        m_entries.append(std::move(added));
        endInsertRows();
    }
    rebuildDirSummaries();
    if (!m_entries.isEmpty())
        emit dataChanged(index(0, Tags), index(static_cast<int>(m_entries.size()) - 1, Tags));
    return true;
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

const FileRecord* FolderModel::taggedRecord(const Entry& entry) const {
    if (entry.isDir)
        return nullptr;
    const auto it = m_tagged.constFind(entry.key);
    return it != m_tagged.constEnd() ? &it.value() : nullptr;
}

bool FolderModel::isTagged(const Entry& entry) const {
    const FileRecord* r = taggedRecord(entry);
    return r && !r->tags.isEmpty();
}

FileRecord FolderModel::recordFor(const Entry& entry) const {
    if (const FileRecord* r = taggedRecord(entry))
        return *r;
    FileRecord r;
    r.absPath = entry.absPath;
    r.name = entry.name;
    r.size = entry.size;
    r.mtime = entry.mtime;
    return r;
}

QStringList FolderModel::tagsOf(const Entry& entry) const {
    const FileRecord* r = taggedRecord(entry);
    return r ? r->tags : QStringList();
}

bool FolderModel::lessThan(int rowA, int rowB, int column) const {
    const Entry& a = m_entries.at(rowA);
    const Entry& b = m_entries.at(rowB);
    if (a.isDir != b.isDir && (column == Name || column == Type))
        return a.isDir;  // folders first, as in Explorer
    int c = 0;
    switch (column) {
    case Tags:
        c = naturalCompare(lowerCase(tagsOf(a).join(QLatin1Char(','))),
                           lowerCase(tagsOf(b).join(QLatin1Char(','))));
        break;
    case Rating: {
        const FileRecord* ra = taggedRecord(a);
        const FileRecord* rb = taggedRecord(b);
        c = compareValues(a.isDir ? -1 : (ra ? ra->rating : 0), b.isDir ? -1 : (rb ? rb->rating : 0));
        break;
    }
    case Size:
        c = compareValues(a.isDir ? qint64(-1) : a.size, b.isDir ? qint64(-1) : b.size);
        break;
    case Modified:
        c = compareValues(a.mtime, b.mtime);
        break;
    case Type:
        if (!a.isDir)
            c = naturalCompare(suffixOf(a.sortName), suffixOf(b.sortName));
        break;
    default:
        break;
    }
    if (c == 0)
        c = naturalCompare(a.sortName, b.sortName);
    if (c == 0)
        c = a.name.compare(b.name);
    return c < 0;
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
            auto& slot = tagCounts[lowerCase(t)];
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
        const QStringView suffix = suffixOf(entry.sortName);
        const bool own = suffix.isEmpty() || suffix == QLatin1String("exe") ||
                         suffix == QLatin1String("lnk") || suffix == QLatin1String("ico");
        key = own ? entry.absPath : suffix.toString();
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
                const auto it = m_dirSummaries.constFind(e.key);
                return it != m_dirSummaries.constEnd() ? summaryText(it.value()) : QString();
            }
            return tagsOf(e).join(QStringLiteral(", "));
        case Rating: {
            const FileRecord* r = taggedRecord(e);
            return r ? QString(r->rating, QChar(0x2605)) : QString();
        }
        case Size:
            return e.isDir ? QString() : QLocale().formattedDataSize(e.size);
        case Modified:
            return QDateTime::fromSecsSinceEpoch(e.mtime).toString(QStringLiteral("yyyy-MM-dd HH:mm"));
        case Type: {
            if (e.isDir)
                return tr("Folder");
            const QStringView suffix = suffixOf(e.name);
            return suffix.isEmpty() ? tr("File") : tr("%1 file").arg(suffix.toString().toUpper());
        }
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
            const auto it = m_dirSummaries.constFind(e.key);
            if (it != m_dirSummaries.constEnd())
                return summaryTip(it.value());
        }
        if (const FileRecord* r = taggedRecord(e); r && !r->note.isEmpty())
            return QDir::toNativeSeparators(e.absPath) + QStringLiteral("\n\n") + r->note;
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
    const auto* model = static_cast<const FolderModel*>(sourceModel());
    if (!model || sourceRow < 0 || sourceRow >= model->rowCount())
        return true;
    const FolderModel::Entry& e = model->entryAt(sourceRow);
    if (e.isDir)
        return true;  // folders stay, so the user can still navigate
    const bool tagged = model->isTagged(e);
    return m_filter == TagFilter::Tagged ? tagged : !tagged;
}

bool FolderFilterProxy::lessThan(const QModelIndex& left, const QModelIndex& right) const {
    // The source is always a FolderModel (set once in MainWindow).
    const auto* model = static_cast<const FolderModel*>(sourceModel());
    return model->lessThan(left.row(), right.row(), left.column());
}

}  // namespace tagnav
