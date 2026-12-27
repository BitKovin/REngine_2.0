#include "MontageData.h"

#include <algorithm>
#include <cmath>

namespace
{
    double Rounded(double time) { return std::round(time * 1000.0) / 1000.0; }

    Json& ListIn(Json& montage, const char* key)
    {
        if (!montage.contains(key) || !montage[key].is_array()) montage[key] = Json::array();
        return montage[key];
    }
}

namespace MontageData
{
    const Json& List(const Json& montage, const char* key)
    {
        static const Json none = Json::array();
        const auto found = montage.is_object() ? montage.find(key) : montage.end();
        return montage.is_object() && found != montage.end() && found->is_array() ? *found : none;
    }

    QList<Piece> Pieces(const Json& montage, const LengthOf& lengthOf)
    {
        QList<Piece> pieces;
        double at = 0.0;
        for (const Json& each : List(montage, "clips"))
        {
            Piece piece;
            piece.clip = Text(each, "clip");
            piece.whole = lengthOf(piece.clip);
            piece.rate = each.contains("rate") ? qMax(0.01, Number(each, "rate")) : 1.0;
            piece.from = qMax(0.0, Number(each, "from"));
            piece.to = each.contains("to") ? qMin(Number(each, "to"), piece.whole) : piece.whole;
            if (piece.to - piece.from < 0.001) { piece.from = 0.0; piece.to = piece.whole; }
            piece.start = at;
            piece.end = at += (piece.to - piece.from) / piece.rate;
            pieces.push_back(piece);
        }
        return pieces;
    }

    double Length(const Json& montage, const LengthOf& lengthOf)
    {
        const QList<Piece> pieces = Pieces(montage, lengthOf);
        return pieces.isEmpty() ? 0.0 : pieces.last().end;
    }

    QList<Section> Sections(const Json& montage, double length)
    {
        const Json& list = List(montage, "sections");
        QList<Section> sections;
        for (int i = 0; i < int(list.size()); ++i)
        {
            const Json& each = list[size_t(i)];
            Section section{ i, Text(each, "name"), qMax(0.0, Number(each, "at")) };
            section.next = Text(each, "next");
            section.ends = each.contains("next") && section.next.isEmpty();
            sections.push_back(section);
        }
        std::stable_sort(sections.begin(), sections.end(), [](const Section& a, const Section& b) { return a.start < b.start; });
        if (sections.isEmpty() || sections.first().start > 0.001) sections.prepend(Section());
        for (int i = 0; i < sections.size(); ++i) sections[i].end = i + 1 < sections.size() ? sections[i + 1].start : qMax(length, sections[i].start);
        return sections;
    }

    void SetClips(Json& montage, const Json& clips, const QList<int>& was, const LengthOf& lengthOf)
    {
        const QList<Piece> before = Pieces(montage, lengthOf);
        montage["clips"] = clips;
        const QList<Piece> after = Pieces(montage, lengthOf);
        const double oldEnd = before.isEmpty() ? 0.0 : before.last().end, end = after.isEmpty() ? 0.0 : after.last().end;
        if (before.isEmpty() || after.isEmpty()) return;

        // Which clip a time belongs to. What ends where the next clip begins belongs to the one before.
        const auto on = [&](double time, bool isEnd) {
            for (int i = 0; i < before.size(); ++i)
                if (isEnd ? time > before[i].start && time <= before[i].end + 0.0005 : time >= before[i].start - 0.0005 && time < before[i].end - 0.0005) return i;
            return isEnd ? 0 : int(before.size()) - 1;
        };
        // Where it went. Of a clip that was cut in two the half that has it; -1: the clip is gone.
        const auto nowOn = [&](int old, double at) {
            int found = -1;
            double least = 1e9;
            for (int i = 0; i < after.size() && i < was.size(); ++i)
            {
                if (was[i] != old) continue;
                const double off = qMax(0.0, qMax(after[i].from - at, at - after[i].to));
                if (off < least - 1e-9) { least = off; found = i; }
            }
            return found;
        };
        const auto moved = [&](double time, bool isEnd, bool* gone = nullptr) {
            if (time > oldEnd + 0.0005) return Rounded(end + time - oldEnd);
            const int old = on(time, isEnd);
            const int now = nowOn(old, before[old].At(time));
            if (gone) *gone = now < 0;
            if (now >= 0) return Rounded(after[now].start + (qBound(after[now].from, before[old].At(time), after[now].to) - after[now].from) / after[now].rate);
            // Without its clip it goes to where the next one begins that is left.
            for (int next = old + 1; next < before.size(); ++next)
                if (const int there = nowOn(next, before[next].from); there >= 0) return Rounded(after[there].start);
            return Rounded(end);
        };

        if (montage.contains("animationEvents"))
        {
            Json left = Json::array();
            for (Json event : List(montage, "animationEvents"))
            {
                bool gone = false;
                const double at = Number(event, "time");
                event["time"] = moved(at, at >= oldEnd - 0.0005, &gone);
                if (!gone) left.push_back(event);
            }
            montage["animationEvents"] = left;
        }
        if (montage.contains("ranges"))
        {
            Json left = Json::array();
            for (Json range : List(montage, "ranges"))
            {
                bool noStart = false, noEnd = false;
                const double from = moved(Number(range, "start"), false, &noStart), to = moved(Number(range, "end"), true, &noEnd);
                if (noStart && noEnd) continue;
                range["start"] = qMin(from, to);
                range["end"] = Rounded(qMax(qMax(from, to), qMin(from, to) + 0.01));
                left.push_back(range);
            }
            montage["ranges"] = left;
        }
        if (montage.contains("sections"))
        {
            Json left = Json::array();
            QList<double> taken;
            for (Json section : List(montage, "sections"))
            {
                bool gone = false;
                const double at = moved(Number(section, "at"), false, &gone);
                if (gone && (taken.contains(at) || at >= end - 0.0005)) continue;
                taken.push_back(at);
                section["at"] = at;
                left.push_back(section);
            }
            montage["sections"] = left;
        }
    }

    void SetClip(Json& montage, int index, const Json& clip, const LengthOf& lengthOf)
    {
        Json clips = List(montage, "clips");
        if (index < 0 || index >= int(clips.size())) return;
        // A clip that is not there has no length: what lies on it waits for the right name.
        if (lengthOf(Text(clips[size_t(index)], "clip")) <= 0.0 || lengthOf(Text(clip, "clip")) <= 0.0) { montage["clips"][size_t(index)] = clip; return; }

        QList<int> was;
        for (int i = 0; i < int(clips.size()); ++i) was.push_back(i);
        clips[size_t(index)] = clip;
        SetClips(montage, clips, was, lengthOf);
    }

    void InsertClip(Json& montage, int before, const Json& clip, const LengthOf& lengthOf)
    {
        const Json old = List(montage, "clips");
        before = before < 0 ? int(old.size()) : qMin(before, int(old.size()));
        Json clips = Json::array();
        QList<int> was;
        for (int i = 0; i <= int(old.size()); ++i)
        {
            if (i == before) { clips.push_back(clip); was.push_back(-1); }
            if (i < int(old.size())) { clips.push_back(old[size_t(i)]); was.push_back(i); }
        }
        SetClips(montage, clips, was, lengthOf);
    }

    void MoveClip(Json& montage, int index, int before, const LengthOf& lengthOf)
    {
        const Json old = List(montage, "clips");
        if (index < 0 || index >= int(old.size()) || before == index || before == index + 1) return;
        QList<int> was;
        for (int i = 0; i <= int(old.size()); ++i)
        {
            if (i == before) was.push_back(index);
            if (i < int(old.size()) && i != index) was.push_back(i);
        }
        Json clips = Json::array();
        for (const int each : was) clips.push_back(old[size_t(each)]);
        SetClips(montage, clips, was, lengthOf);
    }

    void RemoveClips(Json& montage, QList<int> indices, const LengthOf& lengthOf)
    {
        const Json old = List(montage, "clips");
        Json clips = Json::array();
        QList<int> was;
        for (int i = 0; i < int(old.size()); ++i)
            if (!indices.contains(i)) { clips.push_back(old[size_t(i)]); was.push_back(i); }
        SetClips(montage, clips, was, lengthOf);
    }

    bool Split(Json& montage, double time, const LengthOf& lengthOf)
    {
        const QList<Piece> pieces = Pieces(montage, lengthOf);
        for (int i = 0; i < pieces.size(); ++i)
        {
            if (time < pieces[i].start + Shortest || time > pieces[i].end - Shortest) continue;
            const Json old = List(montage, "clips");
            Json first = old[size_t(i)], second = first, clips = Json::array();
            first["to"] = second["from"] = Rounded(pieces[i].At(time));
            QList<int> was;
            for (int k = 0; k < int(old.size()); ++k)
            {
                if (k != i) { clips.push_back(old[size_t(k)]); was.push_back(k); continue; }
                clips.push_back(first);
                clips.push_back(second);
                was << k << k;
            }
            SetClips(montage, clips, was, lengthOf);
            return true;
        }
        return false;
    }

    void Trim(Json& montage, int index, bool start, double by, const LengthOf& lengthOf)
    {
        const QList<Piece> pieces = Pieces(montage, lengthOf);
        if (index < 0 || index >= pieces.size() || pieces[index].whole <= 0.0) return;
        const Piece& piece = pieces[index];
        const double least = Shortest * piece.rate;
        Json clip = List(montage, "clips")[size_t(index)];
        if (start)
        {
            const double from = Rounded(qBound(0.0, piece.from + by * piece.rate, qMax(0.0, piece.to - least)));
            if (from > 0.0) clip["from"] = from;
            else clip.erase("from");
        }
        else
        {
            const double to = Rounded(qBound(qMin(piece.whole, piece.from + least), piece.to + by * piece.rate, piece.whole));
            if (to < piece.whole - 0.0005) clip["to"] = to;
            else clip.erase("to");
        }
        SetClip(montage, index, clip, lengthOf);
    }

    void RenameSection(Json& montage, int index, const QString& name)
    {
        Json& sections = ListIn(montage, "sections");
        if (index < 0 || index >= int(sections.size())) return;
        const QString was = Text(sections[size_t(index)], "name");
        sections[size_t(index)]["name"] = name.toStdString();
        for (Json& section : sections)
            if (!was.isEmpty() && Text(section, "next") == was) section["next"] = name.toStdString();
    }

    // Who went on with it goes on with what follows.
    void RemoveSection(Json& montage, int index)
    {
        Json& sections = ListIn(montage, "sections");
        if (index < 0 || index >= int(sections.size())) return;
        const QString was = Text(sections[size_t(index)], "name");
        sections.erase(size_t(index));
        for (Json& section : sections)
            if (!was.isEmpty() && Text(section, "next") == was) section.erase("next");
        if (sections.empty()) montage.erase("sections");
    }

    QString FreshName(const Json& montage, const QString& wanted)
    {
        const auto used = [&](const QString& name) {
            for (const Json& section : List(montage, "sections")) if (Text(section, "name") == name) return true;
            return false;
        };
        QString name = wanted;
        for (int i = 2; used(name); ++i) name = QString("%1 %2").arg(wanted).arg(i);
        return name;
    }

    void Shift(Json& montage, const char* list, int index, double by, double length)
    {
        Json& all = ListIn(montage, list);
        if (index < 0 || index >= int(all.size())) return;
        Json& one = all[size_t(index)];
        if (one.contains("start"))
        {
            const double start = Number(one, "start"), end = Number(one, "end");
            by = qBound(-start, by, qMax(-start, length - end));
            one["start"] = Rounded(start + by);
            one["end"] = Rounded(end + by);
            return;
        }
        const char* key = one.contains("at") ? "at" : "time";
        one[key] = Rounded(qBound(0.0, Number(one, key) + by, length));
    }
}
