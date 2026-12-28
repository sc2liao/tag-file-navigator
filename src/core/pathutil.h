#pragma once

#include <QString>

#include <algorithm>

namespace tagnav {

// True if `path` is `dir` itself or lies below it. Both use '/' separators and
// are already cleaned (QDir::cleanPath). Case-insensitive, as on Windows.
// "C:/ab" is not below "C:/a".
inline bool pathIsUnder(const QString& path, const QString& dir) {
    if (!path.startsWith(dir, Qt::CaseInsensitive))
        return false;
    return path.size() == dir.size() || dir.endsWith(QLatin1Char('/')) ||
           path.at(dir.size()) == QLatin1Char('/');
}

// Folder part of a clean '/'-separated path: "C:/a/b.txt" -> "C:/a",
// "C:/b.txt" -> "C:/" (a drive root keeps its slash). Empty if there is no '/'.
inline QString parentPath(const QString& path) {
    const qsizetype slash = path.lastIndexOf(QLatin1Char('/'));
    if (slash < 0)
        return QString();
    if (slash == 0 || (slash == 2 && path.at(1) == QLatin1Char(':')))
        return path.left(slash + 1);
    return path.left(slash);
}

// Same result as s.toLower(), several times faster for plain ASCII text such as
// most file paths (QString::toLower looks every character up in the Unicode
// tables). Used for the case-insensitive keys built for every file.
inline QString lowerCase(const QString& s) {
    const QChar* src = s.constData();
    const qsizetype n = s.size();
    qsizetype i = 0;
    for (; i < n; ++i) {
        const char16_t c = src[i].unicode();
        if (c >= 0x80)
            return s.toLower();  // not plain ASCII: the full Unicode rules
        if (c >= u'A' && c <= u'Z')
            break;
    }
    if (i == n)
        return s;  // nothing to change: shared, not copied
    QString out(n, Qt::Uninitialized);
    QChar* dst = out.data();
    std::copy(src, src + i, dst);
    for (; i < n; ++i) {
        const char16_t c = src[i].unicode();
        if (c >= 0x80)
            return s.toLower();
        dst[i] = QChar(c >= u'A' && c <= u'Z' ? char16_t(c + 32) : c);
    }
    return out;
}

}  // namespace tagnav
