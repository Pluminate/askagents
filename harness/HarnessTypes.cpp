#include "HarnessTypes.h"
#include "AiDataPaths.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>
#include <QUuid>

namespace AiAgent {

QString orchestratorModeId(OrchestratorMode mode) {
    switch (mode) {
    case OrchestratorMode::Manual:  return QStringLiteral("manual");
    case OrchestratorMode::Suggest: return QStringLiteral("suggest");
    case OrchestratorMode::Auto:    return QStringLiteral("auto");
    }
    return QStringLiteral("suggest");
}

QString orchestratorModeLabel(OrchestratorMode mode) {
    switch (mode) {
    case OrchestratorMode::Manual:  return QStringLiteral("Manual");
    case OrchestratorMode::Suggest: return QStringLiteral("Suggest (Confirm)");
    case OrchestratorMode::Auto:    return QStringLiteral("Auto");
    }
    return QStringLiteral("Suggest (Confirm)");
}

OrchestratorMode orchestratorModeFromId(const QString &id) {
    const QString l = id.trimmed().toLower();
    if (l == QLatin1String("manual")) return OrchestratorMode::Manual;
    if (l == QLatin1String("auto"))   return OrchestratorMode::Auto;
    return OrchestratorMode::Suggest;
}

QString taskComplexityId(TaskComplexity c) {
    switch (c) {
    case TaskComplexity::Trivial: return QStringLiteral("trivial");
    case TaskComplexity::Low:     return QStringLiteral("low");
    case TaskComplexity::Medium:  return QStringLiteral("medium");
    case TaskComplexity::High:    return QStringLiteral("high");
    }
    return QStringLiteral("medium");
}

QString taskComplexityLabel(TaskComplexity c) {
    switch (c) {
    case TaskComplexity::Trivial: return QStringLiteral("Trivial");
    case TaskComplexity::Low:     return QStringLiteral("Low");
    case TaskComplexity::Medium:  return QStringLiteral("Medium");
    case TaskComplexity::High:    return QStringLiteral("High");
    }
    return QStringLiteral("Medium");
}

TaskComplexity taskComplexityFromId(const QString &id) {
    const QString l = id.trimmed().toLower();
    if (l == QLatin1String("trivial")) return TaskComplexity::Trivial;
    if (l == QLatin1String("low"))     return TaskComplexity::Low;
    if (l == QLatin1String("high"))    return TaskComplexity::High;
    return TaskComplexity::Medium;
}

QString imageProcessingModeId(ImageProcessingMode mode) {
    switch (mode) {
    case ImageProcessingMode::LocalOcr: return QStringLiteral("localOcr");
    case ImageProcessingMode::Hybrid:   return QStringLiteral("hybrid");
    case ImageProcessingMode::AiVision: return QStringLiteral("aiVision");
    }
    return QStringLiteral("hybrid");
}

QString imageProcessingModeLabel(ImageProcessingMode mode) {
    switch (mode) {
    case ImageProcessingMode::LocalOcr: return QStringLiteral("Local OCR Only (0 vision tokens)");
    case ImageProcessingMode::Hybrid:   return QStringLiteral("Hybrid (Local OCR + AI Vision)");
    case ImageProcessingMode::AiVision: return QStringLiteral("AI Vision Processing");
    }
    return QStringLiteral("Hybrid (Local OCR + AI Vision)");
}

ImageProcessingMode imageProcessingModeFromId(const QString &id) {
    const QString l = id.trimmed().toLower();
    if (l == QLatin1String("localocr") || l == QLatin1String("ocr")) return ImageProcessingMode::LocalOcr;
    if (l == QLatin1String("aivision") || l == QLatin1String("vision")) return ImageProcessingMode::AiVision;
    return ImageProcessingMode::Hybrid;
}

QString timelineEventKindId(TimelineEventKind kind) {
    switch (kind) {
    case TimelineEventKind::UserMessage:      return QStringLiteral("user");
    case TimelineEventKind::RouteProposed:    return QStringLiteral("route");
    case TimelineEventKind::AssistantText:    return QStringLiteral("assistant");
    case TimelineEventKind::Reasoning:        return QStringLiteral("reasoning");
    case TimelineEventKind::ToolCall:         return QStringLiteral("tool");
    case TimelineEventKind::ChangesDiff:      return QStringLiteral("diff");
    case TimelineEventKind::ReviewFindings:   return QStringLiteral("review");
    case TimelineEventKind::VerifyReport:     return QStringLiteral("verify");
    case TimelineEventKind::CompactionMarker: return QStringLiteral("compact");
    case TimelineEventKind::SystemNotice:     return QStringLiteral("notice");
    case TimelineEventKind::Error:            return QStringLiteral("error");
    }
    return QStringLiteral("notice");
}

TimelineEventKind timelineEventKindFromId(const QString &id) {
    const QString l = id.trimmed().toLower();
    if (l == QLatin1String("user"))      return TimelineEventKind::UserMessage;
    if (l == QLatin1String("route"))     return TimelineEventKind::RouteProposed;
    if (l == QLatin1String("assistant")) return TimelineEventKind::AssistantText;
    if (l == QLatin1String("reasoning")) return TimelineEventKind::Reasoning;
    if (l == QLatin1String("tool"))      return TimelineEventKind::ToolCall;
    if (l == QLatin1String("diff"))      return TimelineEventKind::ChangesDiff;
    if (l == QLatin1String("review"))    return TimelineEventKind::ReviewFindings;
    if (l == QLatin1String("verify"))    return TimelineEventKind::VerifyReport;
    if (l == QLatin1String("compact"))   return TimelineEventKind::CompactionMarker;
    if (l == QLatin1String("error"))     return TimelineEventKind::Error;
    return TimelineEventKind::SystemNotice;
}

QString sessionRunStateId(SessionRunState state) {
    switch (state) {
    case SessionRunState::Idle:                 return QStringLiteral("idle");
    case SessionRunState::AwaitingRouteConfirm: return QStringLiteral("awaiting_route");
    case SessionRunState::Running:              return QStringLiteral("running");
    case SessionRunState::Reviewing:            return QStringLiteral("reviewing");
    case SessionRunState::Fixing:               return QStringLiteral("fixing");
    case SessionRunState::Verifying:            return QStringLiteral("verifying");
    case SessionRunState::Compacting:           return QStringLiteral("compacting");
    case SessionRunState::Interrupted:          return QStringLiteral("interrupted");
    case SessionRunState::Completed:            return QStringLiteral("completed");
    case SessionRunState::Error:                return QStringLiteral("error");
    }
    return QStringLiteral("idle");
}

QString sessionRunStateLabel(SessionRunState state) {
    switch (state) {
    case SessionRunState::Idle:                 return QStringLiteral("Idle");
    case SessionRunState::AwaitingRouteConfirm: return QStringLiteral("Confirm Route");
    case SessionRunState::Running:              return QStringLiteral("Running");
    case SessionRunState::Reviewing:            return QStringLiteral("Reviewing");
    case SessionRunState::Fixing:               return QStringLiteral("Auto-fixing");
    case SessionRunState::Verifying:            return QStringLiteral("Verifying");
    case SessionRunState::Compacting:           return QStringLiteral("Compacting");
    case SessionRunState::Interrupted:          return QStringLiteral("Interrupted");
    case SessionRunState::Completed:            return QStringLiteral("Done");
    case SessionRunState::Error:                return QStringLiteral("Error");
    }
    return QStringLiteral("Idle");
}

SessionRunState sessionRunStateFromId(const QString &id) {
    const QString l = id.trimmed().toLower();
    if (l == QLatin1String("awaiting_route")) return SessionRunState::AwaitingRouteConfirm;
    if (l == QLatin1String("running"))        return SessionRunState::Running;
    if (l == QLatin1String("reviewing"))      return SessionRunState::Reviewing;
    if (l == QLatin1String("fixing"))         return SessionRunState::Fixing;
    if (l == QLatin1String("verifying"))      return SessionRunState::Verifying;
    if (l == QLatin1String("compacting"))     return SessionRunState::Compacting;
    if (l == QLatin1String("interrupted"))    return SessionRunState::Interrupted;
    if (l == QLatin1String("completed"))      return SessionRunState::Completed;
    if (l == QLatin1String("error"))          return SessionRunState::Error;
    return SessionRunState::Idle;
}

QString generateShortId(const QString &prefix) {
    const QString hex = QUuid::createUuid().toString(QUuid::Id128).left(10);
    return prefix.isEmpty() ? hex : QStringLiteral("%1-%2").arg(prefix, hex);
}

QList<InstructionPreset> HarnessConfig::builtInPresets() {
    return {
        {
            QStringLiteral("solid"),
            QStringLiteral("SOLID & Clean Architecture"),
            QStringLiteral("SOLID"),
            QStringLiteral("Follow SOLID principles and clean architecture: keep modules cohesive, prefer small focused functions, avoid tight coupling, and respect existing layering boundaries."),
            false, true, false, false, false
        },
        {
            QStringLiteral("tests"),
            QStringLiteral("Always Add Unit Tests"),
            QStringLiteral("Unit Tests"),
            QStringLiteral("Add or update unit tests covering all new or modified behavior and run the test suite to verify they pass."),
            false, true, false, false, false
        },
        {
            QStringLiteral("worktree"),
            QStringLiteral("Separate Git Worktree"),
            QStringLiteral("Worktree"),
            QStringLiteral("All changes are isolated in a dedicated git worktree for this session."),
            false, true, true, false, false
        },
        {
            QStringLiteral("pr"),
            QStringLiteral("Create Pull Request"),
            QStringLiteral("Open PR"),
            QStringLiteral("When changes are complete and verified, commit them on a dedicated branch and create a pull request using `gh pr create` with a concise summary and test plan."),
            false, true, false, true, false
        },
        {
            QStringLiteral("commits"),
            QStringLiteral("Small Conventional Commits"),
            QStringLiteral("Small Commits"),
            QStringLiteral("Group work into small, atomic commits using Conventional Commit messages (e.g. feat:, fix:, refactor:, test:)."),
            false, true, false, false, false
        },
        {
            QStringLiteral("auto_commit_push"),
            QStringLiteral("Auto Commit & Push"),
            QStringLiteral("Commit & Push"),
            QStringLiteral("When changes are complete and verified, automatically stage, commit with a concise descriptive message, and push to the remote repository."),
            false, true, false, false, false
        },
        {
            QStringLiteral("scope"),
            QStringLiteral("Strict Scope"),
            QStringLiteral("Strict Scope"),
            QStringLiteral("Stay strictly within the scope of the requested task. Do not reformat, rename, or refactor unrelated files."),
            false, true, false, false, false
        },
        {
            QStringLiteral("plan"),
            QStringLiteral("Plan Before Editing"),
            QStringLiteral("Plan First"),
            QStringLiteral("Before modifying any files, present a concise step-by-step plan listing the files to touch and the approach."),
            false, true, false, false, true
        },
        {
            QStringLiteral("review"),
            QStringLiteral("Code Review"),
            QStringLiteral("Code Review"),
            QStringLiteral("Run an independent code review after code changes and address any findings before finishing."),
            false, true, false, false, false, true, false, false
        },
        {
            QStringLiteral("verify"),
            QStringLiteral("Verify Output"),
            QStringLiteral("Verify Output"),
            QStringLiteral("Verify the completed work against all requirements: run the build and tests and confirm nothing is missing."),
            false, true, false, false, false, false, true, false
        },
        {
            QStringLiteral("verify_ui"),
            QStringLiteral("Verify UI"),
            QStringLiteral("Verify UI"),
            QStringLiteral("Capture the running app UI and check for overlapping or clipped controls, bad padding, and alignment issues."),
            false, true, false, false, false, false, false, true
        }
    };
}

QStringList HarnessConfig::budgetLevels() {
    return {QStringLiteral("saver"), QStringLiteral("balanced"), QStringLiteral("quality")};
}

BudgetProfile HarnessConfig::loadBudget(const QString &level) {
    BudgetProfile p;
    if (level == QLatin1String("saver")) { // free and cheap first
        p.order = {CliAgent::OpenCode, CliAgent::Agy, CliAgent::Codex, CliAgent::Claude};
        p.models = {{CliAgent::OpenCode, QStringLiteral("opencode/big-pickle")}, {CliAgent::Agy, QStringLiteral("gemini-4-neon-low")},
                    {CliAgent::Codex, QStringLiteral("gpt-6-luna")}, {CliAgent::Claude, QStringLiteral("haiku")}};
        p.effort = ReasoningEffort::Low;
    } else if (level == QLatin1String("balanced")) {
        p.order = {CliAgent::Agy, CliAgent::Codex, CliAgent::Claude, CliAgent::OpenCode};
        p.models = {{CliAgent::Agy, QStringLiteral("gemini-4-neon-medium")}, {CliAgent::Claude, QStringLiteral("sonnet")}};
        p.effort = ReasoningEffort::Medium;
    } else if (level == QLatin1String("quality")) {
        p.order = {CliAgent::Claude, CliAgent::Codex, CliAgent::Agy, CliAgent::OpenCode};
        p.models = {{CliAgent::Agy, QStringLiteral("gemini-4-neon-high")}, {CliAgent::Claude, QStringLiteral("opus")}};
        p.effort = ReasoningEffort::High;
    } else {
        return p;
    }

    QSettings s;
    const QString key = QStringLiteral("ai/harness/budgets/%1/").arg(level);
    const QStringList stored = s.value(key + QStringLiteral("order")).toStringList();
    if (!stored.isEmpty()) {
        p.order.clear();
        for (const QString &id : stored) p.order << cliFromId(id);
    }
    for (CliAgent cli : allClis()) {
        const QString model = key + QStringLiteral("models/") + cliId(cli);
        if (s.contains(model)) p.models[cli] = s.value(model).toString();
    }
    return p;
}

void HarnessConfig::saveBudget(const QString &level) {
    QSettings().setValue("ai/harness/budget", level);
}

void HarnessConfig::saveBudgetOrder(const QString &level, const QList<CliAgent> &order) {
    QStringList ids;
    for (CliAgent cli : order) ids << cliId(cli);
    QSettings().setValue(QStringLiteral("ai/harness/budgets/%1/order").arg(level), ids);
}

void HarnessConfig::saveBudgetModel(const QString &level, CliAgent cli, const QString &model) {
    QSettings().setValue(QStringLiteral("ai/harness/budgets/%1/models/%2").arg(level, cliId(cli)), model);
}

HarnessConfig HarnessConfig::load(const QString &projectPath) {
    HarnessConfig cfg;
    QSettings s;

    // Code review and verification used to be opt-in-by-default. Make them
    // opt-in for existing installations too, once, without overriding a later
    // explicit user choice.
    if (!s.value("ai/harness/reviewVerifyDefaultsOptIn", false).toBool()) {
        s.setValue("ai/harness/reviewEnabledByDefault", false);
        s.setValue("ai/harness/verifyEnabledByDefault", false);
        s.setValue("ai/harness/reviewVerifyDefaultsOptIn", true);
    }

    // Asking before each run used to be the default, and saving any setting stored it.
    // Move existing installations to running straight away, once.
    if (!s.value("ai/harness/autoRunOptIn", false).toBool()) {
        s.setValue("ai/harness/orchestratorMode", "auto");
        s.setValue("ai/harness/autoRunOptIn", true);
    }
    cfg.orchestratorMode = orchestratorModeFromId(s.value("ai/harness/orchestratorMode", "auto").toString());
    cfg.autoRunDelaySec = qBound(0, s.value("ai/harness/autoRunDelaySec", 3).toInt(), 30);

    cfg.reviewEnabledByDefault = s.value("ai/harness/reviewEnabledByDefault", false).toBool();
    cfg.reviewUseDifferentProvider = s.value("ai/harness/reviewUseDifferentProvider", true).toBool();
    const QString prefRev = s.value("ai/harness/preferredReviewer").toString().trimmed();
    if (!prefRev.isEmpty()) cfg.preferredReviewer = cliFromId(prefRev);
    cfg.reviewTier = modelTierFromId(s.value("ai/harness/reviewTier", "fast").toString());
    if (cfg.reviewTier == ModelTier::Auto) cfg.reviewTier = ModelTier::Fast;
    cfg.maxReviewFixCycles = qBound(0, s.value("ai/harness/maxReviewFixCycles", 2).toInt(), 10);
    cfg.minReviewComplexity = taskComplexityFromId(s.value("ai/harness/minReviewComplexity", "medium").toString());

    cfg.verifyEnabledByDefault = s.value("ai/harness/verifyEnabledByDefault", false).toBool();
    cfg.verifyRunBuildCommand = s.value("ai/harness/verifyRunBuildCommand", true).toBool();
    cfg.verifyCustomCommand = s.value("ai/harness/verifyCustomCommand").toString().trimmed();
    cfg.verifyTier = modelTierFromId(s.value("ai/harness/verifyTier", "fast").toString());
    if (cfg.verifyTier == ModelTier::Auto) cfg.verifyTier = ModelTier::Fast;

    cfg.verifyUiEnabledByDefault = s.value("ai/harness/verifyUiEnabledByDefault", false).toBool();
    cfg.verifyUiTarget = s.value("ai/harness/verifyUiTarget", "auto").toString().trimmed();
    cfg.verifyUiCustomCommand = s.value("ai/harness/verifyUiCustomCommand").toString().trimmed();

    cfg.autoCompactEnabled = s.value("ai/harness/autoCompactEnabled", true).toBool();
    cfg.autoCompactThresholdPct = qBound(40, s.value("ai/harness/autoCompactThresholdPct", 55).toInt(), 95);
    cfg.autoCompactKeepLastTurns = qBound(2, s.value("ai/harness/autoCompactKeepLastTurns", 4).toInt(), 30);
    cfg.defaultContextWindowTokens = qBound(16000, s.value("ai/harness/defaultContextWindowTokens", 128000).toInt(), 1000000);

    const QString sumProv = s.value("ai/harness/summarizerProvider").toString().trimmed();
    if (!sumProv.isEmpty()) cfg.summarizerProvider = cliFromId(sumProv);
    cfg.summarizerModel = s.value("ai/harness/summarizerModel").toString().trimmed();
    cfg.splitExploreEnabled = s.value("ai/harness/splitExploreEnabled", true).toBool();
    cfg.preSummarizeLargeFiles = s.value("ai/harness/preSummarizeLargeFiles", true).toBool();
    cfg.outlineLargeFiles = s.value("ai/harness/outlineLargeFiles", true).toBool();
    cfg.freshHandoffContextTokens = qBound(0, s.value("ai/harness/freshHandoffContextTokens", 150000).toInt(), 2000000);
    cfg.preSummarizeMinChars = qBound(1500, s.value("ai/harness/preSummarizeMinChars", 4000).toInt(), 100000);
    cfg.imageProcessingMode = imageProcessingModeFromId(s.value("ai/harness/imageProcessingMode", "hybrid").toString());

    for (CliAgent cli : allClis()) {
        cfg.enabledProviders[cli] = s.value(QStringLiteral("ai/harness/providers/%1/enabled").arg(cliId(cli)), true).toBool();
    }

    const QString budget = s.value("ai/harness/budget").toString();
    if (budgetLevels().contains(budget)) {
        cfg.budget = budget;
        cfg.budgetProfile = loadBudget(budget);
    }

    cfg.enabledPresetIds = s.value("ai/harness/enabledPresets").toStringList();
    cfg.customGlobalInstructions = s.value("ai/harness/customGlobalInstructions").toString();

    const QByteArray customJson = s.value("ai/harness/customPresetsJson").toByteArray();
    if (!customJson.isEmpty()) {
        const QJsonDocument doc = QJsonDocument::fromJson(customJson);
        if (doc.isArray()) {
            for (const QJsonValue &v : doc.array()) {
                const QJsonObject o = v.toObject();
                InstructionPreset p;
                p.id = o.value("id").toString();
                p.label = o.value("label").toString();
                p.shortChip = o.value("shortChip").toString(p.label);
                p.promptText = o.value("promptText").toString();
                p.builtIn = false;
                if (!p.id.isEmpty() && !p.promptText.isEmpty()) {
                    cfg.customPresets.append(p);
                }
            }
        }
    }

    cfg.showReasoning = s.value("ai/harness/showReasoning", true).toBool();
    cfg.planSteps = s.value("ai/harness/planSteps", true).toBool();
    cfg.compactCards = s.value("ai/harness/compactCards", false).toBool();

    // Optional system-wide overrides in the per-user data directory. Legacy
    // <project>/.pluminate/ai.json files are imported once.
    const QString configPath = AiDataPaths::configFile();
    if (!projectPath.isEmpty()) {
        const QString legacyConfig = AiDataPaths::legacyProjectConfigFile(projectPath);
        if (!QFile::exists(configPath) && QFile::exists(legacyConfig)) {
            QDir().mkpath(QFileInfo(configPath).absolutePath());
            QFile::copy(legacyConfig, configPath);
        }
    }
    QFile f(configPath);
    if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
        if (doc.isObject()) {
            const QJsonObject o = doc.object();
            if (o.contains("enabledPresets") && o.value("enabledPresets").isArray()) {
                QStringList ids;
                for (const QJsonValue &v : o.value("enabledPresets").toArray()) {
                    ids.append(v.toString());
                }
                cfg.enabledPresetIds = ids;
            }
            if (o.contains("customInstructions")) {
                const QString extraInstr = o.value("customInstructions").toString().trimmed();
                if (!extraInstr.isEmpty()) {
                    if (!cfg.customGlobalInstructions.isEmpty()) {
                        cfg.customGlobalInstructions += QStringLiteral("\n\n") + extraInstr;
                    } else {
                        cfg.customGlobalInstructions = extraInstr;
                    }
                }
            }
            if (o.contains("reviewEnabledByDefault")) {
                cfg.reviewEnabledByDefault = o.value("reviewEnabledByDefault").toBool();
            }
            if (o.contains("autoCompactEnabled")) {
                cfg.autoCompactEnabled = o.value("autoCompactEnabled").toBool();
            }
        }
    }

    return cfg;
}

void HarnessConfig::saveGlobal(const HarnessConfig &cfg) {
    QSettings s;
    s.setValue("ai/harness/orchestratorMode", orchestratorModeId(cfg.orchestratorMode));
    s.setValue("ai/harness/autoRunDelaySec", cfg.autoRunDelaySec);

    s.setValue("ai/harness/reviewEnabledByDefault", cfg.reviewEnabledByDefault);
    s.setValue("ai/harness/reviewUseDifferentProvider", cfg.reviewUseDifferentProvider);
    if (cfg.preferredReviewer.has_value()) {
        s.setValue("ai/harness/preferredReviewer", cliId(*cfg.preferredReviewer));
    } else {
        s.remove("ai/harness/preferredReviewer");
    }
    s.setValue("ai/harness/reviewTier", modelTierId(cfg.reviewTier));
    s.setValue("ai/harness/maxReviewFixCycles", cfg.maxReviewFixCycles);
    s.setValue("ai/harness/minReviewComplexity", taskComplexityId(cfg.minReviewComplexity));

    s.setValue("ai/harness/verifyEnabledByDefault", cfg.verifyEnabledByDefault);
    s.setValue("ai/harness/verifyRunBuildCommand", cfg.verifyRunBuildCommand);
    if (cfg.verifyCustomCommand.trimmed().isEmpty()) {
        s.remove("ai/harness/verifyCustomCommand");
    } else {
        s.setValue("ai/harness/verifyCustomCommand", cfg.verifyCustomCommand.trimmed());
    }
    s.setValue("ai/harness/verifyTier", modelTierId(cfg.verifyTier));

    s.setValue("ai/harness/verifyUiEnabledByDefault", cfg.verifyUiEnabledByDefault);
    s.setValue("ai/harness/verifyUiTarget", cfg.verifyUiTarget);
    if (cfg.verifyUiCustomCommand.trimmed().isEmpty()) {
        s.remove("ai/harness/verifyUiCustomCommand");
    } else {
        s.setValue("ai/harness/verifyUiCustomCommand", cfg.verifyUiCustomCommand.trimmed());
    }

    s.setValue("ai/harness/autoCompactEnabled", cfg.autoCompactEnabled);
    s.setValue("ai/harness/autoCompactThresholdPct", cfg.autoCompactThresholdPct);
    s.setValue("ai/harness/autoCompactKeepLastTurns", cfg.autoCompactKeepLastTurns);
    s.setValue("ai/harness/defaultContextWindowTokens", cfg.defaultContextWindowTokens);

    if (cfg.summarizerProvider.has_value()) {
        s.setValue("ai/harness/summarizerProvider", cliId(*cfg.summarizerProvider));
    } else {
        s.remove("ai/harness/summarizerProvider");
    }
    if (cfg.summarizerModel.trimmed().isEmpty()) {
        s.remove("ai/harness/summarizerModel");
    } else {
        s.setValue("ai/harness/summarizerModel", cfg.summarizerModel.trimmed());
    }
    s.setValue("ai/harness/splitExploreEnabled", cfg.splitExploreEnabled);
    s.setValue("ai/harness/preSummarizeLargeFiles", cfg.preSummarizeLargeFiles);
    s.setValue("ai/harness/outlineLargeFiles", cfg.outlineLargeFiles);
    s.setValue("ai/harness/freshHandoffContextTokens", cfg.freshHandoffContextTokens);
    s.setValue("ai/harness/preSummarizeMinChars", cfg.preSummarizeMinChars);
    s.setValue("ai/harness/imageProcessingMode", imageProcessingModeId(cfg.imageProcessingMode));

    for (CliAgent cli : allClis()) {
        s.setValue(QStringLiteral("ai/harness/providers/%1/enabled").arg(cliId(cli)),
                   cfg.isProviderEnabled(cli));
    }

    s.setValue("ai/harness/enabledPresets", cfg.enabledPresetIds);
    s.setValue("ai/harness/customGlobalInstructions", cfg.customGlobalInstructions);

    QJsonArray arr;
    for (const InstructionPreset &p : cfg.customPresets) {
        QJsonObject o;
        o["id"] = p.id;
        o["label"] = p.label;
        o["shortChip"] = p.shortChip;
        o["promptText"] = p.promptText;
        arr.append(o);
    }
    s.setValue("ai/harness/customPresetsJson", QJsonDocument(arr).toJson(QJsonDocument::Compact));

    s.setValue("ai/harness/showReasoning", cfg.showReasoning);
    s.setValue("ai/harness/compactCards", cfg.compactCards);
}

void HarnessConfig::saveOverrides(const HarnessConfig &cfg) {
    const QString configPath = AiDataPaths::configFile();
    QDir().mkpath(QFileInfo(configPath).absolutePath());
    QFile f(configPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) return;

    QJsonObject o;
    QJsonArray presets;
    for (const QString &id : cfg.enabledPresetIds) presets.append(id);
    o["enabledPresets"] = presets;
    o["customInstructions"] = cfg.customGlobalInstructions;
    o["reviewEnabledByDefault"] = cfg.reviewEnabledByDefault;
    o["autoCompactEnabled"] = cfg.autoCompactEnabled;
    f.write(QJsonDocument(o).toJson(QJsonDocument::Indented));
}

QJsonObject TimelineEvent::toJson() const {
    QJsonObject o;
    o["id"] = id;
    o["ts"] = timestampMs;
    o["kind"] = timelineEventKindId(kind);
    if (provider.has_value()) o["provider"] = cliId(*provider);
    if (!model.isEmpty()) o["model"] = model;
    if (!title.isEmpty()) o["title"] = title;
    if (!body.isEmpty()) o["body"] = body;
    if (!detail.isEmpty()) o["detail"] = detail;
    if (collapsed) o["collapsed"] = true;
    if (!meta.isEmpty()) o["meta"] = meta;
    return o;
}

TimelineEvent TimelineEvent::fromJson(const QJsonObject &obj) {
    TimelineEvent ev;
    ev.id = obj.value("id").toString();
    ev.timestampMs = obj.value("ts").toInteger();
    ev.kind = timelineEventKindFromId(obj.value("kind").toString());
    if (obj.contains("provider") && !obj.value("provider").toString().isEmpty()) {
        ev.provider = cliFromId(obj.value("provider").toString());
    }
    ev.model = obj.value("model").toString();
    ev.title = obj.value("title").toString();
    ev.body = obj.value("body").toString();
    ev.detail = obj.value("detail").toString();
    ev.collapsed = obj.value("collapsed").toBool(false);
    ev.meta = obj.value("meta").toObject();
    return ev;
}

QJsonObject SessionTurn::toJson() const {
    QJsonObject o;
    o["id"] = id;
    o["ts"] = timestampMs;
    o["role"] = role;
    if (provider.has_value()) o["provider"] = cliId(*provider);
    if (!model.isEmpty()) o["model"] = model;
    o["text"] = text;
    if (!toolsSummary.isEmpty()) o["tools"] = QJsonArray::fromStringList(toolsSummary);
    if (!filesTouched.isEmpty()) o["files"] = QJsonArray::fromStringList(filesTouched);
    if (compacted) o["compacted"] = true;
    return o;
}

SessionTurn SessionTurn::fromJson(const QJsonObject &obj) {
    SessionTurn t;
    t.id = obj.value("id").toString();
    t.timestampMs = obj.value("ts").toInteger();
    t.role = obj.value("role").toString();
    if (obj.contains("provider") && !obj.value("provider").toString().isEmpty()) {
        t.provider = cliFromId(obj.value("provider").toString());
    }
    t.model = obj.value("model").toString();
    t.text = obj.value("text").toString();
    for (const QJsonValue &v : obj.value("tools").toArray()) t.toolsSummary.append(v.toString());
    for (const QJsonValue &v : obj.value("files").toArray()) t.filesTouched.append(v.toString());
    t.compacted = obj.value("compacted").toBool(false);
    return t;
}

QJsonObject HarnessSession::toJson() const {
    QJsonObject o;
    o["id"] = id;
    o["title"] = title;
    if (titleIsManual) o["titleIsManual"] = true;
    o["createdMs"] = createdMs;
    o["updatedMs"] = updatedMs;
    o["pinned"] = pinned;
    o["archived"] = archived;
    o["isOpenTab"] = isOpenTab;
    if (deletedAtMs > 0) o["deletedAtMs"] = deletedAtMs;
    o["projectPath"] = projectPath;
    if (!worktreePath.isEmpty()) o["worktreePath"] = worktreePath;
    if (!worktreeBranch.isEmpty()) o["worktreeBranch"] = worktreeBranch;
    if (lastProvider.has_value()) o["lastProvider"] = cliId(*lastProvider);

    QJsonObject cliIdsObj;
    for (auto it = cliSessionIds.cbegin(); it != cliSessionIds.cend(); ++it) {
        cliIdsObj[cliId(it.key())] = it.value();
    }
    o["cliSessionIds"] = cliIdsObj;

    QJsonObject syncIdxObj;
    for (auto it = cliLastSyncedTurnIndex.cbegin(); it != cliLastSyncedTurnIndex.cend(); ++it) {
        syncIdxObj[cliId(it.key())] = it.value();
    }
    o["cliLastSyncedTurnIndex"] = syncIdxObj;

    o["rollingSummary"] = rollingSummary;

    QJsonArray turnsArr;
    for (const SessionTurn &t : turns) turnsArr.append(t.toJson());
    o["turns"] = turnsArr;

    QJsonArray timelineArr;
    for (const TimelineEvent &ev : timeline) timelineArr.append(ev.toJson());
    o["timeline"] = timelineArr;

    o["activePresetIds"] = QJsonArray::fromStringList(activePresetIds);
    o["reviewEnabled"] = reviewEnabled;
    o["verifyEnabled"] = verifyEnabled;
    o["verifyUiEnabled"] = verifyUiEnabled;
    o["autoCompactEnabled"] = autoCompactEnabled;
    o["worktreeEnabled"] = worktreeEnabled;

    if (manualProvider.has_value()) o["manualProvider"] = cliId(*manualProvider);
    if (!manualModel.isEmpty()) o["manualModel"] = manualModel;
    if (manualEffort.has_value()) o["manualEffort"] = reasoningEffortString(*manualEffort);

    o["totalInputTokens"] = totalInputTokens;
    o["totalOutputTokens"] = totalOutputTokens;
    if (!phaseInputTokens.isEmpty() || !phaseOutputTokens.isEmpty()) {
        QJsonObject phaseIn;
        QJsonObject phaseOut;
        for (auto it = phaseInputTokens.cbegin(); it != phaseInputTokens.cend(); ++it) {
            if (it.value() > 0) phaseIn[it.key()] = static_cast<double>(it.value());
        }
        for (auto it = phaseOutputTokens.cbegin(); it != phaseOutputTokens.cend(); ++it) {
            if (it.value() > 0) phaseOut[it.key()] = static_cast<double>(it.value());
        }
        o["phaseInputTokens"] = phaseIn;
        o["phaseOutputTokens"] = phaseOut;
    }
    o["totalCostUsd"] = totalCostUsd;
    o["estimatedContextTokens"] = estimatedContextTokens;
    o["lastContextTokens"] = static_cast<double>(lastContextTokens);

    // Persist active running states as Interrupted on disk so reopening marks them resumable
    SessionRunState persistedState = state;
    if (state == SessionRunState::Running || state == SessionRunState::Reviewing
        || state == SessionRunState::Fixing || state == SessionRunState::Compacting) {
        persistedState = SessionRunState::Interrupted;
    }
    o["state"] = sessionRunStateId(persistedState);
    if (!openReviewFindings.isEmpty()) {
        o["openReviewFindings"] = QJsonArray::fromStringList(openReviewFindings);
    }
    return o;
}

HarnessSession HarnessSession::fromJson(const QJsonObject &obj) {
    HarnessSession s;
    s.id = obj.value("id").toString();
    s.title = obj.value("title").toString();
    s.titleIsManual = obj.value("titleIsManual").toBool(false);
    s.createdMs = obj.value("createdMs").toInteger();
    s.updatedMs = obj.value("updatedMs").toInteger();
    s.pinned = obj.value("pinned").toBool(false);
    s.archived = obj.value("archived").toBool(false);
    s.isOpenTab = obj.value("isOpenTab").toBool(false);
    s.deletedAtMs = obj.value("deletedAtMs").toInteger(0);
    s.projectPath = obj.value("projectPath").toString();
    s.worktreePath = obj.value("worktreePath").toString();
    s.worktreeBranch = obj.value("worktreeBranch").toString();
    if (obj.contains("lastProvider") && !obj.value("lastProvider").toString().isEmpty()) {
        s.lastProvider = cliFromId(obj.value("lastProvider").toString());
    }

    const QJsonObject cliIdsObj = obj.value("cliSessionIds").toObject();
    for (auto it = cliIdsObj.begin(); it != cliIdsObj.end(); ++it) {
        s.cliSessionIds[cliFromId(it.key())] = it.value().toString();
    }

    const QJsonObject syncIdxObj = obj.value("cliLastSyncedTurnIndex").toObject();
    for (auto it = syncIdxObj.begin(); it != syncIdxObj.end(); ++it) {
        s.cliLastSyncedTurnIndex[cliFromId(it.key())] = it.value().toInt();
    }

    s.rollingSummary = obj.value("rollingSummary").toString();
    for (const QJsonValue &v : obj.value("turns").toArray()) {
        s.turns.append(SessionTurn::fromJson(v.toObject()));
    }
    for (const QJsonValue &v : obj.value("timeline").toArray()) {
        s.timeline.append(TimelineEvent::fromJson(v.toObject()));
    }
    for (const QJsonValue &v : obj.value("activePresetIds").toArray()) {
        s.activePresetIds.append(v.toString());
    }
    s.reviewEnabled = obj.value("reviewEnabled").toBool(false);
    s.verifyEnabled = obj.value("verifyEnabled").toBool(false);
    s.verifyUiEnabled = obj.value("verifyUiEnabled").toBool(false);
    s.autoCompactEnabled = obj.value("autoCompactEnabled").toBool(true);
    s.worktreeEnabled = obj.value("worktreeEnabled").toBool(false);

    // Workflow instructions are shown in the Instructions menu, so keep their
    // preset ids in sync with the dedicated session flags.
    const auto syncWorkflowPreset = [&s](const QString &id, bool enabled) {
        s.activePresetIds.removeAll(id);
        if (enabled) s.activePresetIds.append(id);
    };
    syncWorkflowPreset(QStringLiteral("review"), s.reviewEnabled);
    syncWorkflowPreset(QStringLiteral("verify"), s.verifyEnabled);
    syncWorkflowPreset(QStringLiteral("verify_ui"), s.verifyUiEnabled);

    if (obj.contains("manualProvider") && !obj.value("manualProvider").toString().isEmpty()) {
        s.manualProvider = cliFromId(obj.value("manualProvider").toString());
    }
    s.manualModel = obj.value("manualModel").toString();
    if (obj.contains("manualEffort") && !obj.value("manualEffort").toString().isEmpty()) {
        s.manualEffort = reasoningEffortFromString(obj.value("manualEffort").toString());
    }

    s.totalInputTokens = obj.value("totalInputTokens").toInteger();
    s.totalOutputTokens = obj.value("totalOutputTokens").toInteger();
    const QJsonObject phaseIn = obj.value("phaseInputTokens").toObject();
    for (auto it = phaseIn.begin(); it != phaseIn.end(); ++it)
        s.phaseInputTokens[it.key()] = static_cast<qint64>(it.value().toDouble());
    const QJsonObject phaseOut = obj.value("phaseOutputTokens").toObject();
    for (auto it = phaseOut.begin(); it != phaseOut.end(); ++it)
        s.phaseOutputTokens[it.key()] = static_cast<qint64>(it.value().toDouble());
    s.totalCostUsd = obj.value("totalCostUsd").toDouble();
    s.estimatedContextTokens = obj.value("estimatedContextTokens").toInt();
    s.lastContextTokens = static_cast<qint64>(obj.value("lastContextTokens").toDouble());
    s.state = sessionRunStateFromId(obj.value("state").toString());
    for (const QJsonValue &v : obj.value("openReviewFindings").toArray()) {
        s.openReviewFindings.append(v.toString());
    }
    return s;
}

QJsonObject SessionSummary::toJson() const {
    QJsonObject o;
    o["id"] = id;
    o["title"] = title;
    if (!projectPath.isEmpty()) o["projectPath"] = projectPath;
    o["createdMs"] = createdMs;
    o["updatedMs"] = updatedMs;
    o["pinned"] = pinned;
    o["archived"] = archived;
    o["isOpenTab"] = isOpenTab;
    if (deletedAtMs > 0) o["deletedAtMs"] = deletedAtMs;
    if (lastProvider.has_value()) o["lastProvider"] = cliId(*lastProvider);
    o["turnCount"] = turnCount;
    if (!worktreeBranch.isEmpty()) o["worktreeBranch"] = worktreeBranch;
    o["state"] = sessionRunStateId(state);
    return o;
}

SessionSummary SessionSummary::fromJson(const QJsonObject &obj) {
    SessionSummary s;
    s.id = obj.value("id").toString();
    s.title = obj.value("title").toString();
    s.projectPath = obj.value("projectPath").toString();
    s.createdMs = obj.value("createdMs").toInteger();
    s.updatedMs = obj.value("updatedMs").toInteger();
    s.pinned = obj.value("pinned").toBool(false);
    s.archived = obj.value("archived").toBool(false);
    s.isOpenTab = obj.value("isOpenTab").toBool(false);
    s.deletedAtMs = obj.value("deletedAtMs").toInteger(0);
    if (obj.contains("lastProvider") && !obj.value("lastProvider").toString().isEmpty()) {
        s.lastProvider = cliFromId(obj.value("lastProvider").toString());
    }
    s.turnCount = obj.value("turnCount").toInt();
    s.worktreeBranch = obj.value("worktreeBranch").toString();
    s.state = sessionRunStateFromId(obj.value("state").toString());
    return s;
}

} // namespace AiAgent
