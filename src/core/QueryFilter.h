#pragma once

#include "Types.h"

namespace tagnav {

// The search of the "Tagged files" tab, applied to records already in memory:
// ticked tags (all or any of them), excluded tags, text in the file name or the
// note, and a minimum rating. Tags and text are compared case-insensitively.
// Searching never touches the databases: they are read once per change.
class QueryFilter {
public:
    explicit QueryFilter(const QueryParams& params);

    // True if no condition is set (every record matches).
    bool matchesAll() const { return m_matchesAll; }
    bool matches(const FileRecord& r) const;

private:
    static bool hasTag(const FileRecord& r, const QString& tag);

    QStringList m_tags;
    QStringList m_exclude;
    MatchMode m_mode;
    QString m_text;
    int m_minRating;
    bool m_matchesAll;
};

}  // namespace tagnav
