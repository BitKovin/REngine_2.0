#include "Widgets.h"

#include "Theme.h"

#include <QKeyEvent>
#include <QTimer>
#include <QApplication>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QToolTip>
#include <QVBoxLayout>

#include <cmath>

namespace
{
    QFont Sized(const QFont& base, int pixels, bool strong = false)
    {
        QFont font = base;
        font.setPixelSize(pixels);
        if (strong) font.setWeight(QFont::DemiBold);
        return font;
    }

    void Ground(QPainter& p, const QRectF& rect, qreal radius, const QColor& color)
    {
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawRoundedRect(rect, radius, radius);
    }

    constexpr int DragStart = 3;   // pixels before a press becomes a drag
}

// ---------------------------------------------------------------------------------------------------------------------

IconButton::IconButton(const QString& icon, const QString& tip, int side, int iconSide, QWidget* parent)
    : QAbstractButton(parent), m_icon(icon), m_ink(0xa5, 0xa5, 0xaa), m_side(side), m_iconSide(iconSide)
{
    setToolTip(tip);
    setFocusPolicy(Qt::NoFocus);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

void IconButton::SetIcon(const QString& icon)
{
    if (m_icon == icon) return;
    m_icon = icon;
    update();
}

void IconButton::SetNumber(const QString& number)
{
    if (m_number == number) return;
    m_number = number;
    updateGeometry();
    update();
}

QSize IconButton::sizeHint() const
{
    const int more = m_number.isEmpty() ? 0 : QFontMetrics(Sized(font(), 14, true)).horizontalAdvance(m_number) + 8;
    return QSize(m_side + more, m_side);
}

void IconButton::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);

    const bool coloured = m_checkedInk.isValid();
    if (isChecked() && !coloured)
        Ground(p, rect(), 8, Theme::Chosen);
    else if (isEnabled() && underMouse())
        Ground(p, rect(), 8, Theme::Field);

    QColor ink = isChecked() ? (coloured ? m_checkedInk : QColor(Qt::white)) : m_ink;
    if (!isEnabled()) ink.setAlphaF(0.4f);

    const qreal gap = (m_side - m_iconSide) / 2.0;
    Theme::DrawIcon(p, m_icon, QRectF(gap, gap, m_iconSide, m_iconSide), ink);

    if (!m_number.isEmpty())
    {
        p.setPen(ink);
        p.setFont(Sized(font(), 14, true));
        p.drawText(QRectF(m_side, 0, width() - m_side, height()), Qt::AlignVCenter | Qt::AlignLeft, m_number);
    }
}

// ---------------------------------------------------------------------------------------------------------------------

Segment::Segment(const QStringList& names, bool small, QWidget* parent) : QWidget(parent), m_small(small)
{
    for (const QString& name : names)
        m_choices.push_back({ name, QString(), true });
    setFont(Sized(font(), small ? 13 : 14));
    setMouseTracking(true);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

void Segment::SetAvailable(int index, bool available, const QString& tip)
{
    m_choices[index].available = available;
    m_choices[index].tip = tip;
    update();
}

int Segment::WidthOf(int index) const
{
    return fontMetrics().horizontalAdvance(m_choices[index].name) + (m_small ? 20 : 36);
}

QSize Segment::sizeHint() const
{
    int width = 6 + 2 * (int(m_choices.size()) - 1);
    for (int i = 0; i < m_choices.size(); ++i) width += WidthOf(i);
    return QSize(width, m_small ? 30 : 34);
}

QRect Segment::RectOf(int index) const
{
    int x = 3;
    for (int i = 0; i < index; ++i) x += WidthOf(i) + 2;
    return QRect(x, 3, WidthOf(index), height() - 6);
}

int Segment::At(const QPoint& point) const
{
    for (int i = 0; i < m_choices.size(); ++i)
        if (RectOf(i).contains(point)) return i;
    return -1;
}

void Segment::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    Ground(p, rect(), 8, Theme::Well);

    for (int i = 0; i < m_choices.size(); ++i)
    {
        const bool on = i == m_current;
        if (on) Ground(p, RectOf(i), 6, Theme::Raised);
        QColor ink = on ? QColor(Qt::white) : i == m_hovered && m_choices[i].available ? Theme::Text : Theme::Muted;
        if (!m_choices[i].available) ink.setAlphaF(0.45f);
        p.setPen(ink);
        p.drawText(RectOf(i), Qt::AlignCenter, m_choices[i].name);
    }
}

void Segment::mousePressEvent(QMouseEvent* e)
{
    const int index = At(e->position().toPoint());
    if (e->button() != Qt::LeftButton || index < 0 || index == m_current || !m_choices[index].available) return;
    SetCurrent(index);
    emit Picked(index);
}

void Segment::mouseMoveEvent(QMouseEvent* e)
{
    const int index = At(e->position().toPoint());
    if (index != m_hovered) { m_hovered = index; update(); }
}

void Segment::leaveEvent(QEvent*)
{
    m_hovered = -1;
    update();
}

bool Segment::event(QEvent* e)
{
    if (e->type() == QEvent::ToolTip)
    {
        const auto* help = static_cast<QHelpEvent*>(e);
        const int index = At(help->pos());
        if (index >= 0 && !m_choices[index].tip.isEmpty()) QToolTip::showText(help->globalPos(), m_choices[index].tip, this);
        else QToolTip::hideText();
        return true;
    }
    return QWidget::event(e);
}

// ---------------------------------------------------------------------------------------------------------------------

PickButton::PickButton(bool field, QWidget* parent) : QAbstractButton(parent), m_field(field)
{
    setFocusPolicy(Qt::NoFocus);
    setSizePolicy(field ? QSizePolicy::Expanding : QSizePolicy::Fixed, QSizePolicy::Fixed);
}

void PickButton::SetText(const QString& text)
{
    if (this->text() == text) return;
    setText(text);
    updateGeometry();
    update();
}

QFont PickButton::TextFont() const
{
    return Sized(font(), 14, m_strong);
}

namespace { constexpr int KindWidth = 23; }

QSize PickButton::sizeHint() const
{
    if (m_field) return QSize(m_icon.isEmpty() ? 80 : qMax(80, QFontMetrics(TextFont()).horizontalAdvance(text()) + 26 + 24), 30);
    return QSize(qMin(m_widest, QFontMetrics(TextFont()).horizontalAdvance(text()) + 1) + (m_plain ? 0 : 6 + 14) + (m_kind.isEmpty() ? 0 : KindWidth), 30);
}

void PickButton::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setFont(TextFont());

    const bool lit = isEnabled() && underMouse();
    if (m_field) Ground(p, rect(), 6, lit ? Theme::FieldHover : Theme::Field);
    if (!isEnabled()) p.setOpacity(0.5);

    const int inset = m_field ? 10 : 0, kind = m_kind.isEmpty() ? 0 : KindWidth;
    p.setPen(m_ink.isValid() ? m_ink : m_field ? QColor(0xe6, 0xe6, 0xe8) : Theme::Text);

    if (!m_icon.isEmpty())
    {
        const int wide = p.fontMetrics().horizontalAdvance(text());
        const int left = (width() - wide - 26) / 2;
        Theme::DrawIcon(p, m_icon, QRectF(left, (height() - 18) / 2.0, 18, 18), Theme::Text);
        p.drawText(QRect(left + 26, 0, wide + 4, height()), Qt::AlignVCenter, text());
        return;
    }

    const int room = width() - 2 * inset - kind - (m_plain ? 0 : 20);
    if (m_plain && lit) p.setPen(Qt::white);
    if (kind) Theme::DrawIcon(p, m_kind, QRectF(inset, (height() - 16) / 2.0, 16, 16), Theme::Muted);
    p.drawText(QRect(inset + kind, 0, room + 1, height()), Qt::AlignVCenter, p.fontMetrics().elidedText(text(), Qt::ElideRight, room + 1));
    if (!m_plain) Theme::DrawIcon(p, "down", QRectF(width() - inset - 14, (height() - 14) / 2.0, 14, 14), lit ? Theme::Text : QColor(0x85, 0x85, 0x8a));
}

FoldButton::FoldButton(QWidget* parent) : PickButton(false, parent)
{
    setText("Advanced");
    setCheckable(true);
    setFixedHeight(28);
}

void FoldButton::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    const QColor ink = underMouse() ? Theme::Text : QColor(0x85, 0x85, 0x8a);
    Theme::DrawIcon(p, isChecked() ? "down" : "fold", QRectF(-3, 7, 14, 14), ink);
    p.setPen(ink);
    p.drawText(QRect(17, 0, width() - 17, height()), Qt::AlignVCenter, text());
}

// ---------------------------------------------------------------------------------------------------------------------

NumberField::NumberField(const QString& unit, double low, double high, double perPixel, int decimals, QWidget* parent)
    : QWidget(parent), m_unit(unit), m_low(low), m_high(high), m_perPixel(perPixel), m_decimals(decimals)
{
    setCursor(Qt::SizeHorCursor);
    setFocusPolicy(Qt::TabFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

void NumberField::SetValue(double value)
{
    if (IsBusy() || m_value == value) return;
    m_value = value;
    update();
}

void NumberField::SetMistake(const QString& message)
{
    if (m_mistake == message) return;
    m_mistake = message;
    setToolTip(message);
    update();
}

void NumberField::SetChanged(bool changed, const QString& was)
{
    if (m_mistake.isEmpty()) setToolTip(changed ? was : QString());
    if (m_changed == changed) return;
    m_changed = changed;
    update();
}

// As many decimals as the number needs, up to those the field has.
QString NumberField::Written() const
{
    QString text = QString::number(m_value, 'f', m_decimals);
    if (text.contains('.'))
    {
        while (text.endsWith('0') && text.size() - text.indexOf('.') - 1 > m_fewest) text.chop(1);
        if (text.endsWith('.')) text.chop(1);
    }
    return text == "-0" ? QString("0") : text;
}

QRect NumberField::ResetRect() const
{
    return m_changed && isEnabled() ? QRect(width() - 27, 4, 22, height() - 8) : QRect();
}

void NumberField::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    Ground(p, rect(), 6, isEnabled() && (underMouse() || m_scrubbing) ? Theme::FieldHover : Theme::Field);

    if (!m_mistake.isEmpty() || hasFocus())
    {
        p.setPen(QPen(m_mistake.isEmpty() ? Theme::Accent : Theme::Bad, 1));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 5.5, 5.5);
    }
    if (m_edit) return;
    if (!isEnabled()) p.setOpacity(0.5);

    p.setPen(QColor(0xe6, 0xe6, 0xe8));
    p.drawText(QRect(10, 0, width() - 12, height()), Qt::AlignVCenter, Written() + m_suffix);

    int right = width() - 10;
    const QRect reset = ResetRect();
    if (!reset.isNull())
    {
        Theme::DrawIcon(p, "undo", QRectF(reset.center().x() - 7, height() / 2.0 - 7.5, 15, 15), Theme::Text);
        right = reset.left() - 3;
    }
    p.setFont(Sized(font(), 13));
    p.setPen(Theme::Faint);
    p.drawText(QRect(0, 0, right, height()), Qt::AlignVCenter | Qt::AlignRight, m_unit);
}

void NumberField::Take(double value, const QString& gesture)
{
    const double scale = std::pow(10.0, m_decimals);
    value = std::round(qBound(m_low, value, m_high) * scale) / scale;
    if (value == m_value) return;
    m_value = value;
    update();
    emit Edited(value, gesture);
}

void NumberField::mousePressEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton) return;
    if (ResetRect().contains(e->position().toPoint())) { emit Reset(); return; }
    m_pressed = true;
    m_press = e->position().toPoint();
    m_from = m_value;
}

void NumberField::mouseMoveEvent(QMouseEvent* e)
{
    const QPoint at = e->position().toPoint();
    if (!m_pressed)
    {
        setCursor(ResetRect().contains(at) ? Qt::ArrowCursor : Qt::SizeHorCursor);
        return;
    }
    if (!m_scrubbing)
    {
        if (qAbs(at.x() - m_press.x()) < DragStart) return;
        static int serial = 0;
        m_gesture = QString("scrub %1").arg(++serial);
        m_scrubbing = true;
    }
    const double finer = e->modifiers() & Qt::ShiftModifier ? 0.1 : 1.0;
    Take(m_from + (at.x() - m_press.x()) * m_perPixel * finer, m_gesture);
}

void NumberField::mouseReleaseEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton || !m_pressed) return;
    const bool dragged = m_scrubbing;
    m_pressed = m_scrubbing = false;
    update();
    if (!dragged) Type();
}

void NumberField::keyPressEvent(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) Type();
    else QWidget::keyPressEvent(e);
}

bool NumberField::eventFilter(QObject* object, QEvent* e)
{
    // Taken here: a line that is left lets the key through to the field, which would open it again.
    if (object == m_edit && e->type() == QEvent::KeyPress)
    {
        const int key = static_cast<QKeyEvent*>(e)->key();
        if (key == Qt::Key_Escape || key == Qt::Key_Return || key == Qt::Key_Enter)
        {
            CloseEdit(key != Qt::Key_Escape);
            return true;
        }
    }
    return QWidget::eventFilter(object, e);
}

void NumberField::Type()
{
    if (m_edit) return;
    m_edit = new QLineEdit(Written(), this);
    m_edit->setFrame(false);
    m_edit->setStyleSheet("QLineEdit { background:transparent; border:none; padding:0; }");
    m_edit->setGeometry(8, 1, width() - 16, height() - 2);
    connect(m_edit, &QLineEdit::editingFinished, this, [this] { CloseEdit(true); });
    m_edit->installEventFilter(this);
    m_edit->show();
    m_edit->setFocus();
    m_edit->selectAll();
    update();
}

void NumberField::CloseEdit(bool take)
{
    if (!m_edit) return;
    QLineEdit* edit = m_edit;
    m_edit = nullptr;   // hiding it finishes the editing again
    QString text = edit->text().trimmed();
    if (!m_takesText) text.replace(',', '.');
    text.remove(QChar(0x00b0));
    edit->hide();
    edit->deleteLater();
    bool number = false;
    const double value = text.toDouble(&number);
    clearFocus();   // the letters are shortcuts again
    if (take && number) Take(value, QString());
    else if (take && m_takesText && !text.isEmpty()) emit Wrote(text);
    update();
}

// ---------------------------------------------------------------------------------------------------------------------

bool EndsTyping::eventFilter(QObject* object, QEvent* event)
{
    if (event->type() != QEvent::ShortcutOverride && event->type() != QEvent::KeyPress) return false;
    auto* line = qobject_cast<QLineEdit*>(object);
    const int key = static_cast<QKeyEvent*>(event)->key();
    const bool enter = key == Qt::Key_Return || key == Qt::Key_Enter;
    const bool next = key == Qt::Key_Tab || key == Qt::Key_Backtab;
    if (!line || (!enter && !next && key != Qt::Key_Escape)) return false;
    if (event->type() == QEvent::ShortcutOverride) { event->accept(); return true; }

    // After the line itself has seen the key.
    if (enter && line->window()->windowType() != Qt::Popup && !line->property("ends itself").toBool())
        QTimer::singleShot(0, line, [line] { line->clearFocus(); });
    return false;
}

TextField::TextField(QWidget* parent) : QLineEdit(parent)
{
    setStyleSheet(QString("TextField { background:%1; color:#e6e6e8; border:1px solid %1; border-radius:6px; padding:0 8px; }"
        "TextField:hover { background:%2; border-color:%2; } TextField:focus { border-color:%3; }")
        .arg(Theme::Field.name(), Theme::FieldHover.name(), Theme::Accent.name()));
    setFixedHeight(30);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFocusPolicy(Qt::StrongFocus);
}

void TextField::SetValue(const QString& text)
{
    m_value = text;
    if (!hasFocus() && this->text() != text) { setText(text); setCursorPosition(0); }      // a long one shows its beginning
}

void TextField::Take()
{
    if (text() == m_value) return;
    m_value = text();
    emit Edited(m_value);
}

void TextField::keyPressEvent(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Escape) setText(m_value);
    if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) Take();
    if (e->key() == Qt::Key_Escape || e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) { clearFocus(); emit Left(); return; }
    QLineEdit::keyPressEvent(e);
}

void TextField::focusOutEvent(QFocusEvent* e)
{
    QLineEdit::focusOutEvent(e);
    Take();
    emit Left();
}

// ---------------------------------------------------------------------------------------------------------------------

LimitBar::LimitBar(double low, double high, QWidget* parent) : QWidget(parent), m_low(low), m_high(high)
{
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

void LimitBar::SetLimits(double low, double high)
{
    m_limitLow = low;
    m_limitHigh = high;
    update();
}

void LimitBar::SetUsed(bool known, double low, double high)
{
    m_known = known;
    m_usedLow = low;
    m_usedHigh = high;
    update();
}

void LimitBar::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    Ground(p, rect(), 3, QColor(0x23, 0x23, 0x25));

    const auto at = [this](double value) { return (qBound(m_low, value, m_high) - m_low) / (m_high - m_low) * width(); };
    const auto line = [&](double from, double to, const QColor& color)
    {
        if (to > from) Ground(p, QRectF(at(from), 4, qMax(2.0, at(to) - at(from)), 4), 2, color);
    };

    QColor allowed = Theme::Limit;
    allowed.setAlphaF(0.42f);
    Ground(p, QRectF(at(m_limitLow), 0, qMax(2.0, at(m_limitHigh) - at(m_limitLow)), 12), 3, allowed);

    if (!m_known) return;
    line(m_usedLow, m_usedHigh, Theme::Text);
    line(m_usedLow, qMin(m_usedHigh, m_limitLow), Theme::Bad);
    line(qMax(m_usedLow, m_limitHigh), m_usedHigh, Theme::Bad);
}

// ---------------------------------------------------------------------------------------------------------------------

SlideBar::SlideBar(int width, QWidget* parent) : QWidget(parent)
{
    setFixedSize(width, 24);
}

void SlideBar::SetPart(double part)
{
    part = qBound(0.0, part, 1.0);
    if (m_dragged || part == m_part) return;
    m_part = part;
    update();
}

void SlideBar::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const qreal x = 7 + m_part * (width() - 14), y = height() / 2.0;
    Ground(p, QRectF(0, y - 2, width(), 4), 2, Theme::Raised);
    Ground(p, QRectF(0, y - 2, x, 4), 2, Theme::Text);
    Ground(p, QRectF(x - 7, y - 7, 14, 14), 7, Qt::white);
}

void SlideBar::Follow(double x)
{
    m_part = qBound(0.0, (x - 7) / (width() - 14), 1.0);
    update();
    emit Moved(m_part);
}

void SlideBar::mousePressEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton) return;
    m_dragged = true;
    Follow(e->position().x());
}

void SlideBar::mouseMoveEvent(QMouseEvent* e)
{
    if (m_dragged) Follow(e->position().x());
}

void SlideBar::mouseReleaseEvent(QMouseEvent*)
{
    m_dragged = false;
}

// ---------------------------------------------------------------------------------------------------------------------

QWidget* EdgeLine(bool upright)
{
    auto* line = new QWidget;
    if (upright) line->setFixedWidth(1);
    else line->setFixedHeight(1);
    QPalette palette;
    palette.setColor(QPalette::Window, Theme::Edge);
    line->setPalette(palette);
    line->setAutoFillBackground(true);
    return line;
}

QWidget* PanelRow(QVBoxLayout* into, const QString& label, const QList<QWidget*>& fields, QLabel** made, int below)
{
    auto* row = new QWidget;
    auto* line = new QHBoxLayout(row);
    line->setContentsMargins(0, 1, 0, 1 + below);
    line->setSpacing(fields.size() > 2 ? 4 : 8);
    auto* text = new QLabel(label);
    text->setFixedWidth(PanelLabel - line->spacing());
    text->setStyleSheet("color:" + Theme::Muted.name());
    line->addWidget(text);
    for (QWidget* field : fields) line->addWidget(field, 1);
    into->addWidget(row);
    if (made) *made = text;
    return row;
}
