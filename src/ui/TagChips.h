#pragma once

#include <QHash>
#include <QIcon>
#include <QStringList>
#include <QStyledItemDelegate>

#include <functional>

class QMenu;

namespace tagnav {

// Tag colours. A colour is "#RRGGBB"; "" means no colour.
namespace tagchips {

// Model role: QStringList of "color<US>name" entries, one per tag of the row.
// TagChipDelegate draws them as coloured pills.
constexpr int ChipsRole = Qt::UserRole + 20;

// Small square swatch for list items (empty icon for no colour).
QIcon swatch(const QString& color);

// Fills `menu` with the palette ("No color" first), the current one ticked.
void addColorActions(QMenu* menu, const QString& current,
                     const std::function<void(const QString&)>& pick);

// Chip entries for the given tags. colors: lower-case tag name -> colour.
QStringList chipsFor(const QStringList& tags, const QHash<QString, QString>& colors);

}  // namespace tagchips

// Paints a row's tags as coloured pills (Tags columns). Rows without chips are
// painted as usual.
class TagChipDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override;
};

}  // namespace tagnav
