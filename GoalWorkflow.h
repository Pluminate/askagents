#pragma once

#include "AiAdapters.h"
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>
#include <optional>

namespace AiAgent {

enum class GoalStage {
    Execute,
    Review,
    Fix,
    Verify
};

enum class GoalStatus {
    Running,
    RateLimited,
    AwaitingReviewDecision,
    Completed,
    Limited,
    Error,
    Cancelled
};

struct GoalLimits {
    int cycles = 3;
    int reviewFixes = 3;
};

const int kMaxGoalLimit = 10;
const int kMaxGoalFallbacks = 5;

struct GoalStep {
    GoalStage stage = GoalStage::Execute;
    CliAgent provider = CliAgent::Agy;
    QString output;
    QString error;
};

struct GoalReviewReport {
    QStringList findings;
    QString evidence;
    bool isValid = false;
};

struct GoalRequirementAudit {
    QString requirement;
    bool satisfied = false;
    QString evidence;
};

struct GoalVerifyReport {
    bool complete = false;
    QList<GoalRequirementAudit> requirements;
    QStringList remaining;
    bool isValid = false;
};

struct GoalRun {
    QString id;
    QString objective;
    GoalStatus status = GoalStatus::Running;
    GoalStage stage = GoalStage::Execute;
    GoalLimits limits;
    int cycle = 1;
    int reviewFixes = 0;
    int extraReviewFixes = 0;
    QString manualReview;
    int fallbacks = 0;
    QMap<GoalStage, CliAgent> providers;
    QList<GoalStep> steps;
    QString feedback;
    QString message;
    std::optional<CliAgent> limitedProvider;
    QString liveOutput;
};

GoalLimits normalizeGoalLimits(const GoalLimits &limits);
QString stageLabel(GoalStage stage);
QString statusLabel(GoalStatus status);

QString goalPrompt(const GoalRun &goal);
GoalReviewReport parseReviewReport(const QString &output);
GoalVerifyReport parseVerifyReport(const QString &output);
GoalRun advanceGoal(const GoalRun &goal, const QString &output);

} // namespace AiAgent
