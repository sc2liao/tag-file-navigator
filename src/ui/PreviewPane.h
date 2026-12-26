#pragma once

#include "core/Types.h"

#include <QImage>
#include <QTimer>
#include <QWidget>

class QLabel;
class QPlainTextEdit;
class QStackedWidget;
class QToolButton;

namespace tagnav {

class ShellPreview;

// Side panel: preview plus file details, star rating and note.
// Previews: images and text files (read on a worker thread), and with document
// previews on, whatever Windows' own preview handlers show (PDF, Office, ...).
// A changing selection or window size waits briefly first, so moving through a
// folder with the arrow keys does not stall the window.
class PreviewPane : public QWidget {
    Q_OBJECT
public:
    explicit PreviewPane(QWidget* parent = nullptr);

    void showRecord(const FileRecord& rec);
    void clear();
    // Saves a note that is still being typed (emits noteChanged).
    void flushNote();
    // PDF / Office / ... previews through the Windows preview handlers.
    void setDocumentPreviews(bool on);
    // Lets go of the shown file (a document preview may keep it open). Call
    // before the file is moved, renamed or deleted.
    void releaseFile();

    // Result of reading a file on the worker thread.
    struct Loaded {
        QImage image;
        QString error;
        bool isImage = false;
        bool knownText = false;  // text by its file extension
        bool isText = false;     // text by extension or by looking at it
        bool truncated = false;
        QString text;
    };

signals:
    // The user changed the rating / note of the shown file.
    void ratingChanged(const QString& absPath, int rating);
    void noteChanged(const QString& absPath, const QString& note);

protected:
    void resizeEvent(QResizeEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void setStars(int rating);
    void starClicked(int star);
    void startDecode();
    void showLoaded(quint64 generation, const QString& path, const Loaded& loaded);
    void showMessage(const QString& text);
    void showText(const Loaded& loaded);

    enum class Kind { None, Image, Text, Document };
    QStackedWidget* m_stack;
    QPlainTextEdit* m_text;
    ShellPreview* m_shell;
    Kind m_kind = Kind::None;
    bool m_docPreviews = true;
    QLabel* m_image;
    QLabel* m_info;
    QWidget* m_metaBox;          // rating + note, only for one selected file
    QList<QToolButton*> m_stars;
    QPlainTextEdit* m_note;
    QString m_metaPath;          // file the rating/note widgets belong to
    int m_rating = 0;
    QString m_savedNote;         // note as last saved / loaded
    QTimer m_noteTimer;          // saves the note when typing pauses
    QString m_imagePath;       // file whose preview is wanted; empty = none
    QString m_shownPath;       // file the preview currently shows
    quint64 m_generation = 0;  // bumped on every change: late results are dropped
    QTimer m_debounce;
};

}  // namespace tagnav
