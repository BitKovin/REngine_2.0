#pragma once

#include <QWidget>

// Shows the window of a running game inside the app. The game only draws: the mouse and the keyboard stay with this
// widget. (A disabled child window lets the mouse through to its parent.) Windows only.
class GameView : public QWidget
{
    Q_OBJECT
public:
    explicit GameView(QWidget* parent = nullptr);

    bool Attach(qint64 processId);                          // shows this game's window instead of the one before
    void Detach();
    bool IsAttached() const { return m_child != nullptr; }
    void SetMessage(const QString& message);                // what is written while there is no picture

    QPointF ToPixels(const QPointF& point) const { return point * devicePixelRatioF(); }

protected:
    void resizeEvent(QResizeEvent*) override;
    void showEvent(QShowEvent*) override;
    void paintEvent(QPaintEvent*) override;

private:
    void Fit();

    void* m_child = nullptr;                                // HWND of the game window
    QString m_message;
};
