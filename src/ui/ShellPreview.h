#pragma once

#include <QString>
#include <QWidget>

namespace tagnav {

// Hosts a Windows shell preview handler (the same plug-ins Explorer's preview
// pane uses: PDF, Word, Excel, PowerPoint, Outlook mail, fonts, ...), so those
// files get a preview without bundling any viewer. Only what is installed on
// the computer is available. On other systems it never shows anything.
//
// The handler draws into this widget's native window. It is created and used
// on the UI thread only (COM apartment of the GUI thread).
class ShellPreview : public QWidget {
    Q_OBJECT
public:
    explicit ShellPreview(QWidget* parent = nullptr);
    ~ShellPreview() override;

    // True if a preview handler is registered for the file's type.
    static bool available(const QString& path);

    // Shows the file. Returns false (and sets err) if no handler could show it.
    bool open(const QString& path, QString* err);
    // Releases the handler and with it the file (call before moving/deleting it).
    void unload();
    bool isLoaded() const { return m_handler != nullptr; }
    const QString& path() const { return m_path; }

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void* m_handler = nullptr;  // IPreviewHandler*
    bool m_comInit = false;
    QString m_path;
};

}  // namespace tagnav
