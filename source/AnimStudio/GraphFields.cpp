#include "GraphFields.h"

#include "GraphEdit.h"
#include "GraphPaint.h"
#include "ListPopup.h"
#include "Theme.h"

#include <QAbstractItemView>
#include <QCompleter>
#include <QInputMethodEvent>
#include <QListView>
#include <QPainter>
#include <QRegularExpression>
#include <QSet>
#include <QStandardItemModel>
#include <QTextLayout>

Switch::Switch(QWidget* parent) : QAbstractButton(parent)
{
    setCheckable(true);
    setFocusPolicy(Qt::NoFocus);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

void Switch::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF bar(1, (height() - 16) / 2.0, 28, 16);
    p.setPen(Qt::NoPen);
    p.setBrush(isChecked() ? Theme::Accent : underMouse() ? QColor(0x4a, 0x4a, 0x4e) : Theme::Raised);
    p.drawRoundedRect(bar, 8, 8);
    p.setBrush(isChecked() ? QColor(Qt::white) : QColor(0xb0, 0xb0, 0xb5));
    p.drawEllipse(QRectF(bar.left() + (isChecked() ? 14 : 2), bar.top() + 2, 12, 12));
}

PinDot::PinDot(QWidget* parent) : QAbstractButton(parent)
{
    setFocusPolicy(Qt::NoFocus);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

void PinDot::SetPin(const QColor& color, bool onNode, bool wired)
{
    m_color = color;
    m_onNode = onNode;
    m_wired = wired;
    setToolTip(wired ? "Wired" : onNode ? "On the node. Click: only here" : "Only here. Click: on the node too, to be wired");
    update();
}

void PinDot::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    GraphPaint::Dot(p, QPointF(6, height() / 2.0), m_onNode ? m_color : underMouse() ? QColor(0xa0, 0xa1, 0xa8) : QColor(0x5d, 0x5e, 0x64), m_onNode, Theme::Back);
}

// ---------------------------------------------------------------------------------------------------------------------

ExpressionLine::ExpressionLine(const GraphEdit& graph, const QString& type, QWidget* parent) : QLineEdit(parent), m_graph(graph), m_type(type)
{
    setStyleSheet(QString("ExpressionLine { background:%1; color:#e3e4e7; border:1px solid %1; border-radius:5px; padding:0 6px; }"
        "ExpressionLine:hover { background:%2; border-color:%2; } ExpressionLine:focus { background:%1; border-color:%3; }")
        .arg(Theme::Field.name(), Theme::FieldHover.name(), Theme::Accent.name()));
    QFont code("Consolas");
    code.setPixelSize(13);
    setFont(code);
    setFixedHeight(28);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFocusPolicy(Qt::StrongFocus);

    m_words = new QStandardItemModel(this);
    m_offers = new QCompleter(m_words, this);
    m_offers->setWidget(this);
    m_offers->setCaseSensitivity(Qt::CaseInsensitive);
    m_offers->setFilterMode(Qt::MatchContains);
    m_offers->setMaxVisibleItems(10);
    auto* list = new QListView;
    m_offers->setPopup(list);
    list->setItemDelegate(new RowPainter(list));
    list->setStyleSheet("QListView { background:#242426; border:1px solid #3c3c40; padding:4px; outline:none; }");
    list->setMinimumWidth(300);
    connect(m_offers, qOverload<const QString&>(&QCompleter::activated), this, &ExpressionLine::Insert);

    setProperty("ends itself", true);                       // Enter may only take a word from the list
    connect(this, &QLineEdit::textEdited, this, [this] { m_mistake.clear(); setToolTip(QString()); Colour(); Offer(); });
    connect(this, &QLineEdit::cursorPositionChanged, this, [this] { if (!m_colours) Colour(); });
}

void ExpressionLine::SetValue(const QString& text)
{
    m_value = text;
    if (hasFocus()) return;
    if (this->text() != text) { setText(text); setCursorPosition(0); }
    Colour();
}

void ExpressionLine::SetMistake(const QString& message, int from, int length)
{
    if (hasFocus()) return;
    m_mistake = message;
    m_from = from;
    m_length = length;
    setToolTip(message.isEmpty() && fontMetrics().horizontalAdvance(text()) > width() - 16 ? text() : message);
    Colour();
}

// A line edit has one colour of its own; the formats of an input method are the way to give it more.
void ExpressionLine::Colour()
{
    QList<QInputMethodEvent::Attribute> all;
    const auto mark = [&](int from, int length, const QTextCharFormat& format) { all.push_back(QInputMethodEvent::Attribute(QInputMethodEvent::TextFormat, from - cursorPosition(), length, format)); };
    const bool wrong = !m_mistake.isEmpty();
    for (const GraphPaint::Piece& piece : GraphPaint::Pieces(text(), m_graph))
    {
        QTextCharFormat format;
        format.setForeground(piece.color);
        if (wrong && (m_length <= 0 || (piece.from < m_from + m_length && piece.from + piece.length > m_from)))
        {
            format.setUnderlineStyle(QTextCharFormat::WaveUnderline);
            format.setUnderlineColor(Theme::Bad);
        }
        mark(piece.from, piece.length, format);
    }
    m_colours = true;
    QInputMethodEvent event(QString(), all);
    QLineEdit::inputMethodEvent(&event);
    m_colours = false;
}

int ExpressionLine::WordStart() const
{
    int at = cursorPosition();
    while (at > 0 && (text()[at - 1].isLetterOrNumber() || text()[at - 1] == '_')) --at;
    return at;
}

// What fits here: choices of the type that is asked for, variables, and what can be worked out.
void ExpressionLine::Offer()
{
    const int start = WordStart();
    const QString word = text().mid(start, cursorPosition() - start);
    if (word.isEmpty() || word[0].isDigit()) { m_offers->popup()->hide(); return; }

    m_words->clear();
    QSet<QString> there;
    QList<QStandardItem*> ranks[3];                         // the word itself, what begins with it, what has it inside
    const auto add = [&](const QString& name, const QString& detail, const QString& use = QString()) {
        if (there.contains(name)) return;
        there.insert(name);
        auto* item = new QStandardItem(name);
        item->setData(detail, RowPainter::Detail);
        item->setData(use, Qt::UserRole + 20);
        ranks[name.compare(word, Qt::CaseInsensitive) == 0 ? 0 : name.startsWith(word, Qt::CaseInsensitive) ? 1 : 2].push_back(item);
    };

    // Behind "weapon ==" come the entries of that enum.
    static const QRegularExpression compared("([A-Za-z_]\\w*)\\s*[=!]=\\s*$");
    const QRegularExpressionMatch before = compared.match(text().left(start));
    if (const Json* variable = before.hasMatch() ? m_graph.Known(before.captured(1)) : nullptr; variable && variable->contains("entries"))
        for (const Json& entry : (*variable)["entries"]) add(Text(entry), Text(*variable, "type"));

    for (const QString& name : m_graph.NamesOf(m_type)) add(name, m_type);
    for (const Json& input : m_graph.ValueInputs()) add(Text(input, "name"), Text(input, "type"));
    for (const Json& variable : m_graph.Variables()) add(Text(variable, "name"), Text(variable, "type"));
    for (const Json& function : m_graph.Functions())
        if (m_rule || !function.value("inRules", false)) add(Text(function, "name"), Text(function, "doc"), Text(function, "use"));
    for (const Json& variable : m_graph.Variables())
        if (variable.contains("entries")) for (const Json& entry : variable["entries"]) add(Text(entry), Text(variable, "type"));
    for (const char* sign : { "and", "or", "not" }) add(sign, QString());
    const bool whole = there.contains(word);
    for (const QList<QStandardItem*>& rank : ranks) for (QStandardItem* item : rank) m_words->appendRow(item);

    m_offers->setCompletionPrefix(word);
    const bool only = m_offers->completionCount() == 1 && m_offers->currentCompletion() == word;
    if (m_offers->completionCount() == 0 || only) { m_offers->popup()->hide(); return; }
    m_offers->complete(QRect(cursorRect().left(), 0, 340, height()));
    m_offers->popup()->setCurrentIndex(whole ? QModelIndex() : m_offers->completionModel()->index(0, 0));      // a whole word is not in need of one
}

void ExpressionLine::Insert(const QString& word)
{
    QString put = word;
    int back = 0;
    for (int i = 0; i < m_words->rowCount(); ++i)
        if (const QString use = m_words->item(i)->data(Qt::UserRole + 20).toString(); m_words->item(i)->text() == word && !use.isEmpty())
        {
            // Of a function, the cursor goes where its first value is written.
            const bool named = use.contains('"'), empty = use.endsWith("()");
            put = word + (named ? "(\"\")" : "()");
            back = named ? 2 : empty ? 0 : 1;
        }
    const int start = WordStart();
    setText(text().left(start) + put + text().mid(cursorPosition()));
    setCursorPosition(start + int(put.size()) - back);
    Colour();
}

void ExpressionLine::Take()
{
    const QString now = text().trimmed();
    if (now == m_value) return;
    m_value = now;
    emit Edited(now);
}

void ExpressionLine::keyPressEvent(QKeyEvent* e)
{
    const bool enter = e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter;
    if (enter && !m_offers->popup()->currentIndex().isValid()) m_offers->popup()->hide();
    if (m_offers->popup()->isVisible() && (enter || e->key() == Qt::Key_Escape || e->key() == Qt::Key_Tab)) { e->ignore(); return; }   // for the list
    if (e->key() == Qt::Key_Escape) setText(m_value);
    if (enter) Take();
    if (enter || e->key() == Qt::Key_Escape) { clearFocus(); return; }
    if (e->key() == Qt::Key_Space && e->modifiers() & Qt::ControlModifier) { Offer(); return; }
    QLineEdit::keyPressEvent(e);
}

void ExpressionLine::focusInEvent(QFocusEvent* e)
{
    QLineEdit::focusInEvent(e);
    m_offers->setWidget(this);
}

void ExpressionLine::focusOutEvent(QFocusEvent* e)
{
    QLineEdit::focusOutEvent(e);
    if (e->reason() == Qt::PopupFocusReason) return;
    m_offers->popup()->hide();
    Take();
    Colour();
    emit Left();
}

// ---------------------------------------------------------------------------------------------------------------------

void GraphFields::PickBone(QWidget* at, const GraphEdit& graph, const QString& current, std::function<void(const QString&)> take)
{
    QList<ListEntry> entries;
    for (const QString& bone : graph.NamesOf("bone"))
    {
        ListEntry entry{ bone, graph.IsVirtual(bone) ? "virtual" : QString(), [take, bone] { take(bone); } };
        entry.depth = graph.BoneDepth(bone);
        entries.push_back(entry);
    }
    ListPopup::Open(at, entries, true, qMax(340, at->width()), ListPopup::Side::Below, true, current);
}

void GraphFields::PickName(QWidget* at, const QStringList& names, const QString& current, std::function<void(const QString&)> take, std::function<void()> other)
{
    QList<ListEntry> entries;
    for (const QString& name : names) entries.push_back({ name.isEmpty() ? "None" : name, QString(), [take, name] { take(name); } });
    if (other) entries.push_back({ "Expression...", QString(), other });
    ListPopup::Open(at, entries, names.size() > 10, qMax(200, at->width()), ListPopup::Side::Below, true, current);
}

void GraphFields::PickClip(QWidget* at, const GraphEdit& graph, const QString& current, std::function<void(const QString&)> take, std::function<void()> other)
{
    QList<ListEntry> entries;
    if (other) entries.push_back({ "Expression...", QString(), other });
    for (const Json& clip : graph.Clips())
        entries.push_back({ Text(clip, "name"), GraphEdit::ClipDetail(clip), [take, name = Text(clip, "name")] { take(name); } });
    ListPopup::Open(at, entries, true, qMax(280, at->width()), ListPopup::Side::Below, true, current);
}

Json GraphFields::ReadTyped(const QString& text)
{
    const QString plain = text.trimmed();
    if (plain.isEmpty()) return Json();
    if (plain == "true" || plain == "false") return plain == "true";
    bool number = false;
    const double value = plain.toDouble(&number);
    if (!number) return plain.toStdString();
    return value == std::floor(value) && std::abs(value) < 1e9 ? Json(int(value)) : Json(value);
}
