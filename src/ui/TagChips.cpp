#include "TagChips.h"

#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QFontMetrics>
#include <QMenu>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QStyle>

namespace tagnav {

namespace {

const QChar kSep = QChar(0x1F);

struct PaletteColor {
    const char* hex;
    const char* name;
};

const PaletteColor kPalette[] = {
    {"#E53935", "Red"},  {"#FB8C00", "Orange"}, {"#FDD835", "Yellow"}, {"#43A047", "Green"},
    {"#00897B", "Teal"}, {"#1E88E5", "Blue"},   {"#8E24AA", "Purple"}, {"#757575", "Grey"},
};

QColor contrastText(const QColor& bg) {
    const double luma = 0.299 * bg.red() + 0.587 * bg.green() + 0.114 * bg.blue();
    return luma > 150 ? QColor(Qt::black) : QColor(Qt::white);
}

}  // namespace

namespace tagchips {

QIcon swatch(const QString& color) {
    if (color.isEmpty())
        return QIcon();
    QPixmap pm(12, 12);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QColor(0, 0, 0, 60));
    p.setBrush(QColor(color));
    p.drawRoundedRect(QRectF(0.5, 0.5, 11, 11), 3, 3);
    return QIcon(pm);
}

void addColorActions(QMenu* menu, const QString& current,
                     const std::function<void(const QString&)>& pick) {
    auto add = [&](const QString& label, const QString& hex) {
        QAction* a = menu->addAction(label, menu, [pick, hex] { pick(hex); });
        a->setIcon(swatch(hex));
        a->setCheckable(true);
        a->setChecked(current.compare(hex, Qt::CaseInsensitive) == 0);
    };
    add(QCoreApplication::translate("TagChips", "No color"), QString());
    menu->addSeparator();
    for (const PaletteColor& c : kPalette)
        add(QCoreApplication::translate("TagChips", c.name), QString::fromLatin1(c.hex));
}

QStringList chipsFor(const QStringList& tags, const QHash<QString, QString>& colors) {
    QStringList out;
    out.reserve(tags.size());
    for (const QString& t : tags)
        out << colors.value(t.toLower()) + kSep + t;
    return out;
}

}  // namespace tagchips

void TagChipDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option,
                            const QModelIndex& index) const {
    const QStringList chips = index.data(tagchips::ChipsRole).toStringList();
    if (chips.isEmpty()) {
        QStyledItemDelegate::paint(painter, option, index);
        return;
    }

    // Background and selection come from the style; the chips replace the text.
    QStyleOptionViewItem opt = option;
    initStyleOption(&opt, index);
    opt.text.clear();
    const QWidget* widget = opt.widget;
    QStyle* style = widget ? widget->style() : QApplication::style();
    style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, widget);

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    const QFontMetrics fm(opt.font);
    const QRect area = opt.rect.adjusted(4, 2, -4, -2);
    const int h = fm.height() + 4;
    const int top = area.center().y() - h / 2;
    int x = area.left();
    for (const QString& entry : chips) {
        const int sep = entry.indexOf(kSep);
        const QString color = sep >= 0 ? entry.left(sep) : QString();
        const QString name = sep >= 0 ? entry.mid(sep + 1) : entry;
        const int width = fm.horizontalAdvance(name) + 12;
        if (x + width > area.right()) {
            // No room for the rest: say so with an ellipsis.
            painter->setPen(opt.palette.color(QPalette::Text));
            painter->drawText(QRect(x, top, area.right() - x, h), Qt::AlignLeft | Qt::AlignVCenter,
                              QStringLiteral("…"));
            break;
        }
        const QColor bg = color.isEmpty() ? QColor(0xd6, 0xd6, 0xd6) : QColor(color);
        painter->setPen(Qt::NoPen);
        painter->setBrush(bg);
        const QRect chip(x, top, width, h);
        painter->drawRoundedRect(chip, h / 2.0, h / 2.0);
        painter->setPen(color.isEmpty() ? QColor(Qt::black) : contrastText(bg));
        painter->drawText(chip, Qt::AlignCenter, name);
        x += width + 4;
    }
    painter->restore();
}

}  // namespace tagnav
