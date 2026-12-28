#include "TagPickDialog.h"

#include "TagChips.h"

#include <QDialogButtonBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QRegularExpression>
#include <QVBoxLayout>

namespace tagnav {

TagPickDialog::TagPickDialog(const QString& title, const QString& prompt,
                             const QStringList& existing, bool allowNew, QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(title);
    resize(380, 460);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(new QLabel(prompt, this));

    m_list = new QListWidget(this);
    for (const QString& tag : existing) {
        auto* item = new QListWidgetItem(tag, m_list);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Unchecked);
    }
    layout->addWidget(m_list, 1);

    if (allowNew) {
        layout->addWidget(new QLabel(tr("New tags (separate with commas):"), this));
        m_new = new QLineEdit(this);
        layout->addWidget(m_new);
    }

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
}

void TagPickDialog::setTagColors(const QHash<QString, QString>& colors) {
    for (int i = 0; i < m_list->count(); ++i) {
        QListWidgetItem* item = m_list->item(i);
        item->setIcon(tagchips::swatch(colors.value(item->text().toLower())));
    }
}

QStringList TagPickDialog::selectedTags() const {
    QStringList out;
    for (int i = 0; i < m_list->count(); ++i)
        if (m_list->item(i)->checkState() == Qt::Checked)
            out << m_list->item(i)->text();
    if (m_new) {
        static const QRegularExpression sep(QStringLiteral("[,;\\x{FF0C}\\x{3001}]"));
        for (const QString& part : m_new->text().split(sep, Qt::SkipEmptyParts)) {
            const QString t = part.simplified();
            if (!t.isEmpty() && !out.contains(t, Qt::CaseInsensitive))
                out << t;
        }
    }
    return out;
}

}  // namespace tagnav
