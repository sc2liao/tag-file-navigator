#pragma once

#include "core/Types.h"

#include <QWidget>

class QLabel;

namespace tagnav {

// Small side panel: image preview (more formats later) plus file details.
class PreviewPane : public QWidget {
    Q_OBJECT
public:
    explicit PreviewPane(QWidget* parent = nullptr);

    void showRecord(const FileRecord& rec);
    void clear();

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void updateImage();

    QLabel* m_image;
    QLabel* m_info;
    QString m_imagePath;
};

}  // namespace tagnav
