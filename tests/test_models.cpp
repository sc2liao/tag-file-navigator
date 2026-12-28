// Tests of the window's table models: sorting of the "Tagged files" table and the
// "Browse folder" listing (read on a helper thread, refreshed in place).
// Runs on Qt's "offscreen" platform (set by CTest), so no window is shown.
#include "ui/FileTableModel.h"
#include "ui/FolderModel.h"

#include <QDir>
#include <QFile>
#include <QItemSelectionModel>
#include <QSignalSpy>
#include <QTableView>
#include <QTemporaryDir>
#include <QtTest>

using namespace tagnav;

namespace {

FileRecord record(qint64 id, const QString& absPath, qint64 size) {
    FileRecord r;
    r.id = id;
    r.libraryId = QStringLiteral("lib");
    r.absPath = absPath;
    r.name = absPath.section(QLatin1Char('/'), -1);
    r.size = size;
    return r;
}

// The Name column of every row, top to bottom.
QStringList names(const QAbstractItemModel& m) {
    QStringList out;
    for (int i = 0; i < m.rowCount(); ++i)
        out << m.index(i, 0).data().toString();
    return out;
}

bool touch(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write("x") == 1;
}

constexpr auto kSelectRow = QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows;

}  // namespace

class TestModels : public QObject {
    Q_OBJECT
private slots:
    void fileTableSortsNaturally();
    void fileTableSortKeepsSelection();
    void folderListingSortedAndRefreshedInPlace();
    void folderNewestRequestWins();
    void folderMissingKeepsListing();
    void folderTagFilterAndSummary();
};

void TestModels::fileTableSortsNaturally() {
    FileTableModel model;
    model.sort(FileTableModel::Name, Qt::AscendingOrder);
    model.setRows({record(1, QStringLiteral("C:/x/file10.txt"), 5),
                   record(2, QStringLiteral("C:/x/File2.txt"), 30),
                   record(3, QStringLiteral("C:/y/file1.txt"), 20)});
    // Numbers by value ("2" before "10"), case ignored.
    QCOMPARE(names(model), (QStringList{QStringLiteral("file1.txt"), QStringLiteral("File2.txt"),
                                        QStringLiteral("file10.txt")}));
    model.sort(FileTableModel::Size, Qt::DescendingOrder);
    QCOMPARE(names(model), (QStringList{QStringLiteral("File2.txt"), QStringLiteral("file1.txt"),
                                        QStringLiteral("file10.txt")}));
    QCOMPARE(model.index(0, FileTableModel::Folder).data().toString(),
             QDir::toNativeSeparators(QStringLiteral("C:/x")));
    // New rows come in sorted the same way.
    model.setRows({record(4, QStringLiteral("C:/z/a.txt"), 1), record(5, QStringLiteral("C:/z/b.txt"), 99)});
    QCOMPARE(names(model), (QStringList{QStringLiteral("b.txt"), QStringLiteral("a.txt")}));
}

void TestModels::fileTableSortKeepsSelection() {
    FileTableModel model;
    QTableView view;
    view.setModel(&model);
    view.setSelectionBehavior(QAbstractItemView::SelectRows);
    view.setSortingEnabled(true);
    view.sortByColumn(FileTableModel::Name, Qt::AscendingOrder);
    model.setRows({record(1, QStringLiteral("C:/a/c.txt"), 3), record(2, QStringLiteral("C:/a/a.txt"), 1),
                   record(3, QStringLiteral("C:/a/b.txt"), 2)});
    QCOMPARE(model.at(2).name, QStringLiteral("c.txt"));
    view.selectionModel()->setCurrentIndex(model.index(2, 0), kSelectRow);

    view.sortByColumn(FileTableModel::Size, Qt::DescendingOrder);  // c.txt is the biggest
    const QModelIndexList sel = view.selectionModel()->selectedRows();
    QCOMPARE(sel.size(), 1);
    QCOMPARE(sel.first().row(), 0);
    QCOMPARE(model.at(0).name, QStringLiteral("c.txt"));
    QCOMPARE(view.currentIndex().row(), 0);
}

void TestModels::folderListingSortedAndRefreshedInPlace() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dir = QDir::cleanPath(tmp.path());
    for (const char* name : {"a10.txt", "a2.txt", "B1.txt"})
        QVERIFY(touch(dir + QLatin1Char('/') + QLatin1String(name)));
    QVERIFY(QDir(dir).mkdir(QStringLiteral("sub")));
    QVERIFY(QDir(dir).mkdir(QStringLiteral(".tagnav")));  // the database folder: never listed

    FolderModel model;
    FolderFilterProxy proxy;
    proxy.setSourceModel(&model);
    QTableView view;
    view.setModel(&proxy);
    view.setSelectionBehavior(QAbstractItemView::SelectRows);
    view.setSelectionMode(QAbstractItemView::ExtendedSelection);
    view.setSortingEnabled(true);
    view.sortByColumn(FolderModel::Name, Qt::AscendingOrder);

    QSignalSpy ready(&model, &FolderModel::folderReady);
    model.setFolder(dir);
    QVERIFY(ready.wait(5000));
    QCOMPARE(ready.first().at(1).toBool(), true);   // ok
    QCOMPARE(ready.first().at(2).toBool(), false);  // another folder, not a refresh
    // Folders first, then natural order without case.
    QCOMPARE(names(proxy), (QStringList{QStringLiteral("sub"), QStringLiteral("a2.txt"),
                                        QStringLiteral("a10.txt"), QStringLiteral("B1.txt")}));

    view.selectionModel()->setCurrentIndex(proxy.index(2, 0), kSelectRow);  // a10.txt
    QVERIFY(touch(dir + QStringLiteral("/a3.txt")));
    QVERIFY(QFile::remove(dir + QStringLiteral("/B1.txt")));
    ready.clear();
    model.refresh();
    QVERIFY(ready.wait(5000));
    QCOMPARE(ready.first().at(2).toBool(), true);  // read again, updated in place
    QCOMPARE(names(proxy), (QStringList{QStringLiteral("sub"), QStringLiteral("a2.txt"),
                                        QStringLiteral("a3.txt"), QStringLiteral("a10.txt")}));
    // The selection and the current row stayed on the same file.
    const QModelIndexList sel = view.selectionModel()->selectedRows();
    QCOMPARE(sel.size(), 1);
    QCOMPARE(sel.first().data().toString(), QStringLiteral("a10.txt"));
    QCOMPARE(view.currentIndex().siblingAtColumn(0).data().toString(), QStringLiteral("a10.txt"));

    // Size: folders first (they have no size), then small to big.
    QVERIFY(touch(dir + QStringLiteral("/a2.txt")));
    {
        QFile big(dir + QStringLiteral("/a3.txt"));
        QVERIFY(big.open(QIODevice::WriteOnly));
        QCOMPARE(big.write(QByteArray(100, 'x')), qint64(100));
    }
    ready.clear();
    model.refresh();
    QVERIFY(ready.wait(5000));
    view.sortByColumn(FolderModel::Size, Qt::AscendingOrder);
    QCOMPARE(names(proxy).first(), QStringLiteral("sub"));
    QCOMPARE(names(proxy).last(), QStringLiteral("a3.txt"));
}

void TestModels::folderNewestRequestWins() {
    QTemporaryDir a, b;
    QVERIFY(a.isValid() && b.isValid());
    QVERIFY(touch(a.path() + QStringLiteral("/x.txt")));
    QVERIFY(touch(b.path() + QStringLiteral("/y.txt")));

    FolderModel model;
    QSignalSpy ready(&model, &FolderModel::folderReady);
    model.setFolder(a.path());
    model.setFolder(b.path());  // replaces the first request
    QVERIFY(ready.wait(5000));
    QTest::qWait(200);  // a late answer for the first folder would arrive here
    QCOMPARE(ready.size(), 1);
    QCOMPARE(ready.first().at(0).toString(), QDir::cleanPath(b.path()));
    QCOMPARE(model.rowCount(), 1);
    QCOMPARE(model.entryAt(0).name, QStringLiteral("y.txt"));
}

void TestModels::folderMissingKeepsListing() {
    QTemporaryDir a;
    QVERIFY(a.isValid());
    QVERIFY(touch(a.path() + QStringLiteral("/x.txt")));

    FolderModel model;
    QSignalSpy ready(&model, &FolderModel::folderReady);
    model.setFolder(a.path());
    QVERIFY(ready.wait(5000));

    ready.clear();
    model.setFolder(a.path() + QStringLiteral("/does-not-exist"));
    QVERIFY(ready.wait(5000));
    QCOMPARE(ready.first().at(1).toBool(), false);
    QCOMPARE(model.folder(), QDir::cleanPath(a.path()));
    QCOMPARE(model.rowCount(), 1);

    // refresh() reads the folder shown, not the missing one.
    ready.clear();
    model.refresh();
    QVERIFY(ready.wait(5000));
    QCOMPARE(ready.first().at(1).toBool(), true);
    QCOMPARE(ready.first().at(2).toBool(), true);
}

void TestModels::folderTagFilterAndSummary() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dir = QDir::cleanPath(tmp.path());
    QVERIFY(touch(dir + QStringLiteral("/tagged.txt")));
    QVERIFY(touch(dir + QStringLiteral("/plain.txt")));
    QVERIFY(QDir(dir).mkdir(QStringLiteral("sub")));

    FolderModel model;
    FolderFilterProxy proxy;
    proxy.setSourceModel(&model);
    proxy.sort(FolderModel::Name, Qt::AscendingOrder);
    QSignalSpy ready(&model, &FolderModel::folderReady);
    model.setFolder(dir);
    QVERIFY(ready.wait(5000));

    QHash<QString, FileRecord> tagged;
    FileRecord file = record(1, dir + QStringLiteral("/tagged.txt"), 1);
    file.tags = {QStringLiteral("Work")};
    tagged.insert(FolderModel::keyFor(file.absPath), file);
    FileRecord deep = record(2, dir + QStringLiteral("/sub/deep.txt"), 1);  // below the subfolder
    deep.tags = {QStringLiteral("Work")};
    tagged.insert(FolderModel::keyFor(deep.absPath), deep);
    model.setTagged(tagged);

    proxy.setTagFilter(TagFilter::Tagged);  // folders always stay
    QCOMPARE(names(proxy), (QStringList{QStringLiteral("sub"), QStringLiteral("tagged.txt")}));
    proxy.setTagFilter(TagFilter::Untagged);
    QCOMPARE(names(proxy), (QStringList{QStringLiteral("sub"), QStringLiteral("plain.txt")}));

    // The folder's Tags cell sums up the tagged files below it.
    const QModelIndex sub = proxy.index(0, FolderModel::Tags);
    QCOMPARE(sub.data().toString(), QStringLiteral("Work (1)"));
}

QTEST_MAIN(TestModels)
#include "test_models.moc"
