#pragma once

#include "core/Types.h"

#include <QMainWindow>

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QSortFilterProxyModel;
class QTableView;
class QTimer;

namespace tagnav {

class FileTableModel;
class LibraryManager;
class PreviewPane;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(LibraryManager* manager, QWidget* parent = nullptr);

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private slots:
    void onResults(const QList<tagnav::FileRecord>& rows);
    void onTags(const QList<tagnav::TagInfo>& tags);
    void onMessage(const QString& text);
    void triggerQuery();
    void applyTagSearch();
    void clearTagSelection();

    void addFiles();
    void addFolder();
    void tagSelected();
    void untagSelected();
    void removeSelectedFromLibrary();
    void openCurrent();
    void showCurrentInExplorer();
    void copyCurrentPath();
    void showContextMenu(const QPoint& pos);
    void onSelectionChanged();

    void showLibraries();
    void checkFiles();
    void relinkMissing();
    void exportTags();
    void importTags();
    void about();

private:
    void buildUi();
    void buildMenus();
    void tagPaths(const QStringList& paths);
    QStringList checkedTags() const;
    QList<FileRecord> selectedRecords() const;
    void openRecord(const FileRecord& rec);
    void updateStatus();

    LibraryManager* m_manager;
    FileTableModel* m_model;
    QSortFilterProxyModel* m_proxy;
    QTableView* m_view;
    QListWidget* m_tagList;
    QLineEdit* m_tagSearch;
    QLineEdit* m_nameEdit;
    QComboBox* m_mode;
    PreviewPane* m_preview;
    QLabel* m_libStatus;
    QTimer* m_nameTimer;
    int m_tagCount = 0;
};

}  // namespace tagnav
