#pragma once

#include "core/Types.h"

#include <QTimer>
#include <QWidget>

class QLabel;
class QPlainTextEdit;
class QToolButton;

namespace tagnav {

// Side panel: image preview plus file details, star rating and note.
// Decoding runs on a worker thread, and a changing selection or window size
// waits briefly first, so moving through a folder with the arrow keys does not
// stall the window.
class PreviewPane : public QWidget {
    Q_OBJECT
public:
    explicit PreviewPane(QWidget* parent = nullptr);

    void showRecord(const FileRecord& rec);
    void clear();
    // Saves a note that is still being typed (emits noteChanged).
    void flushNote();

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
    void showImage(quint64 generation, const QImage& image, const QString& error, bool notImage);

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
    quint64 m_generation = 0;  // bumped on every change: late results are dropped
    QTimer m_debounce;
};

}  // namespace tagnav
