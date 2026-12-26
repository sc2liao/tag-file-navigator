#pragma once

#include "core/Types.h"

#include <QTimer>
#include <QWidget>

class QLabel;

namespace tagnav {

// Small side panel: image preview (more formats later) plus file details.
// Decoding runs on a worker thread, and a changing selection or window size
// waits briefly first, so moving through a folder with the arrow keys does not
// stall the window.
class PreviewPane : public QWidget {
    Q_OBJECT
public:
    explicit PreviewPane(QWidget* parent = nullptr);

    void showRecord(const FileRecord& rec);
    void clear();

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void startDecode();
    void showImage(quint64 generation, const QImage& image, const QString& error, bool notImage);

    QLabel* m_image;
    QLabel* m_info;
    QString m_imagePath;       // file whose preview is wanted; empty = none
    quint64 m_generation = 0;  // bumped on every change: late results are dropped
    QTimer m_debounce;
};

}  // namespace tagnav
