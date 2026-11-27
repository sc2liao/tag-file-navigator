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
#include <QPushButton>
#include <QSet>
#include <QSettings>
#include <QSortFilterProxyModel>
#include <QStatusBar>
#include <QTableView>
#include <QTabWidget>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

namespace tagnav {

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
    previewDock->setObjectName(QStringLiteral("previewDock"));
    previewDock->setWidget(m_preview);
    addDockWidget(Qt::RightDockWidgetArea, previewDock);
    resizeDocks({tagDock, previewDock}, {240, 300}, Qt::Horizontal);

    // --- status bar ---------------------------------------------------------
    m_libStatus = new QLabel(this);
    statusBar()->addPermanentWidget(m_libStatus);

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

    QMenu* tags = menuBar()->addMenu(tr("&Tags"));
    tags->addAction(tr("&Add tags to selected…"), this, &MainWindow::tagSelected)
        ->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_T));
    tags->addAction(tr("&Remove tags from selected…"), this, &MainWindow::untagSelected);
    tags->addSeparator();
    tags->addAction(tr("Remove selected from &library"), this, &MainWindow::removeSelectedFromLibrary);

    QMenu* tools = menuBar()->addMenu(tr("T&ools"));
    tools->addAction(tr("&Libraries…"), this, &MainWindow::showLibraries);
    tools->addSeparator();
    tools->addAction(tr("&Check files now"), this, &MainWindow::checkFiles)
        ->setShortcut(QKeySequence(Qt::Key_F5));
    tools->addAction(tr("Re-link &missing files…"), this, &MainWindow::relinkMissing);
    tools->addSeparator();
    tools->addAction(tr("&Export tags (JSON)…"), this, &MainWindow::exportTags);
    tools->addAction(tr("&Import tags (JSON)…"), this, &MainWindow::importTags);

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

    QString err;
    if (!m_manager->tagFiles(accepted, tags, &err))
        QMessageBox::warning(this, tr("Tags not saved"), err);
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
    QApplication::setOverrideCursor(Qt::WaitCursor);
    QDirIterator it(dir, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        if (!path.contains(QLatin1String("/.tagnav/"), Qt::CaseInsensitive))
            files << path;
    }
    QApplication::restoreOverrideCursor();
    if (files.isEmpty()) {
        QMessageBox::information(this, tr("Add folder"), tr("The folder contains no files."));
        return;
    }
    if (files.size() > 2000 &&
        QMessageBox::question(this, tr("Add folder"),
                              tr("This will tag %1 files. Continue?").arg(files.size())) != QMessageBox::Yes)
        return;
    tagPaths(files);
}

void MainWindow::tagSelected() {
    QStringList paths;
    for (const FileRecord& r : selectedRecords())
        paths << r.absPath;
    if (paths.isEmpty()) {
        statusBar()->showMessage(tr("Select one or more files first."), 4000);
        return;
    }
    tagPaths(paths);
}

void MainWindow::untagSelected() {
    const QList<FileRecord> sel = selectedRecords();
    if (sel.isEmpty()) {
        statusBar()->showMessage(tr("Select one or more files first."), 4000);
        return;
    }
    QStringList present;
    for (const FileRecord& r : sel)
        for (const QString& t : r.tags)
            if (!present.contains(t, Qt::CaseInsensitive))
                present << t;
    present.sort(Qt::CaseInsensitive);
    if (present.isEmpty()) {
        statusBar()->showMessage(tr("The selected files have no tags."), 4000);
        return;
    }

    TagPickDialog dlg(tr("Remove tags"), tr("Remove the checked tags from %1 file(s):").arg(sel.size()),
                      present, false, this);
    if (dlg.exec() != QDialog::Accepted)
        return;
    const QStringList tags = dlg.selectedTags();
    if (!tags.isEmpty())
        m_manager->untag(sel, tags);
}

void MainWindow::removeSelectedFromLibrary() {
    QList<FileRecord> sel = selectedRecords();
    sel.removeIf([](const FileRecord& r) { return r.id == 0; });  // not in any library
    if (sel.isEmpty())
        return;
    if (QMessageBox::question(this, tr("Remove from library"),
                              tr("Remove %1 file(s) and all their tags from the library?\n"
                                 "The files themselves are not deleted.").arg(sel.size())) == QMessageBox::Yes)
        m_manager->removeFiles(sel);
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
    menu.addAction(tr("Remove from library"), this, &MainWindow::removeSelectedFromLibrary);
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
    QStringList files;
    for (const QUrl& url : event->mimeData()->urls()) {
        if (!url.isLocalFile())
            continue;
        const QString path = url.toLocalFile();
        if (QFileInfo(path).isDir()) {
            QDirIterator it(path, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                const QString f = it.next();
                if (!f.contains(QLatin1String("/.tagnav/"), Qt::CaseInsensitive))
                    files << f;
            }
        } else {
            files << path;
        }
    }
    event->acceptProposedAction();
    // Let the drop finish before showing modal dialogs.
    QTimer::singleShot(0, this, [this, files] { tagPaths(files); });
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
    v->addWidget(m_folderView, 1);

    v->addWidget(new QLabel(
        tr("Select files, then right-click → Add tags… (or Ctrl+T). Double-click a folder to open it."),
        page));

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

void MainWindow::showBrowseContextMenu(const QPoint& pos) {
    if (!m_folderView->indexAt(pos).isValid())
        return;
    QMenu menu(this);
    QAction* open = menu.addAction(tr("Open"));
    connect(open, &QAction::triggered, this,
            [this] { browseOpenItem(m_folderView->currentIndex()); });
    menu.addAction(tr("Show in Explorer"), this, &MainWindow::showCurrentInExplorer);
    menu.addAction(tr("Copy path"), this, &MainWindow::copyCurrentPath);
    menu.addSeparator();
    menu.addAction(tr("Add tags…"), this, &MainWindow::tagSelected);
    menu.addAction(tr("Remove tags…"), this, &MainWindow::untagSelected);
    menu.addAction(tr("Remove from library"), this, &MainWindow::removeSelectedFromLibrary);
    menu.exec(m_folderView->viewport()->mapToGlobal(pos));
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

void MainWindow::exportTags() {
    const QString dir = QFileDialog::getExistingDirectory(this, tr("Export tags to folder"));
    if (!dir.isEmpty())
        m_manager->exportAll(dir);
}

void MainWindow::importTags() {
    QList<Library*> online;
    for (Library* lib : m_manager->libraries())
        if (lib->state() == Library::State::Online)
            online << lib;
    if (online.isEmpty()) {
        QMessageBox::information(this, tr("Import tags"), tr("No library is online."));
        return;
    }
    const QString file = QFileDialog::getOpenFileName(this, tr("Import tags"), QString(),
                                                      tr("Tag export (*.json)"));
    if (file.isEmpty())
        return;
    QStringList names;
    for (Library* lib : online)
        names << lib->name();
    bool ok = false;
    const QString chosen = QInputDialog::getItem(this, tr("Import tags"), tr("Import into library:"),
                                                 names, 0, false, &ok);
    if (!ok)
        return;
    m_manager->importInto(online.at(static_cast<int>(names.indexOf(chosen))), file);
}

void MainWindow::about() {
    QMessageBox::about(this, tr("About Tag Navigator"),
                       tr("<b>Tag Navigator</b> %1<br>Find files by tags. Tags live in SQLite "
                          "libraries: one per computer plus one on each USB drive.")
                           .arg(QApplication::applicationVersion()));
}

}  // namespace tagnav
