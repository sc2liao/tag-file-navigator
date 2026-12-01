#include "MainWindow.h"

#include "FileTableModel.h"
#include "FolderModel.h"
#include "LibraryDialog.h"
#include "PreviewPane.h"
#include "TagPickDialog.h"
#include "core/Library.h"
#include "core/LibraryManager.h"
#include "core/platform.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QEventLoop>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QProgressBar>
#include <QProgressDialog>
#include <QPushButton>
#include <QSet>
#include <QSettings>
#include <QSortFilterProxyModel>
#include <QStatusBar>
#include <QStyledItemDelegate>
#include <QTableView>
#include <QTabWidget>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <atomic>
#include <limits>

namespace tagnav {

namespace {

// A strong selection colour that stays visible when the table does not have
// focus (the native style turns an unfocused selection pale grey), plus a
// light hover highlight so the row under the mouse is easy to follow.
void applySelectionStyle(QTableView* view) {
    view->setStyleSheet(QStringLiteral(
        "QTableView { selection-background-color: #0a64d6; selection-color: #ffffff; }"
        "QTableView::item:selected { background: #0a64d6; color: #ffffff; }"
        "QTableView::item:selected:!active { background: #2f78dc; color: #ffffff; }"
        "QTableView::item:hover:!selected { background: rgba(10, 100, 214, 40); }"));
}

bool pathIsUnder(const QString& path, const QString& dir) {
    if (!path.startsWith(dir, Qt::CaseInsensitive))
        return false;
    return path.size() == dir.size() || dir.endsWith(QLatin1Char('/')) ||
           path.at(dir.size()) == QLatin1Char('/');
}

// In-place rename editor that pre-selects the name without the extension, like Explorer.
class RenameDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void setEditorData(QWidget* editor, const QModelIndex& index) const override {
        QStyledItemDelegate::setEditorData(editor, index);
        auto* edit = qobject_cast<QLineEdit*>(editor);
        if (!edit)
            return;
        const QString text = edit->text();
        const qsizetype dot = text.lastIndexOf(QLatin1Char('.'));
        const int len = static_cast<int>(dot > 0 ? dot : text.size());
        QTimer::singleShot(0, edit, [edit, len] { edit->setSelection(0, len); });
    }
};

}  // namespace

MainWindow::MainWindow(LibraryManager* manager, QWidget* parent)
    : QMainWindow(parent), m_manager(manager) {
    setWindowTitle(tr("Tag Navigator"));
    resize(1280, 760);
    setAcceptDrops(true);

    buildUi();
    buildMenus();

    connect(m_manager, &LibraryManager::resultsChanged, this, &MainWindow::onResults);
    connect(m_manager, &LibraryManager::tagsChanged, this, &MainWindow::onTags);
    connect(m_manager, &LibraryManager::allFilesChanged, this, &MainWindow::onAllFiles);
    connect(m_manager, &LibraryManager::message, this, &MainWindow::onMessage);
    connect(m_manager, &LibraryManager::librariesChanged, this, &MainWindow::updateStatus);
    updateStatus();
}

void MainWindow::buildUi() {
    // --- centre: name filter + result table ---------------------------------
    auto* central = new QWidget(this);
    auto* v = new QVBoxLayout(central);
    v->setContentsMargins(6, 6, 6, 6);

    m_nameEdit = new QLineEdit(central);
    m_nameEdit->setPlaceholderText(tr("Filter by file name…"));
    m_nameEdit->setClearButtonEnabled(true);
    v->addWidget(m_nameEdit);

    m_nameTimer = new QTimer(this);
    m_nameTimer->setSingleShot(true);
    m_nameTimer->setInterval(250);
    connect(m_nameEdit, &QLineEdit::textChanged, m_nameTimer, qOverload<>(&QTimer::start));
    connect(m_nameTimer, &QTimer::timeout, this, &MainWindow::triggerQuery);

    m_model = new FileTableModel(this);
    m_proxy = new QSortFilterProxyModel(this);
    m_proxy->setSourceModel(m_model);
    m_proxy->setSortRole(Qt::UserRole);

    m_view = new QTableView(central);
    m_view->setModel(m_proxy);
    m_view->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_view->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_view->setSortingEnabled(true);
    m_view->setAlternatingRowColors(true);
    m_view->setShowGrid(false);
    m_view->setContextMenuPolicy(Qt::CustomContextMenu);
    m_view->verticalHeader()->hide();
    m_view->horizontalHeader()->setStretchLastSection(true);
    m_view->sortByColumn(FileTableModel::Name, Qt::AscendingOrder);
    m_view->setColumnWidth(FileTableModel::Name, 280);
    m_view->setColumnWidth(FileTableModel::Tags, 220);
    m_view->setColumnWidth(FileTableModel::Folder, 260);
    m_view->setColumnWidth(FileTableModel::Size, 80);
    m_view->setColumnWidth(FileTableModel::Modified, 130);
    applySelectionStyle(m_view);
    v->addWidget(m_view, 1);

    m_tabs = new QTabWidget(this);
    m_tabs->addTab(buildBrowseTab(), tr("Browse folder"));
    m_tabs->addTab(central, tr("Tagged files"));
    setCentralWidget(m_tabs);

    connect(m_view, &QTableView::customContextMenuRequested, this, &MainWindow::showContextMenu);
    connect(m_view, &QTableView::doubleClicked, this, [this](const QModelIndex&) { openCurrent(); });
    connect(m_view->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            &MainWindow::onSelectionChanged);

    // --- left dock: tag filter ----------------------------------------------
    auto* tagBox = new QWidget(this);
    auto* tv = new QVBoxLayout(tagBox);
    tv->setContentsMargins(4, 4, 4, 4);

    m_mode = new QComboBox(tagBox);
    m_mode->addItem(tr("Match ALL checked tags (AND)"), static_cast<int>(MatchMode::All));
    m_mode->addItem(tr("Match ANY checked tag (OR)"), static_cast<int>(MatchMode::Any));
    tv->addWidget(m_mode);

    m_tagSearch = new QLineEdit(tagBox);
    m_tagSearch->setPlaceholderText(tr("Search tags…"));
    m_tagSearch->setClearButtonEnabled(true);
    tv->addWidget(m_tagSearch);

    m_tagList = new QListWidget(tagBox);
    tv->addWidget(m_tagList, 1);

    auto* clear = new QPushButton(tr("Clear selection"), tagBox);
    tv->addWidget(clear);

    auto* tagDock = new QDockWidget(tr("Tags"), this);
    m_tagDock = tagDock;
    tagDock->setObjectName(QStringLiteral("tagDock"));
    tagDock->setWidget(tagBox);
    addDockWidget(Qt::LeftDockWidgetArea, tagDock);

    connect(m_mode, qOverload<int>(&QComboBox::currentIndexChanged), this, &MainWindow::triggerQuery);
    connect(m_tagSearch, &QLineEdit::textChanged, this, &MainWindow::applyTagSearch);
    connect(m_tagList, &QListWidget::itemChanged, this, &MainWindow::triggerQuery);
    connect(clear, &QPushButton::clicked, this, &MainWindow::clearTagSelection);

    // --- right dock: preview ------------------------------------------------
    m_preview = new PreviewPane(this);
    auto* previewDock = new QDockWidget(tr("Preview"), this);
    m_previewDock = previewDock;
    previewDock->setObjectName(QStringLiteral("previewDock"));
    previewDock->setWidget(m_preview);
    addDockWidget(Qt::RightDockWidgetArea, previewDock);
    resizeDocks({tagDock, previewDock}, {240, 300}, Qt::Horizontal);

    // --- status bar ---------------------------------------------------------
    m_libStatus = new QLabel(this);
    statusBar()->addPermanentWidget(m_libStatus);

    m_busyWidget = new QWidget(this);
    auto* busyLayout = new QHBoxLayout(m_busyWidget);
    busyLayout->setContentsMargins(0, 0, 6, 0);
    auto* busyBar = new QProgressBar(m_busyWidget);
    busyBar->setRange(0, 0);  // moving "busy" animation
    busyBar->setTextVisible(false);
    busyBar->setFixedSize(90, 12);
    busyLayout->addWidget(new QLabel(tr("Saving tags…"), m_busyWidget));
    busyLayout->addWidget(busyBar);
    m_busyWidget->setToolTip(tr("The program is still writing tags to the library. You can keep working."));
    m_busyWidget->hide();
    statusBar()->addPermanentWidget(m_busyWidget);
    m_busyTimer = new QTimer(this);
    m_busyTimer->setSingleShot(true);
    m_busyTimer->setInterval(500);
    connect(m_busyTimer, &QTimer::timeout, this, [this] {
        if (m_manager->isBusy())
            m_busyWidget->show();
    });
    connect(m_manager, &LibraryManager::busyChanged, this, &MainWindow::onBusyChanged);

    connect(m_tabs, &QTabWidget::currentChanged, this, &MainWindow::onSelectionChanged);
    const QSettings s(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("TagNavigator"),
                      QStringLiteral("TagNavigator"));
    QString start = s.value(QStringLiteral("browse/lastDir")).toString();
    if (start.isEmpty() || !QFileInfo(start).isDir())
        start = QDir::homePath();
    navigateTo(start);
}

void MainWindow::buildMenus() {
    QMenu* file = menuBar()->addMenu(tr("&File"));
    QAction* aAddFiles = file->addAction(tr("Add &files…"), this, &MainWindow::addFiles);
    aAddFiles->setShortcut(QKeySequence::Open);
    file->addAction(tr("Add f&older…"), this, &MainWindow::addFolder);
    file->addSeparator();
    file->addAction(tr("&Quit"), this, &QWidget::close)->setShortcut(QKeySequence::Quit);

    QMenu* edit = menuBar()->addMenu(tr("&Edit"));
    m_actUndo = edit->addAction(tr("&Undo"), this, &MainWindow::undo);
    m_actUndo->setShortcut(QKeySequence::Undo);
    updateUndoAction();

    // Closed side panels come back from here.
    QMenu* view = menuBar()->addMenu(tr("&View"));
    QAction* showTags = m_tagDock->toggleViewAction();
    showTags->setText(tr("&Tags panel (left)"));
    view->addAction(showTags);
    QAction* showPreview = m_previewDock->toggleViewAction();
    showPreview->setText(tr("&Preview panel (right)"));
    view->addAction(showPreview);
    view->addSeparator();
    view->addAction(tr("&Show all panels"), this, [this] {
        m_tagDock->show();
        m_previewDock->show();
    });

    QMenu* tags = menuBar()->addMenu(tr("&Tags"));
    tags->addAction(tr("&Add tags to selected…"), this, &MainWindow::tagSelected)
        ->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_T));
    tags->addAction(tr("&Remove tags from selected…"), this, &MainWindow::untagSelected);
    tags->addSeparator();
    tags->addAction(tr("Remove a&ll tags from selected"), this, &MainWindow::removeSelectedFromLibrary);

    QMenu* tools = menuBar()->addMenu(tr("T&ools"));
    tools->addAction(tr("&Libraries…"), this, &MainWindow::showLibraries);
    tools->addSeparator();
    tools->addAction(tr("&Check files now"), this, &MainWindow::checkFiles)
        ->setShortcut(QKeySequence(Qt::Key_F5));
    tools->addAction(tr("Re-link &missing files…"), this, &MainWindow::relinkMissing);

    QMenu* help = menuBar()->addMenu(tr("&Help"));
    help->addAction(tr("&About"), this, &MainWindow::about);
}

// ---------------------------------------------------------------------------
// data from the manager
// ---------------------------------------------------------------------------

void MainWindow::onResults(const QList<FileRecord>& rows) {
    // Keep the current selection by (library, id) across the refresh.
    QSet<QString> selected;
    for (const FileRecord& r : selectedTaggedRecords())
        selected.insert(r.libraryId + QLatin1Char('#') + QString::number(r.id));

    m_model->setRows(rows);

    if (!selected.isEmpty()) {
        QItemSelection sel;
        for (int i = 0; i < m_model->rowCount(); ++i) {
            const FileRecord& r = m_model->at(i);
            if (selected.contains(r.libraryId + QLatin1Char('#') + QString::number(r.id))) {
                const QModelIndex p = m_proxy->mapFromSource(m_model->index(i, 0));
                sel.select(p, p);
            }
        }
        m_view->selectionModel()->select(sel, QItemSelectionModel::Select | QItemSelectionModel::Rows);
    }
    onSelectionChanged();
    updateStatus();
}

void MainWindow::onTags(const QList<TagInfo>& tags) {
    const QStringList checked = checkedTags();
    QStringList stillChecked;
    {
        const QSignalBlocker blocker(m_tagList);
        m_tagList->clear();
        for (const TagInfo& t : tags) {
            auto* item = new QListWidgetItem(QStringLiteral("%1  (%2)").arg(t.name).arg(t.count), m_tagList);
            item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            const bool on = checked.contains(t.name, Qt::CaseInsensitive);
            item->setCheckState(on ? Qt::Checked : Qt::Unchecked);
            item->setData(Qt::UserRole, t.name);
            if (on)
                stillChecked << t.name;
        }
    }
    m_tagCount = static_cast<int>(tags.size());
    applyTagSearch();
    // A checked tag can vanish (last file untagged, library offline): re-run the query.
    if (stillChecked.size() != checked.size())
        triggerQuery();
    updateStatus();
}

void MainWindow::onMessage(const QString& text) {
    statusBar()->showMessage(text, 6000);
}

void MainWindow::updateStatus() {
    int online = 0, offline = 0;
    QStringList offlineNames;
    for (Library* lib : m_manager->libraries()) {
        switch (lib->state()) {
        case Library::State::Online:
            ++online;
            break;
        case Library::State::Offline:
            ++offline;
            offlineNames << lib->name();
            break;
        case Library::State::Disabled:
            break;
        }
    }
    QString text = tr("%1 file(s) · %2 tag(s) · libraries: %3 online").arg(m_model->rowCount()).arg(m_tagCount).arg(online);
    if (offline > 0)
        text += tr(", %1 offline (%2)").arg(offline).arg(offlineNames.join(QStringLiteral(", ")));
    m_libStatus->setText(text);
}

// ---------------------------------------------------------------------------
// filtering
// ---------------------------------------------------------------------------

QStringList MainWindow::checkedTags() const {
    QStringList out;
    for (int i = 0; i < m_tagList->count(); ++i) {
        const QListWidgetItem* it = m_tagList->item(i);
        if (it->checkState() == Qt::Checked)
            out << it->data(Qt::UserRole).toString();
    }
    return out;
}

void MainWindow::triggerQuery() {
    QueryParams p;
    p.tags = checkedTags();
    p.mode = static_cast<MatchMode>(m_mode->currentData().toInt());
    p.nameFilter = m_nameEdit->text();
    m_manager->setQuery(p);
}

void MainWindow::applyTagSearch() {
    const QString needle = m_tagSearch->text().trimmed();
    for (int i = 0; i < m_tagList->count(); ++i) {
        QListWidgetItem* it = m_tagList->item(i);
        const bool match = needle.isEmpty() ||
                           it->data(Qt::UserRole).toString().contains(needle, Qt::CaseInsensitive);
        // Checked tags stay visible so the active filter is never hidden.
        it->setHidden(!match && it->checkState() != Qt::Checked);
    }
}

void MainWindow::clearTagSelection() {
    {
        const QSignalBlocker blocker(m_tagList);
        for (int i = 0; i < m_tagList->count(); ++i)
            m_tagList->item(i)->setCheckState(Qt::Unchecked);
    }
    triggerQuery();
}

// ---------------------------------------------------------------------------
// selection helpers
// ---------------------------------------------------------------------------

QList<FileRecord> MainWindow::selectedRecords() const {
    QList<FileRecord> out;
    if (m_tabs && m_tabs->currentIndex() == 0) {  // "Browse folder" tab: files only, no folders
        const QModelIndexList sel = m_folderView->selectionModel()->selectedRows();
        for (const QModelIndex& idx : sel) {
            const FolderModel::Entry& e = m_folderModel->entryAt(m_folderProxy->mapToSource(idx).row());
            if (!e.isDir)
                out << m_folderModel->recordFor(e);
        }
        return out;
    }
    return selectedTaggedRecords();
}

QList<FileRecord> MainWindow::selectedTaggedRecords() const {
    QList<FileRecord> out;
    const QModelIndexList rows = m_view->selectionModel()->selectedRows();
    for (const QModelIndex& idx : rows)
        out << m_model->at(m_proxy->mapToSource(idx).row());
    return out;
}

void MainWindow::onSelectionChanged() {
    const QList<FileRecord> sel = selectedRecords();
    if (sel.size() == 1)
        m_preview->showRecord(sel.first());
    else
        m_preview->clear();
}

// ---------------------------------------------------------------------------
// adding tags
// ---------------------------------------------------------------------------

void MainWindow::tagPaths(const QStringList& paths) {
    if (paths.isEmpty())
        return;

    // Files on a non-system drive with no library yet: offer to keep the tags on
    // that drive, so they travel with it to other computers.
    QStringList accepted;
    QSet<QString> asked, skipped;
    for (const QString& p : paths) {
        Library* lib = m_manager->libraryForPath(p);
        const QString drive = platform::driveRootOf(p);
        if (lib && lib->isLocal() && !drive.isEmpty() && !platform::isSystemDrive(p)) {
            if (skipped.contains(drive))
                continue;
            if (!asked.contains(drive)) {
                asked.insert(drive);
                QMessageBox box(this);
                box.setIcon(QMessageBox::Question);
                box.setWindowTitle(tr("Tags on drive %1").arg(drive.left(2)));
                box.setText(tr("Drive %1 has no tag library yet.").arg(drive.left(2)));
                box.setInformativeText(
                    tr("Store its tags on the drive itself (%1.tagnav\\tags.db) so they follow the "
                       "drive to other computers?").arg(QDir::toNativeSeparators(drive)));
                QPushButton* create = box.addButton(tr("Store on the drive"), QMessageBox::AcceptRole);
                QPushButton* local = box.addButton(tr("Use local library"), QMessageBox::ActionRole);
                box.addButton(QMessageBox::Cancel);
                box.exec();
                if (box.clickedButton() == create) {
                    QString err;
                    if (!m_manager->createDriveLibrary(drive, &err)) {
                        QMessageBox::warning(this, tr("Cannot create library"), err);
                        skipped.insert(drive);
                        continue;
                    }
                } else if (box.clickedButton() != local) {
                    skipped.insert(drive);
                    continue;
                }
            }
        }
        accepted << p;
    }
    if (accepted.isEmpty())
        return;

    TagPickDialog dlg(tr("Add tags"),
                      tr("Tag %1 file(s). Check existing tags and/or type new ones:").arg(accepted.size()),
                      m_manager->knownTags(), true, this);
    if (dlg.exec() != QDialog::Accepted)
        return;
    const QStringList tags = dlg.selectedTags();
    if (tags.isEmpty())
        return;

    // For undo: per file, only the tags it did not have yet.
    UndoStep step;
    step.kind = UndoStep::TagsAdded;
    step.text = tr("Add tags to %n file(s)", nullptr, static_cast<int>(accepted.size()));
    const auto& tagged = m_folderModel->tagged();
    for (const QString& p : std::as_const(accepted)) {
        const QStringList had = tagged.value(FolderModel::keyFor(p)).tags;
        QStringList added;
        for (const QString& t : LibraryDb::normalizeTags(tags))
            if (!had.contains(t, Qt::CaseInsensitive))
                added << t;
        if (!added.isEmpty())
            step.pathTags.append({QDir::cleanPath(p), added});
    }

    QString err;
    if (!m_manager->tagFiles(accepted, tags, &err))
        QMessageBox::warning(this, tr("Tags not saved"), err);
    else if (!step.pathTags.isEmpty())
        pushUndo(step);
}

void MainWindow::addFiles() {
    const QStringList files = QFileDialog::getOpenFileNames(this, tr("Choose files to tag"));
    tagPaths(files);
}

void MainWindow::addFolder() {
    const QString dir = QFileDialog::getExistingDirectory(this, tr("Choose a folder to tag"));
    if (dir.isEmpty())
        return;
    QStringList files;
    if (expandFolders(&files, {QDir::cleanPath(dir)}))
        tagPaths(files);
}

void MainWindow::tagSelected() {
    QStringList files, dirs;
    splitSelection(&files, &dirs);
    if (files.isEmpty() && dirs.isEmpty()) {
        statusBar()->showMessage(tr("Select one or more files or folders first."), 4000);
        return;
    }
    // A folder is never tagged itself: every file inside it (and in its
    // subfolders) gets the tags.
    if (!expandFolders(&files, dirs))
        return;
    tagPaths(files);
}

void MainWindow::untagSelected() {
    int folders = 0;
    QList<FileRecord> sel = selectedRecordsDeep(&folders);
    if (sel.isEmpty() && folders == 0) {
        statusBar()->showMessage(tr("Select one or more files or folders first."), 4000);
        return;
    }
    QStringList present;
    for (const FileRecord& r : sel)
        for (const QString& t : r.tags)
            if (!present.contains(t, Qt::CaseInsensitive))
                present << t;
    present.sort(Qt::CaseInsensitive);
    if (present.isEmpty()) {
        QMessageBox::information(this, tr("Remove tags"),
                                 folders ? tr("No file in the selected folder(s) or their subfolders "
                                              "has tags, so there is nothing to remove.")
                                         : tr("The selected file(s) have no tags, so there is "
                                              "nothing to remove."));
        return;
    }
    sel.removeIf([](const FileRecord& r) { return r.id == 0; });

    TagPickDialog dlg(tr("Remove tags"), tr("Remove the checked tags from %1 file(s):").arg(sel.size()),
                      present, false, this);
    if (dlg.exec() != QDialog::Accepted)
        return;
    const QStringList tags = dlg.selectedTags();
    if (tags.isEmpty())
        return;
    UndoStep step;
    step.kind = UndoStep::TagsRemoved;
    step.text = tr("Remove tags from %n file(s)", nullptr, static_cast<int>(sel.size()));
    for (const FileRecord& r : sel) {
        QStringList removed;
        for (const QString& t : r.tags)
            if (tags.contains(t, Qt::CaseInsensitive))
                removed << t;
        if (!removed.isEmpty())
            step.pathTags.append({QDir::cleanPath(r.absPath), removed});
    }
    m_manager->untag(sel, tags);
    if (!step.pathTags.isEmpty())
        pushUndo(step);
}

void MainWindow::removeSelectedFromLibrary() {
    int folders = 0;
    QList<FileRecord> sel = selectedRecordsDeep(&folders);
    if (sel.isEmpty() && folders == 0) {
        statusBar()->showMessage(tr("Select one or more files or folders first."), 4000);
        return;
    }
    sel.removeIf([](const FileRecord& r) { return r.id == 0; });  // not in any library
    if (sel.isEmpty()) {
        QMessageBox::information(this, tr("Remove all tags"),
                                 folders ? tr("No file in the selected folder(s) or their subfolders "
                                              "has tags, so there is nothing to remove.")
                                         : tr("The selected file(s) have no tags, so there is "
                                              "nothing to remove."));
        return;
    }
    // A file without tags is not kept in a library, so "remove all tags" and
    // "remove from library" are the same thing. The files on disk are not touched.
    if (QMessageBox::question(this, tr("Remove all tags"),
                              tr("Remove all tags from %n file(s)?\nThe files themselves are not "
                                 "changed. Ctrl+Z brings the tags back.",
                                 nullptr, static_cast<int>(sel.size()))) != QMessageBox::Yes)
        return;
    UndoStep step;
    step.kind = UndoStep::TagsRemoved;
    step.text = tr("Remove all tags from %n file(s)", nullptr, static_cast<int>(sel.size()));
    for (const FileRecord& r : std::as_const(sel))
        step.pathTags.append({QDir::cleanPath(r.absPath), r.tags});
    m_manager->removeFiles(sel);
    pushUndo(step);
}

bool MainWindow::anyTagged(const QList<FileRecord>& rows) const {
    for (const FileRecord& r : rows)
        if (r.id != 0 && !r.tags.isEmpty())
            return true;
    return false;
}

// ---------------------------------------------------------------------------
// folders: tag every file below a folder (folders themselves get no tags)
// ---------------------------------------------------------------------------

void MainWindow::splitSelection(QStringList* files, QStringList* dirs) const {
    if (m_tabs && m_tabs->currentIndex() == 0) {
        const QModelIndexList sel = m_folderView->selectionModel()->selectedRows();
        for (const QModelIndex& idx : sel) {
            const FolderModel::Entry& e = m_folderModel->entryAt(m_folderProxy->mapToSource(idx).row());
            (e.isDir ? dirs : files)->append(QDir::cleanPath(e.absPath));
        }
        return;
    }
    for (const FileRecord& r : selectedTaggedRecords())
        files->append(r.absPath);
}

QList<FileRecord> MainWindow::selectedRecordsDeep(int* folderCount) const {
    QStringList files, dirs;
    splitSelection(&files, &dirs);
    if (folderCount)
        *folderCount = static_cast<int>(dirs.size());
    QList<FileRecord> out = selectedRecords();
    if (dirs.isEmpty())
        return out;
    QSet<QString> seen;
    for (const FileRecord& r : std::as_const(out))
        seen.insert(FolderModel::keyFor(r.absPath));
    const auto& tagged = m_folderModel->tagged();
    for (auto it = tagged.constBegin(); it != tagged.constEnd(); ++it) {
        if (seen.contains(it.key()))
            continue;
        const QString p = QDir::cleanPath(it.value().absPath);
        for (const QString& dir : std::as_const(dirs)) {
            if (pathIsUnder(p, dir)) {
                out << it.value();
                seen.insert(it.key());
                break;
            }
        }
    }
    return out;
}

QStringList MainWindow::collectFiles(const QStringList& dirs, bool* cancelled) {
    *cancelled = false;
    std::atomic<bool> stop{false};
    std::atomic<bool> done{false};
    std::atomic<int> found{0};
    QStringList files;

    // Walk the folders on a helper thread so the window keeps painting.
    // Hidden/system files, links and our own ".tagnav" folders are skipped.
    QThread* worker = QThread::create([&] {
        for (const QString& dir : dirs) {
            QDirIterator it(dir, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
            while (!stop && it.hasNext()) {
                const QString f = it.next();
                if (f.contains(QLatin1String("/.tagnav/"), Qt::CaseInsensitive))
                    continue;
                files << f;
                ++found;
            }
        }
        done = true;
    });

    QProgressDialog dlg(tr("Looking for files…"), tr("Cancel"), 0, 0, this);
    dlg.setWindowTitle(tr("Tag folder"));
    dlg.setWindowModality(Qt::WindowModal);
    dlg.setMinimumDuration(std::numeric_limits<int>::max());  // shown by hand below
    dlg.setAutoClose(false);
    dlg.setAutoReset(false);
    dlg.hide();

    QEventLoop loop;
    QTimer poll;
    poll.setInterval(100);
    connect(&poll, &QTimer::timeout, &loop, [&] {
        if (dlg.wasCanceled())
            stop = true;
        dlg.setLabelText(tr("Looking for files in the folder and its subfolders…\n%L1 file(s) found")
                             .arg(found.load()));
        if (done)
            loop.quit();
    });
    QApplication::setOverrideCursor(Qt::BusyCursor);
    worker->start();
    poll.start();

    // Small folders finish at once, without a window flashing up.
    QTimer::singleShot(400, &loop, &QEventLoop::quit);
    loop.exec(QEventLoop::ExcludeUserInputEvents);
    if (!done) {
        dlg.show();
        loop.exec();
    }
    poll.stop();
    worker->wait();
    delete worker;
    QApplication::restoreOverrideCursor();

    *cancelled = stop.load();
    return files;
}

// Expands the folders of a selection into the files below them, with checks.
// Returns false if the user cancelled or there is nothing to tag.
bool MainWindow::expandFolders(QStringList* files, const QStringList& dirs) {
    if (dirs.isEmpty())
        return !files->isEmpty();
    bool cancelled = false;
    const QStringList inside = collectFiles(dirs, &cancelled);
    if (cancelled) {
        statusBar()->showMessage(tr("Cancelled, no tags were added."), 5000);
        return false;
    }
    if (inside.isEmpty() && files->isEmpty()) {
        QMessageBox::information(
            this, tr("Add tags"),
            tr("The selected folder(s) contain no files (they are empty or contain only empty "
               "folders), so there is nothing to tag.\n\nFolders themselves do not get tags."));
        return false;
    }
    if (inside.size() > 2000 &&
        QMessageBox::question(this, tr("Add tags"),
                              tr("This will tag %L1 files in the selected folder(s) and their "
                                 "subfolders. Continue?")
                                  .arg(inside.size())) != QMessageBox::Yes)
        return false;
    QSet<QString> seen;
    for (const QString& f : std::as_const(*files))
        seen.insert(FolderModel::keyFor(f));
    for (const QString& f : inside)
        if (!seen.contains(FolderModel::keyFor(f)))
            files->append(f);
    return true;
}

void MainWindow::onBusyChanged(bool busy) {
    if (!busy) {
        m_busyTimer->stop();
        m_busyWidget->hide();
        return;
    }
    // Short jobs (the regular checks every few seconds) do not flash the indicator.
    if (!m_busyWidget->isVisible() && !m_busyTimer->isActive())
        m_busyTimer->start();
}

// ---------------------------------------------------------------------------
// opening files
// ---------------------------------------------------------------------------

void MainWindow::openRecord(const FileRecord& rec) {
    if (rec.missing || !QFileInfo::exists(rec.absPath)) {
        statusBar()->showMessage(tr("File not found: %1").arg(QDir::toNativeSeparators(rec.absPath)), 6000);
        return;
    }
    // Native program for the file type.
    QDesktopServices::openUrl(QUrl::fromLocalFile(rec.absPath));
}

void MainWindow::openCurrent() {
    const QList<FileRecord> sel = selectedRecords();
    if (!sel.isEmpty())
        openRecord(sel.first());
}

void MainWindow::showCurrentInExplorer() {
    const QList<FileRecord> sel = selectedRecords();
    if (!sel.isEmpty())
        platform::showInFileManager(sel.first().absPath);
}

void MainWindow::copyCurrentPath() {
    const QList<FileRecord> sel = selectedRecords();
    if (!sel.isEmpty())
        QApplication::clipboard()->setText(QDir::toNativeSeparators(sel.first().absPath));
}

void MainWindow::showContextMenu(const QPoint& pos) {
    if (!m_view->indexAt(pos).isValid())
        return;
    QMenu menu(this);
    menu.addAction(tr("Open"), this, &MainWindow::openCurrent);
    menu.addAction(tr("Show in Explorer"), this, &MainWindow::showCurrentInExplorer);
    menu.addAction(tr("Copy path"), this, &MainWindow::copyCurrentPath);
    menu.addSeparator();
    menu.addAction(tr("Add tags…"), this, &MainWindow::tagSelected);
    menu.addAction(tr("Remove tags…"), this, &MainWindow::untagSelected);
    menu.addAction(tr("Remove all tags"), this, &MainWindow::removeSelectedFromLibrary);
    menu.exec(m_view->viewport()->mapToGlobal(pos));
}

// ---------------------------------------------------------------------------
// drag & drop from Explorer
// ---------------------------------------------------------------------------

void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (event->mimeData()->hasUrls())
        event->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent* event) {
    QStringList files, dirs;
    for (const QUrl& url : event->mimeData()->urls()) {
        if (!url.isLocalFile())
            continue;
        const QString path = QDir::cleanPath(url.toLocalFile());
        (QFileInfo(path).isDir() ? dirs : files) << path;
    }
    event->acceptProposedAction();
    // Let the drop finish before showing modal dialogs.
    QTimer::singleShot(0, this, [this, files, dirs]() mutable {
        if (expandFolders(&files, dirs))
            tagPaths(files);
    });
}

// ---------------------------------------------------------------------------
// "Browse folder" tab: like a file manager, with a Tags column
// ---------------------------------------------------------------------------

QWidget* MainWindow::buildBrowseTab() {
    auto* page = new QWidget(this);
    auto* v = new QVBoxLayout(page);
    v->setContentsMargins(6, 6, 6, 6);

    auto* bar = new QHBoxLayout;
    auto* up = new QPushButton(tr("Up"), page);
    auto* drives = new QPushButton(tr("Drives"), page);
    auto* browse = new QPushButton(tr("Browse…"), page);
    auto* refresh = new QPushButton(tr("Refresh"), page);
    m_pathEdit = new QLineEdit(page);
    m_pathEdit->setPlaceholderText(tr("Type a folder path and press Enter"));
    bar->addWidget(up);
    bar->addWidget(drives);
    bar->addWidget(m_pathEdit, 1);
    bar->addWidget(browse);
    bar->addWidget(refresh);
    v->addLayout(bar);

    auto* driveMenu = new QMenu(drives);
    drives->setMenu(driveMenu);
    connect(driveMenu, &QMenu::aboutToShow, this, [this, driveMenu] {
        driveMenu->clear();  // rebuilt each time so USB drives show up
        for (const QFileInfo& d : QDir::drives()) {
            const QString root = d.absoluteFilePath();
            QAction* a = driveMenu->addAction(QDir::toNativeSeparators(root));
            connect(a, &QAction::triggered, this, [this, root] { navigateTo(root); });
        }
    });

    m_folderModel = new FolderModel(this);
    m_folderProxy = new QSortFilterProxyModel(this);
    m_folderProxy->setSourceModel(m_folderModel);
    m_folderProxy->setSortRole(Qt::UserRole);

    m_folderView = new QTableView(page);
    m_folderView->setModel(m_folderProxy);
    m_folderView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_folderView->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_folderView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_folderView->setSortingEnabled(true);
    m_folderView->setAlternatingRowColors(true);
    m_folderView->setShowGrid(false);
    m_folderView->setContextMenuPolicy(Qt::CustomContextMenu);
    m_folderView->verticalHeader()->hide();
    m_folderView->horizontalHeader()->setStretchLastSection(true);
    m_folderView->sortByColumn(FolderModel::Name, Qt::AscendingOrder);
    m_folderView->setColumnWidth(FolderModel::Name, 320);
    m_folderView->setColumnWidth(FolderModel::Tags, 220);
    m_folderView->setColumnWidth(FolderModel::Size, 90);
    m_folderView->setColumnWidth(FolderModel::Modified, 130);
    applySelectionStyle(m_folderView);
    m_folderView->setItemDelegateForColumn(FolderModel::Name, new RenameDelegate(m_folderView));
    // Drag rows onto a folder row to move them (hold Ctrl to copy).
    m_folderView->setDragEnabled(true);
    m_folderView->setAcceptDrops(true);
    m_folderView->setDropIndicatorShown(true);
    m_folderView->setDragDropOverwriteMode(false);
    m_folderView->setDragDropMode(QAbstractItemView::DragDrop);
    m_folderView->setDefaultDropAction(Qt::MoveAction);
    v->addWidget(m_folderView, 1);

    v->addWidget(new QLabel(
        tr("Select files, then right-click → Add tags… (Ctrl+T). Right-click for open with, cut/copy/paste, "
           "rename (F2), delete (Del) and move. Drag onto a folder to move it there."),
        page));

    createBrowseActions();
    connect(m_folderModel, &FolderModel::renameRequested, this,
            [this](const QString& path, const QString& name) {
                // Deferred: the editor is still committing when this arrives.
                QTimer::singleShot(0, this, [this, path, name] {
                    runFileOp(platform::FileOp::Rename, {path}, name);
                });
            });
    connect(m_folderModel, &FolderModel::dropRequested, this,
            [this](const QStringList& paths, const QString& dest, bool copy) {
                // Deferred: let the drag & drop loop finish before the shell shows dialogs.
                QTimer::singleShot(0, this, [this, paths, dest, copy] {
                    runFileOp(copy ? platform::FileOp::Copy : platform::FileOp::Move, paths, dest);
                });
            });

    connect(up, &QPushButton::clicked, this, &MainWindow::goUp);
    connect(browse, &QPushButton::clicked, this, &MainWindow::chooseFolder);
    connect(refresh, &QPushButton::clicked, this, [this] {
        m_folderModel->refresh();
        onSelectionChanged();
    });
    connect(m_pathEdit, &QLineEdit::returnPressed, this, [this] { navigateTo(m_pathEdit->text()); });
    connect(m_folderView, &QTableView::doubleClicked, this, &MainWindow::browseOpenItem);
    connect(m_folderView, &QTableView::customContextMenuRequested, this,
            &MainWindow::showBrowseContextMenu);
    connect(m_folderView->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            &MainWindow::onSelectionChanged);
    return page;
}

void MainWindow::navigateTo(const QString& path) {
    QString p = QDir::cleanPath(QDir::fromNativeSeparators(path.trimmed()));
    if (p.size() == 2 && p.at(1) == QLatin1Char(':'))
        p += QLatin1Char('/');  // "E:" alone means "current folder on E:"
    if (p.isEmpty() || !m_folderModel->setFolder(p)) {
        statusBar()->showMessage(tr("Folder not found: %1").arg(path), 5000);
        m_pathEdit->setText(QDir::toNativeSeparators(m_folderModel->folder()));
        return;
    }
    m_pathEdit->setText(QDir::toNativeSeparators(m_folderModel->folder()));
    QSettings s(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("TagNavigator"),
                QStringLiteral("TagNavigator"));
    s.setValue(QStringLiteral("browse/lastDir"), m_folderModel->folder());
    onSelectionChanged();
}

void MainWindow::goUp() {
    QDir d(m_folderModel->folder());
    if (d.cdUp())
        navigateTo(d.absolutePath());
}

void MainWindow::chooseFolder() {
    const QString dir = QFileDialog::getExistingDirectory(this, tr("Choose a folder"),
                                                          m_folderModel->folder());
    if (!dir.isEmpty())
        navigateTo(dir);
}

void MainWindow::browseOpenItem(const QModelIndex& index) {
    const QModelIndex src = m_folderProxy->mapToSource(index);
    if (!src.isValid())
        return;
    const QString path = m_folderModel->entryAt(src.row()).absPath;
    const bool isDir = m_folderModel->entryAt(src.row()).isDir;
    if (isDir)
        navigateTo(path);
    else
        QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

void MainWindow::createBrowseActions() {
    // WidgetShortcut: the keys only act while the folder list has focus (not while
    // typing in the path box or in the rename editor).
    auto make = [this](const QString& text, const QKeySequence& key, auto slot) {
        auto* a = new QAction(text, m_folderView);
        if (!key.isEmpty())
            a->setShortcut(key);
        a->setShortcutContext(Qt::WidgetShortcut);
        m_folderView->addAction(a);
        connect(a, &QAction::triggered, this, slot);
        return a;
    };
    m_actOpen = make(tr("Open"), QKeySequence(Qt::Key_Return),
                     [this] { browseOpenItem(m_folderView->currentIndex()); });
    m_actOpenWith = make(tr("Open with…"), QKeySequence(), [this] { browseOpenWith(); });
    m_actCut = make(tr("Cut"), QKeySequence::Cut, [this] { browseCut(); });
    m_actCopy = make(tr("Copy"), QKeySequence::Copy, [this] { browseCopy(); });
    m_actPaste = make(tr("Paste"), QKeySequence::Paste, [this] { browsePaste(); });
    m_actRename = make(tr("Rename"), QKeySequence(Qt::Key_F2), [this] { browseRename(); });
    m_actDelete = make(tr("Delete (to Recycle Bin)"), QKeySequence(Qt::Key_Delete), [this] { browseDelete(false); });
    m_actDeleteForever = make(tr("Delete permanently (cannot be undone)"), QKeySequence(Qt::SHIFT | Qt::Key_Delete),
                              [this] { browseDelete(true); });
    m_actMoveTo = make(tr("Move to…"), QKeySequence(), [this] { browseMoveTo(); });
    make(tr("Up"), QKeySequence(Qt::Key_Backspace), [this] { goUp(); });
}

void MainWindow::showBrowseContextMenu(const QPoint& pos) {
    QMenu menu(this);
    m_actPaste->setEnabled(!m_clipPaths.isEmpty());
    if (!m_folderView->indexAt(pos).isValid()) {
        // Empty area: act on the folder itself.
        menu.addAction(m_actPaste);
        menu.exec(m_folderView->viewport()->mapToGlobal(pos));
        return;
    }
    const QModelIndex src = m_folderProxy->mapToSource(m_folderView->currentIndex());
    const bool oneFile = selectedBrowsePaths().size() == 1 && src.isValid() &&
                         !m_folderModel->entryAt(src.row()).isDir;
    m_actOpenWith->setEnabled(oneFile);
    m_actRename->setEnabled(src.isValid());

    menu.addAction(m_actOpen);
    menu.addAction(m_actOpenWith);
    menu.addAction(tr("Show in Explorer"), this, &MainWindow::showCurrentInExplorer);
    menu.addAction(tr("Copy path"), this, &MainWindow::copyCurrentPath);
    menu.addSeparator();
    menu.addAction(m_actCut);
    menu.addAction(m_actCopy);
    menu.addAction(m_actPaste);
    menu.addSeparator();
    menu.addAction(m_actRename);
    menu.addAction(m_actMoveTo);
    menu.addAction(m_actDelete);
    menu.addAction(m_actDeleteForever);
    menu.addSeparator();
    int folders = 0;
    const bool tagged = anyTagged(selectedRecordsDeep(&folders));
    if (folders == 0)
        menu.addAction(tr("Add tags…"), this, &MainWindow::tagSelected);
    else
        menu.addAction(tr("Add tags to all files inside…"), this, &MainWindow::tagSelected);
    if (tagged) {
        menu.addAction(folders ? tr("Remove tags from all files inside…") : tr("Remove tags…"),
                       this, &MainWindow::untagSelected);
        menu.addAction(folders ? tr("Remove all tags from all files inside") : tr("Remove all tags"),
                       this, &MainWindow::removeSelectedFromLibrary);
    } else {
        QAction* none = menu.addAction(folders ? tr("(No tagged files inside)")
                                               : tr("(No tags on the selection)"));
        none->setEnabled(false);
    }
    menu.exec(m_folderView->viewport()->mapToGlobal(pos));
    m_actOpenWith->setEnabled(true);
    m_actRename->setEnabled(true);
    m_actPaste->setEnabled(true);
}

QStringList MainWindow::selectedBrowsePaths() const {
    QStringList out;
    const QModelIndexList sel = m_folderView->selectionModel()->selectedRows();
    for (const QModelIndex& idx : sel)
        out << m_folderModel->entryAt(m_folderProxy->mapToSource(idx).row()).absPath;
    return out;
}

int MainWindow::taggedCountUnder(const QStringList& paths) const {
    int n = 0;
    const auto& tagged = m_folderModel->tagged();
    for (auto it = tagged.constBegin(); it != tagged.constEnd(); ++it) {
        const QString p = QDir::cleanPath(it.value().absPath);
        for (const QString& dir : paths) {
            if (pathIsUnder(p, dir)) {
                ++n;
                break;
            }
        }
    }
    return n;
}

void MainWindow::runFileOp(platform::FileOp op, const QStringList& sources, const QString& target) {
    if (sources.isEmpty())
        return;
    // Recycle Bin items can be restored by Ctrl+Z: remember their tags first.
    const QList<QPair<QString, QStringList>> tagsBefore =
        op == platform::FileOp::Recycle ? m_manager->tagsUnder(sources)
                                        : QList<QPair<QString, QStringList>>();

    const platform::FileOpResult res =
        platform::fileOperation(op, sources, target, static_cast<quintptr>(winId()));

    const bool deleting = op == platform::FileOp::Recycle || op == platform::FileOp::Delete;
    if (deleting)
        m_manager->pathsDeleted(res.deleted);
    else
        m_manager->pathsMoved(res.done, op == platform::FileOp::Copy);

    UndoStep step;
    switch (op) {
    case platform::FileOp::Move:
    case platform::FileOp::Rename:
        step.kind = UndoStep::FileMove;
        step.pairs = res.done;
        step.text = op == platform::FileOp::Rename
                        ? tr("Rename")
                        : tr("Move %n item(s)", nullptr, static_cast<int>(res.done.size()));
        break;
    case platform::FileOp::Copy:
        step.kind = UndoStep::FileCopy;
        step.pairs = res.done;
        step.text = tr("Copy %n item(s)", nullptr, static_cast<int>(res.done.size()));
        break;
    case platform::FileOp::Recycle:
        step.kind = UndoStep::Recycle;
        step.paths = res.deleted;
        step.text = tr("Delete %n item(s)", nullptr, static_cast<int>(res.deleted.size()));
        for (const auto& pt : tagsBefore)
            for (const QString& d : std::as_const(res.deleted))
                if (pathIsUnder(pt.first, d)) {
                    step.pathTags.append(pt);
                    break;
                }
        break;
    case platform::FileOp::Delete:
        break;  // permanent: nothing to undo
    }
    if (!step.pairs.isEmpty() || !step.paths.isEmpty())
        pushUndo(step);

    if (!res.error.isEmpty()) {
        statusBar()->showMessage(res.error, 8000);
    } else {
        const int n = static_cast<int>(deleting ? res.deleted.size() : res.done.size());
        QString text;
        switch (op) {
        case platform::FileOp::Move:
            text = tr("Moved %n item(s)", nullptr, n);
            break;
        case platform::FileOp::Copy:
            text = tr("Copied %n item(s)", nullptr, n);
            break;
        case platform::FileOp::Rename:
            text = n ? tr("Renamed") : QString();
            break;
        case platform::FileOp::Recycle:
            text = tr("Moved %n item(s) to the Recycle Bin", nullptr, n);
            break;
        case platform::FileOp::Delete:
            text = tr("Deleted %n item(s)", nullptr, n);
            break;
        }
        if (!text.isEmpty())
            statusBar()->showMessage(text, 5000);
    }
    m_folderModel->refresh();
    onSelectionChanged();
}

// ---------------------------------------------------------------------------
// undo (Ctrl+Z)
// ---------------------------------------------------------------------------

void MainWindow::pushUndo(const UndoStep& step) {
    m_undo.append(step);
    while (m_undo.size() > 30)
        m_undo.removeFirst();
    updateUndoAction();
}

void MainWindow::updateUndoAction() {
    if (!m_actUndo)
        return;
    m_actUndo->setEnabled(!m_undo.isEmpty());
    m_actUndo->setText(m_undo.isEmpty() ? tr("&Undo") : tr("&Undo %1").arg(m_undo.last().text));
}

void MainWindow::undo() {
    if (m_undo.isEmpty()) {
        statusBar()->showMessage(tr("Nothing to undo."), 3000);
        return;
    }
    const UndoStep step = m_undo.takeLast();
    updateUndoAction();
    const auto hwnd = static_cast<quintptr>(winId());
    QString error;

    switch (step.kind) {
    case UndoStep::FileMove: {
        // Move each item back. When a folder and items inside it were both
        // reported, moving the folder back is enough.
        QList<QPair<QString, QString>> back;
        for (const auto& p : step.pairs) {
            bool inner = false;
            for (const auto& q : step.pairs)
                if (&q != &p && q.second.size() < p.second.size() && pathIsUnder(p.second, q.second))
                    inner = true;
            if (!inner)
                back.append({p.second, p.first});
        }
        const platform::FileOpResult res = platform::moveToPaths(back, hwnd);
        m_manager->pathsMoved(res.done, false);
        error = res.error;
        break;
    }
    case UndoStep::FileCopy: {
        // Like Explorer: undoing a copy sends the copies to the Recycle Bin.
        QStringList copies;
        for (const auto& p : step.pairs)
            copies << p.second;
        const platform::FileOpResult res =
            platform::fileOperation(platform::FileOp::Recycle, copies, QString(), hwnd);
        m_manager->pathsDeleted(res.deleted);
        error = res.error;
        break;
    }
    case UndoStep::Recycle: {
        const platform::FileOpResult res = platform::restoreFromRecycleBin(step.paths, hwnd);
        QStringList restored;
        for (const auto& p : res.done)
            restored << p.second;
        // Put the tags back on everything that came back.
        QList<QPair<QString, QStringList>> tags;
        for (const auto& pt : step.pathTags)
            for (const QString& r : std::as_const(restored))
                if (pathIsUnder(pt.first, r)) {
                    tags.append(pt);
                    break;
                }
        m_manager->restoreTags(tags);
        error = res.error;
        break;
    }
    case UndoStep::TagsAdded:
        m_manager->removeTagsByPath(step.pathTags);
        break;
    case UndoStep::TagsRemoved:
        m_manager->restoreTags(step.pathTags);
        break;
    }

    if (!error.isEmpty())
        QMessageBox::warning(this, tr("Undo"), tr("Undo was only partly done:\n%1").arg(error));
    else
        statusBar()->showMessage(tr("Undone: %1").arg(step.text), 5000);
    m_folderModel->refresh();
    onSelectionChanged();
}

void MainWindow::browseOpenWith() {
    const QModelIndex src = m_folderProxy->mapToSource(m_folderView->currentIndex());
    if (!src.isValid() || m_folderModel->entryAt(src.row()).isDir)
        return;
    if (!platform::openWithDialog(m_folderModel->entryAt(src.row()).absPath,
                                  static_cast<quintptr>(winId())))
        statusBar()->showMessage(tr("The \"Open with\" dialog is not available."), 5000);
}

void MainWindow::browseCut() {
    m_clipPaths = selectedBrowsePaths();
    m_clipCut = true;
    if (!m_clipPaths.isEmpty())
        statusBar()->showMessage(
            tr("%n item(s) cut. Open the target folder and press Ctrl+V.", nullptr,
               static_cast<int>(m_clipPaths.size())),
            6000);
}

void MainWindow::browseCopy() {
    m_clipPaths = selectedBrowsePaths();
    m_clipCut = false;
    if (!m_clipPaths.isEmpty())
        statusBar()->showMessage(
            tr("%n item(s) copied. Open the target folder and press Ctrl+V.", nullptr,
               static_cast<int>(m_clipPaths.size())),
            6000);
}

void MainWindow::browsePaste() {
    QStringList paths;
    for (const QString& p : std::as_const(m_clipPaths))
        if (QFileInfo::exists(p))
            paths << p;
    if (paths.isEmpty()) {
        m_clipPaths.clear();
        statusBar()->showMessage(tr("Nothing to paste."), 4000);
        return;
    }
    const bool cut = m_clipCut;
    if (cut)
        m_clipPaths.clear();  // like Explorer: cut items can be pasted once
    runFileOp(cut ? platform::FileOp::Move : platform::FileOp::Copy, paths, m_folderModel->folder());
}

void MainWindow::browseRename() {
    const QModelIndex cur = m_folderView->currentIndex();
    if (!cur.isValid())
        return;
    const QModelIndex nameIdx = cur.siblingAtColumn(FolderModel::Name);
    m_folderView->setCurrentIndex(nameIdx);
    m_folderView->edit(nameIdx);
}

void MainWindow::browseDelete(bool permanent) {
    const QStringList paths = selectedBrowsePaths();
    if (paths.isEmpty())
        return;
    if (!permanent) {
        // Windows does not ask before using the Recycle Bin, but tags cannot be
        // restored from there, so warn when tagged files are involved.
        const int tagged = taggedCountUnder(paths);
        if (tagged > 0 &&
            QMessageBox::question(this, tr("Delete"),
                                  tr("%n tagged file(s) will be moved to the Recycle Bin.\n"
                                     "Their tags will be removed (restoring a file does not bring "
                                     "its tags back).\n\nContinue?",
                                     nullptr, tagged)) != QMessageBox::Yes)
            return;
    }
    // For a permanent delete the Windows shell shows its own confirmation.
    runFileOp(permanent ? platform::FileOp::Delete : platform::FileOp::Recycle, paths);
}

void MainWindow::browseMoveTo() {
    const QStringList paths = selectedBrowsePaths();
    if (paths.isEmpty())
        return;
    const QString dir = QFileDialog::getExistingDirectory(
        this, tr("Move %n item(s) to folder", nullptr, static_cast<int>(paths.size())),
        m_folderModel->folder());
    if (!dir.isEmpty())
        runFileOp(platform::FileOp::Move, paths, dir);
}

void MainWindow::onAllFiles(const QList<FileRecord>& rows) {
    QHash<QString, FileRecord> map;
    map.reserve(rows.size());
    for (const FileRecord& r : rows)
        map.insert(FolderModel::keyFor(r.absPath), r);
    m_folderModel->setTagged(map);
    onSelectionChanged();  // refresh the preview's tag list
}

// ---------------------------------------------------------------------------
// tools
// ---------------------------------------------------------------------------

void MainWindow::showLibraries() {
    LibraryDialog dlg(m_manager, this);
    dlg.exec();
}

void MainWindow::checkFiles() {
    m_manager->checkAll();
}

void MainWindow::relinkMissing() {
    const QString dir = QFileDialog::getExistingDirectory(
        this, tr("Folder to search for missing files (for a USB disk, choose its root)"));
    if (!dir.isEmpty())
        m_manager->relinkAll({dir});
}

void MainWindow::about() {
    QMessageBox::about(this, tr("About Tag Navigator"),
                       tr("<b>Tag Navigator</b> %1<br>Find files by tags. Tags live in SQLite "
                          "libraries: one per computer plus one on each USB drive.")
                           .arg(QApplication::applicationVersion()));
}

}  // namespace tagnav
