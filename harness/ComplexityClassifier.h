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
    // Gives the route the model and effort of the budget level, if one is set.
    static void applyBudget(RouteProposal &route, const HarnessConfig &cfg);

    static RouteProposal proposeRoute(const QString &prompt,
                                      const HarnessSession &session,
                                      const HarnessConfig &harnessCfg,
                                      const RouterConfig &routerCfg,
                                      const QList<CliAgent> &installedClis,
                                      int contextChars = 0,
                                      qint64 nowMs = 0);

    // For a prompt with images: moves a route the user did not choose to an agent that can see them,
    // if there is one. Otherwise it stays, and the images are read locally for it.
    static void preferSighted(RouteProposal &route,
                              const HarnessSession &session,
                              const HarnessConfig &harnessCfg,
                              const RouterConfig &routerCfg,
                              const QList<CliAgent> &installedClis,
                              qint64 nowMs = 0);

    // Choose the reviewer CLI for code review after execution.
    // Prefers a different provider from executor when configured and available.
    static std::optional<CliAgent> chooseReviewer(CliAgent executor,
                                                  const HarnessConfig &harnessCfg,
                                                  const QList<CliAgent> &installedClis,
                                                  qint64 nowMs = 0);

    // Choose a fallback provider if `failed` is rate-limited or errored, one that sees images if asked for.
    static std::optional<CliAgent> chooseFallbackProvider(CliAgent failed,
                                                          const HarnessConfig &harnessCfg,
                                                          const QList<CliAgent> &installedClis,
                                                          qint64 nowMs = 0,
                                                          bool withImages = false);
};

} // namespace AiAgent
