#pragma once

#include "MetaFile.h"

#include <QList>
#include <QString>

#include <functional>

// What a montage file says, as it lies on the timeline, and changes to it that keep things together: a clip that gets
// shorter, faster or another place takes along what lies on it and moves what comes after it.
namespace MontageData
{
    using LengthOf = std::function<double(const QString& clip)>;              // seconds; 0 = the model has no such clip

    struct Piece
    {
        QString clip;
        double from = 0.0, to = 0.0, rate = 1.0;                              // the part of the clip
        double whole = 0.0;                                                   // how long the clip is
        double start = 0.0, end = 0.0;                                        // on the timeline
        double At(double time) const { return from + (time - start) * rate; } // of the clip
    };

    struct Section
    {
        int index = -1;                                                       // in the file; -1: what lies before the first one
        QString name;
        double start = 0.0, end = 0.0;
        QString next;                                                         // when it says so itself
        bool ends = false;                                                    // the montage ends with it
    };

    constexpr double Shortest = 0.02;                                         // that a clip can be cut to

    const Json& List(const Json& montage, const char* key);                   // empty when it has none
    QList<Piece> Pieces(const Json& montage, const LengthOf& lengthOf);
    double Length(const Json& montage, const LengthOf& lengthOf);
    QList<Section> Sections(const Json& montage, double length);              // in the order of the timeline

    // Other clips in the place of those there are. `was`: for each of them the number it had before, or -1.
    void SetClips(Json& montage, const Json& clips, const QList<int>& was, const LengthOf& lengthOf);
    void SetClip(Json& montage, int index, const Json& clip, const LengthOf& lengthOf);     // one of them is changed
    void InsertClip(Json& montage, int before, const Json& clip, const LengthOf& lengthOf);
    void MoveClip(Json& montage, int index, int before, const LengthOf& lengthOf);          // `before`: as they are numbered now
    void RemoveClips(Json& montage, QList<int> indices, const LengthOf& lengthOf);
    bool Split(Json& montage, double time, const LengthOf& lengthOf);                       // two clips where there was one
    void Trim(Json& montage, int index, bool start, double by, const LengthOf& lengthOf);   // `by`: seconds of the timeline

    void RenameSection(Json& montage, int index, const QString& name);        // also where others go on with it
    void RemoveSection(Json& montage, int index);
    QString FreshName(const Json& montage, const QString& wanted);            // of a section
    void Shift(Json& montage, const char* list, int index, double by, double length);       // an event, a range or a section
}
