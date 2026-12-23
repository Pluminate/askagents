#include "GoalWorkflow.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <algorithm>

namespace AiAgent {

GoalLimits normalizeGoalLimits(const GoalLimits &limits) {
    const auto bounded = [](int value, int minimum, int fallback) {
        return (value > 0) ? std::min(kMaxGoalLimit, std::max(minimum, value)) : fallback;
    };
    GoalLimits out;
    out.cycles = bounded(limits.cycles, 1, 3);
    out.reviewFixes = bounded(limits.reviewFixes, 0, 3);
    return out;
}

QString stageLabel(GoalStage stage) {
    switch (stage) {
    case GoalStage::Execute: return "Executing goal";
    case GoalStage::Review: return "Reviewing code quality";
    case GoalStage::Fix: return "Fixing review findings";
    case GoalStage::Verify: return "Auditing completion";
    }
    return "Executing goal";
}

QString statusLabel(GoalStatus status) {
    switch (status) {
    case GoalStatus::Running: return "Running";
    case GoalStatus::RateLimited: return "Waiting for a provider (rate limited)";
    case GoalStatus::AwaitingReviewDecision: return "Waiting for your review decision";
    case GoalStatus::Completed: return "Goal completed";
    case GoalStatus::Limited: return "Limit reached — incomplete";
    case GoalStatus::Error: return "Stopped — unverified";
    case GoalStatus::Cancelled: return "Goal stopped";
    }
    return "Running";
}

QString goalPrompt(const GoalRun &goal) {
    QString context;
    const int startIdx = std::max(0, int(goal.steps.size()) - 8);
    for (int i = startIdx; i < goal.steps.size(); ++i) {
        const auto &s = goal.steps[i];
        if (!context.isEmpty()) context += "\n\n";
        context += QString("%1 (%2):\n%3").arg(stageLabel(s.stage), cliLabel(s.provider), s.output.right(12000));
    }

    const QString shared = QString(
        "Original goal (preserve every requirement):\n%1\n\n"
        "Read repository instructions and coding guidelines. Inspect the current workspace and changes directly; "
        "previous reports are context, not proof. Preserve unrelated user work.\n\n"
        "Recent work:\n%2\n\n"
        "Outstanding feedback:\n%3\n\n"
        "Manual review decision for this audit:\n%4\n\n"
    ).arg(
        goal.objective,
        !context.isEmpty() ? context : "(none)",
        !goal.feedback.isEmpty() ? goal.feedback : "(none)",
        !goal.manualReview.isEmpty() ? goal.manualReview : "(none)"
    );

    switch (goal.stage) {
    case GoalStage::Execute:
        return shared + QString("Goal cycle %1/%2. Plan and execute the entire goal, working through dependencies to completion. "
                               "Follow repository coding guidelines, run appropriate validation, and report changes, commands/results, and remaining requirements truthfully. "
                               "You may edit files and run commands. Do not claim completion without evidence.")
                            .arg(goal.cycle).arg(goal.limits.cycles);

    case GoalStage::Fix:
        return shared + QString("Review fix pass %1/%2. Fix the concrete review findings, follow coding guidelines, and run relevant validation. "
                               "Report what changed and any unresolved findings.")
                            .arg(goal.reviewFixes).arg(goal.limits.reviewFixes + goal.extraReviewFixes);

    case GoalStage::Review:
        return shared + "Independently review the actual code and diff for correctness, security, maintainability, resource handling, test coverage, "
                        "and compliance with repository coding guidelines. Inspect relevant files even if tool events did not record them. Do not edit. "
                        "Return ONLY JSON: {\"findings\":[\"concrete actionable finding with file/location and suggested fix\"],\"evidence\":\"files and changes inspected, checks performed, and rationale\"}. "
                        "Use an empty findings array only after inspecting the changes.";

    case GoalStage::Verify:
        return shared + "You are the goal orchestrator performing the final completion audit. Inspect the actual workspace and validation results against EVERY original requirement. "
                        "Independently check code quality and repository guideline compliance. Missing or uncertain evidence means incomplete. Do not edit. "
                        "Return ONLY JSON: {\"complete\":true|false,\"requirements\":[{\"requirement\":\"original requirement\",\"satisfied\":true|false,\"evidence\":\"specific files, checks, commands/results proving it, or what is missing\"}],\"remaining\":[\"actionable remaining work\"]}. "
                        "Completion requires all original requirements satisfied, successful validation and either a clean code quality review or explicit user acceptance after manual review. "
                        "If a manual review decision is provided, inspect its findings and rationale; it does not waive original requirements or validation. Report unresolved blockers truthfully.";
    }
    return shared;
}

static QJsonObject parseCleanJson(const QString &output) {
    const auto tryParse = [](const QString &text) {
        const QJsonDocument doc = QJsonDocument::fromJson(text.trimmed().toUtf8());
        return doc.isObject() ? doc.object() : QJsonObject();
    };

    const QString clean = output.trimmed();
    QJsonObject obj = tryParse(clean);
    if (!obj.isEmpty()) return obj;

    // Models sometimes prefix/suffix the JSON with prose or use a fence that
    // doesn't start at byte 0. Pull the fenced block, then fall back to the
    // first {...} span, instead of showing the raw JSON as an error.
    static const QRegularExpression fenceRe(
        QStringLiteral("```(?:json)?\\s*\\n([\\s\\S]*?)```"),
        QRegularExpression::CaseInsensitiveOption);
    const auto fm = fenceRe.match(output);
    if (fm.hasMatch()) {
        obj = tryParse(fm.captured(1));
        if (!obj.isEmpty()) return obj;
    }

    const int first = clean.indexOf(QLatin1Char('{'));
    const int last = clean.lastIndexOf(QLatin1Char('}'));
    if (first >= 0 && last > first) {
        obj = tryParse(clean.mid(first, last - first + 1));
        if (!obj.isEmpty()) return obj;
    }
    return {};
}

GoalReviewReport parseReviewReport(const QString &output) {
    GoalReviewReport report;
    const QJsonObject obj = parseCleanJson(output);
    if (obj.isEmpty()) return report;

    if (!obj.contains("findings") || !obj.value("findings").isArray()) return report;

    const QJsonArray arr = obj.value("findings").toArray();
    for (const auto &v : arr) {
        if (!v.isString()) return report;
        report.findings << v.toString();
    }
    // Evidence is requested, but findings alone are still a usable report.
    report.evidence = obj.value("evidence").toString();
    report.isValid = true;
    return report;
}

GoalVerifyReport parseVerifyReport(const QString &output) {
    GoalVerifyReport report;
    const QJsonObject obj = parseCleanJson(output);
    if (obj.isEmpty()) return report;

    if (!obj.contains("complete") || !obj.value("complete").isBool()) return report;
    if (!obj.contains("requirements") || !obj.value("requirements").isArray()) return report;

    report.complete = obj.value("complete").toBool();
    const QJsonArray reqs = obj.value("requirements").toArray();
    for (const auto &r : reqs) {
        const QJsonObject ro = r.toObject();
        GoalRequirementAudit audit;
        audit.requirement = ro.value("requirement").toString();
        audit.satisfied = ro.value("satisfied").toBool();
        audit.evidence = ro.value("evidence").toString();
        report.requirements.append(audit);
    }
    if (obj.contains("remaining") && obj.value("remaining").isArray()) {
        for (const auto &rem : obj.value("remaining").toArray()) {
            if (rem.isString()) report.remaining << rem.toString();
        }
    }
    report.isValid = true;
    return report;
}

GoalRun advanceGoal(const GoalRun &goal, const QString &output) {
    GoalRun next = goal;
    next.liveOutput.clear();

    GoalStep step;
    step.stage = goal.stage;
    step.provider = goal.providers.value(goal.stage, CliAgent::Agy);
    step.output = output;
    next.steps.append(step);

    if (goal.stage == GoalStage::Execute || goal.stage == GoalStage::Fix) {
        next.stage = GoalStage::Review;
        return next;
    }

    if (goal.stage == GoalStage::Review) {
        const GoalReviewReport report = parseReviewReport(output);
        if (!report.isValid) {
            next.status = GoalStatus::Error;
            next.message = "The reviewer returned an invalid report. Completion has not been verified.";
            return next;
        }
        if (report.findings.isEmpty()) {
            next.stage = GoalStage::Verify;
            next.feedback.clear();
            return next;
        }

        next.feedback = report.findings.join("\n");
        if (next.reviewFixes >= next.limits.reviewFixes + next.extraReviewFixes) {
            next.status = GoalStatus::AwaitingReviewDecision;
            next.message = "Review fix limit reached. Choose a different code executor, continue after manual review, or stop.";
            return next;
        }
        next.stage = GoalStage::Fix;
        next.reviewFixes += 1;
        return next;
    }

    if (goal.stage == GoalStage::Verify) {
        const GoalVerifyReport report = parseVerifyReport(output);
        if (!report.isValid) {
            next.status = GoalStatus::Error;
            next.message = "The audit returned an invalid verification report.";
            return next;
        }
        if (report.complete) {
            next.status = GoalStatus::Completed;
            next.message = "Goal requirements verified successfully.";
            return next;
        }
        if (next.cycle >= next.limits.cycles) {
            next.status = GoalStatus::Limited;
            next.message = "Cycle limit reached. Unresolved requirements remain.";
            return next;
        }
        next.cycle += 1;
        next.stage = GoalStage::Execute;
        next.feedback = report.remaining.join("\n");
        return next;
    }

    return next;
}

} // namespace AiAgent
