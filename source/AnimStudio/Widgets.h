#pragma once

#include <QAbstractButton>
#include <QLineEdit>
#include <QWidget>

// Enter ends typing, in every line of the app. A screen may have Enter and Escape as keys of its own: while something is
// typed they belong to the line. One that ends by itself has the property "ends itself".
class EndsTyping : public QObject
{
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject* object, QEvent* event) override;
};

class QLabel;
class QVBoxLayout;

// The few controls the app is made of. They paint themselves, so that every screen looks the same.

// A square button with an icon. Checked, it is blue behind a tool, or the icon itself is coloured.
class IconButton : public QAbstractButton
{
    Q_OBJECT
public:
    IconButton(const QString& icon, const QString& tip, int side = 32, int iconSide = 20, QWidget* parent = nullptr);

    void SetIcon(const QString& icon);
    void SetInk(const QColor& ink) { m_ink = ink; update(); }
    void SetCheckedInk(const QColor& ink) { m_checkedInk = ink; update(); }   // colours the icon in place of the ground
    void SetNumber(const QString& number);                                    // text beside the icon

    QSize sizeHint() const override;

signals:
    void Menu();   // right click

protected:
    void paintEvent(QPaintEvent*) override;
    void enterEvent(QEnterEvent*) override { update(); }
    void leaveEvent(QEvent*) override { update(); }
    void contextMenuEvent(QContextMenuEvent*) override { emit Menu(); }

private:
    QString m_icon, m_number;
    QColor m_ink, m_checkedInk;
    int m_side, m_iconSide;
};

// A few choices side by side, one of them on.
class Segment : public QWidget
{
    Q_OBJECT
public:
    Segment(const QStringList& names, bool small = false, QWidget* parent = nullptr);

    int Current() const { return m_current; }
    void SetCurrent(int index) { if (m_current != index) { m_current = index; update(); } }
    void SetAvailable(int index, bool available, const QString& tip = QString());

    QSize sizeHint() const override;

signals:
    void Picked(int index);

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void leaveEvent(QEvent*) override;
    bool event(QEvent*) override;

private:
    struct Choice { QString name, tip; bool available = true; };

    QRect RectOf(int index) const;
    int At(const QPoint& point) const;
    int WidthOf(int index) const;

    QList<Choice> m_choices;
    bool m_small;
    int m_current = 0, m_hovered = -1;
};

// A text with an arrow that opens a list: plain in a bar, or as a field of the panel.
class PickButton : public QAbstractButton
{
    Q_OBJECT
public:
    explicit PickButton(bool field, QWidget* parent = nullptr);

    void SetText(const QString& text);
    void SetIcon(const QString& icon) { m_icon = icon; update(); }       // before the text; then there is no arrow
    void SetKind(const QString& icon) { m_kind = icon; updateGeometry(); update(); }   // a small one before the text: what sort of thing this is
    void SetPlain(bool plain) { m_plain = plain; updateGeometry(); }     // without the arrow
    void SetInk(const QColor& ink) { m_ink = ink; update(); }
    void SetStrong(bool strong) { m_strong = strong; updateGeometry(); }
    void SetWidest(int width) { m_widest = width; }                      // a longer text is cut

    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent*) override;
    void enterEvent(QEnterEvent*) override { update(); }
    void leaveEvent(QEvent*) override { update(); }

private:
    QFont TextFont() const;

    QString m_icon, m_kind;
    QColor m_ink;
    bool m_field, m_strong = false, m_plain = false;
    int m_widest = 240;
};

// "Advanced" with its arrow: what it opens is shown while it is checked.
class FoldButton : public PickButton
{
    Q_OBJECT
public:
    explicit FoldButton(QWidget* parent = nullptr);
    QSize sizeHint() const override { return QSize(110, 28); }

protected:
    void paintEvent(QPaintEvent*) override;
};

// A number: drag it sideways, or click and type. Every drag and every typed number is one change to undo.
class NumberField : public QWidget
{
    Q_OBJECT
public:
    NumberField(const QString& unit, double low, double high, double perPixel, int decimals, QWidget* parent = nullptr);

    double Value() const { return m_value; }
    void SetValue(double value);
    void SetBounds(double low, double high) { m_low = low; m_high = qMax(low, high); }
    void SetSuffix(const QString& suffix) { m_suffix = suffix; update(); }       // right behind the number, like a degree sign
    void SetFewestDecimals(int decimals) { m_fewest = decimals; update(); }      // written even when they are zero
    void SetMistake(const QString& message);                                     // red around it, with the message as its tooltip
    void SetChanged(bool changed, const QString& was = QString());               // with an arrow that brings back what it was
    void SetTakesText(bool takes) { m_takesText = takes; }                      // what is typed may also be no number
    void Type();                                                                // as after a click
    bool IsBusy() const { return m_scrubbing || m_edit != nullptr; }

    QSize sizeHint() const override { return QSize(80, 30); }

signals:
    void Edited(double value, const QString& gesture);
    void Wrote(const QString& text);                                            // no number, for a field that takes text
    void Reset();

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    bool eventFilter(QObject*, QEvent*) override;   // Enter and Escape in the line that is typed in
    void enterEvent(QEnterEvent*) override { update(); }
    void leaveEvent(QEvent*) override { update(); }

private:
    QString Written() const;
    QRect ResetRect() const;
    void CloseEdit(bool take);
    void Take(double value, const QString& gesture);

    QString m_unit, m_suffix, m_mistake, m_gesture;
    double m_value = 0.0, m_low, m_high, m_perPixel, m_from = 0.0;
    int m_decimals, m_fewest = 0;
    bool m_changed = false, m_pressed = false, m_scrubbing = false, m_takesText = false;
    QPoint m_press;
    QLineEdit* m_edit = nullptr;
};

// A text to type in. What is typed is one change to undo, made with Enter or on leaving the field.
class TextField : public QLineEdit
{
    Q_OBJECT
public:
    explicit TextField(QWidget* parent = nullptr);

    void SetValue(const QString& text);                                  // not while it is typed in
    QSize sizeHint() const override { return QSize(80, 30); }

signals:
    void Edited(const QString& text);
    void Left();                                                         // Enter, Escape or a click elsewhere

protected:
    void keyPressEvent(QKeyEvent*) override;
    void focusOutEvent(QFocusEvent*) override;

private:
    void Take();

    QString m_value;
};

// What a joint may do (orange) and how far the clips turn it (white, red where they go beyond).
class LimitBar : public QWidget
{
    Q_OBJECT
public:
    LimitBar(double low, double high, QWidget* parent = nullptr);

    void SetLimits(double low, double high);
    void SetUsed(bool known, double low = 0.0, double high = 0.0);

    QSize sizeHint() const override { return QSize(80, 12); }

protected:
    void paintEvent(QPaintEvent*) override;

private:
    double m_low, m_high;
    double m_limitLow = 0.0, m_limitHigh = 0.0, m_usedLow = 0.0, m_usedHigh = 0.0;
    bool m_known = false;
};

class SlideBar : public QWidget
{
    Q_OBJECT
public:
    explicit SlideBar(int width, QWidget* parent = nullptr);

    void SetPart(double part);   // 0 to 1; not while it is dragged
    double Part() const { return m_part; }

    QSize sizeHint() const override { return size(); }

signals:
    void Moved(double part);

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;

private:
    void Follow(double x);

    double m_part = 0.0;
    bool m_dragged = false;
};

// The dark line between two parts of the window.
QWidget* EdgeLine(bool upright);

// A row of a panel: a name, then its fields.
constexpr int PanelLabel = 86;
QWidget* PanelRow(QVBoxLayout* into, const QString& label, const QList<QWidget*>& fields, QLabel** made = nullptr, int below = 8);
