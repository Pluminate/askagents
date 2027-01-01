#include <QtTest/QtTest>
#include <QDir>
#include <QSettings>
#include <QScopeGuard>
#include <QFile>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QSignalSpy>
#include <QTemporaryDir>

#include "AiRunner.h"
#include "harness/AiDataPaths.h"
#include "harness/ComplexityClassifier.h"
#include "harness/ContextPacketBuilder.h"
#include "harness/HarnessOrchestrator.h"
#include "harness/HarnessSessionStore.h"
#include "harness/HarnessTypes.h"
#include "harness/Images.h"
#include "harness/InstructionComposer.h"
#include "harness/SkillStore.h"
#include "harness/MemoryStore.h"
#include "harness/ModelFacts.h"
#include "harness/TaskPlan.h"
#include "harness/ScopeContext.h"
#include "harness/ScreenshotCodeLocator.h"
#include "harness/WorktreeManager.h"

using namespace AiAgent;

class HarnessTest : public QObject {
    Q_OBJECT

private:
    [[nodiscard]] auto useFakeClis(const QString &binDir) {
        const QByteArray oldPath = qgetenv("PATH");
        qputenv("PATH", binDir.toUtf8() + ':' + oldPath);
        QFile profile(m_homeDir.filePath(QStringLiteral(".profile")));
        if (profile.open(QIODevice::WriteOnly)) profile.write("PATH=\"" + binDir.toUtf8() + ":$PATH\"\n");
        return qScopeGuard([this, oldPath] {
            qputenv("PATH", oldPath);
            QFile::remove(m_homeDir.filePath(QStringLiteral(".profile")));
            AiRunner::detectInstalledClis(true);
        });
    }

private slots:
    // A tick must not copy what the override file adds into the settings.
    void savingAnOptionLeavesTheInstructionsAlone() {
        QStandardPaths::setTestModeEnabled(true); // never the user's own override file
        const auto restore = qScopeGuard([] {
            QFile::remove(AiDataPaths::configFile());
            QStandardPaths::setTestModeEnabled(false);
        });
        QDir().mkpath(QFileInfo(AiDataPaths::configFile()).absolutePath());
        QFile file(AiDataPaths::configFile());
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(R"({"customInstructions":"from the file","enabledPresets":[]})");
        file.close();
        const QString before = QSettings().value("ai/harness/customGlobalInstructions").toString();

        HarnessOrchestrator orch;
        orch.setDefaultOption("solid", true);
        orch.addCustomPreset("mine-test", "Be brief.");
        orch.setDefaultOption("solid", false);
        QCOMPARE(QSettings().value("ai/harness/customGlobalInstructions").toString(), before);
        QVERIFY(HarnessConfig::load(QString()).enabledPresetIds.contains("mine-test"));
        QVERIFY(orch.removeCustomPreset("mine-test"));
        QVERIFY(!HarnessConfig::load(QString()).enabledPresetIds.contains("mine-test"));
        QCOMPARE(QSettings().value("ai/harness/customGlobalInstructions").toString(), before);
    }

    void initTestCase() {
        // Keep orchestrator tests out of the user's real ~/Library session store.
        QVERIFY(m_sessionDir.isValid());
        QVERIFY(m_worktreesDir.isValid());
        // Its own settings, and these tests answer the question the app can ask before a run.
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_sessionDir.filePath(QStringLiteral("settings")));
        QSettings().setValue(QStringLiteral("ai/harness/orchestratorMode"), QStringLiteral("suggest"));
        QSettings().setValue(QStringLiteral("ai/harness/autoRunOptIn"), true);
        qputenv("PL_AI_SESSION_DIR", m_sessionDir.path().toUtf8());
        qputenv("PL_AI_MEMORY_DIR", m_sessionDir.filePath("memory").toUtf8()); // not the user's own
        qputenv("PL_WORKTREES_DIR", m_worktreesDir.path().toUtf8());
        // Agents start through a login shell, whose profile can put the developer's real CLIs
        // ahead of the fakes. An empty HOME and a system-only PATH keep the tests off them.
        // The opt-in live tests need the real ones.
        QVERIFY(m_homeDir.isValid());
        if (!qEnvironmentVariableIsSet("PL_TEST_LIVE_CLI") && !qEnvironmentVariableIsSet("PL_TEST_LIVE_HANDOFF")
            && !qEnvironmentVariableIsSet("PL_TEST_FLUTTER_TASK")) {
            qputenv("HOME", m_homeDir.path().toUtf8());
            qputenv("SHELL", "/bin/sh");
            qputenv("PATH", "/usr/bin:/bin:/usr/sbin:/sbin");
        }
    }

    void testImagesForModelsThatCannotSee() {
        QTemporaryDir dir;
        const auto write = [&dir](const QString &name, const QByteArray &text) {
            QDir().mkpath(QFileInfo(dir.filePath(name)).path());
            QFile f(dir.filePath(name));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(text);
        };
        write("cache/opencode/models.json", R"({"opencode":{"models":{
            "sees":{"modalities":{"input":["text","image"]},"reasoning_options":[{"type":"effort","values":["low","high"]}]}, "blind":{"modalities":{"input":["text"]}}}}})");
        write("config/opencode/opencode.jsonc", "{\n  // mine\n  \"model\": \"opencode/sees\"\n}");
        write("codex/models_cache.json", R"({"models":[{"slug":"a","input_modalities":["text","image"]},{"slug":"b","input_modalities":["text"]}]})");
        write("codex/config.toml", "model = \"b\"\n");
        qputenv("XDG_CACHE_HOME", dir.filePath("cache").toUtf8());
        qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        qputenv("CODEX_HOME", dir.filePath("codex").toUtf8());
        const auto restore = qScopeGuard([] {
            for (const char *name : {"XDG_CACHE_HOME", "XDG_CONFIG_HOME", "CODEX_HOME"}) qunsetenv(name);
        });

        QVERIFY(modelSeesImages(CliAgent::OpenCode, "opencode/sees"));
        QVERIFY(modelSeesImages(CliAgent::OpenCode, "opencode/sees#high"));
        QVERIFY(modelSeesImages(CliAgent::OpenCode, QString())); // its configured default
        QVERIFY(!modelSeesImages(CliAgent::OpenCode, "opencode/blind"));
        QVERIFY(!modelSeesImages(CliAgent::OpenCode, "opencode/unheard-of"));
        QVERIFY(modelSeesImages(CliAgent::OpenCode, "opencode/sees-free")); // goes by the model it is made from
        QVERIFY(openCodeTakesEffort("opencode/sees", ReasoningEffort::Low, false));
        QVERIFY(!openCodeTakesEffort("opencode/sees", ReasoningEffort::Medium, true));
        QVERIFY(!openCodeTakesEffort("opencode/blind", ReasoningEffort::Low, true));
        QVERIFY(openCodeTakesEffort("opencode/unheard-of", ReasoningEffort::Low, true));
        QVERIFY(modelSeesImages(CliAgent::Codex, "a"));
        QVERIFY(!modelSeesImages(CliAgent::Codex, QString())); // config.toml says b
        QVERIFY(modelSeesImages(CliAgent::Claude, QString()));
        QVERIFY(modelSeesImages(CliAgent::Agy, QString()));

        // The saver budget starts with an OpenCode model; with images it gives way to one that sees.
        HarnessConfig cfg;
        cfg.budget = QStringLiteral("saver");
        cfg.budgetProfile.order = {CliAgent::OpenCode, CliAgent::Codex, CliAgent::Agy};
        cfg.budgetProfile.models = {{CliAgent::OpenCode, "opencode/blind"}, {CliAgent::Codex, "b"}, {CliAgent::Agy, "gemini"}};
        const RouterConfig router = AiModelRouter::defaultConfig();
        const QList<CliAgent> all = {CliAgent::OpenCode, CliAgent::Codex, CliAgent::Agy};
        HarnessSession session;
        const RouteProposal first = ComplexityClassifier::proposeRoute("what is this", session, cfg, router, all, 0, 1);
        QCOMPARE(first.provider, CliAgent::OpenCode);
        RouteProposal route = first;
        ComplexityClassifier::preferSighted(route, session, cfg, router, all, 1);
        QCOMPARE(route.provider, CliAgent::Agy);
        QCOMPARE(route.model, QStringLiteral("gemini"));
        QCOMPARE(ComplexityClassifier::chooseFallbackProvider(CliAgent::OpenCode, cfg, all, 1), CliAgent::Codex);
        QCOMPARE(ComplexityClassifier::chooseFallbackProvider(CliAgent::OpenCode, cfg, all, 1, true), CliAgent::Agy);
        // Nobody else sees, or the user chose: it stays, and the images are read for it.
        route = first;
        ComplexityClassifier::preferSighted(route, session, cfg, router, {CliAgent::OpenCode, CliAgent::Codex}, 1);
        QCOMPARE(route.provider, CliAgent::OpenCode);
        session.manualProvider = CliAgent::OpenCode;
        ComplexityClassifier::preferSighted(route, session, cfg, router, all, 1);
        QCOMPARE(route.provider, CliAgent::OpenCode);

        const QString shot = QFINDTESTDATA("shot.png");
        const QString prompt = "before\n" + imageBlock({"- `" + shot + "` (1 KB)", "- `/no/such (1).png` (2 KB)"}) + "\nafter";
        QCOMPARE(imagesIn(prompt), QStringList({shot, "/no/such (1).png"}));
        QStringList summary;
        const QString read = withImagesRead(prompt, &summary);
        QVERIFY(imagesIn(read).isEmpty());
        QVERIFY(read.startsWith("before\n<screenshot_ocr_text>") && read.endsWith("</screenshot_ocr_text>\nafter"));
        QVERIFY(read.contains("no text was found"));
        QCOMPARE(summary.size(), 2);
#ifdef Q_OS_MACOS
        QVERIFY2(read.contains("PLUM 4827"), qPrintable(read));
#endif
        QCOMPARE(withImagesRead("no images"), QStringLiteral("no images"));
    }

    void testPlanFromWords() {
        using Kind = PlanStep::Kind;
        const auto kinds = [](const QString &request) {
            QList<Kind> all;
            if (const auto plan = TaskPlan::fromWords(request)) for (const PlanStep &s : plan->steps) all << s.kind;
            return all;
        };
        const QList<Kind> none;
        QCOMPARE(kinds("review current changes then commit and push them"), (QList<Kind>{Kind::Review, Kind::Git}));
        const auto plan = TaskPlan::fromWords("review current changes then commit and push them ");
        QCOMPARE(plan->steps[0].title, QString("Review current changes"));
        QCOMPARE(plan->steps[1].title, QString("Commit and push"));
        QVERIFY(plan->steps[1].simple && plan->sequential());
        QCOMPARE(kinds("commit and push"), QList<Kind>{Kind::Git});
        for (const auto &[words, title] : {std::pair{"commit", "Commit"}, std::pair{"push", "Push"}}) {
            const auto one = TaskPlan::fromWords(words);
            QVERIFY2(one && one->steps.size() == 1, words);
            QCOMPARE(one->steps[0].kind, Kind::Git);
            QCOMPARE(one->steps[0].title, QString::fromLatin1(title));
        }
        QCOMPARE(kinds("can you please commit this"), QList<Kind>{Kind::Git});
        QCOMPARE(kinds("fix the login crash and commit it"), (QList<Kind>{Kind::Edit, Kind::Git}));
        QCOMPARE(kinds("review and fix the issues, then commit, then push"), (QList<Kind>{Kind::Edit, Kind::Git}));
        QCOMPARE(kinds("find where the title is set, then change it to Hello"), (QList<Kind>{Kind::Look, Kind::Edit}));
        QCOMPARE(kinds("fix the login crash"), none);
        QCOMPARE(kinds("fix the crash but do not commit"), none);
        QCOMPARE(kinds("fix the crash and don't commit it"), none);
        QCOMPARE(kinds("improve the commit message dialog"), none);
        QCOMPARE(kinds("add push notifications"), none);
        QCOMPARE(kinds("how do I commit and push?"), none);
        QCOMPARE(kinds("if the tests pass then commit"), none);
        QCOMPARE(kinds("explain what happens then"), none);
        // The words alone are not a request.
        for (const char *text : {"Commit button does nothing", "Push is broken", "commit and push buttons overlap", "Commit on save is slow",
                                 "push to remote fails with a timeout", "commit changes are lost when I switch branch", "fix it but do not automatically commit",
                                 "Add a commit button to the Git panel, wire it up, and write tests", "add buttons for pull and commit",
                                 "Redesign the pull request list, add filters, and write tests", "create a pull request list view",
                                 "add a menu with commit, push and pull", "run the tests before each commit", "Make commit and push faster",
                                 "add support for fetch, pull and push", "fix the toolbar for pull and push"}) {
            QVERIFY2(!TaskPlan::asksToCommit(text) && !TaskPlan::asksToPush(text), text);
            const auto plan = TaskPlan::fromWords(text);
            QVERIFY2(!plan || plan->steps.last().kind != Kind::Git, text);
        }
        struct Ask { const char *text; bool commit, push; };
        for (const Ask &ask : {Ask{"commit", true, false}, Ask{"push", false, true}, Ask{"push to origin main", false, true},
                               Ask{"commit this with message fix typo", true, false}, Ask{"commit all the changes and push to origin", true, true},
                               Ask{"commit anyway", true, false}, Ask{"commit and push anyway", true, true}, Ask{"git commit and git push", true, true},
                               Ask{"review the changes then push them", true, true}, Ask{"fix the crash and push", true, true},
                               Ask{"fix the commit dialog, then commit it", true, false}, Ask{"fix the crash and open a PR", true, true},
                               Ask{"fix them, then commit and push", true, true}, Ask{"1. fix the crash\n2. commit and push", true, true},
                               Ask{"add a chooser, a list and a page. Then commit everything.", true, false}, Ask{"don't push, just commit", true, false}}) {
            QVERIFY2(TaskPlan::asksToCommit(ask.text) == ask.commit && TaskPlan::asksToPush(ask.text) == ask.push, ask.text);
        }
        QCOMPARE(kinds("review the changes then push them"), (QList<Kind>{Kind::Review, Kind::Git}));
        QVERIFY(!TaskPlan::asksToPush("commit but don't push"));
        QVERIFY(TaskPlan::asksToCommit("commit but don't push"));
        QVERIFY(!TaskPlan::asksToCommit("clean up, without commit or push"));
    }

    void testAskingBeforeARunIsTurnedOffOnce() {
        const QString modeKey = QStringLiteral("ai/harness/orchestratorMode"), optInKey = QStringLiteral("ai/harness/autoRunOptIn");
        const QVariant mode = QSettings().value(modeKey), optIn = QSettings().value(optInKey);
        const auto restoreSettings = qScopeGuard([&] {
            const auto put = [](const QString &key, const QVariant &old) {
                if (old.isValid()) QSettings().setValue(key, old);
                else QSettings().remove(key);
            };
            put(modeKey, mode);
            put(optInKey, optIn);
        });
        QSettings().setValue(modeKey, QStringLiteral("suggest")); // as saved by an earlier version
        QSettings().remove(optInKey);
        QCOMPARE(HarnessConfig::load(QString()).orchestratorMode, OrchestratorMode::Auto);
        QSettings().setValue(modeKey, QStringLiteral("suggest")); // chosen afterwards
        QCOMPARE(HarnessConfig::load(QString()).orchestratorMode, OrchestratorMode::Suggest);
    }

    void testCommitAndPushKeepTheirStepWithStepsOff() {
        QTemporaryDir bin, proj;
        QVERIFY(bin.isValid() && proj.isValid());
        QFile script(bin.filePath(QStringLiteral("agy")));
        QVERIFY(script.open(QIODevice::WriteOnly));
        script.write("#!/bin/sh\n");
        script.close();
        QVERIFY(script.setPermissions(script.permissions() | QFileDevice::ExeUser));
        const auto restoreClis = useFakeClis(bin.path());
        QVERIFY(AiRunner::detectInstalledClis(true).contains(CliAgent::Agy));

        const QString stepsKey = QStringLiteral("ai/harness/planSteps"), modeKey = QStringLiteral("ai/harness/orchestratorMode");
        const QString optInKey = QStringLiteral("ai/harness/autoRunOptIn");
        const QVariant steps = QSettings().value(stepsKey), mode = QSettings().value(modeKey), optIn = QSettings().value(optInKey);
        const auto restoreSettings = qScopeGuard([&] {
            const auto put = [](const QString &key, const QVariant &old) {
                if (old.isValid()) QSettings().setValue(key, old);
                else QSettings().remove(key);
            };
            put(stepsKey, steps);
            put(modeKey, mode);
            put(optInKey, optIn);
        });
        QSettings().setValue(modeKey, QStringLiteral("suggest")); // nothing runs without an answer
        QSettings().setValue(optInKey, true);

        HarnessOrchestrator orch;
        orch.setPlanningSupported(true);
        orch.setProjectPath(proj.path());
        orch.setPlanSteps(false);
        const QString sid = orch.createSession(QStringLiteral("Git")); // named, so no agent is asked for a title
        QSignalSpy proposed(&orch, &HarnessOrchestrator::routeProposed);
        for (const auto &[prompt, title] : {std::pair{"commit", "Commit"}, std::pair{"push", "Push"}}) {
            proposed.clear();
            QVERIFY(orch.submitPrompt(sid, QString::fromLatin1(prompt)));
            QTRY_COMPARE(proposed.count(), 1);
            const TaskPlan *plan = orch.plan(sid);
            QVERIFY2(plan, prompt);
            QCOMPARE(plan->steps.size(), 1);
            QCOMPARE(plan->steps[0].kind, PlanStep::Kind::Git);
            QCOMPARE(plan->steps[0].title, QString::fromLatin1(title));
            orch.cancelPendingRoute(sid);
        }
        // Anything else stays in one piece.
        proposed.clear();
        QVERIFY(orch.submitPrompt(sid, QStringLiteral("commit and push")));
        QTRY_COMPARE(proposed.count(), 1);
        QVERIFY(!orch.plan(sid));
        orch.cancelPendingRoute(sid);
        orch.deleteSession(sid);
    }

    void testWorthPlanning() {
        QVERIFY(TaskPlan::worthPlanning("I want to make this app when mobile choosen exact same as Salatuk app with azan chooser, qibla, "
                                        "calendar hijri, alarms related to Azan etc"));
        QVERIFY(TaskPlan::worthPlanning("add dark mode to the settings and update the docs and write tests"));
        QVERIFY(TaskPlan::worthPlanning("Please do:\n1. rename the button\n2. fix the crash"));
        QVERIFY(!TaskPlan::worthPlanning("fix the login crash"));
        QVERIFY(!TaskPlan::worthPlanning("what does this project do, how is it built, and where are the tests?"));
        QVERIFY(!TaskPlan::worthPlanning("Continue from where you left off."));
        QVERIFY(!TaskPlan::worthPlanning("hi"));
    }

    void testPlanFromAnswer() {
        const QString answer = R"(Here it is: {"steps":[
            {"title":"wire it up","after":[2,3],"files":["app.cpp"],"kind":"edit"},
            {"title":"Models","files":["models.cpp"],"kind":"edit"},
            {"title":"Player","files":["./player/"],"kind":"edit"},
            {"title":"Commit","after":[1],"kind":"git"},
            {"title":"Run the tests","after":[4],"files":["models.cpp"],"kind":"check"}]})";
        auto plan = TaskPlan::fromAnswer(answer, "build the thing");
        QVERIFY(plan);
        QCOMPARE(plan->steps.size(), 4); // the commit nobody asked for is gone, and what waited for it waits for its needs
        QCOMPARE(plan->steps[0].title, QString("Models"));
        QCOMPARE(plan->steps[2].title, QString("Wire it up"));
        QCOMPARE(plan->steps[2].after, (QList<int>{0, 1}));
        QCOMPARE(plan->steps[3].after, QList<int>{2});
        QVERIFY(!plan->sequential());
        QCOMPARE(plan->ready(), (QList<int>{0, 1}));
        plan->steps[1].files = {"Models.cpp"}; // the same file on a Mac
        QCOMPARE(plan->ready(), QList<int>{0});
        plan->steps[1].files.clear(); // anything
        QCOMPARE(plan->ready(), QList<int>{0});
        plan->steps[0].state = PlanStep::State::Failed;
        plan->holdBlocked();
        QCOMPARE(plan->count(PlanStep::State::Held), 2);
        QCOMPARE(plan->ready(), QList<int>{1});

        const auto committed = TaskPlan::fromAnswer(answer, "build the thing and commit it");
        QCOMPARE(committed->steps.size(), 5);
        QVERIFY(committed->steps[4].kind == PlanStep::Kind::Git && committed->steps[4].after.size() == 4);

        // Work on the commit dialog is work, not a commit.
        const auto dialog = TaskPlan::fromAnswer(R"({"steps":[{"title":"Commit dialog layout","kind":"edit"},{"title":"Commit list filters","kind":"edit"}]})",
                                                 "Add a commit dialog to the Git panel, wire it up, and write tests");
        QVERIFY(dialog && dialog->steps.size() == 2 && dialog->steps[0].kind == PlanStep::Kind::Edit && dialog->steps[1].kind == PlanStep::Kind::Edit);

        QVERIFY(!TaskPlan::fromAnswer("no idea", "x"));
        QVERIFY(!TaskPlan::fromAnswer(R"({"steps":[{"title":"Only one"}]})", "x"));
        QVERIFY(!TaskPlan::fromAnswer(R"({"steps":[{"title":"A","after":[2]},{"title":"B","after":[1]}]})", "x"));
        QVERIFY(!TaskPlan::fromAnswer(R"({"steps":[{"title":"A","after":[7]},{"title":"B"}]})", "x"));
    }

    void testComplexityClassification() {
        const auto trivial = ComplexityClassifier::classify(QStringLiteral("Fix typo in README.md"));
        QCOMPARE(trivial.complexity, TaskComplexity::Trivial);
        QCOMPARE(trivial.tier, ModelTier::Fast);

        const auto medium = ComplexityClassifier::classify(
            QStringLiteral("Implement a new unit test for MainWindow.cpp and EditorView.cpp"));
        QCOMPARE(medium.complexity, TaskComplexity::Medium);
        QCOMPARE(medium.tier, ModelTier::Balanced);

        const auto high = ComplexityClassifier::classify(
            QStringLiteral("Refactor the concurrency architecture across the codebase to eliminate deadlocks"));
        QCOMPARE(high.complexity, TaskComplexity::High);
        QCOMPARE(high.tier, ModelTier::Reasoning);
    }

    void testLargeAttachedContextDoesNotEscalateTask() {
        HarnessConfig hcfg;
        RouterConfig rcfg = AiModelRouter::defaultConfig();
        const QList<CliAgent> installed = {CliAgent::Agy};

        // A selected commit/file/image can add a large context block, but the
        // request itself is still a small UI change and must not be routed as
        // "large context" + High reasoning.
        const RouteProposal prop = ComplexityClassifier::proposeRoute(
            QStringLiteral("Check why the solid button is not aligned; place it before the image and the commit, "
                           "shorten the commit label, ellipsize from the middle, and show its title on hover."),
            HarnessSession{}, hcfg, rcfg, installed, 60000);
        QVERIFY(prop.complexity != TaskComplexity::High);
        QVERIFY(!prop.reason.contains(QStringLiteral("large context"), Qt::CaseInsensitive));

        // Architectural requests still escalate normally.
        const auto architectural = ComplexityClassifier::classify(
            QStringLiteral("Refactor the concurrency architecture across the codebase"));
        QCOMPARE(architectural.complexity, TaskComplexity::High);
        QCOMPARE(architectural.tier, ModelTier::Reasoning);
    }

    void testReviewAndVerifyAreOptInByDefault() {
        HarnessConfig cfg;
        QVERIFY(!cfg.reviewEnabledByDefault);
        QVERIFY(!cfg.verifyEnabledByDefault);
        HarnessSession session;
        QVERIFY(!session.reviewEnabled);
        QVERIFY(!session.verifyEnabled);
    }

    void testWorkflowInstructionsArePresets() {
        const auto presets = HarnessConfig::builtInPresets();
        const auto findPreset = [&presets](const QString &id) -> const InstructionPreset * {
            for (const InstructionPreset &p : presets) {
                if (p.id == id) return &p;
            }
            return nullptr;
        };
        const InstructionPreset *review = findPreset(QStringLiteral("review"));
        const InstructionPreset *verify = findPreset(QStringLiteral("verify"));
        const InstructionPreset *verifyUi = findPreset(QStringLiteral("verify_ui"));
        QVERIFY(review && review->isReviewFlag && review->isWorkflowFlag());
        QVERIFY(verify && verify->isVerifyFlag && verify->isWorkflowFlag());
        QVERIFY(verifyUi && verifyUi->isVerifyUiFlag && verifyUi->isWorkflowFlag());
        QVERIFY(!review->defaultEnabled);
        QVERIFY(!verify->defaultEnabled);
        QVERIFY(!verifyUi->defaultEnabled);

        // Workflow presets drive orchestrator stages; they must not be injected
        // as prompt text via the common instructions preamble.
        HarnessConfig cfg;
        const QString preamble = InstructionComposer::composePreamble(
            cfg, {QStringLiteral("review"), QStringLiteral("verify"), QStringLiteral("verify_ui")}, false);
        QVERIFY(preamble.contains(QStringLiteral("another AI session may be working in this folder at the same time")));
        QVERIFY2(!preamble.contains(QStringLiteral("- [")), qPrintable(preamble)); // how a preset line starts
    }

    void testWorkflowInstructionsSyncWithSessionFlags() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        HarnessOrchestrator orch;
        orch.setProjectPath(dir.path());
        const QString sid = orch.createSession(QStringLiteral("Workflow flags"));

        orch.setSessionPresetActive(sid, QStringLiteral("review"), true);
        QVERIFY(orch.session(sid)->reviewEnabled);
        QVERIFY(orch.session(sid)->activePresetIds.contains(QStringLiteral("review")));

        orch.setSessionVerifyEnabled(sid, true);
        QVERIFY(orch.session(sid)->activePresetIds.contains(QStringLiteral("verify")));
        orch.setSessionPresetActive(sid, QStringLiteral("verify_ui"), true);
        QVERIFY(orch.session(sid)->verifyUiEnabled);
        QVERIFY(orch.session(sid)->activePresetIds.contains(QStringLiteral("verify_ui")));

        orch.setSessionPresetActive(sid, QStringLiteral("review"), false);
        QVERIFY(!orch.session(sid)->reviewEnabled);
        QVERIFY(!orch.session(sid)->activePresetIds.contains(QStringLiteral("review")));
        orch.setSessionVerifyEnabled(sid, false);
        QVERIFY(!orch.session(sid)->activePresetIds.contains(QStringLiteral("verify")));
    }

    void testCrossProviderReviewerSelection() {
        HarnessConfig cfg;
        cfg.reviewUseDifferentProvider = true;
        const QList<CliAgent> installed = {CliAgent::Claude, CliAgent::OpenCode, CliAgent::Codex};

        const auto rev = ComplexityClassifier::chooseReviewer(CliAgent::Claude, cfg, installed);
        QVERIFY(rev.has_value());
        QVERIFY(*rev != CliAgent::Claude);

        // Single installed CLI falls back to same provider
        const auto singleRev = ComplexityClassifier::chooseReviewer(CliAgent::Claude, cfg, {CliAgent::Claude});
        QVERIFY(singleRev.has_value());
        QCOMPARE(*singleRev, CliAgent::Claude);
    }

    void testProviderHandoffDetection() {
        HarnessConfig hcfg;
        RouterConfig rcfg = AiModelRouter::defaultConfig();
        const QList<CliAgent> installed = {CliAgent::Claude, CliAgent::OpenCode};

        HarnessSession sess;
        sess.lastProvider = CliAgent::Claude;
        sess.manualProvider = CliAgent::OpenCode;

        const RouteProposal prop = ComplexityClassifier::proposeRoute(
            QStringLiteral("Finish implementing the parser"), sess, hcfg, rcfg, installed);
        QCOMPARE(prop.provider, CliAgent::OpenCode);
        QVERIFY(prop.isHandoff);
        QVERIFY(prop.previousProvider.has_value());
        QCOMPARE(*prop.previousProvider, CliAgent::Claude);
        QVERIFY(prop.userOverridden);
    }

    void testBudgetOrderAndModels() {
        HarnessConfig hcfg;
        hcfg.budget = QStringLiteral("saver");
        hcfg.budgetProfile.order = {CliAgent::OpenCode, CliAgent::Agy, CliAgent::Codex, CliAgent::Claude};
        hcfg.budgetProfile.models = {{CliAgent::OpenCode, QStringLiteral("free/one")}, {CliAgent::Agy, QStringLiteral("cheap-two")}};
        const QList<CliAgent> installed{CliAgent::Claude, CliAgent::Codex, CliAgent::Agy, CliAgent::OpenCode};
        HarnessSession sess;
        sess.lastProvider = CliAgent::Claude; // the budget comes before staying with the last agent
        AiModelRouter::clearRateLimits();

        RouteProposal prop = ComplexityClassifier::proposeRoute(QStringLiteral("hi"), sess, hcfg, RouterConfig(), installed);
        QCOMPARE(prop.provider, CliAgent::OpenCode);
        QCOMPARE(prop.model, QStringLiteral("free/one"));

        AiModelRouter::recordRateLimit(CliAgent::OpenCode);
        prop = ComplexityClassifier::proposeRoute(QStringLiteral("hi"), sess, hcfg, RouterConfig(), installed);
        QCOMPARE(prop.provider, CliAgent::Agy);
        QCOMPARE(prop.model, QStringLiteral("cheap-two"));
        AiModelRouter::clearRateLimits();

        sess.manualProvider = CliAgent::Claude; // a chosen agent still wins
        prop = ComplexityClassifier::proposeRoute(QStringLiteral("hi"), sess, hcfg, RouterConfig(), installed);
        QCOMPARE(prop.provider, CliAgent::Claude);
        QVERIFY(prop.model.isEmpty());
    }

    void testInstructionComposer() {
        const QString bare = InstructionComposer::composePreamble(HarnessConfig(), {}, false);
        QVERIFY(bare.startsWith(QStringLiteral("<common_instructions>")));
        QVERIFY(bare.endsWith(QStringLiteral("</common_instructions>")));
        QVERIFY(bare.contains(QStringLiteral("another AI session may be working in this folder at the same time")));

        HarnessConfig cfg;
        cfg.customGlobalInstructions = QStringLiteral("Always use C++20.");
        const QString preamble = InstructionComposer::composePreamble(
            cfg, {QStringLiteral("solid"), QStringLiteral("tests"), QStringLiteral("worktree")}, false);
        QVERIFY(preamble.contains(QStringLiteral("SOLID")));
        QVERIFY(preamble.contains(QStringLiteral("unit tests")));
        QVERIFY(!preamble.contains(QStringLiteral("dedicated git worktree"))); // worktreeActive == false
        QVERIFY(preamble.contains(QStringLiteral("Always use C++20.")));

        const QString full = InstructionComposer::assemblePrompt(
            QStringLiteral("Add logging"), preamble, QStringLiteral("<ctx>prior</ctx>"));
        QVERIFY(full.indexOf(QStringLiteral("<common_instructions>")) < full.indexOf(QStringLiteral("<ctx>")));
        QVERIFY(full.indexOf(QStringLiteral("<ctx>")) < full.indexOf(QStringLiteral("Add logging")));
    }

    void testMemory() {
        QTemporaryDir dir;
        qputenv("PL_AI_MEMORY_DIR", dir.path().toUtf8());
        const auto restore = qScopeGuard([this] { qputenv("PL_AI_MEMORY_DIR", m_sessionDir.filePath("memory").toUtf8()); });
        using Scope = MemoryStore::Scope;
        MemoryStore memory(QStringLiteral("/tmp/one"));
        QVERIFY(memory.promptText().isEmpty());
        QVERIFY(memory.add(Scope::Global, QStringLiteral("  Keep answers\nshort. ")));
        QVERIFY(memory.add(Scope::Global, QStringLiteral("keep answers short.")));
        QVERIFY(memory.add(Scope::Project, QStringLiteral("Commit to main.")));
        QCOMPARE(memory.entries().size(), 2);
        QCOMPARE(memory.entries().first().text, QStringLiteral("Keep answers short."));
        QCOMPARE(MemoryStore(QStringLiteral("/tmp/two")).entries().size(), 1); // the other project's stays there
        QVERIFY(InstructionComposer::composePreamble(HarnessConfig(), {}, false, memory.promptText())
                    .contains(QStringLiteral("- Commit to main.")));

        const auto found = MemoryStore::parse(
            QStringLiteral("Sure:\nADD project: Use tabs.\nREPLACE 1: Be brief.\nREMOVE 2\nREMOVE 9"), memory.entries());
        QVERIFY(found);
        QCOMPARE(found->size(), 3);
        QVERIFY(!MemoryStore::parse(QStringLiteral("I cannot help."), memory.entries()));
        QVERIFY(!MemoryStore::parse(QString(), memory.entries()));
        QVERIFY(MemoryStore::parse(QStringLiteral("NONE"), memory.entries())->isEmpty());

        QCOMPARE(memory.queue(*found), 3);
        QCOMPARE(memory.queue(*found), 0);
        QCOMPARE(memory.entries().size(), 2); // nothing is saved until accepted
        for (const auto &suggestion : memory.pending()) QVERIFY(memory.accept(suggestion));
        QVERIFY(memory.pending().isEmpty());
        QCOMPARE(memory.promptText().count(QStringLiteral("- ")), 2);
        QVERIFY(memory.promptText().contains(QStringLiteral("Be brief.")));
        QVERIFY(memory.promptText().contains(QStringLiteral("Use tabs.")));

        QString error;
        QVERIFY(!memory.add(Scope::Global, QString(301, QLatin1Char('y')), &error));
        QVERIFY(error.contains(QStringLiteral("Too long")));
        QDir().mkpath(dir.filePath("real"));
        QVERIFY(QFile::link(dir.filePath("real"), dir.filePath("link")));
        QCOMPARE(MemoryStore(dir.filePath("link")).file(Scope::Project), MemoryStore(dir.filePath("real")).file(Scope::Project));

        error.clear();
        for (int i = 0; i < 20 && error.isEmpty(); ++i) {
            memory.add(Scope::Global, QString::number(i) + QString(280, QLatin1Char('x')), &error);
        }
        QVERIFY(error.contains(QStringLiteral("full")));
    }

    void testMemorySuggestedOnClose() {
        QTemporaryDir dir;
        qputenv("PL_AI_MEMORY_DIR", dir.filePath("memory").toUtf8());
        const auto restore = qScopeGuard([this] { qputenv("PL_AI_MEMORY_DIR", m_sessionDir.filePath("memory").toUtf8()); });
        QFile fake(dir.filePath("agy"));
        QVERIFY(fake.open(QIODevice::WriteOnly));
        fake.write("#!/bin/sh\n"
                   "echo '{\"event\":\"init\",\"conversation_id\":\"f\"}'\n"
                   "echo '{\"event\":\"step_update\",\"step_update\":{\"step_type\":\"agent_response\",\"text_delta\":\"ADD global: Likes tea.\"}}'\n"
                   "echo '{\"event\":\"result\",\"result\":{\"status\":\"SUCCESS\"}}'\n");
        fake.close();
        fake.setPermissions(QFile::ReadOwner | QFile::ExeOwner);
        const auto path = useFakeClis(dir.path());
        AiRunner::detectInstalledClis(true);

        HarnessOrchestrator orch;
        orch.setProjectPath(dir.path());
        QSignalSpy suggested(&orch, &HarnessOrchestrator::memoriesSuggested);
        const QString sid = orch.createSession(QStringLiteral("Tea"));
        for (int i = 1; i <= 3; ++i) {
            SessionTurn turn;
            turn.role = QStringLiteral("user");
            turn.text = QStringLiteral("I like tea");
            turn.timestampMs = i;
            orch.mutableSession(sid)->turns.append(turn);
        }
        orch.closeSessionTab(sid);
        QTRY_COMPARE_WITH_TIMEOUT(suggested.size(), 1, 20000);
        MemoryStore memory(dir.path());
        QCOMPARE(memory.pending().size(), 1);
        QVERIFY(memory.entries().isEmpty());

        // Dropped, and nothing new was said: closing again asks no more.
        memory.drop(memory.pending().first());
        orch.openSession(sid);
        orch.closeSessionTab(sid);
        QTest::qWait(1000);
        QVERIFY(memory.pending().isEmpty());
    }

    void testSharedContextPacketAndCompaction() {
        HarnessSession sess;
        sess.id = QStringLiteral("s-test");
        sess.lastProvider = CliAgent::Claude;
        sess.cliSessionIds[CliAgent::Claude] = QStringLiteral("claude-sess-1");

        SessionTurn t1;
        t1.id = QStringLiteral("t1");
        t1.role = QStringLiteral("user");
        t1.text = QStringLiteral("Create a cache class");
        SessionTurn t2;
        t2.id = QStringLiteral("t2");
        t2.role = QStringLiteral("assistant");
        t2.provider = CliAgent::Claude;
        t2.text = QStringLiteral("Created Cache.h and Cache.cpp");
        t2.filesTouched = {QStringLiteral("Cache.h"), QStringLiteral("Cache.cpp")};
        sess.turns << t1 << t2;
        sess.cliLastSyncedTurnIndex[CliAgent::Claude] = 2;

        // Same provider with up-to-date native session -> empty packet (preserves prompt cache!)
        const QString sameProvPacket = ContextPacketBuilder::buildForProvider(sess, CliAgent::Claude);
        QVERIFY(sameProvPacket.isEmpty());

        // Switching to OpenCode -> full handoff packet with prior turns and files touched
        const QString handoffPacket = ContextPacketBuilder::buildForProvider(sess, CliAgent::OpenCode, QStringLiteral("Cache.cpp | 42 +++"));
        QVERIFY(handoffPacket.contains(QStringLiteral("<shared_session_context>")));
        QVERIFY(handoffPacket.contains(QStringLiteral("handed off from Claude Code")));
        QVERIFY(handoffPacket.contains(QStringLiteral("Cache.cpp")));
        QVERIFY(handoffPacket.contains(QStringLiteral("Create a cache class")));

        // OpenCode adds a turn, then user switches BACK to Claude -> delta packet only!
        SessionTurn t3;
        t3.id = QStringLiteral("t3");
        t3.role = QStringLiteral("user");
        t3.text = QStringLiteral("Add eviction policy");
        SessionTurn t4;
        t4.id = QStringLiteral("t4");
        t4.role = QStringLiteral("assistant");
        t4.provider = CliAgent::OpenCode;
        t4.text = QStringLiteral("Added LRU eviction");
        sess.turns << t3 << t4;
        sess.lastProvider = CliAgent::OpenCode;
        sess.cliLastSyncedTurnIndex[CliAgent::OpenCode] = 4;

        const QString deltaBackToClaude = ContextPacketBuilder::buildForProvider(sess, CliAgent::Claude);
        QVERIFY(deltaBackToClaude.contains(QStringLiteral("<shared_context_delta>")));
        QVERIFY(deltaBackToClaude.contains(QStringLiteral("Added LRU eviction")));
        QVERIFY(!deltaBackToClaude.contains(QStringLiteral("Create a cache class")));

        // Compaction keeps last 2 turns, summarizes older 2, clears native session IDs
        const int compacted = ContextPacketBuilder::applyCompaction(sess, QStringLiteral("Built Cache with LRU."), 2);
        QCOMPARE(compacted, 2);
        QVERIFY(sess.turns[0].compacted);
        QVERIFY(sess.turns[1].compacted);
        QVERIFY(!sess.turns[2].compacted);
        QVERIFY(!sess.turns[3].compacted);
        QVERIFY(sess.cliSessionIds.isEmpty());
        QCOMPARE(sess.rollingSummary, QStringLiteral("Built Cache with LRU."));

        // Reinject full history restores compacted turns
        ContextPacketBuilder::reinjectFullHistory(sess);
        QVERIFY(!sess.turns[0].compacted);
        QVERIFY(!sess.turns[1].compacted);
    }

    void testSessionStorePersistence() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        HarnessSessionStore store(tmp.path());

        HarnessSession s1;
        s1.id = QStringLiteral("s-1");
        s1.title = QStringLiteral("First Session");
        s1.createdMs = 1000;
        s1.updatedMs = 1000;
        s1.isOpenTab = true;
        s1.lastProvider = CliAgent::Claude;
        s1.activePresetIds = {QStringLiteral("solid"), QStringLiteral("tests")};
        QVERIFY(store.saveSession(s1));

        HarnessSession s2;
        s2.id = QStringLiteral("s-2");
        s2.title = QStringLiteral("Pinned Session");
        s2.createdMs = 500;
        s2.updatedMs = 500;
        s2.pinned = true;
        QVERIFY(store.saveSession(s2));

        const auto list = store.listSessions();
        QCOMPARE(list.size(), 2);
        QCOMPARE(list[0].id, QStringLiteral("s-2")); // pinned sorts first
        QCOMPARE(list[1].id, QStringLiteral("s-1"));

        const auto loaded = store.loadSession(QStringLiteral("s-1"));
        QVERIFY(loaded.has_value());
        QCOMPARE(loaded->title, QStringLiteral("First Session"));
        QCOMPARE(loaded->activePresetIds.size(), 2);
        QVERIFY(loaded->lastProvider.has_value());
        QCOMPARE(*loaded->lastProvider, CliAgent::Claude);

        QVERIFY(store.renameSession(QStringLiteral("s-1"), QStringLiteral("Renamed")));
        QCOMPARE(store.loadSession(QStringLiteral("s-1"))->title, QStringLiteral("Renamed"));

        QVERIFY(store.deleteSession(QStringLiteral("s-1")));
        QCOMPARE(store.listSessions().size(), 1);
    }

    void testSharedStoreFiltersByProject() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString projectA = tmp.filePath(QStringLiteral("project-a"));
        const QString projectB = tmp.filePath(QStringLiteral("project-b"));
        QVERIFY(QDir().mkpath(projectA));
        QVERIFY(QDir().mkpath(projectB));

        HarnessSessionStore store(tmp.filePath(QStringLiteral("system")));
        store.setProjectPath(projectA);
        HarnessSession a;
        a.id = QStringLiteral("s-a");
        a.title = QStringLiteral("Project A task");
        a.projectPath = projectA;
        a.createdMs = a.updatedMs = 100;
        QVERIFY(store.saveSession(a));

        store.setProjectPath(projectB);
        HarnessSession b;
        b.id = QStringLiteral("s-b");
        b.title = QStringLiteral("Project B task");
        b.projectPath = projectB;
        b.createdMs = b.updatedMs = 200;
        QVERIFY(store.saveSession(b));

        // The UI only sees the current project's sessions...
        store.setProjectPath(projectA);
        const auto listA = store.listSessions();
        QCOMPARE(listA.size(), 1);
        QCOMPARE(listA.first().id, QStringLiteral("s-a"));
        // ...but the shared index keeps both.
        QCOMPARE(store.listAllSessions().size(), 2);
    }

    void testClaudeModelAliases() {
        QStringList models;
        AiRunner::listModelsForCli(CliAgent::Claude, nullptr, [&models](const QStringList &m) { models = m; });
        QCOMPARE(models.size(), 4);
        QVERIFY(models.contains(QStringLiteral("fable")));
        QVERIFY(models.contains(QStringLiteral("opus")));
        QVERIFY(models.contains(QStringLiteral("sonnet")));
        QVERIFY(models.contains(QStringLiteral("haiku")));
    }

    void testBlankOrphanSessionsArePruned() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        HarnessSessionStore store(tmp.filePath(QStringLiteral("system")));

        HarnessSession blank;
        blank.id = QStringLiteral("s-blank");
        blank.title = QStringLiteral("New Session");
        blank.createdMs = blank.updatedMs = 10;
        QVERIFY(store.saveSession(blank));
        QCOMPARE(store.listAllSessions().size(), 1);

        // Opening a project prunes blank sessions with no project assigned.
        store.setProjectPath(tmp.filePath(QStringLiteral("project")));
        QVERIFY(store.listAllSessions().isEmpty());
    }

    void testSoftDeleteAndRetentionPruning() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString project = tmp.filePath(QStringLiteral("project"));
        QVERIFY(QDir().mkpath(project));

        const QString storeDir = tmp.filePath(QStringLiteral("store"));
        HarnessSessionStore store(storeDir);
        store.setProjectPath(project);

        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        auto makeSession = [&](const QString &id, const QString &title) {
            HarnessSession s;
            s.id = id;
            s.title = title;
            s.projectPath = project;
            s.createdMs = s.updatedMs = now - kDeletedSessionRetentionMs - 5000;
            s.isOpenTab = false;
            SessionTurn turn;
            turn.id = QStringLiteral("t1");
            turn.role = QStringLiteral("user");
            turn.text = QStringLiteral("hello");
            s.turns.append(turn);
            QVERIFY(store.saveSession(s));
        };

        makeSession(QStringLiteral("s-keep"), QStringLiteral("Active"));
        makeSession(QStringLiteral("s-recent"), QStringLiteral("Recent deleted"));
        makeSession(QStringLiteral("s-expired"), QStringLiteral("Expired deleted"));

        QVERIFY(store.softDeleteSession(QStringLiteral("s-recent"), now - 1000));
        QVERIFY(store.softDeleteSession(QStringLiteral("s-expired"), now - kDeletedSessionRetentionMs));

        // 1ms before 10 days from s-expired's deletion: both deleted sessions remain accessible.
        QCOMPARE(store.pruneExpiredDeleted(now - 1), 0);
        QCOMPARE(store.listSessions().size(), 3);

        // At 10 days from s-expired's deletion: s-expired is permanently removed, s-recent stays.
        QCOMPARE(store.pruneExpiredDeleted(now), 1);
        const auto remaining = store.listSessions();
        QCOMPARE(remaining.size(), 2);
        QVERIFY(!store.loadSession(QStringLiteral("s-expired")).has_value());
        QVERIFY(!QFile::exists(QDir(storeDir).filePath(QStringLiteral("s-expired.json"))));
        QVERIFY(store.loadSession(QStringLiteral("s-recent")).has_value());
        QCOMPARE(store.loadSession(QStringLiteral("s-recent"))->deletedAtMs, now - 1000);

        // Reopening a soft-deleted session via orchestrator clears deletedAtMs.
        qputenv("PL_AI_SESSION_DIR", storeDir.toUtf8());
        HarnessOrchestrator orch;
        orch.setProjectPath(project);
        QVERIFY(orch.openSession(QStringLiteral("s-recent")));
        const auto restored = store.loadSession(QStringLiteral("s-recent"));
        QVERIFY(restored.has_value());
        QCOMPARE(restored->deletedAtMs, qint64(0));
        qunsetenv("PL_AI_SESSION_DIR");
    }

    void testLegacyProjectSessionsMigrateToSystemStore() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString project = tmp.filePath(QStringLiteral("project"));
        QVERIFY(QDir().mkpath(project));
        const QString legacy = AiDataPaths::legacyProjectSessionsDir(project);
        QVERIFY(QDir().mkpath(legacy));

        HarnessSession old;
        old.id = QStringLiteral("s-legacy");
        old.title = QStringLiteral("Old session");
        old.projectPath = tmp.filePath(QStringLiteral("unmounted-old-checkout"));
        old.createdMs = old.updatedMs = 300;
        QFile f(QDir(legacy).filePath(QStringLiteral("s-legacy.json")));
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(old.toJson()).toJson(QJsonDocument::Indented));
        f.close();
        QFile ev(QDir(legacy).filePath(QStringLiteral("s-legacy.events.jsonl")));
        QVERIFY(ev.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ev.write("{\"id\":\"ev1\",\"kind\":\"system\"}\n");
        ev.close();

        const QString systemDir = tmp.filePath(QStringLiteral("system"));
        HarnessSessionStore store(systemDir);
        store.setProjectPath(project);

        const auto list = store.listSessions();
        QCOMPARE(list.size(), 1);
        QCOMPARE(list.first().id, QStringLiteral("s-legacy"));
        QVERIFY(QFile::exists(QDir(systemDir).filePath(QStringLiteral("s-legacy.json"))));
        QVERIFY(QFile::exists(QDir(systemDir).filePath(QStringLiteral("s-legacy.events.jsonl"))));
        const auto loaded = store.loadSession(QStringLiteral("s-legacy"));
        QVERIFY(loaded.has_value());
        QCOMPARE(loaded->projectPath, project);   // re-homed from the missing checkout
    }

    void testWorktreeLivesInSystemDirectory() {
        if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty()) QSKIP("git not installed");

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString repo = tmp.filePath(QStringLiteral("repo"));
        QVERIFY(QDir().mkpath(repo));
        auto git = [&repo](const QStringList &args) {
            QProcess p;
            p.setWorkingDirectory(repo);
            p.start(QStringLiteral("git"), args);
            p.waitForFinished(15000);
            return p.exitCode();
        };
        QCOMPARE(git({QStringLiteral("init")}), 0);
        QFile f(QDir(repo).filePath(QStringLiteral("README.md")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("test\n");
        f.close();
        QCOMPARE(git({QStringLiteral("add"), QStringLiteral(".")}), 0);
        QCOMPARE(git({QStringLiteral("-c"), QStringLiteral("user.name=Test"),
                      QStringLiteral("-c"), QStringLiteral("user.email=test@example.com"),
                      QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("init")}), 0);

        const WorktreeCreateResult wt = WorktreeManager::createWorktree(repo, QStringLiteral("s-worktree-test"));
        QVERIFY2(wt.ok, qPrintable(wt.error));
        QVERIFY(wt.worktreePath.startsWith(QDir(m_worktreesDir.path()).absolutePath()));
        QVERIFY(QDir(wt.worktreePath).exists());
        QString err;
        QVERIFY2(WorktreeManager::removeWorktree(repo, wt.worktreePath, &err), qPrintable(err));

        // A leftover folder that is no worktree is neither used nor touched.
        QVERIFY(QDir().mkpath(wt.worktreePath));
        const QString kept = QDir(wt.worktreePath).filePath(QStringLiteral("kept.txt"));
        QFile left(kept);
        QVERIFY(left.open(QIODevice::WriteOnly));
        left.close();
        QVERIFY(!WorktreeManager::createWorktree(repo, QStringLiteral("s-worktree-test")).ok);
        QVERIFY(QFile::exists(kept));
    }

    void testMergeWorktreeReportsCommitFailure() {
        if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty()) QSKIP("git not installed");
        for (const char *k : {"GIT_AUTHOR_NAME", "GIT_COMMITTER_NAME"}) qputenv(k, "Test");
        for (const char *k : {"GIT_AUTHOR_EMAIL", "GIT_COMMITTER_EMAIL"}) qputenv(k, "test@example.com");
        const auto restore = qScopeGuard([] {
            for (const char *k : {"GIT_AUTHOR_NAME", "GIT_COMMITTER_NAME", "GIT_AUTHOR_EMAIL", "GIT_COMMITTER_EMAIL"})
                qunsetenv(k);
        });

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString repo = tmp.filePath(QStringLiteral("repo"));
        QVERIFY(QDir().mkpath(repo));
        auto git = [](const QString &cwd, const QStringList &args) {
            QProcess p;
            p.setWorkingDirectory(cwd);
            p.start(QStringLiteral("git"), args);
            p.waitForFinished(15000);
            return p.exitCode();
        };
        auto write = [](const QString &path, const QByteArray &data) {
            QFile f(path);
            return f.open(QIODevice::WriteOnly) && f.write(data) == data.size();
        };
        QCOMPARE(git(repo, {"init"}), 0);
        QVERIFY(write(QDir(repo).filePath(QStringLiteral("a.txt")), "one\n"));
        QCOMPARE(git(repo, {"add", "."}), 0);
        QCOMPARE(git(repo, {"commit", "-m", "init"}), 0);

        const WorktreeCreateResult wt = WorktreeManager::createWorktree(repo, QStringLiteral("s-merge-test"));
        QVERIFY2(wt.ok, qPrintable(wt.error));
        QVERIFY(write(QDir(wt.worktreePath).filePath(QStringLiteral("b.txt")), "agent edit\n"));

        // A failing pre-commit hook makes the commit fail: the merge must not claim success.
        const QString hook = QDir(repo).filePath(QStringLiteral(".git/hooks/pre-commit"));
        QVERIFY(QDir().mkpath(QFileInfo(hook).absolutePath()));
        QVERIFY(write(hook, "#!/bin/sh\necho hook says no >&2\nexit 1\n"));
        QFile::setPermissions(hook, QFile::permissions(hook) | QFileDevice::ExeUser);
        QString err;
        QVERIFY(!WorktreeManager::mergeWorktreeIntoProject(repo, wt.worktreePath, wt.branchName, &err));
        QVERIFY2(err.contains(QStringLiteral("Could not commit")), qPrintable(err));
        QVERIFY(!QFileInfo::exists(QDir(repo).filePath(QStringLiteral("b.txt"))));

        // Without the hook the same changes merge into the project.
        QVERIFY(QFile::remove(hook));
        err.clear();
        QVERIFY2(WorktreeManager::mergeWorktreeIntoProject(repo, wt.worktreePath, wt.branchName, &err), qPrintable(err));
        QVERIFY(QFileInfo::exists(QDir(repo).filePath(QStringLiteral("b.txt"))));
    }

    void testSubmitPromptRecordsScopedCommit() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        HarnessOrchestrator orch;
        orch.setProjectPath(tmp.path());
        const QString sid = orch.createSession(QStringLiteral("Review"));
        const QString head = QStringLiteral("0123456789abcdef0123456789abcdef01234567");
        orch.submitPrompt(sid, QStringLiteral("Review this commit"), 0, {}, head);
        const HarnessSession *sess = orch.session(sid);
        QVERIFY(sess != nullptr);
        bool recorded = false;
        for (const TimelineEvent &ev : sess->timeline) {
            if (ev.kind == TimelineEventKind::UserMessage
                && ev.body.contains(QStringLiteral("Commit: ") + head.left(12))) {
                recorded = true;
                break;
            }
        }
        QVERIFY(recorded);
        orch.deleteSession(sid);
    }

    void testCommitContextIncludesMessageAndDiff() {
        if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty()) QSKIP("git not installed");

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString repo = tmp.filePath(QStringLiteral("repo"));
        QVERIFY(QDir().mkpath(repo));
        auto git = [&repo](const QStringList &args) {
            QProcess p;
            p.setWorkingDirectory(repo);
            p.start(QStringLiteral("git"), args);
            p.waitForFinished(15000);
            return p.exitCode();
        };
        QCOMPARE(git({QStringLiteral("init")}), 0);
        QFile f(QDir(repo).filePath(QStringLiteral("README.md")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("first\n");
        f.close();
        QCOMPARE(git({QStringLiteral("add"), QStringLiteral(".")}), 0);
        QCOMPARE(git({QStringLiteral("-c"), QStringLiteral("user.name=Test"),
                      QStringLiteral("-c"), QStringLiteral("user.email=test@example.com"),
                      QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("init")}), 0);

        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("second\n");
        f.close();
        QCOMPARE(git({QStringLiteral("add"), QStringLiteral(".")}), 0);
        QCOMPARE(git({QStringLiteral("-c"), QStringLiteral("user.name=Test"),
                      QStringLiteral("-c"), QStringLiteral("user.email=test@example.com"),
                      QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("second change")}), 0);

        QProcess rev;
        rev.setWorkingDirectory(repo);
        rev.start(QStringLiteral("git"), {QStringLiteral("rev-parse"), QStringLiteral("HEAD")});
        QVERIFY(rev.waitForFinished(15000));
        const QString head = QString::fromUtf8(rev.readAllStandardOutput()).trimmed();
        QVERIFY(!head.isEmpty());

        QString err;
        const QString context = WorktreeManager::commitContext(repo, head, 60000, &err);
        QVERIFY2(!context.isEmpty(), qPrintable(err));
        QVERIFY(context.contains(QStringLiteral("second change")));
        QVERIFY(context.contains(QStringLiteral("README.md")));
        QVERIFY(context.contains(QStringLiteral("Changed files")));
        QVERIFY(!context.contains(QStringLiteral("+second")));
        QVERIFY(!context.contains(QStringLiteral("diff --git")));
        QVERIFY(context.contains(QStringLiteral("README.md (+1/-1)")));
        QVERIFY(context.contains(QStringLiteral("git show %1").arg(head.left(12))));
        QVERIFY(!context.contains(QStringLiteral("AuthorDate")));

        const QString truncated = WorktreeManager::commitContext(repo, head, 40, &err);
        QVERIFY(truncated.contains(QStringLiteral("changed-file list truncated")));

        // Many files: truncate on a line boundary, report the omitted count,
        // and drop lockfiles from the list.
        for (int i = 0; i < 40; ++i) {
            QFile mf(QDir(repo).filePath(QStringLiteral("src_file_%1.cpp").arg(i)));
            QVERIFY(mf.open(QIODevice::WriteOnly));
            mf.write("x\n");
            mf.close();
        }
        QFile lf(QDir(repo).filePath(QStringLiteral("package-lock.json")));
        QVERIFY(lf.open(QIODevice::WriteOnly));
        lf.write("{}\n");
        lf.close();
        QCOMPARE(git({QStringLiteral("add"), QStringLiteral(".")}), 0);
        QCOMPARE(git({QStringLiteral("-c"), QStringLiteral("user.name=Test"),
                      QStringLiteral("-c"), QStringLiteral("user.email=test@example.com"),
                      QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("many files")}), 0);
        QProcess rev2;
        rev2.setWorkingDirectory(repo);
        rev2.start(QStringLiteral("git"), {QStringLiteral("rev-parse"), QStringLiteral("HEAD")});
        QVERIFY(rev2.waitForFinished(15000));
        const QString head2 = QString::fromUtf8(rev2.readAllStandardOutput()).trimmed();
        const QString big = WorktreeManager::commitContext(repo, head2, 100000, &err);
        QVERIFY(big.contains(QStringLiteral("src_file_39.cpp (+1/-0)")));
        QVERIFY(!big.contains(QStringLiteral("package-lock.json")));
        QVERIFY(big.contains(QStringLiteral("1 lock/minified file(s) omitted")));
        const QString capped = WorktreeManager::commitContext(repo, head2, 600, &err);
        QVERIFY(capped.size() <= 800);
        QVERIFY(capped.contains(QRegularExpression(QStringLiteral("\\d+ more file\\(s\\)"))));
        QVERIFY(!capped.contains(QStringLiteral("src_file_39.cpp")));
    }

    void testScopeSpecParsing() {
        auto s = ScopeContext::parseSpec(QStringLiteral("src/a.cpp:10-20"));
        QCOMPARE(s.path, QStringLiteral("src/a.cpp"));
        QCOMPARE(s.startLine, 10);
        QCOMPARE(s.endLine, 20);
        s = ScopeContext::parseSpec(QStringLiteral("src/a.cpp:7"));
        QCOMPARE(s.startLine, 7);
        QCOMPARE(s.endLine, 7);
        s = ScopeContext::parseSpec(QStringLiteral("src/a.cpp:30-20"));
        QCOMPARE(s.startLine, 20);
        QCOMPARE(s.endLine, 30);
        s = ScopeContext::parseSpec(QStringLiteral("src/a.cpp#Foo::bar"));
        QCOMPARE(s.path, QStringLiteral("src/a.cpp"));
        QCOMPARE(s.symbol, QStringLiteral("Foo::bar"));
        s = ScopeContext::parseSpec(QStringLiteral("src/plain.cpp"));
        QVERIFY(!s.hasSelector());
        QCOMPARE(s.path, QStringLiteral("src/plain.cpp"));
    }

    void testScopeExcerptSymbolAndRange() {
        const QString src = QStringLiteral(
            "#include <x>\n"                                  // 1
            "int helper() { return 1; }\n"                    // 2
            "\n"                                              // 3
            "bool Foo::bar(int a) {\n"                        // 4
            "    if (a) {\n"                                  // 5
            "        return true;\n"                          // 6
            "    }\n"                                         // 7
            "    return false;\n"                             // 8
            "}\n"                                             // 9
            "\n"                                              // 10
            "void Foo::baz() {}\n");                          // 11
        ScopeSpec sym;
        sym.symbol = QStringLiteral("Foo::bar");
        const QString ex = ScopeContext::excerpt(src, sym, 1);
        QVERIFY(ex.startsWith(QStringLiteral("3-10\n")));
        QVERIFY(ex.contains(QStringLiteral("4: bool Foo::bar(int a) {")));
        QVERIFY(ex.contains(QStringLiteral("9: }")));
        QVERIFY(!ex.contains(QStringLiteral("baz")));

        ScopeSpec range;
        range.startLine = 5;
        range.endLine = 6;
        const QString r = ScopeContext::excerpt(src, range, 0);
        QCOMPARE(r, QStringLiteral("5-6\n5:     if (a) {\n6:         return true;"));

        ScopeSpec missing;
        missing.symbol = QStringLiteral("Nope::nothing");
        QVERIFY(ScopeContext::excerpt(src, missing).isEmpty());

        // Cap
        QString big;
        for (int i = 0; i < 500; ++i) big += QStringLiteral("line\n");
        ScopeSpec huge;
        huge.startLine = 1;
        huge.endLine = 500;
        const QString capped = ScopeContext::excerpt(big, huge, 0, 50);
        QCOMPARE(capped.count(QLatin1Char('\n')), 50);
    }

    void testScopeOutline() {
        const QString src = QStringLiteral(
            "namespace A {\n"
            "struct S {\n"
            "    int x;\n"
            "};\n"
            "int Foo::bar(int a) {\n"
            "    if (a) { return 1; }\n"
            "    return call(a);\n"
            "}\n"
            "static int decl(int);\n"
            "}\n");
        const QString ol = ScopeContext::outline(src, false);
        QVERIFY(ol.contains(QStringLiteral("L1: namespace A {")));
        QVERIFY(ol.contains(QStringLiteral("L2: struct S {")));
        QVERIFY(ol.contains(QStringLiteral("L5: int Foo::bar(int a) {")));
        QVERIFY(!ol.contains(QStringLiteral("return call")));
        QVERIFY(!ol.contains(QStringLiteral("decl")));
    }

    void testScopeRelevantExcerptsAutoMatchesPrompt() {
        const QString src = QStringLiteral(
            "void Foo::unrelatedAlpha() {\n"
            "    int a = 1;\n"
            "}\n\n"
            "int Foo::computeRetryDelay(int attempt) {\n"
            "    return attempt * 250;\n"
            "}\n\n"
            "void Foo::unrelatedBeta() {\n"
            "    int b = 2;\n"
            "}\n");
        const QString ex = ScopeContext::relevantExcerpts(
            src, QStringLiteral("src/foo.cpp"),
            QStringLiteral("Why does computeRetryDelay grow linearly with attempt?"), 1, 50);
        QVERIFY(ex.contains(QStringLiteral("=== src/foo.cpp:")));
        QVERIFY(ex.contains(QStringLiteral("computeRetryDelay")));
        QVERIFY(ex.contains(QStringLiteral("attempt * 250")));
        QVERIFY(!ex.contains(QStringLiteral("unrelatedAlpha")));
        QVERIFY(!ex.contains(QStringLiteral("unrelatedBeta")));
    }

    void testScreenshotCodeLocatorMatchesPromptAndErrors() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString repo = tmp.path();
        auto git = [&](const QStringList &args) {
            QProcess p;
            p.setWorkingDirectory(repo);
            p.start(QStringLiteral("git"), args);
            if (!p.waitForFinished(15000)) return -1;
            return p.exitCode();
        };
        QCOMPARE(git({QStringLiteral("init")}), 0);
        QDir().mkpath(QDir(repo).filePath(QStringLiteral("modules/terminal")));
        QDir().mkpath(QDir(repo).filePath(QStringLiteral("modules/git")));
        {
            QFile f(QDir(repo).filePath(QStringLiteral("modules/terminal/TerminalPanel.cpp")));
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
            f.write("void TerminalPanel::start() {\n"
                    "    if (!ok) feedOutput(\"Failed to start shell\");\n"
                    "}\n");
        }
        {
            QFile f(QDir(repo).filePath(QStringLiteral("modules/git/CommitPanel.cpp")));
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
            f.write("void CommitPanel::setup() {\n"
                    "    setPlaceholder(\"Commit message\");\n"
                    "    worktreeBtn->setText(\"+ Worktree\");\n"
                    "    stashBtn->setText(\"+ Stash\");\n"
                    "}\n");
        }
        QCOMPARE(git({QStringLiteral("add"), QStringLiteral(".")}), 0);

        const QStringList ocr = {
            QStringLiteral("Commit message"),
            QStringLiteral("+ Worktree"),
            QStringLiteral("+ Stash"),
            QStringLiteral("Failed to start shell"),
            QStringLiteral("340 MB • 11%"),
        };

        // Terminal error prompt -> picks TerminalPanel.cpp ("Failed to start shell"), not CommitPanel.cpp
        const QString termRefs = ScreenshotCodeLocator::locateCodeRefs(
            repo, ocr, QStringLiteral("Why does the terminal show an error message?"), 2, 5);
        QVERIFY2(termRefs.contains(QStringLiteral("TerminalPanel.cpp")), qPrintable(termRefs));
        QVERIFY(termRefs.contains(QStringLiteral("Failed to start shell")));
        QVERIFY(!termRefs.contains(QStringLiteral("CommitPanel.cpp")));

        // Commit panel buttons prompt -> picks CommitPanel.cpp (+ Worktree / + Stash)
        const QString gitRefs = ScreenshotCodeLocator::locateCodeRefs(
            repo, ocr, QStringLiteral("Where are the + Worktree and + Stash buttons in the commit panel?"), 2, 5);
        QVERIFY2(gitRefs.contains(QStringLiteral("CommitPanel.cpp")), qPrintable(gitRefs));
        QVERIFY(gitRefs.contains(QStringLiteral("+ Worktree")));
    }

    void testCompactHandoffIsSmallAndKeepsKeyFacts() {
        HarnessSession s;
        for (int i = 0; i < 8; ++i) {
            SessionTurn u;
            u.role = QStringLiteral("user");
            u.text = QStringLiteral("Question %1 ").arg(i) + QString(3000, QLatin1Char('q'));
            s.turns.append(u);
            SessionTurn a;
            a.role = QStringLiteral("assistant");
            a.provider = CliAgent::Agy;
            a.text = QString(3000, QLatin1Char('a')) + QStringLiteral(" Answer %1").arg(i);
            a.filesTouched = {QStringLiteral("src/file%1.cpp").arg(i)};
            s.turns.append(a);
        }
        s.openReviewFindings = {QStringLiteral("fix null check")};
        s.lastProvider = CliAgent::Agy;

        // Cross-provider handoff (Agy -> Claude) on a long session must also stay compact
        const QString crossHandoff = ContextPacketBuilder::buildForProvider(s, CliAgent::Claude);
        QVERIFY2(crossHandoff.size() <= 6000, qPrintable(QString::number(crossHandoff.size())));
        QVERIFY(crossHandoff.contains(QStringLiteral("handed off from AGY")));
        QVERIFY(crossHandoff.contains(QStringLiteral("Answer 7")));
        QVERIFY(!crossHandoff.contains(QString(1000, QLatin1Char('q'))));
        QVERIFY(crossHandoff.contains(QStringLiteral("src/file0.cpp")));
        QVERIFY(crossHandoff.contains(QStringLiteral("fix null check")));

        // Same-provider compact handoff stays even tighter (<= 4000 chars)
        const QString compact = ContextPacketBuilder::buildCompactHandoff(s, CliAgent::Claude);
        QVERIFY2(compact.size() <= 4000, qPrintable(QString::number(compact.size())));
        QVERIFY(compact.contains(QStringLiteral("Answer 7")));      // latest turn kept
        QVERIFY(!compact.contains(QString(700, QLatin1Char('q'))));  // old turns only summarized
        QVERIFY(compact.contains(QStringLiteral("src/file0.cpp")));  // files touched survive
        QVERIFY(compact.contains(QStringLiteral("fix null check")));
        QVERIFY(compact.startsWith(QStringLiteral("<session_handoff>")));
        QVERIFY(compact.endsWith(QStringLiteral("</session_handoff>")));
    }

    void testLastContextTokensRoundTrip() {
        HarnessSession s;
        s.lastContextTokens = 123456;
        const HarnessSession r = HarnessSession::fromJson(s.toJson());
        QCOMPARE(r.lastContextTokens, qint64(123456));
    }

    void testOrchestratorLifecycleAndToggles() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        HarnessOrchestrator orch;
        orch.setProjectPath(tmp.path());

        // Initial session created automatically
        QCOMPARE(orch.openTabIds().size(), 1);
        const QString s1 = orch.openTabIds().first();

        // Create a second parallel session
        const QString s2 = orch.createSession(QStringLiteral("Second Task"));
        QCOMPARE(orch.openTabIds().size(), 2);

        // Toggle instruction presets & settings per session
        orch.setSessionPresetActive(s2, QStringLiteral("solid"), true);
        orch.setSessionPresetActive(s2, QStringLiteral("tests"), true);
        orch.setSessionReviewEnabled(s2, false);
        orch.setSessionAutoCompactEnabled(s2, false);
        orch.setSessionManualOverride(s2, CliAgent::OpenCode, QStringLiteral("gpt-5"), ReasoningEffort::High);

        const HarnessSession *sess2 = orch.session(s2);
        QVERIFY(sess2 != nullptr);
        QVERIFY(sess2->activePresetIds.contains(QStringLiteral("solid")));
        QVERIFY(sess2->activePresetIds.contains(QStringLiteral("tests")));
        QCOMPARE(sess2->reviewEnabled, false);
        QCOMPARE(sess2->autoCompactEnabled, false);
        QCOMPARE(*sess2->manualProvider, CliAgent::OpenCode);
        QCOMPARE(sess2->manualModel, QStringLiteral("gpt-5"));
        QCOMPARE(*sess2->manualEffort, ReasoningEffort::High);

        // Turn off a preset
        orch.setSessionPresetActive(s2, QStringLiteral("solid"), false);
        QVERIFY(!orch.session(s2)->activePresetIds.contains(QStringLiteral("solid")));

        // Submit prompt in Suggest mode -> emits routeProposed and enters AwaitingRouteConfirm (if CLIs installed)
        QSignalSpy routeSpy(&orch, &HarnessOrchestrator::routeProposed);
        orch.submitPrompt(s2, QStringLiteral("Add a helper"));
        if (!AiRunner::detectInstalledClis().isEmpty()) {
            QCOMPARE(routeSpy.count(), 1);
            QCOMPARE(orch.session(s2)->state, SessionRunState::AwaitingRouteConfirm);
            orch.cancelPendingRoute(s2);
            QCOMPARE(orch.session(s2)->state, SessionRunState::Idle);
        }

        // Rename, pin, close tab, reopen from history, delete
        orch.renameSession(s2, QStringLiteral("Renamed Task"));
        QCOMPARE(orch.session(s2)->title, QStringLiteral("Renamed Task"));
        orch.setSessionPinned(s2, true);
        orch.closeSessionTab(s2);
        QCOMPARE(orch.openTabIds().size(), 1);
        QVERIFY(orch.openSession(s2));
        QCOMPARE(orch.openTabIds().size(), 2);
        orch.deleteSession(s2);
        QCOMPARE(orch.openTabIds().size(), 1);
        Q_UNUSED(s1);
    }

    // Asked for a worktree and unable to make one: nothing may run in the project folder.
    void testNoRunWithoutTheRequestedWorktree() {
        QTemporaryDir bin, proj;
        QVERIFY(bin.isValid() && proj.isValid()); // proj is not a git repository
        const QString marker = bin.filePath(QStringLiteral("ran"));
        QFile f(bin.filePath(QStringLiteral("agy")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QStringLiteral("#!/bin/sh\ncase \"$*\" in *'output ONLY the title'*) ;; *) touch \"%1\" ;; esac\n").arg(marker).toUtf8());
        f.close();
        QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::ExeOwner));
        const auto restore = useFakeClis(bin.path());
        QVERIFY(AiRunner::detectInstalledClis(true).contains(CliAgent::Agy));

        HarnessOrchestrator orch;
        orch.setPlanningSupported(true);
        orch.setProjectPath(proj.path());
        // A single run, and a plan.
        for (const QString &prompt : {QStringLiteral("Add a helper"), QStringLiteral("commit")}) {
            const QString sid = orch.createSession(prompt);
            orch.setSessionWorktreeEnabled(sid, true);
            QSignalSpy routeSpy(&orch, &HarnessOrchestrator::routeProposed);
            QSignalSpy settled(&orch, &HarnessOrchestrator::sessionSettled);
            QStringList errors;
            const auto seen = connect(&orch, &HarnessOrchestrator::timelineEventAdded, this,
                                      [&errors](const QString &, const TimelineEvent &ev) {
                                          if (ev.kind == TimelineEventKind::Error) errors << ev.title;
                                      });
            QVERIFY(orch.submitPrompt(sid, prompt));
            QTRY_COMPARE_WITH_TIMEOUT(routeSpy.count(), 1, 10000);
            QCOMPARE(orch.plan(sid) != nullptr, prompt == QLatin1String("commit"));
            orch.confirmRoute(sid, routeSpy.takeFirst().at(1).value<RouteProposal>());
            QTRY_VERIFY_WITH_TIMEOUT(!settled.isEmpty(), 10000);
            disconnect(seen);

            QCOMPARE(errors, QStringList{QStringLiteral("Could not create the worktree")});
            QCOMPARE(orch.session(sid)->state, SessionRunState::Error);
            QVERIFY(orch.session(sid)->worktreePath.isEmpty());
            QVERIFY(!orch.isSessionRunning(sid));
            QVERIFY(!QFile::exists(marker));
        }
    }

    // Drives the real orchestrator against a fake `agy` executable that records the prompt/args it
    // receives and reports large usage. Verifies (1) @file#Symbol sends only the excerpt and
    // (2) the proactive fresh-session handoff once the reported context passes the threshold.
    void testStopWhileScoutingStartsNothing() {
        QTemporaryDir proj, bin;
        QVERIFY(proj.isValid() && bin.isValid());
        QFile file(proj.filePath(QStringLiteral("file.txt")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("one\n");
        file.close();
        QFile agy(bin.filePath(QStringLiteral("agy")));
        QVERIFY(agy.open(QIODevice::WriteOnly));
        agy.write("#!/bin/sh\nsleep 1\necho 'look at file.txt'\n");
        agy.close();
        QVERIFY(agy.setPermissions(QFile::ReadOwner | QFile::ExeOwner));
        const auto restore = useFakeClis(bin.path());
        QVERIFY(AiRunner::detectInstalledClis(true).contains(CliAgent::Agy));

        HarnessOrchestrator orch;
        orch.setProjectPath(proj.path());
        const QString sid = orch.openTabIds().first();
        QSignalSpy proposed(&orch, &HarnessOrchestrator::routeProposed);
        const QString prompt = QStringLiteral("please implement a retry feature in file.txt");
        QVERIFY(orch.submitPrompt(sid, prompt));
        QVERIFY(orch.isSessionBusy(sid));
        QVERIFY2(proposed.isEmpty(), "the request was not scouted first");

        orch.stopSession(sid);
        QCOMPARE(orch.session(sid)->state, SessionRunState::Interrupted);
        QTRY_VERIFY_WITH_TIMEOUT(!orch.isSessionBusy(sid), 10000);
        QVERIFY(proposed.isEmpty());
        QCOMPARE(orch.session(sid)->state, SessionRunState::Interrupted);

        // The session still works.
        QVERIFY(orch.submitPrompt(sid, prompt));
        QTRY_COMPARE_WITH_TIMEOUT(proposed.count(), 1, 10000);
    }

    void testSessionRunningElsewhereIsRefusedAndNotOverwritten() {
        QTemporaryDir proj;
        QVERIFY(proj.isValid());
        HarnessOrchestrator orch;
        orch.setProjectPath(proj.path());
        const QString sid = orch.openTabIds().first();
        HarnessSessionStore other;

        auto lock = other.lockSession(sid);
        QVERIFY(lock);
        QVERIFY(!other.lockSession(sid));
        QVERIFY(!orch.submitPrompt(sid, QStringLiteral("hello")));
        QVERIFY(!orch.isSessionBusy(sid));

        // The other process saves a turn; neither now nor later may a stale copy replace it.
        HarnessSession theirs = *other.loadSession(sid);
        SessionTurn turn;
        turn.id = QStringLiteral("t-other");
        turn.role = QStringLiteral("user");
        turn.text = QStringLiteral("from elsewhere");
        theirs.turns.append(turn);
        theirs.updatedMs += 1000;
        QVERIFY(other.saveSession(theirs));
        orch.setSessionReviewEnabled(sid, true);
        QCOMPARE(other.loadSession(sid)->turns.size(), 1);

        lock.reset();
        orch.setSessionPinned(sid, true);
        QCOMPARE(other.loadSession(sid)->turns.size(), 1);
        QVERIFY(other.loadSession(sid)->pinned);
    }

    void testFakeCliExcerptAndFreshHandoff() {
        QTemporaryDir bin;
        QTemporaryDir proj;
        QTemporaryDir logs;
        QVERIFY(bin.isValid() && proj.isValid() && logs.isValid());

        const QString script = QDir(bin.path()).filePath(QStringLiteral("agy"));
        {
            QFile f(script);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
            f.write(QStringLiteral(
                "#!/bin/sh\n"
                "d=\"%1\"\n"
                "n=$(ls \"$d\" | wc -l | tr -d ' ')\n"
                "out=\"$d/call_$n.txt\"\n"
                // The tab-title request runs alongside the task and must not take its slot.
                "case \"$*\" in *'output ONLY the title'*) out=/dev/null ;; esac\n"
                "for a in \"$@\"; do printf '%s\\n---ARG---\\n' \"$a\" >> \"$out\"; done\n"
                "echo '{\"event\":\"init\",\"conversation_id\":\"fake-conv\"}'\n"
                "echo '{\"event\":\"step_update\",\"step_update\":{\"step_type\":\"agent_response\",\"text_delta\":\"ok\"}}'\n"
                "echo '{\"event\":\"result\",\"result\":{\"status\":\"SUCCESS\",\"usage\":{\"input_tokens\":30000,\"output_tokens\":50,\"cache_read_tokens\":130000}}}'\n"
            ).arg(logs.path()).toUtf8());
            f.close();
            QFile::setPermissions(script, QFile::permissions(script) | QFileDevice::ExeUser | QFileDevice::ExeGroup | QFileDevice::ExeOther);
        }
        QDir().mkpath(QDir(proj.path()).filePath(QStringLiteral("src")));
        {
            QFile src(QDir(proj.path()).filePath(QStringLiteral("src/a.cpp")));
            QVERIFY(src.open(QIODevice::WriteOnly | QIODevice::Text));
            src.write("int Foo::unrelated() {\n    return 111;\n}\n\n"
                      "int Foo::target(int x) {\n    return x * 424242;\n}\n\n"
                      "int Foo::other() {\n    return 222;\n}\n");
        }

        const auto restore = useFakeClis(bin.path());
        QVERIFY(AiRunner::detectInstalledClis(true).contains(CliAgent::Agy));

        auto readCall = [&](int n) {
            QFile f(QDir(logs.path()).filePath(QStringLiteral("call_%1.txt").arg(n)));
            return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
        };
        auto runTurn = [&](HarnessOrchestrator &orch, const QString &sid, const QString &prompt) {
            QSignalSpy routeSpy(&orch, &HarnessOrchestrator::routeProposed);
            orch.submitPrompt(sid, prompt);
            QTRY_COMPARE_WITH_TIMEOUT(routeSpy.count(), 1, 10000);
            RouteProposal prop = routeSpy.takeFirst().at(1).value<RouteProposal>();
            prop.provider = CliAgent::Agy;
            prop.model.clear();
            orch.confirmRoute(sid, prop);
            QTRY_VERIFY_WITH_TIMEOUT(!orch.isSessionRunning(sid), 20000);
        };

        HarnessOrchestrator orch;
        orch.setProjectPath(proj.path());
        const QString sid = orch.openTabIds().first();
        orch.setSessionReviewEnabled(sid, false);

        QSignalSpy settled(&orch, &HarnessOrchestrator::sessionSettled);

        // Turn 1: excerpt only, fresh session.
        runTurn(orch, sid, QStringLiteral("What does @src/a.cpp#Foo::target return?"));
        const QString c0 = readCall(0);
        QVERIFY2(!c0.isEmpty(), "fake agy was not invoked");
        QVERIFY2(c0.contains(QStringLiteral("<scoped_excerpts>")), qPrintable(c0.left(1500)));
        QVERIFY(c0.contains(QStringLiteral("x * 424242")));
        QVERIFY(!c0.contains(QStringLiteral("return 111")));
        QVERIFY(!c0.contains(QStringLiteral("return 222")));
        QTRY_COMPARE(settled.count(), 1);
        QVERIFY(!orch.isSessionBusy(sid));
        QVERIFY(!HarnessSessionStore().isSessionLocked(sid));
        QVERIFY(!c0.contains(QStringLiteral("--conversation")));

        const HarnessSession *s = orch.session(sid);
        QVERIFY(s);
        QCOMPARE(s->lastContextTokens, qint64(160000));
        QCOMPARE(s->cliSessionIds.value(CliAgent::Agy), QStringLiteral("fake-conv"));

        // Turn 2: context (160k) is over the 150k threshold -> fresh session with compact handoff.
        runTurn(orch, sid, QStringLiteral("Now double it."));
        const QString c1 = readCall(1);
        QVERIFY2(!c1.isEmpty(), "second fake agy call missing");
        QVERIFY(c1.contains(QStringLiteral("<session_handoff>")));
        QVERIFY(!c1.contains(QStringLiteral("--conversation")));
        QVERIFY(c1.contains(QStringLiteral("Now double it.")));

        // Turn 3: there is now enough behind to summarise, so the summarizer is asked before the handoff.
        runTurn(orch, sid, QStringLiteral("And triple it."));
        const QString summarising = readCall(2), c3 = readCall(3);
        QVERIFY2(summarising.contains(QStringLiteral("## Turns to Compact")), qPrintable(summarising.left(1500)));
        QVERIFY2(c3.contains(QStringLiteral("## Session Summary\nok")), qPrintable(c3.left(1500)));
        QVERIFY(c3.contains(QStringLiteral("And triple it.")));
        QVERIFY(!c3.contains(QStringLiteral("--conversation")));
        s = orch.session(sid);
        QVERIFY(std::any_of(s->timeline.cbegin(), s->timeline.cend(), [](const TimelineEvent &ev) {
            return ev.kind == TimelineEventKind::CompactionMarker && ev.title.contains(QStringLiteral("turns summarized"));
        }));
    }

    void testPastedLinesAreKeptAsWritten() {
        const QString text = QStringLiteral("Boom: null\n  at very.long.library.frame.Dispatcher.invoke(Dispatcher.java:112)\n  at very.long.library.frame.Executor.run(Executor.java:48)\n  at app.Main(Main.kt:7)\n  at lib.c");
        const QString kept = ContextPacketBuilder::keepPastedLines(text, QStringLiteral("Here are 2 lines:\n1, 4, 90-95"));
        QCOMPARE(kept, QStringLiteral("Boom: null\n… (2 lines left out)\n  at app.Main(Main.kt:7)\n… (1 line left out)"));
        QVERIFY(ContextPacketBuilder::keepPastedLines(text, QStringLiteral("I cannot tell.")).isEmpty());
        QVERIFY(ContextPacketBuilder::keepPastedLines(text, QStringLiteral("1-5")).isEmpty()); // nothing saved

        QStringList many;
        for (int i = 1; i <= 500; ++i) many << QStringLiteral("line %1").arg(i);
        const QString prompt = ContextPacketBuilder::buildPastePrompt(many.join(QLatin1Char('\n')), 1000);
        QVERIFY(prompt.contains(QStringLiteral("1| line 1\n")));
        QVERIFY(prompt.contains(QStringLiteral("500| line 500\n")));
        QVERIFY(prompt.contains(QStringLiteral("are not shown")));
        QVERIFY(prompt.size() < 2200);
    }

    void testModelSummaryGetsRoomAndFallbackSaysSo() {
        HarnessSession s;
        for (int i = 0; i < 4; ++i) {
            SessionTurn t;
            t.role = i % 2 ? QStringLiteral("assistant") : QStringLiteral("user");
            t.text = QStringLiteral("Turn %1").arg(i);
            s.turns << t;
        }
        const QString summary = QString(3500, QLatin1Char('s')) + QStringLiteral(" NEXT-STEP");
        HarnessSession excerpts = s;
        ContextPacketBuilder::applyCompaction(s, summary, 2);
        QVERIFY(ContextPacketBuilder::buildForProvider(s, CliAgent::Claude).contains(QStringLiteral("NEXT-STEP")));
        QVERIFY(ContextPacketBuilder::buildCompactHandoff(s, CliAgent::Claude).contains(QStringLiteral("NEXT-STEP")));
        QVERIFY(!s.timeline.last().title.contains(QStringLiteral("no summarizer answer")));
        ContextPacketBuilder::applyCompaction(excerpts, QStringLiteral("x"), 2, true);
        QVERIFY(excerpts.timeline.last().title.contains(QStringLiteral("no summarizer answer")));
    }

    void testEveryPhaseIsToldOfOtherSessions() {
        QTemporaryDir bin;
        QTemporaryDir proj;
        QTemporaryDir logs;
        QVERIFY(bin.isValid() && proj.isValid() && logs.isValid());
        auto git = [&proj](const QStringList &args) {
            QProcess p;
            p.setWorkingDirectory(proj.path());
            p.start(QStringLiteral("git"), QStringList{QStringLiteral("-c"), QStringLiteral("user.name=Test"),
                                                        QStringLiteral("-c"), QStringLiteral("user.email=test@example.com")} + args);
            return p.waitForFinished() && p.exitCode() == 0;
        };
        QFile src(proj.filePath(QStringLiteral("a.txt")));
        QVERIFY(src.open(QIODevice::WriteOnly));
        src.write("one\n");
        src.close();
        QVERIFY(git({QStringLiteral("init"), QStringLiteral("-q")}));
        QVERIFY(git({QStringLiteral("add"), QStringLiteral("a.txt")}));
        QVERIFY(git({QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("base")}));
        QVERIFY(src.open(QIODevice::WriteOnly)); // something to review
        src.write("two\n");
        src.close();

        QFile script(bin.filePath(QStringLiteral("agy")));
        QVERIFY(script.open(QIODevice::WriteOnly));
        script.write(QStringLiteral(
            "#!/bin/sh\n"
            "out=$(mktemp \"%1/call.XXXXXX\")\n"
            "printf '%s\\n' \"$@\" > \"$out\"\n"
            "echo '{\"event\":\"result\",\"result\":{\"status\":\"SUCCESS\",\"response\":\"ok\"}}'\n"
        ).arg(logs.path()).toUtf8());
        script.close();
        QVERIFY(script.setPermissions(script.permissions() | QFileDevice::ExeUser));
        const auto restore = useFakeClis(bin.path());
        QVERIFY(AiRunner::detectInstalledClis(true).contains(CliAgent::Agy));

        auto sentWith = [&logs](const QString &marker) {
            const QDir dir(logs.path());
            for (const QString &name : dir.entryList(QDir::Files)) {
                QFile f(dir.filePath(name));
                if (!f.open(QIODevice::ReadOnly)) continue;
                const QString call = QString::fromUtf8(f.readAll());
                if (call.contains(marker)) return call;
            }
            return QString();
        };
        auto toldInPreamble = [](const QString &call) {
            const qsizetype note = call.indexOf(QStringLiteral("another AI session may be working in this folder at the same time"));
            return note > call.indexOf(QStringLiteral("<common_instructions>"))
                && note < call.indexOf(QStringLiteral("</common_instructions>"));
        };

        HarnessOrchestrator orch;
        orch.setProjectPath(proj.path());
        const QString sid = orch.createSession(QStringLiteral("Note")); // named, so no agent is asked for a title
        orch.setSessionReviewEnabled(sid, false);
        QSignalSpy routeSpy(&orch, &HarnessOrchestrator::routeProposed);
        orch.submitPrompt(sid, QStringLiteral("Change a.txt NOTE_EXECUTE"));
        QTRY_COMPARE_WITH_TIMEOUT(routeSpy.count(), 1, 10000);
        RouteProposal prop = routeSpy.takeFirst().at(1).value<RouteProposal>();
        prop.provider = CliAgent::Agy;
        prop.model.clear();
        orch.confirmRoute(sid, prop);
        QTRY_VERIFY_WITH_TIMEOUT(!orch.isSessionBusy(sid), 20000);
        const QString execute = sentWith(QStringLiteral("NOTE_EXECUTE"));
        QVERIFY2(toldInPreamble(execute), qPrintable(execute.left(1500)));

        const QString reviewMarker = QStringLiteral("Review the following code changes made for this task");
        orch.runReviewNow(sid);
        QTRY_VERIFY_WITH_TIMEOUT(!sentWith(reviewMarker).isEmpty(), 20000);
        QTRY_VERIFY_WITH_TIMEOUT(!orch.isSessionBusy(sid), 20000);
        const QString review = sentWith(reviewMarker);
        QVERIFY2(toldInPreamble(review), qPrintable(review.left(1500)));

        const QString verifyMarker = QStringLiteral("Verify that the completed work satisfies every requirement");
        orch.runVerifyNow(sid);
        QTRY_VERIFY_WITH_TIMEOUT(!sentWith(verifyMarker).isEmpty(), 20000);
        QTRY_VERIFY_WITH_TIMEOUT(!orch.isSessionBusy(sid), 20000);
        const QString verify = sentWith(verifyMarker);
        QVERIFY2(toldInPreamble(verify), qPrintable(verify.left(1500)));
    }

    void testOpenCodeRunReceivesStdinEof() {
        QTemporaryDir bin;
        QTemporaryDir proj;
        QVERIFY(bin.isValid() && proj.isValid());

        // A real `opencode run` waits for stdin EOF even when the prompt is
        // passed as an argument. With QProcess's default open stdin pipe it
        // hangs forever; this fake blocks the same way if stdin stays open.
        const QString script = QDir(bin.path()).filePath(QStringLiteral("opencode"));
        {
            QFile f(script);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
            f.write(QStringLiteral(
                "#!/bin/sh\n"
                "cat >/dev/null\n"
                "echo '{\"type\":\"step_start\",\"sessionID\":\"fake-opencode-session\"}'\n"
                "echo '{\"type\":\"text\",\"part\":{\"text\":\"ok\"}}'\n"
                "echo '{\"type\":\"step_finish\",\"part\":{\"reason\":\"stop\"}}'\n"
            ).toUtf8());
            f.close();
            QFile::setPermissions(script, QFile::permissions(script) | QFileDevice::ExeUser | QFileDevice::ExeGroup | QFileDevice::ExeOther);
        }

        const auto restore = useFakeClis(bin.path());

        AiProcess proc;
        QSignalSpy finished(&proc, &AiProcess::finished);
        AiRunOptions opts;
        opts.prompt = QStringLiteral("Reply with exactly: OK");
        opts.cwd = proj.path();
        opts.reasoningEffort = ReasoningEffort::Low;
        proc.start(CliAgent::OpenCode, opts);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        QCOMPARE(finished.at(0).at(1).toBool(), false);
    }

    // Real-agy measurement of the fresh-session handoff. Gated: PL_TEST_LIVE_HANDOFF=<repo path>.
    // Runs the same multi-turn read-only conversation with the handoff off and on and prints the
    // provider-reported context tokens per turn.
    void testLiveHandoffMeasurement() {
        const QString repo = qEnvironmentVariable("PL_TEST_LIVE_HANDOFF");
        if (repo.isEmpty()) QSKIP("Set PL_TEST_LIVE_HANDOFF=<repo path> to run the live handoff measurement");
        if (!AiRunner::detectInstalledClis(true).contains(CliAgent::Agy)) QSKIP("agy CLI not installed");

        const QStringList questions = {
            QStringLiteral("Read-only, do not edit files. In pluminate-ai/harness/WorktreeManager.cpp what does commitContext return for a commit? One sentence."),
            QStringLiteral("Read-only. In HarnessOrchestrator.cpp, how does handleProcessFinished record per-phase tokens? One sentence."),
            QStringLiteral("Read-only. In ContextPacketBuilder.cpp when does buildForProvider return an empty packet? One sentence."),
            QStringLiteral("Read-only. What does ScopeContext::excerpt do when given a symbol? One sentence."),
            QStringLiteral("Read-only. In HarnessTypes.cpp what does HarnessConfig::load do for reviewEnabledByDefault? One sentence."),
            QStringLiteral("Read-only. Given everything above, which of those functions touch session token accounting? One sentence."),
        };
        QSettings settings;
        const QVariant oldThreshold = settings.value("ai/harness/freshHandoffContextTokens");
        const auto restore = qScopeGuard([&] {
            if (oldThreshold.isValid()) settings.setValue("ai/harness/freshHandoffContextTokens", oldThreshold);
            else settings.remove("ai/harness/freshHandoffContextTokens");
        });

        for (const int threshold : {0, 50000}) {
            settings.setValue("ai/harness/freshHandoffContextTokens", threshold);
            HarnessOrchestrator orch;
            orch.reloadConfig();
            orch.setProjectPath(repo);
            const QString sid = orch.createSession(QStringLiteral("handoff-%1").arg(threshold));
            orch.setSessionReviewEnabled(sid, false);
            QStringList perTurn;
            qint64 sum = 0;
            for (const QString &q : questions) {
                QSignalSpy routeSpy(&orch, &HarnessOrchestrator::routeProposed);
                orch.submitPrompt(sid, q);
                QTRY_COMPARE_WITH_TIMEOUT(routeSpy.count(), 1, 20000);
                RouteProposal prop = routeSpy.takeFirst().at(1).value<RouteProposal>();
                prop.provider = CliAgent::Agy;
                prop.model.clear();
                orch.confirmRoute(sid, prop);
                QTRY_VERIFY_WITH_TIMEOUT(!orch.isSessionRunning(sid), 240000);
                const qint64 ctx = orch.session(sid)->lastContextTokens;
                perTurn << QString::number(ctx);
                sum += ctx;
            }
            qInfo().noquote() << QStringLiteral("HANDOFF_MEASURE threshold=%1 perTurnContext=[%2] total=%3")
                                     .arg(threshold).arg(perTurn.join(QStringLiteral(", "))).arg(sum);
        }
    }

    void testLiveEndToEndWithAgy() {
        if (!qEnvironmentVariableIsSet("PL_TEST_LIVE_CLI")) {
            QSKIP("Set PL_TEST_LIVE_CLI=1 to run live CLI end-to-end test");
        }
        const auto installed = AiRunner::detectInstalledClis(true);
        if (!installed.contains(CliAgent::Agy)) {
            QSKIP("agy CLI not installed");
        }

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        HarnessOrchestrator orch;
        orch.setProjectPath(tmp.path());
        const QString sid = orch.openTabIds().first();

        QSignalSpy routeSpy(&orch, &HarnessOrchestrator::routeProposed);
        QSignalSpy deltaSpy(&orch, &HarnessOrchestrator::liveTextDelta);

        orch.setSessionReviewEnabled(sid, false);
        orch.submitPrompt(sid, QStringLiteral("Reply with the single word: PONG"));
        QCOMPARE(routeSpy.count(), 1);

        RouteProposal prop = routeSpy.takeFirst().at(1).value<RouteProposal>();
        prop.provider = CliAgent::Agy;
        prop.model.clear();

        orch.confirmRoute(sid, prop);
        QVERIFY(orch.isSessionRunning(sid));

        QTRY_VERIFY_WITH_TIMEOUT(!orch.isSessionRunning(sid), 45000);

        const HarnessSession *sess = orch.session(sid);
        QVERIFY(sess != nullptr);
        QCOMPARE(sess->state, SessionRunState::Completed);
        QVERIFY(deltaSpy.count() > 0);
        QVERIFY(sess->totalInputTokens > 0);
        QVERIFY(sess->totalOutputTokens > 0);
        QCOMPARE(sess->turns.size(), 2);
        QVERIFY(sess->turns[1].text.contains(QStringLiteral("PONG"), Qt::CaseInsensitive));

        // Verify seamless context handoff packet when switching to OpenCode
        const QString handoff = ContextPacketBuilder::buildForProvider(*sess, CliAgent::OpenCode);
        QVERIFY(handoff.contains(QStringLiteral("<shared_session_context>")));
        QVERIFY(handoff.contains(QStringLiteral("PONG")));
    }

    void testRealFlutterPluginTask() {
        if (!qEnvironmentVariableIsSet("PL_TEST_FLUTTER_TASK")) {
            QSKIP("Set PL_TEST_FLUTTER_TASK=1 to run the real Flutter-plugin orchestration task");
        }
        const QString repoRoot = QStringLiteral("/Volumes/DATA/Work/pluminate");
        HarnessOrchestrator orch;
        orch.setProjectPath(repoRoot);
        const QString sid = orch.createSession(QStringLiteral("Flutter Plugin Gate Test"));

        orch.setSessionWorktreeEnabled(sid, true);
        orch.setSessionReviewEnabled(sid, true);
        orch.setSessionVerifyEnabled(sid, false); // keep test fast and inspectable

        QObject::connect(&orch, &HarnessOrchestrator::timelineEventAdded, this,
                         [](const QString &, const TimelineEvent &ev) {
                             qInfo().noquote() << "[TIMELINE]" << timelineEventKindId(ev.kind)
                                               << "|" << ev.title
                                               << "|" << ev.body.left(240).simplified();
                         });

        QSignalSpy routeSpy(&orch, &HarnessOrchestrator::routeProposed);

        const QString task = QStringLiteral(
            "Make the Flutter view shown on the bottom dock only if the Flutter plugin is enabled in Settings. "
            "Check how plugins are checked in Settings and how the Flutter tool is registered, then implement the change cleanly.");

        orch.submitPrompt(sid, task);

        // Wait for Scout (if enabled) + RouteProposal
        QTRY_VERIFY_WITH_TIMEOUT(routeSpy.count() >= 1, 60000);
        RouteProposal prop = routeSpy.takeFirst().at(1).value<RouteProposal>();
        qInfo().noquote() << "[ROUTE] complexity=" << taskComplexityLabel(prop.complexity)
                          << "tier=" << modelTierLabel(prop.tier)
                          << "provider=" << cliLabel(prop.provider)
                          << "reason=" << prop.reason;

        // Run with AGY (authenticated on this machine)
        prop.provider = CliAgent::Agy;
        prop.model.clear();
        orch.confirmRoute(sid, prop);

        // Wait for Execute (+ optional Review) to finish
        QTRY_VERIFY_WITH_TIMEOUT(
            orch.session(sid) && !orch.isSessionRunning(sid)
                && (orch.session(sid)->state == SessionRunState::Completed
                    || orch.session(sid)->state == SessionRunState::Error),
            240000);

        const HarnessSession *sess = orch.session(sid);
        QVERIFY(sess != nullptr);
        qInfo().noquote() << "[RESULT] state=" << sessionRunStateLabel(sess->state)
                          << "worktree=" << sess->worktreePath
                          << "branch=" << sess->worktreeBranch
                          << "inTok=" << sess->totalInputTokens
                          << "outTok=" << sess->totalOutputTokens
                          << "timelineEvents=" << sess->timeline.size();

        // Clean up the test worktree afterward so repo stays clean
        if (!sess->worktreePath.isEmpty()) {
            QString err;
            orch.removeWorktree(sid, &err);
        }
        orch.deleteSession(sid);
        QCOMPARE(sess->state, SessionRunState::Completed);
    }

    void testSkillStore() {
        QTemporaryDir projDir;
        QTemporaryDir userClaudeDir;
        QVERIFY(projDir.isValid() && userClaudeDir.isValid());

        // Project skill overrides user skill of the same name
        QDir(projDir.path()).mkpath(QStringLiteral(".claude/skills/deploy"));
        {
            QFile f(projDir.filePath(QStringLiteral(".claude/skills/deploy/SKILL.md")));
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
            f.write("---\nname: deploy\ndescription: Project deploy skill\nargument-hint: <env>\n---\nDeploy to $0 from ${CLAUDE_SKILL_DIR}.\n");
        }
        QDir(userClaudeDir.path()).mkpath(QStringLiteral("skills/deploy"));
        {
            QFile f(userClaudeDir.filePath(QStringLiteral("skills/deploy/SKILL.md")));
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
            f.write("---\nname: deploy\ndescription: User deploy skill\n---\nUser body.\n");
        }
        // User legacy command with disable-model-invocation
        QDir(userClaudeDir.path()).mkpath(QStringLiteral("commands"));
        {
            QFile f(userClaudeDir.filePath(QStringLiteral("commands/quick-check.md")));
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
            f.write("---\ndescription: Run quick check\ndisable-model-invocation: true\n---\nCheck $ARGUMENTS now.\n");
        }

        const SkillStore store(projDir.path(), userClaudeDir.path());
        const QList<ClaudeSkill> skills = store.list();
        QCOMPARE(skills.size(), 2);

        const auto deploy = store.find(QStringLiteral("deploy"));
        QVERIFY(deploy.has_value());
        QCOMPARE(deploy->scope, QStringLiteral("project"));
        QCOMPARE(deploy->description, QStringLiteral("Project deploy skill"));
        QCOMPARE(deploy->argumentHint, QStringLiteral("<env>"));

        const QString expanded = SkillStore::expand(*deploy, QStringLiteral("staging"));
        QVERIFY(expanded.contains(QStringLiteral("Deploy to staging from ")));
        QVERIFY(expanded.contains(deploy->dir));

        const auto check = store.find(QStringLiteral("quick-check"));
        QVERIFY(check.has_value());
        QVERIFY(check->disableModelInvocation);
        QVERIFY(SkillStore::expand(*check, QStringLiteral("src/")).contains(QStringLiteral("Check src/ now.")));

        // Catalog includes deploy but omits disable-model-invocation skill
        const QString catalog = store.promptText();
        QVERIFY(catalog.contains(QStringLiteral("<available_skills>")));
        QVERIFY(catalog.contains(QStringLiteral("deploy")));
        QVERIFY(!catalog.contains(QStringLiteral("quick-check")));

        // Arguments as Claude Code reads them: from 0, quoted, named, and in one pass
        ClaudeSkill args;
        args.dir = QStringLiteral("/d");
        args.argumentNames = {QStringLiteral("issue"), QStringLiteral("branch")};
        args.body = QStringLiteral("a=$0 b=$ARGUMENTS[1] c=$issue d=[$branch] e=$7 f=\\$0 g=$HOME");
        QVERIFY(SkillStore::expand(args, QStringLiteral("\"two words\" '$0'"))
                    .contains(QStringLiteral("a=two words b=$0 c=two words d=[$0] e=$7 f=$0 g=$HOME\n</skill>")));
        QVERIFY(SkillStore::expand(args, QStringLiteral("x\\1")).contains(QStringLiteral("a=x\\1 b=$ARGUMENTS[1] c=x\\1 d=[]")));

        // Plugins: only those installed and enabled, named after the plugin
        const auto write = [](const QString &path, const QByteArray &text) {
            QDir().mkpath(QFileInfo(path).path());
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(text);
        };
        write(userClaudeDir.filePath(QStringLiteral("cache/on/.claude-plugin/plugin.json")), "{\"name\":\"tools\"}");
        write(userClaudeDir.filePath(QStringLiteral("commands/quoted.md")),
              "---\ndescription: \"say \\\"hi\\\"\"\nargument-hint: 'it''s'\n---\nHi.\n");
        QCOMPARE(store.find(QStringLiteral("quoted"))->description, QStringLiteral("say \"hi\""));
        QCOMPARE(store.find(QStringLiteral("quoted"))->argumentHint, QStringLiteral("it's"));
        QByteArray installed = "{\"plugins\":{";
        for (const char *name : {"on", "off", "elsewhere"}) {
            const QString root = userClaudeDir.filePath(QStringLiteral("cache/") + QLatin1String(name));
            write(root + QStringLiteral("/skills/lint/SKILL.md"), "Lint with ${CLAUDE_PLUGIN_ROOT}/x.\n");
            installed += QByteArray("\"") + name + "@m\":[{\"installPath\":\"" + root.toUtf8() + "\""
                + (qstrcmp(name, "elsewhere") == 0 ? ",\"projectPath\":\"/nowhere\"" : "") + "}],";
        }
        installed.chop(1);
        write(userClaudeDir.filePath(QStringLiteral("plugins/installed_plugins.json")), installed + "}}");
        write(userClaudeDir.filePath(QStringLiteral("settings.json")),
              "{\"enabledPlugins\":{\"on@m\":true,\"off@m\":true,\"elsewhere@m\":true}}");
        write(projDir.filePath(QStringLiteral(".claude/settings.local.json")), "{\"enabledPlugins\":{\"off@m\":false}}");
        const auto lint = store.find(QStringLiteral("tools:lint")); // the manifest's name, not the key's
        QVERIFY(lint.has_value());
        QVERIFY(!store.find(QStringLiteral("off:lint")));
        QVERIFY(!store.find(QStringLiteral("elsewhere:lint")));
        QVERIFY(SkillStore::expand(*lint).contains(lint->pluginRoot + QStringLiteral("/x.")));

        // InstructionComposer includes skills in preamble
        const QString preamble = InstructionComposer::composePreamble(HarnessConfig(), {}, false, QString(), catalog);
        QVERIFY(preamble.contains(QStringLiteral("<available_skills>")));
    }

    void testChangesLeaveOutAnotherSessionsEdits() {
        QTemporaryDir bin;
        QTemporaryDir proj;
        QTemporaryDir flags;
        QVERIFY(bin.isValid() && proj.isValid() && flags.isValid());
        QProcess git;
        git.setWorkingDirectory(proj.path());
        git.start(QStringLiteral("git"), {QStringLiteral("init"), QStringLiteral("-q")});
        QVERIFY(git.waitForFinished() && git.exitCode() == 0);

        // A writes one file with its edit tool and one through the shell, then waits.
        // B only reads, and ends after A has written.
        const QString script = QDir(bin.path()).filePath(QStringLiteral("agy"));
        {
            QFile f(script);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
            f.write(QStringLiteral(
                "#!/bin/sh\n"
                "d=\"%1\"\n"
                "tool() { printf '{\"event\":\"step_update\",\"step_update\":{\"step_type\":\"tool\",\"state\":\"DONE\",\"tool_name\":\"%s\",\"tool_info\":{\"parameters\":{\"path\":\"%s\"}}}}\\n' \"$1\" \"$2\"; }\n"
                "case \"$*\" in\n"
                "*'output ONLY the title'*) ;;\n"
                "*WRITER*) while [ ! -f \"$d/reading\" ]; do sleep 0.05; done; echo x > tool.mm; echo x > shell.txt; tool write_to_file \"$PWD/tool.mm\"; tool run_command ls; touch \"$d/wrote\"\n"
                "  while [ ! -f \"$d/go\" ]; do sleep 0.05; done ;;\n"
                "*OTHER*) echo x > other.mm; echo x > other.txt; tool write_to_file \"$PWD/other.mm\" ;;\n"
                "*READER*) touch \"$d/reading\"; while [ ! -f \"$d/wrote\" ]; do sleep 0.05; done; tool view_file shell.txt ;;\n"
                "esac\n"
                "echo '{\"event\":\"result\",\"result\":{\"status\":\"SUCCESS\",\"response\":\"ok\"}}'\n"
            ).arg(flags.path()).toUtf8());
            f.close();
            QFile::setPermissions(script, QFile::permissions(script) | QFileDevice::ExeUser);
        }
        const auto restore = useFakeClis(bin.path());
        QVERIFY(AiRunner::detectInstalledClis(true).contains(CliAgent::Agy));

        HarnessOrchestrator orch;
        orch.setProjectPath(proj.path());
        const QString writer = orch.openTabIds().first();
        const QString reader = orch.createSession();

        auto start = [&](const QString &sid, const QString &prompt) {
            orch.setSessionReviewEnabled(sid, false);
            QSignalSpy routeSpy(&orch, &HarnessOrchestrator::routeProposed);
            orch.submitPrompt(sid, prompt);
            QTRY_COMPARE_WITH_TIMEOUT(routeSpy.count(), 1, 10000);
            RouteProposal prop = routeSpy.takeFirst().at(1).value<RouteProposal>();
            prop.provider = CliAgent::Agy;
            prop.model.clear();
            orch.confirmRoute(sid, prop);
        };
        auto changes = [&](const QString &sid) {
            QString out;
            for (const TimelineEvent &ev : orch.session(sid)->timeline) {
                if (ev.kind == TimelineEventKind::ChangesDiff) out += ev.body + QLatin1Char('\n');
            }
            return out;
        };

        start(writer, QStringLiteral("Edit the files. WRITER"));
        start(reader, QStringLiteral("What is in here? READER"));
        QTRY_VERIFY_WITH_TIMEOUT(!orch.isSessionRunning(reader), 20000);
        QVERIFY2(changes(reader).isEmpty(), qPrintable(changes(reader)));

        QFile go(QDir(flags.path()).filePath(QStringLiteral("go")));
        QVERIFY(go.open(QIODevice::WriteOnly));
        go.close();
        QTRY_VERIFY_WITH_TIMEOUT(!orch.isSessionRunning(writer), 20000);
        QVERIFY2(changes(writer).contains(QStringLiteral("tool.mm")), qPrintable(changes(writer)));
        QVERIFY(!changes(writer).contains(QStringLiteral("shell.txt")));

        // Another process (here another orchestrator) comes and goes while the writer is at work.
        for (const char *flag : {"wrote", "go"}) QVERIFY(QFile::remove(QDir(flags.path()).filePath(QLatin1String(flag))));
        for (const char *file : {"tool.mm", "shell.txt"}) QVERIFY(QFile::remove(QDir(proj.path()).filePath(QLatin1String(file))));
        QFile reading(QDir(flags.path()).filePath(QStringLiteral("reading")));
        QVERIFY(reading.exists());
        HarnessOrchestrator elsewhere;
        elsewhere.setProjectPath(proj.path());
        const QString other = elsewhere.createSession();
        const QString third = orch.createSession();
        start(third, QStringLiteral("Edit the files. WRITER"));
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(QDir(flags.path()).filePath(QStringLiteral("wrote"))), 20000);
        elsewhere.setSessionReviewEnabled(other, false);
        QSignalSpy otherRoute(&elsewhere, &HarnessOrchestrator::routeProposed);
        elsewhere.submitPrompt(other, QStringLiteral("Edit the files. OTHER"));
        QTRY_COMPARE_WITH_TIMEOUT(otherRoute.count(), 1, 10000);
        RouteProposal otherProp = otherRoute.takeFirst().at(1).value<RouteProposal>();
        otherProp.provider = CliAgent::Agy;
        otherProp.model.clear();
        elsewhere.confirmRoute(other, otherProp);
        QTRY_VERIFY_WITH_TIMEOUT(!elsewhere.isSessionRunning(other), 20000);
        QString theirs;
        for (const TimelineEvent &ev : elsewhere.session(other)->timeline) {
            if (ev.kind == TimelineEventKind::ChangesDiff) theirs += ev.body + QLatin1Char('\n');
        }
        QVERIFY2(theirs.contains(QStringLiteral("other.mm")), qPrintable(theirs));
        QVERIFY2(!theirs.contains(QStringLiteral("other.txt")) && !theirs.contains(QStringLiteral("tool.mm")), qPrintable(theirs));
        QVERIFY(go.open(QIODevice::WriteOnly));
        go.close();
        QTRY_VERIFY_WITH_TIMEOUT(!orch.isSessionRunning(third), 20000);
        QVERIFY2(changes(third).contains(QStringLiteral("tool.mm")), qPrintable(changes(third)));
        QVERIFY2(!changes(third).contains(QStringLiteral("other.")), qPrintable(changes(third)));

        // Alone again, what the shell wrote is listed.
        QVERIFY(QFile::remove(QDir(proj.path()).filePath(QStringLiteral("shell.txt"))));
        start(writer, QStringLiteral("Once more. WRITER"));
        QTRY_VERIFY_WITH_TIMEOUT(!orch.isSessionRunning(writer), 20000);
        QVERIFY2(changes(writer).contains(QStringLiteral("shell.txt")), qPrintable(changes(writer)));
    }

    void testGreetingTitleRenamedOnMeaningfulPrompt() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        HarnessOrchestrator orch;
        orch.setProjectPath(tmp.path());

        const QString sid = orch.createSession();
        QCOMPARE(orch.session(sid)->title, QStringLiteral("New Session"));

        // First prompt is a greeting -> titled "Hi"
        orch.submitPrompt(sid, QStringLiteral("Hi"));
        QCOMPARE(orch.session(sid)->title, QStringLiteral("Hi"));

        // Another greeting keeps the greeting title
        orch.submitPrompt(sid, QStringLiteral("Hey, how are you?"));
        QCOMPARE(orch.session(sid)->title, QStringLiteral("Hi"));

        // A meaningful task replaces the greeting title
        QSignalSpy listSpy(&orch, &HarnessOrchestrator::sessionsListChanged);
        orch.submitPrompt(sid, QStringLiteral("Fix the login bug"));
        QCOMPARE(orch.session(sid)->title, QStringLiteral("Fix the login bug"));
        QVERIFY(listSpy.count() >= 1);

        // Subsequent prompts do not overwrite a non-greeting title
        orch.submitPrompt(sid, QStringLiteral("Add dark mode"));
        QCOMPARE(orch.session(sid)->title, QStringLiteral("Fix the login bug"));

        // A non-greeting starting with "hi" is not treated as a greeting
        const QString sid2 = orch.createSession();
        orch.submitPrompt(sid2, QStringLiteral("Highlight active tab"));
        QCOMPARE(orch.session(sid2)->title, QStringLiteral("Highlight active tab"));
        orch.submitPrompt(sid2, QStringLiteral("Refactor parser"));
        QCOMPARE(orch.session(sid2)->title, QStringLiteral("Highlight active tab"));

        // Punctuated, decorated and long greetings still make a replaceable title
        for (const QString &greeting : {QStringLiteral("Hi! How are you?"), QStringLiteral("Hi 👋"),
                                        QStringLiteral("Hi :)"), QStringLiteral("Hi, how are you doing?"),
                                        QStringLiteral("hello there how are you"),
                                        QStringLiteral("Hi claude how are you")}) {
            const QString id = orch.createSession();
            orch.submitPrompt(id, greeting);
            orch.submitPrompt(id, QStringLiteral("Fix the login bug"));
            QVERIFY2(orch.session(id)->title == QStringLiteral("Fix the login bug"), qPrintable(greeting));
            orch.deleteSession(id);
        }

        // A greeting in front of the request is left out of the title
        for (const QString &prompt : {QStringLiteral("Hi. Can you fix the login bug?"),
                                      QStringLiteral("Hi, can you fix the login bug?"),
                                      QStringLiteral("hey can you fix the login bug")}) {
            const QString id = orch.createSession();
            orch.submitPrompt(id, QStringLiteral("Hi"));
            orch.submitPrompt(id, prompt);
            QVERIFY2(orch.session(id)->title == QStringLiteral("Fix the login bug"), qPrintable(prompt));
            orch.deleteSession(id);
        }

        // A name the user chose, or the internal resume prompt, changes nothing
        const QString sid3 = orch.createSession();
        orch.submitPrompt(sid3, QStringLiteral("Hi"));
        orch.continueInterrupted(sid3);
        QCOMPARE(orch.session(sid3)->title, QStringLiteral("Hi"));
        orch.renameSession(sid3, QStringLiteral("Morning"));
        orch.submitPrompt(sid3, QStringLiteral("Fix the login bug"));
        QCOMPARE(orch.session(sid3)->title, QStringLiteral("Morning"));

        orch.deleteSession(sid);
        orch.deleteSession(sid2);
        orch.deleteSession(sid3);
    }

private:
    QTemporaryDir m_sessionDir;
    QTemporaryDir m_worktreesDir;
    QTemporaryDir m_homeDir;
};

QTEST_MAIN(HarnessTest)
#include "harness_test.moc"
