#include "MainWindow.h"

#include "FileTableModel.h"
#include "FolderModel.h"
#include "LibraryDialog.h"
#include "PreviewPane.h"
#include "TagManagerDialog.h"
#include "TagChips.h"
#include "TagPickDialog.h"
#include "core/Library.h"
#include "core/LibraryManager.h"
#include "core/ZipArchive.h"
#include "core/appsettings.h"
#include "core/pathutil.h"
#include "core/platform.h"

#include <QAction>
#include <QBrush>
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
#include <QFont>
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
#include <QRegularExpression>
#include <QScrollBar>
#include <QSet>
#include <QSettings>
#include <QStatusBar>
#include <QStyledItemDelegate>
#include <QTableView>
#include <QTabWidget>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <atomic>
#include <utility>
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

// Tag name -> colour, for the chips and swatches (lower-case keys).
QHash<QString, QString> colorMapOf(const QList<TagInfo>& tags) {
    QHash<QString, QString> colors;
    for (const TagInfo& t : tags)
        if (!t.color.isEmpty())
            colors.insert(t.name.toLower(), t.color);
    return colors;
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
    m_nameEdit->setPlaceholderText(tr("Filter by file name or note…"));
    m_nameEdit->setClearButtonEnabled(true);
    v->addWidget(m_nameEdit);

    m_nameTimer = new QTimer(this);
    m_nameTimer->setSingleShot(true);
    m_nameTimer->setInterval(250);
    connect(m_nameEdit, &QLineEdit::textChanged, m_nameTimer, qOverload<>(&QTimer::start));
    connect(m_nameTimer, &QTimer::timeout, this, &MainWindow::triggerQuery);

    m_model = new FileTableModel(this);

    m_view = new QTableView(central);
    m_view->setModel(m_model);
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
    m_view->setColumnWidth(FileTableModel::Rating, 70);
    m_view->setColumnWidth(FileTableModel::Folder, 260);
    m_view->setColumnWidth(FileTableModel::Size, 80);
    m_view->setColumnWidth(FileTableModel::Modified, 130);
    m_view->setItemDelegateForColumn(FileTableModel::Tags, new TagChipDelegate(m_view));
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

    tv->addWidget(new QLabel(tr("<b>Saved searches</b>"), tagBox));
    m_savedList = new QListWidget(tagBox);
    m_savedList->setMaximumHeight(110);
    m_savedList->setToolTip(tr("Click to run a saved search"));
    tv->addWidget(m_savedList);
    auto* savedButtons = new QHBoxLayout;
    auto* saveSearch = new QPushButton(tr("Save current…"), tagBox);
    saveSearch->setToolTip(tr("Save the ticked / excluded tags, AND/OR and the file name filter"));
    auto* deleteSearch = new QPushButton(tr("Delete"), tagBox);
    savedButtons->addWidget(saveSearch);
    savedButtons->addWidget(deleteSearch);
    tv->addLayout(savedButtons);
    tv->addSpacing(6);
    tv->addWidget(new QLabel(tr("<b>Tags</b>"), tagBox));

    m_mode = new QComboBox(tagBox);
    m_mode->addItem(tr("Match ALL checked tags (AND)"), static_cast<int>(MatchMode::All));
    m_mode->addItem(tr("Match ANY checked tag (OR)"), static_cast<int>(MatchMode::Any));
    tv->addWidget(m_mode);

    m_minRating = new QComboBox(tagBox);
    m_minRating->addItem(tr("Any rating"), 0);
    for (int i = 1; i <= 5; ++i)
        m_minRating->addItem(i == 5 ? QString(5, QChar(0x2605))
                                    : tr("%1 or more").arg(QString(i, QChar(0x2605))),
                             i);
    m_minRating->setToolTip(tr("Only show files with at least this many stars"));
    tv->addWidget(m_minRating);

    m_tagSearch = new QLineEdit(tagBox);
    m_tagSearch->setPlaceholderText(tr("Search tags…"));
    m_tagSearch->setClearButtonEnabled(true);
    tv->addWidget(m_tagSearch);

    m_tagList = new QListWidget(tagBox);
    m_tagList->setContextMenuPolicy(Qt::CustomContextMenu);
    tv->addWidget(m_tagList, 1);

    auto* tagHint = new QLabel(tr("Tick = must have. Right-click a tag to exclude it (NOT), "
                                  "rename or delete it."),
                               tagBox);
    tagHint->setWordWrap(true);
    tagHint->setStyleSheet(QStringLiteral("color: gray;"));
    tv->addWidget(tagHint);

    auto* clear = new QPushButton(tr("Clear selection"), tagBox);
    tv->addWidget(clear);

    auto* tagDock = new QDockWidget(tr("Tags"), this);
    m_tagDock = tagDock;
    tagDock->setObjectName(QStringLiteral("tagDock"));
    tagDock->setWidget(tagBox);
    addDockWidget(Qt::LeftDockWidgetArea, tagDock);

    connect(m_mode, qOverload<int>(&QComboBox::currentIndexChanged), this, &MainWindow::triggerQuery);
    connect(m_minRating, qOverload<int>(&QComboBox::currentIndexChanged), this, &MainWindow::triggerQuery);
    connect(m_tagSearch, &QLineEdit::textChanged, this, &MainWindow::applyTagSearch);
    connect(m_tagList, &QListWidget::itemChanged, this, [this](QListWidgetItem* item) {
        // Ticking an excluded tag turns it into a "must have" tag.
        if (item->checkState() == Qt::Checked && item->data(Qt::UserRole + 2).toBool())
            setTagExcluded(item, false);
        triggerQuery();
    });
    connect(m_tagList, &QListWidget::customContextMenuRequested, this, &MainWindow::showTagListMenu);
    connect(clear, &QPushButton::clicked, this, &MainWindow::clearTagSelection);
    connect(saveSearch, &QPushButton::clicked, this, &MainWindow::saveCurrentSearch);
    connect(deleteSearch, &QPushButton::clicked, this, &MainWindow::deleteSavedSearch);
    connect(m_savedList, &QListWidget::itemClicked, this,
            [this](QListWidgetItem* item) { applySavedSearch(m_savedList->row(item)); });
    loadSavedSearches();

    // --- right dock: preview ------------------------------------------------
    m_preview = new PreviewPane(this);
    auto* previewDock = new QDockWidget(tr("Preview"), this);
    m_previewDock = previewDock;
    previewDock->setObjectName(QStringLiteral("previewDock"));
    previewDock->setWidget(m_preview);
    connect(m_preview, &PreviewPane::ratingChanged, this,
            [this](const QString& path, int rating) { setRatingFor({path}, rating); });
    connect(m_preview, &PreviewPane::noteChanged, this,
            [this](const QString& path, const QString& note) { setNoteFor({path}, note); });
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
    busyLayout->addWidget(new QLabel(tr("Updating tags…"), m_busyWidget));
    busyLayout->addWidget(busyBar);
    m_busyWidget->setToolTip(tr("The program is still working on the tag libraries (saving tags or "
                                "looking for moved files). You can keep working."));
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
    // Checked on the listing thread (a network folder can be slow to answer);
    // onFolderReady falls back to the home folder if it is gone.
    QString start = appSettings().value(QStringLiteral("browse/lastDir")).toString();
    if (start.isEmpty())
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
    QAction* docPreviews = view->addAction(tr("&Document previews (PDF, Office, …)"));
    docPreviews->setCheckable(true);
    docPreviews->setToolTip(tr("Show PDF, Word, Excel and other files in the preview panel with the "
                               "preview programs installed in Windows (as in Explorer)"));
    {
        const QSettings s = appSettings();
        docPreviews->setChecked(s.value(QStringLiteral("view/documentPreviews"), true).toBool());
    }
    m_preview->setDocumentPreviews(docPreviews->isChecked());
    connect(docPreviews, &QAction::toggled, this, [this](bool on) {
        m_preview->setDocumentPreviews(on);
        QSettings s = appSettings();
        s.setValue(QStringLiteral("view/documentPreviews"), on);
    });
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
    tags->addSeparator();
    addRatingMenu(tags, true);
    tags->addAction(tr("Edit &note of selected…"), this, &MainWindow::editNoteOfSelected);
    tags->addSeparator();
    tags->addAction(tr("&Manage tags (rename, merge, delete)…"), this, &MainWindow::showTagManager)
        ->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_T));

    QMenu* tools = menuBar()->addMenu(tr("T&ools"));
    tools->addAction(tr("&Libraries…"), this, &MainWindow::showLibraries);
    tools->addSeparator();
    tools->addAction(tr("&Check files and find moved ones now"), this, &MainWindow::checkFiles)
        ->setShortcut(QKeySequence(Qt::Key_F5));
    tools->addAction(tr("Re-link &missing files…"), this, &MainWindow::relinkMissing);
    if (!sendToShortcut().isEmpty()) {
        tools->addSeparator();
        QAction* sendTo = tools->addAction(tr("Add to Explorer's \"&Send to\" menu"));
        sendTo->setCheckable(true);
        sendTo->setToolTip(tr("Right-click files or folders in Explorer > Send to > Tag Navigator "
                              "to tag them (Windows 11: \"Show more options\" first)"));
        connect(tools, &QMenu::aboutToShow, sendTo, [this, sendTo] {
            const QSignalBlocker blocker(sendTo);
            sendTo->setChecked(QFileInfo::exists(sendToShortcut()));
        });
        connect(sendTo, &QAction::toggled, this, &MainWindow::setSendToEntry);
        // The program was moved (e.g. a new version unzipped elsewhere): point the
        // entry at this copy. A still existing other copy is left alone.
        const QFileInfo link(sendToShortcut());
        if (link.exists() && !QFileInfo::exists(link.symLinkTarget()))
            platform::createShortcut(link.filePath(), QCoreApplication::applicationFilePath(),
                                     tr("Add tags with Tag Navigator"), nullptr);
    }

    QMenu* help = menuBar()->addMenu(tr("&Help"));
    help->addAction(tr("&About"), this, &MainWindow::about);
}

// ---------------------------------------------------------------------------
// data from the manager
// ---------------------------------------------------------------------------

void MainWindow::onResults(const QList<FileRecord>& rows) {
    // Keep the selection, the current row and the scroll position across the
    // refresh; rows are recognised by (library, id).
    const auto keyOf = [](const FileRecord& r) {
        return r.libraryId + QLatin1Char('#') + QString::number(r.id);
    };
    QSet<QString> selected;
    for (const FileRecord& r : selectedTaggedRecords())
        selected.insert(keyOf(r));
    const QModelIndex cur = m_view->currentIndex();
    const QString current = cur.isValid() ? keyOf(m_model->at(cur.row())) : QString();
    const int currentColumn = cur.isValid() ? cur.column() : 0;
    const int scroll = m_view->verticalScrollBar()->value();

    m_model->setRows(rows);

    if (!selected.isEmpty() || !current.isEmpty()) {
        QItemSelection sel;
        int runStart = -1;  // rows next to each other become one range
        int currentRow = -1;
        const int n = m_model->rowCount();
        for (int i = 0; i <= n; ++i) {
            bool on = false;
            if (i < n) {
                const QString key = keyOf(m_model->at(i));
                on = selected.contains(key);
                if (currentRow < 0 && key == current)
                    currentRow = i;
            }
            if (on && runStart < 0) {
                runStart = i;
            } else if (!on && runStart >= 0) {
                sel.select(m_model->index(runStart, 0), m_model->index(i - 1, 0));
                runStart = -1;
            }
        }
        QItemSelectionModel* sm = m_view->selectionModel();
        if (currentRow >= 0)
            sm->setCurrentIndex(m_model->index(currentRow, currentColumn), QItemSelectionModel::NoUpdate);
        sm->select(sel, QItemSelectionModel::Select | QItemSelectionModel::Rows);
    }
    m_view->verticalScrollBar()->setValue(scroll);
    onSelectionChanged();
    updateStatus();
}

void MainWindow::onTags(const QList<TagInfo>& tags) {
    const QStringList checked = checkedTags();
    const QStringList excluded = excludedTags();
    int stillActive = 0;
    {
        // Items are reused in place (not cleared and rebuilt), so the list keeps
        // its scroll position when a tag is added or a count changes.
        const QSignalBlocker blocker(m_tagList);
        for (int i = 0; i < tags.size(); ++i) {
            const TagInfo& t = tags.at(i);
            QListWidgetItem* item = m_tagList->item(i);
            if (!item) {
                item = new QListWidgetItem(m_tagList);
                item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            }
            const bool on = checked.contains(t.name, Qt::CaseInsensitive);
            const bool off = !on && excluded.contains(t.name, Qt::CaseInsensitive);
            item->setCheckState(on ? Qt::Checked : Qt::Unchecked);
            item->setData(Qt::UserRole, t.name);
            item->setData(Qt::UserRole + 1, t.count);
            item->setData(Qt::UserRole + 2, off);
            item->setData(Qt::UserRole + 3, t.color);
            updateTagItem(item);
            if (on || off)
                ++stillActive;
        }
        while (m_tagList->count() > tags.size())
            delete m_tagList->takeItem(m_tagList->count() - 1);
    }
    m_tagCount = static_cast<int>(tags.size());
    applyTagColors(tags);
    applyTagSearch();
    // A ticked or excluded tag can vanish (last file untagged, library offline): re-run the query.
    if (stillActive != checked.size() + excluded.size())
        triggerQuery();
    updateStatus();
}

void MainWindow::applyTagColors(const QList<TagInfo>& tags) {
    const QHash<QString, QString> colors = colorMapOf(tags);
    m_model->setTagColors(colors);
    m_folderModel->setTagColors(colors);
}

void MainWindow::updateTagItem(QListWidgetItem* item) {
    const QSignalBlocker blocker(m_tagList);
    const QString name = item->data(Qt::UserRole).toString();
    const int count = item->data(Qt::UserRole + 1).toInt();
    item->setIcon(tagchips::swatch(item->data(Qt::UserRole + 3).toString()));
    if (item->data(Qt::UserRole + 2).toBool()) {
        item->setText(tr("NOT  %1  (%2)").arg(name).arg(count));
        item->setForeground(QBrush(QColor(0xc6, 0x28, 0x28)));
        QFont f = m_tagList->font();
        f.setStrikeOut(true);
        item->setFont(f);
        item->setToolTip(tr("Excluded: files with this tag are hidden. Right-click to change."));
    } else {
        item->setText(QStringLiteral("%1  (%2)").arg(name).arg(count));
        item->setForeground(QBrush());
        item->setFont(m_tagList->font());
        item->setToolTip(tr("Tick to show files with this tag. Right-click to exclude, rename or delete it."));
    }
}

void MainWindow::setTagExcluded(QListWidgetItem* item, bool excluded) {
    const QSignalBlocker blocker(m_tagList);
    item->setData(Qt::UserRole + 2, excluded);
    if (excluded)
        item->setCheckState(Qt::Unchecked);
    updateTagItem(item);
}

QListWidgetItem* MainWindow::tagItem(const QString& name) const {
    for (int i = 0; i < m_tagList->count(); ++i) {
        QListWidgetItem* it = m_tagList->item(i);
        if (it->data(Qt::UserRole).toString().compare(name, Qt::CaseInsensitive) == 0)
            return it;
    }
    return nullptr;
}

QStringList MainWindow::excludedTags() const {
    QStringList out;
    for (int i = 0; i < m_tagList->count(); ++i) {
        const QListWidgetItem* it = m_tagList->item(i);
        if (it->data(Qt::UserRole + 2).toBool())
            out << it->data(Qt::UserRole).toString();
    }
    return out;
}

void MainWindow::showTagListMenu(const QPoint& pos) {
    const QListWidgetItem* item = m_tagList->itemAt(pos);
    QMenu menu(this);
    if (item) {
        // The list can be rebuilt while the menu is open (tags changed in the
        // background), so the actions find their item again by name.
        const QString name = item->data(Qt::UserRole).toString();
        const int count = item->data(Qt::UserRole + 1).toInt();
        const bool on = item->checkState() == Qt::Checked;
        const bool off = item->data(Qt::UserRole + 2).toBool();
        menu.addAction(tr("Show only files with \"%1\"").arg(name), this,
                       [this, name] { showFilesWithTag(name); });
        menu.addSeparator();
        QAction* must = menu.addAction(tr("Must have this tag (tick)"), this, [this, name] {
            if (QListWidgetItem* it = tagItem(name)) {
                setTagExcluded(it, false);
                it->setCheckState(Qt::Checked);  // triggers the query
            }
        });
        must->setCheckable(true);
        must->setChecked(on);
        QAction* mustNot = menu.addAction(tr("Must NOT have this tag (exclude)"), this, [this, name] {
            if (QListWidgetItem* it = tagItem(name)) {
                setTagExcluded(it, true);
                triggerQuery();
            }
        });
        mustNot->setCheckable(true);
        mustNot->setChecked(off);
        QAction* neither = menu.addAction(tr("Neither (ignore this tag)"), this, [this, name] {
            if (QListWidgetItem* it = tagItem(name)) {
                setTagExcluded(it, false);
                const QSignalBlocker blocker(m_tagList);
                it->setCheckState(Qt::Unchecked);
                triggerQuery();
            }
        });
        neither->setEnabled(on || off);
        menu.addSeparator();
        QMenu* colorMenu = menu.addMenu(tr("Color"));
        tagchips::addColorActions(colorMenu, item->data(Qt::UserRole + 3).toString(),
                                  [this, name](const QString& color) { setTagColorFor(name, color); });
        menu.addSeparator();
        menu.addAction(tr("Rename tag…"), this, [this, name] {
            QStringList existing;
            for (const TagInfo& t : m_manager->mergedTags())
                existing << t.name;
            QString to;
            if (TagManagerDialog::askRename(this, name, existing, &to))
                renameTags({name}, to);
        });
        menu.addAction(tr("Delete tag…"), this, [this, name, count] {
            if (TagManagerDialog::confirmDelete(this, {name}, count))
                deleteTags({name});
        });
        menu.addSeparator();
    }
    menu.addAction(tr("Manage tags…"), this, &MainWindow::showTagManager);
    menu.exec(m_tagList->viewport()->mapToGlobal(pos));
}

void MainWindow::showFilesWithTag(const QString& tag) {
    {
        const QSignalBlocker blocker(m_tagList);
        for (int i = 0; i < m_tagList->count(); ++i) {
            QListWidgetItem* it = m_tagList->item(i);
            const bool match = it->data(Qt::UserRole).toString().compare(tag, Qt::CaseInsensitive) == 0;
            it->setData(Qt::UserRole + 2, false);
            it->setCheckState(match ? Qt::Checked : Qt::Unchecked);
            updateTagItem(it);
        }
    }
    {
        const QSignalBlocker blocker(m_nameEdit);
        m_nameEdit->clear();
    }
    applyTagSearch();
    triggerQuery();
    m_tabs->setCurrentIndex(1);  // "Tagged files"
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
    p.excludeTags = excludedTags();
    p.mode = static_cast<MatchMode>(m_mode->currentData().toInt());
    p.nameFilter = m_nameEdit->text();
    p.minRating = m_minRating->currentData().toInt();
    m_manager->setQuery(p);
}

void MainWindow::applyTagSearch() {
    const QString needle = m_tagSearch->text().trimmed();
    for (int i = 0; i < m_tagList->count(); ++i) {
        QListWidgetItem* it = m_tagList->item(i);
        const bool match = needle.isEmpty() ||
                           it->data(Qt::UserRole).toString().contains(needle, Qt::CaseInsensitive);
        // Ticked and excluded tags stay visible so the active filter is never hidden.
        it->setHidden(!match && it->checkState() != Qt::Checked &&
                      !it->data(Qt::UserRole + 2).toBool());
    }
}

void MainWindow::clearTagSelection() {
    {
        const QSignalBlocker blocker(m_tagList);
        for (int i = 0; i < m_tagList->count(); ++i) {
            QListWidgetItem* it = m_tagList->item(i);
            it->setCheckState(Qt::Unchecked);
            if (it->data(Qt::UserRole + 2).toBool()) {
                it->setData(Qt::UserRole + 2, false);
                updateTagItem(it);
            }
        }
    }
    {
        const QSignalBlocker blocker(m_minRating);
        m_minRating->setCurrentIndex(0);
    }
    applyTagSearch();
    triggerQuery();
}

// ---------------------------------------------------------------------------
// saved searches
// ---------------------------------------------------------------------------


void MainWindow::loadSavedSearches() {
    QSettings s = appSettings();
    m_saved.clear();
    const int n = s.beginReadArray(QStringLiteral("savedSearches"));
    for (int i = 0; i < n; ++i) {
        s.setArrayIndex(i);
        SavedSearch ss;
        ss.name = s.value(QStringLiteral("name")).toString();
        ss.include = s.value(QStringLiteral("include")).toStringList();
        ss.exclude = s.value(QStringLiteral("exclude")).toStringList();
        ss.mode = s.value(QStringLiteral("mode")).toInt();
        ss.nameFilter = s.value(QStringLiteral("nameFilter")).toString();
        ss.minRating = s.value(QStringLiteral("minRating"), 0).toInt();
        if (!ss.name.isEmpty())
            m_saved.append(ss);
    }
    s.endArray();
    refreshSavedList();
}

void MainWindow::storeSavedSearches() {
    QSettings s = appSettings();
    s.remove(QStringLiteral("savedSearches"));
    s.beginWriteArray(QStringLiteral("savedSearches"));
    for (int i = 0; i < m_saved.size(); ++i) {
        s.setArrayIndex(i);
        const SavedSearch& ss = m_saved.at(i);
        s.setValue(QStringLiteral("name"), ss.name);
        s.setValue(QStringLiteral("include"), ss.include);
        s.setValue(QStringLiteral("exclude"), ss.exclude);
        s.setValue(QStringLiteral("mode"), ss.mode);
        s.setValue(QStringLiteral("nameFilter"), ss.nameFilter);
        s.setValue(QStringLiteral("minRating"), ss.minRating);
    }
    s.endArray();
    s.sync();
}

QString MainWindow::describe(const SavedSearch& s) const {
    QStringList lines;
    if (!s.include.isEmpty())
        lines << (s.mode == static_cast<int>(MatchMode::Any) ? tr("Any of: %1") : tr("All of: %1"))
                     .arg(s.include.join(QStringLiteral(", ")));
    if (!s.exclude.isEmpty())
        lines << tr("NOT: %1").arg(s.exclude.join(QStringLiteral(", ")));
    if (!s.nameFilter.isEmpty())
        lines << tr("Name or note contains: %1").arg(s.nameFilter);
    if (s.minRating > 0)
        lines << tr("Rating: at least %1").arg(QString(s.minRating, QChar(0x2605)));
    return lines.join(QLatin1Char('\n'));
}

void MainWindow::refreshSavedList() {
    m_savedList->clear();
    for (const SavedSearch& s : std::as_const(m_saved)) {
        auto* item = new QListWidgetItem(s.name, m_savedList);
        item->setToolTip(describe(s));
    }
    if (m_saved.isEmpty()) {
        auto* hint = new QListWidgetItem(tr("(none yet: tick tags, then Save current…)"), m_savedList);
        hint->setFlags(Qt::NoItemFlags);
    }
}

void MainWindow::saveCurrentSearch() {
    SavedSearch s;
    s.include = checkedTags();
    s.exclude = excludedTags();
    s.mode = m_mode->currentData().toInt();
    s.nameFilter = m_nameEdit->text().trimmed();
    s.minRating = m_minRating->currentData().toInt();
    if (s.include.isEmpty() && s.exclude.isEmpty() && s.nameFilter.isEmpty() && s.minRating == 0) {
        QMessageBox::information(this, tr("Save search"),
                                 tr("Tick or exclude some tags (or type a file name filter) first, "
                                    "then save the search."));
        return;
    }
    QString suggestion = s.include.join(s.mode == static_cast<int>(MatchMode::Any) ? QStringLiteral(" or ")
                                                                                  : QStringLiteral(" + "));
    for (const QString& t : std::as_const(s.exclude))
        suggestion += (suggestion.isEmpty() ? QStringLiteral("not ") : QStringLiteral(" - not ")) + t;
    if (!s.nameFilter.isEmpty())
        suggestion += (suggestion.isEmpty() ? QString() : QStringLiteral(" ")) +
                      QStringLiteral("\"%1\"").arg(s.nameFilter);
    if (s.minRating > 0)
        suggestion += (suggestion.isEmpty() ? QString() : QStringLiteral(" ")) +
                      QString(s.minRating, QChar(0x2605));
    bool ok = false;
    s.name = QInputDialog::getText(this, tr("Save search"), tr("Name of this search:"), QLineEdit::Normal,
                                   suggestion, &ok)
                 .simplified();
    if (!ok || s.name.isEmpty())
        return;
    int index = -1;
    for (int i = 0; i < m_saved.size(); ++i)
        if (m_saved.at(i).name.compare(s.name, Qt::CaseInsensitive) == 0)
            index = i;
    if (index >= 0) {
        if (QMessageBox::question(this, tr("Save search"),
                                  tr("A saved search \"%1\" already exists. Replace it?").arg(s.name)) !=
            QMessageBox::Yes)
            return;
        m_saved[index] = s;
    } else {
        m_saved.append(s);
        index = static_cast<int>(m_saved.size()) - 1;
    }
    storeSavedSearches();
    refreshSavedList();
    m_savedList->setCurrentRow(index);
    statusBar()->showMessage(tr("Search saved. Click it in \"Saved searches\" to run it again."), 5000);
}

void MainWindow::deleteSavedSearch() {
    const int row = m_savedList->currentRow();
    if (row < 0 || row >= m_saved.size()) {
        statusBar()->showMessage(tr("Select a saved search first."), 4000);
        return;
    }
    if (QMessageBox::question(this, tr("Delete saved search"),
                              tr("Delete the saved search \"%1\"?\nNo files or tags are changed.")
                                  .arg(m_saved.at(row).name)) != QMessageBox::Yes)
        return;
    m_saved.removeAt(row);
    storeSavedSearches();
    refreshSavedList();
}

void MainWindow::applySavedSearch(int index) {
    if (index < 0 || index >= m_saved.size())
        return;
    const SavedSearch s = m_saved.at(index);
    QStringList found;
    {
        const QSignalBlocker blocker(m_tagList);
        for (int i = 0; i < m_tagList->count(); ++i) {
            QListWidgetItem* it = m_tagList->item(i);
            const QString name = it->data(Qt::UserRole).toString();
            const bool on = s.include.contains(name, Qt::CaseInsensitive);
            const bool off = !on && s.exclude.contains(name, Qt::CaseInsensitive);
            it->setCheckState(on ? Qt::Checked : Qt::Unchecked);
            it->setData(Qt::UserRole + 2, off);
            updateTagItem(it);
            if (on || off)
                found << name;
        }
    }
    {
        const QSignalBlocker b1(m_mode);
        const int modeIndex = m_mode->findData(s.mode);
        if (modeIndex >= 0)
            m_mode->setCurrentIndex(modeIndex);
    }
    {
        const QSignalBlocker b2(m_nameEdit);
        m_nameEdit->setText(s.nameFilter);
    }
    {
        const QSignalBlocker b3(m_minRating);
        const int ratingIndex = m_minRating->findData(s.minRating);
        m_minRating->setCurrentIndex(ratingIndex >= 0 ? ratingIndex : 0);
    }
    applyTagSearch();
    triggerQuery();
    m_tabs->setCurrentIndex(1);  // results are shown in "Tagged files"

    QStringList missing;
    for (const QString& t : s.include + s.exclude)
        if (!found.contains(t, Qt::CaseInsensitive))
            missing << t;
    if (!missing.isEmpty())
        statusBar()->showMessage(tr("Not available right now (no file has it, or its library is offline): %1")
                                     .arg(missing.join(QStringLiteral(", "))),
                                 8000);
    else
        statusBar()->showMessage(tr("Saved search: %1").arg(s.name), 4000);
}

void MainWindow::renameInSavedSearches(const QStringList& from, const QString& to) {
    auto fix = [&](QStringList& list) {
        QStringList out;
        for (const QString& t : std::as_const(list)) {
            const QString n = (from.contains(t, Qt::CaseInsensitive) && !to.isEmpty()) ? to : t;
            if (from.contains(t, Qt::CaseInsensitive) && to.isEmpty())
                continue;  // deleted tag
            if (!out.contains(n, Qt::CaseInsensitive))
                out << n;
        }
        const bool changed = out != list;
        list = out;
        return changed;
    };
    bool changed = false;
    for (SavedSearch& s : m_saved) {
        changed = fix(s.include) || changed;
        changed = fix(s.exclude) || changed;
    }
    if (changed) {
        storeSavedSearches();
        refreshSavedList();
    }
}

// ---------------------------------------------------------------------------
// tag management
// ---------------------------------------------------------------------------

void MainWindow::showTagManager() {
    TagManagerDialog dlg(m_manager, this);
    connect(&dlg, &TagManagerDialog::renameRequested, this, &MainWindow::renameTags);
    connect(&dlg, &TagManagerDialog::deleteRequested, this, &MainWindow::deleteTags);
    connect(&dlg, &TagManagerDialog::showFilesRequested, this, [this, &dlg](const QString& tag) {
        showFilesWithTag(tag);
        dlg.accept();
    });
    dlg.exec();
}

void MainWindow::renameTags(const QStringList& fromIn, const QString& toIn) {
    const QString to = LibraryDb::normalizeTags({toIn}).value(0);
    QStringList from;
    for (const QString& f : fromIn)
        if (f != to)  // already exactly this name
            from << f;
    if (to.isEmpty() || from.isEmpty())
        return;

    // Undo data, from the tags every file has right now.
    UndoStep step;
    if (from.size() == 1 && from.first().compare(to, Qt::CaseInsensitive) == 0) {
        step.kind = UndoStep::TagRespelled;  // only the spelling changes
        step.from = from.first();
        step.to = to;
    } else {
        step.kind = UndoStep::TagsReplaced;
        const auto& tagged = m_folderModel->tagged();
        for (auto it = tagged.constBegin(); it != tagged.constEnd(); ++it) {
            QStringList had;
            for (const QString& t : it.value().tags)
                if (from.contains(t, Qt::CaseInsensitive) && t.compare(to, Qt::CaseInsensitive) != 0)
                    had << t;
            if (had.isEmpty())
                continue;
            const QString path = QDir::cleanPath(it.value().absPath);
            step.pathTags2.append({path, had});
            if (!it.value().tags.contains(to, Qt::CaseInsensitive))
                step.pathTags.append({path, {to}});
        }
    }
    step.text = from.size() == 1 ? tr("Rename tag \"%1\" to \"%2\"").arg(from.first(), to)
                                 : tr("Merge %n tags into \"%1\"", nullptr, static_cast<int>(from.size())).arg(to);

    QStringList offline;
    for (const QString& f : std::as_const(from))
        offline = m_manager->renameTag(f, to);

    // Keep the tag ticked / excluded under its new name.
    for (int i = 0; i < m_tagList->count(); ++i) {
        QListWidgetItem* it = m_tagList->item(i);
        if (from.contains(it->data(Qt::UserRole).toString(), Qt::CaseInsensitive)) {
            const QSignalBlocker blocker(m_tagList);
            it->setData(Qt::UserRole, to);
        }
    }
    renameInSavedSearches(from, to);
    pushUndo(step);
    statusBar()->showMessage(step.text, 5000);
    if (!offline.isEmpty())
        QMessageBox::information(this, tr("Tags"),
                                 tr("These libraries are not connected and were not changed:\n%1\n\n"
                                    "Do the same again when they are connected.")
                                     .arg(offline.join(QStringLiteral(", "))));
}

void MainWindow::setTagColorFor(const QString& name, const QString& color) {
    QString previous;
    for (const TagInfo& t : m_manager->mergedTags())
        if (t.name.compare(name, Qt::CaseInsensitive) == 0)
            previous = t.color;
    if (previous.compare(color, Qt::CaseInsensitive) == 0)
        return;

    UndoStep step;
    step.kind = UndoStep::TagColor;
    step.from = name;
    step.to = previous;  // what undo puts back
    step.text = color.isEmpty() ? tr("Remove color of \"%1\"").arg(name)
                                : tr("Change color of \"%1\"").arg(name);
    const QStringList offline = m_manager->setTagColor(name, color);
    pushUndo(step);
    statusBar()->showMessage(step.text, 5000);
    if (!offline.isEmpty())
        QMessageBox::information(this, tr("Tags"),
                                 tr("These libraries are not connected and were not changed:\n%1\n\n"
                                    "Do the same again when they are connected.")
                                     .arg(offline.join(QStringLiteral(", "))));
}

void MainWindow::deleteTags(const QStringList& names) {
    if (names.isEmpty())
        return;
    UndoStep step;
    step.kind = UndoStep::TagsRemoved;
    step.text = names.size() == 1 ? tr("Delete tag \"%1\"").arg(names.first())
                                  : tr("Delete %n tags", nullptr, static_cast<int>(names.size()));
    const auto& tagged = m_folderModel->tagged();
    for (auto it = tagged.constBegin(); it != tagged.constEnd(); ++it) {
        QStringList had;
        for (const QString& t : it.value().tags)
            if (names.contains(t, Qt::CaseInsensitive))
                had << t;
        if (!had.isEmpty())
            step.pathTags.append({QDir::cleanPath(it.value().absPath), had});
    }
    QStringList offline;
    for (const QString& n : names)
        offline = m_manager->deleteTag(n);
    renameInSavedSearches(names, QString());
    if (!step.pathTags.isEmpty())
        pushUndo(step);
    statusBar()->showMessage(step.text, 5000);
    if (!offline.isEmpty())
        QMessageBox::information(this, tr("Tags"),
                                 tr("These libraries are not connected and were not changed:\n%1\n\n"
                                    "Do the same again when they are connected.")
                                     .arg(offline.join(QStringLiteral(", "))));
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
        out << m_model->at(idx.row());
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
    dlg.setTagColors(colorMapOf(m_manager->mergedTags()));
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
    sel.removeIf([](const FileRecord& r) { return r.id == 0 || r.tags.isEmpty(); });

    TagPickDialog dlg(tr("Remove tags"), tr("Remove the checked tags from %1 file(s):").arg(sel.size()),
                      present, false, this);
    dlg.setTagColors(colorMapOf(m_manager->mergedTags()));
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
    // Not in any library, or only rated / with a note.
    sel.removeIf([](const FileRecord& r) { return r.id == 0 || r.tags.isEmpty(); });
    if (sel.isEmpty()) {
        QMessageBox::information(this, tr("Remove all tags"),
                                 folders ? tr("No file in the selected folder(s) or their subfolders "
                                              "has tags, so there is nothing to remove.")
                                         : tr("The selected file(s) have no tags, so there is "
                                              "nothing to remove."));
        return;
    }
    // The files on disk are not touched; a rating or note stays.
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
    m_manager->removeTagsByPath(step.pathTags);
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
    QString path;
    if (m_tabs->currentIndex() == 0) {  // Browse folder: folders too
        const QModelIndex cur = m_folderView->currentIndex();
        const QStringList sel = selectedBrowsePaths();
        if (cur.isValid() && m_folderView->selectionModel()->isRowSelected(cur.row(), QModelIndex()))
            path = m_folderModel->entryAt(m_folderProxy->mapToSource(cur).row()).absPath;
        else if (!sel.isEmpty())
            path = sel.first();
    } else {
        const QList<FileRecord> sel = selectedTaggedRecords();
        if (!sel.isEmpty())
            path = sel.first().absPath;
    }
    if (!path.isEmpty())
        platform::showInFileManager(path);
}

void MainWindow::copyCurrentPath() {
    // Every selected item, one path per line (Browse folder: folders too).
    QStringList lines;
    if (m_tabs->currentIndex() == 0) {
        for (const QString& p : selectedBrowsePaths())
            lines << QDir::toNativeSeparators(p);
    } else {
        for (const FileRecord& r : selectedTaggedRecords())
            lines << QDir::toNativeSeparators(r.absPath);
    }
    if (lines.isEmpty())
        return;
    QApplication::clipboard()->setText(lines.join(QLatin1Char('\n')));
    statusBar()->showMessage(tr("%n path(s) copied", nullptr, static_cast<int>(lines.size())), 3000);
}

// The paths of the selection, or of every result. Missing files are left out.
QStringList MainWindow::resultPaths(bool allResults) const {
    QStringList out;
    if (allResults) {
        for (int i = 0; i < m_model->rowCount(); ++i) {
            const FileRecord& r = m_model->at(i);
            if (!r.missing)
                out << QDir::cleanPath(r.absPath);
        }
    } else {
        for (const FileRecord& r : selectedTaggedRecords())
            if (!r.missing)
                out << QDir::cleanPath(r.absPath);
    }
    return out;
}

void MainWindow::copyResultPaths(bool allResults) {
    QStringList lines;
    for (const QString& p : resultPaths(allResults))
        lines << QDir::toNativeSeparators(p);
    if (lines.isEmpty()) {
        statusBar()->showMessage(tr("No files to copy the paths of."), 4000);
        return;
    }
    QApplication::clipboard()->setText(lines.join(QLatin1Char('\n')));
    statusBar()->showMessage(tr("%n path(s) copied", nullptr, static_cast<int>(lines.size())), 4000);
}

void MainWindow::copyResultsToFolder(bool allResults) {
    const QStringList paths = resultPaths(allResults);
    if (paths.isEmpty()) {
        statusBar()->showMessage(tr("No files to copy."), 4000);
        return;
    }
    const QString dir = QFileDialog::getExistingDirectory(
        this, tr("Copy %n file(s) to folder", nullptr, static_cast<int>(paths.size())));
    if (!dir.isEmpty())
        runFileOp(platform::FileOp::Copy, paths, dir);  // same as Copy in the Browse tab
}

void MainWindow::zipResults(bool allResults) {
    const QStringList paths = resultPaths(allResults);
    if (paths.isEmpty()) {
        statusBar()->showMessage(tr("No files to zip."), 4000);
        return;
    }
    // Suggest the checked tag(s) as the name.
    QString base = checkedTags().join(QLatin1Char('-'));
    if (base.isEmpty())
        base = tr("tagged-files");
    base.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|]")), QStringLiteral("_"));
    QString zip = QFileDialog::getSaveFileName(this, tr("Save zip file"),
                                               QDir::homePath() + QLatin1Char('/') + base + QStringLiteral(".zip"),
                                               tr("Zip archives (*.zip)"));
    if (zip.isEmpty())
        return;
    if (!zip.endsWith(QStringLiteral(".zip"), Qt::CaseInsensitive))
        zip += QStringLiteral(".zip");
    zipFiles(paths, zip);
}

// Writes the archive on a helper thread while a progress window shows the count.
void MainWindow::zipFiles(const QStringList& paths, const QString& zipPath) {
    std::atomic<bool> stop{false};
    std::atomic<bool> finished{false};
    std::atomic<int> done{0};
    ZipResult result;

    QThread* worker = QThread::create([&] {
        result = writeZip(zipPath, paths, &stop, &done);
        finished = true;
    });

    QProgressDialog dlg(tr("Zipping files…"), tr("Cancel"), 0, static_cast<int>(paths.size()), this);
    dlg.setWindowTitle(tr("Zip files"));
    dlg.setWindowModality(Qt::WindowModal);
    dlg.setMinimumDuration(400);  // small zips finish without a window flashing up
    dlg.setAutoClose(false);
    dlg.setAutoReset(false);

    QEventLoop loop;
    QTimer poll;
    poll.setInterval(100);
    connect(&poll, &QTimer::timeout, &loop, [&] {
        dlg.setValue(done.load());
        if (dlg.wasCanceled())
            stop = true;
        if (finished)
            loop.quit();
    });
    poll.start();
    worker->start();
    loop.exec();
    worker->wait();
    delete worker;
    dlg.close();

    if (!result.error.isEmpty()) {
        QMessageBox::warning(this, tr("Zip files"), result.error);
        return;
    }
    if (result.cancelled) {
        statusBar()->showMessage(tr("Zip cancelled. No file was written."), 5000);
        return;
    }
    statusBar()->showMessage(tr("Zipped %n file(s) to %1", nullptr, result.added)
                                 .arg(QDir::toNativeSeparators(zipPath)),
                             8000);
    if (!result.skipped.isEmpty()) {
        QStringList shown = result.skipped.mid(0, 15);
        if (result.skipped.size() > 15)
            shown << tr("…and %n more", nullptr, static_cast<int>(result.skipped.size()) - 15);
        QMessageBox::information(
            this, tr("Zip files"),
            tr("%n file(s) were left out of the zip:\n\n%1", nullptr,
               static_cast<int>(result.skipped.size()))
                .arg(shown.join(QLatin1Char('\n'))));
    }
}

void MainWindow::showContextMenu(const QPoint& pos) {
    const QModelIndex clicked = m_view->indexAt(pos);
    if (!clicked.isValid())
        return;
    if (!m_view->selectionModel()->isRowSelected(clicked.row(), QModelIndex()))
        m_view->selectionModel()->select(clicked, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);

    const int selected = static_cast<int>(m_view->selectionModel()->selectedRows().size());
    const int results = m_model->rowCount();
    QMenu menu(this);
    menu.addAction(tr("Open"), this, &MainWindow::openCurrent);
    menu.addAction(tr("Show in Explorer"), this, &MainWindow::showCurrentInExplorer);
    menu.addSeparator();
    menu.addAction(selected > 1 ? tr("Copy %n path(s)", nullptr, selected) : tr("Copy path"), this,
                   &MainWindow::copyCurrentPath);
    menu.addAction(tr("Copy paths of all %n result(s)", nullptr, results), this,
                   [this] { copyResultPaths(true); });
    menu.addSeparator();
    menu.addAction(tr("Copy %n selected file(s) to folder…", nullptr, selected), this,
                   [this] { copyResultsToFolder(false); });
    menu.addAction(tr("Copy all %n result(s) to folder…", nullptr, results), this,
                   [this] { copyResultsToFolder(true); });
    menu.addAction(tr("Zip %n selected file(s)…", nullptr, selected), this, [this] { zipResults(false); });
    menu.addAction(tr("Zip all %n result(s)…", nullptr, results), this, [this] { zipResults(true); });
    menu.addSeparator();
    menu.addAction(tr("Add tags…"), this, &MainWindow::tagSelected);
    menu.addAction(tr("Remove tags…"), this, &MainWindow::untagSelected);
    menu.addAction(tr("Remove all tags"), this, &MainWindow::removeSelectedFromLibrary);
    menu.addSeparator();
    addRatingMenu(&menu, false);
    menu.addAction(tr("Edit note…"), this, &MainWindow::editNoteOfSelected);
    menu.exec(m_view->viewport()->mapToGlobal(pos));
}

// ---------------------------------------------------------------------------
// drag & drop from Explorer
// ---------------------------------------------------------------------------

void MainWindow::changeEvent(QEvent* event) {
    QMainWindow::changeEvent(event);
    // Back from Explorer: files may have been moved or renamed there. The
    // manager limits this to once every couple of minutes.
    if (event->type() == QEvent::ActivationChange && isActiveWindow())
        m_manager->maintainSoon();
}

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
    m_browseFilter = new QComboBox(page);
    m_browseFilter->addItem(tr("All files"), static_cast<int>(TagFilter::All));
    m_browseFilter->addItem(tr("Untagged only"), static_cast<int>(TagFilter::Untagged));
    m_browseFilter->addItem(tr("Tagged only"), static_cast<int>(TagFilter::Tagged));
    m_browseFilter->setToolTip(tr("Untagged only: work through a folder until every file has tags. "
                                  "Folders are always shown."));
    bar->addWidget(m_browseFilter);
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
    m_folderProxy = new FolderFilterProxy(this);
    m_folderProxy->setSourceModel(m_folderModel);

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
    m_folderView->setColumnWidth(FolderModel::Rating, 70);
    m_folderView->setColumnWidth(FolderModel::Size, 90);
    m_folderView->setColumnWidth(FolderModel::Modified, 130);
    applySelectionStyle(m_folderView);
    m_folderView->setItemDelegateForColumn(FolderModel::Name, new RenameDelegate(m_folderView));
    m_folderView->setItemDelegateForColumn(FolderModel::Tags, new TagChipDelegate(m_folderView));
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

    // Tag filter, remembered between runs. Changing it hides rows; nothing is re-read.
    const int savedFilter = appSettings().value(QStringLiteral("browse/tagFilter"), 0).toInt();
    m_browseFilter->setCurrentIndex(qBound(0, savedFilter, m_browseFilter->count() - 1));
    m_folderProxy->setTagFilter(static_cast<TagFilter>(m_browseFilter->currentData().toInt()));
    connect(m_browseFilter, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        const auto filter = static_cast<TagFilter>(m_browseFilter->currentData().toInt());
        m_folderProxy->setTagFilter(filter);
        appSettings().setValue(QStringLiteral("browse/tagFilter"), static_cast<int>(filter));
    });

    connect(up, &QPushButton::clicked, this, &MainWindow::goUp);
    connect(browse, &QPushButton::clicked, this, &MainWindow::chooseFolder);
    connect(refresh, &QPushButton::clicked, m_folderModel, &FolderModel::refresh);
    connect(m_folderModel, &FolderModel::folderReady, this, &MainWindow::onFolderReady);
    m_listingTimer = new QTimer(this);
    m_listingTimer->setSingleShot(true);
    m_listingTimer->setInterval(300);
    connect(m_listingTimer, &QTimer::timeout, this, [this] { statusBar()->showMessage(m_listingText); });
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
    if (p.isEmpty()) {
        m_pathEdit->setText(QDir::toNativeSeparators(m_folderModel->folder()));
        return;
    }
    // Read on the listing thread; the current listing stays until onFolderReady.
    m_folderModel->setFolder(p);
    m_listingText = tr("Reading %1…").arg(QDir::toNativeSeparators(p));
    m_listingTimer->start();
}

void MainWindow::onFolderReady(const QString& dir, bool ok, bool reread) {
    m_listingTimer->stop();
    if (statusBar()->currentMessage() == m_listingText)
        statusBar()->clearMessage();
    const QStringList select = std::exchange(m_selectAfterListing, QStringList());
    if (!ok) {
        const QString home = QDir::cleanPath(QDir::homePath());
        if (m_folderModel->folder().isEmpty() && dir.compare(home, Qt::CaseInsensitive) != 0) {
            navigateTo(home);  // the folder of the last run is gone
            return;
        }
        statusBar()->showMessage(tr("Folder not found: %1").arg(QDir::toNativeSeparators(dir)), 5000);
        m_pathEdit->setText(QDir::toNativeSeparators(m_folderModel->folder()));
        return;
    }
    if (!reread) {  // another folder (a refresh keeps the selection and scroll position)
        m_pathEdit->setText(QDir::toNativeSeparators(dir));
        appSettings().setValue(QStringLiteral("browse/lastDir"), dir);
        m_folderView->scrollToTop();
    }
    if (!select.isEmpty())
        selectBrowsePaths(select);
    onSelectionChanged();
}

void MainWindow::goUp() {
    const QString from = m_folderModel->folder();
    QDir d(from);
    if (d.cdUp()) {
        m_selectAfterListing = {from};  // like Explorer: the folder we came from
        navigateTo(d.absolutePath());
    }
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
    if (folders == 0) {
        menu.addSeparator();
        addRatingMenu(&menu, false);
        menu.addAction(tr("Edit note…"), this, &MainWindow::editNoteOfSelected);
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

void MainWindow::selectBrowsePaths(const QStringList& paths) {
    QSet<QString> keys;
    for (const QString& p : paths)
        keys.insert(FolderModel::keyFor(p));
    QItemSelection sel;
    QModelIndex first;
    for (int row = 0; row < m_folderModel->rowCount(); ++row) {
        if (!keys.contains(m_folderModel->entryAt(row).key))
            continue;
        const QModelIndex idx = m_folderProxy->mapFromSource(m_folderModel->index(row, FolderModel::Name));
        if (!idx.isValid())
            continue;  // hidden by the Untagged / Tagged filter
        sel.select(idx, idx);
        if (!first.isValid() || idx.row() < first.row())
            first = idx;
    }
    if (!first.isValid())
        return;
    QItemSelectionModel* sm = m_folderView->selectionModel();
    sm->setCurrentIndex(first, QItemSelectionModel::NoUpdate);
    sm->select(sel, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    m_folderView->scrollTo(first);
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
    const QList<FileMeta> metaBefore =
        op == platform::FileOp::Recycle ? m_manager->metaUnder(sources) : QList<FileMeta>();

    m_preview->releaseFile();  // a document preview may hold the file open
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
        for (const FileMeta& m : metaBefore)
            for (const QString& d : std::as_const(res.deleted))
                if (pathIsUnder(m.path, d)) {
                    step.metas.append(m);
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
    // Select what arrived in the folder shown (pasted, copied or renamed items),
    // once the listing has been read again.
    const QString shown = m_folderModel->folder();
    QStringList arrived;
    for (const auto& pr : std::as_const(res.done)) {
        const QString to = QDir::cleanPath(pr.second);
        if (parentPath(to).compare(shown, Qt::CaseInsensitive) == 0)
            arrived << to;
    }
    m_selectAfterListing = arrived;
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
    m_preview->releaseFile();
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
        QList<FileMeta> metas;
        for (const FileMeta& m : step.metas)
            for (const QString& r : std::as_const(restored))
                if (pathIsUnder(m.path, r)) {
                    metas.append(m);
                    break;
                }
        if (!metas.isEmpty())
            m_manager->restoreMeta(metas);
        error = res.error;
        break;
    }
    case UndoStep::TagsAdded:
        m_manager->removeTagsByPath(step.pathTags);
        break;
    case UndoStep::TagsRemoved:
        m_manager->restoreTags(step.pathTags);
        break;
    case UndoStep::TagsReplaced:
        // Take the new tag off the files that did not have it, then give the old
        // tags back (both run in order on each library's thread).
        m_manager->removeTagsByPath(step.pathTags);
        m_manager->restoreTags(step.pathTags2);
        break;
    case UndoStep::TagColor:
        m_manager->setTagColor(step.from, step.to);
        break;
    case UndoStep::MetaChanged:
        m_manager->restoreMeta(step.metas);
        break;
    case UndoStep::TagRespelled: {
        m_manager->renameTag(step.to, step.from);
        for (int i = 0; i < m_tagList->count(); ++i) {
            QListWidgetItem* it = m_tagList->item(i);
            if (it->data(Qt::UserRole).toString().compare(step.to, Qt::CaseInsensitive) == 0) {
                const QSignalBlocker blocker(m_tagList);
                it->setData(Qt::UserRole, step.from);
            }
        }
        renameInSavedSearches({step.to}, step.from);
        break;
    }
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
        // Windows does not ask before using the Recycle Bin, but only Undo here
        // brings the tags back, so warn when tagged files are involved.
        const int tagged = taggedCountUnder(paths);
        if (tagged > 0 &&
            QMessageBox::question(this, tr("Delete"),
                                  tr("%n tagged file(s) will be moved to the Recycle Bin and their "
                                     "tags removed.\n\nEdit > Undo (Ctrl+Z) brings the files back "
                                     "with their tags. Restoring them from the Recycle Bin in "
                                     "Explorer does not bring the tags back.\n\nContinue?",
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
        map.insert(lowerCase(r.absPath), r);  // = FolderModel::keyFor: library paths are clean
    m_folderModel->setTagged(std::move(map));
    m_folderProxy->refilter();  // the untagged / tagged filter depends on this set
    onSelectionChanged();       // refresh the preview's tag list
}

// ---------------------------------------------------------------------------
// files from outside: command line, Explorer "Send to", a second start
// ---------------------------------------------------------------------------

void MainWindow::handleExternalPaths(const QStringList& paths) {
    if (isMinimized())
        showNormal();
    show();
    raise();
    activateWindow();
    for (const QString& p : paths)
        if (QFileInfo::exists(p))
            m_externalPaths << QDir::cleanPath(QFileInfo(p).absoluteFilePath());
    if (!m_externalPaths.isEmpty())
        QTimer::singleShot(0, this, &MainWindow::processExternalPaths);
}

void MainWindow::processExternalPaths() {
    if (m_externalPaths.isEmpty())
        return;
    if (QApplication::activeModalWidget()) {
        // A dialog is open (maybe the previous "Send to"): come back when it is closed.
        QTimer::singleShot(500, this, &MainWindow::processExternalPaths);
        return;
    }
    QStringList files, dirs;
    const QStringList paths = std::exchange(m_externalPaths, QStringList());
    for (const QString& p : paths)
        (QFileInfo(p).isDir() ? dirs : files) << p;
    files.removeDuplicates();
    dirs.removeDuplicates();
    if (expandFolders(&files, dirs))
        tagPaths(files);
}

QString MainWindow::sendToShortcut() const {
    const QString dir = platform::sendToFolder();
    return dir.isEmpty() ? QString() : dir + QStringLiteral("/Tag Navigator.lnk");
}

void MainWindow::setSendToEntry(bool on) {
    const QString link = sendToShortcut();
    if (on) {
        QString err;
        if (!platform::createShortcut(link, QCoreApplication::applicationFilePath(),
                                      tr("Add tags with Tag Navigator"), &err)) {
            QMessageBox::warning(this, tr("Send to"), err);
            return;
        }
        QMessageBox::information(
            this, tr("Send to"),
            tr("Done. In Explorer, right-click files or folders and choose Send to > Tag Navigator "
               "to add tags to them.\n(Windows 11: choose \"Show more options\" first.)\n\n"
               "If you move this program to another folder, open it once from there so the entry "
               "follows."));
    } else if (QFileInfo::exists(link) && !QFile::remove(link)) {
        QMessageBox::warning(this, tr("Send to"), tr("Could not remove %1").arg(QDir::toNativeSeparators(link)));
    }
}

// ---------------------------------------------------------------------------
// ratings and notes
// ---------------------------------------------------------------------------

QList<FileMeta> MainWindow::metaSnapshot(const QStringList& files) const {
    QHash<QString, FileMeta> known;
    for (const FileMeta& m : m_manager->metaUnder(files))
        known.insert(m.path.toLower(), m);
    QList<FileMeta> out;
    for (const QString& f : files) {
        const QString path = QDir::cleanPath(f);
        out.append(known.value(path.toLower(), FileMeta{path, 0, QString()}));
    }
    return out;
}

void MainWindow::setRatingFor(const QStringList& filesIn, int rating) {
    QStringList files;
    for (const QString& f : filesIn)
        files << QDir::cleanPath(f);
    if (files.isEmpty())
        return;
    UndoStep step;
    step.kind = UndoStep::MetaChanged;
    step.text = rating > 0 ? tr("Rate %n file(s)", nullptr, static_cast<int>(files.size()))
                           : tr("Clear rating of %n file(s)", nullptr, static_cast<int>(files.size()));
    step.metas = metaSnapshot(files);
    QString err;
    if (!m_manager->setRating(files, rating, &err)) {
        QMessageBox::warning(this, tr("Rating"), err);
        return;
    }
    pushUndo(step);
    statusBar()->showMessage(rating > 0 ? tr("Rated %1").arg(QString(rating, QChar(0x2605)))
                                        : tr("Rating cleared"),
                             3000);
}

void MainWindow::setNoteFor(const QStringList& filesIn, const QString& note) {
    QStringList files;
    for (const QString& f : filesIn)
        files << QDir::cleanPath(f);
    if (files.isEmpty())
        return;
    UndoStep step;
    step.kind = UndoStep::MetaChanged;
    step.text = tr("Edit note of %n file(s)", nullptr, static_cast<int>(files.size()));
    step.metas = metaSnapshot(files);
    QString err;
    if (!m_manager->setNote(files, note, &err)) {
        QMessageBox::warning(this, tr("Note"), err);
        return;
    }
    pushUndo(step);
    statusBar()->showMessage(note.trimmed().isEmpty() ? tr("Note removed") : tr("Note saved"), 3000);
}

void MainWindow::rateSelected(int rating) {
    QStringList files, dirs;
    splitSelection(&files, &dirs);
    if (files.isEmpty()) {
        statusBar()->showMessage(dirs.isEmpty() ? tr("Select one or more files first.")
                                                : tr("Folders cannot be rated, only files."),
                                 4000);
        return;
    }
    setRatingFor(files, rating);
}

void MainWindow::editNoteOfSelected() {
    QStringList files, dirs;
    splitSelection(&files, &dirs);
    if (files.isEmpty()) {
        statusBar()->showMessage(dirs.isEmpty() ? tr("Select one or more files first.")
                                                : tr("Folders cannot have notes, only files."),
                                 4000);
        return;
    }
    m_preview->flushNote();
    const QList<FileMeta> before = metaSnapshot(files);
    // Start from the common note, if all files share one.
    QString current = before.first().note;
    for (const FileMeta& m : before)
        if (m.note != current)
            current.clear();
    bool ok = false;
    const QString note = QInputDialog::getMultiLineText(
        this, tr("Note"),
        files.size() == 1 ? tr("Note for %1 (empty removes it):").arg(QFileInfo(files.first()).fileName())
                          : tr("Note for %n files (replaces their notes; empty removes them):", nullptr,
                               static_cast<int>(files.size())),
        current, &ok);
    if (ok)
        setNoteFor(files, note);
}

void MainWindow::addRatingMenu(QMenu* menu, bool shortcuts) {
    QMenu* sub = menu->addMenu(tr("&Rating"));
    for (int i = 5; i >= 0; --i) {
        const QKeySequence key(Qt::CTRL | static_cast<Qt::Key>(Qt::Key_0 + i));
        QString text = i > 0 ? QString(i, QChar(0x2605)) : tr("Clear rating");
        if (!shortcuts)
            text += QLatin1Char('\t') + key.toString(QKeySequence::NativeText);
        QAction* a = sub->addAction(text, this, [this, i] { rateSelected(i); });
        if (shortcuts)
            a->setShortcut(key);
    }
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
