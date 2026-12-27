#pragma once

#include <QFrame>
#include <QStyledItemDelegate>
#include <functional>

class QLineEdit;
class QListWidget;

struct ListEntry
{
    QString text;
    QString detail;                  // small, on the right
    std::function<void()> run;
    bool bad = false;                // a red mark before it
    QString words;                   // more to search in
    bool onlyFound = false;          // shown only once something is typed
    int depth = 0;                   // in a tree: below the one before it with less
    QString group;                   // a heading above the first one of it, while nothing is typed
};

// How the rows of every list look: a text, a small one on the right, blue when chosen.
class RowPainter : public QStyledItemDelegate
{
public:
    enum Role { Detail = Qt::UserRole, Bad, Index, Depth, Quiet, Heading };
    static constexpr int Height = 30;

    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override { return QSize(10, Height); }
    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;
};

// A list that opens at a control and closes with a choice. Long lists get a search line: type, then Enter.
class ListPopup : public QFrame
{
    Q_OBJECT
public:
    enum class Side { Below, Above };

    // `anchor` is what it opens at; `right` keeps their right edges together instead of the left ones.
    static ListPopup* Open(QWidget* anchor, const QList<ListEntry>& entries, bool search, int width, Side side = Side::Below, bool right = false,
        const QString& current = QString());

    // Offers what is typed as a new one, when no entry has that name.
    void OfferNew(const QString& what, std::function<void(const QString&)> make);
    void MoveTo(const QPoint& globalPoint);                 // opens there instead of at the control

protected:
    bool eventFilter(QObject*, QEvent*) override;
    void paintEvent(QPaintEvent*) override;

private:
    ListPopup(QWidget* parent, const QList<ListEntry>& entries, bool search, int width);
    void Fill();
    void Place();
    void Take(int row);
    int Next(int row, int step) const;                      // over the headings

    QList<ListEntry> m_entries;
    std::function<void(const QString&)> m_make;
    QLineEdit* m_search = nullptr;
    QListWidget* m_list;
    QRect m_anchor;                  // on the screen
    QString m_current;
    Side m_side = Side::Below;
    bool m_right = false;
};
