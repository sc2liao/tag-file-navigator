#include "ZipArchive.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QList>
#include <QSet>

#include <array>

namespace tagnav {

namespace {

constexpr quint32 kLocalSig = 0x04034b50;
constexpr quint32 kCentralSig = 0x02014b50;
constexpr quint32 kEndSig = 0x06054b50;
constexpr quint16 kVersion = 20;       // 2.0: stored entries, no zip64
constexpr quint16 kUtf8Flag = 0x0800;  // file names are UTF-8
constexpr qint64 kMax32 = 0xFFFFFFFFLL;
constexpr int kMaxEntries = 0xFFFF;
constexpr int kChunk = 1 << 20;

const std::array<quint32, 256>& crcTable() {
    static const std::array<quint32, 256> table = [] {
        std::array<quint32, 256> t{};
        for (quint32 i = 0; i < 256; ++i) {
            quint32 c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            t[i] = c;
        }
        return t;
    }();
    return table;
}

void updateCrc(quint32& crc, const char* data, qint64 n) {
    const auto& t = crcTable();
    for (qint64 i = 0; i < n; ++i)
        crc = t[(crc ^ static_cast<quint8>(data[i])) & 0xFF] ^ (crc >> 8);
}

void put16(QByteArray& b, quint16 v) {
    b.append(static_cast<char>(v & 0xFF));
    b.append(static_cast<char>(v >> 8));
}

void put32(QByteArray& b, quint32 v) {
    put16(b, static_cast<quint16>(v & 0xFFFF));
    put16(b, static_cast<quint16>(v >> 16));
}

// MS-DOS date and time as used by ZIP (2-second resolution, years from 1980).
void dosDateTime(const QDateTime& dt, quint16* date, quint16* time) {
    const QDateTime t = dt.isValid() ? dt : QDateTime::currentDateTime();
    const int year = qMax(1980, t.date().year()) - 1980;
    *date = static_cast<quint16>((year << 9) | (t.date().month() << 5) | t.date().day());
    *time = static_cast<quint16>((t.time().hour() << 11) | (t.time().minute() << 5) |
                                 (t.time().second() / 2));
}

// "a.txt", then "a (2).txt", "a (3).txt"... for names already used (case-insensitive).
QString uniqueName(const QString& name, QSet<QString>& used) {
    const QFileInfo fi(name);
    const QString base = fi.completeBaseName();
    const QString suffix = fi.suffix();
    QString candidate = name;
    for (int n = 2; used.contains(candidate.toLower()); ++n) {
        candidate = suffix.isEmpty() ? QStringLiteral("%1 (%2)").arg(base).arg(n)
                                     : QStringLiteral("%1 (%2).%3").arg(base).arg(n).arg(suffix);
    }
    used.insert(candidate.toLower());
    return candidate;
}

struct Entry {
    QByteArray name;  // UTF-8
    quint32 crc = 0;
    quint32 size = 0;
    quint16 date = 0;
    quint16 time = 0;
    quint32 offset = 0;  // local header position
};

}  // namespace

ZipResult writeZip(const QString& zipPath, const QStringList& files, std::atomic<bool>* cancel,
                   std::atomic<int>* progress) {
    ZipResult res;
    const QString partPath = zipPath + QStringLiteral(".part");
    QFile out(partPath);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        res.error = QStringLiteral("Cannot write %1: %2").arg(zipPath, out.errorString());
        return res;
    }

    // Stops with an error and removes the partial archive.
    auto abortWith = [&](const QString& message) {
        out.close();
        QFile::remove(partPath);
        res.error = message;
        return res;
    };

    QList<Entry> entries;
    QSet<QString> usedNames;
    QByteArray buf(kChunk, Qt::Uninitialized);

    for (const QString& file : files) {
        if (cancel && cancel->load()) {
            out.close();
            QFile::remove(partPath);
            res.cancelled = true;
            return res;
        }
        if (progress)
            ++*progress;

        const QFileInfo fi(file);
        QFile in(file);
        if (!fi.isFile() || !in.open(QIODevice::ReadOnly)) {
            res.skipped << QStringLiteral("%1: %2").arg(file, fi.isFile() ? in.errorString()
                                                                          : QStringLiteral("not found"));
            continue;
        }
        if (fi.size() > kMax32) {
            res.skipped << QStringLiteral("%1: larger than 4 GB").arg(file);
            continue;
        }
        if (entries.size() >= kMaxEntries)
            return abortWith(QStringLiteral("Too many files for one zip (the limit is 65,535)."));
        if (out.pos() + fi.size() + 4096 > kMax32)
            return abortWith(QStringLiteral("The files add up to more than 4 GB. "
                                            "Zip them in smaller batches."));

        Entry e;
        e.name = uniqueName(fi.fileName(), usedNames).toUtf8();
        dosDateTime(fi.lastModified(), &e.date, &e.time);
        e.offset = static_cast<quint32>(out.pos());

        // Local header; CRC and sizes are filled in once the data is written.
        QByteArray header;
        put32(header, kLocalSig);
        put16(header, kVersion);
        put16(header, kUtf8Flag);
        put16(header, 0);  // method 0 = stored
        put16(header, e.time);
        put16(header, e.date);
        put32(header, 0);  // crc
        put32(header, 0);  // compressed size
        put32(header, 0);  // uncompressed size
        put16(header, static_cast<quint16>(e.name.size()));
        put16(header, 0);  // extra length
        header.append(e.name);
        if (out.write(header) != header.size())
            return abortWith(QStringLiteral("Cannot write %1: %2").arg(zipPath, out.errorString()));

        quint32 crc = 0xFFFFFFFFu;
        qint64 size = 0;
        bool readFailed = false;
        for (;;) {
            const qint64 n = in.read(buf.data(), buf.size());
            if (n < 0) {
                readFailed = true;
                break;
            }
            if (n == 0)
                break;
            updateCrc(crc, buf.constData(), n);
            size += n;
            if (out.write(buf.constData(), n) != n)
                return abortWith(QStringLiteral("Cannot write %1: %2").arg(zipPath, out.errorString()));
        }
        if (readFailed || size > kMax32) {
            // Drop this entry again, the rest of the archive is unaffected.
            if (!out.seek(e.offset) || !out.resize(e.offset))
                return abortWith(QStringLiteral("Cannot write %1: %2").arg(zipPath, out.errorString()));
            res.skipped << QStringLiteral("%1: could not be read completely").arg(file);
            continue;
        }

        e.crc = ~crc;
        e.size = static_cast<quint32>(size);
        QByteArray fields;
        put32(fields, e.crc);
        put32(fields, e.size);
        put32(fields, e.size);
        // Each step is checked: QFile forgets an earlier error after a later
        // successful call, so the final error() check below would miss it.
        const qint64 end = out.pos();
        if (!out.seek(e.offset + 14) ||  // position of the crc field in the local header
            out.write(fields) != fields.size() || !out.seek(end))
            return abortWith(QStringLiteral("Cannot write %1: %2").arg(zipPath, out.errorString()));
        entries.append(e);
        ++res.added;
    }

    if (entries.isEmpty()) {
        out.close();
        QFile::remove(partPath);
        res.error = QStringLiteral("None of the files could be added to the zip.");
        return res;
    }

    // Central directory, then the end record.
    const qint64 cdStart = out.pos();
    QByteArray cd;
    for (const Entry& e : std::as_const(entries)) {
        put32(cd, kCentralSig);
        put16(cd, kVersion);  // version made by
        put16(cd, kVersion);  // version needed
        put16(cd, kUtf8Flag);
        put16(cd, 0);  // method
        put16(cd, e.time);
        put16(cd, e.date);
        put32(cd, e.crc);
        put32(cd, e.size);
        put32(cd, e.size);
        put16(cd, static_cast<quint16>(e.name.size()));
        put16(cd, 0);  // extra length
        put16(cd, 0);  // comment length
        put16(cd, 0);  // disk number
        put16(cd, 0);  // internal attributes
        put32(cd, 0);  // external attributes
        put32(cd, e.offset);
        cd.append(e.name);
    }
    QByteArray endRecord;
    put32(endRecord, kEndSig);
    put16(endRecord, 0);
    put16(endRecord, 0);
    put16(endRecord, static_cast<quint16>(entries.size()));
    put16(endRecord, static_cast<quint16>(entries.size()));
    put32(endRecord, static_cast<quint32>(cd.size()));
    put32(endRecord, static_cast<quint32>(cdStart));
    put16(endRecord, 0);  // comment length

    if (out.write(cd) != cd.size() || out.write(endRecord) != endRecord.size())
        return abortWith(QStringLiteral("Cannot write %1: %2").arg(zipPath, out.errorString()));
    out.close();
    if (out.error() != QFile::NoError)
        return abortWith(QStringLiteral("Cannot write %1: %2").arg(zipPath, out.errorString()));

    QFile::remove(zipPath);
    if (!QFile::rename(partPath, zipPath)) {
        QFile::remove(partPath);
        res.error = QStringLiteral("Cannot create %1").arg(zipPath);
    }
    return res;
}

}  // namespace tagnav
