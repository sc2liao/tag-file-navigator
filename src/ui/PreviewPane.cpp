#include "PreviewPane.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QLabel>
#include <QLocale>
#include <QPixmap>
#include <QVBoxLayout>

namespace tagnav {

PreviewPane::PreviewPane(QWidget* parent) : QWidget(parent) {
    m_image = new QLabel(this);
    m_image->setAlignment(Qt::AlignCenter);
    m_image->setMinimumSize(200, 200);
    m_image->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);

    m_info = new QLabel(this);
    m_info->setWordWrap(true);
    m_info->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_info->setAlignment(Qt::AlignTop | Qt::AlignLeft);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(m_image, 1);
    layout->addWidget(m_info, 0);
    clear();
}

void PreviewPane::clear() {
    m_imagePath.clear();
    m_image->setPixmap(QPixmap());
    m_image->setText(tr("Select a file to preview"));
    m_info->clear();
}

void PreviewPane::showRecord(const FileRecord& rec) {
    m_imagePath.clear();
    m_info->setText(
        tr("<b>%1</b><br>%2<br>%3<br>%4<br><i>%5</i>")
            .arg(rec.name.toHtmlEscaped(),
                 QDir::toNativeSeparators(rec.absPath).toHtmlEscaped(),
                 QLocale().formattedDataSize(rec.size),
                 QDateTime::fromSecsSinceEpoch(rec.mtime).toString(Qt::TextDate),
                 rec.tags.join(QStringLiteral(", ")).toHtmlEscaped()));

    if (rec.missing || !QFileInfo::exists(rec.absPath)) {
        m_image->setPixmap(QPixmap());
        m_image->setText(tr("File not found"));
        return;
    }
    // canRead() only looks at the header, so non-image files are rejected quickly.
    QImageReader probe(rec.absPath);
    if (probe.canRead()) {
        m_imagePath = rec.absPath;
        updateImage();
    } else {
        m_image->setPixmap(QPixmap());
        m_image->setText(tr("No preview.\nDouble-click to open with the default program."));
    }
}

void PreviewPane::updateImage() {
    if (m_imagePath.isEmpty())
        return;
    QImageReader reader(m_imagePath);
    reader.setAutoTransformEnabled(true);
    const QSize target = m_image->size().expandedTo(QSize(64, 64));
    QSize size = reader.size();
    if (size.isValid() && (size.width() > target.width() || size.height() > target.height())) {
        size.scale(target, Qt::KeepAspectRatio);
        reader.setScaledSize(size);  // decode at reduced size: fast even for huge photos
    }
    const QImage img = reader.read();
    if (img.isNull()) {
        m_image->setPixmap(QPixmap());
        m_image->setText(tr("Cannot read image: %1").arg(reader.errorString()));
        return;
    }
    m_image->setPixmap(QPixmap::fromImage(img));
}

void PreviewPane::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    updateImage();
}

}  // namespace tagnav
