#include "PreviewPane.h"
#include "ShellPreview.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QFontDatabase>
#include <QPointer>
#include <QSet>
#include <QStackedWidget>
#include <QStringDecoder>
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

constexpr qint64 kTextLimit = 256 * 1024;  // text preview shows at most this much

bool isTextSuffix(const QString& suffix) {
    static const QSet<QString> kText = {
        QStringLiteral("txt"),  QStringLiteral("text"), QStringLiteral("log"),  QStringLiteral("md"),
        QStringLiteral("csv"),  QStringLiteral("tsv"),  QStringLiteral("json"), QStringLiteral("xml"),
        QStringLiteral("ini"),  QStringLiteral("cfg"),  QStringLiteral("conf"), QStringLiteral("yaml"),
        QStringLiteral("yml"),  QStringLiteral("toml"), QStringLiteral("c"),    QStringLiteral("cc"),
        QStringLiteral("cpp"),  QStringLiteral("cxx"),  QStringLiteral("h"),    QStringLiteral("hh"),
        QStringLiteral("hpp"),  QStringLiteral("cs"),   QStringLiteral("java"), QStringLiteral("py"),
        QStringLiteral("js"),   QStringLiteral("ts"),   QStringLiteral("css"),  QStringLiteral("html"),
        QStringLiteral("htm"),  QStringLiteral("sql"),  QStringLiteral("sh"),   QStringLiteral("bat"),
        QStringLiteral("cmd"),  QStringLiteral("ps1"),  QStringLiteral("go"),   QStringLiteral("rs"),
        QStringLiteral("rb"),   QStringLiteral("pl"),   QStringLiteral("lua"),  QStringLiteral("cmake"),
        QStringLiteral("srt"),  QStringLiteral("nfo"),  QStringLiteral("reg"),  QStringLiteral("properties"),
    };
    return kText.contains(suffix.toLower());
}

// Text if it decodes (BOM or UTF-8) and has hardly any control characters.
bool decodeText(const QByteArray& data, bool knownText, QString* text) {
    const auto bom = QStringConverter::encodingForData(data);
    QStringDecoder decoder(bom ? *bom : QStringConverter::Utf8);
    QString s = decoder.decode(data);
    if (decoder.hasError()) {
        if (!knownText)
            return false;
        s = QString::fromLocal8Bit(data);  // e.g. an old ANSI text file
    }
    if (!knownText) {
        qsizetype control = 0;
        for (QChar ch : std::as_const(s))
            if (ch.unicode() < 0x20 && ch != QLatin1Char('\n') && ch != QLatin1Char('\r') &&
                ch != QLatin1Char('\t') && ch != QLatin1Char('\f') && ch.unicode() != 0x1B)
                ++control;
        if (s.contains(QChar(0)) || control * 100 > s.size())
            return false;
    }
    *text = s;
    return true;
}

// Runs on a worker thread. Images are decoded at reduced size when the target
// is smaller, which is fast even for very large photos.
PreviewPane::Loaded loadFile(const QString& path, const QSize& target) {
    PreviewPane::Loaded out;
    QImageReader reader(path);
    if (!reader.canRead()) {  // reads the header only: not an image we know
        out.knownText = isTextSuffix(QFileInfo(path).suffix());
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly))
            return out;
        // Unknown types: look at the start first, read more only if it is text.
        QByteArray data = f.read(out.knownText ? kTextLimit + 1 : 4096);
        if (!out.knownText && data.size() == 4096)
            data += f.read(kTextLimit + 1 - data.size());
        out.truncated = data.size() > kTextLimit;
        if (out.truncated)
            data.truncate(kTextLimit);
        if (out.knownText || !data.isEmpty())
            out.isText = decodeText(data, out.knownText, &out.text);
        return out;
    }
    out.isImage = true;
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
    m_stack = new QStackedWidget(this);
    m_stack->setMinimumSize(200, 200);
    m_stack->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    m_image = new QLabel(m_stack);
    m_image->setAlignment(Qt::AlignCenter);
    m_image->setWordWrap(true);
    m_image->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    m_text = new QPlainTextEdit(m_stack);
    m_text->setReadOnly(true);
    m_text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_shell = new ShellPreview(m_stack);
    m_stack->addWidget(m_image);
    m_stack->addWidget(m_text);
    m_stack->addWidget(m_shell);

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
    layout->addWidget(m_stack, 1);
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

void PreviewPane::setDocumentPreviews(bool on) {
    if (m_docPreviews == on)
        return;
    m_docPreviews = on;
    if (!on && m_kind == Kind::Document)
        showMessage(tr("Document previews are turned off (View menu)."));
    if (!m_imagePath.isEmpty() || !m_shownPath.isEmpty()) {
        if (m_imagePath.isEmpty())
            m_imagePath = m_shownPath;
        m_debounce.start();
    }
}

void PreviewPane::releaseFile() {
    if (m_kind == Kind::Document) {
        showMessage(QString());
        m_shownPath.clear();
    }
}

void PreviewPane::showMessage(const QString& text) {
    m_shell->unload();
    m_kind = Kind::None;
    m_image->clear();
    m_image->setText(text);
    m_stack->setCurrentWidget(m_image);
}

void PreviewPane::showText(const Loaded& loaded) {
    m_shell->unload();
    m_kind = Kind::Text;
    QString text = loaded.text;
    if (loaded.truncated)
        text += tr("\n\n[Only the first 256 KB is shown.]");
    m_text->setPlainText(text);
    m_stack->setCurrentWidget(m_text);
}

void PreviewPane::clear() {
    flushNote();
    m_metaPath.clear();
    m_metaBox->hide();
    ++m_generation;
    m_debounce.stop();
    m_imagePath.clear();
    m_shownPath.clear();
    showMessage(tr("Select a file to preview"));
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
        m_shownPath.clear();
        showMessage(tr("File not found"));
        return;
    }
    // The same file again (data refresh): keep the preview as it is.
    if (QDir::cleanPath(rec.absPath) == m_shownPath && m_kind != Kind::None) {
        m_debounce.stop();  // another file may have been waiting
        return;
    }
    // The old preview stays until the new one is ready (no flicker while arrowing).
    m_imagePath = rec.absPath;
    m_debounce.start();
}

void PreviewPane::startDecode() {
    if (m_imagePath.isEmpty())
        return;
    const quint64 generation = ++m_generation;
    const QString path = m_imagePath;
    m_imagePath.clear();
    const QSize target = m_stack->size().expandedTo(QSize(64, 64));
    QPointer<PreviewPane> self(this);
    QThreadPool::globalInstance()->start(QRunnable::create([self, generation, path, target] {
        const Loaded loaded = loadFile(path, target);
        // Back on the UI thread; dropped if the pane is gone or the wanted file changed.
        QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [self, generation, path, loaded] {
                if (self)
                    self->showLoaded(generation, path, loaded);
            },
            Qt::QueuedConnection);
    }));
}

void PreviewPane::showLoaded(quint64 generation, const QString& path, const Loaded& loaded) {
    if (generation != m_generation)
        return;
    m_shownPath = QDir::cleanPath(path);
    if (loaded.isImage) {
        if (loaded.image.isNull()) {
            showMessage(tr("Cannot read image: %1").arg(loaded.error));
            return;
        }
        m_shell->unload();
        m_kind = Kind::Image;
        m_image->clear();
        m_image->setPixmap(QPixmap::fromImage(loaded.image));
        m_stack->setCurrentWidget(m_image);
        return;
    }
    if (loaded.knownText && loaded.isText) {
        showText(loaded);
        return;
    }
    QString docError;
    if (m_docPreviews && ShellPreview::available(path)) {
        m_stack->setCurrentWidget(m_shell);
        if (m_shell->open(path, &docError)) {
            m_kind = Kind::Document;
            return;
        }
    }
    if (loaded.isText) {
        showText(loaded);
        return;
    }
    if (!docError.isEmpty())
        showMessage(tr("No preview: %1\nDouble-click to open with the default program.").arg(docError));
    else if (!m_docPreviews && ShellPreview::available(path))
        showMessage(tr("No preview (document previews are turned off in the View menu).\n"
                       "Double-click to open with the default program."));
    else
        showMessage(tr("No preview.\nDouble-click to open with the default program."));
}

void PreviewPane::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (m_kind == Kind::Image && !m_shownPath.isEmpty()) {
        m_imagePath = m_shownPath;
        m_debounce.start();  // decode again at the new size, once the resizing settles
    }
}

}  // namespace tagnav
