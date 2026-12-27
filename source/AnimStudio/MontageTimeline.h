#pragma once

#include "GraphEdit.h"

#include <QElapsedTimer>
#include <QHash>
#include <QWidget>

class IconButton;
class PickButton;
class QPainter;
class QScrollBar;
class Workspace;

// The open montage over its time: its sections, its clips end to end, the events and ranges of its own, and what the clips
// bring along. Drag to move, drag the end of a clip to cut it, double-click to add, right-click for the rest.
class MontageTimeline : public QWidget
{
    Q_OBJECT
public:
    using Item = GraphEdit::Item;
    using Kind = GraphEdit::Item::Kind;

    static constexpr int HeadWidth = 132, RulerHeight = 44;

    MontageTimeline(Workspace& workspace, GraphEdit& graph, QWidget* parent = nullptr);

    void ShowAll();                                         // the whole montage from edge to edge
    void AddClip(const QString& clip, int before = -1);     // -1: behind the last one
    void PickClip(int before = -1);
    void AddAt(Kind kind, double time);                     // an event, a range or a section; asks for the name
    void Rename(const QPoint& globalPoint);                 // what is selected
    void Split(double time);

    // Where things are, in this widget.
    double XOf(double time) const;
    double TimeAt(double x) const;
    QRectF RectOf(const Item& item) const;
    QPointF BlendHandle(bool out) const;                    // null when there is none
    QString NextOf(int section) const;                      // what is written at its end

signals:
    void ClipAsked(const QString& clip);

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void showEvent(QShowEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void leaveEvent(QEvent*) override;
    void dragEnterEvent(QDragEnterEvent*) override;
    void dragMoveEvent(QDragMoveEvent*) override;
    void dragLeaveEvent(QDragLeaveEvent*) override;
    void dropEvent(QDropEvent*) override;
    bool event(QEvent*) override;

private:
    enum class RowKind { Sections, Clips, Events, Ranges, Told };
    enum class Doing { Nothing, Pressed, Items, Reorder, Blend, Scrub, Marquee, Pan };
    enum class What { Nothing, Item, BlendIn, BlendOut, Add, Told };
    enum class Edge { None, Start, End };

    struct Row { RowKind kind; int top, height; QString name; };
    struct Shape { Item item; QRectF rect; QString name; };
    struct Told { QRectF rect; QString name, from; double start, end; bool lasts; };     // an event of one of its clips
    struct Under { What what = What::Nothing; Item item; Edge edge = Edge::None; int told = -1; bool operator==(const Under&) const = default; };

    const Json& Montage() const;
    void Take();                                            // reads the montage and places everything
    void Place();
    void ShowBars();
    void Tick();
    double Room() const { return width() - HeadWidth - 24 - 56 - (!m_pieces.isEmpty() && m_pieces.last().whole <= 0.0 ? 36 : 0); }
    void Zoom(double by, double x);
    void Scroll(double from);
    const Row* RowAt(double y) const;
    const Row* RowOf(RowKind kind) const;
    Under At(const QPointF& point) const;
    int DropAt(double x) const;                             // before which clip something would go
    double RoundTime(double time) const;
    double Snap(double time, bool items, double* distance = nullptr) const;
    void Drag(const QPointF& to, Qt::KeyboardModifiers keys);
    void OpenMenu(const QPointF& at);
    void AskName(const QString& what, const QStringList& names, const QString& current, const QPoint& at, std::function<void(const QString&)> take);
    QList<double> Ends() const;                             // where it can end, with its blend
    double Lit(const QString& name, double time) const;     // 1 = told just now, fading

    void PaintSections(QPainter& p, const Row& row) const;
    void PaintClips(QPainter& p, const Row& row) const;
    void PaintClip(QPainter& p, const QRectF& rect, int index, bool chosen, bool lit) const;
    void PaintClipText(QPainter& p, const QRectF& rect, int index) const;
    void PaintEvents(QPainter& p, const Row& row) const;
    void PaintTold(QPainter& p, const Row& row) const;

    Workspace& m_workspace;
    GraphEdit& m_graph;

    IconButton *m_play, *m_loop;
    PickButton* m_speed;
    QScrollBar *m_across, *m_down;

    QString m_name;
    double m_length = 0.0, m_reach = 0.0;
    QList<MontageData::Piece> m_pieces;
    QList<MontageData::Section> m_sections;
    QList<Row> m_rows;
    QList<Shape> m_shapes;
    QList<Told> m_told;
    QHash<int, int> m_eventLanes, m_rangeLanes;             // things that would lie on each other go below each other
    QRectF m_add;                                           // the button behind the last clip
    int m_below = 0;

    double m_scale = 100.0, m_from = 0.0;                   // pixels a second, the time at the left edge
    bool m_all = true;

    Doing m_doing = Doing::Nothing;
    Qt::MouseButton m_button = Qt::NoButton;
    QPointF m_press, m_last;
    Under m_held, m_hovered;
    Json m_base;                                            // the montage when the drag began
    double m_heldTime = 0.0, m_heldEnd = 0.0, m_panFrom = 0.0, m_guide = -1.0;
    int m_drop = -1;                                        // where a clip that is dragged would go
    bool m_playedBefore = false;
    QList<Item> m_before;
    int m_gesture = 0;

    int m_heard = -1;                                       // the number of the last notify that was seen
    QHash<QString, qint64> m_lit;                           // when something was told
    QElapsedTimer m_clock;
};
