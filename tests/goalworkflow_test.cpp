#include <QTest>
#include "../GoalWorkflow.h"

using namespace AiAgent;

class GoalWorkflowTest : public QObject {
    Q_OBJECT

private slots:
    void testNormalizeLimits() {
        GoalLimits in{0, -1};
        GoalLimits out = normalizeGoalLimits(in);
        QCOMPARE(out.cycles, 3);
        QCOMPARE(out.reviewFixes, 3);

        in = GoalLimits{20, 15};
        out = normalizeGoalLimits(in);
        QCOMPARE(out.cycles, 10);
        QCOMPARE(out.reviewFixes, 10);

        in = GoalLimits{5, 2};
        out = normalizeGoalLimits(in);
        QCOMPARE(out.cycles, 5);
        QCOMPARE(out.reviewFixes, 2);
    }

    void testGoalPromptStages() {
        GoalRun goal;
        goal.objective = "Port AI feature to Pluminate Pro";
        goal.stage = GoalStage::Execute;
        goal.cycle = 1;
        goal.limits = GoalLimits{3, 3};

        QString prompt = goalPrompt(goal);
        QVERIFY(prompt.contains("Port AI feature to Pluminate Pro"));
        QVERIFY(prompt.contains("Goal cycle 1/3"));

        goal.stage = GoalStage::Review;
        prompt = goalPrompt(goal);
        QVERIFY(prompt.contains("Independently review the actual code"));
        QVERIFY(prompt.contains("{\"findings\":"));

        goal.stage = GoalStage::Fix;
        goal.reviewFixes = 1;
        prompt = goalPrompt(goal);
        QVERIFY(prompt.contains("Review fix pass 1/3"));

        goal.stage = GoalStage::Verify;
        prompt = goalPrompt(goal);
        QVERIFY(prompt.contains("audit"));
        QVERIFY(prompt.contains("{\"complete\":true|false"));
    }

    void testParseReviewReport() {
        const QString valid = R"({"findings":["Fix null pointer in AiRunner.cpp:45"],"evidence":"Inspected files and ran tests"})";
        GoalReviewReport report = parseReviewReport(valid);
        QVERIFY(report.isValid);
        QCOMPARE(report.findings.size(), 1);
        QCOMPARE(report.findings[0], QString("Fix null pointer in AiRunner.cpp:45"));
        QCOMPARE(report.evidence, QString("Inspected files and ran tests"));

        const QString markdownFenced = "```json\n" + valid + "\n```";
        report = parseReviewReport(markdownFenced);
        QVERIFY(report.isValid);
        QCOMPARE(report.findings.size(), 1);

        // Prose around a fenced report, and a report without evidence, must still format as findings.
        const QString prose = "Here is the review:\n```json\n" + valid + "\n```\nDone.";
        report = parseReviewReport(prose);
        QVERIFY(report.isValid);
        QCOMPARE(report.findings.size(), 1);

        const QString noEvidence = R"({"findings":["Fix null pointer in AiRunner.cpp:45"]})";
        report = parseReviewReport(noEvidence);
        QVERIFY(report.isValid);
        QCOMPARE(report.findings.size(), 1);
        QVERIFY(report.evidence.isEmpty());

        const QString invalid = "Not JSON at all";
        report = parseReviewReport(invalid);
        QVERIFY(!report.isValid);
    }

    void testParseVerifyReport() {
        const QString valid = R"({"complete":true,"requirements":[{"requirement":"Port AI feature","satisfied":true,"evidence":"Code exists and tests pass"}],"remaining":[]})";
        GoalVerifyReport report = parseVerifyReport(valid);
        QVERIFY(report.isValid);
        QVERIFY(report.complete);
        QCOMPARE(report.requirements.size(), 1);
        QVERIFY(report.requirements[0].satisfied);
        QVERIFY(report.remaining.isEmpty());

        const QString incomplete = R"({"complete":false,"requirements":[{"requirement":"Add tests","satisfied":false,"evidence":"Tests missing"}],"remaining":["Write unit tests"]})";
        report = parseVerifyReport(incomplete);
        QVERIFY(report.isValid);
        QVERIFY(!report.complete);
        QCOMPARE(report.remaining.size(), 1);
        QCOMPARE(report.remaining[0], QString("Write unit tests"));

        const QString fenced = "Audit result:\n```json\n" + valid + "\n```";
        report = parseVerifyReport(fenced);
        QVERIFY(report.isValid);
        QVERIFY(report.complete);
    }

    void testAdvanceGoalTransitions() {
        GoalRun goal;
        goal.objective = "Add new panel";
        goal.stage = GoalStage::Execute;
        goal.status = GoalStatus::Running;
        goal.cycle = 1;
        goal.reviewFixes = 0;
        goal.limits = GoalLimits{3, 3};

        // 1. Execute -> Review
        GoalRun next = advanceGoal(goal, "Implemented panel");
        QCOMPARE(next.stage, GoalStage::Review);
        QCOMPARE(next.steps.size(), 1);

        // 2. Review with findings -> Fix
        const QString reviewWithFindings = R"({"findings":["Missing null check"],"evidence":"Checked files"})";
        next = advanceGoal(next, reviewWithFindings);
        QCOMPARE(next.stage, GoalStage::Fix);
        QCOMPARE(next.reviewFixes, 1);
        QVERIFY(next.feedback.contains("Missing null check"));

        // 3. Fix -> Review
        next = advanceGoal(next, "Fixed null check");
        QCOMPARE(next.stage, GoalStage::Review);

        // 4. Review clean (no findings) -> Verify
        const QString cleanReview = R"({"findings":[],"evidence":"All good"})";
        next = advanceGoal(next, cleanReview);
        QCOMPARE(next.stage, GoalStage::Verify);

        // 5. Verify complete -> Completed
        const QString verified = R"({"complete":true,"requirements":[],"remaining":[]})";
        next = advanceGoal(next, verified);
        QCOMPARE(next.status, GoalStatus::Completed);
    }

    void testAdvanceGoalReviewLimitReached() {
        GoalRun goal;
        goal.stage = GoalStage::Review;
        goal.status = GoalStatus::Running;
        goal.reviewFixes = 3;
        goal.limits = GoalLimits{3, 3};

        const QString reviewWithFindings = R"({"findings":["Persistent bug"],"evidence":"Checked"})";
        GoalRun next = advanceGoal(goal, reviewWithFindings);
        QCOMPARE(next.status, GoalStatus::AwaitingReviewDecision);
        QVERIFY(next.message.contains("Review fix limit reached"));
    }
};

QTEST_MAIN(GoalWorkflowTest)
#include "goalworkflow_test.moc"
