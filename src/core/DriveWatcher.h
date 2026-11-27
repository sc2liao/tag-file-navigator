#pragma once

#include <QAbstractNativeEventFilter>
#include <QObject>
#include <QTimer>

namespace tagnav {

// Notices drives being plugged in or removed.
//  * drivesChanged(): a Windows WM_DEVICECHANGE arrived (debounced).
//  * tick():          every few seconds, as a safety net if an event is missed.
class DriveWatcher : public QObject, public QAbstractNativeEventFilter {
    Q_OBJECT
public:
    explicit DriveWatcher(QObject* parent = nullptr);
    ~DriveWatcher() override;

    bool nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) override;

signals:
    void drivesChanged();
    void tick();

private:
    QTimer m_debounce;
    QTimer m_poll;
};

}  // namespace tagnav
