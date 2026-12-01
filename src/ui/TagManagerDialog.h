#pragma once

#include <QDialog>
#include <QStringList>

class QLineEdit;
class QPushButton;
class QTableWidget;

namespace tagnav {

class LibraryManager;

// Tag manager: rename, merge, delete tags in every connected library.
// The dialog only asks; the main window does the work (so it can offer undo).
class TagManagerDialog : public QDialog {
    Q_OBJECT
public:
    explicit TagManagerDialog(LibraryManager* manager, QWidget* parent = nullptr);

    // Asks for a new name for `from`. Returns false if cancelled or invalid.
    // Confirms a merge when the name belongs to another existing tag.
    static bool askRename(QWidget* parent, const QString& from, const QStringList& existing,
                          QString* to);
    // Confirms removing the tags from `files` files.
    static bool confirmDelete(QWidget* parent, const QStringList& names, int files);
    // Tag names cannot contain the separators used when typing several tags.
    static bool validName(QWidget* parent, const QString& name);

signals:
    void renameRequested(const QStringList& from, const QString& to);
    void deleteRequested(const QStringList& names);
    void showFilesRequested(const QString& tag);

private:
    void refresh();
    void applyFilter();
    void updateButtons();
    QStringList selectedTags() const;
    int fileCount(const QStringList& names) const;
    QStringList allNames() const;
    void renameSelected();
    void mergeSelected();
    void deleteSelected();

    LibraryManager* m_manager;
    QLineEdit* m_filter;
    QTableWidget* m_table;
    QPushButton* m_rename;
    QPushButton* m_merge;
    QPushButton* m_delete;
    QPushButton* m_show;
};

}  // namespace tagnav
