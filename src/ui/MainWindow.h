#pragma once

#include "core/Types.h"
#include "core/fileops.h"

#include <QMainWindow>
#include <QModelIndex>

class QAction;
class QComboBox;
class QDockWidget;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QMenu;
class QTableView;
class QTabWidget;
class QTimer;

namespace tagnav {

class FileTableModel;
class FolderFilterProxy;
class FolderModel;
class LibraryManager;
class PreviewPane;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(LibraryManager* manager, QWidget* parent = nullptr);

    // Files/folders handed over from outside (command line, Explorer "Send to",
    // a second start of the program): brings the window up and asks for tags.
    void handleExternalPaths(const QStringList& paths);

protected:
    void changeEvent(QEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private slots:
    void onResults(const QList<tagnav::FileRecord>& rows);
    void onTags(const QList<tagnav::TagInfo>& tags);
    void onMessage(const QString& text);
    void onAllFiles(const QList<tagnav::FileRecord>& rows);
    void navigateTo(const QString& path);
    void onFolderReady(const QString& dir, bool ok, bool reread);
    void goUp();
    void chooseFolder();
    void browseOpenItem(const QModelIndex& index);
    void showBrowseContextMenu(const QPoint& pos);
    void browseOpenWith();
    void browseCut();
    void browseCopy();
    void browsePaste();
    void browseRename();
    void browseDelete(bool permanent);
    void browseMoveTo();
    void undo();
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
    void showTagManager();
    void checkFiles();
    void relinkMissing();
    void about();

private:
    void buildUi();
    void buildMenus();
    void tagPaths(const QStringList& paths);
    QStringList checkedTags() const;
    QWidget* buildBrowseTab();
    void createBrowseActions();
    QStringList selectedBrowsePaths() const;  // files and folders
    // Selects these rows of the Browse listing (paths not listed are ignored).
    void selectBrowsePaths(const QStringList& paths);
    int taggedCountUnder(const QStringList& paths) const;
    // Runs a shell file operation, then makes the tags follow and refreshes the listing.
    void runFileOp(platform::FileOp op, const QStringList& sources, const QString& target = {});
    bool anyTagged(const QList<FileRecord>& rows) const;

    // Undo (Ctrl+Z) for file operations and tag edits made in this app.
    struct UndoStep {
        enum Kind { FileMove, FileCopy, Recycle, TagsAdded, TagsRemoved, TagsReplaced, TagRespelled,
                    TagColor, MetaChanged };
        Kind kind = FileMove;
        QString text;                                // e.g. "Move 3 item(s)"
        QList<QPair<QString, QString>> pairs;        // FileMove / FileCopy: (old, new)
        QStringList paths;                           // Recycle: deleted paths
        QList<QPair<QString, QStringList>> pathTags; // tags to put back (Recycle, TagsRemoved)
                                                     // or take off (TagsAdded, TagsReplaced)
        QList<QPair<QString, QStringList>> pathTags2;// TagsReplaced: tags to put back afterwards
        QString from, to;                            // TagRespelled: case-only rename;
                                                     // TagColor: tag name, previous colour
        QList<FileMeta> metas;                       // ratings/notes to put back (MetaChanged, Recycle)
    };
    // Ratings and notes, with undo.
    void setRatingFor(const QStringList& files, int rating);
    void setNoteFor(const QStringList& files, const QString& note);
    void rateSelected(int rating);
    void editNoteOfSelected();
    // shortcuts: real Ctrl+0..5 shortcuts (menu bar); otherwise only shown as a hint.
    void addRatingMenu(QMenu* menu, bool shortcuts);
    QList<FileMeta> metaSnapshot(const QStringList& files) const;
    // Tag list: tick = must have, "excluded" = must NOT have (right-click).
    QStringList excludedTags() const;
    void setTagExcluded(QListWidgetItem* item, bool excluded);
    QListWidgetItem* tagItem(const QString& name) const;  // by name, nullptr if gone
    void updateTagItem(QListWidgetItem* item);
    void showTagListMenu(const QPoint& pos);
    void showFilesWithTag(const QString& tag);

    // Tag management (the work behind the Manage tags window), with undo.
    void renameTags(const QStringList& from, const QString& to);
    void deleteTags(const QStringList& names);
    void setTagColorFor(const QString& name, const QString& color);
    void applyTagColors(const QList<tagnav::TagInfo>& tags);

    // Tagged files: act on the selection or on every result.
    QStringList resultPaths(bool allResults) const;
    void copyResultPaths(bool allResults);
    void copyResultsToFolder(bool allResults);
    void zipResults(bool allResults);
    void zipFiles(const QStringList& paths, const QString& zipPath);

    // Saved searches (per computer, in the settings file).
    struct SavedSearch {
        QString name;
        QStringList include, exclude;
        int mode = 0;  // MatchMode
        QString nameFilter;
        int minRating = 0;
    };
    void loadSavedSearches();
    void storeSavedSearches();
    void refreshSavedList();
    void saveCurrentSearch();
    void deleteSavedSearch();
    void applySavedSearch(int index);
    QString describe(const SavedSearch& s) const;
    void renameInSavedSearches(const QStringList& from, const QString& to);

    // Explorer "Send to" entry (a shortcut to this program).
    QString sendToShortcut() const;
    void setSendToEntry(bool on);
    void processExternalPaths();

    void pushUndo(const UndoStep& step);
    void updateUndoAction();
    QList<FileRecord> selectedRecords() const;        // of the visible tab
    QList<FileRecord> selectedTaggedRecords() const;  // of the "Tagged files" tab
    // Selected files and folders of the visible tab (Tagged files tab: files only).
    void splitSelection(QStringList* files, QStringList* dirs) const;
    // Selected files plus every tagged file below the selected folders.
    QList<FileRecord> selectedRecordsDeep(int* folderCount = nullptr) const;
    // All files below the folders (background thread, progress window with Cancel).
    QStringList collectFiles(const QStringList& dirs, bool* cancelled);
    bool expandFolders(QStringList* files, const QStringList& dirs);
    void onBusyChanged(bool busy);
    void openRecord(const FileRecord& rec);
    void updateStatus();

    LibraryManager* m_manager;
    FileTableModel* m_model;  // sorts itself: no proxy in between
    QTableView* m_view;
    QListWidget* m_tagList;
    QListWidget* m_savedList = nullptr;
    QList<SavedSearch> m_saved;
    QLineEdit* m_tagSearch;
    QLineEdit* m_nameEdit;
    QComboBox* m_mode;
    QComboBox* m_minRating = nullptr;
    PreviewPane* m_preview;
    QLabel* m_libStatus;
    QWidget* m_busyWidget = nullptr;  // "Saving tags..." indicator in the status bar
    QTimer* m_busyTimer = nullptr;
    QTimer* m_nameTimer;
    QTabWidget* m_tabs = nullptr;
    FolderModel* m_folderModel = nullptr;
    FolderFilterProxy* m_folderProxy = nullptr;
    QComboBox* m_browseFilter = nullptr;  // All / Untagged only / Tagged only
    QTableView* m_folderView = nullptr;
    QLineEdit* m_pathEdit = nullptr;
    QStringList m_selectAfterListing;  // Browse rows to select once the folder is read
    QTimer* m_listingTimer = nullptr;  // "Reading folder..." if it takes a while
    QString m_listingText;
    QAction* m_actOpen = nullptr;
    QAction* m_actOpenWith = nullptr;
    QAction* m_actCut = nullptr;
    QAction* m_actCopy = nullptr;
    QAction* m_actPaste = nullptr;
    QAction* m_actRename = nullptr;
    QAction* m_actDelete = nullptr;
    QAction* m_actDeleteForever = nullptr;
    QAction* m_actMoveTo = nullptr;
    QDockWidget* m_tagDock = nullptr;
    QDockWidget* m_previewDock = nullptr;
    QAction* m_actUndo = nullptr;
    QList<UndoStep> m_undo;
    QStringList m_externalPaths;  // waiting until no dialog is open
    QStringList m_clipPaths;  // Browse tab clipboard (internal, so tags can follow)
    bool m_clipCut = false;
    int m_tagCount = 0;
};

}  // namespace tagnav
