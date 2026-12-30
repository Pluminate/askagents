// HarnessOrchestrator, the part that splits a request into steps and runs them.

#include "MemoryStore.h"
#include "SkillStore.h"
#include "HarnessOrchestrator.h"
#include "Images.h"
#include "ModelFacts.h"

#include <QDateTime>
#include <QDir>
#include <QProcess>
#include <QSettings>
#include <QTimer>

#include <algorithm>

namespace AiAgent {

namespace {

using Kind = PlanStep::Kind;
using State = PlanStep::State;

constexpr int kThinkMs = 5 * 60 * 1000; // for a plan; after that the request runs in one piece

QString git(const QString &cwd, const QStringList &args, bool *ok = nullptr) {
    QProcess p;
    p.setWorkingDirectory(cwd);
    p.start(QStringLiteral("git"), args);
    const bool done = p.waitForFinished(10000) && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
    if (p.state() != QProcess::NotRunning) {
        p.kill();
        p.waitForFinished(500);
    }
    if (ok) *ok = done;
    return done ? QString::fromUtf8(p.readAllStandardOutput()).trimmed() : QString();
}

// What git itself says about a commit or push step: the agent's word is not taken for it.
struct GitOutcome {
    bool ok = false;
    QString note;
};
GitOutcome gitOutcome(const QString &cwd, const QString &before, bool commit, bool push) {
    bool repo = false;
    const QString head = git(cwd, {"rev-parse", "HEAD"}, &repo);
    if (!repo) return {false, QStringLiteral("there is no commit in this folder")};
    const bool committed = head != before;
    if (commit && !committed && !git(cwd, {"status", "--porcelain"}).isEmpty()) {
        return {false, QStringLiteral("the changes are still uncommitted")};
    }
    if (push && git(cwd, {"branch", "-r", "--contains", "HEAD"}).isEmpty()) {
        return {false, committed ? QStringLiteral("committed, but not pushed") : QStringLiteral("not pushed")};
    }
    QString note = committed ? git(cwd, {"log", "-1", "--format=%h %s"}) : commit ? QStringLiteral("nothing to commit") : QString();
    if (push) note += (note.isEmpty() ? QString() : QStringLiteral(" · ")) + QStringLiteral("pushed");
    return {true, note};
}

QString agentName(const PlanStep &step) {
    if (!step.provider) return {};
    return cliLabel(*step.provider) + (step.model.isEmpty() ? QString() : QLatin1Char(' ') + step.model);
}

QString problems(qsizetype n) {
    return n == 1 ? QStringLiteral("1 problem") : QStringLiteral("%1 problems").arg(n);
}

} // namespace

void HarnessOrchestrator::setPlanSteps(bool on) {
    QSettings().setValue(QStringLiteral("ai/harness/planSteps"), on);
    reloadConfig();
}

const TaskPlan *HarnessOrchestrator::plan(const QString &sessionId) const {
    const auto it = m_plans.find(sessionId);
    return it == m_plans.end() || it->second.plan.steps.isEmpty() ? nullptr : &it->second.plan;
}

bool HarnessOrchestrator::isThinkingUpPlan(const QString &sessionId) const {
    const auto it = m_plans.find(sessionId);
    return it != m_plans.end() && it->second.plan.steps.isEmpty();
}

TimelineEvent HarnessOrchestrator::stepEvent(TimelineEventKind kind, const QString &title, const QString &body, int step) const {
    TimelineEvent ev;
    ev.id = generateShortId(QStringLiteral("st"));
    ev.timestampMs = QDateTime::currentMSecsSinceEpoch();
    ev.kind = kind;
    ev.title = title;
    ev.body = body;
    if (step >= 0) ev.meta[QStringLiteral("step")] = step;
    return ev;
}

void HarnessOrchestrator::planOrRun(const QString &sessionId, const QString &prompt, int contextChars) {
    auto *s = mutableSession(sessionId);
    if (!s) return;
    const QList<CliAgent> installed = AiRunner::detectInstalledClis();
    const QString request = s->pendingPrompt.isEmpty() ? prompt : s->pendingPrompt;
    // These two keep the Git step with /steps off: it checks the outcome and lets the agent run git.
    const bool bareGit = request == QLatin1String("commit") || request == QLatin1String("push");
    // A command runs as it is: not split into steps, and with nothing scouted ahead of it.
    if (m_slash.value(sessionId).first == prompt) return beginProposalOrRun(sessionId, prompt, contextChars);
    if (!m_planning || (!m_config.planSteps && !bareGit) || installed.isEmpty()) {
        return scoutTargetFilesIfNeeded(sessionId, prompt, contextChars);
    }

    PlanRun run;
    run.prompt = prompt;
    run.request = request;
    if (const auto plan = TaskPlan::fromWords(run.request)) {
        run.plan = *plan;
        m_plans[sessionId] = run;
        return proposePlan(sessionId);
    }
    if (!TaskPlan::worthPlanning(run.request)) return scoutTargetFilesIfNeeded(sessionId, prompt, contextChars);

    const RouterConfig router = AiModelRouter::loadConfig();
    RouteProposal route = ComplexityClassifier::proposeRoute(run.request, *s, m_config, router, installed, contextChars);
    if (!imagesIn(prompt).isEmpty()) ComplexityClassifier::preferSighted(route, *s, m_config, router, installed);
    m_plans[sessionId] = run;
    startExecution(sessionId, route, TaskPlan::planningPrompt(prompt), RunPhase::Plan);
    AiProcess *process = m_activeRuns.value(sessionId).process;
    if (!process) return;
    QTimer::singleShot(kThinkMs, process, [this, sessionId, process] {
        if (m_activeRuns.value(sessionId).process != process) return;
        const ActiveRun late = m_activeRuns.take(sessionId);
        process->disconnect(this);
        process->cancel();
        process->deleteLater();
        notifyRunningCount();
        planAnswered(sessionId, QString());
    });
}

void HarnessOrchestrator::planAnswered(const QString &sessionId, const QString &answer) {
    const auto it = m_plans.find(sessionId);
    auto *s = mutableSession(sessionId);
    if (it == m_plans.end() || !s) return;
    if (const auto plan = TaskPlan::fromAnswer(answer, it->second.request)) {
        it->second.plan = *plan;
        return proposePlan(sessionId);
    }
    // One piece of work after all, or no usable answer.
    const QString prompt = it->second.prompt;
    m_plans.erase(it);
    s->state = SessionRunState::Idle;
    beginProposalOrRun(sessionId, prompt, prompt.size());
}

std::optional<RouteProposal> HarnessOrchestrator::stepRoute(const HarnessSession &s, const PlanRun &run, const PlanStep &step,
                                                            const QList<CliAgent> &failed, bool *cheap) const {
    const QList<CliAgent> installed = AiRunner::detectInstalledClis();
    const bool git = step.kind == Kind::Git;
    const bool chosen = s.manualProvider || !s.manualModel.trimmed().isEmpty();
    const auto usable = [&](CliAgent c) {
        return installed.contains(c) && m_config.isProviderEnabled(c) && !AiModelRouter::isRateLimited(c) && !failed.contains(c)
            && !(git && c == CliAgent::Codex); // its sandbox keeps .git and the network out of reach
    };
    RouteProposal route;
    *cheap = false;
    if ((git || step.simple) && !chosen && failed.isEmpty()) {
        const BudgetProfile saver = HarnessConfig::loadBudget(QStringLiteral("saver"));
        for (const CliAgent c : saver.order) {
            if (!usable(c)) continue;
            *cheap = true;
            route.complexity = TaskComplexity::Trivial;
            route.tier = ModelTier::Fast;
            route.provider = c;
            route.model = saver.models.value(c);
            route.effort = c == CliAgent::Codex ? saver.effort : ReasoningEffort::Default;
            route.reason = QStringLiteral("simple step");
            return route;
        }
    }
    const RouterConfig router = AiModelRouter::loadConfig();
    route = ComplexityClassifier::proposeRoute(step.detail, s, m_config, router, installed);
    if (!imagesIn(run.prompt).isEmpty()) ComplexityClassifier::preferSighted(route, s, m_config, router, installed);
    if (chosen && failed.isEmpty()) return route;
    if (usable(route.provider)) return route;
    for (const CliAgent c : installed) {
        if (!usable(c)) continue;
        route.provider = c;
        route.model.clear();
        route.fellBack = true;
        return route;
    }
    return failed.isEmpty() ? std::optional(route) : std::nullopt;
}

void HarnessOrchestrator::proposePlan(const QString &sessionId) {
    auto *s = mutableSession(sessionId);
    PlanRun &run = m_plans[sessionId];
    if (!s) return;
    std::optional<RouteProposal> first;
    QStringList lines;
    for (int i = 0; i < run.plan.steps.size(); ++i) {
        PlanStep &step = run.plan.steps[i];
        QStringList about;
        if (step.kind != Kind::Review) { // the reviewer is chosen when it is due
            bool cheap = false;
            const auto route = stepRoute(*s, run, step, {}, &cheap);
            if (route) {
                step.provider = route->provider;
                step.model = route->model;
                if (!first) first = route;
                about << agentName(step);
            }
        }
        if (!run.plan.sequential() && !step.after.isEmpty()) {
            QStringList after;
            for (int n : std::as_const(step.after)) after << QString::number(n + 1);
            about << QStringLiteral("after ") + after.join(QStringLiteral(", "));
        }
        lines << QStringLiteral("%1. %2%3").arg(i + 1).arg(step.title, about.isEmpty() ? QString() : QStringLiteral(" — ") + about.join(QStringLiteral(" · ")));
    }

    const RouteProposal route = first.value_or(RouteProposal{});
    TimelineEvent ev;
    if (run.plan.steps.size() == 1) {
        ev = stepEvent(TimelineEventKind::RouteProposed, QStringLiteral("Orchestrator · simple task"), route.reason, -1);
        ev.provider = route.provider;
        ev.model = route.model;
        ev.meta[QStringLiteral("complexity")] = taskComplexityId(route.complexity);
    } else {
        ev = stepEvent(TimelineEventKind::SystemNotice,
                       QStringLiteral("Plan · %1 steps%2").arg(run.plan.steps.size())
                           .arg(run.plan.sequential() ? QStringLiteral(", one after the other") : QString()),
                       lines.join(QLatin1Char('\n')), -1);
        ev.meta[QStringLiteral("plan")] = run.plan.toJson();
    }
    s->pendingProposal = route;
    if (m_config.orchestratorMode == OrchestratorMode::Suggest) {
        s->state = SessionRunState::AwaitingRouteConfirm;
        appendEvent(*s, ev);
        persistSession(*s);
        emit routeProposed(sessionId, route);
        emit sessionUpdated(sessionId);
    } else {
        appendEvent(*s, ev);
        confirmRoute(sessionId, route);
    }
}

void HarnessOrchestrator::startPlan(const QString &sessionId) {
    auto *s = mutableSession(sessionId);
    PlanRun &run = m_plans[sessionId];
    if (!s || run.started) return;
    run.started = true;
    run.hold = holdSession(sessionId);
    if (!ensureWorktree(*s)) {
        m_plans.erase(sessionId);
        return;
    }
    if (m_config.freshHandoffContextTokens > 0 && s->lastContextTokens > m_config.freshHandoffContextTokens) {
        // As for a single run: starting over with a summary is cheaper than dragging this along.
        s->cliSessionIds.clear();
        s->cliLastSyncedTurnIndex.clear();
        s->lastContextTokens = 0;
    }
    SessionTurn turn;
    turn.id = generateShortId(QStringLiteral("t"));
    turn.timestampMs = QDateTime::currentMSecsSinceEpoch();
    turn.role = QStringLiteral("user");
    turn.text = run.prompt;
    s->turns.append(turn);
    run.writing = beginWriting(sessionId);
    run.dirty = dirtyFiles(s->effectiveCwd());
    s->state = SessionRunState::Running;
    persistSession(*s);
    emit sessionUpdated(sessionId);
    advancePlan(sessionId);
}

void HarnessOrchestrator::advancePlan(const QString &sessionId) {
    auto *s = mutableSession(sessionId);
    const auto it = m_plans.find(sessionId);
    if (!s || it == m_plans.end()) return;
    PlanRun &run = it->second;
    run.plan.holdBlocked();
    for (const int index : run.plan.ready()) {
        PlanStep &step = run.plan.steps[index];
        if (step.kind == Kind::Git && run.unchecked) {
            // What these steps changed is checked before it is committed, not after.
            run.unchecked = false;
            run.check = PlanRun::Check::BeforeCommit;
            run.unverified = false;
            s->openReviewFindings.clear();
            s->openVerifyRemaining.clear();
            if (startChecks(sessionId, true, TaskComplexity::High)) {
                run.hold.reset(); // settling is what says that they are over
                return;
            }
            run.check = PlanRun::Check::None;
        }
        if (step.kind == Kind::Review) {
            step.state = State::Running;
            step.startedMs = QDateTime::currentMSecsSinceEpoch();
            run.check = PlanRun::Check::Step;
            run.checkStep = index;
            s->openReviewFindings.clear();
            TimelineEvent ev = stepEvent(TimelineEventKind::SystemNotice,
                                         QStringLiteral("Step %1 of %2 · %3").arg(index + 1).arg(run.plan.steps.size()).arg(step.title), {}, index);
            ev.meta[QStringLiteral("starts")] = true;
            appendEvent(*s, ev);
            runReviewNow(sessionId);
            if (const auto active = m_activeRuns.constFind(sessionId); active != m_activeRuns.cend()) {
                step.provider = active->route.provider;
                step.model = active->route.model;
            }
            run.hold.reset();
            return;
        }
        startStep(sessionId, index, {});
        if (!m_plans.count(sessionId)) return;
    }
    if (run.runs.isEmpty() && run.plan.count(State::Waiting) == 0) finishPlan(sessionId);
    else if (run.runs.isEmpty() && run.plan.ready().isEmpty()) finishPlan(sessionId); // nothing can move: never wait forever
}

QString HarnessOrchestrator::stepPrompt(const PlanRun &run, int index, bool cheap, bool resumed, const StepRun &before) const {
    const QList<PlanStep> &steps = run.plan.steps;
    const PlanStep &step = steps[index];
    QStringList parts;
    if (steps.size() > 1) {
        // A small model needs no attachments for a commit, nor one that has seen them.
        parts << QStringLiteral("<whole_request>\n%1\n</whole_request>").arg(cheap || resumed ? run.request : run.prompt);
        QStringList list;
        for (int i = 0; i < steps.size(); ++i) {
            const char *state = i == index ? "your step" : steps[i].state == State::Done ? "done"
                : steps[i].state == State::Running ? "being done by another agent right now" : "comes later or separately";
            list << QStringLiteral("%1. %2 (%3)").arg(i + 1).arg(steps[i].title, QLatin1String(state));
            if (i != index && steps[i].state == State::Running && !steps[i].files.isEmpty()) {
                list.last() += QStringLiteral(" — leave its files alone: ") + steps[i].files.join(QStringLiteral(", "));
            }
        }
        parts << QStringLiteral("The request was split into steps:\n") + list.join(QLatin1Char('\n'));
        for (const int needed : step.after) {
            if (!steps[needed].result.isEmpty()) {
                parts << QStringLiteral("<result_of_step_%1>\n%2\n</result_of_step_%1>").arg(needed + 1).arg(steps[needed].result.left(3000));
            }
        }
    }
    if (step.kind == Kind::Git) {
        const bool commit = TaskPlan::asksToCommit(run.request), push = TaskPlan::asksToPush(run.request);
        QString what = QStringLiteral("Your task: ");
        if (commit) {
            what += QStringLiteral("commit the uncommitted changes. Read the diff first, and write the message in the style of the recent commits. "
                                   "Leave out secrets, build output and other files that do not belong in the repository. ");
            if (!run.changed.isEmpty()) {
                what += QStringLiteral("This request changed: %1. Other uncommitted files were there before; leave them out unless the request means them. ")
                            .arg(run.changed.join(QStringLiteral(", ")));
            }
        }
        what += push ? QStringLiteral("%1ush the current branch, with --set-upstream if it has none. ").arg(commit ? QStringLiteral("Then p") : QStringLiteral("P"))
                     : QStringLiteral("Do not push. ");
        what += QStringLiteral("The request: %1\n"
                               "Use the git identity as configured, and add no line crediting an AI. Change no file, never force-push, amend, rebase or skip "
                               "hooks. If git refuses, stop and say why. Answer in one or two sentences.").arg(run.request);
        parts << what;
    } else {
        QString what = QStringLiteral("Do only step %1: %2\n").arg(index + 1).arg(step.detail);
        if (!step.files.isEmpty()) what += QStringLiteral("It is expected to touch: %1.\n").arg(step.files.join(QStringLiteral(", ")));
        what += QStringLiteral("The other steps are taken care of. Do not commit or push. End with a short summary: what you did, "
                               "and names or paths that later steps need.");
        parts << what;
    }
    if (!before.trouble.isEmpty()) {
        parts << QStringLiteral("Another agent tried this and did not finish: %1\nCheck what is already done before you continue.").arg(before.trouble.left(1000));
    }
    return parts.join(QStringLiteral("\n\n"));
}

void HarnessOrchestrator::startStep(const QString &sessionId, int index, const StepRun &before) {
    auto *s = mutableSession(sessionId);
    const auto it = m_plans.find(sessionId);
    if (!s || it == m_plans.end()) return;
    PlanRun &plan = it->second;
    PlanStep &step = plan.plan.steps[index];
    const QString cwd = s->effectiveCwd().isEmpty() ? QDir::currentPath() : s->effectiveCwd();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();

    StepRun work;
    work.failed = before.failed;
    work.headBefore = before.headBefore;
    const auto route = stepRoute(*s, plan, step, before.failed, &work.cheap);
    if (!route) return; // the caller has made sure there is one
    if (step.kind == Kind::Git && before.failed.isEmpty()) work.headBefore = git(cwd, {"rev-parse", "HEAD"});
    if (!work.cheap && !plan.main) plan.main = route->provider;
    work.live = plan.plan.sequential();
    work.native = work.live && !work.cheap;

    step.state = State::Running;
    step.provider = route->provider;
    step.model = route->model;
    step.activity.clear();
    if (!step.startedMs) step.startedMs = now;

    // The user's turn is in there already, and goes with the prompt instead.
    HarnessSession view = *s;
    if (!view.turns.isEmpty()) view.turns.removeLast();
    if (!work.native) view.cliSessionIds.clear();
    AiRunOptions opts;
    opts.cliSessionId = view.cliSessionIds.value(route->provider);
    const bool resumed = !opts.cliSessionId.isEmpty() && plan.conversations.contains(opts.cliSessionId);
    QString prompt = stepPrompt(plan, index, work.cheap, resumed, before);
    if (!imagesIn(prompt).isEmpty() && !modelSeesImages(route->provider, route->model)) prompt = withImagesRead(prompt, nullptr);
    const QString packet = ContextPacketBuilder::buildForProvider(view, route->provider, QString());
    const QString preamble = InstructionComposer::composePreamble(m_config, s->activePresetIds, !s->worktreePath.isEmpty(),
                                                                  MemoryStore(s->projectPath).promptText(),
                                                                  SkillStore(s->projectPath).promptText());
    opts.prompt = InstructionComposer::assemblePrompt(prompt, preamble, packet) + dictationNote(sessionId);
    opts.cwd = cwd;
    opts.model = route->model;
    opts.reasoningEffort = route->effort;
    if (route->provider == CliAgent::OpenCode && !route->model.isEmpty()
        && !openCodeTakesEffort(route->model, route->effort, s->manualEffort.has_value())) {
        opts.reasoningEffort = ReasoningEffort::Default;
    }
    opts.showThinking = m_config.showReasoning && work.live;
    opts.permissionMode = step.kind == Kind::Look
        ? PermissionMode::ReadOnly
        : permissionModeFromString(QSettings().value("ai/permissionMode", "autoEdit").toString());
    if (step.kind == Kind::Git) { // asked for by the user, and Claude may not run commands otherwise
        for (const char *command : {"status", "diff", "log", "show", "branch", "rev-parse", "remote", "add", "commit", "push"}) {
            opts.allowedTools << QStringLiteral("Bash(git %1:*)").arg(QLatin1String(command));
        }
        if (plan.request.contains(QLatin1String("pull request"), Qt::CaseInsensitive) || plan.request.contains(QLatin1String(" pr"), Qt::CaseInsensitive)) {
            opts.allowedTools << QStringLiteral("Bash(gh pr:*)");
        }
    }

    // A step that only looks has nothing to ask for: a write is refused, not offered.
    opts.canAsk = m_canAsk && route->provider == CliAgent::Claude && step.kind != Kind::Look;
    auto *proc = new AiProcess(this);
    watchAsks(proc, sessionId);
    work.run.process = proc;
    work.run.phase = RunPhase::Execute;
    work.run.route = *route;
    work.run.userPrompt = prompt;
    work.run.startedMs = now;
    work.run.promptChars = opts.prompt.size();
    work.run.preambleChars = preamble.size();
    work.run.packetChars = packet.size();
    work.run.freshCliSession = opts.cliSessionId.isEmpty();
    const bool live = work.live, native = work.native;
    plan.runs.insert(index, work);
    s->pendingProposal = *route;
    s->state = SessionRunState::Running;

    if (live && plan.plan.steps.size() > 1 && before.failed.isEmpty()) {
        TimelineEvent ev = stepEvent(TimelineEventKind::SystemNotice,
                                     QStringLiteral("Step %1 of %2 · %3").arg(index + 1).arg(plan.plan.steps.size()).arg(step.title),
                                     agentName(step), index);
        ev.provider = route->provider;
        ev.meta[QStringLiteral("starts")] = true;
        appendEvent(*s, ev);
    }

    // Nothing arrives here once the step is over or stopped: it is disconnected then.
    const auto mine = [this, sessionId, index, proc]() -> StepRun * {
        const auto plan = m_plans.find(sessionId);
        if (plan == m_plans.end()) return nullptr;
        const auto run = plan->second.runs.find(index);
        return run != plan->second.runs.end() && run->run.process == proc ? &*run : nullptr;
    };
    connect(proc, &AiProcess::textDelta, this, [this, sessionId, mine, live](const QString &delta) {
        StepRun *w = mine();
        if (!w) return;
        w->run.textAccum += delta;
        if (live) emit liveTextDelta(sessionId, delta);
    });
    connect(proc, &AiProcess::reasoningDelta, this, [this, sessionId, mine, live](const QString &delta) {
        StepRun *w = mine();
        if (!w) return;
        w->run.reasoningAccum += delta;
        if (live) emit liveReasoningDelta(sessionId, delta);
    });
    connect(proc, &AiProcess::toolUsed, this, [this, sessionId, index, mine, live](const QString &tool, const QString &detail, const QString &display) {
        StepRun *w = mine();
        auto *session = mutableSession(sessionId);
        if (!w || !session) return;
        noteTool(*session, w->run, tool, detail, display, index, !live);
        m_plans[sessionId].plan.steps[index].activity = tool + QLatin1Char('\n') + detail;
    });
    connect(proc, &AiProcess::sessionCaptured, this, [this, sessionId, mine, native](const QString &id, const QString &model) {
        StepRun *w = mine();
        auto *session = mutableSession(sessionId);
        if (!w || !session) return;
        w->run.reportedModel = model;
        if (!native) return;
        session->cliSessionIds[w->run.route.provider] = id;
        m_plans[sessionId].conversations << id;
    });
    connect(proc, &AiProcess::rateLimited, this, [this, sessionId, mine](const QString &detail, qint64 resetsAt) {
        StepRun *w = mine();
        if (auto *session = mutableSession(sessionId); w && session) noteRateLimit(*session, w->run, detail, resetsAt);
    });
    connect(proc, &AiProcess::permissionDenied, this, [this, sessionId, mine](const QString &tool, const QString &detail) {
        StepRun *w = mine();
        if (auto *session = mutableSession(sessionId); w && session) noteDenied(*session, w->run, tool, detail);
    });
    connect(proc, &AiProcess::finished, this, [this, sessionId, index, mine](const QString &result, bool isError, const AiUsage &usage) {
        if (mine()) stepFinished(sessionId, index, result, isError, usage);
    });

    persistSession(*s);
    notifyRunningCount();
    emit sessionUpdated(sessionId);
    proc->start(route->provider, opts);
}

void HarnessOrchestrator::stepFinished(const QString &sessionId, int index, const QString &resultText, bool isError, const AiUsage &usage) {
    auto *s = mutableSession(sessionId);
    PlanRun &plan = m_plans[sessionId];
    StepRun work = plan.runs.take(index);
    PlanStep &step = plan.plan.steps[index];
    const bool refused = work.run.process->saidNo();
    work.run.process->disconnect(this);
    work.run.process->deleteLater();
    if (!s) return;
    const CliAgent agent = work.run.route.provider;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    s->updatedMs = now;
    recordRun(*s, QStringLiteral("execute"), work.run, usage, isError);
    const QString text = !work.run.textAccum.trimmed().isEmpty() ? work.run.textAccum.trimmed() : resultText.trimmed();
    plan.tools << work.run.toolsUsed;
    plan.edited << work.run.filesEdited;
    for (const QString &file : std::as_const(work.run.filesTouched)) {
        if (!plan.files.contains(file)) plan.files << file;
    }

    bool failed = isError;
    QString trouble = isError ? (!resultText.trimmed().isEmpty() ? resultText.trimmed() : text) : QString();
    if (step.kind == Kind::Git) {
        const GitOutcome outcome = gitOutcome(s->effectiveCwd(), work.headBefore, TaskPlan::asksToCommit(plan.request), TaskPlan::asksToPush(plan.request));
        failed = !outcome.ok; // whatever the agent reported
        step.note = outcome.note;
        if (failed) trouble = outcome.note + (text.isEmpty() ? QString() : QStringLiteral(". It said: ") + text);
        else plan.dirty = dirtyFiles(s->effectiveCwd());
    }

    if (failed) {
        const bool unavailable = work.run.rateLimitedTriggered || isProviderUnavailableError(resultText);
        if (unavailable && !work.run.rateLimitedTriggered) {
            AiModelRouter::recordRateLimit(agent, now + 30LL * 60 * 1000);
            emit providerStatusChanged();
        }
        StepRun again = work;
        again.failed << agent;
        again.trouble = trouble;
        bool cheap = false;
        const auto next = !refused && (work.cheap || unavailable) ? stepRoute(*s, plan, step, again.failed, &cheap) : std::nullopt;
        if (next) {
            TimelineEvent ev = stepEvent(TimelineEventKind::SystemNotice,
                                         QStringLiteral("%1 could not do step %2 · trying %3").arg(cliLabel(agent)).arg(index + 1).arg(cliLabel(next->provider)),
                                         trouble.left(600), index);
            ev.provider = next->provider;
            appendEvent(*s, ev);
            startStep(sessionId, index, again);
            return;
        }
        step.state = State::Failed;
        step.endedMs = now;
        if (step.note.isEmpty()) step.note = trouble.section(QLatin1Char('\n'), 0, 0).left(80);
        TimelineEvent ev = stepEvent(TimelineEventKind::Error,
                                     plan.plan.steps.size() > 1 ? QStringLiteral("Step %1 failed · %2").arg(index + 1).arg(step.title)
                                                                : QStringLiteral("%1 failed").arg(step.title),
                                     trouble.isEmpty() ? QStringLiteral("The CLI process exited with an error.") : trouble, index);
        ev.provider = agent;
        appendEvent(*s, ev);
    } else {
        step.state = State::Done;
        step.endedMs = now;
        step.result = text;
        if (!text.isEmpty()) {
            TimelineEvent ev = stepEvent(TimelineEventKind::AssistantText,
                                         plan.plan.steps.size() > 1
                                             ? QStringLiteral("Step %1 of %2 · %3").arg(index + 1).arg(plan.plan.steps.size()).arg(step.title)
                                             : cliLabel(agent),
                                         text, index);
            ev.provider = agent;
            ev.model = work.run.route.model;
            if (!work.live) ev.meta[QStringLiteral("whole")] = true;
            appendEvent(*s, ev);
        }
        if (work.native) {
            s->cliLastSyncedTurnIndex[agent] = int(s->turns.size()) - 1;
            if (usage.contextTokens > 0) s->lastContextTokens = usage.contextTokens;
            if (m_config.freshHandoffContextTokens > 0 && s->lastContextTokens > m_config.freshHandoffContextTokens) {
                s->cliSessionIds.remove(agent);
                s->lastContextTokens = 0;
            }
        }
    }

    // Once nobody is writing any more: steps side by side cannot be told apart by what git sees.
    if (plan.runs.isEmpty() && step.kind != Kind::Git) {
        ActiveRun all;
        all.route = work.run.route;
        all.toolsUsed = plan.tools;
        all.filesTouched = {}; // the snapshot tells; a file an agent only read must not count
        all.preRunDirtyStatus = plan.dirty;
        all.filesEdited = std::exchange(plan.edited, {});
        for (const QString &file : recordChanges(*s, all)) {
            if (!plan.changed.contains(file)) plan.changed << file;
            plan.unchecked = true;
        }
        // The next changes start from here, but whoever is writing now is still at it.
        if (plan.writing) {
            QFile::remove(plan.writing->shared);
            noteOtherWriters(*plan.writing);
        }
        plan.dirty = dirtyFiles(s->effectiveCwd());
    }
    persistSession(*s);
    notifyRunningCount();
    emit sessionUpdated(sessionId);
    advancePlan(sessionId);
}

QString HarnessOrchestrator::checkObjective(const HarnessSession &s) const {
    const QString request = !s.pendingPrompt.isEmpty() ? s.pendingPrompt : s.title;
    const auto it = m_plans.find(s.id);
    if (it == m_plans.end()) return request;
    if (it->second.check == PlanRun::Check::Step) {
        return QStringLiteral("Go over the uncommitted changes in this repository; there is no other specification. They were asked for with: “%1”").arg(request);
    }
    return request + QStringLiteral("\n(Committing and pushing come after this check: do not report them as missing.)");
}

// The review or verification that the plan waited for is over.
void HarnessOrchestrator::checksDone(const QString &sessionId) {
    auto *s = mutableSession(sessionId);
    PlanRun &run = m_plans[sessionId];
    if (!s) return;
    run.hold = holdSession(sessionId);
    const auto check = std::exchange(run.check, PlanRun::Check::None);
    const bool broken = s->state == SessionRunState::Error;
    const QStringList found = s->openReviewFindings + (check == PlanRun::Check::BeforeCommit ? s->openVerifyRemaining : QStringList());

    bool fixFollows = false;
    if (check == PlanRun::Check::Step) {
        PlanStep &step = run.plan.steps[run.checkStep];
        step.state = broken ? State::Failed : State::Done;
        step.endedMs = QDateTime::currentMSecsSinceEpoch();
        step.note = broken ? QStringLiteral("the review could not be completed") : found.isEmpty() ? QStringLiteral("no problems") : problems(found.size());
        step.result = found.isEmpty() ? QStringLiteral("The review found no problems.") : QStringLiteral("The review found:\n- ") + found.join(QStringLiteral("\n- "));
        for (int i = run.checkStep + 1; i < run.plan.steps.size(); ++i) {
            const PlanStep &later = run.plan.steps[i];
            if (later.kind == Kind::Git) break;
            fixFollows |= later.kind == Kind::Edit;
        }
    }
    const bool unverified = check == PlanRun::Check::BeforeCommit && run.unverified;
    if ((broken || unverified || !found.isEmpty()) && !fixFollows) {
        const QString why = broken ? QStringLiteral("could not be completed")
            : !found.isEmpty()     ? QStringLiteral("found %1").arg(problems(found.size()))
                                   : QStringLiteral("could not confirm everything");
        for (PlanStep &step : run.plan.steps) {
            if (step.kind != Kind::Git || step.state != State::Waiting) continue;
            step.state = State::Held;
            step.note = QStringLiteral("held: the check ") + why;
            appendEvent(*s, stepEvent(TimelineEventKind::SystemNotice, QStringLiteral("Not done: %1").arg(step.title),
                                      QStringLiteral("The check before it %1. Say %2“%3 anyway”.")
                                          .arg(why, found.isEmpty() ? QString() : QStringLiteral("“fix them, then %1”, or ").arg(step.title.toLower()),
                                               step.title.toLower()), int(&step - run.plan.steps.data())));
        }
    }
    s->state = SessionRunState::Running;
    emit sessionUpdated(sessionId);
    advancePlan(sessionId);
}

void HarnessOrchestrator::recordPlanTurn(HarnessSession &s, const PlanRun &run) {
    QStringList text;
    for (int i = 0; i < run.plan.steps.size(); ++i) {
        const PlanStep &step = run.plan.steps[i];
        static const char *states[] = {"not started", "interrupted", "done", "failed", "not done"};
        QString line = run.plan.steps.size() == 1 ? QString()
            : QStringLiteral("Step %1, %2: %3").arg(i + 1).arg(QLatin1String(states[int(step.state)]), step.title);
        if (!step.note.isEmpty()) line += QStringLiteral(" (%1)").arg(step.note);
        if (!step.result.isEmpty()) line += (line.isEmpty() ? QString() : QStringLiteral("\n")) + step.result.left(2000);
        text << line;
    }
    SessionTurn turn;
    turn.id = generateShortId(QStringLiteral("t"));
    turn.timestampMs = QDateTime::currentMSecsSinceEpoch();
    turn.role = QStringLiteral("assistant");
    turn.provider = run.main ? run.main : run.plan.steps.first().provider;
    turn.text = text.join(QStringLiteral("\n\n"));
    turn.toolsSummary = run.tools;
    turn.filesTouched = run.files;
    s.turns.append(turn);
    if (run.main) s.lastProvider = run.main; // not the cheap one: the next prompt would stay with it
    s.estimatedContextTokens = ContextPacketBuilder::estimateContextTokens(s);
}

void HarnessOrchestrator::finishPlan(const QString &sessionId) {
    auto *s = mutableSession(sessionId);
    const auto it = m_plans.find(sessionId);
    if (!s || it == m_plans.end()) return;
    const PlanRun run = std::move(it->second); // its hold lasts until the end of this
    m_plans.erase(it);
    recordPlanTurn(*s, run);
    if (run.plan.steps.size() > 1) {
        QStringList lines;
        for (const PlanStep &step : run.plan.steps) {
            static const char *marks[] = {"○", "○", "✓", "✗", "–"};
            lines << QStringLiteral("%1 %2%3").arg(QString::fromUtf8(marks[int(step.state)]), step.title,
                                                   step.note.isEmpty() ? QString() : QStringLiteral(" — ") + step.note);
        }
        if (TaskPlan::mentionsCommitting(run.request) && !TaskPlan::asksToCommit(run.request) && !TaskPlan::asksToPush(run.request)) {
            lines << QStringLiteral("Nothing was committed. If you want that, say “commit”."); // it was not clear
        }
        TimelineEvent ev = stepEvent(TimelineEventKind::SystemNotice,
                                     QStringLiteral("%1 of %2 steps done").arg(run.plan.count(State::Done)).arg(run.plan.steps.size()),
                                     lines.join(QLatin1Char('\n')), -1);
        ev.meta[QStringLiteral("plan")] = run.plan.toJson();
        ev.meta[QStringLiteral("over")] = true;
        appendEvent(*s, ev);
    }
    s->updatedMs = QDateTime::currentMSecsSinceEpoch();
    s->hasUnread = true;
    s->state = run.plan.count(State::Failed) > 0 ? SessionRunState::Error : SessionRunState::Completed;
    if (s->state == SessionRunState::Completed && run.unchecked && startChecks(sessionId, true, TaskComplexity::High)) return;
    persistSession(*s);
    emit sessionUpdated(sessionId);
}

bool HarnessOrchestrator::stopPlan(const QString &sessionId) {
    const auto it = m_plans.find(sessionId);
    if (it == m_plans.end()) return false;
    const PlanRun run = std::move(it->second);
    m_plans.erase(it); // first, so that nothing that follows can start another step
    for (const StepRun &work : run.runs) {
        work.run.process->disconnect(this);
        work.run.process->cancel();
        work.run.process->deleteLater();
    }
    if (!run.started) return !run.plan.steps.isEmpty() || !run.runs.isEmpty();
    if (auto *s = mutableSession(sessionId)) recordPlanTurn(*s, run);
    return true;
}

} // namespace AiAgent
