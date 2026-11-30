#include "core/LibraryDb.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QtTest>

using namespace tagnav;

namespace {

QString makeFile(const QString& dir, const QString& relPath, const QByteArray& content) {
    const QString path = QDir::cleanPath(dir + QLatin1Char('/') + relPath);
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return QString();
    f.write(content);
    return path;
}

QStringList names(const QList<FileRecord>& rows) {
    QStringList out;
    for (const FileRecord& r : rows)
        out << r.name;
    out.sort();
    return out;
}

}  // namespace

class TestLibraryDb : public QObject {
    Q_OBJECT

private slots:
    void tagAndQuery();
    void andOrAndNameFilter();
    void untagRemovesOrphans();
    void missingAndRelink();
    void usbRootIsRelative();
    void jsonExport();
    void rejectsForeignDatabase();
    void tagNamesAreCaseInsensitive();
    void relocateKeepsTags();
};

void TestLibraryDb::tagAndQuery() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString a = makeFile(tmp.path(), "a.txt", "aaa");
    const QString b = makeFile(tmp.path(), "b.txt", "bbbb");

    LibraryDb db("t_tagAndQuery");
    QString err;
    QVERIFY2(db.open(tmp.path() + "/lib.db", true, &err), qPrintable(err));
    QVERIFY2(db.addTags({a, b}, {"work", "2026"}, &err), qPrintable(err));

    const QList<TagInfo> tags = db.allTags(&err);
    QCOMPARE(int(tags.size()), 2);
    QCOMPARE(tags.at(0).count, 2);

    const QList<FileRecord> rows = db.query(QueryParams(), &err);
    QCOMPARE(int(rows.size()), 2);
    QCOMPARE(rows.at(0).tags, QStringList({"2026", "work"}));
    QCOMPARE(rows.at(1).size, qint64(4));
}

void TestLibraryDb::andOrAndNameFilter() {
    QTemporaryDir tmp;
    const QString a = makeFile(tmp.path(), "report_a.txt", "1");
    const QString b = makeFile(tmp.path(), "report_b.txt", "2");
    const QString c = makeFile(tmp.path(), "photo_100%.jpg", "3");

    LibraryDb db("t_andOr");
    QString err;
    QVERIFY(db.open(tmp.path() + "/lib.db", true, &err));
    QVERIFY(db.addTags({a}, {"work", "pdf"}, &err));
    QVERIFY(db.addTags({b}, {"work"}, &err));
    QVERIFY(db.addTags({c}, {"holiday"}, &err));

    QueryParams p;
    p.tags = {"work", "pdf"};
    p.mode = MatchMode::All;
    QCOMPARE(names(db.query(p, &err)), QStringList({"report_a.txt"}));

    p.mode = MatchMode::Any;
    QCOMPARE(names(db.query(p, &err)), QStringList({"report_a.txt", "report_b.txt"}));

    p = QueryParams();
    p.tags = {"WORK"};  // case-insensitive
    QCOMPARE(int(db.query(p, &err).size()), 2);

    p = QueryParams();
    p.nameFilter = "100%";  // % must be matched literally
    QCOMPARE(names(db.query(p, &err)), QStringList({"photo_100%.jpg"}));

    p = QueryParams();
    p.tags = {"work"};
    p.nameFilter = "_b";
    QCOMPARE(names(db.query(p, &err)), QStringList({"report_b.txt"}));
}

void TestLibraryDb::untagRemovesOrphans() {
    QTemporaryDir tmp;
    const QString a = makeFile(tmp.path(), "a.txt", "1");

    LibraryDb db("t_untag");
    QString err;
    QVERIFY(db.open(tmp.path() + "/lib.db", true, &err));
    QVERIFY(db.addTags({a}, {"x", "y"}, &err));

    QList<FileRecord> rows = db.query(QueryParams(), &err);
    QCOMPARE(int(rows.size()), 1);
    QVERIFY(db.removeTags({rows.first().id}, {"x"}, &err));
    QCOMPARE(int(db.allTags(&err).size()), 1);  // tag "x" is gone
    QCOMPARE(int(db.query(QueryParams(), &err).size()), 1);

    QVERIFY(db.removeTags({rows.first().id}, {"y"}, &err));
    QCOMPARE(int(db.query(QueryParams(), &err).size()), 0);  // untagged file leaves the library
    QCOMPARE(int(db.allTags(&err).size()), 0);
}

void TestLibraryDb::missingAndRelink() {
    QTemporaryDir tmp;
    const QString orig = makeFile(tmp.path(), "docs/a.txt", "hello");
    makeFile(tmp.path(), "docs/other.txt", "different size content");

    LibraryDb db("t_relink");
    QString err;
    QVERIFY(db.open(tmp.path() + "/lib.db", true, &err));
    QVERIFY(db.addTags({orig}, {"keep"}, &err));
    QCOMPARE(db.checkFiles(&err), 0);

    // Move the file to another folder outside the app.
    QDir().mkpath(tmp.path() + "/moved");
    const QString target = tmp.path() + "/moved/a.txt";
    QVERIFY(QFile::rename(orig, target));

    QCOMPARE(db.checkFiles(&err), 1);
    QList<FileRecord> rows = db.query(QueryParams(), &err);
    QVERIFY(rows.first().missing);

    // Without a search folder a non-USB library cannot guess where to look.
    QCOMPARE(db.relinkMissing({}, &err), -1);

    QCOMPARE(db.relinkMissing({tmp.path() + "/moved"}, &err), 1);
    rows = db.query(QueryParams(), &err);
    QVERIFY(!rows.first().missing);
    QCOMPARE(QDir::cleanPath(rows.first().absPath), QDir::cleanPath(target));
    QCOMPARE(rows.first().tags, QStringList({"keep"}));
}

void TestLibraryDb::usbRootIsRelative() {
    QTemporaryDir tmp;
    const QString dbPath = tmp.path() + "/.tagnav/tags.db";
    QCOMPARE(LibraryDb::rootForDbPath(dbPath), QDir::cleanPath(tmp.path()));
    QCOMPARE(LibraryDb::rootForDbPath(tmp.path() + "/other/tags.db"), QString());

    const QString f = makeFile(tmp.path(), "Projects/report.pdf", "pdf");
    LibraryDb db("t_usb");
    QString err;
    QVERIFY2(db.open(dbPath, true, &err), qPrintable(err));
    QCOMPARE(db.toRel(f), QStringLiteral("Projects/report.pdf"));
    QCOMPARE(db.toAbs("Projects/report.pdf"), QDir::cleanPath(f));
    QVERIFY(db.toRel("/definitely/outside/x.txt").isEmpty());

    QVERIFY(db.addTags({f}, {"usb"}, &err));
    const QList<FileRecord> rows = db.query(QueryParams(), &err);
    QCOMPARE(rows.first().relPath, QStringLiteral("Projects/report.pdf"));
}

void TestLibraryDb::jsonExport() {
    QTemporaryDir tmp;
    const QString a = makeFile(tmp.path(), "a.txt", "1");
    const QString b = makeFile(tmp.path(), "b.txt", "22");

    QString err;
    LibraryDb src("t_json_src");
    QVERIFY(src.open(tmp.path() + "/src.db", true, &err));
    QVERIFY(src.addTags({a}, {"one", "two"}, &err));
    QVERIFY(src.addTags({b}, {"two"}, &err));
    const QJsonObject doc = src.exportJson("Test", &err);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(doc.value("files").toArray().size()), 2);

    const QJsonArray files = doc.value("files").toArray();
    QStringList tagsOfA;
    for (const QJsonValue& v : files)
        if (v.toObject().value("path").toString().endsWith("a.txt"))
            tagsOfA = v.toObject().value("tags").toVariant().toStringList();
    tagsOfA.sort();
    QCOMPARE(tagsOfA, QStringList({"one", "two"}));
    QCOMPARE(doc.value("format").toString(), QStringLiteral("tagnav-export"));
}

void TestLibraryDb::rejectsForeignDatabase() {
    QTemporaryDir tmp;
    const QString path = tmp.path() + "/foreign.db";
    {
        QSqlDatabase d = QSqlDatabase::addDatabase("QSQLITE", "t_foreign_setup");
        d.setDatabaseName(path);
        QVERIFY(d.open());
        QSqlQuery q(d);
        QVERIFY(q.exec("CREATE TABLE something(x INTEGER)"));
        d.close();
    }
    QSqlDatabase::removeDatabase("t_foreign_setup");

    QString err;
    QVERIFY(!LibraryDb::validate(path, &err));
    QVERIFY(!err.isEmpty());
    QVERIFY(!LibraryDb::validate(tmp.path() + "/does_not_exist.db", &err));

    // The foreign file must not have been modified by our attempt to open it.
    {
        QSqlDatabase d = QSqlDatabase::addDatabase("QSQLITE", "t_foreign_check");
        d.setDatabaseName(path);
        QVERIFY(d.open());
        QSqlQuery q(d);
        QVERIFY(q.exec("SELECT name FROM sqlite_master WHERE type='table'"));
        QStringList tables;
        while (q.next())
            tables << q.value(0).toString();
        QCOMPARE(tables, QStringList({"something"}));
        d.close();
    }
    QSqlDatabase::removeDatabase("t_foreign_check");
}

void TestLibraryDb::tagNamesAreCaseInsensitive() {
    QCOMPARE(LibraryDb::normalizeTags({" Work ", "work", "", "  ", "Home  Office"}),
             QStringList({"Work", "Home Office"}));
}

void TestLibraryDb::relocateKeepsTags() {
    QTemporaryDir tmp;
    const QString dbPath = tmp.path() + "/.tagnav/tags.db";
    const QString a = makeFile(tmp.path(), "in/a.txt", "aaa");
    const QString b = makeFile(tmp.path(), "in/b.txt", "bbbb");

    LibraryDb db("t_relocate");
    QString err;
    QVERIFY2(db.open(dbPath, true, &err), qPrintable(err));
    QVERIFY(db.addTags({a}, {"alpha"}, &err));
    QVERIFY(db.addTags({b}, {"beta"}, &err));
    QList<FileRecord> rows = db.query(QueryParams(), &err);
    QCOMPARE(int(rows.size()), 2);
    const qint64 idA = rows.at(0).name == "a.txt" ? rows.at(0).id : rows.at(1).id;

    // Rename a.txt -> moved/c.txt on disk, then relocate the row.
    QVERIFY(QDir().mkpath(tmp.path() + "/moved"));
    const QString c = tmp.path() + "/moved/c.txt";
    QVERIFY(QFile::rename(a, c));
    QCOMPARE(db.relocate({{idA, c}}, &err), 1);
    QVERIFY(err.isEmpty());

    QueryParams p;
    p.tags = {"alpha"};
    rows = db.query(p, &err);
    QCOMPARE(int(rows.size()), 1);
    QCOMPARE(rows.first().relPath, QStringLiteral("moved/c.txt"));
    QCOMPARE(rows.first().name, QStringLiteral("c.txt"));
    QVERIFY(!rows.first().missing);

    // Overwrite: move c.txt onto b.txt. b's row (and its now unused tag) goes away.
    QVERIFY(QFile::remove(b));
    QVERIFY(QFile::rename(c, b));
    QCOMPARE(db.relocate({{idA, b}}, &err), 1);
    rows = db.query(QueryParams(), &err);
    QCOMPARE(int(rows.size()), 1);
    QCOMPARE(rows.first().relPath, QStringLiteral("in/b.txt"));
    QCOMPARE(rows.first().tags, QStringList({"alpha"}));
    QCOMPARE(int(db.allTags(&err).size()), 1);

    // A target outside the library root is skipped, not stored.
    QCOMPARE(db.relocate({{idA, "/definitely/outside/x.txt"}}, &err), 0);
    QCOMPARE(db.query(QueryParams(), &err).first().relPath, QStringLiteral("in/b.txt"));
}

QTEST_GUILESS_MAIN(TestLibraryDb)
#include "test_librarydb.moc"
