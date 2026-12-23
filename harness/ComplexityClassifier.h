#pragma once

#include "HarnessTypes.h"

#include <QList>
#include <QString>
#include <optional>

namespace AiAgent {

class ComplexityClassifier {
public:
    struct ClassificationResult {
        TaskComplexity complexity = TaskComplexity::Medium;
        ModelTier tier = ModelTier::Balanced;
        QString reason;
    };

    // Pure heuristic classification based on the user's request text, length,
    // mentioned files, and keywords. Attached context (commit references, files,
    // images) is not part of the task and must not by itself escalate complexity.
    static ClassificationResult classify(const QString &prompt);

    // Propose a full execution route for a session task.
    // Respects enabledProviders, installedClis, rate limits, manual overrides, and session stickiness/handoff.
    static RouteProposal proposeRoute(const QString &prompt,
                                      const HarnessSession &session,
                                      const HarnessConfig &harnessCfg,
                                      const RouterConfig &routerCfg,
                                      const QList<CliAgent> &installedClis,
                                      int contextChars = 0,
                                      qint64 nowMs = 0);

    // Choose the reviewer CLI for code review after execution.
    // Prefers a different provider from executor when configured and available.
    static std::optional<CliAgent> chooseReviewer(CliAgent executor,
                                                  const HarnessConfig &harnessCfg,
                                                  const QList<CliAgent> &installedClis,
                                                  qint64 nowMs = 0);

    // Choose a fallback provider if `failed` is rate-limited or errored.
    static std::optional<CliAgent> chooseFallbackProvider(CliAgent failed,
                                                          const HarnessConfig &harnessCfg,
                                                          const QList<CliAgent> &installedClis,
                                                          qint64 nowMs = 0);
};

} // namespace AiAgent
