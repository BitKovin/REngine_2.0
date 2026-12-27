#pragma once

#include "MetaFile.h"

#include <QWidget>
#include <functional>

class IconButton;
class LimitBar;
class NumberField;
class PickButton;
class QLabel;
class QScrollArea;
class QVBoxLayout;
class Segment;
class Workspace;

// The selected part of the body and nothing else: its joint, its weight, and in a test what changed since it began.
// Without a selection: the body as a whole.
class BodyPanel : public QWidget
{
    Q_OBJECT
public:
    explicit BodyPanel(Workspace& workspace, QWidget* parent = nullptr);

private:
    // A number of the file and the field that shows it.
    struct Bound
    {
        NumberField* field;
        QString key, axis;                                  // hitbox[key] or hitbox[key][axis]
        double scale;                                       // the field shows metres as centimetres
        QLabel* label;
    };

    void Refresh();
    void RefreshPart(const Json& part);
    void Bind(NumberField* field, QLabel* label, const QString& key, const QString& axis = QString(), double scale = 1.0);
    double ValueOf(const Json& part, const Bound& bound) const;
    QWidget* Rule(QVBoxLayout* into, int above, int below);
    void PickJoint();
    void PickParent();

    Workspace& m_workspace;
    QList<Bound> m_bound;

    QLabel* m_title;
    IconButton* m_trouble;
    IconButton* m_mirror;
    Segment* m_when;
    QWidget* m_hitRow;
    QLabel* m_hitText;
    QWidget* m_part;                                        // everything of one part
    QWidget* m_whole;                                       // of the body
    NumberField* m_total;
    PickButton* m_build;

    QWidget* m_jointGroup;
    PickButton* m_joint;
    QWidget* m_swingRow;
    QLabel* m_twistLabel;
    QLabel* m_weightLabel;
    LimitBar* m_swingBar;
    LimitBar* m_twistBar;
    NumberField* m_weight;
    QWidget* m_fitRow;
    PickButton* m_fold;
    QWidget* m_advanced;
    QWidget* m_axesRow;
    QWidget* m_hingeSwingRow;
    PickButton* m_parent;
    QWidget* m_parentRow;
};
