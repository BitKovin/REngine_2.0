#pragma once

#include "MetaFile.h"
#include "Widgets.h"

#include <QColor>

#include <functional>

class GraphEdit;
class QCompleter;
class QStandardItemModel;

// On or off.
class Switch : public QAbstractButton
{
    Q_OBJECT
public:
    explicit Switch(QWidget* parent = nullptr);
    QSize sizeHint() const override { return QSize(30, 18); }

protected:
    void paintEvent(QPaintEvent*) override;
    void enterEvent(QEnterEvent*) override { update(); }
    void leaveEvent(QEvent*) override { update(); }
};

// The pin of a row: filled when it is on the node too. A click puts it there and back.
class PinDot : public QAbstractButton
{
    Q_OBJECT
public:
    explicit PinDot(QWidget* parent = nullptr);
    void SetPin(const QColor& color, bool onNode, bool wired);
    QSize sizeHint() const override { return QSize(18, 24); }

protected:
    void paintEvent(QPaintEvent*) override;
    void enterEvent(QEnterEvent*) override { update(); }
    void leaveEvent(QEvent*) override { update(); }

private:
    QColor m_color;
    bool m_onNode = false, m_wired = false;
};

// A line of text that is worked out: its words in the colours of their types, what fits offered while it is typed, a mistake
// underlined where it is. Taken with Enter or on leaving it; Escape brings back what it was.
class ExpressionLine : public QLineEdit
{
    Q_OBJECT
public:
    ExpressionLine(const GraphEdit& graph, const QString& type, QWidget* parent = nullptr);

    void SetValue(const QString& text);                                  // not while it is typed in
    void SetMistake(const QString& message, int from = 0, int length = 0);
    void SetStates(bool rule) { m_rule = rule; }                         // of a transition: it may ask about states
    QSize sizeHint() const override { return QSize(80, 28); }

signals:
    void Edited(const QString& text);
    void Left();                                                         // with or without a change

protected:
    void keyPressEvent(QKeyEvent*) override;
    void focusInEvent(QFocusEvent*) override;
    void focusOutEvent(QFocusEvent*) override;

private:
    void Colour();
    void Offer();
    void Insert(const QString& word);
    void Take();
    int WordStart() const;

    const GraphEdit& m_graph;
    QString m_type, m_value, m_mistake;
    int m_from = 0, m_length = 0;
    bool m_rule = false, m_colours = false;
    QCompleter* m_offers;
    QStandardItemModel* m_words;
};

namespace GraphFields
{
    // Lists to choose from. `other`, when it is given, offers to write an expression.
    void PickBone(QWidget* at, const GraphEdit& graph, const QString& current, std::function<void(const QString&)> take);
    void PickName(QWidget* at, const QStringList& names, const QString& current, std::function<void(const QString&)> take, std::function<void()> other = nullptr);
    void PickClip(QWidget* at, const GraphEdit& graph, const QString& current, std::function<void(const QString&)> take, std::function<void()> other = nullptr);

    Json ReadTyped(const QString& text);                                 // "0.3" is a number, "true" a yes, the rest a text
}
