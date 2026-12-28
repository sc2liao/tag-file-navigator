#include "QueryFilter.h"

#include "LibraryDb.h"

namespace tagnav {

QueryFilter::QueryFilter(const QueryParams& p)
    : m_tags(LibraryDb::normalizeTags(p.tags)),
      m_exclude(LibraryDb::normalizeTags(p.excludeTags)),
      m_mode(p.mode),
      m_text(p.nameFilter.trimmed()),
      m_minRating(p.minRating) {
    m_matchesAll = m_tags.isEmpty() && m_exclude.isEmpty() && m_text.isEmpty() && m_minRating <= 0;
}

bool QueryFilter::hasTag(const FileRecord& r, const QString& tag) {
    for (const QString& t : r.tags)
        if (t.compare(tag, Qt::CaseInsensitive) == 0)
            return true;
    return false;
}

bool QueryFilter::matches(const FileRecord& r) const {
    if (m_matchesAll)
        return true;
    if (m_minRating > 0 && r.rating < m_minRating)
        return false;
    if (!m_text.isEmpty() && !r.name.contains(m_text, Qt::CaseInsensitive) &&
        !r.note.contains(m_text, Qt::CaseInsensitive))
        return false;
    for (const QString& t : m_exclude)
        if (hasTag(r, t))
            return false;
    if (m_tags.isEmpty())
        return true;
    if (m_mode == MatchMode::All) {
        for (const QString& t : m_tags)
            if (!hasTag(r, t))
                return false;
        return true;
    }
    for (const QString& t : m_tags)
        if (hasTag(r, t))
            return true;
    return false;
}

}  // namespace tagnav
