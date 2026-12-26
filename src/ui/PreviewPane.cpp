#include "PreviewPane.h"

#include <QDateTime>
#include <QDir>
#include <QEvent>
#include <QHBoxLayout>
#include <QPlainTextEdit>
#include <QToolButton>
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

    m_metaBox = new QWidget(this);
    auto* metaLayout = new QVBoxLayout(m_metaBox);
    metaLayout->setContentsMargins(0, 0, 0, 0);
    auto* starRow = new QHBoxLayout;
    starRow->setSpacing(0);
    starRow->addWidget(new QLabel(tr("Rating:"), m_metaBox));
    for (int i = 1; i <= 5; ++i) {
        auto* b = new QToolButton(m_metaBox);
        b->setAutoRaise(true);
        b->setText(QString(QChar(0x2605)));
        QFont f = b->font();
        f.setPointSizeF(f.pointSizeF() * 1.4);
        b->setFont(f);
        b->setToolTip(tr("%n star(s). Click the current rating again to clear it. "
                         "Shortcut: Ctrl+%n (Ctrl+0 clears).", nullptr, i));
        connect(b, &QToolButton::clicked, this, [this, i] { starClicked(i); });
        m_stars << b;
        starRow->addWidget(b);
    }
    starRow->addStretch(1);
    metaLayout->addLayout(starRow);
    m_note = new QPlainTextEdit(m_metaBox);
    m_note->setPlaceholderText(tr("Note (saved automatically, also found by the name search)"));
    m_note->setMaximumHeight(90);
    m_note->setTabChangesFocus(true);
    m_note->installEventFilter(this);
    metaLayout->addWidget(m_note);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(m_image, 1);
    layout->addWidget(m_info, 0);
    layout->addWidget(m_metaBox, 0);

    m_noteTimer.setSingleShot(true);
    m_noteTimer.setInterval(1500);
    connect(&m_noteTimer, &QTimer::timeout, this, &PreviewPane::flushNote);
    connect(m_note, &QPlainTextEdit::textChanged, this, [this] {
        if (!m_metaPath.isEmpty())
            m_noteTimer.start();
    });

    m_debounce.setSingleShot(true);
    m_debounce.setInterval(120);
    connect(&m_debounce, &QTimer::timeout, this, &PreviewPane::startDecode);
    clear();
}

void PreviewPane::flushNote() {
    m_noteTimer.stop();
    if (m_metaPath.isEmpty())
        return;
    const QString text = m_note->toPlainText().trimmed();
    if (text == m_savedNote)
        return;
    m_savedNote = text;
    emit noteChanged(m_metaPath, text);
}

bool PreviewPane::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_note && event->type() == QEvent::FocusOut)
        flushNote();
    return QWidget::eventFilter(watched, event);
}

void PreviewPane::setStars(int rating) {
    m_rating = rating;
    for (int i = 0; i < m_stars.size(); ++i)
        m_stars[i]->setStyleSheet(i < rating ? QStringLiteral("color: #F5A623;")
                                             : QStringLiteral("color: #BDBDBD;"));
}

void PreviewPane::starClicked(int star) {
    if (m_metaPath.isEmpty())
        return;
    const int rating = star == m_rating ? 0 : star;
    setStars(rating);
    emit ratingChanged(m_metaPath, rating);
}

void PreviewPane::clear() {
    flushNote();
    m_metaPath.clear();
    m_metaBox->hide();
    ++m_generation;
    m_debounce.stop();
    m_imagePath.clear();
    m_image->clear();
    m_image->setText(tr("Select a file to preview"));
    m_info->clear();
}

void PreviewPane::showRecord(const FileRecord& rec) {
    const bool sameFile = QDir::cleanPath(rec.absPath) == m_metaPath;
    if (!sameFile)
        flushNote();
    m_metaPath = QDir::cleanPath(rec.absPath);
    m_metaBox->show();
    setStars(rec.rating);
    // A refresh of the same file must not overwrite a note that is being typed.
    const bool typing = sameFile && (m_note->hasFocus() || m_noteTimer.isActive());
    if (!typing) {
        const QSignalBlocker blocker(m_note);
        m_savedNote = rec.note;
        if (m_note->toPlainText() != rec.note)
            m_note->setPlainText(rec.note);
    } else if (!m_noteTimer.isActive() && rec.note != m_savedNote) {
        m_savedNote = rec.note;
    }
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
