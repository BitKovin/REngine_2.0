#include "Theme.h"

#include <QApplication>
#include <QFont>
#include <QHash>
#include <QPainter>
#include <QPalette>
#include <QStyleFactory>
#include <QStyleHints>
#include <QSvgRenderer>

namespace
{
    // On a square of 20, in lines of 1.5.
    const QHash<QString, QString>& Shapes()
    {
        static const QHash<QString, QString> shapes = {
            { "down", "<path d='M5 8l5 5 5-5'/>" },
            { "fold", "<path d='M8 5l5 5-5 5'/>" },
            { "find", "<circle cx='9' cy='9' r='5.5'/><path d='M13.2 13.2L17 17'/>" },
            { "plus", "<path d='M10 4v12M4 10h12'/>" },
            { "back", "<path d='M16 10H4.5M9.5 5l-5 5 5 5'/>" },
            { "forward", "<path d='M4 10h11.5M10.5 5l5 5-5 5'/>" },
            { "undo", "<path d='M7 5L3.5 8.5 7 12M4 8.5h8a4.5 4.5 0 0 1 0 9H9'/>" },
            { "redo", "<path d='M13 5l3.5 3.5L13 12M16 8.5H8a4.5 4.5 0 0 0 0 9h3'/>" },
            { "warn", "<path d='M10 3l8 14H2z' fill='INK'/><path d='M10 8.5v4M10 14.8v.2' stroke='#1b1b1c' stroke-width='1.8'/>" },
            { "play", "<path d='M6 4l10 6-10 6z' fill='INK'/>" },
            { "pause", "<path d='M7 5v10M13 5v10' stroke-width='3'/>" },
            { "loop", "<path d='M4 9a4 4 0 0 1 4-4h7M13 2.5L15.5 5 13 7.5M16 11a4 4 0 0 1-4 4H5M7 17.5L4.5 15 7 12.5'/>" },
            { "size", "<path d='M4 8V4h4M16 12v4h-4M4 4l12 12'/>" },
            { "move", "<path d='M10 2.5v15M2.5 10h15M8 4.5l2-2 2 2M8 15.5l2 2 2-2M4.5 8l-2 2 2 2M15.5 8l2 2-2 2'/>" },
            { "turn", "<path d='M16.5 10a6.5 6.5 0 1 1-2-4.7M15 2v3.5h-3.5'/>" },
            { "limits", "<path d='M4 16L15 4.5M4 16h13'/><path d='M12.6 7A12 12 0 0 1 16 16'/>" },
            { "grab", "<path d='M6 10V6.2a1.3 1.3 0 0 1 2.6 0V9 4.3a1.3 1.3 0 0 1 2.6 0V9 5.2a1.3 1.3 0 0 1 2.6 0V12c0 3.5-1.8 5.5-4.6 5.5-2.2 0-3.2-1-4.2-2.7L3 11.5c-.5-1 .9-1.9 1.7-1z'/>" },
            { "push", "<path d='M3 10h10M9.5 6.5L13 10l-3.5 3.5M17 4v12'/>" },
            { "shoot", "<circle cx='10' cy='10' r='5.5'/><path d='M10 2v4.5M10 13.5V18M2 10h4.5M13.5 10H18'/>" },
            { "eye", "<path d='M2.5 10S5.5 5 10 5s7.5 5 7.5 5-3 5-7.5 5-7.5-5-7.5-5z'/><circle cx='10' cy='10' r='2.2'/>" },
            { "stop", "<path d='M5.5 5.5h9v9h-9z' fill='INK'/>" },
            { "cross", "<path d='M5.5 5.5l9 9M14.5 5.5l-9 9'/>" },
            { "beside", "<circle cx='6.5' cy='5' r='2'/><path d='M3 17v-4a3.5 3.5 0 0 1 7 0v4z'/><path d='M13.5 7.500a2 2 0 1 0-1.200-3.600M13 10a3.500 3.500 0 0 1 4 3v4h-4' stroke-dasharray='2 2'/>" },
            { "mirror", "<path d='M10 3v14' stroke-dasharray='2 2.5'/><path d='M7 6v8H2zM13 6v8h5z'/>" },
            { "graph", "<rect x='2.500' y='3.500' width='5.500' height='4.500' rx='1'/><rect x='2.500' y='12' width='5.500' height='4.500' rx='1'/><rect x='12.500' y='7.500' width='5' height='5' rx='1'/><path d='M8 5.700c3 0 1.500 3.300 4.500 3.300M8 14.300c3 0 1.500-3.300 4.500-3.300'/>" },
            { "body", "<circle cx='10' cy='4.6' r='2.1'/><path d='M4.5 9h11M10 9v4.2M7 17.5l3-4.3 3 4.3'/>" },
            { "fit", "<path d='M3 5v10M17 5v10M6 10h8M8 7.5L5.5 10 8 12.5M12 7.5l2.5 2.5-2.5 2.5'/>" },
            { "hit", "<circle cx='10' cy='10' r='7.6' stroke-width='2.2'/><circle cx='10' cy='10' r='2.6' fill='INK' stroke='none'/>" },
        };
        return shapes;
    }
}

void Theme::Apply(QApplication& app)
{
    app.setStyle(QStyleFactory::create("Fusion"));
    app.styleHints()->setColorScheme(Qt::ColorScheme::Dark);

    QFont font("Segoe UI");
    font.setPixelSize(14);
    app.setFont(font);

    QPalette p;
    p.setColor(QPalette::Window, Back);
    p.setColor(QPalette::WindowText, Text);
    p.setColor(QPalette::Base, Field);
    p.setColor(QPalette::AlternateBase, Back);
    p.setColor(QPalette::ToolTipBase, Edge);
    p.setColor(QPalette::ToolTipText, Text);
    p.setColor(QPalette::Text, Text);
    p.setColor(QPalette::Button, Field);
    p.setColor(QPalette::ButtonText, Text);
    p.setColor(QPalette::Highlight, Chosen);
    p.setColor(QPalette::HighlightedText, Qt::white);
    p.setColor(QPalette::PlaceholderText, Faint);
    p.setColor(QPalette::Disabled, QPalette::Text, Faint);
    p.setColor(QPalette::Disabled, QPalette::ButtonText, Faint);
    app.setPalette(p);

    app.setStyleSheet(R"(
        QToolTip { background:#111; color:#dcdcde; border:1px solid #333336; padding:5px 7px; }
        QMenu { background:#242426; border:1px solid #111; padding:5px; }
        QMenu::item { padding:6px 28px 6px 12px; border-radius:5px; }
        QMenu::item:selected { background:#2b4f8f; }
        QMenu::item:disabled { color:#6f6f75; }
        QMenu::separator { height:1px; background:#38383b; margin:5px 8px; }
        QScrollBar:vertical { background:transparent; width:10px; margin:0; }
        QScrollBar::handle:vertical { background:#48484c; border-radius:3px; min-height:30px; margin:2px 2px; }
        QScrollBar:horizontal { background:transparent; height:10px; margin:0; }
        QScrollBar::handle:horizontal { background:#48484c; border-radius:3px; min-width:30px; margin:2px 2px; }
        QScrollBar::add-line, QScrollBar::sub-line, QScrollBar::add-page, QScrollBar::sub-page { background:none; width:0; height:0; }
    )");
}

void Theme::DrawIcon(QPainter& painter, const QString& name, const QRectF& rect, const QColor& color)
{
    QString shape = Shapes().value(name);
    shape.replace("INK", color.name());
    const QString svg = QString("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 20 20'><g fill='none' stroke='%1' "
        "stroke-width='1.5' stroke-linecap='round' stroke-linejoin='round'>%2</g></svg>").arg(color.name(), shape);
    QSvgRenderer renderer(svg.toUtf8());
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setOpacity(painter.opacity() * color.alphaF());
    renderer.render(&painter, rect);
    painter.restore();
}

QPixmap Theme::Icon(const QString& name, int size, const QColor& color, qreal pixelRatio)
{
    QPixmap pixmap(qRound(size * pixelRatio), qRound(size * pixelRatio));
    pixmap.setDevicePixelRatio(pixelRatio);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    DrawIcon(painter, name, QRectF(0, 0, size, size), color);
    return pixmap;
}
