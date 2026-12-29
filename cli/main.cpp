// pluminate-ai: Pluminate AI from a terminal. It drives the same engine as the IDE and
// shares its settings and sessions, which is why it takes the IDE's application names.

#include "harness/AiDataPaths.h"
#include "harness/GitActions.h"
#include "harness/HarnessOrchestrator.h"
#include "harness/HarnessSessionStore.h"
#include "harness/Images.h"
#include "harness/InstructionComposer.h"
#include "harness/SkillStore.h"
#include "harness/MemoryStore.h"
#include "harness/SpeechToText.h"
#include "harness/VoiceRecorder.h"
#include "AiModelRouter.h"
#include "Clipboard.h"
#include "Composer.h"
#include "NativeChat.h"
#include "PlumTerm.h"
#include "Term.h"
#include "ToolLine.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QSocketNotifier>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>

#include <cerrno>
#include <algorithm>
#include <csignal>
#include <memory>
#include <optional>
#ifndef _WIN32
#include <poll.h>
#include <unistd.h>
#endif
#include <cstdio>
#include <iostream>
#include <string>

#ifdef PL_HAVE_LIBEDIT
#include <cstdlib>
#include <editline/readline.h>
#endif

using namespace AiAgent;

namespace {

// Exit codes, part of the command's interface.
enum Exit { Ok = 0, Failed = 1, Usage = 2, Busy = 3, Unresolved = 4, Interrupted = 130 };

#ifdef _WIN32
std::function<void(int)> winSignalSink;

BOOL WINAPI onWinCtrl(DWORD type) {
    int sig = SIGINT;
    if (type == CTRL_CLOSE_EVENT || type == CTRL_SHUTDOWN_EVENT) sig = SIGTERM;
    if (winSignalSink) {
        QMetaObject::invokeMethod(qApp, [sig] {
            if (winSignalSink) winSignalSink(sig);
        }, Qt::QueuedConnection);
        return TRUE;
    }
    return FALSE;
}

// The input box raises SIGINT itself for Ctrl-C, which the console handler above does not see.
void onWinRaise(int) {
    std::signal(SIGINT, onWinRaise); // the CRT goes back to the default after each one
    onWinCtrl(CTRL_C_EVENT);
}
#else
int signalPipe[2] = {-1, -1};

void onSignal(int sig) {
    const char byte = static_cast<char>(sig);
    [[maybe_unused]] const auto n = ::write(signalPipe[1], &byte, 1);
}
#endif

// Set while the chat's input box is on screen; everything printed goes above it.
Term::Composer *composer = nullptr;

const QList<Term::Command> chatCommands = {
    {"resume", "[n]", "list recent sessions, or reopen one"},
    {"new", "", "start another session"},
    {"clear", "", "clear the screen and start fresh"},
    {"cli", "[name|auto]", "claude, codex, agy or opencode"},
    {"model", "[id|auto]", "show or choose the model"},
    {"effort", "[level|auto]", "low, medium, high, xhigh or max"},
    {"image", "[file]", "attach an image, or the one on the clipboard (Ctrl-V)"},
    {"voice", "", "voice input: what it needs, and its keys (Ctrl-R records)"},
    {"media", "", "see the images and videos shared in this session"},
    {"diff", "[file|all]", "show what the agents changed in this session"},
    {"review", "[focus]", "review the current git changes"},
    {"thinking", "[on|off]", "show the agents' thinking as they work"},
    {"steps", "[on|off]", "split larger requests into steps, side by side where they can be"},
    {"usage", "", "runs and tokens per agent and model, for this session and today"},
    {"status", "", "what this session is using"},
    {"agents", "[name on|off]", "switch agents on or off"},
    {"budget", "[level]", "saver, balanced, quality or off: which agents and models are used first"},
    {"close", "", "close this session's tab (/resume reopens it)"},
    {"memory", "[add|update|…]", "what is remembered about how you work"},
    {"skills", "[name]", "list or run Claude skills"},
    {"options", "[id on|off]", "turn review, verify and more on or off; add your own"},
    {"help", "", "commands and keys"},
    {"plumterm", "", "open this chat in PlumTerm"},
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
    store.pruneExpiredDeleted();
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
    QStringList images; // to go with it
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
#ifdef _WIN32
        HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
        if (hIn == INVALID_HANDLE_VALUE) return false;
        const DWORD type = GetFileType(hIn);
        if (type == FILE_TYPE_PIPE) {
            DWORD avail = 0;
            if (!PeekNamedPipe(hIn, nullptr, 0, nullptr, &avail, nullptr)) return true; // EOF/broken pipe
            return avail > 0;
        }
        if (type == FILE_TYPE_DISK) return true;
        return WaitForSingleObject(hIn, static_cast<DWORD>(waitMs)) == WAIT_OBJECT_0;
#else
        pollfd fd{STDIN_FILENO, POLLIN, 0};
        return ::poll(&fd, 1, waitMs) > 0;
#endif
    }

    void poll() {
        const bool tty = Term::isTty(STDIN_FILENO);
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
#ifdef _WIN32
            const auto n = ::_read(STDIN_FILENO, chunk, sizeof chunk);
#else
            const auto n = ::read(STDIN_FILENO, chunk, sizeof chunk);
#endif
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
        : m_app(app), m_req(req), m_interactive(Term::isTty(STDIN_FILENO) && Term::isTty(STDERR_FILENO)),
          m_cli(req.cli), m_model(req.model), m_effort(req.effort) {}

    int run() {
        // Blank sessions that exist already belong to whoever opened them (an IDE tab, say).
        for (const SessionSummary &s : HarnessSessionStore().listAllSessions()) m_existing.insert(s.id);
        open();
        initGitActions();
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
#ifdef _WIN32
        winSignalSink = [this](int sig) { interrupted(sig); };
#else
        QSocketNotifier signals_(signalPipe[0], QSocketNotifier::Read);
        connect(&signals_, &QSocketNotifier::activated, this, [this] {
            char sig = 0;
            if (::read(signalPipe[0], &sig, 1) != 1) return;
            if (sig == SIGWINCH) m_box.refresh();
            else interrupted(sig);
        });
#endif

        m_input.onText = [this](const QString &text) { received(text); };
        m_input.onClosed = [this] {
            m_closed = true;
            if (m_state == State::Asking) answer(QStringLiteral("n"));
            else if (m_state == State::Idle && m_queue.isEmpty()) quit(m_lastCode);
        };
        // The input box needs a terminal it can redraw; everything else reads plain lines.
        const bool boxed = m_req.chat && !m_req.json && m_interactive && Term::isTty(STDOUT_FILENO) && qgetenv("TERM") != "dumb";
        if (!boxed && (m_req.chat || (m_interactive && !m_req.yes))) m_input.start();

        QTimer::singleShot(0, this, [this, boxed] {
            if (boxed) startBox();
            if (m_req.chat && m_interactive && !m_req.json) header();
            if (composer && !m_sid.isEmpty()) showHistory(m_sid);
            if (composer && m_req.prompt.isEmpty()) {
                if (!m_req.images.isEmpty()) m_box.type(placeholders(m_req.images));
            } else {
                m_attached = m_req.images;
            }
            if (m_req.chat && !m_req.prompt.isEmpty()) echo(m_req.prompt); // as if it had been typed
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
    enum class Voice { Off, Recording, Transcribing, Correcting, Downloading };
    enum class GitKind { Pull, Commit, Push };

    struct GitJob {
        GitKind kind = GitKind::Commit;
        QString cwd;
        bool operator==(const GitJob &other) const { return kind == other.kind && cwd == other.cwd; }
    };

    // What was printed last. A blank line goes between one kind and another.
    enum class Block { None, Prompt, Tools, Text, Thinking, Event };

    // What a turn has come to so far.
    struct Tally {
        QSet<QString> files;
        bool replied = false;
        QString held; // the step of a plan that was not done
        qint64 in = 0, out = 0; // the session's totals when it began
        Block block = Block::None;
    };

    // A tab that is not on screen while its agent works, or since it did.
    struct Parked {
        State state = State::Idle;
        int findings = 0;
        bool unverified = false;
        bool declined = false;
        QStringList queue;
        RouteProposal proposal;
        QElapsedTimer turn;
        Term::Markdown markdown; // with the line still being written
        std::optional<QString> thinking;
        Tally tally;
        QList<std::function<void()>> missed; // what to print on the way back
    };

    struct Chosen {
        std::optional<CliAgent> cli;
        QString model;
        std::optional<ReasoningEffort> effort;
    };

    // Changed while the session was at work. The engine reads its settings as it goes, so they are
    // kept from it until the run is over.
    struct Later {
        std::optional<Chosen> chosen;
        QMap<QString, bool> options;
    };

    void startBox() {
        m_scroll.start();
        refreshVoice();
        m_box.onSubmit = [this](const QString &text) { received(text); };
        m_box.onAnswer = [this](bool yes) { answer(yes ? QStringLiteral("y") : QStringLiteral("n")); };
        m_box.onEscape = [this] {
            if (dropVoice()) return; // only the voice input: a run carries on
            if (m_state != State::Idle) interrupted(SIGINT);
        };
        m_box.onVoice = [this] { toggleVoice(); };
        m_box.onEnter = [this] { return sendVoice(); };
        m_box.buttons = [this] { return strip(); };
        m_box.onEof = [this] { leave(m_lastCode); };
        m_box.onOptions = [this] {
            if (m_state != State::Asking) pickOptions();
        };
        m_box.busy = [this] { return m_state != State::Idle; };
        m_box.partial = [this] { return m_thinking ? QStringLiteral("  ") + *m_thinking : m_markdown.pending(); };
        m_box.onPaste = [this](const QString &text) {
            const QStringList files = pastedImages(text);
            return files.isEmpty() ? text : placeholders(files);
        };
        m_box.onPasteImage = [this] { attachClipboard(); };
        m_box.status = [this] { return facts(); };
        m_box.steps = [this] { return planRows(); };
        m_box.onCopy = [this](const QString &text) {
            const qsizetype n = text.toUcs4().size();
            m_copied = copyText(text) ? QStringLiteral("  Copied %1 character%2").arg(n).arg(n == 1 ? QString() : QStringLiteral("s"))
                                      : QStringLiteral("  Could not reach the clipboard");
            m_copiedAge.start();
        };
        m_box.items = [this](int width, int most) { return paneItems(width, most); };
        m_box.history = [this](int width, int most) { return paneHistory(width, most); };
        m_box.onNew = [this] { newTab(); };
        m_box.paneHeader = [this] {
            Term::Composer::PaneHeader f;
            const QString br = branch();
            if (!br.isEmpty()) {
                f.branch = br;
                refreshDiff(m_req.dir);
                f.insertions = m_diffIns;
                f.deletions = m_diffDel;
                f.openChanges = [this] { openInPluminate(true); };
            }
            f.openPluminate = [this] { openInPluminate(false); };
            return f;
        };
        m_box.paneFooter = [this] {
            Term::Composer::PaneFooter f;
            if (!branch().isEmpty()) {
                f.pull = [this] { triggerGitAction(GitKind::Pull); };
                f.commit = [this] { triggerGitAction(GitKind::Commit); };
                f.push = [this] { triggerGitAction(GitKind::Push); };
                if (m_git && m_git->busy() && !m_gitJobs.isEmpty()) {
                    const GitKind active = m_gitJobs.first().kind;
                    f.pullRunning = (active == GitKind::Pull);
                    f.commitRunning = (active == GitKind::Commit);
                    f.pushRunning = (active == GitKind::Push);
                }
            }
            return f;
        };
        m_box.side = [this] { return sideContent(); };
        m_box.onMore = [this] { pickSession(); };
        m_box.queued = [this] { return m_queue; };
        m_box.onUnqueue = [this](int i, const QString &message) {
            if (m_queue.value(i) != message) return; // it has moved on since it was drawn
            m_queue.removeAt(i);
            m_box.refresh();
        };
        m_box.activity = [this] {
            const QString what = working();
            if (what.isEmpty()) return what;
            const bool escStops = m_voice != Voice::Recording && m_voice != Voice::Transcribing;
            return what + QStringLiteral("  %1s").arg(m_turn.elapsed() / 1000)
                + (escStops ? QStringLiteral(" · Esc to stop") : QString());
        };
        m_box.notice = [this] {
            // A live microphone comes before anything said for a moment.
            if (const QString voice = voiceNotice(); !voice.isEmpty() && m_voice != Voice::Downloading) return voice;
            if (m_exitConfirmAge.isValid() && m_exitConfirmAge.elapsed() < 3000)
                return QStringLiteral("  Press Ctrl-C again to exit");
            if (m_copiedAge.isValid() && m_copiedAge.elapsed() < 2500) return m_copied;
            if (const QString git = gitNotice(); !git.isEmpty()) return git;
            return voiceNotice(); // the box redraws on its own timer, with or without a run
        };
        m_box.suggestion = [this] { return m_suggestions.value(m_sid); };
        m_box.footer = [this] {
            const int room = Term::Composer::columns() - 3;
            const bool hasSug = !m_suggestions.value(m_sid).isEmpty() && m_box.empty() && m_state == State::Idle;
            const QStringList hints = hasSug
                ? QStringList{QStringLiteral("  ·  Tab to accept · / commands · Ctrl-O options"),
                              QStringLiteral(" · Tab to accept · / commands"),
                              QStringLiteral(" · Tab to accept")}
                : QStringList{QStringLiteral("  ·  / commands · Ctrl-O options"),
                              QStringLiteral(" · / commands")};
            for (const QString &keys : hints) {
                if (Term::widthOf(setup() + keys) <= room) return setup() + keys;
            }
            return setup();
        };
        m_box.start();
        if (!m_box.active()) return m_input.start();
        composer = &m_box;
        connectVoice();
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
        m_orch->setPlanningSupported(true);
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
        if (const auto chosen = m_later.value(id).chosen) {
            m_cli = chosen->cli;
            m_model = chosen->model;
            m_effort = chosen->effort;
        }
        m_overridden = false;
        m_options.clear();
    }

    void use(const QString &id) {
        m_sid = id;
        m_opened.insert(id);
        m_tabsAge.invalidate();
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
        const bool busy = m_state != State::Idle || gitBlocking(activeCwd());
        // Commands do not wait for the run: what they change holds from the next message (see Later).
        // A skill is a prompt, not a command: it waits its turn like one.
        const bool skill = busy && skillPrompt(text).has_value();
        if (!skill && busy && composer && command().match(text.trimmed()).hasMatch()) handle(text);
        else if (skill && m_state == State::Asking) m_queue << text;
        else if (m_state == State::Asking) answer(text);
        else if (m_state == State::Running) m_queue << text;
        else if (gitBlocking(activeCwd()) && !text.trimmed().isEmpty()) {
            m_queue << text;
            if (composer) m_box.refresh();
        } else handle(text);
    }

    static QString oneLine(const QString &text) {
        QStringList parts;
        for (const QString &raw : Term::sanitized(text).split(QLatin1Char('\n'))) {
            const QString trimmed = raw.trimmed();
            if (!trimmed.isEmpty()) parts << trimmed;
        }
        return parts.join(QStringLiteral(" · "));
    }

    // Short display form of a skill description for menus: one line, first sentence, at most ~60 characters.
    // Display only; the full text still goes to the agents.
    static QString skillSummary(const QString &description) {
        static constexpr int cap = 60;
        QString text = Term::sanitized(description).simplified();
        for (int i = 0; i + 1 < text.size(); ++i) {
            if (text.at(i) == QLatin1Char('.') && text.at(i + 1) == QLatin1Char(' ')) {
                text = text.left(i + 1);
                break;
            }
        }
        if (text.size() <= cap) return text;
        int cut = cap - 1; // room for the ellipsis
        const int space = text.lastIndexOf(QLatin1Char(' '), cut);
        if (space > cap / 2) cut = space; // prefer a word boundary when it is not too early
        return text.left(cut).trimmed() + QChar(0x2026);
    }

    QString sessionFolder(const QString &id) const {
        if (m_orch && !id.isEmpty()) {
            if (const HarnessSession *s = m_orch->session(id)) {
                const QString cwd = s->effectiveCwd();
                if (!cwd.isEmpty()) return canonical(cwd);
            }
        }
        return m_req.dir;
    }

    QString activeCwd() const { return sessionFolder(m_sid); }

    bool agentWorkingIn(const QString &folder) const {
        if (m_state == State::Running && !m_deferredConfirms.contains(m_sid) && sessionFolder(m_sid) == folder)
            return true;
        for (auto it = m_parked.cbegin(); it != m_parked.cend(); ++it) {
            if (it.value().state == State::Running && !m_deferredConfirms.contains(it.key())
                && sessionFolder(it.key()) == folder) {
                return true;
            }
        }
        if (m_orch) {
            for (const QString &id : m_orch->openTabIds()) {
                if (m_orch->isSessionRunning(id) && sessionFolder(id) == folder) return true;
            }
        }
        return false;
    }

    // Only work that changes the working tree blocks an agent: a Pull, even a queued one, or a Push that is pulling.
    bool gitBusyFor(const QString &folder) const {
        if (!m_git || !m_git->busy()) return false;
        for (const GitJob &job : m_gitJobs) {
            if (job.kind == GitKind::Pull && job.cwd == folder) return true;
        }
        return !m_gitJobs.isEmpty() && m_gitJobs.first().cwd == folder && m_git->modifiesTree();
    }

    bool hasHeldGitFor(const QString &folder) const {
        for (const GitJob &job : m_heldGit) {
            if (job.cwd == folder) return true;
        }
        return false;
    }

    bool gitBlocking(const QString &folder) const {
        return gitBusyFor(folder) || hasHeldGitFor(folder);
    }

    void initGitActions() {
        m_git = std::make_unique<GitActions>(
            [this](const QString &cwd, const QString &diff, const QString &recentSubjects,
                   std::function<void(const QString &)> done) {
                if (!m_orch) return done({});
                m_orch->writeCommitMessage(cwd, diff, recentSubjects, std::move(done));
            },
            [this](const QString &cwd, const QStringList &files,
                   std::function<void(bool, const QString &)> done) {
                if (!m_orch) return done(false, QStringLiteral("No orchestrator available."));
                m_orch->resolveConflicts(cwd, files, std::move(done));
            },
            this);
        m_git->setCanModifyTree([this](const QString &cwd) { return !agentWorkingIn(cwd); });
        connect(m_git.get(), &GitActions::progress, this, [this](const QString &text) {
            m_gitProgress = oneLine(text);
            if (composer) m_box.refresh();
        });
        connect(m_git.get(), &GitActions::finished, this, [this](bool ok, const QString &summary) {
            onGitFinished(ok, summary);
        });
    }

    void triggerGitAction(GitKind kind) {
        if (!m_git || m_quitting) return;
        const QString cwd = activeCwd();
        if (kind == GitKind::Pull && agentWorkingIn(cwd)) {
            for (qsizetype i = m_heldGit.size(); i-- > 0;) {
                if (m_heldGit[i].cwd == cwd) {
                    if (m_heldGit[i].kind == kind) return;
                    break;
                }
            }
            m_heldGit.append(GitJob{kind, cwd});
            if (composer) m_box.refresh();
            return;
        }
        enqueueGitAction(kind, cwd);
    }

    void enqueueGitAction(GitKind kind, const QString &cwd) {
        if (!m_git) return;
        const GitJob job{kind, cwd};
        if (m_git->busy() && !m_gitJobs.isEmpty() && m_gitJobs.last() == job) return;
        m_gitJobs.append(job);
        if (m_gitProgress.isEmpty()) {
            m_gitProgress = kind == GitKind::Pull     ? QStringLiteral("Pulling…")
                : kind == GitKind::Commit             ? QStringLiteral("Committing…")
                                                      : QStringLiteral("Pushing…");
        }
        if (kind == GitKind::Pull) m_git->pull(cwd);
        else if (kind == GitKind::Commit) m_git->commit(cwd);
        else m_git->push(cwd);
        if (composer) m_box.refresh();
    }

    void startHeldGitActions() {
        if (!m_git || m_quitting || m_heldGit.isEmpty()) return;
        QList<GitJob> ready;
        for (qsizetype i = 0; i < m_heldGit.size();) {
            if (!agentWorkingIn(m_heldGit[i].cwd)) {
                ready.append(m_heldGit.takeAt(i));
            } else {
                ++i;
            }
        }
        for (const GitJob &job : std::as_const(ready)) {
            enqueueGitAction(job.kind, job.cwd);
        }
    }

    void onGitFinished(bool ok, const QString &summary) {
        if (!m_gitJobs.isEmpty()) m_gitJobs.removeFirst();
        if (!m_git || !m_git->busy()) {
            m_gitJobs.clear();
            m_gitProgress.clear();
        }
        if (m_quitting) {
            if (!m_git || !m_git->busy()) m_app.quit();
            return;
        }
        const QString text = oneLine(summary);
        if (!text.isEmpty()) {
            m_gitResult = text;
            m_gitResultOk = ok;
            m_gitResultAge.start();
            const QString line = Term::paint(QStringLiteral("  %1 ").arg(ok ? QStringLiteral("✓") : QStringLiteral("✗")),
                                             ok ? "32" : "31")
                + Term::paint(text, ok ? "2" : "31");
            if (composer) composer->print(line + QLatin1Char('\n'));
            else if (!m_midLine) err(line);
        }
        m_branchAge.invalidate();
        m_diffAge.invalidate();
        refreshDiff(m_req.dir);
        startHeldGitActions();
        resumeAfterGit();
        if (composer) m_box.refresh();
    }

    void confirmOrDefer(const QString &id, const RouteProposal &proposal) {
        if (gitBlocking(sessionFolder(id))) {
            m_deferredConfirms.insert(id, proposal);
            return;
        }
        m_orch->confirmRoute(id, proposal);
    }

    void resumeAfterGit() {
        if (m_quitting) return;
        for (auto it = m_deferredConfirms.begin(); it != m_deferredConfirms.end();) {
            if (!gitBlocking(sessionFolder(it.key()))) {
                const QString id = it.key();
                const RouteProposal proposal = it.value();
                it = m_deferredConfirms.erase(it);
                if (m_orch) m_orch->confirmRoute(id, proposal);
            } else {
                ++it;
            }
        }
        if (m_state == State::Idle && !m_queue.isEmpty() && !gitBlocking(activeCwd())) {
            next();
        }
        const QStringList parkedIds = m_parked.keys();
        for (const QString &id : parkedIds) {
            if (m_parked.contains(id) && m_parked[id].state == State::Idle
                && !m_parked[id].queue.isEmpty() && !gitBlocking(sessionFolder(id))) {
                dispatchParkedQueue(id);
            }
        }
    }

    QString gitNotice() const {
        if (m_git && m_git->busy()) {
            const QString text = m_gitProgress.isEmpty() ? QStringLiteral("Working with git…") : m_gitProgress;
            return QStringLiteral("  ") + text;
        }
        if (!m_heldGit.isEmpty()) return QStringLiteral("  Pull waiting for the running agent…");
        if (m_gitResultAge.isValid() && m_gitResultAge.elapsed() < 5000 && !m_gitResult.isEmpty()) {
            return QStringLiteral("  %1 %2").arg(m_gitResultOk ? QStringLiteral("✓") : QStringLiteral("✗"), m_gitResult);
        }
        return {};
    }

    // Only a bare command or skill name after the slash is a command, so a path can start a prompt.
    static const QRegularExpression &command() {
        static const QRegularExpression pattern(QStringLiteral("^/([a-zA-Z0-9][a-zA-Z0-9_:-]*)(?:\\s+(.*))?$"),
                                                QRegularExpression::DotMatchesEverythingOption);
        return pattern;
    }

    void handle(const QString &text) {
        const QString line = text.trimmed();
        if (composer && !line.isEmpty()) echo(line); // the box was cleared, so keep it in view
        if (line.isEmpty()) {
            next();
        } else if (const auto m = command().match(line); m.hasMatch()) {
            runCommand(m.captured(1), m.captured(2).trimmed());
        } else {
            submit(line);
        }
    }

    void echo(const QString &message) {
        // A command given during a run leaves the reply being written in one piece.
        if (m_state != State::Running) m_tally.block = Block::Prompt;
        QStringList lines = Term::sanitized(message).split(QLatin1Char('\n'));
        // What the person wrote sits on its own background, as one block, so it stands out from the replies.
        static constexpr const char *mine = "1;97;48;5;24", *quotedMine = "37;48;5;24";
        if (Term::styled(STDERR_FILENO)) { // wrapped here: the terminal's own wrapping would leave holes in the block
            const qsizetype room = qMax(10, Term::Composer::columns() - 4);
            for (int i = 0; i < lines.size(); ++i) {
                if (lines[i].size() <= room) continue;
                qsizetype cut = lines[i].lastIndexOf(QLatin1Char(' '), room), skip = 1;
                if (cut <= 0) cut = lines[i][room - 1].isHighSurrogate() ? room - 1 : room, skip = 0;
                lines.insert(i + 1, lines[i].mid(cut + skip));
                lines[i].truncate(cut);
            }
        }
        qsizetype widest = 0;
        for (const QString &line : lines) widest = qMax(widest, line.size());
        widest = qMin<qsizetype>(widest, Term::Composer::columns() - 4);
        QString shown = QStringLiteral("\n");
        for (int i = 0; i < lines.size(); ++i) {
            const QString pad(Term::styled(STDERR_FILENO) ? qMax<qsizetype>(0, widest - lines[i].size()) + 1 : 0, QLatin1Char(' '));
            shown += Term::paint(i == 0 ? QStringLiteral("> ") : QStringLiteral("  "), mine)
                + Term::paintQuoted(lines[i], mine, STDERR_FILENO, quotedMine) + Term::paint(pad, mine) + QLatin1Char('\n');
        }
        out(shown);
    }

    void runCommand(const QString &name, const QString &arg) {
        if (name == QLatin1String("exit") || name == QLatin1String("quit")) {
            leave(m_lastCode);
            return;
        }
        if (name == QLatin1String("plumterm")) {
            if (m_state != State::Idle || othersRunning()) {
                err(QStringLiteral("Wait for the current run to finish before moving to PlumTerm."));
            } else {
                const HarnessSession *s = m_sid.isEmpty() ? nullptr : m_orch->session(m_sid);
                const QString problem = PlumTerm::open(m_req.dir, s && !s->turns.isEmpty() ? m_sid : QString());
                if (problem.isEmpty()) return leave(m_lastCode); // one writer for the session
                err(problem);
            }
        } else if (name == QLatin1String("help")) {
            help();
        } else if (name == QLatin1String("new")) {
            newTab();
        } else if (name == QLatin1String("close")) {
            if (m_sid.isEmpty()) err(QStringLiteral("There is no session to close yet."));
            else closeTab(m_sid);
        } else if (name == QLatin1String("clear")) {
            park();
            turnTo(QString());
            if (composer) m_box.refresh();
            else if (m_interactive) std::fputs("\x1b[2J\x1b[H", stderr);
            header();
        } else if (name == QLatin1String("budget")) {
            budgetCommand(arg);
        } else if (name == QLatin1String("agents")) {
            agentsCommand(arg);
        } else if (name == QLatin1String("memory")) {
            if (memoryCommand(arg)) return; // asks an agent
        } else if (name == QLatin1String("skills")) {
            if (skillsCommand(arg)) return; // runs a skill
        } else if (name == QLatin1String("options")) {
            optionsCommand(arg);
        } else if (name == QLatin1String("status")) {
            status();
        } else if (name == QLatin1String("usage")) {
            usageCommand();
        } else if (name == QLatin1String("image")) {
            imageCommand(arg);
        } else if (name == QLatin1String("diff")) {
            diffCommand(arg);
        } else if (name == QLatin1String("review")) {
            if (reviewCommand(arg)) return; // runs asynchronously
        } else if (name == QLatin1String("voice")) {
            voiceCommand(arg);
        } else if (name == QLatin1String("media")) {
            mediaCommand();
        } else if (name == QLatin1String("thinking")) {
            thinkingCommand(arg);
        } else if (name == QLatin1String("steps")) {
            stepsCommand(arg);
        } else if (name == QLatin1String("resume") || name == QLatin1String("sessions")) {
            resumeCommand(arg);
        } else if (name == QLatin1String("cli")) {
            cliCommand(arg);
        } else if (name == QLatin1String("model")) {
            if (modelCommand(arg)) return; // lists asynchronously
        } else if (name == QLatin1String("effort")) {
            effortCommand(arg);
        } else if (const auto skill = SkillStore(m_req.dir).find(name); skill && skill->userInvocable) {
            runSkill(*skill, arg);
            return;
        } else {
            err(QStringLiteral("Unknown command /%1. /help lists them.").arg(name));
        }
        next();
    }

    void help() {
        refreshVoice();
        for (const Term::Command &command : chatCommands) {
            if (!composer && command.name == QLatin1String("voice")) continue;
            const QString usage = QStringLiteral("/%1 %2").arg(command.name, command.args);
            err(QStringLiteral("  ") + Term::paint(usage.leftJustified(22), "36") + command.help);
        }
        if (composer) {
            err(Term::paint(QStringLiteral("  Enter sends · Shift-Enter, Alt-Enter or Ctrl-J new line · Cmd-←/→ line start/end · ↑↓ history · Tab completes\n"
                                           "  Ctrl-V attaches the image on the clipboard; pasting or dropping image files attaches them\n"
                                           "%2"
                                           "  A middle click in either pane or the conversation scrolls it with the pointer until the next click\n"
                                           "  Ctrl-O options, which you can click\n"
                                           "  The wheel or Shift-PgUp and Shift-PgDn scroll · dragging, a double or a triple click selects, and %1 copies that\n"
                                           "  Esc or Ctrl-C stops a run · Ctrl-C clears the box · Ctrl-D leaves").arg(Term::Composer::copyKey(),
                     m_voiceReady ? QStringLiteral("  Ctrl-R records your voice · then Enter sends it, Ctrl-R puts it in the box, Esc cancels\n")
                                  : QString()), "2"));
        }
    }

    QString setup() const {
        const QString budget = this->budget();
        return (budget.isEmpty() ? QString() : QStringLiteral("budget %1 · ").arg(budget))
            + QStringLiteral("agent %1 · model %2 · effort %3")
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
        if (const QString tip = PlumTerm::tip(); !tip.isEmpty()) err(Term::paint(QStringLiteral("  ") + tip, "35"));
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

    static QString deletedNote(qint64 deletedAtMs, qint64 now) {
        if (deletedAtMs <= 0) return QString();
        const qint64 leftMs = qMax<qint64>(0, kDeletedSessionRetentionMs - (now - deletedAtMs));
        const int daysLeft = qMax(1, int((leftMs + 86400000LL - 1) / 86400000LL));
        return QStringLiteral(" · deleted (%1d left)").arg(daysLeft);
    }

    void pickSession() {
        const HarnessSessionStore store;
        store.pruneExpiredDeleted();
        QList<SessionSummary> mine;
        for (const SessionSummary &s : store.listAllSessions()) {
            if (s.turnCount > 0 && canonical(s.projectPath) == m_req.dir) mine << s;
        }
        std::sort(mine.begin(), mine.end(),
                  [](const SessionSummary &a, const SessionSummary &b) { return a.updatedMs > b.updatedMs; });
        if (mine.isEmpty()) return err(QStringLiteral("No earlier sessions in this project."));
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        QList<Term::Choice> choices;
        for (const SessionSummary &s : mine) {
            const QString id = s.id;
            const QString note = s.id == m_sid ? QStringLiteral(" · current") : deletedNote(s.deletedAtMs, now);
            choices << Term::Choice{s.title.left(50),
                QStringLiteral("%1 turns · %2%3").arg(s.turnCount).arg(age(s.updatedMs), note),
                [this, id] { resumeCommand(id); }};
        }
        m_box.pick(QStringLiteral("Resume a session"), choices);
    }

    void resumeCommand(const QString &arg) {
        if (arg.isEmpty() && composer) return pickSession();
        const HarnessSessionStore store;
        store.pruneExpiredDeleted();
        if (arg.isEmpty()) {
            QList<SessionSummary> mine;
            for (const SessionSummary &s : store.listAllSessions()) {
                if (s.turnCount > 0 && canonical(s.projectPath) == m_req.dir) mine << s;
            }
            std::sort(mine.begin(), mine.end(),
                      [](const SessionSummary &a, const SessionSummary &b) { return a.updatedMs > b.updatedMs; });
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            m_listed.clear();
            for (const SessionSummary &s : mine.mid(0, 10)) {
                m_listed << s.id;
                const QString note = s.id == m_sid ? QStringLiteral(" · current") : deletedNote(s.deletedAtMs, now);
                err(QStringLiteral("  %1  %2 %3").arg(m_listed.size(), 2).arg(Term::sanitized(s.title).leftJustified(40, QLatin1Char(' '), true),
                        Term::paint(QStringLiteral("%1 turns · %2%3").arg(s.turnCount).arg(age(s.updatedMs), note), "2")));
            }
            err(m_listed.isEmpty() ? QStringLiteral("No earlier sessions in this project.")
                                   : QStringLiteral("/resume <number> reopens one."));
            return;
        }
        bool number = false;
        const int n = arg.toInt(&number);
        const QString id = number ? m_listed.value(n - 1) : arg;
        const auto stored = store.loadSession(id);
        if (!stored || canonical(stored->projectPath) != m_req.dir) {
            err(QStringLiteral("No such session here. /resume lists them."));
        } else if (id != m_sid && !m_parked.contains(id) && HarnessSessionStore().isSessionLocked(id)) {
            err(QStringLiteral("That session is running in another process."));
        } else if (id == m_sid && (composer || m_state != State::Idle)) {
            return; // already on screen
        } else {
            park();
            m_orch->openSession(id);
            load(id);
            const bool seen = m_pages.contains(id);
            turnTo(id);
            // A running session is only looked at: nothing about it is written over.
            if (m_orch->isSessionRunning(id) || m_parked.value(id).state != State::Idle) {
                m_sid = id;
                m_tabsAge.invalidate();
            } else {
                use(id);
            }
            if (!composer) recap(*stored);
            else if (!seen) showHistory(id);
            unpark(id);
        }
    }

    // The last exchange, as a reminder of where things stand, where there is no page to show it on.
    void recap(const HarnessSession &stored) {
        err(Term::paint(QStringLiteral("Resumed: ") + Term::sanitized(stored.title), "1"));
        err(Term::paint(QStringLiteral("  ") + setup(), "2"));
        QString asked, answered;
        for (const TimelineEvent &ev : stored.timeline) {
            if (ev.kind == TimelineEventKind::UserMessage) asked = ev.body, answered.clear();
            else if (ev.kind == TimelineEventKind::AssistantText) answered = ev.body;
        }
        for (const auto &[mark, text] : {std::pair{QStringLiteral("  > "), asked}, std::pair{QStringLiteral("  ⏺ "), answered}}) {
            const QString first = Term::sanitized(text.trimmed()).section(QLatin1Char('\n'), 0, 0).left(100);
            if (!first.isEmpty()) err(Term::paint(mark + first, "2"));
        }
    }

    // Each tab has the screen to itself. What was printed in the one being left is kept for coming back.
    void turnTo(const QString &id) {
        // What was being said belongs to the tab being left. A model download can go on.
        if (m_voice != Voice::Off && m_voice != Voice::Downloading) cancelVoice();
        const QString from = std::exchange(m_sid, id); // first: turning the page paints what goes with the new one
        m_opened.insert(id);
        if (composer) {
            const Term::Composer::Page left = m_box.turnPage(m_pages.take(id));
            if (!from.isEmpty()) m_pages.insert(from, left);
            m_scroll.start();
        }
        m_tabsAge.invalidate();
    }

    // The latest exchanges of a session that has not been on screen yet, without the agents' tool calls.
    void showHistory(const QString &id) {
        const HarnessSession *s = m_orch->session(id);
        if (!s) return;
        static constexpr int shown = 5;
        const QList<TimelineEvent> events = s->timeline; // printing must not depend on it staying put
        int from = events.size(), prompts = 0;
        while (from > 0 && prompts < shown) {
            if (events[--from].kind == TimelineEventKind::UserMessage) ++prompts;
        }
        if (prompts == shown && from > 0) err(Term::paint(QStringLiteral("  … earlier messages are not shown"), "2"));
        for (const TimelineEvent &ev : events.mid(from)) {
            if (ev.kind == TimelineEventKind::UserMessage) {
                echo(ev.body);
            } else if (ev.kind == TimelineEventKind::AssistantText) {
                showDelta(ev.body);
                endLine();
                m_markdown.reset();
            } else if (ev.kind != TimelineEventKind::ToolCall) {
                showEvent(ev);
            }
        }
    }

    void overridesChanged() {
        m_overridden = true; // "auto" has to be written over an earlier choice
        if (m_state != State::Idle) m_later[m_sid].chosen = Chosen{m_cli, m_model, m_effort};
        else if (!m_sid.isEmpty()) m_orch->setSessionManualOverride(m_sid, m_cli, m_model, m_effort);
        err(Term::paint(QStringLiteral("  ") + setup() + later(), "2"));
    }

    // Said after a change made during a run.
    QString later() const {
        return m_state == State::Idle ? QString() : QStringLiteral(" · from the next message");
    }

    // The run is over, so what was changed meanwhile can hold.
    void applyLater(const QString &id) {
        const Later changes = m_later.take(id);
        if (changes.chosen) m_orch->setSessionManualOverride(id, changes.chosen->cli, changes.chosen->model, changes.chosen->effort);
        for (auto it = changes.options.cbegin(); it != changes.options.cend(); ++it) applyOption(id, it.key(), it.value());
    }

    // "opencode → agy → codex → claude"
    static QString orderText(const BudgetProfile &profile) {
        QStringList ids;
        for (const CliAgent cli : profile.order) ids << cliId(cli);
        return ids.join(QStringLiteral(" → "));
    }

    // As last chosen, which a run under way may not know of yet.
    QString budget() const { return m_budget.value_or(m_orch->config().budget); }

    // Every prompt reads the settings again, so with an agent at work that is soon enough.
    void budgetSaved() {
        if (m_state == State::Idle && !othersRunning()) m_orch->reloadConfig();
    }

    void useBudget(const QString &level) {
        HarnessConfig::saveBudget(level);
        budgetSaved();
        m_budget = level;
        err(Term::paint(QStringLiteral("  ") + setup() + later(), "2"));
    }

    void showBudget(const QString &level) {
        const BudgetProfile profile = HarnessConfig::loadBudget(level);
        err(QStringLiteral("  %1%2: %3").arg(level, budget() == level ? QStringLiteral(" (in use)") : QString(),
                orderText(profile)));
        for (const CliAgent cli : profile.order) {
            const QString model = profile.models.value(cli);
            err(Term::paint(QStringLiteral("    %1 %2").arg(cliId(cli).leftJustified(9),
                    model.isEmpty() ? QStringLiteral("default") : Term::sanitized(model)), "2"));
        }
    }

    // /budget, /budget <level>, /budget <level> order a,b,c, /budget <level> model <agent> <id|default>
    void budgetCommand(const QString &arg) {
        const QStringList words = arg.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        const QStringList levels = HarnessConfig::budgetLevels();
        if (words.isEmpty() && composer) {
            const QString current = budget();
            QList<Term::Choice> choices{{QStringLiteral("off"), QStringLiteral("by task difficulty"),
                                         [this] { useBudget(QString()); }}};
            for (const QString &level : levels) {
                choices << Term::Choice{level, orderText(HarnessConfig::loadBudget(level)), [this, level] { useBudget(level); }};
            }
            m_box.pick(QStringLiteral("Budget"), choices, int(levels.indexOf(current)) + 1);
        } else if (words.isEmpty()) {
            for (const QString &level : levels) showBudget(level);
        } else if (words.size() == 1 && words[0] == QLatin1String("off")) {
            useBudget(QString());
        } else if (words.size() == 1 && levels.contains(words[0])) {
            useBudget(words[0]);
            showBudget(words[0]);
        } else if (words.size() >= 3 && levels.contains(words[0]) && words[1] == QLatin1String("order")) {
            QList<CliAgent> order;
            for (const QString &id : words.mid(2).join(QLatin1Char(',')).split(QLatin1Char(','), Qt::SkipEmptyParts)) {
                if (cliId(cliFromId(id)) != id) return err(QStringLiteral("Unknown agent '%1'.").arg(id));
                if (!order.contains(cliFromId(id))) order << cliFromId(id);
            }
            HarnessConfig::saveBudgetOrder(words[0], order);
            budgetSaved();
            showBudget(words[0]);
        } else if (words.size() == 4 && levels.contains(words[0]) && words[1] == QLatin1String("model")
                   && cliId(cliFromId(words[2])) == words[2]) {
            HarnessConfig::saveBudgetModel(words[0], cliFromId(words[2]),
                                           words[3] == QLatin1String("default") ? QString() : words[3]);
            budgetSaved();
            showBudget(words[0]);
        } else {
            err(QStringLiteral("Use /budget saver|balanced|quality|off, /budget <level> order opencode,agy,codex,claude, "
                               "or /budget <level> model <agent> <id|default>."));
        }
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
        const QString asked = m_sid;
        for (int i = 0; i < agents.size(); ++i) {
            AiRunner::listModelsForCli(agents[i], this, [this, agents, found, i, asked](const QStringList &models) {
                found->insert(i, models);
                if (found->size() < agents.size()) return;
                if (!composer || m_sid != asked) return; // another session is on screen by now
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

    // Returns whether it goes on in the background and calls next() itself.
    bool memoryCommand(const QString &arg) {
        static const QRegularExpression spaces(QStringLiteral("\\s+"));
        const QString verb = arg.section(spaces, 0, 0);
        QString rest = arg.section(spaces, 1);
        MemoryStore memory(m_req.dir);
        const QList<MemoryStore::Entry> entries = memory.entries();
        const QList<MemoryStore::Suggestion> pending = memory.pending();
        QString error;
        if (verb.isEmpty()) {
            if (entries.isEmpty()) err(QStringLiteral("Nothing is remembered yet. /memory add <text> saves something."));
            listMemory(entries);
            if (!pending.isEmpty()) listSuggestions(pending);
        } else if (verb == QLatin1String("add")) {
            auto where = MemoryStore::Scope::Global;
            if (rest.section(spaces, 0, 0) == QLatin1String("--project")) {
                where = MemoryStore::Scope::Project;
                rest = rest.section(spaces, 1);
            }
            if (!memory.add(where, rest, &error)) err(error);
            else err(QStringLiteral("Remembered for %1.").arg(where == MemoryStore::Scope::Global ? QStringLiteral("all projects")
                                                                                                 : QStringLiteral("this project")));
        } else if (verb == QLatin1String("forget") || verb == QLatin1String("edit")) {
            const int n = rest.section(spaces, 0, 0).toInt();
            const QString text = verb == QLatin1String("edit") ? rest.section(spaces, 1) : QString();
            if (n < 1 || n > entries.size() || (verb == QLatin1String("edit") && text.isEmpty())) {
                err(QStringLiteral("Use /memory forget <number> or /memory edit <number> <text>; /memory lists them."));
            } else if (!memory.replace(entries[n - 1].scope, entries[n - 1].text, text, &error)) {
                err(error);
            } else {
                err(text.isEmpty() ? QStringLiteral("Forgotten.") : QStringLiteral("Changed."));
                if (text.isEmpty()) listMemory(memory.entries());
            }
        } else if (verb == QLatin1String("keep") || verb == QLatin1String("drop")) {
            QList<MemoryStore::Suggestion> chosen;
            if (rest == QLatin1String("all")) {
                chosen = pending;
            } else {
                for (const QString &word : rest.split(spaces, Qt::SkipEmptyParts)) {
                    const int n = word.toInt();
                    if (n >= 1 && n <= pending.size()) chosen << pending[n - 1];
                }
            }
            if (chosen.isEmpty()) err(QStringLiteral("Use /memory %1 <numbers> or all; /memory lists the suggestions.").arg(verb));
            int done = 0;
            for (const MemoryStore::Suggestion &s : std::as_const(chosen)) {
                if (verb == QLatin1String("drop")) memory.drop(s);
                else if (!memory.accept(s, &error)) { err(error); continue; }
                ++done;
            }
            if (done) err(QStringLiteral("%1 %2.").arg(verb == QLatin1String("keep") ? QStringLiteral("Saved") : QStringLiteral("Dropped")).arg(done));
            if (done && !memory.pending().isEmpty()) listSuggestions(memory.pending());
        } else if (verb == QLatin1String("auto") && (rest == QLatin1String("on") || rest == QLatin1String("off"))) {
            MemoryStore::setAutomatic(rest == QLatin1String("on"));
            err(QStringLiteral("Automatic suggestions are %1.").arg(rest));
        } else if (verb == QLatin1String("update")) {
            if (m_sid.isEmpty()) {
                err(QStringLiteral("There is no session to learn from yet."));
                return false;
            }
            if (m_learning) {
                err(QStringLiteral("Still reading the session."));
                return false;
            }
            m_learning = true;
            err(Term::paint(QStringLiteral("  Reading your messages…"), "2"));
            m_orch->suggestMemories(m_sid, m_req.dir, 0, [this](int added, const QString &error) {
                m_learning = false;
                const QList<MemoryStore::Suggestion> waiting = MemoryStore(m_req.dir).pending();
                if (!error.isEmpty()) err(error);
                else if (waiting.isEmpty()) err(QStringLiteral("Nothing new to remember."));
                else listSuggestions(waiting);
                Q_UNUSED(added)
                next();
            });
            return true;
        } else {
            err(QStringLiteral("Use /memory [add [--project] <text> | update | keep | drop | edit | forget | auto on|off]."));
        }
        return false;
    }

    void listMemory(const QList<MemoryStore::Entry> &entries) {
        for (int i = 0; i < entries.size(); ++i) {
            err(QStringLiteral("  %1  %2 %3").arg(i + 1, 2).arg(Term::sanitized(entries[i].text), Term::paint(
                entries[i].scope == MemoryStore::Scope::Global ? QStringLiteral("global") : QStringLiteral("project"), "2")));
        }
    }

    void listSuggestions(const QList<MemoryStore::Suggestion> &pending) {
        err(QStringLiteral("Suggested, not saved yet:"));
        for (int i = 0; i < pending.size(); ++i) {
            const MemoryStore::Suggestion &s = pending[i];
            const QString what = s.old.isEmpty() ? QStringLiteral("add \"%1\"").arg(s.text)
                : s.text.isEmpty()               ? QStringLiteral("remove \"%1\"").arg(s.old)
                                                 : QStringLiteral("change \"%1\" to \"%2\"").arg(s.old, s.text);
            err(QStringLiteral("  %1  %2 %3").arg(i + 1, 2).arg(Term::sanitized(what), Term::paint(
                s.scope == MemoryStore::Scope::Global ? QStringLiteral("global") : QStringLiteral("project"), "2")));
        }
        err(QStringLiteral("/memory keep <numbers|all> saves them, /memory drop <numbers|all> discards them."));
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
        if (const QMap<QString, bool> changed = m_later.value(m_sid).options; changed.contains(id)) return changed.value(id);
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
        m_orch->setDefaultOption(id, on); // the next run starts with it too
        if (m_sid.isEmpty()) m_options.insert(id, on);
        else if (m_state != State::Idle) m_later[m_sid].options.insert(id, on);
        else applyOption(m_sid, id, on);
    }

    void pickOptions() {
        const HarnessSession *s = m_sid.isEmpty() ? nullptr : m_orch->session(m_sid);
        QList<Term::Choice> choices;
        for (const Option &option : options()) {
            const QString id = option.id;
            QString hint = id;
            const QList<InstructionPreset> own = m_orch->config().customPresets;
            if (std::any_of(own.begin(), own.end(), [&id](const InstructionPreset &p) { return p.id == id; }))
                hint = QStringLiteral("yours · /options remove %1").arg(id);
            if (id == QLatin1String("worktree") && s && !s->worktreePath.isEmpty()) hint += QStringLiteral(" · already made, stays in use");
            choices << Term::Choice{option.label, hint, [this, id] { setOption(id, !optionOn(id)); },
                                    [this, id] { return optionOn(id); }};
        }
        m_box.pick(QStringLiteral("Options for this session") + later(), choices);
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
        static const QRegularExpression addition(QStringLiteral(R"(^add\s+(\S+)\s+(.+)$)"),
                                                 QRegularExpression::DotMatchesEverythingOption);
        static const QRegularExpression name(QStringLiteral("^[A-Za-z0-9_-]+$"));
        if (const auto match = addition.match(arg); match.hasMatch()) return addOption(match.captured(1), match.captured(2).trimmed(), name);
        const QString id = arg.section(QLatin1Char(' '), 0, 0);
        const QString state = arg.section(QLatin1Char(' '), 1).trimmed();
        if (id == QLatin1String("add") || id == QLatin1String("remove")) {
            if (id == QLatin1String("remove") && m_orch->removeCustomPreset(state)) {
                m_options.remove(state);
                if (!m_sid.isEmpty()) setOption(state, false);
                err(QStringLiteral("  %1 removed").arg(state));
            } else if (id == QLatin1String("remove")) {
                err(QStringLiteral("You have no option '%1'.").arg(state));
            } else {
                err(QStringLiteral("Use /options add <name> <instructions>."));
            }
            return;
        }
        const QList<Option> all = options();
        const bool known = std::any_of(all.begin(), all.end(), [&id](const Option &o) { return o.id == id; });
        if (!known || (state != QLatin1String("on") && state != QLatin1String("off"))) {
            err(QStringLiteral("Use /options <id> on|off; /options lists the ids."));
            return;
        }
        setOption(id, state == QLatin1String("on"));
        err(QStringLiteral("  %1 %2").arg(id, state) + later());
    }

    // One of the user's own instructions, sent with each prompt while it is on.
    void addOption(const QString &id, const QString &text, const QRegularExpression &name) {
        bool builtIn = id == QLatin1String("autocompact");
        for (const InstructionPreset &p : HarnessConfig::builtInPresets()) builtIn |= p.id == id;
        if (!name.match(id).hasMatch() || builtIn) {
            err(QStringLiteral("'%1' cannot be used: pick a new name of letters, digits, - and _.").arg(id));
            return;
        }
        m_orch->addCustomPreset(id, text);
        setOption(id, true);
        err(QStringLiteral("  %1 saved and on").arg(id) + later());
    }

    // ● on (green), ○ off, ✗ not installed, red while a quota or sign-in limit has it skipped.
    QList<Term::Button> agentButtons() {
        const QList<CliAgent> installed = AiRunner::detectInstalledClis();
        const HarnessConfig cfg = m_orch->config();
        QList<Term::Button> buttons;
        QMap<QString, Used> used; // in this session, by agent
        if (!m_sid.isEmpty()) {
            for (const Run &run : runs()) {
                if (run.session == m_sid) used[run.used.agent].add(run.used);
            }
        }
        for (const CliAgent cli : allClis()) {
            const bool enabled = cfg.isProviderEnabled(cli);
            const QString name = cliLabel(cli);
            if (!installed.contains(cli)) {
                if (enabled) buttons << Term::Button{QStringLiteral("✗ ") + name, "2", {}};
            } else if (const qint64 ms = enabled ? AiModelRouter::rateLimitRemainingMs(cli) : 0; ms > 0) {
                buttons << Term::Button{QStringLiteral("● %1 (cooldown %2m)").arg(name).arg((ms + 59999) / 60000),
                                        "31", [this, cli] { m_orch->reenableProvider(cli); }};
            } else {
                buttons << Term::Button{(enabled ? QStringLiteral("● ") : QStringLiteral("○ ")) + name, enabled ? "32" : "2",
                                        [this, cli, enabled] { setAgent(cli, !enabled); }};
            }
            if (const Used u = used.value(name); u.runs > 0) {
                buttons << Term::Button{QStringLiteral("×%1 %2%3").arg(u.runs).arg(u.estimated ? QStringLiteral("~") : QString(),
                                                                                  compact(u.in + u.out)), "2", {}, true};
            }
        }
        return buttons;
    }

    // The agents, under the session tabs where there is no pane for those.
    QList<Term::Button> strip() {
        QList<Term::Button> buttons = Term::Composer::paneWidth() > 0 ? QList<Term::Button>() : sessionTabs();
        QList<Term::Button> agents = agentButtons();
        if (!buttons.isEmpty() && !agents.isEmpty()) agents.first().newRow = true;
        if (m_state != State::Idle) { // tabs can be changed during a run, agents cannot
            for (Term::Button &button : agents) button.run = {};
        }
        return buttons << agents;
    }

    // The stored flag outlives a run, so it alone would bring every old session back as a tab: here
    // only the ones opened since starting have one, and the rest are in the history.
    bool isTab(const SessionSummary &s) const {
        return s.id == m_sid || (m_opened.contains(s.id) && s.isOpenTab && !s.archived && s.deletedAtMs == 0 && s.turnCount > 0);
    }

    // This project's sessions that are open as tabs, the current one first, then the latest.
    QList<SessionSummary> openTabs() const {
        QList<SessionSummary> tabs;
        for (const SessionSummary &s : HarnessSessionStore().listAllSessions()) {
            if (canonical(s.projectPath) != m_req.dir) continue;
            if (isTab(s)) tabs << s;
        }
        std::sort(tabs.begin(), tabs.end(), [this](const SessionSummary &a, const SessionSummary &b) {
            if ((a.id == m_sid) != (b.id == m_sid)) return a.id == m_sid;
            return a.updatedMs > b.updatedMs;
        });
        return tabs;
    }

    // A title too long for its tab slides through it, resting at both ends. The width never changes,
    // so nothing moves under the mouse.
    QString tabTitle(const QString &full, int most = kSessionTitleMax) const {
        const QString title = Term::sanitized(full).simplified();
        const int wide = Term::widthOf(title), over = wide - most;
        if (over <= 0) return title;
        static constexpr int stepMs = 250, rest = 6;
        const int step = int(m_scroll.elapsed() / stepMs % (over + 2 * rest));
        const QString part = Term::fit(Term::fit(title, wide - qBound(0, step - rest, over), true), most);
        return part + QString(most - Term::widthOf(part), QLatin1Char(' '));
    }

    void refreshPaneLists() {
        if (m_tabsAge.isValid() && m_tabsAge.elapsed() <= 1000) return;
        m_tabs.clear();
        m_history.clear();
        for (const SessionSummary &s : HarnessSessionStore().listAllSessions()) {
            if (canonical(s.projectPath) != m_req.dir) continue;
            if (isTab(s)) m_tabs << s;
            else if (s.turnCount > 0 && s.deletedAtMs == 0) m_history << s;
        }
        std::sort(m_tabs.begin(), m_tabs.end(), [this](const SessionSummary &a, const SessionSummary &b) {
            if ((a.id == m_sid) != (b.id == m_sid)) return a.id == m_sid;
            return a.updatedMs > b.updatedMs;
        });
        std::sort(m_history.begin(), m_history.end(),
                  [](const SessionSummary &a, const SessionSummary &b) { return a.updatedMs > b.updatedMs; });
        m_tabsAge.start();
    }

    // The open sessions, oldest first. The ones past `most` are there to be counted.
    QList<Term::Composer::Item> paneItems(int width, int most) {
        // Asked for on every repaint, so the store is read at most once a second.
        refreshPaneLists();
        const int shown = m_tabs.size() > most ? most - 1 : m_tabs.size();
        QList<SessionSummary> tabs = m_tabs.mid(0, shown);
        std::sort(tabs.begin(), tabs.end(),
                  [](const SessionSummary &a, const SessionSummary &b) { return a.createdMs < b.createdMs; });
        tabs << m_tabs.mid(shown);
        QList<Term::Composer::Item> items;
        for (const SessionSummary &s : std::as_const(tabs)) {
            const QString id = s.id;
            const bool current = id == m_sid;
            // A spinner while working, ? waiting for an answer, ● finished while you were elsewhere (unread).
            QString mark;
            const char *code = current ? "1;38;5;16;46" : "0"; // the one on screen is filled in
            const State state = current ? m_state : m_parked.value(id).state;
            const char *markCode = nullptr;
            const bool running = state == State::Running;
            if (running) {
                if (!current) markCode = "36";
            } else if (state != State::Idle) {
                mark = QStringLiteral("?");
                if (!current) code = "1;33"; // it needs you
            } else if (m_parked.contains(id) && !m_parked.value(id).missed.isEmpty()) {
                mark = QStringLiteral("●");
                code = "32";
            }
            items << Term::Composer::Item{mark, code, tabTitle(s.title, width), current,
                                          [this, id] { if (id != m_sid) resumeCommand(id); }, [this, id] { closeTab(id); }, running, markCode,
                                          Term::sanitized(s.title).simplified()};
        }
        return items;
    }

    // Previous (closed) sessions in this folder, newest first.
    QList<Term::Composer::Item> paneHistory(int width, int) {
        refreshPaneLists();
        QList<Term::Composer::Item> items;
        for (const SessionSummary &s : std::as_const(m_history)) {
            const QString id = s.id;
            items << Term::Composer::Item{QString(), "2", Term::sanitized(s.title).simplified(), false,
                                          [this, id] { resumeCommand(id); }, [this, id] { deleteFromHistory(id); }};
        }
        return items;
    }

    // The same as a row of tabs.
    QList<Term::Button> sessionTabs() {
        static constexpr int most = 6;
        const QList<Term::Composer::Item> items = paneItems(kSessionTitleMax, most);
        const int shown = items.size() > most ? most - 1 : items.size();
        QList<Term::Button> buttons;
        for (const Term::Composer::Item &item : items.mid(0, shown)) {
            const QString text = (item.current ? QStringLiteral("▸ ") : QString()) + (item.running ? m_box.spinner() + QLatin1Char(' ')
                    : item.mark.isEmpty() ? QString() : item.mark + QLatin1Char(' '))
                + item.title;
            buttons << Term::Button{item.current ? QLatin1Char(' ') + text + QLatin1Char(' ') : text, item.markCode ? item.markCode : item.code, item.open, false, false, item.close};
            buttons << Term::Button{QStringLiteral("×"), "2", item.close, true, false, item.close};
        }
        if (items.size() > shown) {
            buttons << Term::Button{QStringLiteral("+%1 more").arg(items.size() - shown), "2", [this] { pickSession(); }};
        }
        if (!buttons.isEmpty()) buttons << Term::Button{QStringLiteral(" New "), "1;38;5;16;46", [this] { newTab(); }};
        return buttons;
    }

    void newTab() {
        park();
        turnTo(QString());
        err(QStringLiteral("The next prompt starts a new session."));
    }

    // The session is kept: only its tab goes, in the IDE as well.
    void closeTab(const QString &id) {
        if ((id == m_sid && m_state != State::Idle) || m_parked.value(id).state != State::Idle) {
            err(QStringLiteral("That tab is still working. Open it and press Esc to stop it first."));
            return;
        }
        if (id != m_sid && !m_parked.contains(id) && HarnessSessionStore().isSessionLocked(id)) {
            err(QStringLiteral("That session is running in another process."));
            return;
        }
        m_parked.remove(id);
        const auto stored = HarnessSessionStore().loadSession(id);
        m_orch->closeSessionTab(id, false);
        m_tabsAge.invalidate();
        const QString closed = Term::paint(QStringLiteral("Closed: %1 · /resume reopens it")
                                               .arg(stored ? Term::sanitized(stored->title) : id), "2");
        m_pages.remove(id);
        if (id != m_sid) return passing(closed);
        turnTo(QString());
        m_pages.remove(id);
        const QList<SessionSummary> left = openTabs();
        for (const SessionSummary &s : left) {
            if (HarnessSessionStore().isSessionLocked(s.id)) continue;
            resumeCommand(s.id);
            return passing(closed);
        }
        passing(closed);
        err(QStringLiteral("The next prompt starts a new session."));
    }

    // Hide a session from the left pane's history while keeping it resumable for 10 days.
    void deleteFromHistory(const QString &id) {
        if (id == m_sid || m_parked.contains(id)) return;
        if (HarnessSessionStore().isSessionLocked(id)) {
            err(QStringLiteral("That session is running in another process."));
            return;
        }
        const auto stored = HarnessSessionStore().loadSession(id);
        if (!m_orch->softDeleteSession(id)) return;
        m_tabsAge.invalidate();
        passing(Term::paint(QStringLiteral("Removed from history: %1 · /resume keeps it for 10 days")
                                .arg(stored ? Term::sanitized(stored->title) : id), "2"));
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

    void connectVoice() {
        connect(&m_recorder, &VoiceRecorder::finished, this, [this](const QString &wavPath) {
            m_voice = Voice::Transcribing; // the recorder also stops by itself, at its limit
            m_speech.transcribe(wavPath);  // may fail before it returns
        });
        connect(&m_recorder, &VoiceRecorder::failed, this, [this](const QString &message) { voiceFailed(message); });
        connect(&m_speech, &SpeechToText::failed, this, [this](const QString &message) { voiceFailed(message); });
        connect(&m_speech, &SpeechToText::done, this, [this](const QString &text) {
            if (qgetenv("PL_AI_VOICE_CORRECT") == "off") return writeDictation(text);
            m_voice = Voice::Correcting;
            const int run = ++m_voiceRun;
            // Whichever comes first, the answer or the limit; neither after Esc.
            const auto write = [this, run](const QString &result) {
                if (run != m_voiceRun || m_voice != Voice::Correcting) return;
                ++m_voiceRun;
                writeDictation(result);
            };
            QTimer::singleShot(20000, this, [write, text] { write(text); });
            m_orch->correctTranscript(m_sid, text, m_box.draft(), write);
        });
        connect(&m_speech, &SpeechToText::downloadProgress, this, [this](qint64 received, qint64 total) {
            m_received = received;
            m_total = total;
        });
        connect(&m_speech, &SpeechToText::downloaded, this, [this] {
            m_voice = Voice::Off;
            refreshVoice();
            err(m_voiceReady ? QStringLiteral("  The speech model is downloaded. Ctrl-R records.")
                             : QStringLiteral("  The speech model is downloaded. /voice says what else is needed."));
        });
    }

    // Ctrl-R works only once everything voice input needs is here; /voice says what is missing.
    void refreshVoice() {
        m_voiceReady = !VoiceRecorder::findTool().isEmpty() && SpeechToText::setupProblem().isEmpty();
        m_box.commands.clear();
        QSet<QString> builtIns;
        for (const Term::Command &command : chatCommands) {
            builtIns.insert(command.name.toLower());
            m_box.commands << command;
        }
        for (const ClaudeSkill &skill : SkillStore(m_req.dir).list()) {
            if (!skill.userInvocable || builtIns.contains(skill.name.toLower())) continue;
            m_box.commands << Term::Command{
                skill.name,
                skill.argumentHint,
                skill.description.isEmpty() ? QStringLiteral("Claude skill (%1)").arg(skill.scope) : skillSummary(skill.description)
            };
        }
    }

    void runSkill(const ClaudeSkill &skill, const QString &arg) {
        // The line stands for the skill, on screen and in the queue; send() makes the prompt of it.
        const QString line = (isBuiltIn(skill.name) ? QStringLiteral("/skills ") : QStringLiteral("/")) + skill.name
            + (arg.isEmpty() ? QString() : QLatin1Char(' ') + arg);
        if (m_state != State::Idle || gitBlocking(activeCwd())) {
            m_queue << line;
            err(Term::paint(QStringLiteral("  Queued skill /%1").arg(skill.name), "2"));
            return;
        }
        submit(line);
    }

    static bool isBuiltIn(const QString &name) {
        for (const Term::Command &command : chatCommands) {
            if (name.compare(command.name, Qt::CaseInsensitive) == 0) return true;
        }
        return name == QLatin1String("exit") || name == QLatin1String("quit");
    }

    // The prompt for "/name args" or "/skills name args"; none for anything else.
    std::optional<QString> skillPrompt(const QString &line) const {
        auto m = command().match(line.trimmed());
        if (m.hasMatch() && m.captured(1) == QLatin1String("skills")) {
            m = command().match(QLatin1Char('/') + m.captured(2).trimmed());
        } else if (m.hasMatch() && isBuiltIn(m.captured(1))) {
            return std::nullopt;
        }
        if (!m.hasMatch()) return std::nullopt;
        const auto skill = SkillStore(m_req.dir).find(m.captured(1));
        if (!skill || !skill->userInvocable) return std::nullopt;
        return SkillStore::expand(*skill, m.captured(2).trimmed());
    }

    bool skillsCommand(const QString &arg) {
        const QList<ClaudeSkill> skills = SkillStore(m_req.dir).list();
        if (!arg.isEmpty()) {
            const int sp = arg.indexOf(QLatin1Char(' '));
            const QString skillName = sp < 0 ? arg : arg.left(sp);
            const QString skillArg = sp < 0 ? QString() : arg.mid(sp + 1).trimmed();
            if (const auto skill = SkillStore(m_req.dir).find(skillName); skill && skill->userInvocable) {
                runSkill(*skill, skillArg);
                return true;
            }
            err(QStringLiteral("Unknown skill '%1'. /skills lists available skills.").arg(skillName));
            return false;
        }
        if (skills.isEmpty()) {
            err(QStringLiteral("No Claude skills found in .claude/skills, .claude/commands, ~/.claude/skills or ~/.claude/commands."));
            return false;
        }
        if (composer) {
            QList<Term::Choice> choices;
            for (const ClaudeSkill &s : skills) {
                if (!s.userInvocable) continue;
                const QString hint = QStringLiteral("[%1]%2")
                    .arg(s.scope, s.description.isEmpty() ? QString() : QStringLiteral(" ") + skillSummary(s.description));
                choices << Term::Choice{QStringLiteral("/") + s.name, hint, [this, s] {
                    if (m_state == State::Idle && !gitBlocking(activeCwd())) echo(QStringLiteral("/") + s.name); // a queued one is echoed in its turn
                    runSkill(s, QString());
                }};
            }
            if (!choices.isEmpty()) {
                m_box.pick(QStringLiteral("Claude skills"), choices);
                return false;
            }
        }
        for (const ClaudeSkill &s : skills) {
            const QString tag = QStringLiteral("[%1]").arg(s.scope);
            err(QStringLiteral("  ") + Term::paint((QStringLiteral("/") + s.name).leftJustified(24) + QLatin1Char(' '), "36")
                + Term::paint(tag.leftJustified(10), "2") + skillSummary(s.description));
        }
        return false;
    }

    // Into the box, for the user to read over, unless Enter asked for it to be sent.
    void writeDictation(const QString &text) {
        m_voice = Voice::Off;
        const bool send = std::exchange(m_voiceSend, false);
        const QString said = Term::sanitized(text);
        const QString draft = m_box.draft();
        const bool apart = draft.isEmpty() || draft.back().isSpace();
        m_box.type((apart ? QString() : QStringLiteral(" ")) + said);
        if (send && !said.trimmed().isEmpty()) m_box.submit();
    }

    // Enter while recording sends what was said, once it is written down. False if it is not voice input's.
    bool sendVoice() {
        if (m_voice == Voice::Off || m_voice == Voice::Downloading) return false;
        m_voiceSend = true;
        if (m_voice == Voice::Recording) finishRecording();
        return true; // held until the words are there, so the box does not go without them
    }

    // Ctrl-R: starts recording, or ends it to be written down.
    void toggleVoice() {
        if (!composer) return err(QStringLiteral("Voice input needs the full-screen chat."));
        if (m_voice == Voice::Recording) return finishRecording();
        if (m_voice != Voice::Off) return; // one thing at a time
        // Asked again each time: a tool or the model may have come or gone.
        refreshVoice();
        if (!m_voiceReady) return;
        QString problem;
        if (!m_recorder.start(&problem)) return voiceFailed(problem);
        m_voiceSend = false;
        m_voice = Voice::Recording;
    }

    void finishRecording() {
        m_voice = Voice::Transcribing;
        m_recorder.stop();
    }

    void voiceFailed(const QString &message) {
        m_voice = Voice::Off;
        m_voiceSend = false;
        err(Term::sanitized(message));
    }

    // Ends whatever voice input is under way, leaving nothing behind. False if there was none.
    bool cancelVoice() {
        if (m_voice == Voice::Off) return false;
        m_voice = Voice::Off;
        m_voiceSend = false;
        ++m_voiceRun;
        m_recorder.cancel();
        m_speech.cancel();
        return true;
    }

    // For Esc and Ctrl-C. During a run they stop that, rather than a download in the background.
    bool dropVoice() {
        const bool download = m_voice == Voice::Downloading;
        if ((download && m_state != State::Idle) || !cancelVoice()) return false;
        if (download) err(QStringLiteral("  Download cancelled."));
        return true;
    }

    QString voiceNotice() const {
        // A question keeps its own hint: Esc declines it.
        if (m_voice == Voice::Off || m_state == State::Asking) return {};
        if (m_voice == Voice::Recording) return QStringLiteral("  Recording… Enter sends, Ctrl-R to review, Esc cancels");
        if (m_voice == Voice::Transcribing) return QStringLiteral("  Transcribing…");
        if (m_voice == Voice::Correcting) return QStringLiteral("  Checking the words…");
        QString text = QStringLiteral("  Downloading the speech model…");
        if (m_total > 0) text += QStringLiteral(" %1% of %2 MB").arg(m_received * 100 / m_total).arg((m_total + 500000) / 1000000);
        if (m_state == State::Idle) text += QStringLiteral(" · Esc to cancel");
        return text;
    }

    // /voice: whether voice input can work, what is missing if not, and the keys.
    void voiceCommand(const QString &arg) {
        refreshVoice();
        if (!arg.isEmpty() && arg != QLatin1String("setup")) return err(QStringLiteral("Use /voice on its own."));
        if (!composer) return err(QStringLiteral("Voice input needs the full-screen chat."));
        if (m_voice == Voice::Downloading) return err(QStringLiteral("  The speech model is still downloading."));
        const bool recorder = !VoiceRecorder::findTool().isEmpty();
        if (!recorder) {
            QString error;
            m_recorder.start(&error); // with no tool it only says which one to install
            err(Term::sanitized(error));
        }
        const QString problem = SpeechToText::setupProblem();
        if (!problem.isEmpty()) err(Term::sanitized(problem));
        else if (recorder) err(QStringLiteral("  Voice input is ready.\n"
                                              "  Ctrl-R starts recording. Then: Enter sends what you said, Ctrl-R puts it in the\n"
                                              "  box to check first, Esc cancels."));
        // Offered only when the model is all that is missing, and is the one that can be fetched.
        if (!recorder || problem.isEmpty() || SpeechToText::findTool().isEmpty()
            || !qEnvironmentVariableIsEmpty("PL_AI_WHISPER_MODEL") || m_voice != Voice::Off) {
            return;
        }
        // A list, not ask(): a yes to that answers the route.
        m_box.pick(QStringLiteral("Download the speech model (about 148 MB)?"),
                   {{QStringLiteral("Download"), QStringLiteral("about 148 MB"), [this] { downloadModel(); }, {}},
                    {QStringLiteral("Not now"), QString(), [] {}, {}}});
    }

    void downloadModel() {
        if (m_voice != Voice::Off) return;
        m_voice = Voice::Downloading;
        m_received = m_total = 0;
        m_speech.downloadModel(); // may fail before it returns
    }

    // What to do once nothing is running.
    void next() {
        // A command that answers late may find that a prompt has started a run meanwhile.
        if (m_state != State::Idle) return;
        if (!m_queue.isEmpty()) {
            if (gitBlocking(activeCwd())) return askForPrompt();
            // From the event loop, so a long piped script does not recurse.
            QTimer::singleShot(0, this, [this] {
                if (m_state == State::Idle && !m_queue.isEmpty() && !gitBlocking(activeCwd())) handle(m_queue.takeFirst());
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

    bool reviewCommand(const QString &arg) {
        if (m_state != State::Idle || gitBlocking(activeCwd())) {
            err(m_state != State::Idle
                    ? QStringLiteral("Wait for the current run to finish before running /review.")
                    : QStringLiteral("Wait for the git action to finish before running /review."));
            return false;
        }
        if (enabledClis().isEmpty() && !AiRunner::detectInstalledClis().isEmpty()) {
            err(QStringLiteral("Every agent is off. Click one above the box, or use /agents <name> on."));
            return false;
        }
        if (m_sid.isEmpty()) newSession();
        m_leaveWarned = false;
        m_exitConfirmAge.invalidate();
        m_state = State::Running;
        m_findings = 0;
        m_unverified = false;
        m_declined = false;
        const Block last = m_tally.block;
        m_tally = tallyFrom(m_orch->session(m_sid));
        m_tally.block = last;
        m_turn.start();
        if (!m_req.json && !composer) m_spinner.start([this] { return working(); });
        m_orch->runReviewNow(m_sid, arg);
        return true;
    }

    void submit(const QString &prompt) {
        // With none left to route to, the router would run a switched-off one.
        if (enabledClis().isEmpty() && !AiRunner::detectInstalledClis().isEmpty()) {
            err(QStringLiteral("Every agent is off. Click one above the box, or use /agents <name> on."));
            return finishTurn(Failed);
        }
        if (m_sid.isEmpty()) newSession();
        m_leaveWarned = false;
        m_exitConfirmAge.invalidate();
        m_state = State::Running;
        m_findings = 0;
        m_unverified = false;
        m_declined = false;
        const Block last = m_tally.block;
        m_tally = tallyFrom(m_orch->session(m_sid));
        m_tally.block = last;
        const QString text = prompt.isEmpty() ? QStringLiteral("Continue from where you left off.") : prompt;
        m_turn.start();
        if (!m_req.json && !composer) m_spinner.start([this] { return working(); });
        if (!send(m_sid, text)) finishTurn(Busy);
    }

    // An attached image stands in the box as "[Image #1]", so deleting that leaves it out.
    QString placeholders(const QStringList &files) {
        QString text;
        for (const QString &file : files) {
            m_images << file;
            text += QStringLiteral("[Image #%1] ").arg(m_images.size());
        }
        return text;
    }

    bool send(const QString &id, const QString &prompt) {
        m_suggestions.remove(id);
        ++m_suggestionGen[id];
        const QStringList attached = std::exchange(m_attached, {});
        QStringList files = attached;
        const std::optional<QString> skill = skillPrompt(prompt);
        const QString text = withImages(skill.value_or(prompt), files);
        // For a skill the session records what was typed.
        QStringList unused = attached;
        const QString shown = skill ? withImages(prompt, unused) : QString();
        m_budget.reset(); // read again now
        return m_orch->submitPrompt(id, text, 0, files, {}, shown);
    }

    // Puts the names of the images where "[Image #1]" stands, and adds their files to the list.
    QString withImages(const QString &prompt, QStringList &files) const {
        static const QRegularExpression placeholder(QStringLiteral("\\[Image #(\\d+)\\]"));
        QString text;
        for (const QString &file : std::as_const(files)) text += QStringLiteral("[Image: %1] ").arg(QFileInfo(file).fileName());
        qsizetype at = 0;
        for (auto it = placeholder.globalMatch(prompt); it.hasNext();) {
            const auto m = it.next();
            const QString file = m_images.value(m.captured(1).toInt() - 1);
            if (file.isEmpty()) continue; // typed by hand
            text += prompt.mid(at, m.capturedStart() - at);
            at = m.capturedEnd();
            if (!QFileInfo::exists(file)) {
                err(QStringLiteral("Left out, as it is no longer there: %1").arg(file));
                continue;
            }
            text += QStringLiteral("[Image: %1]").arg(QFileInfo(file).fileName());
            if (!files.contains(file)) files << file;
        }
        text += prompt.mid(at);
        return text;
    }

    // Where the IDE keeps its pasted images too.
    static QString newAttachment(const QString &suffix) {
        const QDir dir(QDir(AiDataPaths::rootDir()).filePath(QStringLiteral("attachments")));
        if (!QDir().mkpath(dir.path())) return {};
        const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz"));
        QString path = dir.filePath(QStringLiteral("pasted-%1.%2").arg(stamp, suffix));
        for (int n = 2; QFile::exists(path); ++n) path = dir.filePath(QStringLiteral("pasted-%1-%2.%3").arg(stamp).arg(n).arg(suffix));
        return path;
    }

    // The image files a paste names, if it names nothing else. Dropping files on a terminal pastes
    // their paths too, quoted or with backslashes.
    static QStringList pastedImages(const QString &pasted) {
        const QString text = pasted.trimmed();
        const auto resolved = [](QString path) -> QString {
            if (path.startsWith(QLatin1String("file://"))) path = QUrl(path).toLocalFile();
            if (path.startsWith(QLatin1String("~/"))) path.replace(0, 1, QDir::homePath());
            // Absolute only, so that a pasted word stays a word.
            return path.startsWith(QLatin1Char('/')) && isImageFile(path) && QFileInfo(path).isFile() ? path : QString();
        };
        QStringList files;
        if (const QString whole = resolved(text); !whole.isEmpty()) {
            files << whole;
        } else {
            QString word;
            QChar quote;
            const auto end = [&] {
                if (word.isEmpty()) return true;
                files << resolved(std::exchange(word, {}));
                return !files.last().isEmpty();
            };
            for (qsizetype i = 0; i < text.size(); ++i) {
                const QChar c = text[i];
                if (!quote.isNull()) {
                    if (c == quote) quote = QChar();
                    else word += c;
                } else if (c == QLatin1Char('\'') || c == QLatin1Char('"')) {
                    quote = c;
                } else if (c == QLatin1Char('\\') && i + 1 < text.size()) {
                    word += text[++i];
                } else if (c == QLatin1Char(' ') || c == QLatin1Char('\n') || c == QLatin1Char('\r')) {
                    if (!end()) return {};
                } else {
                    word += c;
                }
            }
            if (!end()) return {};
        }
        for (QString &file : files) {
            // A screenshot dragged from its thumbnail is gone a moment later.
            if (!file.contains(QLatin1String("/TemporaryItems/"))) continue;
            const QString kept = newAttachment(QFileInfo(file).suffix());
            if (!kept.isEmpty() && QFile::copy(file, kept)) file = kept;
        }
        return files;
    }

    void attach(const QStringList &files) {
        if (composer) return m_box.type(placeholders(files));
        m_attached << files;
        for (const QString &file : files) err(QStringLiteral("  %1 goes with the next prompt").arg(QFileInfo(file).fileName()));
    }

    void attachClipboard() {
        const QStringList files = clipboardImages(newAttachment(QStringLiteral("png")));
        if (files.isEmpty()) passing(Term::paint(QStringLiteral("  No image on the clipboard."), "2"));
        else attach(files);
    }

    void imageCommand(const QString &arg) {
        if (arg.isEmpty()) return attachClipboard();
        QStringList files = pastedImages(arg);
        if (files.isEmpty()) files = pastedImages(QDir(m_req.dir).absoluteFilePath(arg)); // named from the project
        if (files.isEmpty()) err(QStringLiteral("Not an image file: %1").arg(arg));
        else attach(files);
    }

    void thinkingCommand(const QString &arg) {
        if (!arg.isEmpty() && arg != QLatin1String("on") && arg != QLatin1String("off")) {
            return err(QStringLiteral("Use /thinking on or /thinking off."));
        }
        const bool show = arg.isEmpty() ? !m_orch->config().showReasoning : arg == QLatin1String("on");
        m_orch->setShowReasoning(show);
        err(QStringLiteral("  thinking %1").arg(show ? QStringLiteral("on") : QStringLiteral("off")));
    }

    static QString counts(const QJsonObject &file) {
        return QStringLiteral("+%1 −%2").arg(file.value(QStringLiteral("ins")).toInt()).arg(file.value(QStringLiteral("del")).toInt());
    }

    // Every file changed in a session, as its latest change left it, that change first.
    static QList<QJsonObject> changedFiles(const HarnessSession *s) {
        QList<QJsonObject> files;
        QSet<QString> seen;
        for (qsizetype i = s ? s->timeline.size() : 0; i-- > 0;) {
            if (s->timeline[i].kind != TimelineEventKind::ChangesDiff) continue;
            for (const QJsonValue &v : s->timeline[i].meta.value(QStringLiteral("files")).toArray()) {
                const QString path = v.toObject().value(QStringLiteral("path")).toString();
                if (!seen.contains(path)) files << v.toObject();
                seen.insert(path);
            }
        }
        return files;
    }

    static bool isMediaFile(const QString &path) {
        static const QStringList videos = {QStringLiteral("mp4"), QStringLiteral("mov"), QStringLiteral("webm")};
        return isImageFile(path) || videos.contains(QFileInfo(path).suffix().toLower());
    }

    // The images and videos a piece of an agent's text names.
    static QStringList mediaNamed(const QString &text) {
        static const QString ext = QStringLiteral(R"(\.(?:png|jpe?g|gif|webp|bmp|tiff?|heic|avif|mp4|mov|webm))");
        // Quoted, linked or in backticks, a name may hold spaces; bare, it may not.
        static const QRegularExpression named(
            QStringLiteral(R"x(`([^`\n]+%1)`|\]\(<?([^)\n>]+%1)>?\)|"([^"\n]+%1)"|'([^'\n]+%1)'|([^\s`"'()\[\]<>=:,;*]+%1)\b)x").arg(ext),
            QRegularExpression::CaseInsensitiveOption);
        QStringList found;
        for (auto it = named.globalMatch(text); it.hasNext();) {
            const auto m = it.next();
            found << m.captured(m.lastCapturedIndex());
        }
        return found;
    }

    // What the user attached, and what an agent looked at, made or named, the newest first. Only files still there.
    QList<Term::Composer::SideItem> sharedMedia(const HarnessSession &s) {
        struct Shared {
            QString path, by;
            qint64 at;
        };
        QList<Shared> found;
        QSet<QString> seen;
        const QDir project(s.projectPath.isEmpty() ? m_req.dir : s.projectPath);
        const auto add = [&](const QString &name, const QString &by, qint64 at) {
            if (name.isEmpty() || !isMediaFile(name)) return false;
            const QFileInfo file(project.absoluteFilePath(name));
            if (!file.isFile()) return false;
            const QString path = file.canonicalFilePath();
            if (!seen.contains(path)) found << Shared{path, by, at};
            seen.insert(path);
            return true;
        };
        for (const TimelineEvent &ev : s.timeline) { // first, so that what the user sent stays theirs
            if (ev.kind != TimelineEventKind::UserMessage) continue;
            for (const QJsonValue &v : ev.meta.value(QStringLiteral("attachments")).toArray()) add(v.toString(), QStringLiteral("you"), ev.timestampMs);
        }
        for (const TimelineEvent &ev : s.timeline) {
            const QString by = ev.provider ? cliLabel(*ev.provider) : QStringLiteral("agent");
            QString text;
            if (ev.kind == TimelineEventKind::ToolCall) {
                // What a tool was asked for, never what it said back: one listing would flood the tab.
                text = Term::toolTarget(QJsonDocument::fromJson(ev.detail.toUtf8()).object());
                if (add(text, by, ev.timestampMs)) continue;
            } else if (ev.kind == TimelineEventKind::AssistantText || ev.kind == TimelineEventKind::VerifyReport) {
                text = ev.body;
            } else if (ev.kind == TimelineEventKind::ChangesDiff) {
                for (const QJsonValue &v : ev.meta.value(QStringLiteral("files")).toArray()) {
                    add(v.toObject().value(QStringLiteral("path")).toString(), by, ev.timestampMs);
                }
                continue;
            }
            for (const QString &name : mediaNamed(text)) add(name, by, ev.timestampMs);
        }
        std::stable_sort(found.begin(), found.end(), [](const Shared &a, const Shared &b) { return a.at > b.at; });
        QList<Term::Composer::SideItem> items;
        for (const Shared &one : std::as_const(found)) {
            const QFileInfo file(one.path);
            const QString size = QLocale::c().formattedDataSize(file.size(), 1, QLocale::DataSizeTraditionalFormat);
            items << Term::Composer::SideItem{one.path, file.fileName(), {}, one.by + QStringLiteral(" · ") + size, {},
                                              [this, path = one.path] { openMedia(path); }};
        }
        return items;
    }

    // In whatever the system shows such files with.
    void openMedia(const QString &path) {
#ifdef __APPLE__
        const QString opener = QStringLiteral("open");
#else
        const QString opener = QStringLiteral("xdg-open");
#endif
        if (!QProcess::startDetached(opener, {path})) err(QStringLiteral("Could not open %1").arg(path));
    }

    // Where Pluminate is installed, matching PlumTerm's launch.rs.
    static QString findPluminate(bool allowLite = true) {
        QStringList candidates;
#ifdef __APPLE__
        const QString home = QDir::homePath();
        const QStringList apps = allowLite
            ? QStringList{QStringLiteral("Pluminate.app"), QStringLiteral("Pluminate (Lite).app")}
            : QStringList{QStringLiteral("Pluminate.app")};
        for (const QString &app : apps) {
            candidates << QStringLiteral("/Applications/") + app << home + QStringLiteral("/Applications/") + app;
        }
#elif defined(_WIN32)
        Q_UNUSED(allowLite)
        const QString localAppData = qEnvironmentVariable("LOCALAPPDATA");
        if (!localAppData.isEmpty()) candidates << QDir(localAppData).filePath(QStringLiteral("Pluminate/pluminate.exe"));
#else
        Q_UNUSED(allowLite)
        if (const QString onPath = QStandardPaths::findExecutable(QStringLiteral("pluminate")); !onPath.isEmpty())
            candidates << onPath;
        candidates << QDir::homePath() + QStringLiteral("/.local/bin/pluminate");
#endif
        for (const QString &c : std::as_const(candidates)) {
            if (QFileInfo::exists(c)) return c;
        }
        return {};
    }

    static bool launchPluminate(const QString &app, const QString &target) {
#ifdef __APPLE__
        return QProcess::startDetached(QStringLiteral("open"), {QStringLiteral("-a"), app, target});
#else
        return QProcess::startDetached(app, {target});
#endif
    }

    void openInPluminate(bool changes) {
        const QString target = m_req.dir;
        if (changes) {
            QDir d(target);
            QString git;
            for (int depth = 0; depth < 32; ++depth) {
                const QString cand = d.filePath(QStringLiteral(".git"));
                if (QFileInfo::exists(cand)) { git = cand; break; }
                if (!d.cdUp()) break;
            }
            const QString app = findPluminate(/*allowLite=*/false);
            if (!git.isEmpty() && !app.isEmpty() && launchPluminate(app, git)) return;
            // Fallback when Pluminate isn't installed: open the diff view in the chat.
            showDiff({});
            return;
        }
        const QString app = findPluminate(/*allowLite=*/true);
        if (!app.isEmpty() && QFileInfo(target).isDir() && launchPluminate(app, target)) return;
        m_copied = app.isEmpty()
            ? QStringLiteral("  Pluminate is not installed (pluminate.com/download.html)")
            : QStringLiteral("  Could not open folder in Pluminate");
        m_copiedAge.start();
        if (m_box.active()) m_box.refresh();
    }

    // For the right pane, gathered again only once the session has moved on.
    Term::Composer::Side sideContent() {
        const HarnessSession *s = m_sid.isEmpty() ? nullptr : m_orch->session(m_sid);
        if (!s) return {};
        const QString revision = s->timeline.isEmpty() ? QString()
            : QStringLiteral("%1/%2/%3").arg(s->timeline.size()).arg(s->timeline.last().id).arg(m_state == State::Idle);
        if (m_side.session == m_sid && m_side.revision == revision) return m_side;
        m_side = {m_sid, revision, {}, {}};
        for (const QJsonObject &file : changedFiles(s)) {
            const QString path = file.value(QStringLiteral("path")).toString();
            m_side.changes << Term::Composer::SideItem{path, path, counts(file), {}, diffLines(file, {}, 3000), {}};
        }
        m_side.media = sharedMedia(*s);
        return m_side;
    }

    void mediaCommand() {
        const HarnessSession *s = m_sid.isEmpty() ? nullptr : m_orch->session(m_sid);
        const QList<Term::Composer::SideItem> media = s ? sharedMedia(*s) : QList<Term::Composer::SideItem>();
        if (media.isEmpty()) return err(QStringLiteral("No images or videos shared in this session yet."));
        if (composer && m_box.showSide(Term::Composer::Media)) return;
        if (composer) {
            QList<Term::Choice> choices;
            for (const Term::Composer::SideItem &item : media) choices << Term::Choice{item.label, item.note, item.act};
            return m_box.pick(QStringLiteral("Media"), choices);
        }
        for (const Term::Composer::SideItem &item : media) err(item.key + QStringLiteral("  ") + item.note);
    }

    void diffCommand(const QString &arg) {
        const HarnessSession *s = m_sid.isEmpty() ? nullptr : m_orch->session(m_sid);
        const QList<QJsonObject> files = changedFiles(s);
        if (files.isEmpty()) return err(QStringLiteral("No changes recorded in this session yet."));
        if (composer && Term::Composer::sideFits()) { // beside the conversation, where there is room
            QStringList matching;
            for (const QJsonObject &file : files) {
                const QString path = file.value(QStringLiteral("path")).toString();
                if (!arg.isEmpty() && (arg == QLatin1String("all") || path.contains(arg, Qt::CaseInsensitive))) matching << path;
            }
            if (!arg.isEmpty() && matching.isEmpty()) return err(QStringLiteral("No changed file matches '%1'.").arg(arg));
            if (m_box.showSide(Term::Composer::Changes, matching)) return;
        }
        if (arg.isEmpty() && composer && files.size() > 1) {
            QList<Term::Choice> choices{{QStringLiteral("all"), QStringLiteral("%1 files").arg(files.size()),
                                         [this] { diffCommand(QStringLiteral("all")); }}};
            for (const QJsonObject &file : files) {
                choices << Term::Choice{file.value(QStringLiteral("path")).toString(), counts(file), [file] { showDiff(file); }};
            }
            return m_box.pick(QStringLiteral("Changes"), choices);
        }
        bool found = false;
        for (const QJsonObject &file : files) {
            if (!arg.isEmpty() && arg != QLatin1String("all")
                && !file.value(QStringLiteral("path")).toString().contains(arg, Qt::CaseInsensitive)) continue;
            showDiff(file);
            found = true;
        }
        if (!found) err(QStringLiteral("No changed file matches '%1'.").arg(arg));
    }

    static QStringList diffLines(const QJsonObject &file, const QString &indent = {}, int most = 500) {
        QStringList shown;
        // From the first hunk on: what comes before only repeats the name.
        QString rawDiff = file.value(QStringLiteral("diff")).toString();
        while (rawDiff.endsWith(QLatin1Char('\n'))) rawDiff.chop(1);
        const QStringList lines = rawDiff.split(QLatin1Char('\n'));
        bool inside = false;
        int n = 0;
        for (const QString &raw : lines) {
            inside = inside || raw.startsWith(QLatin1String("@@"));
            if (!inside || ++n > most) continue;
            const QString line = Term::sanitized(raw).replace(QLatin1Char('\t'), QLatin1String("    "));
            const char *code = line.startsWith(QLatin1String("@@")) ? "36"
                : line.startsWith(QLatin1Char('+'))                 ? "32"
                : line.startsWith(QLatin1Char('-'))                 ? "31"
                                                                    : "0";
            shown << indent + Term::paint(line, code);
        }
        if (n == 0) shown << indent + Term::paint(QStringLiteral("  no text to compare"), "2");
        if (n > most) shown << indent + Term::paint(QStringLiteral("  … %1 more lines").arg(n - most), "2");
        return shown;
    }

    static void showDiff(const QJsonObject &file) {
        QStringList shown{QString(), Term::paint(Term::sanitized(file.value(QStringLiteral("path")).toString()), "1")
                                         + QStringLiteral("  ") + Term::paint(counts(file), "2")};
        shown += diffLines(file);
        err(shown.join(QLatin1Char('\n')));
    }

    // The branch checked out in the project, read from git's own file: this is asked for on every repaint.
    QString branch() {
        if (m_branchAge.isValid() && m_branchAge.elapsed() < 1000) return m_branch;
        m_branchAge.start();
        m_branch.clear();
        const auto firstLine = [](const QString &path) {
            QFile f(path);
            return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readLine()).trimmed() : QString();
        };
        QDir dir(m_req.dir);
        while (!QFileInfo::exists(dir.filePath(QStringLiteral(".git")))) {
            if (!dir.cdUp()) return m_branch;
        }
        QString git = dir.filePath(QStringLiteral(".git"));
        if (QFileInfo(git).isFile()) git = dir.absoluteFilePath(firstLine(git).section(QStringLiteral("gitdir: "), 1)); // a worktree
        const QString head = firstLine(git + QStringLiteral("/HEAD"));
        const QString ref = QStringLiteral("ref: refs/heads/");
        m_branch = head.startsWith(ref) ? head.mid(ref.size()) : head.left(8);
        return m_branch;
    }

    static std::pair<int, int> parseShortstat(const QString &text) {
        static const QRegularExpression insRe(QStringLiteral("(\\d+)\\s+insertion"));
        static const QRegularExpression delRe(QStringLiteral("(\\d+)\\s+deletion"));
        const auto ins = insRe.match(text);
        const auto del = delRe.match(text);
        return {ins.hasMatch() ? ins.captured(1).toInt() : 0,
                del.hasMatch() ? del.captured(1).toInt() : 0};
    }

    // Tracked insertions/deletions against HEAD, refreshed asynchronously so repaints stay instant.
    void refreshDiff(const QString &dir) {
        if (dir.isEmpty()) {
            m_diffIns = m_diffDel = 0;
            return;
        }
        if (m_diffProc) return;
        if (m_diffDir == dir && m_diffAge.isValid() && m_diffAge.elapsed() < 2000) return;
        m_diffDir = dir;
        m_diffAge.start();
        auto *proc = new QProcess(this);
        m_diffProc = proc;
        proc->setWorkingDirectory(dir);
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("GIT_TERMINAL_PROMPT"), QStringLiteral("0"));
        proc->setProcessEnvironment(env);
        connect(proc, &QProcess::finished, this, [this, proc](int exitCode, QProcess::ExitStatus status) {
            if (m_diffProc == proc) m_diffProc = nullptr;
            int ins = 0, del = 0;
            if (status == QProcess::NormalExit && exitCode == 0) {
                std::tie(ins, del) = parseShortstat(QString::fromUtf8(proc->readAllStandardOutput()));
            }
            proc->deleteLater();
            if (ins != m_diffIns || del != m_diffDel) {
                m_diffIns = ins;
                m_diffDel = del;
                if (m_box.active()) m_box.refresh();
            }
        });
        connect(proc, &QProcess::errorOccurred, this, [this, proc] {
            if (m_diffProc == proc) m_diffProc = nullptr;
            proc->deleteLater();
        });
        proc->start(QStringLiteral("git"),
                    {QStringLiteral("--no-optional-locks"), QStringLiteral("diff"), QStringLiteral("HEAD"),
                     QStringLiteral("--shortstat")});
    }

    static QString compact(qint64 n) {
        if (n < 1000) return QString::number(n);
        if (n < 1000000) return QString::number(n / 1000.0, 'f', 1) + QLatin1Char('k');
        return QString::number(n / 1000000.0, 'f', 1) + QLatin1Char('M');
    }

    struct Used {
        QString agent, model;
        QString reported; // the model the CLI said it ran
        int runs = 0;
        qint64 in = 0, out = 0;
        double cost = 0;
        bool estimated = false; // the agent did not say, so the prompt's length stands in

        void add(const Used &other) {
            runs += other.runs;
            in += other.in;
            out += other.out;
            cost += other.cost;
            estimated |= other.estimated;
        }
        QString tokens() const {
            return (estimated ? QStringLiteral("~") : QString()) + QStringLiteral("↑%1 ↓%2").arg(compact(in), compact(out));
        }
    };

    struct Run {
        QString session;
        QDate day;
        Used used;
    };

    // Every run logged so far, by this program or the IDE. Lines are only ever added, so just the new ones are read.
    const QList<Run> &runs() {
        if (m_runsAge.isValid() && m_runsAge.elapsed() < 1000) return m_runs;
        m_runsAge.start();
        QFile f(AiDataPaths::runMetricsFile());
        if (f.size() < m_runsRead) {
            m_runs.clear();
            m_runsRead = 0;
        }
        if (f.size() == m_runsRead || !f.open(QIODevice::ReadOnly) || !f.seek(m_runsRead)) return m_runs;
        while (!f.atEnd()) {
            const QByteArray line = f.readLine();
            if (!line.endsWith('\n')) break; // still being written
            m_runsRead += line.size();
            const QJsonObject o = QJsonDocument::fromJson(line).object();
            if (o.isEmpty()) continue;
            Used used{o.value(QStringLiteral("provider")).toString(), o.value(QStringLiteral("model")).toString(), {}, 1};
            const qint64 in = o.value(QStringLiteral("inputTokens")).toInteger(-1);
            used.estimated = in < 0;
            used.reported = o.value(QStringLiteral("reportedModel")).toString();
            used.in = in < 0 ? o.value(QStringLiteral("estPromptTokens")).toInteger() : in;
            used.out = qMax<qint64>(0, o.value(QStringLiteral("outputTokens")).toInteger());
            used.cost = qMax(0.0, o.value(QStringLiteral("costUsd")).toDouble());
            m_runs << Run{o.value(QStringLiteral("sessionId")).toString(),
                          QDateTime::fromString(o.value(QStringLiteral("ts")).toString(), Qt::ISODate).date(), used};
        }
        return m_runs;
    }

    // Runs per agent and model, the busiest first.
    static QList<Used> perModel(const QList<Run> &runs) {
        QList<Used> rows;
        for (const Run &run : runs) {
            const auto row = std::find_if(rows.begin(), rows.end(), [&run](const Used &u) {
                return u.agent == run.used.agent && u.model == run.used.model;
            });
            if (row == rows.end()) rows << run.used;
            else row->add(run.used);
        }
        std::stable_sort(rows.begin(), rows.end(), [](const Used &a, const Used &b) { return a.in + a.out > b.in + b.out; });
        return rows;
    }

    void usageCommand() {
        m_runsAge.invalidate();
        QList<Run> session, today;
        for (const Run &run : runs()) {
            if (!m_sid.isEmpty() && run.session == m_sid) session << run;
            if (run.day == QDate::currentDate()) today << run;
        }
        const auto table = [](const QString &title, const QList<Run> &runs) {
            err(Term::paint(title, "1;36"));
            const QList<Used> rows = perModel(runs);
            if (rows.isEmpty()) err(Term::paint(QStringLiteral("  nothing yet"), "2"));
            for (const Used &u : rows) {
                err(QStringLiteral("  %1 %2 %3 %4%5")
                        .arg(Term::paint(u.agent.leftJustified(12), "36"),
                             (u.model.isEmpty() ? QStringLiteral("default model") : Term::sanitized(u.model)).leftJustified(28),
                             QStringLiteral("%1 run%2").arg(u.runs).arg(u.runs == 1 ? QString() : QStringLiteral("s")).leftJustified(9),
                             Term::paint(u.tokens(), "32"),
                             u.cost > 0 ? Term::paint(QStringLiteral("  $%1").arg(u.cost, 0, 'f', 2), "31") : QString()));
            }
        };
        table(QStringLiteral("This session"), session);
        table(QStringLiteral("Today, every project"), today);
        err(Term::paint(QStringLiteral("  ↑ tokens read, ↓ written, ~ estimated. Titles and file scouting are not counted."), "2"));
    }

    // The line under the box: only what is known.
    QList<Term::Button> facts() {
        const HarnessSession *s = m_orch && !m_sid.isEmpty() ? m_orch->session(m_sid) : nullptr;
        QList<Term::Button> facts{{QFileInfo(m_req.dir).fileName(), "1", {}}};
        const QString on = s && !s->worktreeBranch.isEmpty() ? s->worktreeBranch : branch();
        if (!on.isEmpty()) facts << Term::Button{on, "36", {}};
        // Who is working or worked last; before that, who was chosen.
        QString agent = m_cli ? cliLabel(*m_cli) : QStringLiteral("auto"), model = m_model;
        if (s && s->pendingProposal && (m_state != State::Idle || !m_cli)) {
            agent = cliLabel(s->pendingProposal->provider);
            model = s->pendingProposal->model;
        } else if (const auto &all = runs(); s) {
            const auto last = std::find_if(all.crbegin(), all.crend(), [this](const Run &run) { return run.session == m_sid; });
            if (last != all.crend() && (!m_cli || last->used.agent == agent)) {
                agent = last->used.agent;
                if (model.isEmpty()) model = last->used.model;
            }
        }
        QString who = model.isEmpty() ? agent : agent + QLatin1Char(' ') + model;
        // Claude's model name says enough by itself: "claude-sonnet".
        const QString claude = cliLabel(CliAgent::Claude);
        if (agent == claude && model.isEmpty() && m_orch) model = m_orch->reportedModel(m_sid);
        if (agent == claude && model.isEmpty()) {
            // Its own default: what the last such run turned out to be, this session's first.
            QString elsewhere;
            const auto &all = runs();
            for (auto run = all.crbegin(); run != all.crend() && model.isEmpty(); ++run) {
                if (run->used.agent != claude || !run->used.model.isEmpty()) continue;
                if (!m_sid.isEmpty() && run->session == m_sid) model = run->used.reported;
                if (elsewhere.isEmpty()) elsewhere = run->used.reported;
            }
            if (model.isEmpty()) model = elsewhere;
        }
        if (agent == claude && !model.isEmpty()) {
            who = model.startsWith(QLatin1String("claude-")) ? model : QStringLiteral("claude-") + model;
        }
        facts << Term::Button{who, "33", {}};
        facts << Term::Button{QStringLiteral("full auto"), "31", {}};
        if (s && s->totalInputTokens + s->totalOutputTokens > 0) {
            facts << Term::Button{QStringLiteral("↑%1 ↓%2").arg(compact(s->totalInputTokens), compact(s->totalOutputTokens)), "32", {}};
        }
        const auto working = std::count_if(m_parked.cbegin(), m_parked.cend(), [](const Parked &p) { return p.state != State::Idle; });
        if (working > 0) facts << Term::Button{QStringLiteral("%1 working in other tabs").arg(working), "36", {}};
        return facts;
    }

    QString working() const {
        // Not while a question is open, nor in the middle of a line of output.
        const HarnessSession *s = m_orch ? m_orch->session(m_sid) : nullptr;
        if (m_state != State::Running || m_midLine || !s) return {};
        QString what;
        if (m_orch->isThinkingUpPlan(m_sid)) {
            what = QStringLiteral("Thinking through the steps");
            if (s->pendingProposal) what += QStringLiteral(" with ") + cliLabel(s->pendingProposal->provider);
            return what + QStringLiteral("…");
        }
        const TaskPlan *plan = m_orch->plan(m_sid);
        if (plan && plan->steps.size() > 1 && s->state == SessionRunState::Running) {
            const int running = plan->count(PlanStep::State::Running), over = int(plan->steps.size()) - running - plan->count(PlanStep::State::Waiting);
            return QStringLiteral("%1 of %2 steps done%3…").arg(over).arg(plan->steps.size())
                .arg(running > 1 ? QStringLiteral(", %1 running side by side").arg(running) : QString());
        }
        switch (s->state) {
        case SessionRunState::Running: what = QStringLiteral("Working"); break;
        case SessionRunState::Reviewing: what = QStringLiteral("Reviewing"); break;
        case SessionRunState::Fixing: what = QStringLiteral("Fixing"); break;
        case SessionRunState::Verifying: what = QStringLiteral("Verifying"); break;
        case SessionRunState::Compacting: what = QStringLiteral("Compacting the context"); break;
        case SessionRunState::Completed:
        case SessionRunState::Error: return {}; // its closing line is being printed
        default: return QStringLiteral("Preparing…");
        }
        if (s->pendingProposal) what += QStringLiteral(" with ") + cliLabel(s->pendingProposal->provider);
        return what + QStringLiteral("…");
    }

    void stepsCommand(const QString &arg) {
        if (arg == QLatin1String("on") || arg == QLatin1String("off")) {
            m_orch->setPlanSteps(arg == QLatin1String("on"));
        } else if (!arg.isEmpty()) {
            return err(QStringLiteral("Usage: /steps [on|off]"));
        }
        err(Term::paint(m_orch->config().planSteps ? QStringLiteral("  larger requests are split into steps, side by side where they can be")
                                                   : QStringLiteral("  every request runs in one piece"), "2"));
    }

    // The plan at work, as it stands.
    QList<Term::Composer::Step> planRows() const {
        const TaskPlan *plan = m_orch && m_state == State::Running ? m_orch->plan(m_sid) : nullptr;
        QList<Term::Composer::Step> rows;
        if (!plan || plan->steps.size() < 2) return rows;
        for (const PlanStep &step : plan->steps) rows << stepRow(step, plan->sequential());
        return rows;
    }

    Term::Composer::Step stepRow(const PlanStep &step, bool sequential) const {
        const qint64 end = step.endedMs ? step.endedMs : QDateTime::currentMSecsSinceEpoch();
        QStringList note;
        if (step.provider) note << cliLabel(*step.provider) + (step.simple && !step.model.isEmpty() ? QLatin1Char(' ') + step.model.section(QLatin1Char('/'), -1) : QString());
        if (step.startedMs) note << duration(end - step.startedMs);
        switch (step.state) {
        case PlanStep::State::Running:
            if (!step.activity.isEmpty()) {
                TimelineEvent ev;
                ev.title = step.activity.section(QLatin1Char('\n'), 0, 0);
                ev.detail = step.activity.section(QLatin1Char('\n'), 1);
                note << Term::toolLine(ev, m_req.dir, 60, false);
            }
            return {QString(), "36", step.title, note.join(QStringLiteral(" · "))};
        case PlanStep::State::Done:
            if (!step.note.isEmpty()) note << step.note;
            return {QStringLiteral("✓"), "32", step.title, note.join(QStringLiteral(" · "))};
        case PlanStep::State::Failed: return {QStringLiteral("✗"), "31", step.title, step.note};
        case PlanStep::State::Held: return {QStringLiteral("–"), "33", step.title, step.note};
        case PlanStep::State::Waiting: break;
        }
        if (!sequential && !step.after.isEmpty()) {
            QStringList after;
            for (int n : step.after) after << QString::number(n + 1);
            note << QStringLiteral("after ") + after.join(QStringLiteral(", "));
        }
        return {QStringLiteral("○"), "2", step.title, note.join(QStringLiteral(" · "))};
    }

    void finishTurn(int code) {
        m_spinner.stop();
        endLine();
        m_markdown.reset();
        applyLater(m_sid);
        m_state = State::Idle;
        m_lastCode = code;
        startHeldGitActions();
        if (m_req.chat) next();
        else quit(code);
    }

    void quit(int code) {
        cancelVoice(); // no recorder is left running
        m_code = code;
        m_heldGit.clear();
        m_deferredConfirms.clear();
        if (m_git && m_git->busy()) {
            if (m_quitting) return;
            m_quitting = true;
            m_git->cancel();
            if (m_git->busy()) {
                // Wait briefly for an in-flight `git merge --abort` to finish before leaving the loop.
                QTimer::singleShot(5000, this, [this] { m_app.quit(); });
                return;
            }
        }
        m_app.quit();
    }

    bool othersRunning() const {
        return std::any_of(m_parked.cbegin(), m_parked.cend(), [](const Parked &p) { return p.state != State::Idle; });
    }

    // Leaving stops every agent, so with some in other tabs it has to be asked for twice.
    void leave(int code) {
        const bool working = composer && m_state != State::Idle;
        if (composer && (working || othersRunning()) && !m_leaveWarned) {
            m_leaveWarned = true;
            err(working ? QStringLiteral("An agent is still working. /exit again stops it and leaves.")
                        : QStringLiteral("Agents are still working in other tabs. Leave again to stop them."));
            return;
        }
        if (working) return interrupted(SIGTERM);
        m_input.cancel();
        endLine();
        quit(code);
    }

    // Sets the current tab aside, its run carrying on.
    void park() {
        if (m_sid.isEmpty() && !m_queue.isEmpty()) newSession();
        if (m_sid.isEmpty() || (m_state == State::Idle && m_queue.isEmpty())) return;
        if (m_state == State::Asking) m_box.dismiss();
        Parked parked;
        parked.markdown = std::exchange(m_markdown, {});
        parked.thinking = std::exchange(m_thinking, std::nullopt);
        parked.tally = std::exchange(m_tally, {});
        parked.state = m_state;
        parked.findings = m_findings;
        parked.unverified = m_unverified;
        parked.declined = m_declined;
        parked.queue = m_queue;
        parked.proposal = m_proposal;
        parked.turn = m_turn;
        m_parked.insert(m_sid, parked);
        m_queue.clear();
        m_state = State::Idle;
    }

    void unpark(const QString &id) {
        if (!m_parked.contains(id)) return;
        const Parked parked = m_parked.take(id);
        m_markdown = parked.markdown;
        m_thinking = parked.thinking;
        // Printed from where this tab was left, but counted up to now.
        m_tally = parked.tally;
        for (const auto &print : parked.missed) print();
        m_state = parked.state;
        m_findings = parked.findings;
        m_unverified = parked.unverified;
        m_declined = parked.declined;
        m_queue = parked.queue;
        m_proposal = parked.proposal;
        m_turn = parked.turn;
        if (m_state == State::Asking) ask(m_proposal);
    }

    void ask(const RouteProposal &proposal) {
        m_state = State::Asking;
        // Ctrl-R is ignored while a question is up, so what was said is written down now.
        if (m_voice == Voice::Recording) finishRecording();
        Term::Spinner::clear();
        const QString model = proposal.model.isEmpty() ? QString() : QStringLiteral(" · ") + proposal.model;
        const TaskPlan *plan = m_orch->plan(m_sid);
        const QString question = plan && plan->steps.size() > 1 ? QStringLiteral("Run these %1 steps?").arg(plan->steps.size())
                                                                : QStringLiteral("Run with %1%2?").arg(cliLabel(proposal.provider), model);
        if (composer) m_box.ask(question);
        else m_input.ask((question + QStringLiteral(" [Y/n] ")).toUtf8(), false);
    }

    // Rings the terminal's bell, and asks for a desktop notification where the terminal has them (OSC 9).
    void alert(const QString &id, const QString &what) {
        if (!composer) return;
        const HarnessSession *s = m_orch->session(id);
        const QString title = Term::sanitized(s ? s->title : id).simplified();
        std::fputs(QStringLiteral("\x1b]9;pluminate-ai: “%1” %2\x07\x07").arg(title, what).toUtf8().constData(), stderr);
        std::fflush(stderr);
    }

    // News from another tab, gone once this one has been left.
    static void passing(const QString &text) {
        if (composer) composer->print(text, false);
        else err(text);
    }

    void notice(const QString &id, const QString &what) {
        alert(id, what);
        const HarnessSession *s = m_orch->session(id);
        if (!composer) endLine(); // the box prints above the line being written
        passing(Term::paint(QStringLiteral("  “%1” %2 · click it to look, or /resume").arg(Term::sanitized(s ? s->title : id), what), "33"));
    }

    // A parked tab's run is over: start what was queued behind it, or say it is done.
    void settledElsewhere(const QString &id) {
        Parked &parked = m_parked[id];
        parked.state = State::Idle;
        applyLater(id);
        const HarnessSession *s = m_orch->session(id);
        const SessionRunState state = s ? s->state : SessionRunState::Error;
        // The reply's last line often has no newline, and must not be carried into another tab.
        parked.missed << [this, line = parked.declined ? QString() : outcome(state, parked.findings, parked.unverified, parked.turn.elapsed(),
                                                                             parked.tally, s)] {
            endLine();
            m_markdown.reset();
            conclude(line);
        };
        startHeldGitActions();
        if (parked.queue.isEmpty()) return notice(id, QStringLiteral("has finished"));
        if (gitBlocking(sessionFolder(id))) return;
        dispatchParkedQueue(id);
    }

    void dispatchParkedQueue(const QString &id) {
        if (!m_parked.contains(id)) return;
        Parked &parked = m_parked[id];
        if (parked.state != State::Idle || parked.queue.isEmpty()) return;
        if (gitBlocking(sessionFolder(id))) return;
        const HarnessSession *s = m_orch->session(id);
        const QString text = parked.queue.takeFirst();
        parked.state = State::Running;
        parked.findings = 0;
        parked.unverified = parked.declined = false;
        parked.turn.start();
        parked.tally = tallyFrom(s);
        parked.missed << [this, text] { echo(text); };
        QTimer::singleShot(0, this, [this, id, text] {
            if (m_parked.contains(id)) {
                if (!send(id, text)) {
                    m_parked[id].state = State::Idle;
                    startHeldGitActions();
                }
            } else if (id == m_sid) {
                if (!send(id, text)) finishTurn(Busy);
            }
        });
    }

    void answer(const QString &text) {
        m_spinner.restart(); // the wait for an answer is not working time
        m_turn.start();
        const QString reply = text.trimmed().toLower();
        m_state = State::Running;
        if (reply.isEmpty() || reply.startsWith(QLatin1Char('y'))) {
            confirmOrDefer(m_sid, m_proposal);
        } else {
            m_declined = true;
            if (composer) err(Term::paint(QStringLiteral("  Not run."), "2"));
            m_orch->cancelPendingRoute(m_sid);
        }
    }

    void interrupted(int sig) {
        if (m_quitting) return;
        if (composer && sig == SIGINT && m_box.copySelected()) return; // once: the next one stops or leaves
        if (composer && sig == SIGINT && m_box.closeList()) return;
        if (sig == SIGINT && dropVoice()) return;
        if (m_state == State::Idle) {
            if (composer && sig == SIGINT && !m_box.empty()) return m_box.setDraft(QString());
            if (sig == SIGINT && m_req.chat) {
                if (m_exitConfirmAge.isValid() && m_exitConfirmAge.elapsed() < 3000) {
                    m_exitConfirmAge.invalidate();
                    return leave(m_lastCode);
                }
                m_exitConfirmAge.start();
                if (composer) {
                    m_box.refresh();
                    QTimer::singleShot(3050, this, [this] {
                        if (composer) m_box.refresh();
                    });
                } else {
                    err(QStringLiteral("Press Ctrl-C again to exit"));
                }
                return;
            }
            m_input.cancel();
            endLine();
            quit(Interrupted);
            return;
        }
        m_stopping = true;
        m_deferredConfirms.remove(m_sid);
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
        // Scouting and summaries have no run to stop: replacing the engine ends them too,
        // unless other tabs or a background git action need it.
        if (!othersRunning() && (!m_git || !m_git->busy())) {
            m_orch.reset();
            open();
            m_orch->openSession(m_sid);
        }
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
        if (!m_declined) conclude(outcome(SessionRunState::Interrupted, 0, false, m_turn.elapsed(), m_tally, m_orch->session(m_sid)));
        finishTurn(Interrupted);
    }

    void settled() {
        const HarnessSession *s = m_orch->session(m_sid);
        const SessionRunState state = s ? s->state : SessionRunState::Error;
        int code = state != SessionRunState::Completed ? Failed
            : (m_findings > 0 || m_unverified || !m_tally.held.isEmpty()) ? Unresolved
                                                       : Ok;
        if (m_declined || state == SessionRunState::Interrupted) code = Interrupted;
        endLine();
        if (m_req.json) {
            done(state);
        } else if (!m_req.chat) {
            err(QStringLiteral("Session %1: %2").arg(m_sid, sessionRunStateLabel(state)));
        } else if (!m_declined) {
            conclude(outcome(state, m_findings, m_unverified, m_turn.elapsed(), m_tally, s));
        }
        if (m_req.chat && !m_req.json && composer && state == SessionRunState::Completed && m_queue.isEmpty()) {
            requestSuggestion(m_sid);
        }
        finishTurn(code);
    }

    void requestSuggestion(const QString &id) {
        if (!m_orch || id.isEmpty()) return;
        const quint64 gen = ++m_suggestionGen[id];
        m_suggestions.remove(id);
        m_orch->suggestNextMessage(id, [this, id, gen](const QString &suggestion) {
            if (m_quitting || m_suggestionGen.value(id) != gen) return;
            if (suggestion.isEmpty()) return;
            m_suggestions.insert(id, suggestion);
            if (composer && id == m_sid) m_box.refresh();
        });
    }

    static Tally tallyFrom(const HarnessSession *s) {
        Tally tally;
        if (s) {
            tally.in = s->totalInputTokens;
            tally.out = s->totalOutputTokens;
        }
        return tally;
    }

    static QString duration(qint64 ms) {
        const qint64 s = qMax<qint64>(1, (ms + 500) / 1000);
        if (s < 60) return QStringLiteral("%1s").arg(s);
        if (s < 3600) return QStringLiteral("%1m %2s").arg(s / 60).arg(s % 60);
        return QStringLiteral("%1h %2m").arg(s / 3600).arg(s / 60 % 60);
    }

    // The line that ends a turn, saying plainly how it went.
    static QString outcome(SessionRunState state, int findings, bool unverified, qint64 ms, const Tally &tally, const HarnessSession *s) {
        const QString time = duration(ms);
        QString line;
        if (state == SessionRunState::Interrupted) {
            line = Term::paint(QStringLiteral("■ Stopped after %1").arg(time), "1;33");
        } else if (state != SessionRunState::Completed) {
            line = Term::paint(QStringLiteral("✗ Failed after %1").arg(time), "1;31");
        } else if (findings > 0) {
            line = Term::paint(QStringLiteral("▲ Finished in %1 with %2 open review finding%3").arg(time).arg(findings)
                                   .arg(findings == 1 ? QString() : QStringLiteral("s")), "1;33");
        } else if (!tally.held.isEmpty()) {
            line = Term::paint(QStringLiteral("▲ Finished in %1, but “%2” was held back").arg(time, Term::sanitized(tally.held)), "1;33");
        } else if (unverified) {
            line = Term::paint(QStringLiteral("▲ Finished in %1, but not everything is verified").arg(time), "1;33");
        } else if (!tally.replied && tally.files.isEmpty()) {
            line = Term::paint(QStringLiteral("▲ Ended after %1 without an answer").arg(time), "1;33");
        } else {
            line = Term::paint(QStringLiteral("✓ Done in %1").arg(time), "1;32");
        }
        QString more;
        if (!tally.files.isEmpty()) {
            more += tally.files.size() == 1 ? QStringLiteral(" · 1 file changed") : QStringLiteral(" · %1 files changed").arg(tally.files.size());
        }
        if (s && s->totalInputTokens + s->totalOutputTokens > tally.in + tally.out) {
            more += QStringLiteral(" · ↑%1 ↓%2").arg(compact(s->totalInputTokens - tally.in), compact(s->totalOutputTokens - tally.out));
        }
        return line + Term::paint(more, "2");
    }

    void conclude(const QString &line) {
        if (line.isEmpty() || !m_req.chat || m_req.json) return;
        begin(Block::Event);
        err(line);
    }

    // Ends what was being printed, with a blank line if something else follows.
    void begin(Block block) {
        endLine();
        if (m_req.chat && !m_req.json && m_tally.block != Block::None && (m_tally.block != block || block == Block::Event)) err(QString());
        m_tally.block = block;
    }

    void done(SessionRunState state) {
        const HarnessSession *s = m_orch->session(m_sid);
        json(QStringLiteral("done"), {{QStringLiteral("session"), m_sid},
                                      {QStringLiteral("state"), sessionRunStateId(state)},
                                      {QStringLiteral("reviewFindings"), m_findings},
                                      {QStringLiteral("verified"), !m_unverified},
                                      {QStringLiteral("held"), m_tally.held},
                                      {QStringLiteral("inputTokens"), s ? s->totalInputTokens : 0},
                                      {QStringLiteral("outputTokens"), s ? s->totalOutputTokens : 0},
                                      {QStringLiteral("costUsd"), s ? s->totalCostUsd : 0.0}});
    }

    void endThinking() {
        if (!m_thinking) return;
        const QString rest = std::exchange(m_thinking, std::nullopt)->trimmed();
        if (!rest.isEmpty()) thought(rest);
    }

    static void thought(const QString &line) {
        const QString text = Term::sanitized(line).remove(QLatin1String("**")).trimmed();
        if (!text.isEmpty()) err(Term::paint(QStringLiteral("  ") + text, "2;3"));
    }

    void showThinking(const QString &delta) {
        if (!m_req.chat || !m_orch->config().showReasoning) return;
        if (!m_thinking) {
            begin(Block::Thinking);
            err(Term::paint(QStringLiteral("✻ Thinking"), "2;35"));
            m_thinking = QString();
        }
        *m_thinking += delta;
        for (qsizetype i; (i = m_thinking->indexOf(QLatin1Char('\n'))) >= 0;) {
            const QString line = m_thinking->left(i);
            m_thinking->remove(0, i + 1); // first: printing draws what is left of it
            thought(line);
        }
    }

    void endLine() {
        endThinking();
        const QString rest = m_markdown.flush();
        if (!rest.isEmpty()) out(rest);
        if (m_midLine) out(QStringLiteral("\n"));
        m_midLine = false;
    }

    void connectOrchestrator() {
        HarnessOrchestrator *orch = m_orch.get();
        connect(orch, &HarnessOrchestrator::memoriesSuggested, this, [](int count) {
            err(Term::paint(QStringLiteral("  %1 memory suggestion(s) waiting · /memory shows them").arg(count), "2"));
        });
        connect(orch, &HarnessOrchestrator::liveTextDelta, this, [this](const QString &id, const QString &delta) {
            if (id != m_sid && !m_parked.contains(id)) return;
            if (m_req.json) {
                if (id == m_sid) json(QStringLiteral("delta"), {{QStringLiteral("text"), delta}});
                return;
            }
            // Reviewers and verifiers answer with a report; its card is printed instead.
            const HarnessSession *s = m_orch->session(id);
            if (!s || (s->state != SessionRunState::Running && s->state != SessionRunState::Fixing)) return;
            if (id != m_sid) m_parked[id].missed << [this, delta] { showDelta(delta); };
            else showDelta(delta);
        });
        connect(orch, &HarnessOrchestrator::liveReasoningDelta, this, [this](const QString &id, const QString &delta) {
            if (m_req.json || (id != m_sid && !m_parked.contains(id))) return; // JSON has it as an event
            const HarnessSession *s = m_orch->session(id);
            if (!s || (s->state != SessionRunState::Running && s->state != SessionRunState::Fixing)) return;
            if (id != m_sid) m_parked[id].missed << [this, delta] { showThinking(delta); };
            else showThinking(delta);
        });
        connect(orch, &HarnessOrchestrator::timelineEventAdded, this, [this](const QString &id, const TimelineEvent &ev) {
            if (id != m_sid && !m_parked.contains(id)) return;
            int &findings = id == m_sid ? m_findings : m_parked[id].findings;
            bool &unverified = id == m_sid ? m_unverified : m_parked[id].unverified;
            if (ev.kind == TimelineEventKind::ReviewFindings) findings = ev.meta.value(QStringLiteral("findingsCount")).toInt();
            if (ev.kind == TimelineEventKind::VerifyReport) unverified = !ev.meta.value(QStringLiteral("complete")).toBool();
            Tally &tally = id == m_sid ? m_tally : m_parked[id].tally;
            if (ev.kind == TimelineEventKind::AssistantText) tally.replied = true;
            if (ev.meta.value(QStringLiteral("over")).toBool()) {
                for (const QJsonValue &step : ev.meta.value(QStringLiteral("plan")).toArray()) {
                    if (step[QStringLiteral("state")].toString() == QLatin1String("held")) tally.held = step[QStringLiteral("title")].toString();
                }
            }
            for (const QJsonValue &file : ev.meta.value(QStringLiteral("files")).toArray()) {
                tally.files << file.toObject().value(QStringLiteral("path")).toString();
            }
            if (id != m_sid) m_parked[id].missed << [this, ev] { showEvent(ev); };
            else showEvent(ev);
        });
        connect(orch, &HarnessOrchestrator::routeProposed, this, [this](const QString &id, const RouteProposal &proposal) {
            if (id != m_sid && !m_parked.contains(id)) return;
            // Answered from the event loop, after the orchestrator has finished proposing.
            QTimer::singleShot(0, this, [this, id, proposal] {
                if (m_req.yes) {
                    confirmOrDefer(id, proposal);
                } else if (id != m_sid) {
                    if (!m_parked.contains(id)) return;
                    m_parked[id].proposal = proposal;
                    m_parked[id].state = State::Asking;
                    notice(id, QStringLiteral("needs an answer"));
                } else {
                    m_proposal = proposal;
                    if (m_closed) answer(QStringLiteral("n"));
                    else ask(proposal);
                }
            });
        });
        connect(orch, &HarnessOrchestrator::sessionSettled, this, [this](const QString &id) {
            if (m_stopping) return;
            if (id == m_sid && m_state != State::Idle) {
                if (m_turn.elapsed() > 10000) alert(id, QStringLiteral("has finished")); // a quick reply is seen anyway
                settled();
            } else if (m_parked.value(id).state != State::Idle) {
                settledElsewhere(id);
            } else {
                startHeldGitActions();
            }
        });
    }

    void showDelta(QString delta) {
        if (m_req.chat && m_tally.block != Block::Text) {
            while (delta.startsWith(QLatin1Char('\n'))) delta.remove(0, 1); // the blank line is already there
            if (delta.isEmpty()) return;
            begin(Block::Text);
        }
        if (composer || Term::styled(STDOUT_FILENO)) { // the box needs whole lines
            const QString ready = m_markdown.feed(delta);
            if (!ready.isEmpty()) out(ready);
        } else {
            out(delta);
            m_midLine = !delta.endsWith(QLatin1Char('\n'));
        }
    }

    void showEvent(const TimelineEvent &ev) {
        if (m_req.json) {
            json(QStringLiteral("event"), {{QStringLiteral("event"), ev.toJson()}});
            return;
        }
        switch (ev.kind) {
        case TimelineEventKind::UserMessage:
        case TimelineEventKind::Reasoning:
            break;
        case TimelineEventKind::AssistantText: // already streamed, unless other steps were at work too
            if (!ev.meta.value(QStringLiteral("whole")).toBool()) break;
            stepTitle(ev);
            m_tally.block = Block::None; // the answer belongs to its title
            showDelta(ev.body);
            endLine();
            m_markdown.reset();
            m_tally.block = Block::Event;
            break;
        case TimelineEventKind::ToolCall:
            if (ev.meta.value(QStringLiteral("quiet")).toBool()) break;
            begin(Block::Tools);
            err(Term::toolLine(ev, m_req.dir, composer ? Term::Composer::columns() - 1 : 200));
            break;
        case TimelineEventKind::ChangesDiff: {
            begin(Block::Event);
            err(Term::paint(QStringLiteral("◆ ") + Term::sanitized(ev.title), "1;36"));
            for (const QJsonValue &v : ev.meta.value(QStringLiteral("files")).toArray()) {
                const QJsonObject file = v.toObject();
                const QString path = Term::sanitized(file.value(QStringLiteral("path")).toString());
                const QString stats = QStringLiteral("  %1 %2").arg(
                    Term::paint(QStringLiteral("+%1").arg(file.value(QStringLiteral("ins")).toInt()), "32"),
                    Term::paint(QStringLiteral("−%1").arg(file.value(QStringLiteral("del")).toInt()), "31"));
                if (composer) {
                    const QString closed = QStringLiteral("  ") + Term::paint(QStringLiteral("▸ "), "2") + path + stats;
                    const QString open = QStringLiteral("  ") + Term::paint(QStringLiteral("▾ "), "36") + Term::paint(path, "1") + stats;
                    composer->printCollapsible(closed, open, diffLines(file, QStringLiteral("    ")).join(QLatin1Char('\n')));
                } else {
                    err(QStringLiteral("  ") + path + stats);
                }
            }
            if (m_req.chat) {
                err(Term::paint(composer ? QStringLiteral("  click a file to expand, or /diff")
                                         : QStringLiteral("  /diff shows the changes"), "2"));
            }
            break;
        }
        case TimelineEventKind::SystemNotice:
        case TimelineEventKind::CompactionMarker:
            if (ev.meta.value(QStringLiteral("starts")).toBool()) {
                stepTitle(ev);
                m_tally.block = Block::None;
                break;
            }
            if (ev.meta.contains(QStringLiteral("plan"))) return showPlan(ev);
            // Housekeeping: said quietly, and right under the prompt when it comes first.
            if (!m_req.chat) return showCard(ev);
            if (m_tally.block == Block::Prompt) endLine();
            else begin(Block::Event);
            err(Term::paint(QStringLiteral("◆ ") + Term::sanitized(ev.title), "2"));
            if (!ev.collapsed && !ev.body.isEmpty()) {
                for (const QString &line : Term::sanitized(ev.body).split(QLatin1Char('\n'))) err(Term::paint(QStringLiteral("  ") + line, "2"));
            }
            break;
        case TimelineEventKind::RouteProposed:
            endLine();
            m_tally.block = Block::Prompt;
            err(Term::paint(QStringLiteral("◆ %1%2 · %3 task")
                                .arg(ev.provider ? cliLabel(*ev.provider) : QStringLiteral("auto"),
                                     ev.model.isEmpty() ? QString() : QStringLiteral(" · ") + ev.model,
                                     ev.meta.value(QStringLiteral("complexity")).toString()), "2"));
            break;
        default: showCard(ev);
        }
    }

    void stepTitle(const TimelineEvent &ev) {
        begin(Block::Event);
        QString who = ev.provider ? cliLabel(*ev.provider) : QString();
        if (!ev.model.isEmpty()) who += QLatin1Char(' ') + ev.model;
        else if (!ev.body.isEmpty() && ev.kind == TimelineEventKind::SystemNotice) who = ev.body;
        err(Term::paint(QStringLiteral("▸ ") + Term::sanitized(ev.title), "1;36")
            + (who.isEmpty() ? QString() : Term::paint(QStringLiteral(" · ") + Term::sanitized(who), "2")));
    }

    void showPlan(const TimelineEvent &ev) {
        const bool over = ev.meta.value(QStringLiteral("over")).toBool();
        if (m_tally.block == Block::Prompt && !over) endLine();
        else begin(Block::Event);
        if (!over) m_tally.block = Block::Event;
        err(Term::paint(QStringLiteral("◆ ") + Term::sanitized(ev.title), over ? "1;36" : "2"));
        // While it runs, the list stays above the box.
        if (!over && composer && m_orch->config().orchestratorMode != OrchestratorMode::Suggest) return;
        for (const QString &line : Term::sanitized(ev.body).split(QLatin1Char('\n'))) {
            const QString mark = line.left(1), rest = line.mid(1);
            const char *code = mark == QStringLiteral("✓") ? "32" : mark == QStringLiteral("✗") ? "31" : mark == QStringLiteral("–") ? "33" : "2";
            const qsizetype note = rest.indexOf(QStringLiteral(" — "));
            err(QStringLiteral("  ") + Term::paint(mark, code) + (note < 0 ? rest : rest.left(note) + Term::paint(rest.mid(note), "2")));
        }
    }

    void showCard(const TimelineEvent &ev) {
        begin(Block::Event);
        const bool bad = ev.kind == TimelineEventKind::Error;
        const bool open = (ev.kind == TimelineEventKind::VerifyReport && !ev.meta.value(QStringLiteral("complete")).toBool())
            || (ev.kind == TimelineEventKind::ReviewFindings && ev.meta.value(QStringLiteral("findingsCount")).toInt() > 0);
        // Titles are cyan; only the mark says that something is left open.
        err(Term::paint(bad ? QStringLiteral("✗ ") : QStringLiteral("◆ "), bad ? "1;31" : open ? "1;33" : "1;36")
            + Term::paint(Term::sanitized(ev.title), bad ? "1;31" : "1;36"));
        if (ev.body.isEmpty()) return;
        if (!composer) return err(Term::sanitized(ev.body));
        Term::Markdown markdown; // the reports quote code
        QString body = markdown.feed(ev.body + QLatin1Char('\n'));
        body.chop(1);
        static const QRegularExpression mark(QStringLiteral("^([✓✗]) "), QRegularExpression::MultilineOption);
        for (qsizetype at = 0;;) {
            const auto m = mark.match(body, at);
            if (!m.hasMatch()) break;
            const QString painted = Term::paint(m.captured(1), m.captured(1) == QStringLiteral("✓") ? "32" : "31");
            body.replace(m.capturedStart(1), 1, painted);
            at = m.capturedStart(1) + painted.size();
        }
        err(body);
    }

    // Finished sessions should not pile up as tabs in the IDE, nor blank ones at all.
    void cleanUp() {
        m_heldGit.clear();
        m_deferredConfirms.clear();
        if (m_git) {
            m_git->cancel();
            m_git.reset();
        }
        if (!m_orch) return;
        for (const QString &id : m_later.keys()) applyLater(id);
        QStringList blank;
        for (const QString &id : std::as_const(m_mine)) {
            const HarnessSession *s = m_orch->session(id);
            if (!s) continue;
            if (s->turns.isEmpty() && s->timeline.isEmpty()) blank << id;
            else if (m_orch->openTabIds().size() > 1) m_orch->closeSessionTab(id, true, false); // nobody would be left to hear
        }
        m_orch.reset();
        for (const QString &id : std::as_const(blank)) HarnessSessionStore().deleteSession(id);
    }

    QCoreApplication &m_app;
    const Request m_req;
    const bool m_interactive;
    std::unique_ptr<HarnessOrchestrator> m_orch;
    std::unique_ptr<GitActions> m_git;
    QList<GitJob> m_gitJobs;
    QList<GitJob> m_heldGit;
    QMap<QString, RouteProposal> m_deferredConfirms;
    QString m_gitProgress;
    QString m_gitResult;
    bool m_gitResultOk = true;
    QElapsedTimer m_gitResultAge;
    bool m_quitting = false;
    Input m_input;
    Term::Spinner m_spinner;
    Term::Composer m_box;
    VoiceRecorder m_recorder;
    SpeechToText m_speech;
    Voice m_voice = Voice::Off;
    bool m_voiceReady = false;
    bool m_voiceSend = false; // Enter ended the recording
    int m_voiceRun = 0; // tells a late correction from the one awaited
    qint64 m_received = 0; // of the model download
    qint64 m_total = 0;
    QElapsedTimer m_turn;
    Term::Markdown m_markdown;
    std::optional<CliAgent> m_cli;
    QString m_model;
    std::optional<ReasoningEffort> m_effort;
    bool m_overridden = false; // a command changed the three above
    bool m_learning = false;   // /memory update is waiting for its answer
    QStringList m_listed;      // what /resume last showed, by number
    QMap<QString, bool> m_options; // chosen before the session exists
    QMap<QString, Parked> m_parked; // by session id
    QMap<QString, Later> m_later;   // by session id
    QMap<QString, QString> m_suggestions; // next-message ghost text, by session id
    QMap<QString, quint64> m_suggestionGen; // invalidates in-flight suggestion requests
    std::optional<QString> m_budget; // chosen since the settings were last read
    QMap<QString, Term::Composer::Page> m_pages; // what other tabs had on screen, by session id
    QElapsedTimer m_scroll;             // moves the long tab titles
    bool m_leaveWarned = false;
    QSet<QString> m_opened;       // sessions that have been on screen in this run
    QList<SessionSummary> m_tabs; // as of m_tabsAge
    QList<SessionSummary> m_history; // previous sessions in this folder, as of m_tabsAge
    QElapsedTimer m_tabsAge;
    QSet<QString> m_existing;
    QSet<QString> m_mine; // sessions this process created
    QString m_sid;
    QStringList m_queue;  // typed while a prompt was running
    Tally m_tally;
    QString m_copied;       // said under the box for a moment
    QElapsedTimer m_copiedAge;
    QElapsedTimer m_exitConfirmAge; // first Ctrl-C arms exit confirmation
    QStringList m_images;   // by the number of their placeholder, from 1
    QStringList m_attached; // go with the next prompt, having no placeholder
    Term::Composer::Side m_side; // what the right pane shows
    std::optional<QString> m_thinking; // the thought still being written; none while there is no thinking
    QString m_branch;       // as of m_branchAge
    QElapsedTimer m_branchAge;
    int m_diffIns = 0;      // as of m_diffAge
    int m_diffDel = 0;
    QString m_diffDir;
    QElapsedTimer m_diffAge;
    QProcess *m_diffProc = nullptr;
    QList<Run> m_runs;      // as of m_runsAge
    qint64 m_runsRead = 0;  // bytes of the log
    QElapsedTimer m_runsAge;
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
    // On Windows Qt shows --help in a message box when there is no console window, which waits for a click.
    qputenv("QT_COMMAND_LINE_PARSER_NO_GUI_MESSAGE_BOXES", "1");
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
    const QCommandLineOption imageOpt(QStringLiteral("image"), QStringLiteral("Attach an image to the prompt; can be repeated."), QStringLiteral("file"));
    const QCommandLineOption reviewOpt(QStringLiteral("review"), QStringLiteral("Review the changes afterwards."));
    const QCommandLineOption verifyOpt(QStringLiteral("verify"), QStringLiteral("Verify the result afterwards."));
    const QCommandLineOption yesOpt({QStringLiteral("y"), QStringLiteral("yes")}, QStringLiteral("Accept the proposed route."));
    const QCommandLineOption jsonOpt(QStringLiteral("json"), QStringLiteral("One JSON object per line on stdout."));
    const QCommandLineOption printOpt({QStringLiteral("p"), QStringLiteral("print")}, QStringLiteral("Run one prompt and exit."));
    const QCommandLineOption continueOpt({QStringLiteral("c"), QStringLiteral("continue")}, QStringLiteral("Use this project's latest session."));
    const QCommandLineOption tuiOpt(QStringLiteral("tui"), QStringLiteral("Draw the chat in the terminal, also in PlumTerm."));
    const QCommandLineOption allOpt(QStringLiteral("all"), QStringLiteral("sessions: every project."));
    parser.addOptions({dirOpt, sessionOpt, cliOpt, modelOpt, effortOpt, imageOpt, reviewOpt, verifyOpt, yesOpt, jsonOpt, printOpt, continueOpt, tuiOpt, allOpt});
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
            if (s.turnCount > 0 && s.deletedAtMs == 0 && s.updatedMs > latest && canonical(s.projectPath) == req.dir) {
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
    if (req.prompt == QLatin1String("-") || (!req.chat && req.prompt.isEmpty() && !Term::isTty(STDIN_FILENO) && req.sessionId.isEmpty())) {
        std::string all, line;
        while (std::getline(std::cin, line)) all += line + '\n';
        req.prompt = QString::fromStdString(all);
    }
    // Resuming with nothing to say means "carry on".
    if (!req.chat && req.prompt.trimmed().isEmpty() && command != QLatin1String("resume")) {
        err(QStringLiteral("The prompt is empty."));
        return Usage;
    }

    for (const QString &file : parser.values(imageOpt)) {
        const QFileInfo image(file);
        if (!image.isFile() || !isImageFile(file)) {
            err(QStringLiteral("Not an image file: ") + file);
            return Usage;
        }
        req.images << image.absoluteFilePath();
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

    Term::initConsole();
#ifdef _WIN32
    SetConsoleCtrlHandler(onWinCtrl, TRUE);
    std::signal(SIGINT, onWinRaise);
#else
    if (::pipe(signalPipe) != 0) return Failed;
    struct sigaction action {};
    action.sa_handler = onSignal; // no SA_RESTART, so Ctrl-C also ends a pending [Y/n] read
    for (int sig : {SIGINT, SIGTERM, SIGHUP}) ::sigaction(sig, &action, nullptr);
    action.sa_flags = SA_RESTART; // a resize should interrupt nothing
    ::sigaction(SIGWINCH, &action, nullptr);
#endif

    // PlumTerm can draw the chat itself; anywhere else it is drawn here.
    if (req.chat && !req.json && !parser.isSet(tuiOpt) && Term::isTty(STDIN_FILENO) && Term::isTty(STDERR_FILENO)) {
        if (auto socket = NativeChat::connectToTerminal()) {
            NativeChat::Options o{req.dir, req.sessionId, req.prompt, req.images, req.cli, req.model, req.effort, req.review, req.verify, req.yes};
            NativeChat::Chat chat(o, std::move(socket));
#ifndef _WIN32
            QSocketNotifier signals_(signalPipe[0], QSocketNotifier::Read);
            QObject::connect(&signals_, &QSocketNotifier::activated, &app, [&chat] {
                char sig = 0;
                if (::read(signalPipe[0], &sig, 1) == 1 && sig != SIGWINCH) chat.leave();
            });
#endif
            if (chat.start()) return app.exec();
            return Usage;
        }
    }

    return Terminal(app, req).run();
}
