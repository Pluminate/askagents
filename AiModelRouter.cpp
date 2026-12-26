#include "AiModelRouter.h"
#include "AiMockBackend.h"
#include "AiRunner.h"

#include <QDateTime>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSettings>

namespace AiAgent {

namespace {

constexpr qint64 kDefaultRateLimitCooldownMs = 5 * 60 * 1000;

QMutex &rateLimitMutex() {
    static QMutex m;
    return m;
}

QHash<int, qint64> &rateLimitUntilMs() {
    static QHash<int, qint64> map;
    return map;
}

qint64 effectiveNowMs(qint64 nowMs) {
    return nowMs > 0 ? nowMs : QDateTime::currentMSecsSinceEpoch();
}

bool taskAllowsHttp(AiTaskKind task) {
    return task == AiTaskKind::InlineEdit || task == AiTaskKind::QuickAssist;
}

bool isLocalEndpoint(const QString &endpoint) {
    const QString lower = endpoint.trimmed().toLower();
    return lower.startsWith("http://localhost")
           || lower.startsWith("http://127.0.0.1")
           || lower.startsWith("http://[::1]");
}

bool httpConfigReady(const FastHttpConfig &http) {
    if (!http.enabled || http.endpoint.trimmed().isEmpty() || http.model.trimmed().isEmpty()) {
        return false;
    }
    if (isLocalEndpoint(http.endpoint)) {
        return true;
    }
    return !http.apiKey.trimmed().isEmpty();
}

QList<CliAgent> fallbackOrder(CliAgent preferred) {
    QList<CliAgent> order;
    order.append(preferred);
    for (CliAgent c : allClis()) {
        if (c != preferred) order.append(c);
    }
    return order;
}

} // namespace

QString modelTierId(ModelTier tier) {
    switch (tier) {
    case ModelTier::Auto:      return QStringLiteral("auto");
    case ModelTier::Fast:      return QStringLiteral("fast");
    case ModelTier::Balanced:  return QStringLiteral("balanced");
    case ModelTier::Reasoning: return QStringLiteral("reasoning");
    }
    return QStringLiteral("auto");
}

QString modelTierLabel(ModelTier tier) {
    switch (tier) {
    case ModelTier::Auto:      return QStringLiteral("Auto");
    case ModelTier::Fast:      return QStringLiteral("Fast");
    case ModelTier::Balanced:  return QStringLiteral("Balanced");
    case ModelTier::Reasoning: return QStringLiteral("Reasoning");
    }
    return QStringLiteral("Auto");
}

ModelTier modelTierFromId(const QString &id) {
    const QString lower = id.trimmed().toLower();
    if (lower == "fast")      return ModelTier::Fast;
    if (lower == "balanced")  return ModelTier::Balanced;
    if (lower == "reasoning") return ModelTier::Reasoning;
    return ModelTier::Auto;
}

RouterConfig AiModelRouter::defaultConfig() {
    RouterConfig cfg;
    cfg.defaultTier = ModelTier::Auto;

    cfg.tiers[ModelTier::Fast] = TierProfile{CliAgent::Agy, QString(), ReasoningEffort::Low};
    cfg.tiers[ModelTier::Balanced] = TierProfile{CliAgent::Agy, QString(), ReasoningEffort::Medium};
    cfg.tiers[ModelTier::Reasoning] = TierProfile{CliAgent::Agy, QString(), ReasoningEffort::High};
    return cfg;
}

RouterConfig AiModelRouter::loadConfig() {
    QSettings s;
    RouterConfig cfg = defaultConfig();

    const CliAgent baseCli = cliFromId(s.value("ai/defaultProvider", "agy").toString());
    const QString baseModel = s.value("ai/defaultModel").toString().trimmed();
    const ReasoningEffort baseEffort = reasoningEffortFromString(s.value("ai/reasoningEffort", "default").toString());

    cfg.defaultTier = modelTierFromId(s.value("ai/routingTier", "auto").toString());

    cfg.fastHttp.enabled = s.value("ai/fastHttpEnabled", false).toBool();
    cfg.fastHttp.endpoint = s.value("ai/fastHttpEndpoint", cfg.fastHttp.endpoint).toString().trimmed();
    cfg.fastHttp.model = s.value("ai/fastHttpModel", cfg.fastHttp.model).toString().trimmed();
    const QString fastKey = s.value("ai/fastHttpApiKey").toString().trimmed();
    cfg.fastHttp.apiKey = !fastKey.isEmpty() ? fastKey : s.value("ai/openrouterApiKey").toString().trimmed();

    auto loadTier = [&](ModelTier tier, ReasoningEffort fallbackEffort) {
        const QString prefix = QStringLiteral("ai/tiers/%1/").arg(modelTierId(tier));
        TierProfile p;
        p.cli = cliFromId(s.value(prefix + "cli", cliId(baseCli)).toString());
        p.cliModel = s.value(prefix + "model", baseModel).toString().trimmed();
        const QString effortStr = s.value(prefix + "effort").toString().trimmed();
        if (!effortStr.isEmpty()) {
            p.effort = reasoningEffortFromString(effortStr);
        } else {
            p.effort = (baseEffort != ReasoningEffort::Default) ? baseEffort : fallbackEffort;
        }
        cfg.tiers[tier] = p;
    };

    loadTier(ModelTier::Fast, ReasoningEffort::Low);
    loadTier(ModelTier::Balanced, ReasoningEffort::Medium);
    loadTier(ModelTier::Reasoning, ReasoningEffort::High);

    for (const QString &actionId : {QStringLiteral("codeGeneration"),
                                    QStringLiteral("quickAssist"),
                                    QStringLiteral("chat"),
                                    QStringLiteral("agent")}) {
        const QString prefix = QStringLiteral("ai/actions/%1/").arg(actionId);
        const QString prov = s.value(prefix + "provider").toString().trimmed();
        const QString mod = s.value(prefix + "model").toString().trimmed();
        if (!prov.isEmpty() && prov.compare(QStringLiteral("default"), Qt::CaseInsensitive) != 0) {
            cfg.actionOverrides.insert(actionId, ActionOverride{prov, mod});
        }
    }
    return cfg;
}

void AiModelRouter::saveConfig(const RouterConfig &cfg) {
    QSettings s;
    s.setValue("ai/routingTier", modelTierId(cfg.defaultTier));

    s.setValue("ai/fastHttpEnabled", cfg.fastHttp.enabled);
    s.setValue("ai/fastHttpEndpoint", cfg.fastHttp.endpoint.trimmed());
    s.setValue("ai/fastHttpModel", cfg.fastHttp.model.trimmed());
    if (cfg.fastHttp.apiKey.trimmed().isEmpty()) {
        s.remove("ai/fastHttpApiKey");
    } else {
        s.setValue("ai/fastHttpApiKey", cfg.fastHttp.apiKey.trimmed());
    }

    for (ModelTier tier : {ModelTier::Fast, ModelTier::Balanced, ModelTier::Reasoning}) {
        if (!cfg.tiers.contains(tier)) continue;
        const TierProfile &p = cfg.tiers[tier];
        const QString prefix = QStringLiteral("ai/tiers/%1/").arg(modelTierId(tier));
        s.setValue(prefix + "cli", cliId(p.cli));
        if (p.cliModel.trimmed().isEmpty()) {
            s.remove(prefix + "model");
        } else {
            s.setValue(prefix + "model", p.cliModel.trimmed());
        }
        s.setValue(prefix + "effort", reasoningEffortString(p.effort));
    }
}

QString AiModelRouter::actionIdForTask(AiTaskKind task) {
    switch (task) {
    case AiTaskKind::InlineEdit:  return QStringLiteral("codeGeneration");
    case AiTaskKind::QuickAssist: return QStringLiteral("quickAssist");
    case AiTaskKind::DirectChat:  return QStringLiteral("chat");
    case AiTaskKind::PlanDraft:
    case AiTaskKind::PlanExecute:
    case AiTaskKind::GoalExecute:
    case AiTaskKind::GoalReview:
    case AiTaskKind::GoalFix:
    case AiTaskKind::GoalVerify:  return QStringLiteral("agent");
    }
    return QStringLiteral("chat");
}

ModelTier AiModelRouter::classifyTask(AiTaskKind task, const QString &prompt, int contextChars) {
    switch (task) {
    case AiTaskKind::InlineEdit:
        return (contextChars > 12000 || prompt.size() > 600) ? ModelTier::Balanced : ModelTier::Fast;
    case AiTaskKind::QuickAssist:
        return (contextChars > 16000) ? ModelTier::Balanced : ModelTier::Fast;
    case AiTaskKind::GoalExecute:
    case AiTaskKind::GoalFix:
    case AiTaskKind::PlanExecute:
        return ModelTier::Balanced;
    case AiTaskKind::GoalReview:
    case AiTaskKind::GoalVerify:
    case AiTaskKind::PlanDraft:
        return ModelTier::Reasoning;
    case AiTaskKind::DirectChat:
        break;
    }

    const QString lower = prompt.toLower();
    static const QRegularExpression reasoningRe(
        R"(\b(architect\w*|design|refactor|migrat\w*|security|vulnerab\w*|audit|deadlock|race condition|memory leak|concurren\w*|perf\w*|optimiz\w*|root cause|deep dive|trade-?off|compare|review|plan|debug\w*)\b)");
    if (reasoningRe.match(lower).hasMatch() || prompt.size() > 700 || contextChars > 24000) {
        return ModelTier::Reasoning;
    }

    static const QRegularExpression fastRe(
        R"(\b(rename|format|typo|comment|docstring|snippet|boilerplate|syntax|one-?liner|regex|convert|translate|what is|how do i)\b)");
    if ((fastRe.match(lower).hasMatch() && prompt.size() < 260) || (prompt.size() < 90 && contextChars < 4000)) {
        return ModelTier::Fast;
    }

    return ModelTier::Balanced;
}

void AiModelRouter::recordRateLimit(CliAgent cli, qint64 resetsAtEpochMs, qint64 nowMs) {
    const qint64 now = effectiveNowMs(nowMs);
    const qint64 until = (resetsAtEpochMs > now) ? resetsAtEpochMs : (now + kDefaultRateLimitCooldownMs);
    {
        QMutexLocker lock(&rateLimitMutex());
        rateLimitUntilMs().insert(static_cast<int>(cli), until);
    }
    // A scripted rate limit must not put the real agent on cooldown.
    if (nowMs == 0 && !AiMockBackend::enabled()) {
        QSettings s;
        s.setValue(QStringLiteral("ai/cooldown/%1").arg(cliId(cli)), until);
    }
}

qint64 AiModelRouter::rateLimitRemainingMs(CliAgent cli, qint64 nowMs) {
    const qint64 now = effectiveNowMs(nowMs);
    qint64 until = 0;
    {
        QMutexLocker lock(&rateLimitMutex());
        const auto it = rateLimitUntilMs().constFind(static_cast<int>(cli));
        if (it != rateLimitUntilMs().constEnd()) {
            until = it.value();
        } else if (nowMs == 0 && !AiMockBackend::enabled()) {
            QSettings s;
            until = s.value(QStringLiteral("ai/cooldown/%1").arg(cliId(cli)), 0).toLongLong();
            if (until > now) {
                rateLimitUntilMs().insert(static_cast<int>(cli), until);
            } else if (until > 0) {
                s.remove(QStringLiteral("ai/cooldown/%1").arg(cliId(cli)));
                until = 0;
            }
        }
    }
    if (until <= now) return 0;
    return until - now;
}

bool AiModelRouter::isRateLimited(CliAgent cli, qint64 nowMs) {
    return rateLimitRemainingMs(cli, nowMs) > 0;
}

void AiModelRouter::clearRateLimit(CliAgent cli) {
    {
        QMutexLocker lock(&rateLimitMutex());
        rateLimitUntilMs().remove(static_cast<int>(cli));
    }
    QSettings s;
    s.remove(QStringLiteral("ai/cooldown/%1").arg(cliId(cli)));
}

void AiModelRouter::clearRateLimits() {
    {
        QMutexLocker lock(&rateLimitMutex());
        rateLimitUntilMs().clear();
    }
    QSettings s;
    for (CliAgent c : allClis()) {
        s.remove(QStringLiteral("ai/cooldown/%1").arg(cliId(c)));
    }
}

RouteDecision AiModelRouter::resolve(const RouteRequest &req,
                                     const RouterConfig &cfg,
                                     const QList<CliAgent> &installedClis,
                                     qint64 nowMs) {
    const qint64 now = effectiveNowMs(nowMs);
    RouteDecision out;

    const bool wasAuto = (req.requestedTier == ModelTier::Auto);
    out.resolvedTier = wasAuto ? classifyTask(req.task, req.prompt, req.contextChars) : req.requestedTier;

    const TierProfile profile = cfg.tiers.value(out.resolvedTier,
                                                TierProfile{CliAgent::Agy, QString(), ReasoningEffort::Default});

    const ActionOverride actOverride = !req.manualCli.has_value()
                                           ? cfg.actionOverrides.value(actionIdForTask(req.task))
                                           : ActionOverride{};
    const QString overrideProv = actOverride.provider.trimmed().toLower();
    const bool hasCliOverride = (overrideProv == "agy" || overrideProv == "claude"
                                 || overrideProv == "codex" || overrideProv == "opencode");
    const bool hasHttpOverride = (overrideProv == "fasthttp");

    if (hasHttpOverride && !cfg.fastHttp.endpoint.trimmed().isEmpty()
        && (isLocalEndpoint(cfg.fastHttp.endpoint) || !cfg.fastHttp.apiKey.trimmed().isEmpty())) {
        out.backend = ExecutionBackend::Http;
        out.cli = profile.cli;
        out.model = !actOverride.model.trimmed().isEmpty() ? actOverride.model.trimmed() : cfg.fastHttp.model;
        out.effort = ReasoningEffort::Low;
        out.httpEndpoint = cfg.fastHttp.endpoint;
        out.httpApiKey = cfg.fastHttp.apiKey;
        out.reason = QStringLiteral("Action · HTTP (%1)").arg(out.model);
        return out;
    }

    // 1. Hybrid Fast HTTP path for non-agentic fast tasks (InlineEdit, QuickAssist) when configured and not manually forced to CLI.
    if (!req.manualCli.has_value()
        && !hasCliOverride
        && taskAllowsHttp(req.task)
        && out.resolvedTier == ModelTier::Fast
        && httpConfigReady(cfg.fastHttp)) {
        out.backend = ExecutionBackend::Http;
        out.cli = profile.cli;
        out.model = cfg.fastHttp.model;
        out.effort = ReasoningEffort::Low;
        out.httpEndpoint = cfg.fastHttp.endpoint;
        out.httpApiKey = cfg.fastHttp.apiKey;
        out.reason = QStringLiteral("%1Fast · HTTP (%2)")
                         .arg(wasAuto ? QStringLiteral("Auto → ") : QString(), out.model);
        return out;
    }

    // 2. Determine preferred CLI (manual > action override > prompt-cache sticky session > tier profile).
    CliAgent preferredCli = profile.cli;
    QString preferredModel = !req.manualModel.trimmed().isEmpty() ? req.manualModel.trimmed() : profile.cliModel;
    ReasoningEffort preferredEffort = req.manualEffort.value_or(profile.effort);

    if (req.manualCli.has_value()) {
        preferredCli = *req.manualCli;
    } else if (hasCliOverride) {
        preferredCli = cliFromId(overrideProv);
        if (req.manualModel.trimmed().isEmpty() && !actOverride.model.trimmed().isEmpty()) {
            preferredModel = actOverride.model.trimmed();
        }
    } else if (req.lockedCli.has_value() && !isRateLimited(*req.lockedCli, now)) {
        preferredCli = *req.lockedCli;
        out.cacheSticky = true;
    }

    // The tier's model belongs to the tier's agent; any other one would refuse it.
    const bool tierModel = req.manualModel.trimmed().isEmpty() && !(hasCliOverride && !req.manualCli && !actOverride.model.trimmed().isEmpty());
    if (tierModel && preferredCli != profile.cli) preferredModel.clear();

    // 3. Pick first installed, non-rate-limited CLI starting from preferredCli.
    auto isAvailable = [&](CliAgent c) {
        return installedClis.contains(c) && !isRateLimited(c, now);
    };

    CliAgent chosenCli = preferredCli;
    bool foundHealthy = false;
    if (isAvailable(preferredCli)) {
        chosenCli = preferredCli;
        foundHealthy = true;
    } else {
        for (CliAgent candidate : fallbackOrder(preferredCli)) {
            if (isAvailable(candidate)) {
                chosenCli = candidate;
                out.fellBack = true;
                foundHealthy = true;
                // Clear model override on cross-provider fallback so we don't pass e.g. a Claude model ID to Codex.
                if (candidate != preferredCli) {
                    preferredModel.clear();
                }
                break;
            }
        }
    }

    // 4. If no healthy CLI is installed/available, fall back to Fast HTTP if configured.
    if (!foundHealthy && httpConfigReady(cfg.fastHttp)) {
        out.backend = ExecutionBackend::Http;
        out.cli = chosenCli;
        out.model = cfg.fastHttp.model;
        out.effort = preferredEffort;
        out.httpEndpoint = cfg.fastHttp.endpoint;
        out.httpApiKey = cfg.fastHttp.apiKey;
        out.fellBack = true;
        out.reason = QStringLiteral("HTTP fallback (%1)").arg(out.model);
        return out;
    }

    // If all installed CLIs are rate-limited, still prefer an installed one over a missing one.
    if (!foundHealthy && !installedClis.isEmpty() && !installedClis.contains(chosenCli)) {
        chosenCli = installedClis.first();
        out.fellBack = true;
        preferredModel.clear();
    }

    // AGY's picker advertises one id per thinking level. Older settings may
    // still carry such a variant id: keep the base model and let the effort
    // drive the level (a suffixed id with no explicit effort implies its level).
    if (chosenCli == CliAgent::Agy && !preferredModel.isEmpty()) {
        const QString suffixEffort = agyThinkingLevelForModel(preferredModel);
        if (!suffixEffort.isEmpty()) {
            preferredModel = stripAgyThinkingSuffix(preferredModel);
            if (preferredEffort == ReasoningEffort::Default) {
                preferredEffort = reasoningEffortFromString(suffixEffort);
            }
        }
    }

    out.backend = ExecutionBackend::Cli;
    out.cli = chosenCli;
    out.model = preferredModel;
    out.effort = preferredEffort;

    QStringList tags;
    if (req.manualCli.has_value()) {
        tags << QStringLiteral("Manual");
    } else if (hasCliOverride) {
        tags << QStringLiteral("Action");
    } else {
        tags << (wasAuto ? QStringLiteral("Auto → %1").arg(modelTierLabel(out.resolvedTier))
                         : modelTierLabel(out.resolvedTier));
    }
    tags << cliLabel(out.cli);
    if (!out.model.isEmpty()) tags << out.model;
    if (out.fellBack) tags << QStringLiteral("fallback");
    else if (out.cacheSticky) tags << QStringLiteral("cache-sticky");
    out.reason = tags.join(QStringLiteral(" · "));
    return out;
}

RouteDecision AiModelRouter::resolve(const RouteRequest &req) {
    return resolve(req, loadConfig(), AiRunner::detectInstalledClis());
}

} // namespace AiAgent
