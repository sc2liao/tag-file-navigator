#include "NaturalSort.h"

#include <algorithm>

namespace tagnav {

namespace {
inline bool isDigit(QChar c) {
    return c.unicode() >= '0' && c.unicode() <= '9';
}
}  // namespace

int naturalCompare(QStringView a, QStringView b) {
    const qsizetype na = a.size();
    const qsizetype nb = b.size();
    // Skip the common start in one go (paths in one list share long folder
    // names), backing up to the start of a number so it is compared as a whole.
    // Numbers before that are equal in both, leading zeros included.
    const char16_t* pa = a.utf16();
    qsizetype i = std::mismatch(pa, pa + std::min(na, nb), b.utf16()).first - pa;
    while (i > 0 && isDigit(a[i - 1]))
        --i;
    qsizetype j = i;
    int tie = 0;  // "01" vs "1": same number, decided only if nothing else differs
    while (i < na && j < nb) {
        if (isDigit(a[i]) && isDigit(b[j])) {
            qsizetype si = i;
            qsizetype sj = j;
            while (si < na && a[si] == QLatin1Char('0'))
                ++si;
            while (sj < nb && b[sj] == QLatin1Char('0'))
                ++sj;
            qsizetype ei = si;
            qsizetype ej = sj;
            while (ei < na && isDigit(a[ei]))
                ++ei;
            while (ej < nb && isDigit(b[ej]))
                ++ej;
            // Without leading zeros, the longer number is the bigger one.
            if (ei - si != ej - sj)
                return ei - si < ej - sj ? -1 : 1;
            for (qsizetype k = 0; k < ei - si; ++k)
                if (a[si + k] != b[sj + k])
                    return a[si + k].unicode() < b[sj + k].unicode() ? -1 : 1;
            if (tie == 0 && si - i != sj - j)
                tie = si - i < sj - j ? -1 : 1;  // fewer leading zeros first
            i = ei;
            j = ej;
            continue;
        }
        if (a[i] != b[j])
            return a[i].unicode() < b[j].unicode() ? -1 : 1;
        ++i;
        ++j;
    }
    if (i < na)
        return 1;
    if (j < nb)
        return -1;
    return tie;
}

}  // namespace tagnav
