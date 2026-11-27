#include "LibraryDialog.h"

#include "core/LibraryManager.h"

#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QMessageBox>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace tagnav {

namespace {
enum Col { ColEnabled, ColName, ColStatus, ColPath };
}

LibraryDialog::LibraryDialog(LibraryManager* manager, QWidget* parent)
    : QDialog(parent), m_manager(manager) {
    setWindowTitle(tr("Libraries"));
    resize(820, 340);

    m_tree = new QTreeWidget(this);
    m_tree->setColumnCount(4);
    m_tree->setHeaderLabels({tr("Use"), tr("Name"), tr("Status"), tr("Database file")});
    m_tree->setRootIsDecorated(false);
    m_tree->header()->setSectionResizeMode(ColPath, QHeaderView::Stretch);
    connect(m_tree, &QTreeWidget::itemChanged, this, &LibraryDialog::onItemChanged);
    connect(m_tree, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem*, int col) {
        if (col == ColName)
            renameSelected();
    });

    auto* add = new QPushButton(tr("Add existing…"), this);
    auto* create = new QPushButton(tr("Create new…"), this);
    auto* rename = new QPushButton(tr("Rename…"), this);
    auto* retry = new QPushButton(tr("Retry connect"), this);
    auto* remove = new QPushButton(tr("Remove from list"), this);
    auto* close = new QPushButton(tr("Close"), this);
    connect(add, &QPushButton::clicked, this, &LibraryDialog::addExisting);
    connect(create, &QPushButton::clicked, this, &LibraryDialog::createNew);
    connect(rename, &QPushButton::clicked, this, &LibraryDialog::renameSelected);
    connect(retry, &QPushButton::clicked, this, &LibraryDialog::retrySelected);
    connect(remove, &QPushButton::clicked, this, &LibraryDialog::removeSelected);
    connect(close, &QPushButton::clicked, this, &QDialog::accept);

    auto* buttons = new QHBoxLayout;
    buttons->addWidget(add);
    buttons->addWidget(create);
    buttons->addWidget(rename);
    buttons->addWidget(retry);
    buttons->addWidget(remove);
    buttons->addStretch(1);
    buttons->addWidget(close);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(m_tree, 1);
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
        if (!lib->lastError().isEmpty())
            item->setToolTip(ColStatus, lib->lastError());
        if (lib->state() != Library::State::Online)
            for (int c = 0; c < 4; ++c)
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

void LibraryDialog::retrySelected() {
    if (Library* lib = selectedLibrary())
        lib->connectDb(true);
}

}  // namespace tagnav
