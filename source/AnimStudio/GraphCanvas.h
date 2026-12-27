#pragma once

#include "GraphEdit.h"

#include <QHash>
#include <QTransform>
#include <QWidget>

#include <optional>

class ExpressionLine;
class TextField;
struct ListEntry;

// The middle of the Graph screen. A pose graph: nodes with pins for poses and values, wired by dragging. A state machine:
// states with arrows, dragged from the edge of a state. A blend space: clips on a field. The wheel zooms where the mouse is,
// the right and the middle button move the paper, a double click opens what is inside.
class GraphCanvas : public QWidget
{
    Q_OBJECT
public:
    explicit GraphCanvas(GraphEdit& graph, QWidget* parent = nullptr);

    void ShowAll();                                         // or what is selected
    void Reveal();                                          // what is selected, when it is out of sight
    void SelectAll();
    void Remove();
    void Mute();
    void OpenSelected();                                    // what is inside, or the clip it plays
    void GoUp();
    void AddMenu(const QPoint& globalPoint);                // everything that can be put here
    struct Offer { QString title, group; Json fields; };
    QList<Offer> InputOffers(const QString& type = QString(), const QString& name = QString()) const;
    QList<ListEntry> Offers(const QPointF& at);             // the same as a list
    QPointF Middle() const { return ToGraph(rect().center()); }
    QPointF UnderMouse() const;                             // or the middle, when it is not here
    void AddClip(const QString& clip, const QPointF& at);
    void AddComment();                                      // round what is selected, or where the mouse is

    // For the tests: where things are, on the widget.
    QPoint PointOf(const QString& node) const;
    QPoint PinOf(const QString& node, const QString& path) const;                       // an empty path: the output
    QPoint ArrowPoint(int index) const;
    QRect CommentRect(const QString& id) const;
    QPoint PointOnField(const QPointF& at) const { return ToWidget(FieldToPaper(at)).toPoint(); }

signals:
    void GraphAsked(const QString& path, const QString& function = QString());   // the parent of a child graph, to be opened
    void ClipAsked(const QString& clip);                    // a double click on a node or a point that plays it

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void leaveEvent(QEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    bool event(QEvent*) override;
    void dragEnterEvent(QDragEnterEvent*) override;
    void dragMoveEvent(QDragMoveEvent*) override;
    void dropEvent(QDropEvent*) override;

private:
    struct Pin
    {
        QString path, label, type;                          // of an output the path is its name
        bool pose = false, out = false, wired = false, onlyValue = false;
        QPointF at;
        QRectF box;                                         // of its value, on the paper; empty when there is none
        Json value;                                         // what is written in the box
        QString written;
        QStringList entries;                                // of an enum that is known
    };
    struct Box
    {
        enum class Look { Node, Get, Sign, Output, Missing } look = Look::Node;
        QString id, title, sub, engineId, sign;
        QColor head;
        QRectF rect;
        double headHeight = 24.0;
        bool function = false;
        QList<Pin> pins;
    };
    struct Wire { int from = -1, fromPin = -1, to = -1, toPin = -1; };
    struct StateBox { QString name, sub, engineId; QRectF rect; };
    struct Arrow { QString from, to, label; int index = -1; bool off = false; QPointF a, b, middle; QRectF labelRect; };
    struct Comment { QString id, text; QColor color; QRectF rect; };
    enum class Doing { Nothing, Pan, Move, Resize, Marquee, Wire, NewArrow, Point, Place };

    void Refresh();
    void Lay();                                             // the places of everything, from the graph
    void LayPose();
    void LayMachine();
    void LayComments();
    void AddPins(Box& box, const Json& fields, const Json& object, const QString& path, const Json& pins, const QString& layer);
    QString SubOf(const Json& node) const;
    void Place(Box& box, const QPointF& at);
    void Paint(QPainter& p);
    void PaintPose(QPainter& p);
    void PaintBox(QPainter& p, const Box& box);
    void PaintComments(QPainter& p);
    void PaintMachine(QPainter& p);
    void PaintSpace(QPainter& p);
    void PaintTrail(QPainter& p);
    void PaintOwn(QPainter& p, const QPointF& at) const;    // the mark of what a child has another way than its parent
    QRectF ParentRect() const;                              // "child of guard", after the trail
    void Curve(QPainter& p, const QPointF& from, const QPointF& to, const QColor& color, bool pose, double opacity) const;

    QPointF ToGraph(const QPointF& point) const { return (point - m_origin) / m_zoom; }
    QPointF ToWidget(const QPointF& point) const { return point * m_zoom + m_origin; }
    QPointF FieldToPaper(const QPointF& at) const;
    QPointF PaperToField(const QPointF& at) const;
    struct Axis { double min = 0, max = 1; QString title; };
    std::optional<Axis> AxisOf(const char* which) const;    // of the open blend space; "y" is not always there
    QRectF FieldRect() const;
    QPointF OnField(const QPointF& paper) const;            // held inside, and as round as the axes need it
    void PlaceBySteps(const QList<int>& points);            // where their feet walk
    QPair<QString, QString> PlaceVariables() const;         // what the place of the open blend space comes from: x and y
    int BoxAt(const QPointF& at) const;
    bool PinAt(const QPointF& at, int* box, int* pin) const;
    int StateAt(const QPointF& at, bool* edge = nullptr) const;
    int CommentAt(const QPointF& at, Qt::Edges* edges = nullptr) const;    // its heading or an edge; the inside is paper
    double CommentHead() const;                             // how high the heading is: it can be read from far away
    QList<GraphEdit::Item> Carried() const;                 // what is selected, and what stands in the comments among it
    void Write(const QString& comment);                     // types in its heading
    int ArrowAt(const QPointF& at) const;
    int PointAt(const QPointF& at) const;
    QList<QPair<QString, GraphEdit::View>> Trail() const;   // begins with the name of the graph
    QList<QRectF> TrailRects() const;
    int TrailAt(const QPointF& at) const;
    bool Fits(const Pin& a, const Pin& b) const;            // a wire may go between them
    void EndWire(const QPoint& globalPoint);
    void EditValue(int box, int pin);
    void Write(int box, int pin);                           // an expression, typed on the node
    void Menu(const QPoint& globalPoint, const QPointF& at);
    void Remember();                                        // where the paper is, for this view
    void Zoom(double by, const QPointF& around);

    GraphEdit& m_graph;
    GraphEdit::View m_view;
    QList<Box> m_boxes;
    QList<Wire> m_wires;
    QList<StateBox> m_states;
    QList<Arrow> m_arrows;
    QList<Comment> m_comments;                              // the smaller ones over the larger ones
    QList<GraphEdit::Item> m_carried;
    Qt::Edges m_edges;

    double m_zoom = 1.0;
    QPointF m_origin;                                       // where 0, 0 of the paper is
    QHash<QString, QPair<double, QPointF>> m_places;        // of every view: the zoom, and the paper's point in the middle
    bool m_placed = false;

    Doing m_doing = Doing::Nothing;
    QPointF m_press, m_last;                                // on the widget
    QPointF m_owed;                                         // moved less than the grid
    bool m_moved = false, m_pressedOnly = false;
    QString m_gesture;
    int m_box = -1, m_pin = -1, m_hovered = -1, m_hoveredPin = -1;
    QString m_state;                                        // an arrow is dragged from here
    ExpressionLine* m_line = nullptr;
    TextField* m_heading = nullptr;                         // of a comment, while it is typed
};
