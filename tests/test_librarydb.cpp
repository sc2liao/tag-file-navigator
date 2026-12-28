#include "core/LibraryDb.h"
#include "core/NaturalSort.h"
#include "core/ZipArchive.h"
#include "core/fileops.h"
#include "core/pathutil.h"
#include "core/platform.h"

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
    void excludeTags();
    void renameAndMergeTags();
    void deleteTagEverywhere();
    void autoRelinkFindsMovedFiles();
    void tagColors();
    void migratesVersion1Library();
    void ratingsAndNotes();
    void zipWriterStoresFiles();
    void shortcutPointsToTarget();
    void createRefusesForeignFile();
    void orphansAndNoteZero();
    void checkFilesFolderByFolder();
    void filterIgnoresCaseOfAnyLetter();
    void naturalOrder();
    void pathHelpers();
    void statFileMatchesQFileInfo();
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

void TestLibraryDb::excludeTags() {
    QTemporaryDir tmp;
    const QString a = makeFile(tmp.path(), "a.txt", "1");
    const QString b = makeFile(tmp.path(), "b.txt", "2");
    const QString c = makeFile(tmp.path(), "c.txt", "3");
    LibraryDb db("t_exclude");
    QString err;
    QVERIFY(db.open(tmp.path() + "/lib.db", true, &err));
    QVERIFY(db.addTags({a, b, c}, {"invoice"}, &err));
    QVERIFY(db.addTags({b}, {"paid"}, &err));
    QVERIFY(db.addTags({c}, {"Draft"}, &err));

    QueryParams p;
    p.tags = {"invoice"};
    p.excludeTags = {"PAID"};  // case-insensitive
    QCOMPARE(names(db.query(p, &err)), QStringList({"a.txt", "c.txt"}));

    p.excludeTags = {"paid", "draft"};
    QCOMPARE(names(db.query(p, &err)), QStringList({"a.txt"}));

    // Only exclusions: every tagged file without those tags.
    p = QueryParams();
    p.excludeTags = {"paid"};
    QCOMPARE(names(db.query(p, &err)), QStringList({"a.txt", "c.txt"}));

    // Together with OR and the name filter.
    p = QueryParams();
    p.tags = {"paid", "draft"};
    p.mode = MatchMode::Any;
    p.excludeTags = {"draft"};
    p.nameFilter = "b";
    QCOMPARE(names(db.query(p, &err)), QStringList({"b.txt"}));
    QVERIFY(err.isEmpty());
}

void TestLibraryDb::renameAndMergeTags() {
    QTemporaryDir tmp;
    const QString a = makeFile(tmp.path(), "a.txt", "1");
    const QString b = makeFile(tmp.path(), "b.txt", "2");
    LibraryDb db("t_rename");
    QString err;
    QVERIFY(db.open(tmp.path() + "/lib.db", true, &err));
    QVERIFY(db.addTags({a}, {"invoices", "x"}, &err));
    QVERIFY(db.addTags({b}, {"Invoice"}, &err));

    // Plain rename to a new name.
    QCOMPARE(db.renameTag("x", "  extra  ", &err), 1);
    QueryParams p;
    p.tags = {"extra"};
    QCOMPARE(names(db.query(p, &err)), QStringList({"a.txt"}));

    // Case-only change keeps the tag, new spelling.
    QCOMPARE(db.renameTag("invoice", "INVOICE", &err), 1);
    QStringList tagNames;
    for (const TagInfo& t : db.allTags(&err))
        tagNames << t.name;
    QVERIFY(tagNames.contains("INVOICE"));

    // Merge "invoices" into the existing "INVOICE": one tag with both files.
    QCOMPARE(db.renameTag("invoices", "invoice", &err), 1);
    const QList<TagInfo> tags = db.allTags(&err);
    QCOMPARE(int(tags.size()), 2);  // "extra" and "INVOICE"
    for (const TagInfo& t : tags)
        if (t.name.compare("invoice", Qt::CaseInsensitive) == 0)
            QCOMPARE(t.count, 2);
    p.tags = {"invoice"};
    QCOMPARE(names(db.query(p, &err)), QStringList({"a.txt", "b.txt"}));

    // Merging when a file already has both tags must not fail or duplicate.
    QVERIFY(db.addTags({a}, {"bill"}, &err));
    QCOMPARE(db.renameTag("bill", "invoice", &err), 1);
    QCOMPARE(db.query(p, &err).first().tags, QStringList({"extra", "INVOICE"}));

    // Unknown tag: nothing happens. Empty new name: error.
    QCOMPARE(db.renameTag("nope", "y", &err), 0);
    QCOMPARE(db.renameTag("extra", "  ", &err), -1);
    QVERIFY(!err.isEmpty());
}

void TestLibraryDb::deleteTagEverywhere() {
    QTemporaryDir tmp;
    const QString a = makeFile(tmp.path(), "a.txt", "1");
    const QString b = makeFile(tmp.path(), "b.txt", "2");
    LibraryDb db("t_deltag");
    QString err;
    QVERIFY(db.open(tmp.path() + "/lib.db", true, &err));
    QVERIFY(db.addTags({a, b}, {"old"}, &err));
    QVERIFY(db.addTags({a}, {"keep"}, &err));

    QCOMPARE(db.deleteTag("OLD", &err), 2);
    // b had only "old": it is no longer stored (only tagged files are kept).
    QCOMPARE(names(db.query(QueryParams(), &err)), QStringList({"a.txt"}));
    QCOMPARE(int(db.allTags(&err).size()), 1);
    QCOMPARE(db.deleteTag("old", &err), 0);
}

void TestLibraryDb::autoRelinkFindsMovedFiles() {
    QTemporaryDir tmp;
    const QString a = makeFile(tmp.path(), "docs/a.txt", "alpha");
    const QString b = makeFile(tmp.path(), "docs/b.txt", "bravo!");
    const QString c = makeFile(tmp.path(), "docs/c.txt", "charlie");
    LibraryDb db("t_autorelink");
    QString err;
    QVERIFY(db.open(tmp.path() + "/lib.db", true, &err));
    QVERIFY(db.addTags({a}, {"ta"}, &err));
    QVERIFY(db.addTags({b}, {"tb"}, &err));
    QVERIFY(db.addTags({c}, {"tc"}, &err));

    // Like Explorer: a is moved into a new subfolder, b is renamed in place,
    // c is rewritten by an editor (new file, new id) under another name.
    QVERIFY(QDir().mkpath(tmp.path() + "/docs/sub"));
    QVERIFY(QFile::rename(a, tmp.path() + "/docs/sub/a.txt"));
    QVERIFY(QFile::rename(b, tmp.path() + "/docs/b-renamed.txt"));
    QVERIFY(QFile::copy(c, tmp.path() + "/docs/c-new.txt"));  // keeps the modified time
    QVERIFY(QFile::remove(c));

    int changed = 0;
    QCOMPARE(db.checkFiles(&err, &changed), 3);
    QCOMPARE(changed, 3);
    QCOMPARE(db.autoRelink(&err), 3);
    QVERIFY2(err.isEmpty(), qPrintable(err));

    QHash<QString, QString> byTag;
    for (const FileRecord& r : db.query(QueryParams(), &err)) {
        QVERIFY(!r.missing);
        byTag.insert(r.tags.first(), QDir(tmp.path()).relativeFilePath(r.absPath));
    }
    QCOMPARE(byTag.value("ta"), QStringLiteral("docs/sub/a.txt"));
    QCOMPARE(byTag.value("tb"), QStringLiteral("docs/b-renamed.txt"));
    QCOMPARE(byTag.value("tc"), QStringLiteral("docs/c-new.txt"));

    // Nothing missing any more: the next run does nothing.
    QCOMPARE(db.checkFiles(&err, &changed), 0);
    QCOMPARE(changed, 0);
    QCOMPARE(db.autoRelink(&err), 0);

    // Moved AND renamed outside its old folder: only the NTFS file id can find it
    // (the folder search only looks below the old folder "docs").
    const QString e = makeFile(tmp.path(), "docs/e.txt", "echo");
    QVERIFY(db.addTags({e}, {"te"}, &err));
    QVERIFY(QDir().mkpath(tmp.path() + "/elsewhere"));
    QVERIFY(QFile::rename(e, tmp.path() + "/elsewhere/e-moved.txt"));
    QCOMPARE(db.checkFiles(&err), 1);
#ifdef Q_OS_WIN
    if (platform::fileKey(tmp.path() + "/elsewhere/e-moved.txt").isEmpty())
        QSKIP("temp folder is not on NTFS");
    QCOMPARE(db.autoRelink(&err), 1);
    QueryParams pe;
    pe.tags = {"te"};
    QCOMPARE(db.query(pe, &err).first().name, QStringLiteral("e-moved.txt"));
#else
    QCOMPARE(db.autoRelink(&err), 0);  // no file ids here: stays missing
    QVERIFY(QFile::rename(tmp.path() + "/elsewhere/e-moved.txt", e));
    QCOMPARE(db.checkFiles(&err), 0);
#endif

    // Two look-alike candidates for one renamed file: ambiguous, so not guessed.
    const QString d = makeFile(tmp.path(), "two/d.txt", "same");
    QVERIFY(db.addTags({d}, {"td"}, &err));
    const QString d1 = tmp.path() + "/two/d1.txt", d2 = tmp.path() + "/two/d2.txt";
    QVERIFY(QFile::copy(d, d1));
    QVERIFY(QFile::copy(d, d2));
    QVERIFY(QFile::remove(d));
    QCOMPARE(db.checkFiles(&err), 1);
    QCOMPARE(db.autoRelink(&err), 0);
}

void TestLibraryDb::tagColors() {
    QTemporaryDir tmp;
    const QString a = makeFile(tmp.path(), "a.txt", "1");
    const QString b = makeFile(tmp.path(), "b.txt", "2");
    LibraryDb db("t_colors");
    QString err;
    QVERIFY(db.open(tmp.path() + "/lib.db", true, &err));
    QVERIFY(db.addTags({a}, {"Invoice"}, &err));
    QVERIFY(db.addTags({b}, {"invoices", "bill"}, &err));

    auto colorOf = [&](const QString& name) {
        for (const TagInfo& t : db.allTags(&err))
            if (t.name.compare(name, Qt::CaseInsensitive) == 0)
                return t.color;
        return QStringLiteral("<none>");
    };

    QCOMPARE(colorOf("Invoice"), QString());
    QCOMPARE(db.setTagColor("invoice", "#E53935", &err), 1);  // names are case-insensitive
    QCOMPARE(colorOf("Invoice"), QString("#E53935"));
    QCOMPARE(db.setTagColor("missing", "#000000", &err), 0);  // not in this library
    QCOMPARE(db.setTagColor("bill", "red", &err), -1);        // must be #RRGGBB
    QVERIFY(!err.isEmpty());

    // Renaming keeps the colour.
    QCOMPARE(db.renameTag("Invoice", "Receipt", &err), 1);
    QCOMPARE(colorOf("Receipt"), QString("#E53935"));

    // Merging: the surviving tag keeps its colour; with none, it takes the old one's.
    QCOMPARE(db.setTagColor("bill", "#1E88E5", &err), 1);
    QCOMPARE(db.renameTag("bill", "Receipt", &err), 1);
    QCOMPARE(colorOf("Receipt"), QString("#E53935"));
    QCOMPARE(db.renameTag("invoices", "Paid", &err), 1);
    QCOMPARE(colorOf("Paid"), QString());
    QCOMPARE(db.setTagColor("paid", "", &err), 1);  // "" clears the colour
    QCOMPARE(colorOf("Paid"), QString());
}

void TestLibraryDb::migratesVersion1Library() {
    QTemporaryDir tmp;
    const QString a = makeFile(tmp.path(), "a.txt", "1");
    const QString dbPath = tmp.path() + "/old.db";
    {
        // A library exactly as version 1 of the program wrote it (no tags.color).
        QSqlDatabase d = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), "t_v1_make");
        d.setDatabaseName(dbPath);
        QVERIFY(d.open());
        QSqlQuery q(d);
        const QStringList ddl = {
            "CREATE TABLE meta(key TEXT PRIMARY KEY, value TEXT)",
            "CREATE TABLE files(id INTEGER PRIMARY KEY AUTOINCREMENT, rel_path TEXT NOT NULL UNIQUE "
            "COLLATE NOCASE, name TEXT NOT NULL, size INTEGER NOT NULL DEFAULT 0, mtime INTEGER NOT "
            "NULL DEFAULT 0, file_key TEXT, missing INTEGER NOT NULL DEFAULT 0)",
            "CREATE TABLE tags(id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL UNIQUE "
            "COLLATE NOCASE)",
            "CREATE TABLE file_tags(file_id INTEGER NOT NULL REFERENCES files(id) ON DELETE CASCADE, "
            "tag_id INTEGER NOT NULL REFERENCES tags(id) ON DELETE CASCADE, PRIMARY KEY(file_id, "
            "tag_id)) WITHOUT ROWID",
            "INSERT INTO meta VALUES('app','tagnav')",
            "INSERT INTO meta VALUES('schema_version','1')",
            "INSERT INTO files(rel_path, name) VALUES('a.txt','a.txt')",
            "INSERT INTO tags(name) VALUES('old')",
            "INSERT INTO file_tags VALUES(1,1)",
        };
        for (const QString& sql : ddl)
            QVERIFY2(q.exec(sql), qPrintable(q.lastError().text()));
    }
    QSqlDatabase::removeDatabase(QStringLiteral("t_v1_make"));

    LibraryDb db("t_v1_open");
    QString err;
    QVERIFY2(db.open(dbPath, false, &err), qPrintable(err));
    const QList<TagInfo> tags = db.allTags(&err);
    QCOMPARE(int(tags.size()), 1);
    QCOMPARE(tags.first().name, QString("old"));
    QVERIFY(tags.first().color.isEmpty());
    QCOMPARE(db.setTagColor("old", "#43A047", &err), 1);
    QCOMPARE(db.allTags(&err).first().color, QString("#43A047"));
    QCOMPARE(names(db.query(QueryParams(), &err)), QStringList({"a.txt"}));
    // Version 3 columns were added too.
    QCOMPARE(db.setRating({a}, 4, &err), 1);
    QueryParams rated;
    rated.minRating = 4;
    QCOMPARE(int(db.query(rated, &err).size()), 1);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    db.close();
}

void TestLibraryDb::ratingsAndNotes() {
    QTemporaryDir tmp;
    const QString a = makeFile(tmp.path(), "a.txt", "1");
    const QString b = makeFile(tmp.path(), "b.txt", "22");
    const QString c = makeFile(tmp.path(), "c.txt", "333");
    LibraryDb db("t_meta");
    QString err;
    QVERIFY2(db.open(tmp.path() + "/lib.db", true, &err), qPrintable(err));

    // A rating or note alone keeps an untagged file in the library.
    QCOMPARE(db.setRating({a, b}, 5, &err), 2);
    QCOMPARE(db.setNote({c}, "  invoice for March  ", &err), 1);
    QVERIFY(err.isEmpty());
    QCOMPARE(names(db.query(QueryParams(), &err)), QStringList({"a.txt", "b.txt", "c.txt"}));
    QCOMPARE(db.setRating({a}, 5, &err), 0);   // unchanged
    QCOMPARE(db.setRating({a}, 6, &err), -1);  // out of range
    err.clear();

    QueryParams p;
    p.minRating = 4;
    QCOMPARE(names(db.query(p, &err)), QStringList({"a.txt", "b.txt"}));
    p = QueryParams();
    p.nameFilter = "MARCH";  // the search box also looks in notes
    const QList<FileRecord> found = db.query(p, &err);
    QCOMPARE(names(found), QStringList({"c.txt"}));
    QCOMPARE(found.first().note, QString("invoice for March"));
    QCOMPARE(found.first().rating, 0);

    // Clearing the last thing that kept a file drops the row; tags still keep it.
    QVERIFY(db.addTags({b}, {"keep"}, &err));
    QCOMPARE(db.setRating({a, b}, 0, &err), 2);
    QCOMPARE(db.setNote({c}, "", &err), 1);
    QCOMPARE(names(db.query(QueryParams(), &err)), QStringList({"b.txt"}));
    // Removing the tag of a rated file keeps it.
    QCOMPARE(db.setRating({b}, 2, &err), 1);
    const qint64 idB = db.query(QueryParams(), &err).first().id;
    QVERIFY(db.removeTags({idB}, {"keep"}, &err));
    const QList<FileRecord> left = db.query(QueryParams(), &err);
    QCOMPARE(names(left), QStringList({"b.txt"}));
    QVERIFY(left.first().tags.isEmpty());
    QVERIFY(db.allTags(&err).isEmpty());

    // Outside the library and not existing files are ignored.
    QCOMPARE(db.setRating({tmp.path() + "/nope.txt"}, 3, &err), 0);
    QVERIFY(err.isEmpty());

    const QJsonObject json = db.exportJson("x", &err);
    const QJsonObject f = json.value("files").toArray().first().toObject();
    QCOMPARE(f.value("rating").toInt(), 2);
    db.close();
}

void TestLibraryDb::zipWriterStoresFiles() {
    QTemporaryDir tmp;
    const QString a = makeFile(tmp.path(), "src/a.txt", "hello zip");
    const QString b = makeFile(tmp.path(), "src/sub/a.txt", "second, same name");
    const QString c = makeFile(tmp.path(), "src/empty.bin", "");
    const QString zip = tmp.path() + "/out.zip";

    const ZipResult r = writeZip(zip, {a, b, c, tmp.path() + "/src/missing.txt"});
    QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
    QCOMPARE(r.added, 3);
    QCOMPARE(r.skipped.size(), 1);
    QVERIFY(!QFile::exists(zip + ".part"));

    // Read the archive back with the ZIP structure: end record, central directory, local headers.
    QFile f(zip);
    QVERIFY(f.open(QIODevice::ReadOnly));
    const QByteArray data = f.readAll();
    auto u16 = [&](int at) {
        return quint16(quint8(data[at])) | (quint16(quint8(data[at + 1])) << 8);
    };
    auto u32 = [&](int at) { return quint32(u16(at)) | (quint32(u16(at + 2)) << 16); };
    auto crcOf = [](const QByteArray& bytes) {
        quint32 crc = 0xFFFFFFFFu;
        for (char ch : bytes) {
            crc ^= quint8(ch);
            for (int k = 0; k < 8; ++k)
                crc = (crc & 1) ? (0xEDB88320u ^ (crc >> 1)) : (crc >> 1);
        }
        return ~crc;
    };

    QVERIFY(data.size() > 22);
    const int end = data.size() - 22;
    QCOMPARE(u32(end), 0x06054b50u);
    const int count = u16(end + 10);
    QCOMPARE(count, 3);
    int p = int(u32(end + 16));  // central directory offset

    const QStringList wantNames = {"a.txt", "a (2).txt", "empty.bin"};
    const QList<QByteArray> wantData = {"hello zip", "second, same name", ""};
    for (int i = 0; i < count; ++i) {
        QCOMPARE(u32(p), 0x02014b50u);
        const quint32 crc = u32(p + 16);
        const int size = int(u32(p + 24));
        const int nameLen = u16(p + 28);
        const int localAt = int(u32(p + 42));
        QCOMPARE(QString::fromUtf8(data.mid(p + 46, nameLen)), wantNames.at(i));

        QCOMPARE(u32(localAt), 0x04034b50u);
        QCOMPARE(u32(localAt + 14), crc);
        const int dataAt = localAt + 30 + u16(localAt + 26) + u16(localAt + 28);
        const QByteArray body = data.mid(dataAt, size);
        QCOMPARE(body, wantData.at(i));
        QCOMPARE(crcOf(body), crc);
        p += 46 + nameLen + u16(p + 30) + u16(p + 32);
    }

    // A failed run leaves no archive behind.
    QVERIFY(writeZip(tmp.path() + "/none.zip", {tmp.path() + "/src/missing.txt"}).error.size() > 0);
    QVERIFY(!QFile::exists(tmp.path() + "/none.zip"));
    QVERIFY(!QFile::exists(tmp.path() + "/none.zip.part"));
}

void TestLibraryDb::shortcutPointsToTarget() {
#ifdef Q_OS_WIN
    QTemporaryDir tmp;
    const QString target = makeFile(tmp.path(), "app/program.exe", "x");
    const QString link = tmp.path() + "/Send to entry.lnk";
    QString err;
    QVERIFY2(platform::createShortcut(link, target, "test", &err), qPrintable(err));
    QVERIFY(QFileInfo(link).isShortcut());
    QCOMPARE(QDir::cleanPath(QFileInfo(link).symLinkTarget()).toLower(), QDir::cleanPath(target).toLower());
    QVERIFY(!platform::sendToFolder().isEmpty());
#else
    QSKIP("Windows only");
#endif
}

namespace {

bool makeForeignDb(const QString& path, bool wal, const QString& conn) {
    bool ok = false;
    {
        QSqlDatabase d = QSqlDatabase::addDatabase("QSQLITE", conn);
        d.setDatabaseName(path);
        if (d.open()) {
            QSqlQuery q(d);
            ok = (!wal || (q.exec("PRAGMA journal_mode=WAL") && q.next())) &&
                 q.exec("CREATE TABLE something(x INTEGER)") && q.exec("INSERT INTO something VALUES(1)");
        }
        d.close();
    }
    QSqlDatabase::removeDatabase(conn);
    return ok;
}

// Tables and journal mode of a database file, read without our code.
bool inspectDb(const QString& path, const QString& conn, QStringList* tables, QString* mode) {
    bool ok = false;
    {
        QSqlDatabase d = QSqlDatabase::addDatabase("QSQLITE", conn);
        d.setDatabaseName(path);
        if (d.open()) {
            QSqlQuery q(d);
            if (q.exec("SELECT name FROM sqlite_master WHERE type='table' ORDER BY name")) {
                while (q.next())
                    *tables << q.value(0).toString();
                ok = q.exec("PRAGMA journal_mode") && q.next();
                if (ok)
                    *mode = q.value(0).toString().toLower();
            }
        }
        d.close();
    }
    QSqlDatabase::removeDatabase(conn);
    return ok;
}

qint64 idOf(const QList<FileRecord>& rows, const QString& name) {
    for (const FileRecord& r : rows)
        if (r.name == name)
            return r.id;
    return -1;
}

}  // namespace

void TestLibraryDb::createRefusesForeignFile() {
    QTemporaryDir tmp;
    const QString plain = tmp.path() + "/plain.db";
    const QString wal = tmp.path() + "/wal.db";
    QVERIFY(makeForeignDb(plain, false, "t_mk_plain"));
    QVERIFY(makeForeignDb(wal, true, "t_mk_wal"));

    // "Create library" pointed at another program's database: refused, file untouched.
    QString err;
    LibraryDb db("t_create_foreign");
    QVERIFY(!db.open(plain, true, &err));
    QVERIFY(!err.isEmpty());
    err.clear();
    QVERIFY(!db.open(wal, true, &err));
    QVERIFY(!err.isEmpty());
    QVERIFY(!LibraryDb::validate(wal, &err));

    QStringList tables;
    QString mode;
    QVERIFY(inspectDb(plain, "t_insp_plain", &tables, &mode));
    QCOMPARE(tables, QStringList({"something"}));
    tables.clear();
    QVERIFY(inspectDb(wal, "t_insp_wal", &tables, &mode));
    QCOMPARE(tables, QStringList({"something"}));
    QCOMPARE(mode, QString("wal"));  // the journal mode is stored in the file: not switched

    // An empty file becomes a library; an existing library opens with create=true too.
    const QString empty = tmp.path() + "/empty.db";
    {
        QFile f(empty);
        QVERIFY(f.open(QIODevice::WriteOnly));
    }
    QVERIFY2(db.open(empty, true, &err), qPrintable(err));
    db.close();
    QVERIFY2(db.open(empty, true, &err), qPrintable(err));
    db.close();
}

void TestLibraryDb::orphansAndNoteZero() {
    QTemporaryDir tmp;
    const QString a = makeFile(tmp.path(), "a.txt", "1");
    const QString b = makeFile(tmp.path(), "b.txt", "2");
    const QString c = makeFile(tmp.path(), "c.txt", "3");
    LibraryDb db("t_orphans");
    QString err;
    QVERIFY2(db.open(tmp.path() + "/lib.db", true, &err), qPrintable(err));

    // A note that is just "0" is a note, also for a file not in the library yet.
    QCOMPARE(db.setNote({a}, "0", &err), 1);
    QList<FileRecord> rows = db.query(QueryParams(), &err);
    QCOMPARE(names(rows), QStringList({"a.txt"}));
    QCOMPARE(rows.first().note, QString("0"));

    // Deleting a tag drops only the files left with nothing to keep.
    QVERIFY(db.addTags({a, b, c}, {"gone"}, &err));
    QVERIFY(db.addTags({c}, {"other"}, &err));
    QCOMPARE(db.setRating({b}, 3, &err), 1);
    QCOMPARE(db.deleteTag("gone", &err), 3);
    rows = db.query(QueryParams(), &err);
    QCOMPARE(names(rows), QStringList({"a.txt", "b.txt", "c.txt"}));  // note / rating / other tag

    // Removing the last tag of a file drops the file and the unused tag.
    QVERIFY(db.removeTags({idOf(rows, "c.txt")}, {"other"}, &err));
    rows = db.query(QueryParams(), &err);
    QCOMPARE(names(rows), QStringList({"a.txt", "b.txt"}));
    QVERIFY(db.allTags(&err).isEmpty());

    // Removing a file drops a tag that only it had.
    QVERIFY(db.addTags({a}, {"solo"}, &err));
    QVERIFY(db.removeFiles({idOf(rows, "a.txt")}, &err));
    QVERIFY(db.allTags(&err).isEmpty());
    QCOMPARE(names(db.query(QueryParams(), &err)), QStringList({"b.txt"}));
    QVERIFY(err.isEmpty());
}

void TestLibraryDb::checkFilesFolderByFolder() {
    QTemporaryDir tmp;
    QStringList all;
    for (int i = 0; i < 12; ++i)  // enough files to read the folder as a whole
        all << makeFile(tmp.path(), QString("big/f%1.txt").arg(i), "x");
    makeFile(tmp.path(), "big/untracked.txt", "u");
    const QString one = makeFile(tmp.path(), "small/one.txt", "1");
    const QString two = makeFile(tmp.path(), "small/two.txt", "2");
    all << one << two;
    for (int i = 0; i < 9; ++i)
        all << makeFile(tmp.path(), QString("gone/deep/g%1.txt").arg(i), "g");

    LibraryDb db("t_checkdirs");
    QString err;
    QVERIFY2(db.open(tmp.path() + "/lib.db", true, &err), qPrintable(err));
    QVERIFY(db.addTags(all, {"t"}, &err));
    int changed = -1;
    QCOMPARE(db.checkFiles(&err, &changed), 0);
    QCOMPARE(changed, 0);

    QVERIFY(QFile::remove(all.at(3)));  // read folder: one file gone ...
    {
        QFile f(all.at(5));  // ... and one changed
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("longer");
    }
    QVERIFY(QFile::remove(two));                               // checked file by file
    QVERIFY(QDir(tmp.path() + "/gone").removeRecursively());  // a whole folder tree
    QCOMPARE(db.checkFiles(&err, &changed), 1 + 1 + 9);
    QCOMPARE(changed, 1 + 1 + 1 + 9);
    for (const FileRecord& r : db.query(QueryParams(), &err)) {
        const bool gone = r.name == "f3.txt" || r.name == "two.txt" || r.name.startsWith('g');
        QCOMPARE(r.missing, gone);
        if (r.name == "f5.txt")
            QCOMPARE(r.size, qint64(6));
    }

    makeFile(tmp.path(), "small/two.txt", "2");  // back again
    QCOMPARE(db.checkFiles(&err, &changed), 10);
    QCOMPARE(changed, 1);
    QVERIFY(err.isEmpty());
}

void TestLibraryDb::filterIgnoresCaseOfAnyLetter() {
    // SQLite's NOCASE only knows A-Z; the search must also match other letters.
    QTemporaryDir tmp;
    const QString summer = QString::fromUtf16(u"\u00C9t\u00E9 2026.txt");  // "Ete 2026.txt" with accents
    const QString a = makeFile(tmp.path(), summer, "1");
    const QString b = makeFile(tmp.path(), "other.txt", "2");
    LibraryDb db("t_unicode");
    QString err;
    QVERIFY2(db.open(tmp.path() + "/lib.db", true, &err), qPrintable(err));
    QVERIFY(db.addTags({a}, {QString::fromUtf16(u"\u00C4rger")}, &err));
    QVERIFY(db.addTags({b}, {"x"}, &err));

    QueryParams p;
    p.nameFilter = QString::fromUtf16(u"\u00C9T\u00C9");
    QCOMPARE(names(db.query(p, &err)), QStringList({summer}));
    p = QueryParams();
    p.tags = {QString::fromUtf16(u"\u00E4rger")};
    QCOMPARE(names(db.query(p, &err)), QStringList({summer}));
    p = QueryParams();
    p.excludeTags = {QString::fromUtf16(u"\u00C4RGER")};
    QCOMPARE(names(db.query(p, &err)), QStringList({"other.txt"}));
}

void TestLibraryDb::naturalOrder() {
    QVERIFY(naturalCompare(u"file2", u"file10") < 0);
    QVERIFY(naturalCompare(u"file10", u"file2") > 0);
    QVERIFY(naturalCompare(u"file", u"file1") < 0);
    QVERIFY(naturalCompare(u"a", u"b") < 0);
    QVERIFY(naturalCompare(u"x1y2", u"x1y10") < 0);
    QCOMPARE(naturalCompare(u"same 7", u"same 7"), 0);
    QVERIFY(naturalCompare(u"img1", u"img01") < 0);    // same number: fewer zeros first ...
    QVERIFY(naturalCompare(u"img01b", u"img1c") < 0);  // ... but only if nothing else differs
    QVERIFY(naturalCompare(u"99999999999999999999", u"100000000000000000000") < 0);  // > 64 bits

    QStringList files = {"photo10.jpg", "photo2.jpg", "photo1.jpg", "photo 3.jpg"};
    std::sort(files.begin(), files.end(),
              [](const QString& x, const QString& y) { return naturalCompare(x, y) < 0; });
    QCOMPARE(files, QStringList({"photo 3.jpg", "photo1.jpg", "photo2.jpg", "photo10.jpg"}));

    // The common start is skipped in one go; a number it ends in still counts whole.
    QVERIFY(naturalCompare(u"c:/photos/2024/img12.jpg", u"c:/photos/2024/img123.jpg") < 0);
    QVERIFY(naturalCompare(u"c:/photos/2024/img9.jpg", u"c:/photos/2024/img10.jpg") < 0);
    QVERIFY(naturalCompare(u"c:/photos/2024/img10.jpg", u"c:/photos/2024/img9.jpg") > 0);
    QVERIFY(naturalCompare(u"dir/a001b", u"dir/a01c") < 0);  // same number, then b < c
    QVERIFY(naturalCompare(u"dir/a01b", u"dir/a001b") < 0);  // only the zeros differ
    QVERIFY(naturalCompare(u"x12", u"x12a") < 0);
    QVERIFY(naturalCompare(u"12", u"12") == 0);
    QCOMPARE(naturalCompare(QStringView(), QStringView()), 0);
    QVERIFY(naturalCompare(QStringView(), u"a") < 0);
}

void TestLibraryDb::pathHelpers() {
    QVERIFY(pathIsUnder("C:/a/b.txt", "C:/a"));
    QVERIFY(pathIsUnder("C:/A/b.txt", "c:/a"));
    QVERIFY(pathIsUnder("C:/a", "C:/a"));
    QVERIFY(pathIsUnder("C:/x.txt", "C:/"));
    QVERIFY(!pathIsUnder("C:/ab/c.txt", "C:/a"));
    QCOMPARE(parentPath("C:/a/b.txt"), QString("C:/a"));
    QCOMPARE(parentPath("C:/b.txt"), QString("C:/"));
    QCOMPARE(parentPath("//server/share/f.txt"), QString("//server/share"));
    QCOMPARE(parentPath("/x.txt"), QString("/"));
    QVERIFY(parentPath("x.txt").isEmpty());

    // lowerCase() gives exactly what toLower() gives, also beyond ASCII.
    const QStringList samples = {QString(), "", "c:/already/lower.txt", "C:/Users/Me/Photo 1.JPG",
                                 QString::fromUtf16(u"D:/\u00C9t\u00E9/\u0130stanbul.TXT"),
                                 QString::fromUtf16(u"ABC\u03A3\u039F\u03A6\u0399\u0391"),
                                 "MIXED/\x7F/END"};
    for (const QString& s : samples)
        QCOMPARE(lowerCase(s), s.toLower());
    const QString lower = "no/capitals/here.txt";
    QVERIFY(lowerCase(lower).isSharedWith(lower));  // nothing to change: not copied
}

void TestLibraryDb::statFileMatchesQFileInfo() {
    QTemporaryDir tmp;
    const QString f = makeFile(tmp.path(), "s.txt", "12345");
    platform::FileStat st;
    QVERIFY(platform::statFile(f, true, &st));
    QCOMPARE(st.size, qint64(5));
    QCOMPARE(st.mtime, QFileInfo(f).lastModified().toSecsSinceEpoch());
    if (platform::hasStableFileIds(platform::driveRootOf(f)))
        QCOMPARE(st.key, platform::fileKey(f));
    QVERIFY(platform::statFile(f, false, &st));
    QVERIFY(st.key.isEmpty());
    QVERIFY(!platform::statFile(tmp.path(), true, &st));  // a folder
    QVERIFY(!platform::statFile(tmp.path() + "/nope.txt", true, &st));
}

QTEST_GUILESS_MAIN(TestLibraryDb)
#include "test_librarydb.moc"
