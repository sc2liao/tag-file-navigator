#include "DriveWatcher.h"

#include <QCoreApplication>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbt.h>
#endif

namespace tagnav {

DriveWatcher::DriveWatcher(QObject* parent) : QObject(parent) {
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(600);  // a plug-in produces several events in a row
    connect(&m_debounce, &QTimer::timeout, this, &DriveWatcher::drivesChanged);

    m_poll.setInterval(5000);
    connect(&m_poll, &QTimer::timeout, this, &DriveWatcher::tick);
    m_poll.start();

    if (QCoreApplication::instance())
        QCoreApplication::instance()->installNativeEventFilter(this);
}

DriveWatcher::~DriveWatcher() {
    if (QCoreApplication::instance())
        QCoreApplication::instance()->removeNativeEventFilter(this);
}

bool DriveWatcher::nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) {
    Q_UNUSED(result);
#ifdef Q_OS_WIN
    if (eventType == "windows_generic_MSG") {
        const MSG* msg = static_cast<const MSG*>(message);
        if (msg->message == WM_DEVICECHANGE &&
            (msg->wParam == DBT_DEVICEARRIVAL || msg->wParam == DBT_DEVICEREMOVECOMPLETE))
            m_debounce.start();
    }
#else
    Q_UNUSED(eventType);
    Q_UNUSED(message);
#endif
    return false;  // never swallow the event
}

}  // namespace tagnav
