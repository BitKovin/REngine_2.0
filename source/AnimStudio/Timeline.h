#pragma once

#include "ClipEdit.h"

#include <QSet>
#include <QWidget>
#include <functional>

class IconButton;
class PickButton;
class QScrollBar;
class Workspace;

// The time of the clip from left to right, and below it what the clip has: a row each for events, ranges, every foot and
// every curve. Drag to move, double-click to add, right-click for the rest. Wheel: nearer and farther.
class Timeline : public QWidget
{
    Q_OBJECT
public:
    using Kind = ClipEdit::Kind;
    using Item = ClipEdit::Item;

    static constexpr int HeadWidth = 240, RulerHeight = 44;

    Timeline(Workspace& workspace, ClipEdit& clip, QWidget* parent = nullptr);

    void AddAt(Kind kind, double time);                     // asks for the name; a range and an event start at `time`
    void AddCurve();
    void ShowAll();                                         // the whole clip from edge to edge
    // Asks for a name where `at` is: one that is in use, or a new one that is typed.
    void AskName(const QString& what, Kind kind, const QString& current, const QPoint& at, std::function<void(const QString&)> take);

    // Where things are, in this widget.
    double XOf(double time) const;
    double TimeAt(double x) const;
    QRectF RectOf(const Item& item) const;
    QPointF CurvePoint(int curve, double time, double value) const;

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void leaveEvent(QEvent*) override;
    bool event(QEvent*) override;

private:
    enum class RowKind { Events, Ranges, Foot, Curve, Add };
    enum class Doing { Nothing, Pressed, Items, Scrub, Marquee, Pan };
    using Edge = ClipEdit::Edge;

    struct Row { RowKind kind; int top, height, index; QString name; };
    struct Shape { Item item; QRectF rect; QString name; bool wrong = false; };       // rect: what can be taken hold of
    struct Under { std::optional<Item> item; Edge edge = Edge::None; };
    struct Scale { double low, high; };

    void Take();                                            // reads the clip and places everything
    void Place();
    void PlaceLanes();
    void ShowBars();
    void Tick();
    double Room() const { return width() - HeadWidth - 24 - 56; }
    void Zoom(double by, double x);
    void Scroll(double from);
    const Row* RowAt(double y) const;
    Under At(const QPointF& point) const;
    Scale ScaleOf(int curve) const;
    double ValueAt(const Row& row, double y) const;
    double RoundTime(double time) const;
    double Snap(double time, bool items, double* distance) const;
    double SnapValue(const Row& row, double value) const;
    void DragItems(const QPointF& to, Qt::KeyboardModifiers keys);
    void OpenMenu(const QPointF& at);
    void OpenAdd(const QPoint& at);

    void PaintRow(QPainter& p, const Row& row) const;
    void PaintCurve(QPainter& p, const Row& row) const;
    void PaintHead(QPainter& p, const Row& row) const;

    Workspace& m_workspace;
    ClipEdit& m_clip;

    IconButton* m_play;
    IconButton* m_loop;
    PickButton* m_speed;
    QScrollBar* m_across;
    QScrollBar* m_down;

    Json m_data;
    QString m_name;
    double m_length = 0.0, m_extent = 0.0;                  // of the clip, and with what lies after its end by mistake
    QStringList m_feet;
    QList<Row> m_rows;
    QList<Shape> m_shapes;
    QHash<int, int> m_eventLanes, m_rangeLanes;             // things that would lie on each other go below each other
    QSet<QString> m_folded;
    int m_below = 0;                                        // how high all rows are together

    double m_scale = 100.0, m_from = 0.0;                   // pixels a second, the time at the left edge
    bool m_all = true;                                      // the whole clip is shown, also after a change of the size

    Doing m_doing = Doing::Nothing;
    Qt::MouseButton m_button = Qt::NoButton;
    QPointF m_press, m_last;
    Under m_held, m_hovered;
    double m_heldTime = 0.0, m_heldEnd = 0.0, m_heldValue = 0.0, m_panFrom = 0.0, m_guide = -1.0;
    Scale m_heldScale{ 0.0, 1.0 };
    bool m_playedBefore = false;
    QList<Item> m_before;                                   // selected when a frame was begun with Ctrl
    int m_gesture = 0;
};
