#pragma once

#include "../AiAdapters.h"

#include <QJsonArray>
#include <QList>
#include <QString>
#include <QStringList>
#include <optional>

namespace AiAgent {

struct PlanStep {
    enum class Kind {
        Look,   // reads only
        Edit,   // changes files; with none named it may touch anything, or runs a build
        Review, // the reviewer goes over the uncommitted changes
        Git     // commits or pushes
    };
    enum class State { Waiting, Running, Done, Failed, Held };

    QString title;
    QString detail;    // what the agent is told to do
    QList<int> after;  // indexes of the steps it needs
    QStringList files; // what it touches, as far as known
    Kind kind = Kind::Edit;
    bool simple = false; // a small, cheap model will do

    State state = State::Waiting;
    std::optional<CliAgent> provider;
    QString model;
    QString activity; // the last thing it did
    QString note;     // how it ended, in a few words
    QString result;   // its answer
    qint64 startedMs = 0;
    qint64 endedMs = 0;
};

// A request split into steps, in an order that respects what needs what.
struct TaskPlan {
    static constexpr int kMaxSteps = 8;
    static constexpr int kMaxTogether = 3;

    QList<PlanStep> steps;

    // Each step needs the one before, so there is never more than one at work.
    bool sequential() const;
    // Waiting steps that can start now, beside those running. Two only work at once if both just
    // read, or if the files each touches are known and differ, whatever the planner thought.
    QList<int> ready() const;
    // Holds back everything that needs a step that failed or was held itself.
    void holdBlocked();
    int count(PlanStep::State state) const;
    QJsonArray toJson() const;

    static bool canRunTogether(const PlanStep &a, const PlanStep &b);
    // For a request that spells out its steps ("review the changes, then commit and push"), which needs
    // no AI to split. A lone commit or push is a plan of one step.
    static std::optional<TaskPlan> fromWords(const QString &request);
    // Whether it is big enough to be thought through and split by an agent first.
    static bool worthPlanning(const QString &request);
    static QString planningPrompt(const QString &request);
    // Nothing if the answer is not a usable plan of at least two steps. Commits nobody asked for are dropped.
    static std::optional<TaskPlan> fromAnswer(const QString &answer, const QString &request);

    static bool asksToCommit(const QString &request);
    static bool asksToPush(const QString &request);
    // Speaks of it, though perhaps not as something to do.
    static bool mentionsCommitting(const QString &request);
};

} // namespace AiAgent
