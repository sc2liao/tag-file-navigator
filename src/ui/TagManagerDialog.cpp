#include "TagManagerDialog.h"

#include "TagChips.h"
#include "core/LibraryDb.h"
#include "core/LibraryManager.h"

#include <QAction>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QTableWidget>
#include <QVBoxLayout>

namespace tagnav {

namespace {
enum Col { ColName, ColFiles };

// Numeric sorting for the Files column.
class CountItem : public QTableWidgetItem {
public:
    explicit CountItem(int n) : QTableWidgetItem(QString::number(n)) {
        setData(Qt::UserRole, n);
        setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    }
    bool operator<(const QTableWidgetItem& other) const override {
        return data(Qt::UserRole).toInt() < other.data(Qt::UserRole).toInt();
    }
};
}  // namespace

TagManagerDialog::TagManagerDialog(LibraryManager* manager, QWidget* parent)
    : QDialog(parent), m_manager(manager) {
    setWindowTitle(tr("Manage tags"));
    resize(460, 520);

    m_filter = new QLineEdit(this);
    m_filter->setPlaceholderText(tr("Search tags…"));
    m_filter->setClearButtonEnabled(true);

    m_table = new QTableWidget(0, 2, this);
    m_table->setHorizontalHeaderLabels({tr("Tag"), tr("Files")});
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->verticalHeader()->hide();
    m_table->horizontalHeader()->setSectionResizeMode(ColName, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(ColFiles, QHeaderView::ResizeToContents);
    m_table->setSortingEnabled(true);
    m_table->sortByColumn(ColName, Qt::AscendingOrder);

    m_rename = new QPushButton(tr("Rename…"), this);
    m_merge = new QPushButton(tr("Merge…"), this);
    m_delete = new QPushButton(tr("Delete…"), this);
    m_show = new QPushButton(tr("Show files"), this);
    auto* close = new QPushButton(tr("Close"), this);
    m_rename->setToolTip(tr("Give the tag a new name on every file (F2)"));
    m_merge->setToolTip(tr("Select two or more tags (Ctrl+click) and join them into one"));
    m_delete->setToolTip(tr("Remove the tag from every file (Del)"));
    m_show->setToolTip(tr("List the files with this tag in the main window"));

    auto* buttons = new QVBoxLayout;
    buttons->addWidget(m_rename);
    buttons->addWidget(m_merge);
    buttons->addWidget(m_delete);
    buttons->addSpacing(12);
    buttons->addWidget(m_show);
    buttons->addStretch(1);
    buttons->addWidget(close);

    auto* row = new QHBoxLayout;
    row->addWidget(m_table, 1);
    row->addLayout(buttons);

    auto* hint = new QLabel(
        tr("Changes apply to every connected library. Ctrl+Z in the main window undoes them."), this);
    hint->setWordWrap(true);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(m_filter);
    layout->addLayout(row, 1);
    layout->addWidget(hint);

    connect(m_filter, &QLineEdit::textChanged, this, &TagManagerDialog::applyFilter);
    connect(m_table, &QTableWidget::itemSelectionChanged, this, &TagManagerDialog::updateButtons);
    connect(m_table, &QTableWidget::itemDoubleClicked, this, [this] { renameSelected(); });
    connect(m_rename, &QPushButton::clicked, this, &TagManagerDialog::renameSelected);
    connect(m_merge, &QPushButton::clicked, this, &TagManagerDialog::mergeSelected);
    connect(m_delete, &QPushButton::clicked, this, &TagManagerDialog::deleteSelected);
    connect(m_show, &QPushButton::clicked, this, [this] {
        const QStringList sel = selectedTags();
        if (sel.size() == 1)
            emit showFilesRequested(sel.first());
    });
    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    connect(m_manager, &LibraryManager::tagsChanged, this, &TagManagerDialog::refresh);

    auto* renameKey = new QAction(this);
    renameKey->setShortcut(QKeySequence(Qt::Key_F2));
    connect(renameKey, &QAction::triggered, this, &TagManagerDialog::renameSelected);
    addAction(renameKey);
    auto* deleteKey = new QAction(this);
    deleteKey->setShortcut(QKeySequence(Qt::Key_Delete));
    connect(deleteKey, &QAction::triggered, this, &TagManagerDialog::deleteSelected);
    addAction(deleteKey);

    refresh();
}

void TagManagerDialog::refresh() {
    QSet<QString> keep;
    for (const QString& t : selectedTags())
        keep.insert(t.toLower());

    m_table->setSortingEnabled(false);
    m_table->setRowCount(0);
    const QList<TagInfo> tags = m_manager->mergedTags();
    m_table->setRowCount(static_cast<int>(tags.size()));
    for (int i = 0; i < tags.size(); ++i) {
        auto* name = new QTableWidgetItem(tags.at(i).name);
        name->setIcon(tagchips::swatch(tags.at(i).color));
        m_table->setItem(i, ColName, name);
        m_table->setItem(i, ColFiles, new CountItem(tags.at(i).count));
    }
    m_table->setSortingEnabled(true);

    // One selection for all kept rows: selectRow() would replace it row by row.
    QItemSelection sel;
    for (int i = 0; i < m_table->rowCount(); ++i)
        if (keep.contains(m_table->item(i, ColName)->text().toLower()))
            sel.select(m_table->model()->index(i, ColName), m_table->model()->index(i, ColName));
    m_table->selectionModel()->select(sel, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    applyFilter();
    updateButtons();
}

void TagManagerDialog::applyFilter() {
    const QString needle = m_filter->text().trimmed();
    for (int i = 0; i < m_table->rowCount(); ++i)
        m_table->setRowHidden(
            i, !needle.isEmpty() && !m_table->item(i, ColName)->text().contains(needle, Qt::CaseInsensitive));
}

QStringList TagManagerDialog::selectedTags() const {
    QStringList out;
    for (const QModelIndex& idx : m_table->selectionModel()->selectedRows(ColName))
        if (!m_table->isRowHidden(idx.row()))
            out << m_table->item(idx.row(), ColName)->text();
    return out;
}

QStringList TagManagerDialog::allNames() const {
    QStringList out;
    for (const TagInfo& t : m_manager->mergedTags())
        out << t.name;
    return out;
}

int TagManagerDialog::fileCount(const QStringList& names) const {
    int n = 0;
    for (const TagInfo& t : m_manager->mergedTags())
        if (names.contains(t.name, Qt::CaseInsensitive))
            n += t.count;  // a file with two of the tags counts twice: fine for a warning
    return n;
}

void TagManagerDialog::updateButtons() {
    const int n = static_cast<int>(selectedTags().size());
    m_rename->setEnabled(n == 1);
    m_merge->setEnabled(n >= 2);
    m_delete->setEnabled(n >= 1);
    m_show->setEnabled(n == 1);
}

bool TagManagerDialog::validName(QWidget* parent, const QString& name) {
    static const QRegularExpression sep(QStringLiteral("[,;\\x{FF0C}\\x{3001}]"));
    if (name.contains(sep)) {
        QMessageBox::information(parent, tr("Tag name"),
                                 tr("A tag name cannot contain , or ; (they separate tags when typing)."));
        return false;
    }
    return !name.simplified().isEmpty();
}

bool TagManagerDialog::askRename(QWidget* parent, const QString& from, const QStringList& existing,
                                 QString* to) {
    bool ok = false;
    const QString name = QInputDialog::getText(parent, tr("Rename tag"),
                                               tr("New name for \"%1\":").arg(from), QLineEdit::Normal,
                                               from, &ok)
                             .simplified();
    if (!ok || name == from || !validName(parent, name))
        return false;
    for (const QString& e : existing) {
        if (e.compare(name, Qt::CaseInsensitive) == 0 && e.compare(from, Qt::CaseInsensitive) != 0) {
            if (QMessageBox::question(parent, tr("Merge tags"),
                                      tr("The tag \"%1\" already exists.\n\nMerge \"%2\" into it? Every "
                                         "file with \"%2\" gets \"%1\" instead.")
                                          .arg(e, from)) != QMessageBox::Yes)
                return false;
            *to = e;  // keep the spelling of the existing tag
            return true;
        }
    }
    *to = name;
    return true;
}

bool TagManagerDialog::confirmDelete(QWidget* parent, const QStringList& names, int files) {
    const QString list = names.size() <= 5 ? QStringLiteral("\"%1\"").arg(names.join(QStringLiteral("\", \"")))
                                           : tr("%n tags", nullptr, static_cast<int>(names.size()));
    return QMessageBox::question(
               parent, tr("Delete tags"),
               tr("Remove %1 from every file (%n file(s))?\n\nThe files themselves are not changed. "
                  "Files left with no tag, rating or note are no longer listed. Ctrl+Z brings the "
                  "tags back.",
                  nullptr, files)
                   .arg(list)) == QMessageBox::Yes;
}

void TagManagerDialog::renameSelected() {
    const QStringList sel = selectedTags();
    if (sel.size() != 1)
        return;
    QString to;
    if (askRename(this, sel.first(), allNames(), &to))
        emit renameRequested(sel, to);
}

void TagManagerDialog::mergeSelected() {
    const QStringList sel = selectedTags();
    if (sel.size() < 2)
        return;
    bool ok = false;
    const QString target =
        QInputDialog::getItem(this, tr("Merge tags"),
                              tr("Merge %1 tags into one. Pick one of them or type a new name:").arg(sel.size()),
                              sel, 0, true, &ok)
            .simplified();
    if (!ok || !validName(this, target))
        return;
    QString to = target;
    for (const QString& e : allNames())  // keep the spelling of an existing tag
        if (e.compare(target, Qt::CaseInsensitive) == 0)
            to = e;
    if (QMessageBox::question(this, tr("Merge tags"),
                              tr("Every file with \"%1\" will get the tag \"%2\" instead. Continue?")
                                  .arg(sel.join(QStringLiteral("\", \"")), to)) != QMessageBox::Yes)
        return;
    emit renameRequested(sel, to);
}

void TagManagerDialog::deleteSelected() {
    const QStringList sel = selectedTags();
    if (sel.isEmpty())
        return;
    if (confirmDelete(this, sel, fileCount(sel)))
        emit deleteRequested(sel);
}

}  // namespace tagnav
