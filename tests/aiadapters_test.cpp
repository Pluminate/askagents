#include <QTest>
#include "../AiAdapters.h"

using namespace AiAgent;

class AiAdaptersTest : public QObject {
    Q_OBJECT

private slots:
    void testCliIdsAndLabels() {
        QCOMPARE(cliId(CliAgent::Claude), QString("claude"));
        QCOMPARE(cliId(CliAgent::Codex), QString("codex"));
        QCOMPARE(cliId(CliAgent::Agy), QString("agy"));
        QCOMPARE(cliId(CliAgent::OpenCode), QString("opencode"));

        QCOMPARE(cliFromId("claude"), CliAgent::Claude);
        QCOMPARE(cliFromId("codex"), CliAgent::Codex);
        QCOMPARE(cliFromId("agy"), CliAgent::Agy);
        QCOMPARE(cliFromId("opencode"), CliAgent::OpenCode);
        QCOMPARE(cliFromId("unknown"), CliAgent::Agy);
    }

    void testBuildCommandClaude() {
        AiRunOptions opts;
        opts.prompt = "Fix bug in auth";
        opts.cliSessionId = "sess-123";
        opts.model = "claude-3-7-sonnet";
        opts.reasoningEffort = ReasoningEffort::High;

        const QStringList args = buildCommandArgs(CliAgent::Claude, opts);
        QVERIFY(args.contains("claude"));
        QVERIFY(args.contains("-p"));
        QVERIFY(args.contains("Fix bug in auth"));
        QVERIFY(args.contains("--resume"));
        QVERIFY(args.contains("sess-123"));
        QVERIFY(args.contains("--model"));
        QVERIFY(args.contains("claude-3-7-sonnet"));
        QVERIFY(args.contains("--effort"));
        QVERIFY(args.contains("high"));
        QVERIFY(!args.contains("--dangerously-skip-permissions"));
    }

    void testBuildCommandCodex() {
        AiRunOptions opts;
        opts.prompt = "Run tests";
        opts.reasoningEffort = ReasoningEffort::Low;

        const QStringList args = buildCommandArgs(CliAgent::Codex, opts);
        QVERIFY(args.contains("codex"));
        QVERIFY(args.contains("exec"));
        QVERIFY(args.contains("--json"));
        QVERIFY(!args.contains("--dangerously-bypass-approvals-and-sandbox"));
        QVERIFY(args.contains("Run tests"));
        QVERIFY(args.contains("model_reasoning_effort=\"low\""));
    }

    void testBuildCommandAgy() {
        AiRunOptions opts;
        opts.prompt = "Analyze architecture";
        opts.cliSessionId = "conv-abc";
        opts.model = "gemini-2.5-pro";

        const QStringList args = buildCommandArgs(CliAgent::Agy, opts);
        QVERIFY(args.contains("agy"));
        QVERIFY(args.contains("-p"));
        QVERIFY(args.contains("--conversation"));
        QVERIFY(args.contains("conv-abc"));
        QVERIFY(args.contains("--model"));
        QVERIFY(args.contains("gemini-2.5-pro"));
        QVERIFY(!args.contains("--dangerously-skip-permissions"));
    }

    void testAgyThinkingLevelModels() {
        QCOMPARE(reasoningEffortString(ReasoningEffort::XHigh), QString("xhigh"));
        QCOMPARE(reasoningEffortFromString("xhigh"), ReasoningEffort::XHigh);

        QCOMPARE(agyThinkingLevelForModel("gemini-4-neon-xhigh"), QString("xhigh"));
        QCOMPARE(agyThinkingLevelForModel("gemini-4-neon-low"), QString("low"));
        QCOMPARE(agyThinkingLevelForModel("gemini-4-neon"), QString());
        QCOMPARE(agyThinkingLevelForModel("gemini-pro-orchestrator-neon"), QString());
        QCOMPARE(stripAgyThinkingSuffix("gemini-4-neon-high"), QString("gemini-4-neon"));
        QCOMPARE(stripAgyThinkingSuffix("claude-opus-5-5-medium"), QString("claude-opus-5-5"));
        QCOMPARE(stripAgyThinkingSuffix("gemini-4-neon"), QString("gemini-4-neon"));

        const QString listing = QStringLiteral(
            "gemini-4-neon-high\tGemini 4 Neon (High)\n"
            "gemini-4-neon-xhigh\tGemini 4 Neon (XHigh)\n"
            "gemini-4-neon-medium\tGemini 4 Neon (Medium)\n"
            "gemini-4-neon-low\tGemini 4 Neon (Low)\n"
            "gemini-4-carbon-medium\tGemini 4 Carbon (Medium)\n"
            "gemini-4-carbon-high\tGemini 4 Carbon (High)\n"
            "gemini-pro-orchestrator-neon\tOrchestrator (Neon)\n"
            "gemini-pro-orchestrator\tOrchestrator (Carbon)\n"
            "vendor-model-max\tVendor Model\n"
            "claude-opus-5-5-low\tClaude Opus 5.5 (Low)\n"
            "claude-opus-5-5-high\tClaude Opus 5.5 (High)\n");
        QCOMPARE(parseAgyModelListing(listing), QStringList({
            QStringLiteral("gemini-4-neon"),
            QStringLiteral("gemini-4-carbon"),
            QStringLiteral("gemini-pro-orchestrator-neon"),
            QStringLiteral("gemini-pro-orchestrator"),
            QStringLiteral("vendor-model-max"),
            QStringLiteral("claude-opus-5-5"),
        }));

        AiRunOptions opts;
        opts.prompt = "Analyze architecture";
        opts.model = stripAgyThinkingSuffix(QStringLiteral("gemini-4-neon-high"));
        opts.reasoningEffort = ReasoningEffort::XHigh;
        const QStringList args = buildCommandArgs(CliAgent::Agy, opts);
        QVERIFY(args.contains("--model"));
        QVERIFY(args.contains("gemini-4-neon"));
        QVERIFY(args.contains("--effort"));
        QVERIFY(args.contains("xhigh"));
    }

    void testBuildCommandOpenCode() {
        AiRunOptions opts;
        opts.prompt = "List files";
        opts.cliSessionId = "oc-999";
        opts.model = "provider/model";
        opts.reasoningEffort = ReasoningEffort::Medium;

        const QStringList args = buildCommandArgs(CliAgent::OpenCode, opts);
        QVERIFY(args.contains("opencode"));
        QVERIFY(args.contains("run"));
        QVERIFY(args.contains("--session"));
        QVERIFY(args.contains("oc-999"));
        QVERIFY(args.contains("--model"));
        QVERIFY(args.contains("provider/model#medium"));
        QVERIFY(!args.contains("--variant"));
        QVERIFY(args.contains("--thinking"));
        QVERIFY(!args.contains("--auto"));

        // Without a model there is nothing to carry the variant; never pass --variant.
        AiRunOptions noModel;
        noModel.prompt = "List files";
        noModel.reasoningEffort = ReasoningEffort::Medium;
        const QStringList noModelArgs = buildCommandArgs(CliAgent::OpenCode, noModel);
        QVERIFY(!noModelArgs.contains("--variant"));
        QVERIFY(noModelArgs.contains("--thinking"));
    }

    void testPermissionModes() {
        const QStringList bypass = {"--dangerously-skip-permissions",
                                    "--dangerously-bypass-approvals-and-sandbox", "--auto"};
        for (const CliAgent cli : allClis()) {
            for (const PermissionMode mode : {PermissionMode::Ask, PermissionMode::ReadOnly,
                                              PermissionMode::AutoEdit, PermissionMode::FullAuto}) {
                for (const QString &session : {QString(), QString("s-1")}) {
                    AiRunOptions opts;
                    opts.prompt = "p";
                    opts.permissionMode = mode;
                    opts.cliSessionId = session;
                    const QStringList args = buildCommandArgs(cli, opts);
                    bool bypasses = false;
                    for (const QString &flag : bypass) bypasses |= args.contains(flag);
                    QCOMPARE(bypasses, mode == PermissionMode::FullAuto);
                }
            }
        }

        AiRunOptions ro;
        ro.prompt = "p";
        ro.permissionMode = PermissionMode::ReadOnly;
        QVERIFY(buildCommandArgs(CliAgent::Claude, ro).contains("Read,Grep,Glob"));
        QVERIFY(buildCommandArgs(CliAgent::Codex, ro).contains("read-only"));
        QVERIFY(buildCommandArgs(CliAgent::Agy, ro).contains("plan"));
        QVERIFY(buildCommandArgs(CliAgent::OpenCode, ro).contains("plan"));
        ro.cliSessionId = "s-1";
        QVERIFY(buildCommandArgs(CliAgent::Codex, ro).contains("sandbox_mode=\"read-only\""));
    }

    void testProviderUnavailableError() {
        for (const char *error : {"rate_limit_error", "Rate limit reached", "You've hit your limit",
                                  "HTTP 429", "quota exceeded", "Please run /login", "authentication_error: authentication failed"}) {
            QVERIFY2(isProviderUnavailableError(error), error);
        }
        for (const char *error : {"failed to generate", "cannot iterate", "migrate step failed",
                                  "line limit", "login.cpp: compile error", "exit code 1"}) {
            QVERIFY2(!isProviderUnavailableError(error), error);
        }
    }

    void testClaudeDenialKeepsResult() {
        const auto ev = parseLine(CliAgent::Claude,
            R"({"type":"result","result":"Done","permission_denials":[{"tool_name":"Bash"}]})");
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::Result);
        QCOMPARE(ev->text, QString("Done"));
        QCOMPARE(ev->tool, QString("Bash"));
    }

    void testParseLineClaude() {
        // Stream thinking
        const QString thinkLine = R"({"type":"stream_event","event":{"type":"content_block_delta","delta":{"type":"thinking_delta","thinking":"Looking at file..."}}})";
        auto ev = parseLine(CliAgent::Claude, thinkLine);
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::Reasoning);
        QCOMPARE(ev->text, QString("Looking at file..."));

        // Assistant text
        const QString textLine = R"({"type":"assistant","message":{"content":[{"type":"text","text":"Here is the fix."}]}})";
        ev = parseLine(CliAgent::Claude, textLine);
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::Text);
        QCOMPARE(ev->text, QString("Here is the fix."));

        // Tool use
        const QString toolLine = R"({"type":"assistant","message":{"content":[{"type":"tool_use","name":"read_file","input":{"path":"main.rs"}}]}})";
        ev = parseLine(CliAgent::Claude, toolLine);
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::ToolUse);
        QCOMPARE(ev->tool, QString("read_file"));

        // Session init
        const QString sessLine = R"({"type":"system","subtype":"init","session_id":"claude-sess-42","model":"claude-sonnet-5-6"})";
        ev = parseLine(CliAgent::Claude, sessLine);
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::Session);
        QCOMPARE(ev->cliSessionId, QString("claude-sess-42"));
        QCOMPARE(ev->model, QString("claude-sonnet-5-6"));

        // Result with tokens and cost
        const QString resLine = R"({"type":"result","result":"Done","is_error":false,"usage":{"input_tokens":100,"cache_creation_input_tokens":50,"cache_read_input_tokens":25,"output_tokens":40},"total_cost_usd":0.0052})";
        ev = parseLine(CliAgent::Claude, resLine);
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::Result);
        QCOMPARE(ev->text, QString("Done"));
        QVERIFY(!ev->isError);
        QCOMPARE(ev->usage.inputTokens, 175);
        QCOMPARE(ev->usage.outputTokens, 40);
        QCOMPARE(ev->usage.costUsd, 0.0052);
        QCOMPARE(ev->usage.cacheReadTokens, 25);
        QCOMPARE(ev->usage.contextTokens, 175);
    }

    void testParseLineCodex() {
        // Plain text permission denial
        const QString rawDenial = "2026-11-18T08:00:00Z ERROR rejected by user approval settings";
        auto ev = parseLine(CliAgent::Codex, rawDenial);
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::PermissionDenied);

        // Thread started
        const QString threadLine = R"({"type":"thread.started","thread_id":"th_12345"})";
        ev = parseLine(CliAgent::Codex, threadLine);
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::Session);
        QCOMPARE(ev->cliSessionId, QString("th_12345"));

        // Item completed: agent_message
        const QString msgLine = R"({"type":"item.completed","item":{"type":"agent_message","text":"Refactoring complete."}})";
        ev = parseLine(CliAgent::Codex, msgLine);
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::Text);
        QCOMPARE(ev->text, QString("Refactoring complete."));

        // Turn completed with usage
        const QString turnLine = R"({"type":"turn.completed","usage":{"input_tokens":500,"output_tokens":120,"cached_input_tokens":300}})";
        ev = parseLine(CliAgent::Codex, turnLine);
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::Result);
        QCOMPARE(ev->usage.inputTokens, 500);
        QCOMPARE(ev->usage.outputTokens, 120);
        QCOMPARE(ev->usage.cacheReadTokens, 300);
        QCOMPARE(ev->usage.contextTokens, 500);
    }

    void testParseLineAgy() {
        {
            const QString resLine = R"({"event":"result","result":{"status":"SUCCESS","usage":{"input_tokens":14799,"output_tokens":615,"cache_read_tokens":16893,"total_tokens":15414}}})";
            auto r = parseLine(CliAgent::Agy, resLine);
            QVERIFY(r.has_value());
            QCOMPARE(r->usage.inputTokens, 14799);
            QCOMPARE(r->usage.cacheReadTokens, 16893);
            QCOMPARE(r->usage.contextTokens, 14799 + 16893);
        }
        // Init event
        const QString initLine = R"({"event":"init","conversation_id":"agy-conv-77"})";
        auto ev = parseLine(CliAgent::Agy, initLine);
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::Session);
        QCOMPARE(ev->cliSessionId, QString("agy-conv-77"));

        // Step update: agent text delta
        const QString deltaLine = R"({"event":"step_update","step_update":{"step_type":"agent_response","text_delta":"I will inspect "}})";
        ev = parseLine(CliAgent::Agy, deltaLine);
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::Text);
        QCOMPARE(ev->text, QString("I will inspect "));

        // Step update: tool call
        const QString toolLine = R"({"event":"step_update","step_update":{"step_type":"tool","state":"DONE","tool_name":"run_command","tool_info":{"parameters":{"command":"git status"}} }})";
        ev = parseLine(CliAgent::Agy, toolLine);
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::ToolUse);
        QCOMPARE(ev->tool, QString("run_command"));
        QVERIFY(ev->display.contains("run_command: git status"));

        // Result success
        const QString resLine = R"({"event":"result","result":{"status":"SUCCESS"}})";
        ev = parseLine(CliAgent::Agy, resLine);
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::Result);
        QVERIFY(!ev->isError);
    }

    void testParseLineOpenCode() {
        // Step start with session ID
        const QString startLine = R"({"type":"step_start","sessionID":"oc-sess-88"})";
        auto ev = parseLine(CliAgent::OpenCode, startLine);
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::Session);
        QCOMPARE(ev->cliSessionId, QString("oc-sess-88"));

        // Text part
        const QString textLine = R"({"type":"text","part":{"text":"Completed build successfully."}})";
        ev = parseLine(CliAgent::OpenCode, textLine);
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::Text);
        QCOMPARE(ev->text, QString("Completed build successfully."));

        // Reasoning part
        const QString reasonLine = R"({"type":"reasoning","part":{"text":"Considering alternate approach"}})";
        ev = parseLine(CliAgent::OpenCode, reasonLine);
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::Reasoning);
        QCOMPARE(ev->text, QString("Considering alternate approach"));

        // Tool use
        const QString toolLine = R"({"type":"tool_use","part":{"tool":"bash","state":{"status":"completed","input":{"cmd":"cargo test"}}}})";
        ev = parseLine(CliAgent::OpenCode, toolLine);
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::ToolUse);
        QCOMPARE(ev->tool, QString("bash"));
        QVERIFY(ev->display.contains("bash: cargo test"));

        // Intermediate step_finish carries usage that must be accumulated.
        const QString stepUsage = R"({"type":"step_finish","part":{"reason":"tool-calls","cost":0.01,"tokens":{"input":100,"output":20,"reasoning":5,"cache":{"read":10,"write":2}}}})";
        ev = parseLine(CliAgent::OpenCode, stepUsage);
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::Usage);
        QCOMPARE(ev->usage.inputTokens, 112);
        QCOMPARE(ev->usage.outputTokens, 25);
        QCOMPARE(ev->usage.contextTokens, 112);
        QCOMPARE(ev->usage.cacheReadTokens, 10);
        QVERIFY(qAbs(ev->usage.costUsd - 0.01) < 1e-9);

        // Final step_finish is the Result and carries that step's usage too.
        const QString stopUsage = R"({"type":"step_finish","part":{"reason":"stop","cost":0.02,"tokens":{"input":200,"output":30,"reasoning":0,"cache":{"read":0,"write":0}}}})";
        ev = parseLine(CliAgent::OpenCode, stopUsage);
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::Result);
        QCOMPARE(ev->usage.inputTokens, 200);
        QCOMPARE(ev->usage.outputTokens, 30);
        QCOMPARE(ev->usage.contextTokens, 200);
        QVERIFY(qAbs(ev->usage.costUsd - 0.02) < 1e-9);
    }

    void testDetectRateLimitFromExit() {
        auto ev = detectRateLimitFromExit(CliAgent::Claude, 1, "Error: 429 Too Many Requests");
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::RateLimited);

        ev = detectRateLimitFromExit(CliAgent::Codex, 1, "Monthly quota exceeded");
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::RateLimited);

        ev = detectRateLimitFromExit(CliAgent::Agy, 1, "Please authenticate to continue");
        QVERIFY(ev.has_value());
        QCOMPARE(ev->type, AiEventType::RateLimited);

        ev = detectRateLimitFromExit(CliAgent::OpenCode, 0, "Normal output");
        QVERIFY(!ev.has_value());
    }
};

QTEST_MAIN(AiAdaptersTest)
#include "aiadapters_test.moc"
