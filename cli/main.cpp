// pluminate-harness: the AI harness from a terminal. It drives the same engine as the IDE and
// shares its settings and sessions, which is why it takes the IDE's application names.

#include "harness/HarnessOrchestrator.h"
#include "harness/HarnessSessionStore.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QSettings>
#include <QSocketNotifier>
#include <QTimer>

#include <cerrno>
#include <csignal>
#include <memory>
#include <poll.h>
#include <cstdio>
#include <iostream>
#include <string>
#include <unistd.h>

#ifdef PL_HAVE_LIBEDIT
#include <cstdlib>
#include <editline/readline.h>
#endif

using namespace AiAgent;

namespace {

// Exit codes, part of the command's interface.
enum Exit { Ok = 0, Failed = 1, Usage = 2, Busy = 3, Unresolved = 4, Interrupted = 130 };

int signalPipe[2] = {-1, -1};

void onSignal(int sig) {
    const char byte = static_cast<char>(sig);
    [[maybe_unused]] const auto n = ::write(signalPipe[1], &byte, 1);
}

void out(const QString &text) {
    std::fputs(text.toUtf8().constData(), stdout);
    std::fflush(stdout);
}

void err(const QString &text) {
    std::fputs((text + QLatin1Char('\n')).toUtf8().constData(), stderr);
}

void json(const QString &type, QJsonObject fields) {
    fields.insert(QStringLiteral("type"), type);
    out(QString::fromUtf8(QJsonDocument(fields).toJson(QJsonDocument::Compact)) + QLatin1Char('\n'));
}

QString canonical(const QString &path) {
    const QString real = QFileInfo(path).canonicalFilePath();
    return real.isEmpty() ? QDir::cleanPath(QFileInfo(path).absoluteFilePath()) : real;
}

int listSessions(const QString &dir, bool all, bool asJson) {
    // Straight from the store: opening a project would migrate and tidy its sessions.
    const HarnessSessionStore store;
    for (const SessionSummary &s : store.listAllSessions()) {
        if (!all && canonical(s.projectPath) != dir) continue;
        const QString state = store.isSessionLocked(s.id) ? QStringLiteral("running") : sessionRunStateId(s.state);
        if (asJson) {
            QJsonObject o = s.toJson();
            o[QStringLiteral("state")] = state;
            json(QStringLiteral("session"), o);
        } else {
            out(QStringLiteral("%1  %2  %3 turns  %4%5\n")
                    .arg(s.id, state.leftJustified(11))
                    .arg(s.turnCount, 3)
                    .arg(s.title, all ? QStringLiteral("  (%1)").arg(s.projectPath) : QString()));
        }
    }
    return Ok;
}

struct Request {
    QString dir;
    QString sessionId; // empty = new
    QString prompt;    // chat: the first prompt, if any
    std::optional<CliAgent> cli;
    QString model;
    std::optional<ReasoningEffort> effort;
    bool chat = false;
    bool review = false;
    bool verify = false;
    bool yes = false;
    bool json = false;
};

// Prompts and answers from stdin, without blocking the event loop the harness runs on.
// Polled because the macOS event dispatcher does not watch files and /dev/null.
class Input : public QObject {
public:
    std::function<void(const QString &)> onText;
    std::function<void()> onClosed;

    Input() {
        m_timer.setInterval(30);
        connect(&m_timer, &QTimer::timeout, this, [this] { poll(); });
    }
    void start() { m_timer.start(); }

    // Shows a prompt at a terminal. Lines are only read while one is shown, so
    // what is typed during a run waits for the next prompt.
    void ask(const QByteArray &prompt, bool remember = true) {
#ifdef PL_HAVE_LIBEDIT
        if (::isatty(STDIN_FILENO)) {
            cancel();
            s_editing = this;
            m_prompt = prompt;
            m_remember = remember;
            rl_outstream = stderr;
            rl_callback_handler_install(m_prompt.data(), &Input::edited);
            return;
        }
#endif
        Q_UNUSED(remember);
        std::fputs(prompt.constData(), stderr);
        std::fflush(stderr);
    }

    // Puts the terminal back as it was.
    void cancel() {
#ifdef PL_HAVE_LIBEDIT
        if (s_editing) rl_callback_handler_remove();
        s_editing = nullptr;
#endif
    }

private:
    static bool readable(int waitMs) {
        pollfd fd{STDIN_FILENO, POLLIN, 0};
        return ::poll(&fd, 1, waitMs) > 0;
    }

    void poll() {
        const bool tty = ::isatty(STDIN_FILENO);
#ifdef PL_HAVE_LIBEDIT
        if (tty) {
            edit();
            return;
        }
#endif
        if (!readable(0)) return;
        bool closed = false;
        do {
            char chunk[4096];
            const auto n = ::read(STDIN_FILENO, chunk, sizeof chunk);
            if (n <= 0) {
                closed = n == 0 || errno != EINTR;
                break;
            }
            m_buffer.append(chunk, n);
            // A terminal hands over a paste line by line; wait briefly to keep it one prompt.
        } while (readable(tty ? 30 : 0));
        if (closed) m_timer.stop();

        QStringList texts;
        const int end = tty ? m_buffer.lastIndexOf('\n') : -1;
        if (tty && end >= 0) {
            texts << QString::fromUtf8(m_buffer.left(end));
            m_buffer.remove(0, end + 1);
        }
        for (int i; !tty && (i = m_buffer.indexOf('\n')) >= 0; m_buffer.remove(0, i + 1)) {
            texts << QString::fromUtf8(m_buffer.left(i));
        }
        if (closed && !m_buffer.isEmpty()) texts << QString::fromUtf8(std::exchange(m_buffer, {}));
        for (const QString &text : texts) onText(text);
        if (closed) onClosed();
    }

#ifdef PL_HAVE_LIBEDIT
    static void edited(char *line) {
        Input *self = s_editing;
        if (!line) {
            self->m_ended = true;
        } else {
            if (*line && self->m_remember) add_history(line);
            self->m_pasted << QString::fromUtf8(line);
            std::free(line);
        }
        // More of a paste may follow; otherwise the prompt is done with.
        if (self->m_ended || !readable(30)) self->cancel();
    }

    void edit() {
        while (s_editing && readable(0)) rl_callback_read_char();
        if (!s_editing && !m_pasted.isEmpty()) onText(std::exchange(m_pasted, {}).join(QLatin1Char('\n')));
        if (m_ended) {
            m_timer.stop();
            m_ended = false;
            onClosed();
        }
    }

    static inline Input *s_editing = nullptr;
    QByteArray m_prompt;
    QStringList m_pasted;
    bool m_ended = false;
    bool m_remember = true;
#endif
    QTimer m_timer;
    QByteArray m_buffer;
};

// One prompt (run, -p) or a conversation (chat), in one or more sessions.
class Terminal : public QObject {
public:
    Terminal(QCoreApplication &app, const Request &req)
        : m_app(app), m_req(req), m_interactive(::isatty(STDIN_FILENO) && ::isatty(STDERR_FILENO)) {}

    int run() {
        // Blank sessions that exist already belong to whoever opened them (an IDE tab, say).
        for (const SessionSummary &s : HarnessSessionStore().listAllSessions()) m_existing.insert(s.id);
        open();
        for (const QString &id : m_orch->openTabIds()) {
            if (!m_existing.contains(id)) m_mine.insert(id);
        }

        if (!m_req.sessionId.isEmpty()) {
            const int code = resume(m_req.sessionId);
            if (code != Ok) return code;
        }
        if (m_orch->config().orchestratorMode == OrchestratorMode::Suggest && !m_req.yes && !m_interactive) {
            err(QStringLiteral("The harness asks before running a route. Pass --yes when there is no terminal."));
            cleanUp();
            return Usage;
        }

        // Agents run in their own process group, so Ctrl-C reaches only us: stop them ourselves.
        QSocketNotifier signals_(signalPipe[0], QSocketNotifier::Read);
        connect(&signals_, &QSocketNotifier::activated, this, [this] {
            char sig = 0;
            if (::read(signalPipe[0], &sig, 1) == 1) interrupted(sig);
        });

        m_input.onText = [this](const QString &text) { received(text); };
        m_input.onClosed = [this] {
            m_closed = true;
            if (m_state == State::Asking) answer(QStringLiteral("n"));
            else if (m_state == State::Idle && m_queue.isEmpty()) quit(m_lastCode);
        };
        if (m_req.chat || (m_interactive && !m_req.yes)) m_input.start();

        QTimer::singleShot(0, this, [this] {
            if (m_req.chat && m_interactive && !m_req.json) {
                err(QStringLiteral("pluminate-harness · %1\n/help for commands, Ctrl-C stops a run, Ctrl-D leaves.").arg(m_req.dir));
            }
            if (!m_req.chat || !m_req.prompt.isEmpty()) submit(m_req.prompt);
            else askForPrompt();
        });
        m_app.exec();
        m_input.cancel();
        cleanUp();
        return m_code;
    }

private:
    enum class State { Idle, Running, Asking };

    void open() {
        m_orch = std::make_unique<HarnessOrchestrator>();
        connectOrchestrator();
        m_orch->setProjectPath(m_req.dir);
    }

    int resume(const QString &id) {
        const auto stored = HarnessSessionStore().loadSession(id);
        if (!stored) {
            err(QStringLiteral("No session '%1'. See: pluminate-harness sessions --all").arg(id));
            cleanUp();
            return Usage;
        }
        if (canonical(stored->projectPath) != m_req.dir) {
            err(QStringLiteral("Session '%1' belongs to %2; run it there or pass -C.").arg(id, stored->projectPath));
            cleanUp();
            return Usage;
        }
        if (HarnessSessionStore().isSessionLocked(id)) {
            err(QStringLiteral("Session '%1' is running in another process.").arg(id));
            cleanUp();
            return Busy;
        }
        m_orch->openSession(id);
        use(id);
        return Ok;
    }

    void use(const QString &id) {
        m_sid = id;
        if (m_req.cli || !m_req.model.isEmpty() || m_req.effort) {
            m_orch->setSessionManualOverride(id, m_req.cli, m_req.model, m_req.effort);
        }
        if (m_req.review) m_orch->setSessionReviewEnabled(id, true);
        if (m_req.verify) m_orch->setSessionVerifyEnabled(id, true);
        if (m_req.json) json(QStringLiteral("session"), {{QStringLiteral("id"), id}});
    }

    // Created on the first prompt, so leaving at once leaves nothing behind.
    void newSession() {
        QString id;
        // Opening a project with no tabs creates a blank session; use it rather than add another.
        for (const QString &tab : m_orch->openTabIds()) {
            const HarnessSession *s = m_orch->session(tab);
            if (s && m_mine.contains(tab) && s->turns.isEmpty() && s->timeline.isEmpty()) id = tab;
        }
        if (id.isEmpty()) {
            id = m_orch->createSession();
            m_mine.insert(id);
        }
        use(id);
    }

    void askForPrompt() {
        if (!m_interactive) return;
        std::fputs("\n", stderr);
        m_input.ask("> ");
    }

    void received(const QString &text) {
        if (m_state == State::Asking) answer(text);
        else if (m_state == State::Running) m_queue << text;
        else handle(text);
    }

    void handle(const QString &text) {
        const QString line = text.trimmed();
        if (line == QLatin1String("/exit") || line == QLatin1String("/quit")) {
            quit(m_lastCode);
        } else if (line == QLatin1String("/help")) {
            err(QStringLiteral("/new   start another session\n/exit  leave"));
            next();
        } else if (line == QLatin1String("/new")) {
            m_sid.clear();
            err(QStringLiteral("The next prompt starts a new session."));
            next();
        } else if (line.isEmpty()) {
            next();
        } else {
            submit(line);
        }
    }

    // What to do once nothing is running.
    void next() {
        if (!m_queue.isEmpty()) {
            // From the event loop, so a long piped script does not recurse.
            QTimer::singleShot(0, this, [this] {
                if (m_state == State::Idle && !m_queue.isEmpty()) handle(m_queue.takeFirst());
            });
        } else if (m_closed) {
            quit(m_lastCode);
        } else {
            askForPrompt();
        }
    }

    void submit(const QString &prompt) {
        if (m_sid.isEmpty()) newSession();
        m_state = State::Running;
        m_findings = 0;
        m_unverified = false;
        m_declined = false;
        const QString text = prompt.isEmpty() ? QStringLiteral("Continue from where you left off.") : prompt;
        if (!m_orch->submitPrompt(m_sid, text)) finishTurn(Busy);
    }

    void finishTurn(int code) {
        m_state = State::Idle;
        m_lastCode = code;
        if (m_req.chat) next();
        else quit(code);
    }

    void quit(int code) {
        m_code = code;
        m_app.quit();
    }

    void answer(const QString &text) {
        const QString reply = text.trimmed().toLower();
        m_state = State::Running;
        if (reply.isEmpty() || reply.startsWith(QLatin1Char('y'))) {
            m_orch->confirmRoute(m_sid, m_proposal);
        } else {
            m_declined = true;
            m_orch->cancelPendingRoute(m_sid);
        }
    }

    void interrupted(int sig) {
        if (m_state == State::Idle) {
            m_input.cancel();
            endLine();
            quit(sig == SIGINT && m_req.chat ? m_lastCode : Interrupted);
            return;
        }
        m_stopping = true;
        m_input.cancel();
        endLine();
        err(QStringLiteral("Stopping…"));
        // Cancelling a route would overwrite the interrupted state of a stopped run with idle.
        if (m_orch->isSessionRunning(m_sid)) m_orch->stopSession(m_sid);
        else m_orch->cancelPendingRoute(m_sid);
        const HarnessSession *s = m_orch->session(m_sid);
        if (m_req.json) done(s ? s->state : SessionRunState::Interrupted);

        if (sig != SIGINT || !m_req.chat || !m_interactive) {
            quit(Interrupted);
            return;
        }
        // Scouting and summaries have no run to stop: replacing the engine ends them too.
        m_orch.reset();
        open();
        m_orch->openSession(m_sid);
        m_queue.clear();
        m_stopping = false;
        finishTurn(Interrupted);
    }

    void settled() {
        const HarnessSession *s = m_orch->session(m_sid);
        const SessionRunState state = s ? s->state : SessionRunState::Error;
        int code = state != SessionRunState::Completed ? Failed
            : (m_findings > 0 || m_unverified)         ? Unresolved
                                                       : Ok;
        if (m_declined || state == SessionRunState::Interrupted) code = Interrupted;
        endLine();
        if (m_req.json) {
            done(state);
        } else if (!m_req.chat) {
            err(QStringLiteral("Session %1: %2").arg(m_sid, sessionRunStateLabel(state)));
        }
        finishTurn(code);
    }

    void done(SessionRunState state) {
        const HarnessSession *s = m_orch->session(m_sid);
        json(QStringLiteral("done"), {{QStringLiteral("session"), m_sid},
                                      {QStringLiteral("state"), sessionRunStateId(state)},
                                      {QStringLiteral("reviewFindings"), m_findings},
                                      {QStringLiteral("verified"), !m_unverified},
                                      {QStringLiteral("inputTokens"), s ? s->totalInputTokens : 0},
                                      {QStringLiteral("outputTokens"), s ? s->totalOutputTokens : 0},
                                      {QStringLiteral("costUsd"), s ? s->totalCostUsd : 0.0}});
    }

    void endLine() {
        if (m_midLine) out(QStringLiteral("\n"));
        m_midLine = false;
    }

    void connectOrchestrator() {
        HarnessOrchestrator *orch = m_orch.get();
        connect(orch, &HarnessOrchestrator::liveTextDelta, this, [this](const QString &id, const QString &delta) {
            if (id != m_sid) return;
            if (m_req.json) {
                json(QStringLiteral("delta"), {{QStringLiteral("text"), delta}});
                return;
            }
            // Reviewers and verifiers answer with a report; its card is printed instead.
            const HarnessSession *s = m_orch->session(m_sid);
            if (s && (s->state == SessionRunState::Running || s->state == SessionRunState::Fixing)) {
                out(delta);
                m_midLine = !delta.endsWith(QLatin1Char('\n'));
            }
        });
        connect(orch, &HarnessOrchestrator::timelineEventAdded, this, [this](const QString &id, const TimelineEvent &ev) {
            if (id != m_sid) return;
            if (ev.kind == TimelineEventKind::ReviewFindings) m_findings = ev.meta.value(QStringLiteral("findingsCount")).toInt();
            if (ev.kind == TimelineEventKind::VerifyReport) m_unverified = !ev.meta.value(QStringLiteral("complete")).toBool();
            if (m_req.json) {
                json(QStringLiteral("event"), {{QStringLiteral("event"), ev.toJson()}});
                return;
            }
            switch (ev.kind) {
            case TimelineEventKind::UserMessage:
            case TimelineEventKind::AssistantText: // already streamed
            case TimelineEventKind::Reasoning:
                break;
            case TimelineEventKind::ToolCall:
                endLine();
                err(QStringLiteral("  · ") + ev.body.section(QLatin1Char('\n'), 0, 0));
                break;
            default:
                endLine();
                err(QStringLiteral("» ") + ev.title);
                if (!ev.body.isEmpty()) err(ev.body);
            }
        });
        connect(orch, &HarnessOrchestrator::routeProposed, this, [this](const QString &id, const RouteProposal &proposal) {
            if (id != m_sid) return;
            // Answered from the event loop, after the orchestrator has finished proposing.
            QTimer::singleShot(0, this, [this, proposal] {
                m_proposal = proposal;
                if (m_req.yes) {
                    m_orch->confirmRoute(m_sid, proposal);
                } else if (m_closed) {
                    answer(QStringLiteral("n"));
                } else {
                    m_state = State::Asking;
                    const QString model = proposal.model.isEmpty() ? QString() : QStringLiteral(" · ") + proposal.model;
                    m_input.ask(QStringLiteral("Run with %1%2? [Y/n] ").arg(cliLabel(proposal.provider), model).toUtf8(), false);
                }
            });
        });
        connect(orch, &HarnessOrchestrator::sessionSettled, this, [this](const QString &id) {
            if (id == m_sid && m_state != State::Idle && !m_stopping) settled();
        });
    }

    // Finished sessions should not pile up as tabs in the IDE, nor blank ones at all.
    void cleanUp() {
        if (!m_orch) return;
        QStringList blank;
        for (const QString &id : std::as_const(m_mine)) {
            const HarnessSession *s = m_orch->session(id);
            if (!s) continue;
            if (s->turns.isEmpty() && s->timeline.isEmpty()) blank << id;
            else if (m_orch->openTabIds().size() > 1) m_orch->closeSessionTab(id);
        }
        m_orch.reset();
        for (const QString &id : std::as_const(blank)) HarnessSessionStore().deleteSession(id);
    }

    QCoreApplication &m_app;
    const Request m_req;
    const bool m_interactive;
    std::unique_ptr<HarnessOrchestrator> m_orch;
    Input m_input;
    QSet<QString> m_existing;
    QSet<QString> m_mine; // sessions this process created
    QString m_sid;
    QStringList m_queue;  // typed while a prompt was running
    RouteProposal m_proposal;
    State m_state = State::Idle;
    bool m_closed = false;
    bool m_stopping = false;
    bool m_midLine = false;
    bool m_declined = false;
    bool m_unverified = false;
    int m_findings = 0;
    int m_lastCode = Ok;
    int m_code = Ok;
};

} // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("Pluminate"));
    QCoreApplication::setOrganizationName(QStringLiteral("Pluminate"));
    // Tests keep their settings away from the user's: native preferences ignore HOME on macOS.
    if (const QString settings = qEnvironmentVariable("PL_SETTINGS_DIR"); !settings.isEmpty()) {
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings);
    }

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral(
        "The Pluminate AI harness from a terminal.\n\n"
        "  pluminate-harness [prompt]        chat, optionally starting with a prompt\n"
        "  pluminate-harness -p <prompt>     run one task and exit (also: run; \"-\" reads stdin)\n"
        "  pluminate-harness resume <id>     chat in an earlier session (-p: one more prompt)\n"
        "  pluminate-harness sessions        list this project's sessions"));
    parser.addHelpOption();
    parser.addPositionalArgument(QStringLiteral("prompt"), QStringLiteral("A first prompt, or a command above."), QStringLiteral("[prompt]"));
    const QCommandLineOption dirOpt({QStringLiteral("C"), QStringLiteral("dir")}, QStringLiteral("Project folder."), QStringLiteral("path"), QStringLiteral("."));
    const QCommandLineOption sessionOpt(QStringLiteral("session"), QStringLiteral("Use this session."), QStringLiteral("id"));
    const QCommandLineOption cliOpt(QStringLiteral("cli"), QStringLiteral("claude, codex, agy or opencode."), QStringLiteral("name"));
    const QCommandLineOption modelOpt(QStringLiteral("model"), QStringLiteral("Model id for that CLI."), QStringLiteral("id"));
    const QCommandLineOption effortOpt(QStringLiteral("effort"), QStringLiteral("low, medium, high, xhigh or max."), QStringLiteral("level"));
    const QCommandLineOption reviewOpt(QStringLiteral("review"), QStringLiteral("Review the changes afterwards."));
    const QCommandLineOption verifyOpt(QStringLiteral("verify"), QStringLiteral("Verify the result afterwards."));
    const QCommandLineOption yesOpt({QStringLiteral("y"), QStringLiteral("yes")}, QStringLiteral("Accept the proposed route."));
    const QCommandLineOption jsonOpt(QStringLiteral("json"), QStringLiteral("One JSON object per line on stdout."));
    const QCommandLineOption printOpt({QStringLiteral("p"), QStringLiteral("print")}, QStringLiteral("Run one prompt and exit."));
    const QCommandLineOption continueOpt({QStringLiteral("c"), QStringLiteral("continue")}, QStringLiteral("Use this project's latest session."));
    const QCommandLineOption allOpt(QStringLiteral("all"), QStringLiteral("sessions: every project."));
    parser.addOptions({dirOpt, sessionOpt, cliOpt, modelOpt, effortOpt, reviewOpt, verifyOpt, yesOpt, jsonOpt, printOpt, continueOpt, allOpt});
    parser.process(app);

    QStringList args = parser.positionalArguments();
    const QString command = args.value(0);

    const QFileInfo dir(parser.value(dirOpt));
    if (!dir.isDir()) {
        err(QStringLiteral("Not a folder: ") + parser.value(dirOpt));
        return Usage;
    }

    if (command == QLatin1String("sessions") && args.size() == 1) {
        return listSessions(dir.canonicalFilePath(), parser.isSet(allOpt), parser.isSet(jsonOpt));
    }

    Request req;
    req.dir = dir.canonicalFilePath();
    req.review = parser.isSet(reviewOpt);
    req.verify = parser.isSet(verifyOpt);
    req.yes = parser.isSet(yesOpt);
    req.json = parser.isSet(jsonOpt);
    req.model = parser.value(modelOpt);
    req.sessionId = parser.value(sessionOpt);
    req.chat = !parser.isSet(printOpt);

    if (command == QLatin1String("run")) {
        args.removeFirst();
        req.chat = false;
    } else if (command == QLatin1String("resume")) {
        args.removeFirst();
        if (args.isEmpty()) {
            err(QStringLiteral("resume needs a session id. See: pluminate-harness sessions"));
            return Usage;
        }
        req.sessionId = args.takeFirst();
    }

    if (parser.isSet(continueOpt) && req.sessionId.isEmpty()) {
        qint64 latest = 0;
        for (const SessionSummary &s : HarnessSessionStore().listAllSessions()) {
            if (s.turnCount > 0 && s.updatedMs > latest && canonical(s.projectPath) == req.dir) {
                latest = s.updatedMs;
                req.sessionId = s.id;
            }
        }
        if (req.sessionId.isEmpty()) {
            err(QStringLiteral("No session to continue in this project."));
            return Usage;
        }
    }

    req.prompt = args.join(QLatin1Char(' '));
    // One-shot: "-", or nothing to say with a pipe on stdin, reads the prompt from there.
    if (req.prompt == QLatin1String("-") || (!req.chat && req.prompt.isEmpty() && !::isatty(STDIN_FILENO) && req.sessionId.isEmpty())) {
        std::string all, line;
        while (std::getline(std::cin, line)) all += line + '\n';
        req.prompt = QString::fromStdString(all);
    }
    // Resuming with nothing to say means "carry on".
    if (!req.chat && req.prompt.trimmed().isEmpty() && command != QLatin1String("resume")) {
        err(QStringLiteral("The prompt is empty."));
        return Usage;
    }

    if (parser.isSet(cliOpt)) {
        const QString name = parser.value(cliOpt);
        req.cli = cliFromId(name);
        if (cliId(*req.cli) != name) {
            err(QStringLiteral("Unknown --cli '%1'.").arg(name));
            return Usage;
        }
    }
    if (parser.isSet(effortOpt)) {
        const QString level = parser.value(effortOpt);
        req.effort = reasoningEffortFromString(level);
        if (reasoningEffortString(*req.effort) != level) {
            err(QStringLiteral("Unknown --effort '%1'.").arg(level));
            return Usage;
        }
    }

    if (::pipe(signalPipe) != 0) return Failed;
    struct sigaction action {};
    action.sa_handler = onSignal; // no SA_RESTART, so Ctrl-C also ends a pending [Y/n] read
    for (int sig : {SIGINT, SIGTERM, SIGHUP}) ::sigaction(sig, &action, nullptr);

    return Terminal(app, req).run();
}
