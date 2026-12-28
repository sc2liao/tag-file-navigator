#pragma once

#include <QStringView>

namespace tagnav {

// Explorer-like order: runs of digits compare by their value, so "file2" comes
// before "file10". Other characters compare by their code, so pass lower-case
// text for an order that ignores case. Returns <0, 0 or >0.
int naturalCompare(QStringView a, QStringView b);

}  // namespace tagnav
