#include "ListPopup.h"

#include "Theme.h"

#include <numeric>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QScreen>
#include <QScrollBar>
#include <QSet>
#include <QTimer>
#include <QVBoxLayout>

namespace
{
    constexpr int MostRows = 14;

}

void RowPainter::paint(QPainter* p, const QStyleOptionViewItem& option, const QModelIndex& index) const
{
    const bool on = option.state & QStyle::State_Selected;
    const QRect r = option.rect;
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    if (index.data(Heading).toBool())
    {
        QFont small = option.font;
        small.setPixelSize(12);
        small.setWeight(QFont::DemiBold);
        p->setFont(small);
        p->setPen(Theme::Faint);
        p->drawText(r.adjusted(10, 5, 0, 0), Qt::AlignVCenter, index.data().toString());
        p->restore();
        return;
    }
    if (on)
    {
        p->setPen(Qt::NoPen);
        p->setBrush(Theme::Chosen);
        p->drawRoundedRect(r, 6, 6);
    }

    int left = r.left() + 10 + index.data(Depth).toInt() * 14;
    if (index.data(Bad).toBool())
    {
        Theme::DrawIcon(*p, "warn", QRectF(left, r.center().y() - 6, 14, 14), Theme::Bad);
        left += 22;
    }

    QFont small = option.font;
    small.setPixelSize(13);
    const QString detail = index.data(Detail).toString();
    const int room = r.right() - 10 - left;
    const int kept = detail.isEmpty() ? 0 : qMin(64, QFontMetrics(small).horizontalAdvance(detail) + 14);   // a long text leaves room for a short one
    const int textWide = qMin(room - kept, option.fontMetrics.horizontalAdvance(index.data().toString()) + 2);
    p->setFont(option.font);
    p->setPen(on ? QColor(Qt::white) : index.data(Quiet).toBool() ? Theme::Faint : Theme::Text);
    p->drawText(QRect(left, r.top(), textWide, r.height()), Qt::AlignVCenter,
        option.fontMetrics.elidedText(index.data().toString(), Qt::ElideRight, textWide));

    const int rest = room - textWide - 14;
    if (!detail.isEmpty() && rest > 10)
    {
        p->setFont(small);
        p->setPen(on ? QColor(0xb9, 0xcd, 0xf2) : Theme::Faint);
        p->drawText(QRect(r.right() - 10 - rest, r.top(), rest, r.height()), Qt::AlignVCenter | Qt::AlignRight,
            QFontMetrics(small).elidedText(detail, Qt::ElideRight, rest));
    }
    p->restore();
}

ListPopup* ListPopup::Open(QWidget* anchor, const QList<ListEntry>& entries, bool search, int width, Side side, bool right, const QString& current)
{
    auto* popup = new ListPopup(anchor->window(), entries, search, width);
    popup->m_anchor = QRect(anchor->mapToGlobal(QPoint(0, 0)), anchor->size());
    popup->m_side = side;
    popup->m_right = right;
    popup->m_current = current;
    popup->Fill();
    popup->show();
    if (popup->m_search) popup->m_search->setFocus();
    else popup->m_list->setFocus();
    return popup;
}

ListPopup::ListPopup(QWidget* parent, const QList<ListEntry>& entries, bool search, int width)
    : QFrame(parent, Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint), m_entries(entries)
{
    // A window that takes no focus from other programs has lists that take none.
    if (parent && parent->windowFlags().testFlag(Qt::WindowDoesNotAcceptFocus)) { setWindowFlag(Qt::WindowDoesNotAcceptFocus); setAttribute(Qt::WA_ShowWithoutActivating); }
    setAttribute(Qt::WA_DeleteOnClose);
    setAttribute(Qt::WA_TranslucentBackground);
    setFixedWidth(width);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(4);

    if (search)
    {
        m_search = new QLineEdit;
        m_search->setStyleSheet("QLineEdit { background:#1a1a1b; border:none; border-radius:6px; padding:6px 10px 6px 4px; }");
        m_search->addAction(QIcon(Theme::Icon("find", 16, Theme::Faint, devicePixelRatioF())), QLineEdit::LeadingPosition);
        m_search->installEventFilter(this);
        connect(m_search, &QLineEdit::textChanged, this, [this] { Fill(); });
        layout->addWidget(m_search);
    }

    m_list = new QListWidget;
    m_list->setItemDelegate(new RowPainter(m_list));
    m_list->setFrameShape(QFrame::NoFrame);
    m_list->setStyleSheet("QListWidget { background:transparent; outline:none; }");
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_list->setMouseTracking(true);
    m_list->viewport()->setAutoFillBackground(false);
    m_list->installEventFilter(this);
    connect(m_list, &QListWidget::itemEntered, this, [this](QListWidgetItem* item) { if (!item->data(RowPainter::Heading).toBool()) m_list->setCurrentItem(item); });
    connect(m_list, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) { Take(m_list->row(item)); });
    layout->addWidget(m_list);
}

void ListPopup::OfferNew(const QString& what, std::function<void(const QString&)> make)
{
    if (m_search) m_search->setPlaceholderText(what);
    m_make = std::move(make);
}

void ListPopup::MoveTo(const QPoint& globalPoint)
{
    m_anchor = QRect(globalPoint, QSize(1, 1));
    Place();
}

void ListPopup::Fill()
{
    const QStringList words = m_search ? m_search->text().toLower().split(' ', Qt::SkipEmptyParts) : QStringList();

    // Of a tree, what is found keeps the ones it hangs on around it.
    QSet<int> found, around;
    for (int i = 0; i < m_entries.size(); ++i)
    {
        const ListEntry& entry = m_entries[i];
        const QString text = (entry.text + ' ' + entry.words + ' ' + entry.detail).toLower();
        if (entry.onlyFound && words.isEmpty()) continue;
        if (!std::all_of(words.begin(), words.end(), [&](const QString& word) { return text.contains(word); })) continue;
        found.insert(i);
        for (int above = i - 1, depth = entry.depth; above >= 0 && depth > 0; --above)
            if (m_entries[above].depth < depth) { around.insert(above); depth = m_entries[above].depth; }
    }

    // What is called like that comes before what only has the word in its description. A tree keeps its order.
    QList<int> order(m_entries.size());
    std::iota(order.begin(), order.end(), 0);
    if (!words.isEmpty() && std::none_of(m_entries.begin(), m_entries.end(), [](const ListEntry& entry) { return entry.depth > 0; }))
    {
        const QString whole = words.join(' ');
        const auto rank = [&](int i) {
            const QString name = m_entries[i].text.toLower();
            return name == whole ? 0 : name.startsWith(whole) ? 1 : std::all_of(words.begin(), words.end(), [&](const QString& word) { return name.contains(word); }) ? 2 : 3;
        };
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return rank(a) < rank(b); });
    }

    m_list->clear();
    int current = -1;
    QString group;
    for (const int i : order)
    {
        const ListEntry& entry = m_entries[i];
        if (!found.contains(i) && !around.contains(i)) continue;

        if (words.isEmpty() && entry.group != group && !entry.group.isEmpty())
        {
            auto* heading = new QListWidgetItem(entry.group, m_list);
            heading->setData(RowPainter::Heading, true);
            heading->setFlags(Qt::NoItemFlags);
        }
        group = entry.group;

        auto* item = new QListWidgetItem(entry.text, m_list);
        item->setData(RowPainter::Detail, words.isEmpty() && entry.detail == entry.group ? QString() : entry.detail);
        item->setData(RowPainter::Bad, entry.bad);
        item->setData(RowPainter::Index, i);
        item->setData(RowPainter::Depth, entry.depth);
        item->setData(RowPainter::Quiet, !found.contains(i));
        if (!words.isEmpty() && current < 0 && found.contains(i)) current = m_list->count() - 1;
        if (words.isEmpty() && !m_current.isEmpty() && entry.text == m_current) current = m_list->count() - 1;
    }
    const QString typed = m_search ? m_search->text().trimmed() : QString();
    const bool known = std::any_of(m_entries.begin(), m_entries.end(), [&](const ListEntry& entry) { return entry.text == typed; });
    if (m_make && !typed.isEmpty() && !known)
    {
        auto* item = new QListWidgetItem(typed, m_list);
        item->setData(RowPainter::Detail, "new");
        item->setData(RowPainter::Index, -1);
    }
    if (current < 0) current = qMax(0, Next(-1, 1));
    if (m_list->count() > 0) m_list->setCurrentRow(current);
    Place();
    if (current > 1) m_list->scrollToItem(m_list->item(current), QAbstractItemView::PositionAtCenter);
}

void ListPopup::Place()
{
    const bool tree = std::any_of(m_entries.begin(), m_entries.end(), [](const ListEntry& entry) { return entry.depth > 0; });
    const bool grouped = std::any_of(m_entries.begin(), m_entries.end(), [](const ListEntry& entry) { return !entry.group.isEmpty(); });
    const int rows = qBound(1, m_list->count(), tree || grouped ? 22 : MostRows);
    m_list->setFixedHeight(rows * RowPainter::Height);
    const int height = rows * RowPainter::Height + 12 + (m_search ? m_search->sizeHint().height() + 4 : 0);
    setFixedHeight(height);

    int x = m_right ? m_anchor.right() + 1 - width() : m_anchor.left();
    int y = m_side == Side::Above ? m_anchor.top() - height - 6 : m_anchor.bottom() + 6;
    if (const QScreen* screen = QGuiApplication::screenAt(m_anchor.center()))
    {
        const QRect area = screen->availableGeometry();
        x = qBound(area.left() + 4, x, qMax(area.left() + 4, area.right() - width() - 4));
        if (y + height > area.bottom()) y = qMax(area.top() + 4, m_anchor.top() - height - 6);
        if (y < area.top()) y = m_anchor.bottom() + 6;
    }
    move(x, y);
}

int ListPopup::Next(int row, int step) const
{
    for (int at = row + step; at >= 0 && at < m_list->count(); at += step)
        if (!m_list->item(at)->data(RowPainter::Heading).toBool()) return at;
    return row;
}

void ListPopup::Take(int row)
{
    if (row < 0 || row >= m_list->count() || m_list->item(row)->data(RowPainter::Heading).toBool()) return;
    const int index = m_list->item(row)->data(RowPainter::Index).toInt();
    std::function<void()> run;
    if (index >= 0) run = m_entries[index].run;
    else run = [make = m_make, text = m_list->item(row)->text()] { make(text); };
    close();
    if (run) QTimer::singleShot(0, qApp, run);   // once the popup is gone: it may open a dialog
}

bool ListPopup::eventFilter(QObject* object, QEvent* e)
{
    if (e->type() == QEvent::KeyPress)
    {
        const auto* key = static_cast<QKeyEvent*>(e);
        const int row = m_list->currentRow();
        switch (key->key())
        {
        case Qt::Key_Return:
        case Qt::Key_Enter: Take(row); return true;
        case Qt::Key_Escape: close(); return true;
        case Qt::Key_Down: m_list->setCurrentRow(Next(row, 1)); return true;
        case Qt::Key_Up: m_list->setCurrentRow(Next(row, -1)); return true;
        default: break;
        }
    }
    return QFrame::eventFilter(object, e);
}

void ListPopup::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(QColor(0x3c, 0x3c, 0x40), 1));
    p.setBrush(QColor(0x24, 0x24, 0x26));
    p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 9, 9);
}
