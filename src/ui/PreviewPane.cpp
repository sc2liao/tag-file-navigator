#include "PreviewPane.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QLabel>
#include <QLocale>
#include <QMetaObject>
#include <QPixmap>
#include <QRunnable>
#include <QThreadPool>
#include <QVBoxLayout>

namespace tagnav {

namespace {

struct Decoded {
    QImage image;
    QString error;
    bool notImage = false;
};

// Runs on a worker thread. Decodes at reduced size when the target is smaller,
// which is fast even for very large photos.
Decoded decodeImage(const QString& path, const QSize& target) {
    Decoded out;
    QImageReader reader(path);
    if (!reader.canRead()) {  // reads the header only: not an image we know
        out.notImage = true;
        return out;
    }
    reader.setAutoTransform(true);
    QSize size = reader.size();
    if (size.isValid() && (size.width() > target.width() || size.height() > target.height())) {
        size.scale(target, Qt::KeepAspectRatio);
        reader.setScaledSize(size);
    }
    out.image = reader.read();
    if (out.image.isNull())
        out.error = reader.errorString();
    return out;
}

}  // namespace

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

    m_debounce.setSingleShot(true);
    m_debounce.setInterval(120);
    connect(&m_debounce, &QTimer::timeout, this, &PreviewPane::startDecode);
    clear();
}

void PreviewPane::clear() {
    ++m_generation;
    m_debounce.stop();
    m_imagePath.clear();
    m_image->clear();
    m_image->setText(tr("Select a file to preview"));
    m_info->clear();
}

void PreviewPane::showRecord(const FileRecord& rec) {
    ++m_generation;
    m_imagePath.clear();
    m_info->setText(
        tr("<b>%1</b><br>%2<br>%3<br>%4<br><i>%5</i>")
            .arg(rec.name.toHtmlEscaped(),
                 QDir::toNativeSeparators(rec.absPath).toHtmlEscaped(),
                 QLocale().formattedDataSize(rec.size),
                 QDateTime::fromSecsSinceEpoch(rec.mtime).toString(Qt::TextDate),
                 rec.tags.join(QStringLiteral(", ")).toHtmlEscaped()));

    if (rec.missing || !QFileInfo::exists(rec.absPath)) {
        m_debounce.stop();
        m_image->clear();
        m_image->setText(tr("File not found"));
        return;
    }
    // The old picture stays until the new one is ready (no flicker while arrowing).
    m_imagePath = rec.absPath;
    m_debounce.start();
}

void PreviewPane::startDecode() {
    if (m_imagePath.isEmpty())
        return;
    const quint64 generation = ++m_generation;
    const QString path = m_imagePath;
    const QSize target = m_image->size().expandedTo(QSize(64, 64));
    QThreadPool::globalInstance()->start(QRunnable::create([this, generation, path, target] {
        const Decoded d = decodeImage(path, target);
        // Back on the UI thread; dropped if this pane is gone or the wanted image changed.
        QMetaObject::invokeMethod(
            this,
            [this, generation, d] { showImage(generation, d.image, d.error, d.notImage); },
            Qt::QueuedConnection);
    }));
}

void PreviewPane::showImage(quint64 generation, const QImage& image, const QString& error,
                            bool notImage) {
    if (generation != m_generation)
        return;
    if (notImage) {
        m_image->clear();
        m_image->setText(tr("No preview.\nDouble-click to open with the default program."));
        return;
    }
    if (image.isNull()) {
        m_image->clear();
        m_image->setText(tr("Cannot read image: %1").arg(error));
        return;
    }
    m_image->clear();
    m_image->setPixmap(QPixmap::fromImage(image));
}

void PreviewPane::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (!m_imagePath.isEmpty())
        m_debounce.start();  // decode again at the new size, once the resizing settles
}

}  // namespace tagnav
