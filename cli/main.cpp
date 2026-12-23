// pluminate-ai: Pluminate AI from a terminal. It drives the same engine as the IDE and
// shares its settings and sessions, which is why it takes the IDE's application names.

#include "harness/HarnessOrchestrator.h"
#include "harness/HarnessSessionStore.h"
#include "harness/InstructionComposer.h"
#include "AiModelRouter.h"
#include "Composer.h"
#include "Term.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QSocketNotifier>
#include <QTimer>

#include <cerrno>
#include <algorithm>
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

// Set while the chat's input box is on screen; everything printed goes above it.
Term::Composer *composer = nullptr;

const QList<Term::Command> chatCommands = {
    {"resume", "[n]", "list recent sessions, or reopen one"},
    {"new", "", "start another session"},
    {"clear", "", "clear the screen and start fresh"},
    {"cli", "[name|auto]", "claude, codex, agy or opencode"},
    {"model", "[id|auto]", "show or choose the model"},
    {"effort", "[level|auto]", "low, medium, high, xhigh or max"},
    {"status", "", "what this session is using"},
    {"agents", "[name on|off]", "switch agents on or off"},
    {"options", "[id on|off]", "turn review, verify and more on or off"},
    {"help", "", "commands and keys"},
    {"exit", "", "leave (also Ctrl-D)"},
};

void out(const QString &text) {
    if (composer) return composer->print(text);
    Term::Spinner::clear();
    std::fputs(text.toUtf8().constData(), stdout);
    std::fflush(stdout);
}

void err(const QString &text) {
    if (composer) return composer->print(text + QLatin1Char('\n'));
    Term::Spinner::clear();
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
        : m_app(app), m_req(req), m_interactive(::isatty(STDIN_FILENO) && ::isatty(STDERR_FILENO)),
          m_cli(req.cli), m_model(req.model), m_effort(req.effort) {}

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
            err(QStringLiteral("Pluminate AI asks before running a route. Pass --yes when there is no terminal."));
            cleanUp();
            return Usage;
        }

        // Agents run in their own process group, so Ctrl-C reaches only us: stop them ourselves.
        QSocketNotifier signals_(signalPipe[0], QSocketNotifier::Read);
        connect(&signals_, &QSocketNotifier::activated, this, [this] {
            char sig = 0;
            if (::read(signalPipe[0], &sig, 1) != 1) return;
            if (sig == SIGWINCH) m_box.refresh();
            else interrupted(sig);
        });

        m_input.onText = [this](const QString &text) { received(text); };
        m_input.onClosed = [this] {
            m_closed = true;
            if (m_state == State::Asking) answer(QStringLiteral("n"));
            else if (m_state == State::Idle && m_queue.isEmpty()) quit(m_lastCode);
        };
        // The input box needs a terminal it can redraw; everything else reads plain lines.
        const bool boxed = m_req.chat && !m_req.json && m_interactive && ::isatty(STDOUT_FILENO) && qgetenv("TERM") != "dumb";
        if (!boxed && (m_req.chat || (m_interactive && !m_req.yes))) m_input.start();

        QTimer::singleShot(0, this, [this, boxed] {
            if (boxed) startBox();
            if (m_req.chat && m_interactive && !m_req.json) header();
            if (!m_req.chat || !m_req.prompt.isEmpty()) submit(m_req.prompt);
            else askForPrompt();
        });
        m_app.exec();
        m_spinner.stop();
        m_input.cancel();
        stopBox();
        cleanUp();
        return m_code;
    }

private:
    enum class State { Idle, Running, Asking };

    void startBox() {
        m_box.commands = chatCommands;
        m_box.onSubmit = [this](const QString &text) { received(text); };
        m_box.onAnswer = [this](bool yes) { answer(yes ? QStringLiteral("y") : QStringLiteral("n")); };
        m_box.onEscape = [this] {
            if (m_state != State::Idle) interrupted(SIGINT);
            else m_showAgents = false; // hands the mouse back to the terminal
        };
        m_box.buttons = [this] { return agentsShown() ? agentButtons() : QList<Term::Button>(); };
        m_box.onEof = [this] { quit(m_lastCode); };
        m_box.onOptions = [this] {
            if (m_state == State::Idle) pickOptions();
        };
        m_box.busy = [this] { return m_state != State::Idle; };
        m_box.partial = [this] { return m_markdown.pending(); };
        m_box.queued = [this] { return m_queue; };
        m_box.activity = [this] {
            const QString what = working();
            return what.isEmpty() ? what : what + QStringLiteral("  %1s · Esc to stop").arg(m_turn.elapsed() / 1000);
        };
        m_box.footer = [this] { return setup() + QStringLiteral("  ·  / commands · Ctrl-O options"); };
        m_box.start();
        if (!m_box.active()) return m_input.start();
        composer = &m_box;
        // A warning printed straight to the terminal would land inside the box.
        qInstallMessageHandler([](QtMsgType type, const QMessageLogContext &, const QString &message) {
            if (type != QtDebugMsg && type != QtInfoMsg) err(Term::paint(Term::sanitized(message), "2"));
        });
    }

    void stopBox() {
        if (!composer) return;
        qInstallMessageHandler(nullptr);
        composer = nullptr;
        m_box.stop();
    }

    void open() {
        m_orch = std::make_unique<HarnessOrchestrator>();
        connectOrchestrator();
        m_orch->setProjectPath(m_req.dir);
    }

    int resume(const QString &id) {
        const auto stored = HarnessSessionStore().loadSession(id);
        if (!stored) {
            err(QStringLiteral("No session '%1'. See: pluminate-ai sessions --all").arg(id));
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
        load(id);
        // Options given on the command line go on top of what the session had.
        if (m_req.cli) {
            if (m_cli != m_req.cli) m_model.clear(); // model ids belong to one agent
            m_cli = m_req.cli;
        }
        if (!m_req.model.isEmpty()) m_model = m_req.model;
        if (m_req.effort) m_effort = m_req.effort;
        use(id);
        return Ok;
    }

    // Takes over an earlier session's own agent, model and effort.
    void load(const QString &id) {
        const HarnessSession *s = m_orch->session(id);
        if (!s) return;
        m_cli = s->manualProvider;
        m_model = s->manualModel;
        m_effort = s->manualEffort;
        m_overridden = false;
        m_options.clear();
    }

    void use(const QString &id) {
        m_sid = id;
        if (m_cli || !m_model.isEmpty() || m_effort || m_overridden) {
            m_orch->setSessionManualOverride(id, m_cli, m_model, m_effort);
        }
        if (m_req.review) m_orch->setSessionReviewEnabled(id, true);
        if (m_req.verify) m_orch->setSessionVerifyEnabled(id, true);
        // Chosen before there was a session; after the two above, so switching one off holds.
        for (auto it = m_options.cbegin(); it != m_options.cend(); ++it) applyOption(id, it.key(), it.value());
        m_options.clear();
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
        if (composer) return m_box.refresh(); // the box is always there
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
        if (composer && !line.isEmpty()) echo(line); // the box was cleared, so keep it in view
        // Only a bare word after the slash is a command, so a path can start a prompt.
        static const QRegularExpression command(QStringLiteral("^/([a-z]+)(?:\\s+(.*))?$"));
        if (line.isEmpty()) {
            next();
        } else if (const auto m = command.match(line); m.hasMatch()) {
            runCommand(m.captured(1), m.captured(2).trimmed());
        } else {
            submit(line);
        }
    }

    static void echo(const QString &message) {
        const QStringList lines = Term::sanitized(message).split(QLatin1Char('\n'));
        QString shown = QStringLiteral("\n");
        for (int i = 0; i < lines.size(); ++i) {
            shown += Term::paint(i == 0 ? QStringLiteral("> ") : QStringLiteral("  "), "1;36") + Term::paint(lines[i], "1") + QLatin1Char('\n');
        }
        out(shown);
    }

    void runCommand(const QString &name, const QString &arg) {
        if (name == QLatin1String("exit") || name == QLatin1String("quit")) {
            quit(m_lastCode);
            return;
        }
        if (name == QLatin1String("help")) {
            help();
        } else if (name == QLatin1String("new")) {
            m_sid.clear();
            m_showAgents.reset();
            err(QStringLiteral("The next prompt starts a new session."));
        } else if (name == QLatin1String("clear")) {
            m_sid.clear();
            m_showAgents.reset();
            if (composer) m_box.clearScreen();
            else if (m_interactive) std::fputs("\x1b[2J\x1b[H", stderr);
            header();
        } else if (name == QLatin1String("agents")) {
            agentsCommand(arg);
        } else if (name == QLatin1String("options")) {
            optionsCommand(arg);
        } else if (name == QLatin1String("status")) {
            status();
        } else if (name == QLatin1String("resume") || name == QLatin1String("sessions")) {
            resumeCommand(arg);
        } else if (name == QLatin1String("cli")) {
            cliCommand(arg);
        } else if (name == QLatin1String("model")) {
            if (modelCommand(arg)) return; // lists asynchronously
        } else if (name == QLatin1String("effort")) {
            effortCommand(arg);
        } else {
            err(QStringLiteral("Unknown command /%1. /help lists them.").arg(name));
        }
        next();
    }

    void help() {
        for (const Term::Command &command : chatCommands) {
            const QString usage = QStringLiteral("/%1 %2").arg(QLatin1String(command.name), QLatin1String(command.args));
            err(QStringLiteral("  ") + Term::paint(usage.leftJustified(22), "36") + QLatin1String(command.help));
        }
        if (composer) {
            err(Term::paint(QStringLiteral("  Enter sends · Ctrl-J or Alt-Enter new line · ↑↓ history · Tab completes\n"
                                           "  Ctrl-O options, which you can click\n"
                                           "  Esc or Ctrl-C stops a run · Ctrl-C clears the box · Ctrl-D leaves"), "2"));
        }
    }

    QString setup() const {
        return QStringLiteral("agent %1 · model %2 · effort %3")
            .arg(!m_cli ? QStringLiteral("auto")
                        : cliLabel(*m_cli) + (m_orch->config().isProviderEnabled(*m_cli) ? QString() : QStringLiteral(" (off)")),
                 m_model.isEmpty() ? QStringLiteral("auto") : m_model,
                 m_effort ? reasoningEffortString(*m_effort) : QStringLiteral("auto"));
    }

    void header() {
        QString dir = m_req.dir;
        if (dir.startsWith(QDir::homePath())) dir.replace(0, QDir::homePath().size(), QLatin1Char('~'));
        err(Term::paint(QStringLiteral("✻ pluminate-ai"), "1;36") + Term::paint(QStringLiteral("  ") + dir, "2"));
        err(Term::paint(QStringLiteral("  Manages the AI CLIs installed on this computer, with your instructions"), "2"));
        err(Term::paint(QStringLiteral("  ") + setup(), "2"));
        err(Term::paint(QStringLiteral("  /help for commands · Esc stops a run · Ctrl-D leaves"), "2"));
    }

    void status() {
        const HarnessSession *s = m_sid.isEmpty() ? nullptr : m_orch->session(m_sid);
        err(QStringLiteral("  project  %1").arg(m_req.dir));
        err(QStringLiteral("  %1").arg(setup()));
        if (!s) {
            err(QStringLiteral("  session  starts with your next prompt"));
            return;
        }
        err(QStringLiteral("  session  %1 · %2").arg(s->id, s->title));
        err(QStringLiteral("  tokens   %1 in, %2 out · $%3")
                .arg(s->totalInputTokens).arg(s->totalOutputTokens).arg(s->totalCostUsd, 0, 'f', 2));
    }

    static QString age(qint64 ms) {
        const qint64 minutes = (QDateTime::currentMSecsSinceEpoch() - ms) / 60000;
        if (minutes < 1) return QStringLiteral("now");
        if (minutes < 60) return QStringLiteral("%1m ago").arg(minutes);
        if (minutes < 60 * 24) return QStringLiteral("%1h ago").arg(minutes / 60);
        return QStringLiteral("%1d ago").arg(minutes / (60 * 24));
    }

    void pickSession() {
        QList<SessionSummary> mine;
        for (const SessionSummary &s : HarnessSessionStore().listAllSessions()) {
            if (s.turnCount > 0 && canonical(s.projectPath) == m_req.dir) mine << s;
        }
        std::sort(mine.begin(), mine.end(),
                  [](const SessionSummary &a, const SessionSummary &b) { return a.updatedMs > b.updatedMs; });
        if (mine.isEmpty()) return err(QStringLiteral("No earlier sessions in this project."));
        QList<Term::Choice> choices;
        for (const SessionSummary &s : mine) {
            const QString id = s.id;
            choices << Term::Choice{s.title.left(50),
                QStringLiteral("%1 turns · %2%3").arg(s.turnCount).arg(age(s.updatedMs),
                    s.id == m_sid ? QStringLiteral(" · current") : QString()),
                [this, id] { resumeCommand(id); }};
        }
        m_box.pick(QStringLiteral("Resume a session"), choices);
    }

    void resumeCommand(const QString &arg) {
        if (arg.isEmpty() && composer) return pickSession();
        if (arg.isEmpty()) {
            QList<SessionSummary> mine;
            for (const SessionSummary &s : HarnessSessionStore().listAllSessions()) {
                if (s.turnCount > 0 && canonical(s.projectPath) == m_req.dir) mine << s;
            }
            std::sort(mine.begin(), mine.end(),
                      [](const SessionSummary &a, const SessionSummary &b) { return a.updatedMs > b.updatedMs; });
            m_listed.clear();
            for (const SessionSummary &s : mine.mid(0, 10)) {
                m_listed << s.id;
                err(QStringLiteral("  %1  %2 %3").arg(m_listed.size(), 2).arg(Term::sanitized(s.title).leftJustified(40, QLatin1Char(' '), true),
                        Term::paint(QStringLiteral("%1 turns · %2%3").arg(s.turnCount).arg(age(s.updatedMs),
                            s.id == m_sid ? QStringLiteral(" · current") : QString()), "2")));
            }
            err(m_listed.isEmpty() ? QStringLiteral("No earlier sessions in this project.")
                                   : QStringLiteral("/resume <number> reopens one."));
            return;
        }
        bool number = false;
        const int n = arg.toInt(&number);
        const QString id = number ? m_listed.value(n - 1) : arg;
        const auto stored = HarnessSessionStore().loadSession(id);
        if (!stored || canonical(stored->projectPath) != m_req.dir) {
            err(QStringLiteral("No such session here. /resume lists them."));
        } else if (id != m_sid && HarnessSessionStore().isSessionLocked(id)) {
            err(QStringLiteral("That session is running in another process."));
        } else {
            m_orch->openSession(id);
            load(id);
            use(id);
            err(Term::paint(QStringLiteral("Resumed: ") + Term::sanitized(stored->title), "1"));
            err(Term::paint(QStringLiteral("  ") + setup(), "2"));
            // The last exchange, as a reminder of where things stand.
            for (const SessionTurn &turn : stored->turns.mid(qMax(0, stored->turns.size() - 2))) {
                const QString first = Term::sanitized(turn.text.trimmed()).section(QLatin1Char('\n'), 0, 0).left(100);
                err(Term::paint((turn.role == QLatin1String("user") ? QStringLiteral("  > ") : QStringLiteral("  ⏺ ")) + first, "2"));
            }
        }
    }

    void overridesChanged() {
        m_overridden = true; // "auto" has to be written over an earlier choice
        if (!m_sid.isEmpty()) m_orch->setSessionManualOverride(m_sid, m_cli, m_model, m_effort);
        err(Term::paint(QStringLiteral("  ") + setup(), "2"));
    }

    void pickAgent() {
        QList<Term::Choice> choices{{QStringLiteral("auto"), QStringLiteral("let Pluminate AI choose"),
                                     [this] { cliCommand(QStringLiteral("auto")); }}};
        int current = 0;
        for (const CliAgent cli : enabledClis()) {
            if (m_cli == cli) current = choices.size();
            choices << Term::Choice{cliId(cli), cliLabel(cli), [this, cli] { cliCommand(cliId(cli)); }};
        }
        m_box.pick(QStringLiteral("Agent"), choices, current);
    }

    void useModel(std::optional<CliAgent> cli, const QString &model) {
        m_cli = cli;
        m_model = model;
        overridesChanged();
    }

    // Every model of the chosen agent, or of all installed ones while the agent is "auto".
    void pickModel() {
        const QList<CliAgent> agents = m_cli ? QList<CliAgent>{*m_cli} : enabledClis();
        auto found = std::make_shared<QMap<int, QStringList>>();
        err(Term::paint(QStringLiteral("  Listing models…"), "2"));
        for (int i = 0; i < agents.size(); ++i) {
            AiRunner::listModelsForCli(agents[i], this, [this, agents, found, i](const QStringList &models) {
                found->insert(i, models);
                if (found->size() < agents.size()) return;
                // Too late to interrupt: a prompt has started a run meanwhile.
                if (m_state != State::Idle || !composer) return;
                QList<Term::Choice> choices{{QStringLiteral("auto"), QStringLiteral("let Pluminate AI choose the model"),
                                             [this] { useModel(m_cli, QString()); }}};
                int current = 0;
                for (int a = 0; a < agents.size(); ++a) {
                    const CliAgent cli = agents[a];
                    const QStringList listed = found->value(a);
                    if (listed.isEmpty()) {
                        choices << Term::Choice{cliId(cli), QStringLiteral("its default model (it lists none)"),
                                                [this, cli] { useModel(cli, QString()); }};
                    }
                    for (const QString &model : listed) {
                        if (m_cli == cli && m_model == model) current = choices.size();
                        choices << Term::Choice{model, cliId(cli), [this, cli, model] { useModel(cli, model); }};
                    }
                }
                m_box.pick(QStringLiteral("Model"), choices, current);
            });
        }
    }

    void cliCommand(const QString &arg) {
        if (arg.isEmpty() && composer) return pickAgent();
        if (arg.isEmpty()) {
            QStringList installed;
            for (const CliAgent cli : AiRunner::detectInstalledClis()) installed << cliId(cli);
            err(QStringLiteral("  %1\n  installed: %2").arg(setup(), installed.join(QStringLiteral(", "))));
            return;
        }
        if (arg == QLatin1String("auto")) {
            m_cli.reset();
        } else if (cliId(cliFromId(arg)) == arg) {
            if (!m_orch->config().isProviderEnabled(cliFromId(arg))) {
                err(QStringLiteral("%1 is off. /agents %2 on switches it on.").arg(cliLabel(cliFromId(arg)), arg));
                return;
            }
            m_cli = cliFromId(arg);
        } else {
            err(QStringLiteral("Unknown agent '%1'. Try claude, codex, agy, opencode or auto.").arg(arg));
            return;
        }
        m_model.clear(); // model ids belong to one agent
        overridesChanged();
    }

    // True when the prompt comes back later, once the agent has listed its models.
    bool modelCommand(const QString &arg) {
        if (arg.isEmpty() && composer) {
            pickModel();
            return false; // the box stays usable while the agents answer
        }
        if (!arg.isEmpty() && arg != QLatin1String("auto") && !m_cli) {
            // Routing may pick any agent, and an id only means something to one of them.
            err(QStringLiteral("Choose an agent with /cli before naming a model."));
            return false;
        }
        if (!arg.isEmpty()) {
            m_model = arg == QLatin1String("auto") ? QString() : arg;
            overridesChanged();
            return false;
        }
        if (!m_cli) {
            err(QStringLiteral("  %1\n  Choose an agent with /cli to list its models.").arg(setup()));
            return false;
        }
        AiRunner::listModelsForCli(*m_cli, this, [this](const QStringList &models) {
            err(QStringLiteral("  %1").arg(setup()));
            for (const QString &model : models) err(QStringLiteral("    ") + Term::sanitized(model));
            if (models.isEmpty()) err(QStringLiteral("  This agent lists no models; /model <id> still works."));
            next();
        });
        return true;
    }

    void pickEffort() {
        QList<Term::Choice> choices;
        int current = 0;
        for (const char *level : {"auto", "low", "medium", "high", "xhigh", "max"}) {
            const QString name = QLatin1String(level);
            if (m_effort && reasoningEffortString(*m_effort) == name) current = choices.size();
            choices << Term::Choice{name, QString(), [this, name] { effortCommand(name); }};
        }
        m_box.pick(QStringLiteral("Effort"), choices, current);
    }

    void effortCommand(const QString &arg) {
        if (arg.isEmpty() && composer) return pickEffort();
        if (arg.isEmpty()) {
            err(QStringLiteral("  %1").arg(setup()));
            return;
        }
        if (arg == QLatin1String("auto")) {
            m_effort.reset();
        } else if (reasoningEffortString(reasoningEffortFromString(arg)) == arg) {
            m_effort = reasoningEffortFromString(arg);
        } else {
            err(QStringLiteral("Unknown effort '%1'. Try low, medium, high, xhigh, max or auto.").arg(arg));
            return;
        }
        overridesChanged();
    }

    struct Option {
        QString id;
        QString label;
    };

    // The instruction presets, review and verify among them, and auto-compact.
    QList<Option> options() const {
        QList<Option> all;
        for (const InstructionPreset &p : InstructionComposer::allPresets(m_orch->config())) all << Option{p.id, p.label};
        all << Option{QStringLiteral("autocompact"), QStringLiteral("Auto-compact the context")};
        return all;
    }

    bool optionOn(const QString &id) const {
        if (const HarnessSession *s = m_sid.isEmpty() ? nullptr : m_orch->session(m_sid)) {
            if (id == QLatin1String("autocompact")) return s->autoCompactEnabled;
            if (id == QLatin1String("review")) return s->reviewEnabled;
            if (id == QLatin1String("verify")) return s->verifyEnabled;
            if (id == QLatin1String("verify_ui")) return s->verifyUiEnabled;
            if (id == QLatin1String("worktree")) return s->worktreeEnabled;
            return s->activePresetIds.contains(id);
        }
        // What the next session will start with.
        if (m_options.contains(id)) return m_options.value(id);
        const HarnessConfig cfg = m_orch->config();
        const bool listed = cfg.enabledPresetIds.contains(id);
        if (id == QLatin1String("autocompact")) return cfg.autoCompactEnabled;
        if (id == QLatin1String("review")) return listed || cfg.reviewEnabledByDefault || m_req.review;
        if (id == QLatin1String("verify")) return listed || cfg.verifyEnabledByDefault || m_req.verify;
        if (id == QLatin1String("verify_ui")) return listed || cfg.verifyUiEnabledByDefault;
        return listed;
    }

    void applyOption(const QString &sessionId, const QString &id, bool on) {
        if (id == QLatin1String("autocompact")) m_orch->setSessionAutoCompactEnabled(sessionId, on);
        else m_orch->setSessionPresetActive(sessionId, id, on);
    }

    // Before the first prompt the choice is only remembered, so leaving still leaves no session.
    void setOption(const QString &id, bool on) {
        if (m_sid.isEmpty()) m_options.insert(id, on);
        else applyOption(m_sid, id, on);
    }

    void pickOptions() {
        const HarnessSession *s = m_sid.isEmpty() ? nullptr : m_orch->session(m_sid);
        QList<Term::Choice> choices;
        for (const Option &option : options()) {
            const QString id = option.id;
            QString hint = id;
            if (id == QLatin1String("worktree") && s && !s->worktreePath.isEmpty()) hint += QStringLiteral(" · already made, stays in use");
            choices << Term::Choice{option.label, hint, [this, id] { setOption(id, !optionOn(id)); },
                                    [this, id] { return optionOn(id); }};
        }
        m_box.pick(QStringLiteral("Options for this session"), choices);
    }

    void optionsCommand(const QString &arg) {
        if (arg.isEmpty() && composer) return pickOptions();
        if (arg.isEmpty()) {
            for (const Option &option : options()) {
                err(QStringLiteral("  [%1] %2 %3").arg(optionOn(option.id) ? QStringLiteral("x") : QStringLiteral(" "),
                        Term::sanitized(option.id).leftJustified(18), Term::sanitized(option.label)));
            }
            return;
        }
        const QString id = arg.section(QLatin1Char(' '), 0, 0);
        const QString state = arg.section(QLatin1Char(' '), 1).trimmed();
        const QList<Option> all = options();
        const bool known = std::any_of(all.begin(), all.end(), [&id](const Option &o) { return o.id == id; });
        if (!known || (state != QLatin1String("on") && state != QLatin1String("off"))) {
            err(QStringLiteral("Use /options <id> on|off; /options lists the ids."));
            return;
        }
        setOption(id, state == QLatin1String("on"));
        err(QStringLiteral("  %1 %2").arg(id, state));
    }

    // As in the IDE, the agents are on show until a session starts; /agents brings them back.
    bool agentsShown() const { return m_state == State::Idle && m_showAgents.value_or(m_sid.isEmpty()); }

    // ● on (green), ○ off, ✗ not installed, red while a quota or sign-in limit has it skipped.
    QList<Term::Button> agentButtons() {
        const QList<CliAgent> installed = AiRunner::detectInstalledClis();
        const HarnessConfig cfg = m_orch->config();
        QList<Term::Button> buttons;
        for (const CliAgent cli : allClis()) {
            const bool enabled = cfg.isProviderEnabled(cli);
            const QString name = cliLabel(cli);
            if (!installed.contains(cli)) {
                if (enabled) buttons << Term::Button{QStringLiteral("✗ ") + name, "2", {}};
            } else if (const qint64 ms = enabled ? AiModelRouter::rateLimitRemainingMs(cli) : 0; ms > 0) {
                buttons << Term::Button{QStringLiteral("● %1 (cooldown %2m, click to retry)").arg(name).arg((ms + 59999) / 60000),
                                        "31", [this, cli] { m_orch->reenableProvider(cli); }};
            } else {
                buttons << Term::Button{(enabled ? QStringLiteral("● ") : QStringLiteral("○ ")) + name, enabled ? "32" : "2",
                                        [this, cli, enabled] { setAgent(cli, !enabled); }};
            }
        }
        return buttons;
    }

    // The same setting as the IDE's, so it holds for every session.
    void setAgent(CliAgent cli, bool on) {
        m_orch->setProviderEnabled(cli, on);
        if (!on && m_cli == cli) { // it can no longer be the chosen one
            m_cli.reset();
            m_model.clear();
            overridesChanged();
        }
    }

    void agentsCommand(const QString &arg) {
        const QString id = arg.section(QLatin1Char(' '), 0, 0);
        const QString state = arg.section(QLatin1Char(' '), 1).trimmed();
        if (arg.isEmpty()) {
            if (composer) {
                m_showAgents = true;
                return;
            }
            const QList<CliAgent> installed = AiRunner::detectInstalledClis();
            for (const CliAgent cli : allClis()) {
                err(QStringLiteral("  [%1] %2%3").arg(m_orch->config().isProviderEnabled(cli) ? QStringLiteral("x") : QStringLiteral(" "),
                        cliId(cli), installed.contains(cli) ? QString() : QStringLiteral(" (not installed)")));
            }
        } else if (cliId(cliFromId(id)) != id || (state != QLatin1String("on") && state != QLatin1String("off"))) {
            err(QStringLiteral("Use /agents <claude|codex|agy|opencode> on|off."));
        } else {
            setAgent(cliFromId(id), state == QLatin1String("on"));
            err(QStringLiteral("  %1 %2").arg(id, state));
        }
    }

    // What to do once nothing is running.
    void next() {
        // A command that answers late may find that a prompt has started a run meanwhile.
        if (m_state != State::Idle) return;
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

    QList<CliAgent> enabledClis() const {
        QList<CliAgent> enabled;
        const HarnessConfig cfg = m_orch->config();
        for (const CliAgent cli : AiRunner::detectInstalledClis()) {
            if (cfg.isProviderEnabled(cli)) enabled << cli;
        }
        return enabled;
    }

    void submit(const QString &prompt) {
        // With none left to route to, the router would run a switched-off one.
        if (enabledClis().isEmpty() && !AiRunner::detectInstalledClis().isEmpty()) {
            err(QStringLiteral("Every agent is off. Click one above the box, or use /agents <name> on."));
            return finishTurn(Failed);
        }
        m_showAgents.reset();
        if (m_sid.isEmpty()) newSession();
        m_state = State::Running;
        m_findings = 0;
        m_unverified = false;
        m_declined = false;
        const QString text = prompt.isEmpty() ? QStringLiteral("Continue from where you left off.") : prompt;
        m_turn.start();
        if (!m_req.json && !composer) m_spinner.start([this] { return working(); });
        if (!m_orch->submitPrompt(m_sid, text)) finishTurn(Busy);
    }

    QString working() const {
        // Not while a question is open, nor in the middle of a line of output.
        const HarnessSession *s = m_orch ? m_orch->session(m_sid) : nullptr;
        if (m_state != State::Running || m_midLine || !s) return {};
        QString what;
        switch (s->state) {
        case SessionRunState::Running: what = QStringLiteral("Working"); break;
        case SessionRunState::Reviewing: what = QStringLiteral("Reviewing"); break;
        case SessionRunState::Fixing: what = QStringLiteral("Fixing"); break;
        case SessionRunState::Verifying: what = QStringLiteral("Verifying"); break;
        case SessionRunState::Compacting: what = QStringLiteral("Compacting the context"); break;
        default: return QStringLiteral("Preparing…");
        }
        if (s->pendingProposal) what += QStringLiteral(" with ") + cliLabel(s->pendingProposal->provider);
        return what + QStringLiteral("…");
    }

    void finishTurn(int code) {
        m_spinner.stop();
        endLine();
        m_markdown.reset();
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
        m_spinner.restart(); // the wait for an answer is not working time
        m_turn.start();
        const QString reply = text.trimmed().toLower();
        m_state = State::Running;
        if (reply.isEmpty() || reply.startsWith(QLatin1Char('y'))) {
            m_orch->confirmRoute(m_sid, m_proposal);
        } else {
            m_declined = true;
            if (composer) err(Term::paint(QStringLiteral("  Not run."), "2"));
            m_orch->cancelPendingRoute(m_sid);
        }
    }

    void interrupted(int sig) {
        if (m_state == State::Idle) {
            if (composer && sig == SIGINT && m_box.closeList()) return;
            if (composer && sig == SIGINT && !m_box.empty()) return m_box.setDraft(QString());
            m_input.cancel();
            endLine();
            quit(sig == SIGINT && m_req.chat ? m_lastCode : Interrupted);
            return;
        }
        m_stopping = true;
        m_spinner.stop();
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
        if (composer) {
            // What was waiting goes back into the box rather than being lost.
            m_box.dismiss();
            if (!m_queue.isEmpty()) {
                if (!m_box.empty()) m_queue << m_box.draft();
                m_box.setDraft(m_queue.join(QLatin1Char('\n')));
            }
        }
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
        const QString rest = m_markdown.flush();
        if (!rest.isEmpty()) out(rest);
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
            if (!s || (s->state != SessionRunState::Running && s->state != SessionRunState::Fixing)) return;
            if (composer || Term::styled(STDOUT_FILENO)) { // the box needs whole lines
                const QString ready = m_markdown.feed(delta);
                if (!ready.isEmpty()) out(ready);
            } else {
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
                err(Term::paint(QStringLiteral("⏺ "), "32")
                    + Term::sanitized(ev.body.section(QLatin1Char('\n'), 0, 0)).left(200));
                break;
            case TimelineEventKind::RouteProposed:
                endLine();
                err(Term::paint(QStringLiteral("◆ %1%2 · %3 task")
                                    .arg(ev.provider ? cliLabel(*ev.provider) : QStringLiteral("auto"),
                                         ev.model.isEmpty() ? QString() : QStringLiteral(" · ") + ev.model,
                                         ev.meta.value(QStringLiteral("complexity")).toString()), "2"));
                break;
            default: {
                endLine();
                const bool bad = ev.kind == TimelineEventKind::Error;
                err(Term::paint((bad ? QStringLiteral("✗ ") : QStringLiteral("◆ ")) + Term::sanitized(ev.title), bad ? "31" : "1"));
                if (!ev.body.isEmpty()) err(Term::sanitized(ev.body));
            }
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
                    Term::Spinner::clear();
                    const QString model = proposal.model.isEmpty() ? QString() : QStringLiteral(" · ") + proposal.model;
                    const QString question = QStringLiteral("Run with %1%2?").arg(cliLabel(proposal.provider), model);
                    if (composer) m_box.ask(question);
                    else m_input.ask((question + QStringLiteral(" [Y/n] ")).toUtf8(), false);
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
    Term::Spinner m_spinner;
    Term::Composer m_box;
    QElapsedTimer m_turn;
    Term::Markdown m_markdown;
    std::optional<CliAgent> m_cli;
    QString m_model;
    std::optional<ReasoningEffort> m_effort;
    bool m_overridden = false; // a command changed the three above
    QStringList m_listed;      // what /resume last showed, by number
    QMap<QString, bool> m_options; // chosen before the session exists
    std::optional<bool> m_showAgents; // unset: while there is no session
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
        "Pluminate AI in your terminal. It manages the AI CLIs already installed on\n"
        "this computer (claude, codex, agy, opencode), with your own instructions.\n\n"
        "  pluminate-ai [prompt]        chat, optionally starting with a prompt\n"
        "  pluminate-ai -p <prompt>     run one task and exit (also: run; \"-\" reads stdin)\n"
        "  pluminate-ai resume <id>     chat in an earlier session (-p: one more prompt)\n"
        "  pluminate-ai sessions        list this project's sessions"));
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
            err(QStringLiteral("resume needs a session id. See: pluminate-ai sessions"));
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
    action.sa_flags = SA_RESTART; // a resize should interrupt nothing
    ::sigaction(SIGWINCH, &action, nullptr);

    return Terminal(app, req).run();
}
