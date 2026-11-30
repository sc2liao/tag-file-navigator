#include "LibraryDialog.h"

#include "core/LibraryManager.h"
#include "core/platform.h"

#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

namespace tagnav {

namespace {
enum Col { ColEnabled, ColName, ColStatus, ColCovers, ColPath, ColCount };
}

LibraryDialog::LibraryDialog(LibraryManager* manager, QWidget* parent)
    : QDialog(parent), m_manager(manager) {
    setWindowTitle(tr("Libraries"));
    resize(820, 340);

    m_tree = new QTreeWidget(this);
    m_tree->setColumnCount(ColCount);
    m_tree->setHeaderLabels(
        {tr("Use"), tr("Name"), tr("Status"), tr("Files covered"), tr("Database file")});
    m_tree->setRootIsDecorated(false);
    m_tree->header()->setSectionResizeMode(ColPath, QHeaderView::Stretch);
    connect(m_tree, &QTreeWidget::itemChanged, this, &LibraryDialog::onItemChanged);
    connect(m_tree, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem*, int col) {
        if (col == ColName)
            renameSelected();
        else if (col == ColPath)
            showSelectedInExplorer();
    });

    auto* add = new QPushButton(tr("Add existing…"), this);
    auto* create = new QPushButton(tr("Create new…"), this);
    auto* rename = new QPushButton(tr("Rename…"), this);
    auto* retry = new QPushButton(tr("Retry connect"), this);
    auto* remove = new QPushButton(tr("Remove from list"), this);
    auto* reveal = new QPushButton(tr("Show in Explorer"), this);
    reveal->setToolTip(tr("Open the folder that contains the selected library's database file"));
    auto* close = new QPushButton(tr("Close"), this);
    connect(add, &QPushButton::clicked, this, &LibraryDialog::addExisting);
    connect(create, &QPushButton::clicked, this, &LibraryDialog::createNew);
    connect(rename, &QPushButton::clicked, this, &LibraryDialog::renameSelected);
    connect(retry, &QPushButton::clicked, this, &LibraryDialog::retrySelected);
    connect(remove, &QPushButton::clicked, this, &LibraryDialog::removeSelected);
    connect(reveal, &QPushButton::clicked, this, &LibraryDialog::showSelectedInExplorer);
    connect(close, &QPushButton::clicked, this, &QDialog::accept);

    auto* buttons = new QHBoxLayout;
    buttons->addWidget(add);
    buttons->addWidget(create);
    buttons->addWidget(rename);
    buttons->addWidget(retry);
    buttons->addWidget(remove);
    buttons->addWidget(reveal);
    buttons->addStretch(1);
    buttons->addWidget(close);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(m_tree, 1);

    const QString backupDir = QDir::toNativeSeparators(m_manager->backupDir());
    auto* backups = new QLabel(
        tr("Automatic backups of the local library (readable JSON copy, updated after each change): "
           "<a href=\"open\">%1</a>")
            .arg(backupDir.toHtmlEscaped()),
        this);
    backups->setWordWrap(true);
    backups->setTextInteractionFlags(Qt::TextBrowserInteraction);
    connect(backups, &QLabel::linkActivated, this, [this] {
        QDir().mkpath(m_manager->backupDir());
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_manager->backupDir()));
    });
    layout->addWidget(backups);
    layout->addLayout(buttons);

    connect(m_manager, &LibraryManager::librariesChanged, this, &LibraryDialog::refresh);
    refresh();
}

Library* LibraryDialog::selectedLibrary() const {
    const QTreeWidgetItem* item = m_tree->currentItem();
    return item ? m_manager->findById(item->data(0, Qt::UserRole).toString()) : nullptr;
}

void LibraryDialog::refresh() {
    m_refreshing = true;
    const QString keep = m_tree->currentItem() ? m_tree->currentItem()->data(0, Qt::UserRole).toString()
                                               : QString();
    m_tree->clear();
    for (Library* lib : m_manager->libraries()) {
        auto* item = new QTreeWidgetItem(m_tree);
        item->setData(0, Qt::UserRole, lib->id());
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(ColEnabled, lib->enabled() ? Qt::Checked : Qt::Unchecked);
        item->setText(ColName, lib->name());
        item->setText(ColStatus, Library::stateName(lib->state()));
        item->setText(ColPath, QDir::toNativeSeparators(lib->dbPath()));
        item->setToolTip(ColPath, tr("Double-click to show in Explorer"));
        if (!lib->root().isEmpty())
            item->setText(ColCovers, tr("Everything on drive %1").arg(QDir::toNativeSeparators(lib->root())));
        else if (lib == m_manager->localLibrary())
            item->setText(ColCovers, tr("Files on this computer (not on a library drive)"));
        else
            item->setText(ColCovers, tr("Files on this computer (absolute paths)"));
        if (!lib->lastError().isEmpty())
            item->setToolTip(ColStatus, lib->lastError());
        if (lib->state() != Library::State::Online)
            for (int c = 0; c < ColCount; ++c)
                item->setForeground(c, Qt::gray);
        if (lib->id() == keep)
            m_tree->setCurrentItem(item);
    }
    m_refreshing = false;
}

void LibraryDialog::onItemChanged(QTreeWidgetItem* item, int column) {
    if (m_refreshing || column != ColEnabled)
        return;
    if (Library* lib = m_manager->findById(item->data(0, Qt::UserRole).toString())) {
        lib->setEnabled(item->checkState(ColEnabled) == Qt::Checked);
        m_manager->saveSettings();
        m_manager->reload();
    }
}

void LibraryDialog::addExisting() {
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Open library database"), QString(),
        tr("Tag libraries (*.db);;All files (*)"));
    if (path.isEmpty())
        return;
    const QString base = QFileInfo(path).completeBaseName();
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Library name"), tr("Display name:"),
                                               QLineEdit::Normal, base, &ok);
    if (!ok)
        return;
    QString err;
    if (!m_manager->addLibrary(path, name, false, &err))
        QMessageBox::warning(this, tr("Cannot add library"), err);
}

void LibraryDialog::createNew() {
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Create library database"), QStringLiteral("tags.db"),
        tr("Tag libraries (*.db)"));
    if (path.isEmpty())
        return;
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Library name"), tr("Display name:"),
                                               QLineEdit::Normal, QFileInfo(path).completeBaseName(),
                                               &ok);
    if (!ok)
        return;
    QString err;
    if (!m_manager->addLibrary(path, name, true, &err))
        QMessageBox::warning(this, tr("Cannot create library"), err);
}

void LibraryDialog::removeSelected() {
    Library* lib = selectedLibrary();
    if (!lib)
        return;
    if (lib == m_manager->localLibrary()) {
        QMessageBox::information(this, tr("Libraries"), tr("The local library cannot be removed."));
        return;
    }
    const auto answer = QMessageBox::question(
        this, tr("Remove library"),
        tr("Remove \"%1\" from the list?\nThe database file and your files are not deleted.")
            .arg(lib->name()));
    if (answer == QMessageBox::Yes)
        m_manager->removeLibrary(lib);
}

void LibraryDialog::renameSelected() {
    Library* lib = selectedLibrary();
    if (!lib)
        return;
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Rename library"), tr("Display name:"),
                                               QLineEdit::Normal, lib->name(), &ok);
    if (!ok || name.trimmed().isEmpty())
        return;
    lib->setName(name.trimmed());
    m_manager->saveSettings();
    m_manager->reload();
    refresh();
}

void LibraryDialog::showSelectedInExplorer() {
    Library* lib = selectedLibrary();
    if (!lib)
        return;
    if (!QFileInfo::exists(lib->dbPath())) {
        QMessageBox::information(
            this, tr("Libraries"),
            tr("The database file is not reachable right now (drive not connected?):\n%1")
                .arg(QDir::toNativeSeparators(lib->dbPath())));
        return;
    }
    platform::showInFileManager(lib->dbPath());
}

void LibraryDialog::retrySelected() {
    if (Library* lib = selectedLibrary())
        lib->connectDb(true);
}

}  // namespace tagnav
