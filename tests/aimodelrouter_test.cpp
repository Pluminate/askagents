#include "AiModelRouter.h"
#include "FastHttpClient.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtTest/QtTest>

using namespace AiAgent;

class AiModelRouterTest : public QObject {
    Q_OBJECT

private slots:
    void testTierModelStaysWithItsAgent() {
        RouterConfig cfg = AiModelRouter::defaultConfig();
        cfg.tiers[ModelTier::Fast] = {CliAgent::Agy, QStringLiteral("gemini"), ReasoningEffort::Default};
        RouteRequest req;
        req.requestedTier = ModelTier::Fast;
        const QList<CliAgent> all = {CliAgent::Agy, CliAgent::OpenCode};
        QCOMPARE(AiModelRouter::resolve(req, cfg, all, 1).model, QStringLiteral("gemini"));
        req.manualCli = CliAgent::OpenCode;
        QCOMPARE(AiModelRouter::resolve(req, cfg, all, 1).cli, CliAgent::OpenCode);
        QCOMPARE(AiModelRouter::resolve(req, cfg, all, 1).model, QString());
        req.manualModel = QStringLiteral("opencode/mine");
        QCOMPARE(AiModelRouter::resolve(req, cfg, all, 1).model, QStringLiteral("opencode/mine"));
    }

    void init() {
        AiModelRouter::clearRateLimits();
    }

    void classifyTasks() {
        QCOMPARE(AiModelRouter::classifyTask(AiTaskKind::InlineEdit, "add null check", 1200), ModelTier::Fast);
        QCOMPARE(AiModelRouter::classifyTask(AiTaskKind::InlineEdit, "rewrite entire file", 20000), ModelTier::Balanced);
        QCOMPARE(AiModelRouter::classifyTask(AiTaskKind::QuickAssist, "explain this function", 800), ModelTier::Fast);
        QCOMPARE(AiModelRouter::classifyTask(AiTaskKind::GoalExecute, "implement feature"), ModelTier::Balanced);
        QCOMPARE(AiModelRouter::classifyTask(AiTaskKind::GoalReview, "review changes"), ModelTier::Reasoning);
        QCOMPARE(AiModelRouter::classifyTask(AiTaskKind::GoalVerify, "verify requirements"), ModelTier::Reasoning);
        QCOMPARE(AiModelRouter::classifyTask(AiTaskKind::PlanDraft, "add auth"), ModelTier::Reasoning);
        QCOMPARE(AiModelRouter::classifyTask(AiTaskKind::PlanExecute, "execute plan"), ModelTier::Balanced);

        QCOMPARE(AiModelRouter::classifyTask(AiTaskKind::DirectChat, "rename foo to bar"), ModelTier::Fast);
        QCOMPARE(AiModelRouter::classifyTask(AiTaskKind::DirectChat, "debug this race condition and deadlock in worker"), ModelTier::Reasoning);
        QCOMPARE(AiModelRouter::classifyTask(AiTaskKind::DirectChat,
            "Please add a new endpoint for user profiles, wire up the controller and service layer, and include validation."),
            ModelTier::Balanced);
    }

    void hybridFastHttpRouting() {
        RouterConfig cfg = AiModelRouter::defaultConfig();
        cfg.fastHttp.enabled = true;
        cfg.fastHttp.endpoint = QStringLiteral("https://openrouter.ai/api/v1/chat/completions");
        cfg.fastHttp.model = QStringLiteral("anthropic/claude-haiku-4.5");
        cfg.fastHttp.apiKey = QStringLiteral("sk-or-test");

        const QList<CliAgent> installed{CliAgent::Claude, CliAgent::Codex};

        // InlineEdit should use Fast HTTP when enabled & key present.
        RouteRequest inlineReq;
        inlineReq.task = AiTaskKind::InlineEdit;
        inlineReq.requestedTier = ModelTier::Auto;
        inlineReq.prompt = "add docstring";
        inlineReq.contextChars = 500;
        const RouteDecision d1 = AiModelRouter::resolve(inlineReq, cfg, installed, 1000);
        QCOMPARE(d1.backend, ExecutionBackend::Http);
        QCOMPARE(d1.resolvedTier, ModelTier::Fast);
        QCOMPARE(d1.model, QStringLiteral("anthropic/claude-haiku-4.5"));

        // Local Ollama endpoint does not require an API key.
        cfg.fastHttp.endpoint = QStringLiteral("http://localhost:11434/v1/chat/completions");
        cfg.fastHttp.apiKey.clear();
        const RouteDecision dLocal = AiModelRouter::resolve(inlineReq, cfg, installed, 1000);
        QCOMPARE(dLocal.backend, ExecutionBackend::Http);

        // DirectChat stays on CLI so it has workspace/tool access.
        RouteRequest chatReq;
        chatReq.task = AiTaskKind::DirectChat;
        chatReq.requestedTier = ModelTier::Auto;
        chatReq.prompt = "rename foo to bar";
        const RouteDecision dChat = AiModelRouter::resolve(chatReq, cfg, installed, 1000);
        QCOMPARE(dChat.backend, ExecutionBackend::Cli);
    }

    void rateLimitCooldownAndFallback() {
        RouterConfig cfg = AiModelRouter::defaultConfig();
        cfg.tiers[ModelTier::Reasoning] = TierProfile{CliAgent::Claude, QStringLiteral("claude-opus-4"), ReasoningEffort::High};

        const QList<CliAgent> installed{CliAgent::Claude, CliAgent::Codex};
        const qint64 now = 100000;

        AiModelRouter::recordRateLimit(CliAgent::Claude, now + 60000, now);
        QVERIFY(AiModelRouter::isRateLimited(CliAgent::Claude, now + 1000));
        QVERIFY(!AiModelRouter::isRateLimited(CliAgent::Claude, now + 65000));

        RouteRequest req;
        req.task = AiTaskKind::GoalReview;
        req.requestedTier = ModelTier::Auto;
        req.prompt = "review this PR";

        const RouteDecision d = AiModelRouter::resolve(req, cfg, installed, now + 1000);
        QCOMPARE(d.backend, ExecutionBackend::Cli);
        QCOMPARE(d.cli, CliAgent::Codex);
        QVERIFY(d.fellBack);
        // Cross-provider fallback clears Claude-specific model ID.
        QVERIFY(d.model.isEmpty());
    }

    void promptCacheStickiness() {
        RouterConfig cfg = AiModelRouter::defaultConfig();
        cfg.tiers[ModelTier::Balanced] = TierProfile{CliAgent::Claude, QString(), ReasoningEffort::Medium};

        const QList<CliAgent> installed{CliAgent::Claude, CliAgent::Codex};
        RouteRequest req;
        req.task = AiTaskKind::DirectChat;
        req.requestedTier = ModelTier::Auto;
        req.prompt = "continue implementing the parser and add error handling for malformed tokens";
        req.lockedCli = CliAgent::Codex;

        const RouteDecision d = AiModelRouter::resolve(req, cfg, installed, 5000);
        QCOMPARE(d.cli, CliAgent::Codex);
        QVERIFY(d.cacheSticky);
        QVERIFY(!d.fellBack);
    }

    void fastHttpPayloadAndResponseParsing() {
        FastHttpRequest req;
        req.endpoint = QStringLiteral("https://openrouter.ai/api/v1/chat/completions");
        req.model = QStringLiteral("anthropic/claude-haiku-4.5");
        req.systemPrompt = QStringLiteral("Be concise.");
        req.userPrompt = QStringLiteral("Say hi");
        req.maxTokens = 256;

        const QJsonObject payload = FastHttpClient::buildChatPayload(req);
        QCOMPARE(payload.value("model").toString(), QStringLiteral("anthropic/claude-haiku-4.5"));
        QCOMPARE(payload.value("messages").toArray().size(), 2);

        const QByteArray openaiBody = R"({
            "choices": [{"message": {"role": "assistant", "content": "Hello!"}}],
            "usage": {"prompt_tokens": 12, "completion_tokens": 3, "cost": 0.0001}
        })";
        const FastHttpResult r1 = FastHttpClient::parseChatResponse(openaiBody, 200);
        QVERIFY(r1.ok());
        QCOMPARE(r1.text, QStringLiteral("Hello!"));
        QCOMPARE(r1.usage.inputTokens, 12);
        QCOMPARE(r1.usage.outputTokens, 3);
        QVERIFY(r1.usage.costUsd > 0.0);

        const QByteArray ollamaBody = R"({
            "message": {"role": "assistant", "content": "Local hi"},
            "prompt_eval_count": 20,
            "eval_count": 5
        })";
        const FastHttpResult r2 = FastHttpClient::parseChatResponse(ollamaBody, 200);
        QVERIFY(r2.ok());
        QCOMPARE(r2.text, QStringLiteral("Local hi"));
        QCOMPARE(r2.usage.inputTokens, 20);
        QCOMPARE(r2.usage.outputTokens, 5);

        const QByteArray errBody = R"({"error": {"message": "Invalid API key"}})";
        const FastHttpResult r3 = FastHttpClient::parseChatResponse(errBody, 401);
        QVERIFY(!r3.ok());
        QCOMPARE(r3.error, QStringLiteral("Invalid API key"));
    }

    void actionOverridesRoutePerIdeAction() {
        AiModelRouter::clearRateLimits();
        QCOMPARE(AiModelRouter::actionIdForTask(AiTaskKind::InlineEdit), QStringLiteral("codeGeneration"));
        QCOMPARE(AiModelRouter::actionIdForTask(AiTaskKind::QuickAssist), QStringLiteral("quickAssist"));
        QCOMPARE(AiModelRouter::actionIdForTask(AiTaskKind::DirectChat), QStringLiteral("chat"));
        QCOMPARE(AiModelRouter::actionIdForTask(AiTaskKind::GoalExecute), QStringLiteral("agent"));
        QCOMPARE(AiModelRouter::actionIdForTask(AiTaskKind::PlanDraft), QStringLiteral("agent"));

        RouterConfig cfg = AiModelRouter::defaultConfig();
        cfg.fastHttp.enabled = true;
        cfg.fastHttp.endpoint = QStringLiteral("http://localhost:11434/v1/chat/completions");
        cfg.fastHttp.model = QStringLiteral("qwen2.5-coder:7b");
        cfg.actionOverrides[QStringLiteral("codeGeneration")] = ActionOverride{QStringLiteral("claude"), QStringLiteral("claude-sonnet-4")};
        cfg.actionOverrides[QStringLiteral("quickAssist")] = ActionOverride{QStringLiteral("fastHttp"), QStringLiteral("custom-fast")};

        const QList<CliAgent> installed = {CliAgent::Agy, CliAgent::Claude, CliAgent::OpenCode};

        // Code Generation (InlineEdit) uses claude override even though Fast HTTP is enabled globally.
        RouteRequest codeGenReq;
        codeGenReq.task = AiTaskKind::InlineEdit;
        codeGenReq.prompt = QStringLiteral("add null check");
        const RouteDecision dCode = AiModelRouter::resolve(codeGenReq, cfg, installed, 1000);
        QCOMPARE(dCode.backend, ExecutionBackend::Cli);
        QCOMPARE(dCode.cli, CliAgent::Claude);
        QCOMPARE(dCode.model, QStringLiteral("claude-sonnet-4"));

        // Quick Assist uses fastHttp override with custom model.
        RouteRequest quickReq;
        quickReq.task = AiTaskKind::QuickAssist;
        quickReq.prompt = QStringLiteral("explain this");
        const RouteDecision dQuick = AiModelRouter::resolve(quickReq, cfg, installed, 1000);
        QCOMPARE(dQuick.backend, ExecutionBackend::Http);
        QCOMPARE(dQuick.model, QStringLiteral("custom-fast"));

        // DirectChat has no override, so it uses default Agy.
        RouteRequest chatReq;
        chatReq.task = AiTaskKind::DirectChat;
        chatReq.prompt = QStringLiteral("hello");
        const RouteDecision dChat = AiModelRouter::resolve(chatReq, cfg, installed, 1000);
        QCOMPARE(dChat.backend, ExecutionBackend::Cli);
        QCOMPARE(dChat.cli, CliAgent::Agy);

        // Explicit manual override in the panel still wins over action override.
        codeGenReq.manualCli = CliAgent::OpenCode;
        const RouteDecision dManual = AiModelRouter::resolve(codeGenReq, cfg, installed, 1000);
        QCOMPARE(dManual.cli, CliAgent::OpenCode);
    }

    void agyModelVariantsUseBaseModelAndEffort() {
        RouterConfig cfg = AiModelRouter::defaultConfig();
        cfg.tiers[ModelTier::Balanced] = TierProfile{
            CliAgent::Agy, QStringLiteral("gemini-4-neon-medium"), ReasoningEffort::Default};
        cfg.actionOverrides.clear();
        const QList<CliAgent> installed{CliAgent::Agy};

        RouteRequest req;
        req.task = AiTaskKind::DirectChat;
        req.requestedTier = ModelTier::Balanced;
        req.prompt = QStringLiteral("rename foo to bar");

        // A legacy variant id becomes the base model; its suffix supplies the
        // effort when the profile has no explicit effort.
        RouteDecision d = AiModelRouter::resolve(req, cfg, installed, 1000);
        QCOMPARE(d.cli, CliAgent::Agy);
        QCOMPARE(d.model, QStringLiteral("gemini-4-neon"));
        QCOMPARE(d.effort, ReasoningEffort::Medium);

        // An explicit effort wins over the suffix.
        cfg.tiers[ModelTier::Balanced] = TierProfile{
            CliAgent::Agy, QStringLiteral("gemini-4-neon-medium"), ReasoningEffort::XHigh};
        d = AiModelRouter::resolve(req, cfg, installed, 1000);
        QCOMPARE(d.model, QStringLiteral("gemini-4-neon"));
        QCOMPARE(d.effort, ReasoningEffort::XHigh);

        // The normal picker path already passes the base model + effort.
        cfg.tiers[ModelTier::Balanced] = TierProfile{
            CliAgent::Agy, QStringLiteral("gemini-4-neon"), ReasoningEffort::High};
        d = AiModelRouter::resolve(req, cfg, installed, 1000);
        QCOMPARE(d.model, QStringLiteral("gemini-4-neon"));
        QCOMPARE(d.effort, ReasoningEffort::High);
    }
};

QTEST_MAIN(AiModelRouterTest)
#include "aimodelrouter_test.moc"
