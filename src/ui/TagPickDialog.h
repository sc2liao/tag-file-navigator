#pragma once

#include <QDialog>
#include <QStringList>

class QLineEdit;
class QListWidget;

namespace tagnav {

// Pick tags from a checkable list; optionally also type new ones
// (comma separated; "," ";" and the full-width "，" "、" all work).
class TagPickDialog : public QDialog {
    Q_OBJECT
public:
    TagPickDialog(const QString& title, const QString& prompt, const QStringList& existing,
                  bool allowNew, QWidget* parent = nullptr);

    QStringList selectedTags() const;

private:
    QListWidget* m_list;
    QLineEdit* m_new = nullptr;
};

}  // namespace tagnav
