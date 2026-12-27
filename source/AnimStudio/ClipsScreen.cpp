#include "ClipsScreen.h"

#include "ClipPanel.h"
#include "ModelView.h"
#include "Theme.h"
#include "Timeline.h"
#include "Widgets.h"
#include "Workspace.h"

#include <QApplication>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QShortcut>
#include <QSplitter>
#include <QVBoxLayout>

namespace
{
    constexpr double Frame = 1.0 / 30.0;
}

ClipsScreen::ClipsScreen(Workspace& workspace, ModelView* view, QWidget* parent)
    : QWidget(parent), m_workspace(workspace), m_clip(workspace), m_view(view)
{
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    m_split = new QSplitter(Qt::Vertical);
    m_split->setChildrenCollapsible(false);
    m_split->setHandleWidth(1);
    m_split->setStyleSheet("QSplitter::handle { background:" + Theme::Edge.name() + "; }");
    outer->addWidget(m_split);

    m_timeline = new Timeline(workspace, m_clip);
    m_panel = new ClipPanel(workspace, m_clip, *m_timeline);

    auto* upper = new QWidget;
    m_upper = new QHBoxLayout(upper);
    m_upper->setContentsMargins(0, 0, 0, 0);
    m_upper->setSpacing(0);
    m_upper->addWidget(MakeList());
    m_upper->addWidget(EdgeLine(true));
    m_upper->addWidget(EdgeLine(true));
    m_upper->addWidget(m_panel);
    m_split->addWidget(upper);
    m_split->addWidget(m_timeline);
    m_split->setStretchFactor(0, 1);
    m_split->setStretchFactor(1, 0);
    m_split->setSizes({ 690, 341 });

    connect(&workspace, &Workspace::Changed, this, &ClipsScreen::Refresh);

    const auto key = [this](const QKeySequence& keys, auto run) { connect(new QShortcut(keys, this), &QShortcut::activated, this, run); };
    key(Qt::Key_Space, [this] { m_workspace.SetPlaying(!m_workspace.IsPlaying()); });
    key(Qt::Key_L, [this] { m_workspace.SetLoops(!m_workspace.Loops()); });
    for (const Qt::Key next : { Qt::Key_Period, Qt::Key_Right }) key(next, [this] { Go(m_workspace.Time() + Frame); });
    for (const Qt::Key back : { Qt::Key_Comma, Qt::Key_Left }) key(back, [this] { Go(m_workspace.Time() - Frame); });
    key(Qt::Key_Home, [this] { Go(0.0); });
    key(Qt::Key_End, [this] { Go(m_workspace.Length()); });
    key(Qt::Key_Down, [this] { ShowNext(1); });
    key(Qt::Key_Up, [this] { ShowNext(-1); });
    key(Qt::Key_F, [this] { m_workspace.FrameSelected(); });
    key(Qt::Key_A, [this] { m_timeline->ShowAll(); });
    key(Qt::Key_F2, [this] { Rename(); });
    key(Qt::Key_Delete, [this] { m_clip.RemoveSelected(); });
    key(QKeySequence::Copy, [this] { m_clip.Copy(); });
    key(QKeySequence::Cut, [this] { m_clip.Copy(); m_clip.RemoveSelected(); });
    key(QKeySequence::Paste, [this] { m_clip.Paste(m_workspace.Time()); });
    key(Qt::Key_Escape, [this] {
        if (m_search->hasFocus() || !m_search->text().isEmpty()) { m_search->clear(); m_search->clearFocus(); }
        else m_clip.Select({});
    });
    key(QKeySequence::Find, [this] { m_search->setFocus(); m_search->selectAll(); });

    Refresh();
}

QWidget* ClipsScreen::MakeList()
{
    auto* side = new QWidget;
    side->setFixedWidth(239);
    auto* column = new QVBoxLayout(side);
    column->setContentsMargins(8, 8, 0, 8);
    column->setSpacing(6);

    m_search = new QLineEdit;
    m_search->setFocusPolicy(Qt::ClickFocus);
    m_search->setFixedHeight(30);
    m_search->setStyleSheet("QLineEdit { background:transparent; border:none; border-radius:6px; padding:0 8px 0 4px; } QLineEdit:hover, QLineEdit:focus { background:" + Theme::Field.name() + "; }");
    m_search->addAction(QIcon(Theme::Icon("find", 16, Theme::Muted, devicePixelRatioF())), QLineEdit::LeadingPosition);
    auto* line = new QHBoxLayout;
    line->setContentsMargins(0, 0, 8, 0);
    line->addWidget(m_search);
    column->addLayout(line);

    m_list = new QListWidget;
    m_list->setItemDelegate(new RowPainter(m_list));
    m_list->setFont(QApplication::font());                  // Windows has a smaller one for lists
    m_list->setFrameShape(QFrame::NoFrame);
    m_list->setFocusPolicy(Qt::NoFocus);                    // the arrow keys are for the clips wherever the focus is
    m_list->setStyleSheet("QListWidget { background:transparent; outline:none; }");
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_list->viewport()->setAutoFillBackground(false);
    m_list->viewport()->setContentsMargins(0, 0, 0, 0);
    column->addWidget(m_list, 1);

    connect(m_search, &QLineEdit::textChanged, this, [this] { m_listed.clear(); Fill(); });
    connect(m_search, &QLineEdit::returnPressed, this, [this] {
        if (m_list->count() > 0 && m_list->currentRow() < 0) Show(m_list->item(0)->text());
        m_search->clear();
        m_search->clearFocus();
    });
    connect(m_list, &QListWidget::itemPressed, this, [this](QListWidgetItem* item) { Show(item->text()); });
    return side;
}

void ClipsScreen::TakeView()
{
    m_upper->insertWidget(2, m_view, 1);
    m_view->show();
}

QByteArray ClipsScreen::Sizes() const { return m_split->saveState(); }
void ClipsScreen::SetSizes(const QByteArray& sizes) { if (!sizes.isEmpty()) m_split->restoreState(sizes); m_split->setHandleWidth(1); }

void ClipsScreen::Refresh()
{
    if (m_workspace.Shown() != Workspace::Screen::Clips) return;
    Fill();
}

// The clips with every typed word in their name or in that of an event, a range or a curve they have.
void ClipsScreen::Fill()
{
    const QStringList words = m_search->text().toLower().split(' ', Qt::SkipEmptyParts);
    QSet<QString> wrong;
    for (const Workspace::Mistake& mistake : m_workspace.Mistakes())
        if (!mistake.clip.isEmpty()) wrong.insert(mistake.clip);

    const Json additives = m_workspace.Additives();
    QStringList listed = { m_workspace.ModelPath() };
    QList<const Workspace::Clip*> clips;
    for (const Workspace::Clip& clip : m_workspace.Clips())
    {
        QString text = clip.name;
        if (const Json* data = words.isEmpty() ? nullptr : m_workspace.File().Clip(clip.name))
            for (const auto& [list, key] : { std::pair("animationEvents", "eventName"), std::pair("ranges", "name"), std::pair("curves", "name") })
                for (const Json& item : data->value(list, Json::array())) text += ' ' + Text(item, key);
        if (!std::all_of(words.begin(), words.end(), [&](const QString& word) { return text.contains(word, Qt::CaseInsensitive); })) continue;
        clips.push_back(&clip);
        listed.push_back(clip.name + (wrong.contains(clip.name) ? "!" : "") + (additives.contains(clip.name.toStdString()) ? "+" : ""));
    }

    if (listed != m_listed)
    {
        m_listed = listed;
        m_list->clear();
        for (const Workspace::Clip* clip : clips)
        {
            auto* item = new QListWidgetItem(clip->name, m_list);
            item->setData(RowPainter::Detail, (additives.contains(clip->name.toStdString()) ? "additive  " : "") + QString::number(clip->length, 'f', 2));
            item->setData(RowPainter::Bad, wrong.contains(clip->name));
        }
    }

    int current = -1;
    for (int i = 0; i < m_list->count(); ++i)
        if (m_list->item(i)->text() == m_workspace.ClipName()) current = i;
    if (current == m_list->currentRow() && current >= 0) return;
    m_list->setCurrentRow(current);
    if (current < 0) m_list->clearSelection();
    else m_list->scrollToItem(m_list->item(current));
}

void ClipsScreen::Show(const QString& clip)
{
    if (QWidget* typing = QApplication::focusWidget(); typing && typing != m_search) typing->clearFocus();   // what was typed is for the clip before
    if (clip != m_workspace.ClipName()) m_workspace.SetClip(clip);
}

void ClipsScreen::ShowNext(int by)
{
    if (m_list->count() == 0) return;
    const int row = m_list->currentRow() < 0 ? 0 : qBound(0, m_list->currentRow() + by, m_list->count() - 1);
    Show(m_list->item(row)->text());
}

void ClipsScreen::Go(double time)
{
    if (m_workspace.IsPlaying()) m_workspace.SetPlaying(false);
    m_workspace.SetTime(qBound(0.0, time, m_workspace.Length()));
}

void ClipsScreen::Rename()
{
    const auto item = m_clip.One();
    if (item) m_panel->Rename(m_timeline->mapToGlobal(m_timeline->RectOf(*item).toRect().topLeft()));
}

QList<ListEntry> ClipsScreen::Commands()
{
    QList<ListEntry> all;
    if (!m_workspace.IsShown()) return all;

    const double time = m_workspace.Time();
    const QString at = QString::number(time, 'f', 2);
    all.push_back({ "Add event", at, [this, time] { m_timeline->AddAt(ClipEdit::Kind::Event, time); } });
    all.push_back({ "Add range", at, [this, time] { m_timeline->AddAt(ClipEdit::Kind::Range, time); } });
    all.push_back({ "Add curve", "clip", [this] { m_timeline->AddCurve(); } });
    if (m_clip.HasOwnContacts()) all.push_back({ "Find foot contacts again", "clip", [this] { m_clip.FindContactsAgain(); } });
    all.push_back({ "Show the whole clip", "A", [this] { m_timeline->ShowAll(); } });
    all.push_back({ "Show the whole model", "F", [this] { m_workspace.FrameSelected(); } });

    const Json data = m_clip.Data();
    for (const auto& [kind, key, what] : { std::tuple(ClipEdit::Kind::Event, "eventName", "event"), std::tuple(ClipEdit::Kind::Range, "name", "range") })
    {
        const Json list = ClipEdit::List(data, kind);
        for (int i = 0; i < int(list.size()); ++i)
        {
            const double start = Number(list[size_t(i)], kind == ClipEdit::Kind::Event ? "time" : "start");
            all.push_back({ Text(list[size_t(i)], key), QString("%1 %2").arg(what).arg(start, 0, 'f', 2), [this, item = ClipEdit::Item{ kind, i }, start] {
                m_clip.Select({ item });
                Go(start);
            } });
        }
    }
    for (const Workspace::Clip& clip : m_workspace.Clips())
        all.push_back({ clip.name, "clip", [this, name = clip.name] { Show(name); } });
    for (const QString& place : m_workspace.Places())
        all.push_back({ place.left(1).toUpper() + place.mid(1), "place", [this, place] { m_workspace.SetPlace(place); }, false, QString(), true });
    return all;
}
