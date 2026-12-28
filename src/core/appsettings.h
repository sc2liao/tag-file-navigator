#pragma once

#include <QSettings>

namespace tagnav {

// The per-computer settings file (%APPDATA%/TagNavigator/TagNavigator.ini):
// libraries, window options, saved searches.
inline QSettings appSettings() {
    return QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("TagNavigator"),
                     QStringLiteral("TagNavigator"));
}

}  // namespace tagnav
