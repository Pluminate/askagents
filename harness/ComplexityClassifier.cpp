#include "ComplexityClassifier.h"

#include <QRegularExpression>

namespace AiAgent {

namespace {

int countFileReferences(const QString &prompt) {
    static const QRegularExpression fileRe(
        QStringLiteral(R"((?:@[\w./-]+|\b[\w./-]+\.(?:cpp|cc|cxx|h|hpp|rs|ts|tsx|js|jsx|py|kt|java|go|md|json|cmake|toml|yml|yaml|sql|sh)\b))"),
        QRegularExpression::CaseInsensitiveOption);
    int count = 0;
    auto it = fileRe.globalMatch(prompt);
    while (it.hasNext()) {
        it.next();
        ++count;
    }
    return count;
}

bool containsAny(const QString &lower, const QStringList &keywords) {
    for (const QString &kw : keywords) {
        if (lower.contains(kw)) return true;
    }
    return false;
}

QList<CliAgent> filterEligible(const QList<CliAgent> &installed, const HarnessConfig &cfg) {
    QList<CliAgent> out;
    for (CliAgent c : installed) {
        if (cfg.isProviderEnabled(c)) {
            out.append(c);
        }
    }
    return out;
}

} // namespace

ComplexityClassifier::ClassificationResult ComplexityClassifier::classify(const QString &prompt) {
    const QString trimmed = prompt.trimmed();
    const QString lower = trimmed.toLower();
    const int fileRefs = countFileReferences(trimmed);

    static const QStringList kHighKeywords = {
        QStringLiteral("architect"), QStringLiteral("architecture"),
        QStringLiteral("refactor"), QStringLiteral("redesign"),
        QStringLiteral("migrate"), QStringLiteral("migration"),
        QStringLiteral("concurrency"), QStringLiteral("race condition"),
        QStringLiteral("deadlock"), QStringLiteral("security"),
        QStringLiteral("performance"), QStringLiteral("optimize"),
        QStringLiteral("multi-file"), QStringLiteral("across the codebase"),
        QStringLiteral("end-to-end"), QStringLiteral("orchestrat"),
        QStringLiteral("from scratch"), QStringLiteral("plan and implement")
    };

    static const QStringList kTrivialKeywords = {
        QStringLiteral("typo"), QStringLiteral("rename"),
        QStringLiteral("format"), QStringLiteral("comment"),
        QStringLiteral("docstring"), QStringLiteral("what is"),
        QStringLiteral("what does"), QStringLiteral("explain this"),
        QStringLiteral("fix import"), QStringLiteral("unused variable")
    };

    static const QStringList kMediumKeywords = {
        QStringLiteral("implement"), QStringLiteral("add feature"),
        QStringLiteral("add support"), QStringLiteral("fix bug"),
        QStringLiteral("unit test"), QStringLiteral("integration test"),
        QStringLiteral("endpoint"), QStringLiteral("widget"),
        QStringLiteral("panel"), QStringLiteral("dialog"),
        QStringLiteral("parser"), QStringLiteral("workflow")
    };

    // High complexity signals
    if (containsAny(lower, kHighKeywords) || fileRefs >= 5 || trimmed.size() > 900) {
        QStringList reasons;
        if (containsAny(lower, kHighKeywords)) reasons << QStringLiteral("architectural/deep reasoning task");
        if (fileRefs >= 5) reasons << QStringLiteral("%1 files referenced").arg(fileRefs);
        if (trimmed.size() > 900) reasons << QStringLiteral("detailed specification");
        return {TaskComplexity::High, ModelTier::Reasoning, reasons.join(QStringLiteral(", "))};
    }

    // Trivial signals
    if ((containsAny(lower, kTrivialKeywords) && trimmed.size() < 220 && fileRefs <= 1)
        || (trimmed.size() < 70 && fileRefs == 0 && !containsAny(lower, kMediumKeywords))) {
        return {TaskComplexity::Trivial, ModelTier::Fast, QStringLiteral("short/localized edit or quick question")};
    }

    // Low complexity signals
    if (trimmed.size() < 180 && fileRefs <= 1 && !containsAny(lower, kMediumKeywords)) {
        return {TaskComplexity::Low, ModelTier::Fast, QStringLiteral("single-file focused change")};
    }

    // Default: Medium
    QString reason = QStringLiteral("standard implementation task");
    if (fileRefs >= 2) {
        reason = QStringLiteral("multi-file edit (%1 files referenced)").arg(fileRefs);
    } else if (containsAny(lower, kMediumKeywords)) {
        reason = QStringLiteral("feature or test implementation");
    }
    return {TaskComplexity::Medium, ModelTier::Balanced, reason};
}

RouteProposal ComplexityClassifier::proposeRoute(const QString &prompt,
                                                 const HarnessSession &session,
                                                 const HarnessConfig &harnessCfg,
                                                 const RouterConfig &routerCfg,
                                                 const QList<CliAgent> &installedClis,
                                                 int contextChars,
                                                 qint64 nowMs) {
    const ClassificationResult cls = classify(prompt);
    const QList<CliAgent> eligible = filterEligible(installedClis, harnessCfg);

    RouteRequest req;
    req.task = AiTaskKind::DirectChat;
    req.requestedTier = cls.tier;
    req.prompt = prompt;
    req.contextChars = contextChars;

    // Session manual overrides take precedence
    if (session.manualProvider.has_value()) {
        req.manualCli = session.manualProvider;
    } else if (session.lastProvider.has_value()
               && eligible.contains(*session.lastProvider)
               && !AiModelRouter::isRateLimited(*session.lastProvider, nowMs)) {
        // Keep provider sticky within session for prompt cache efficiency unless user overrides
        req.lockedCli = session.lastProvider;
    }

    if (!session.manualModel.trimmed().isEmpty()) {
        req.manualModel = session.manualModel.trimmed();
    }
    if (session.manualEffort.has_value()) {
        req.manualEffort = session.manualEffort;
    }

    const RouteDecision decision = AiModelRouter::resolve(req, routerCfg, eligible, nowMs);

    RouteProposal prop;
    prop.complexity = cls.complexity;
    prop.tier = decision.resolvedTier;
    prop.provider = decision.cli;
    prop.model = decision.model;
    prop.effort = decision.effort;
    prop.userOverridden = session.manualProvider.has_value()
                          || !session.manualModel.trimmed().isEmpty()
                          || session.manualEffort.has_value();
    prop.fellBack = decision.fellBack;

    if (session.lastProvider.has_value() && *session.lastProvider != prop.provider) {
        prop.isHandoff = true;
        prop.previousProvider = session.lastProvider;
    }

    QStringList whyParts;
    whyParts << cls.reason;
    if (prop.userOverridden) {
        whyParts << QStringLiteral("user override");
    } else if (decision.cacheSticky) {
        whyParts << QStringLiteral("session cache sticky");
    } else if (decision.fellBack) {
        whyParts << QStringLiteral("rate-limit/availability fallback");
    }
    if (prop.isHandoff && prop.previousProvider.has_value()) {
        whyParts << QStringLiteral("handoff from %1").arg(cliLabel(*prop.previousProvider));
    }
    prop.reason = whyParts.join(QStringLiteral(" · "));
    return prop;
}

std::optional<CliAgent> ComplexityClassifier::chooseReviewer(CliAgent executor,
                                                             const HarnessConfig &harnessCfg,
                                                             const QList<CliAgent> &installedClis,
                                                             qint64 nowMs) {
    const QList<CliAgent> eligible = filterEligible(installedClis, harnessCfg);
    if (eligible.isEmpty()) return std::nullopt;

    // 1. Explicit preferred reviewer if installed, enabled, and not rate-limited
    if (harnessCfg.preferredReviewer.has_value()) {
        const CliAgent pref = *harnessCfg.preferredReviewer;
        if (eligible.contains(pref) && !AiModelRouter::isRateLimited(pref, nowMs)) {
            if (!harnessCfg.reviewUseDifferentProvider || pref != executor || eligible.size() == 1) {
                return pref;
            }
        }
    }

    // 2. Different provider than executor (not rate-limited)
    if (harnessCfg.reviewUseDifferentProvider) {
        for (CliAgent c : eligible) {
            if (c != executor && !AiModelRouter::isRateLimited(c, nowMs)) {
                return c;
            }
        }
    }

    // 3. Fallback to any non-rate-limited eligible provider
    for (CliAgent c : eligible) {
        if (!AiModelRouter::isRateLimited(c, nowMs)) {
            return c;
        }
    }

    return eligible.first();
}

std::optional<CliAgent> ComplexityClassifier::chooseFallbackProvider(CliAgent failed,
                                                                     const HarnessConfig &harnessCfg,
                                                                     const QList<CliAgent> &installedClis,
                                                                     qint64 nowMs) {
    const QList<CliAgent> eligible = filterEligible(installedClis, harnessCfg);
    for (CliAgent c : eligible) {
        if (c != failed && !AiModelRouter::isRateLimited(c, nowMs)) {
            return c;
        }
    }
    return std::nullopt;
}

} // namespace AiAgent
