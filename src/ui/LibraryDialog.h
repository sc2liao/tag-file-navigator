#pragma once

#include <QDialog>

class QTreeWidget;
class QTreeWidgetItem;

namespace tagnav {

class Library;
class LibraryManager;

// Library Manager: add an existing database, create a new one, enable/disable,
// rename, forget. Shows Online / Offline / Disabled for each library.
class LibraryDialog : public QDialog {
    Q_OBJECT
public:
    explicit LibraryDialog(LibraryManager* manager, QWidget* parent = nullptr);

private slots:
    void refresh();
    void addExisting();
    void createNew();
    void removeSelected();
    void renameSelected();
    void retrySelected();
    void showSelectedInExplorer();
    void onItemChanged(QTreeWidgetItem* item, int column);

private:
    Library* selectedLibrary() const;

    LibraryManager* m_manager;
    QTreeWidget* m_tree;
    bool m_refreshing = false;
};

}  // namespace tagnav
