#pragma once

// The chat when the terminal can draw it itself. CoderTerm names a private socket and a token in the
// environment of each pane; over it go newline-delimited JSON messages, and CoderTerm shows real lists,
// buttons and a text box. This process stays the one in the pane and runs the engine as usual.
//
// To the terminal:  hello, state (the header and the lists), side (changes, media, activity),
//                   reset (a whole transcript), item, delta, ask
// From it:          welcome, send, stop, answer, new, open, set, option, addOption, removeOption,
//                   setting (change one of the state's "settings": id and value),
//                   unqueue (drop a waiting prompt, or take it back to edit), sendNow (stop the
//                   run and send a waiting prompt at once), git (pull or push), review, close,
//                   closeSession (to the history), removeSession (from it), renameSession, forkSession,
//                   voice (action: start, stop, cancel or download the speech model)
// A state that says "voice" comes from a chat that takes voice, and answers with voice messages:
// status recording, transcribing, downloading (percent) or idle, and then text, or problem (with
// "download" when the model is all that is missing).
// A terminal that says "ask" in its welcome is given Claude's approval requests: an "ask" with an "id",
// a "detail" and the two button labels, answered with that id. An "ask" with no question takes it away.
// An "error" item may name a "command" that the failure asks for, to offer as a button.
// A state may carry "pr", the pull request the session is about: number, title, line, detail, url, bad.
// A listed session may say "waiting" (it needs an answer) or "done" (it finished while another was shown).
// A state that says "rename" comes from a chat that takes renameSession, "fork" and "sendNow" likewise.
// A state's "settings" are the switches kept between sessions: id, label, and either "on", or "value" with
// "choices" (id, label). A terminal that says "settings" in its welcome shows them when asked to "pick" them.
// A terminal that says "queue" in its welcome lists the waiting prompts itself, from the state.

#include "harness/GitActions.h"
#include "harness/SpeechToText.h"
#include "harness/VoiceRecorder.h"
#include "PullRequest.h"
#include "harness/HarnessOrchestrator.h"
#include "harness/HarnessSessionStore.h"
#include "harness/Images.h"
#include "harness/InstructionComposer.h"
#include "harness/MemoryStore.h"
#include "harness/SkillStore.h"
#include "AiModelRouter.h"
#include "SessionContent.h"
#include "Term.h"
#include "ToolLine.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QRegularExpression>
#include <QSettings>
#include <QSocketNotifier>
#include <QTimer>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <optional>

namespace NativeChat {

using namespace AiAgent;

constexpr int kProtocol = 1;

struct Options {
    QString dir;
    QString sessionId;
    QString prompt; // the first message, if any
    QStringList images; // to go with it
    std::optional<CliAgent> cli;
    QString model;
    std::optional<ReasoningEffort> effort;
    bool review = false;
    bool verify = false;
    bool yes = false;
};

// Connects and greets. Null when no terminal is offering to draw the chat, which is the usual case.
inline std::unique_ptr<QLocalSocket> connectToTerminal() {
    const QString server = qEnvironmentVariable("CODERTERM_CHAT"), token = qEnvironmentVariable("CODERTERM_PANE");
    // A multiplexer keeps the variables but draws somewhere else than the pane they name.
    if (server.isEmpty() || token.isEmpty() || !qEnvironmentVariableIsEmpty("TMUX") || !qEnvironmentVariableIsEmpty("STY")) return nullptr;
    auto socket = std::make_unique<QLocalSocket>();
    socket->connectToServer(server);
    if (!socket->waitForConnected(500)) return nullptr;
    socket->write(QJsonDocument(QJsonObject{{"type", "hello"}, {"v", kProtocol}, {"token", token}}).toJson(QJsonDocument::Compact) + '\n');
    while (!socket->canReadLine()) {
        if (!socket->waitForReadyRead(1000)) return nullptr;
    }
    const QJsonObject reply = QJsonDocument::fromJson(socket->readLine()).object();
    if (reply.value("type").toString() != QLatin1String("welcome") || reply.value("v").toInt() != kProtocol) return nullptr;
    socket->setProperty("queue", reply.value("queue").toBool());
    socket->setProperty("ask", reply.value("ask").toBool());
    socket->setProperty("settings", reply.value("settings").toBool());
    return socket;
}

class Chat : public QObject {
public:
    Chat(const Options &options, std::unique_ptr<QLocalSocket> socket)
        : m_options(options), m_socket(std::move(socket)), m_cli(options.cli), m_model(options.model), m_effort(options.effort) {
        for (const SessionSummary &s : HarnessSessionStore().listAllSessions()) m_existing.insert(s.id);
        openEngine();
        openGit();
        openVoice();
        m_prs.changed = [this] { m_stateTimer.start(); };
        // Checks and reviews move on without anything happening here. PL_AI_PR_EVERY is in seconds.
        const int every = qEnvironmentVariableIntValue("PL_AI_PR_EVERY");
        connect(&m_prTimer, &QTimer::timeout, this, [this] {
            if (m_sid.isEmpty()) return;
            m_prs.refresh();
            sendState();
        });
        m_prTimer.start((every > 0 ? every : 600) * 1000);
        // Updates come in bursts.
        m_stateTimer.setSingleShot(true);
        m_stateTimer.setInterval(100);
        connect(&m_stateTimer, &QTimer::timeout, this, [this] { sendState(); });
        connect(m_socket.get(), &QLocalSocket::readyRead, this, [this] { read(); });
        connect(m_socket.get(), &QLocalSocket::disconnected, this, [this] { leave(); });
    }

    // The socket says "disconnected" as it is destroyed, after m_git has gone.
    ~Chat() override {
        if (m_socket) m_socket->disconnect(this);
    }

    // False when the session asked for cannot be shown.
    bool start() {
        listPasteModels();
        if (!m_options.sessionId.isEmpty()) {
            if (const QString problem = open(m_options.sessionId); !problem.isEmpty()) {
                std::fputs(problem.toUtf8() + "\n", stderr); // the view goes with us, so say it here
                return false;
            }
            // What was given on the command line goes on top of what the session had.
            if (m_options.cli) {
                if (m_cli != m_options.cli) m_model.clear(); // model ids belong to one agent
                m_cli = m_options.cli;
            }
            if (!m_options.model.isEmpty()) m_model = m_options.model;
            if (m_options.effort) m_effort = m_options.effort;
            applyLaunchChoices(m_sid);
            listModels();
        }
        sendState();
        sendTranscript();
        if (!m_options.prompt.trimmed().isEmpty() || !m_options.images.isEmpty()) typed(m_options.prompt.trimmed(), m_options.images);
        QTimer::singleShot(0, this, [this] { read(); }); // anything that came with the welcome
        return true;
    }

    // Agents run in their own process groups, so they are stopped by hand.
    void leave() {
        if (std::exchange(m_leaving, true)) return;
        m_prTimer.stop();
        m_prs.cancel();
        cancelVoice(); // no microphone left on while a merge is being undone
        if (m_git->busy()) m_git->cancel();
        m_orch->stopAllSessions();
        m_socket->flush();
        if (m_git->busy()) { // a merge is being undone; it ends this when it is done
            QTimer::singleShot(5000, this, [] { QCoreApplication::exit(0); });
            return;
        }
        QCoreApplication::exit(0);
    }

private:
    void send(const QJsonObject &message) {
        if (m_socket->state() == QLocalSocket::ConnectedState) m_socket->write(QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n');
    }

    // An answer from here rather than from the agent: it must not break the reply being written.
    void item(const QString &kind, const QString &title, const QString &body = {}) {
        aside({{"kind", kind}, {"title", title}, {"body", body}});
    }
    void aside(QJsonObject object) {
        object.insert("aside", true);
        send({{"type", "item"}, {"item", object}});
    }
    void note(const QString &text) { item("note", text); }

    void read() {
        while (!m_leaving && m_socket->canReadLine()) {
            const QJsonObject message = QJsonDocument::fromJson(m_socket->readLine()).object();
            received(message);
        }
    }

    void received(const QJsonObject &m) {
        const QString type = m.value("type").toString();
        if (type == "send") {
            QStringList images;
            for (const QJsonValue &v : m.value("images").toArray()) {
                if (isImageFile(v.toString()) && QFileInfo(v.toString()).isFile()) images << v.toString();
            }
            typed(m.value("text").toString().trimmed(), images, m.value("voice").toBool());
        } else if (type == "compact") {
            compactPaste(m.value("id").toInt(), m.value("text").toString(), m.value("model").toString());
        } else if (type == "stop") {
            stop();
        } else if (type == "refreshPr") {
            m_prs.refreshNow();
            sendState();
        } else if (type == "answer") {
            if (const QString request = m.value("id").toString(); !request.isEmpty()) approve(request, m.value("yes").toBool());
            else answer(m.value("yes").toBool());
        } else if (type == "new") {
            newSession();
        } else if (type == "open") {
            show(m.value("id").toString());
        } else if (type == "closeSession") {
            closeSession(m.value("id").toString());
        } else if (type == "removeSession") {
            removeSession(m.value("id").toString());
        } else if (type == "renameSession") {
            renameSession(m.value("id").toString(), m.value("title").toString().simplified().left(80));
        } else if (type == "forkSession") {
            forkSession(m.value("id").toString());
        } else if (type == "set") {
            set(m.value("key").toString(), m.value("value").toString());
        } else if (type == "agentEnabled") {
            const QString id = m.value("id").toString();
            if (const CliAgent cli = cliFromId(id); cliId(cli) == id) {
                m_orch->setProviderEnabled(cli, m.value("on").toBool());
                sendState();
            }
        } else if (type == "option") {
            setOption(m.value("id").toString(), m.value("on").toBool());
        } else if (type == "addOption") {
            addOption(m.value("name").toString(), m.value("text").toString().trimmed());
        } else if (type == "removeOption") {
            removeOption(m.value("id").toString());
        } else if (type == "setting") {
            changeSetting(m.value("id").toString(), m.value("value"));
        } else if (type == "unqueue") {
            unqueue(m.value("id").toInt(), m.value("edit").toBool());
        } else if (type == "sendNow") {
            sendNow(m.value("id").toInt());
        } else if (type == "voice") {
            voice(m.value("action").toString());
        } else if (type == "git") {
            git(m.value("action").toString());
        } else if (type == "review") {
            review({});
        } else if (type == "close") {
            leave();
        }
    }

    bool busy() const { return !m_sid.isEmpty() && m_orch->isSessionBusy(m_sid); }

    // --- Voice: recorded and written down here, shown by the terminal ---

    void openVoice() {
        connect(&m_recorder, &VoiceRecorder::finished, this, [this](const QString &wavPath) {
            voiceIs("transcribing"); // the recorder also stops by itself, at its limit
            m_speech.transcribe(wavPath);
        });
        connect(&m_recorder, &VoiceRecorder::failed, this, [this](const QString &why) { voiceIs("idle", {{"problem", why}}); });
        connect(&m_speech, &SpeechToText::failed, this, [this](const QString &why) { voiceIs("idle", {{"problem", why}}); });
        // The misheard words are put right from the conversation, as in the drawn chat.
        connect(&m_speech, &SpeechToText::done, this, [this](const QString &text) {
            if (qgetenv("PL_AI_VOICE_CORRECT") == "off") return voiceIs("idle", {{"text", text}});
            const int run = ++m_voiceRun;
            // Whichever comes first, the answer or the limit; neither after a cancel.
            const auto write = [this, run](const QString &result) {
                if (run != m_voiceRun) return;
                ++m_voiceRun;
                voiceIs("idle", {{"text", result}});
            };
            QTimer::singleShot(20000, this, [write, text] { write(text); });
            m_orch->correctTranscript(m_sid, text, QString(), write);
        });
        connect(&m_speech, &SpeechToText::downloadProgress, this, [this](qint64 received, qint64 total) {
            const int percent = total > 0 ? int(received * 100 / total) : 0;
            if (percent != std::exchange(m_percent, percent)) voiceIs("downloading", {{"percent", percent}});
        });
        connect(&m_speech, &SpeechToText::downloaded, this, [this] { voiceIs("idle", {{"downloaded", true}}); });
    }

    void voiceIs(const char *status, QJsonObject more = {}) {
        m_voice = QLatin1String(status);
        more.insert("type", "voice");
        more.insert("status", m_voice);
        send(more);
    }

    void voice(const QString &action) {
        if (action == "cancel") {
            cancelVoice();
            voiceIs("idle");
        } else if (action == "stop") {
            if (m_voice != "recording") return;
            voiceIs("transcribing");
            m_recorder.stop();
        } else if (action == "start" && m_voice == "idle") {
            if (const QString missing = SpeechToText::setupProblem(); !missing.isEmpty()) {
                const bool model = !SpeechToText::findTool().isEmpty() && qEnvironmentVariableIsEmpty("PL_AI_WHISPER_MODEL")
                    && !QFileInfo::exists(SpeechToText::modelPath());
                return voiceIs("idle", {{"problem", missing}, {"download", model}});
            }
            QString why;
            if (!m_recorder.start(&why)) return voiceIs("idle", {{"problem", why}});
            voiceIs("recording");
        } else if (action == "download" && m_voice == "idle") {
            m_percent = 0;
            voiceIs("downloading", {{"percent", 0}});
            m_speech.downloadModel();
        }
    }

    void cancelVoice() {
        m_recorder.cancel();
        m_speech.cancel();
        ++m_voiceRun;
        m_voice = QStringLiteral("idle");
    }

    // --- What was typed ---

    void typed(const QString &text, const QStringList &images, bool dictated = false) {
        if (text.isEmpty() && images.isEmpty()) return;
        static const QRegularExpression command(QStringLiteral("^/([a-zA-Z0-9][a-zA-Z0-9_:-]*)(?:\\s+(.*))?$"),
                                                QRegularExpression::DotMatchesEverythingOption);
        if (const auto match = command.match(text); match.hasMatch()) {
            const QString name = match.captured(1), arg = match.captured(2).trimmed();
            if (runCommand(name, arg)) return;
            const auto skill = SkillStore(m_options.dir).find(name);
            if (!skill || !skill->userInvocable) return note(QStringLiteral("Unknown command /%1. /help lists them.").arg(name));
            keepOnClaude(text);
            return submit(SkillStore::expand(*skill, arg), images, text);
        }
        submit(text, images, {}, dictated);
    }

    // A command and the answers that follow it belong to one agent, and it is Claude's to run.
    void keepOnClaude(const QString &command) {
        const auto installed = AiRunner::detectInstalledClis();
        if (m_cli || !installed.contains(CliAgent::Claude) || !m_orch->config().isProviderEnabled(CliAgent::Claude)) return;
        set(QStringLiteral("cli"), cliId(CliAgent::Claude));
        note(QStringLiteral("Using Claude for %1. The agent picker stays on it.").arg(command.section(QLatin1Char(' '), 0, 0)));
    }

    // The first of your commands that a message asks for: "run /name first".
    QString commandIn(const QString &text) const {
        static const QRegularExpression named(QStringLiteral("(?<![\\w/.~-])/([a-zA-Z0-9][\\w:-]*)(?![\\w/])"));
        const SkillStore skills(m_options.dir);
        for (auto it = named.globalMatch(text); it.hasNext();) {
            const auto match = it.next();
            if (const auto skill = skills.find(match.captured(1)); skill && skill->userInvocable)
                return QLatin1Char('/') + skill->name;
        }
        return {};
    }

    void submit(const QString &text, const QStringList &images, const QString &shownAs, bool dictated = false) {
        if (busy()) {
            return enqueue({text, images, shownAs, 0, dictated}, QStringLiteral("Queued: %1"));
        }
        const QList<CliAgent> installed = AiRunner::detectInstalledClis();
        const bool anyOn = std::any_of(installed.begin(), installed.end(),
                                       [this](CliAgent cli) { return m_orch->config().isProviderEnabled(cli); });
        if (!installed.isEmpty() && !anyOn) return note("Every agent is off. Use /agents <name> on.");
        if (m_sid.isEmpty()) create();
        if (pullingIn(m_sid)) {
            return enqueue({text, images, shownAs, 0, dictated}, QStringLiteral("Queued until the pull is done: %1"));
        }
        run(m_sid, Queued{text, images, shownAs, 0, dictated});
    }

    struct Queued {
        QString text;
        QStringList images;
        QString shownAs;
        int id = 0;
        bool dictated = false;
    };

    void enqueue(Queued q, const QString &said) {
        q.id = ++m_lastQueued;
        m_queue[m_sid] << q;
        if (!m_socket->property("queue").toBool()) return note(said.arg(q.shownAs.isEmpty() ? q.text : q.shownAs));
        sendState();
    }

    // Nothing comes back for one that has started meanwhile, so it cannot be sent twice.
    void unqueue(int id, bool edit) {
        QList<Queued> &waiting = m_queue[m_sid];
        for (qsizetype i = 0; i < waiting.size(); ++i) {
            if (waiting[i].id != id) continue;
            const Queued q = waiting.takeAt(i);
            if (edit) {
                send({{"type", "draft"}, {"text", q.shownAs.isEmpty() ? q.text : q.shownAs},
                      {"images", QJsonArray::fromStringList(q.images)}, {"voice", q.dictated}});
            }
            return sendState();
        }
    }

    // Cuts the run short for one that was waiting; the others go on waiting behind it.
    void sendNow(int id) {
        QList<Queued> &waiting = m_queue[m_sid];
        const auto found = std::find_if(waiting.begin(), waiting.end(), [id](const Queued &q) { return q.id == id; });
        if (found == waiting.end()) return sendState(); // it has started meanwhile
        if (pullingIn(m_sid)) return note("Wait for the pull to finish before sending.");
        const Queued q = *found;
        waiting.erase(found);
        if (busy() || m_asking.contains(m_sid)) halt();
        if (busy()) m_queue[m_sid].prepend(q); // something is still winding down: it goes first after that
        else run(m_sid, q);
        sendState();
    }

    void run(const QString &id, const Queued &q) {
        QString prompt = q.text, shown = q.shownAs;
        // A picture is named where "[Image #1]" stands for it, so the words around it are about it.
        for (qsizetype i = q.images.size(); i-- > 0;) {
            const QString tag = QStringLiteral("[Image #%1]").arg(i + 1);
            const QString name = QStringLiteral("[Image: %1]").arg(QFileInfo(q.images[i]).fileName());
            for (QString *text : {&prompt, &shown}) {
                if (text == &shown && shown.isEmpty()) continue;
                if (text->contains(tag)) text->replace(tag, name);
                else text->prepend(name + QLatin1Char(' '));
            }
        }
        m_streamed.remove(id);
        m_partial.remove(id);
        if (q.images.isEmpty()) m_orch->setSlashCommand(id, prompt, shown);
        m_orch->setDictated(id, q.dictated);
        if (!m_orch->submitPrompt(id, prompt, 0, q.images, {}, shown)) note("The prompt was not sent.");
        sendState();
    }

    void stop() {
        if (m_sid.isEmpty()) return;
        // What was waiting goes back into the box rather than being lost.
        QStringList waiting;
        for (const Queued &q : m_queue.take(m_sid)) waiting << (q.shownAs.isEmpty() ? q.text : q.shownAs);
        halt();
        note("Stopped.");
        if (!waiting.isEmpty()) send({{"type", "draft"}, {"text", waiting.join('\n')}});
        sendState();
    }

    void halt() {
        m_asking.remove(m_sid);
        m_partial.remove(m_sid);
        if (m_orch->isSessionRunning(m_sid)) {
            m_orch->stopSession(m_sid);
        } else {
            // Cancelling a route would overwrite the interrupted state of a stopped run with idle.
            m_orch->cancelPendingRoute(m_sid);
            // A scout or summary still runs, though it starts nothing now. Replacing the engine ends it
            // too, unless another session needs this one.
            const QStringList tabs = m_orch->openTabIds();
            // Git may be using it to settle conflicts.
            if (!m_git->busy()
                && std::none_of(tabs.begin(), tabs.end(), [this](const QString &id) { return id != m_sid && m_orch->isSessionBusy(id); })) {
                m_orch.reset();
                openEngine();
                m_orch->openSession(m_sid);
            }
        }
    }

    // Only ever from your click: the request is the project's own rule asking you.
    void approve(const QString &request, bool yes) {
        m_orch->answerPermission(request, yes);
        if (request == m_shownAsk) m_shownAsk.clear(); // its card is gone
        sendState();
    }

    bool awaitsApproval(const QString &session) const {
        return std::any_of(m_approvals.begin(), m_approvals.end(), [&](const Approval &a) {
            return a.session == session && m_orch->isAsking(a.request);
        });
    }

    // The oldest request of the session on screen, one at a time.
    void showApproval() {
        m_approvals.removeIf([this](const Approval &a) { return !m_orch->isAsking(a.request); });
        const auto first = std::find_if(m_approvals.begin(), m_approvals.end(),
                                        [this](const Approval &a) { return a.session == m_sid; });
        const QString request = first == m_approvals.end() ? QString() : first->request;
        if (request == m_shownAsk) return;
        m_shownAsk = request;
        if (request.isEmpty()) return send({{"type", "ask"}, {"question", QString()}});
        send({{"type", "ask"}, {"id", request}, {"question", first->question}, {"detail", first->detail},
              {"yes", QStringLiteral("Allow")}, {"no", QStringLiteral("Deny")}});
    }

    void answer(bool yes) {
        if (yes && !m_sid.isEmpty() && m_asking.value(m_sid) && pullingIn(m_sid)) {
            note("Wait for the pull to finish, then run it.");
            return ask(*m_asking.value(m_sid));
        }
        const auto proposal = m_asking.take(m_sid);
        if (m_sid.isEmpty() || !proposal) return;
        if (yes) {
            m_orch->confirmRoute(m_sid, *proposal);
        } else {
            m_orch->cancelPendingRoute(m_sid);
            note("Not run.");
        }
        sendState();
    }

    // --- Sessions ---

    void create() {
        // A blank tab may date from before the options were last changed.
        QMap<QString, bool> wanted;
        for (const auto &[option, label] : allOptions()) wanted.insert(option, optionOn(option));
        QString id;
        // Opening a project with no tabs creates a blank one; use it rather than add another.
        for (const QString &tab : m_orch->openTabIds()) {
            const HarnessSession *s = m_orch->session(tab);
            if (s && !m_existing.contains(tab) && s->turns.isEmpty() && s->timeline.isEmpty()) id = tab;
        }
        if (id.isEmpty()) id = m_orch->createSession();
        m_sid = id;
        applyLaunchChoices(id);
        for (auto it = wanted.cbegin(); it != wanted.cend(); ++it) applyOption(id, it.key(), it.value());
        m_pending.clear();
    }

    void applyLaunchChoices(const QString &id) {
        if (m_cli || !m_model.isEmpty() || m_effort) m_orch->setSessionManualOverride(id, m_cli, m_model, m_effort);
        if (m_options.review) m_orch->setSessionReviewEnabled(id, true);
        if (m_options.verify) m_orch->setSessionVerifyEnabled(id, true);
    }

    void newSession() {
        m_sid.clear();
        sendState();
        sendTranscript();
    }

    void show(const QString &id) {
        if (const QString problem = open(id); !problem.isEmpty()) {
            note(problem);
            return sendState(); // the view has highlighted what was clicked
        }
        sendState();
        sendTranscript();
    }

    // Empty, or why the session cannot be shown.
    QString open(const QString &id) {
        const HarnessSessionStore store;
        const auto stored = store.loadSession(id);
        if (!stored || QFileInfo(stored->projectPath).canonicalFilePath() != m_options.dir) {
            return QStringLiteral("No session '%1' in this project.").arg(id);
        }
        if (!m_orch->session(id) && store.isSessionLocked(id)) {
            return QStringLiteral("Session '%1' is running in another process.").arg(id);
        }
        m_orch->openSession(id);
        const HarnessSession *s = m_orch->session(id);
        if (!s) return QStringLiteral("Session '%1' could not be opened.").arg(id);
        m_sid = id;
        m_cli = s->manualProvider;
        m_model = s->manualModel;
        m_effort = s->manualEffort;
        listModels();
        return {};
    }

    // The stored flag outlives a run, so it alone would bring every old session back as open: only the
    // ones shown since starting count, and the rest are history.
    bool isOpen(const SessionSummary &s) const {
        return s.id == m_sid || m_orch->isSessionBusy(s.id) || (m_opened.contains(s.id) && s.isOpenTab && !s.archived);
    }

    // Whether a session of this project may be closed or removed. Says why not.
    bool idleSession(const QString &id) {
        const HarnessSessionStore store;
        const auto stored = store.loadSession(id);
        if (!stored || QFileInfo(stored->projectPath).canonicalFilePath() != m_options.dir) return false;
        if (m_orch->isSessionBusy(id) || m_asking.contains(id)) {
            note("That session is still working. Open it and stop it first.");
        } else if (!m_orch->session(id) && store.isSessionLocked(id)) {
            note("That session is running in another process.");
        } else {
            return true;
        }
        return false;
    }

    // The session is kept, in the history.
    void closeSession(const QString &id) {
        if (!idleSession(id)) return sendState();
        m_queue.remove(id);
        m_partial.remove(id);
        m_streamed.remove(id);
        m_orch->closeSessionTab(id, false); // no blank session in its place
        m_opened.remove(id);
        if (id == m_sid) newSession();
        else sendState();
    }

    // Gone from the history, though /resume can still bring it back for a while.
    void removeSession(const QString &id) {
        if (id != m_sid && !m_opened.contains(id) && idleSession(id)) {
            const auto stored = HarnessSessionStore().loadSession(id);
            if (!m_orch->softDeleteSession(id)) note("The session could not be removed.");
            else note(QStringLiteral("Removed from history: %1 · /resume %2 brings it back for 10 days")
                          .arg(stored ? stored->title : id, id));
        }
        sendState();
    }

    // Allowed while it works; a chosen name is never replaced by an automatic one.
    void renameSession(const QString &id, const QString &title) {
        const HarnessSessionStore store;
        const auto stored = store.loadSession(id);
        const bool here = m_orch->session(id) || (stored && QFileInfo(stored->projectPath).canonicalFilePath() == m_options.dir);
        if (!here || title.isEmpty()) return sendState();
        if (!m_orch->session(id) && store.isSessionLocked(id)) note("That session is running in another process.");
        else m_orch->renameSession(id, title);
        sendState();
    }

    // Branches a new session from the current context of `id`, without interrupting it.
    void forkSession(const QString &id) {
        const HarnessSessionStore store;
        const auto stored = store.loadSession(id);
        const bool here = m_orch->session(id) || (stored && QFileInfo(stored->projectPath).canonicalFilePath() == m_options.dir);
        if (!here) return sendState();
        const QString forked = m_orch->forkSession(id);
        if (forked.isEmpty()) {
            note("The session could not be forked.");
            return sendState();
        }
        show(forked);
    }

    // --- Agent, model, effort, options ---

    void set(const QString &key, const QString &value) {
        const bool automatic = value.isEmpty() || value == "auto";
        if (key == "cli") {
            const std::optional<CliAgent> cli = automatic ? std::nullopt : std::optional(cliFromId(value));
            if (cli && cliId(*cli) != value) return note(QStringLiteral("Unknown agent '%1'.").arg(value));
            if (cli != m_cli) m_model.clear(); // model ids belong to one agent
            m_cli = cli;
            listModels();
        } else if (key == "model") {
            m_model = automatic ? QString() : value;
        } else if (key == "effort") {
            const ReasoningEffort effort = reasoningEffortFromString(value);
            if (!automatic && reasoningEffortString(effort) != value) return note(QStringLiteral("Unknown effort '%1'.").arg(value));
            m_effort = automatic ? std::nullopt : std::optional(effort);
        } else {
            return;
        }
        if (!m_sid.isEmpty()) m_orch->setSessionManualOverride(m_sid, m_cli, m_model, m_effort);
        sendState();
    }

    // "" is the summarizer; otherwise "cli:model", as listed to the chat.
    void compactPaste(int id, const QString &text, const QString &choice) {
        QSettings().setValue("ai/harness/pasteModel", choice);
        const qsizetype colon = choice.indexOf(':');
        const std::optional<CliAgent> cli = colon > 0 ? std::optional(cliFromId(choice.left(colon))) : std::nullopt;
        m_orch->compactPaste(sessionFolder(m_sid), text, cli, choice.mid(colon + 1),
                             [this, id](const QString &compacted, const QString &error) {
            send({{"type", "compacted"}, {"id", id}, {"text", compacted}, {"error", error}});
        });
    }

    // The cheap models of the agents installed here: what a long paste can be cut down by.
    void listPasteModels() {
        const QList<CliAgent> installed = AiRunner::detectInstalledClis();
        for (const CliAgent cli : installed) {
            if (!m_orch->config().isProviderEnabled(cli)) continue;
            AiRunner::listModelsForCli(cli, this, [this, cli](const QStringList &models) {
                static const QRegularExpression cheap(QStringLiteral("\\b(flash|haiku|mini|nano|lite|free|pickle)\\b"),
                                                      QRegularExpression::CaseInsensitiveOption);
                // Bedrock lists the same model once more for every region.
                static const QRegularExpression regional(QStringLiteral("/(au|apac|ca|eu|global|in|jp|us)\\."));
                for (const QString &model : models) {
                    if (!cheap.match(model).hasMatch() || regional.match(model).hasMatch()) continue;
                    m_pasteModels << QJsonObject{{"id", cliId(cli) + ':' + model}, {"label", cliLabel(cli) + " · " + model}};
                }
                sendState();
            });
        }
    }

    void listModels() {
        m_models.clear();
        if (!m_cli) return;
        const CliAgent cli = *m_cli;
        AiRunner::listModelsForCli(cli, this, [this, cli](const QStringList &models) {
            if (m_cli != cli) return;
            m_models = models;
            sendState();
        });
    }

    QList<std::pair<QString, QString>> allOptions() const {
        QList<std::pair<QString, QString>> all;
        for (const InstructionPreset &p : InstructionComposer::allPresets(m_orch->config())) all << std::pair{p.id, p.label};
        all << std::pair{QStringLiteral("autocompact"), QStringLiteral("Auto-compact the context")};
        return all;
    }

    bool optionOn(const QString &id) const {
        if (const HarnessSession *s = m_sid.isEmpty() ? nullptr : m_orch->session(m_sid)) {
            if (id == "autocompact") return s->autoCompactEnabled;
            if (id == "review") return s->reviewEnabled;
            if (id == "verify") return s->verifyEnabled;
            if (id == "verify_ui") return s->verifyUiEnabled;
            if (id == "worktree") return s->worktreeEnabled;
            return s->activePresetIds.contains(id);
        }
        if (m_pending.contains(id)) return m_pending.value(id); // what the next session will start with
        const HarnessConfig cfg = m_orch->config();
        const bool listed = cfg.enabledPresetIds.contains(id);
        if (id == "autocompact") return cfg.autoCompactEnabled;
        if (id == "review") return listed || cfg.reviewEnabledByDefault || m_options.review;
        if (id == "verify") return listed || cfg.verifyEnabledByDefault || m_options.verify;
        if (id == "verify_ui") return listed || cfg.verifyUiEnabledByDefault;
        return listed;
    }

    void applyOption(const QString &sid, const QString &id, bool on) {
        if (id == "autocompact") m_orch->setSessionAutoCompactEnabled(sid, on);
        else m_orch->setSessionPresetActive(sid, id, on);
    }

    void setOption(const QString &id, bool on) {
        m_orch->setDefaultOption(id, on); // the next run starts with it too
        if (m_sid.isEmpty()) m_pending.insert(id, on);
        else applyOption(m_sid, id, on);
        sendState();
    }

    // One of the user's own instructions, sent with each prompt while it is on. "askagents --tui"
    // reads the same list.
    void addOption(const QString &name, const QString &text) {
        static const QRegularExpression allowed(QStringLiteral("^[A-Za-z0-9_-]+$"));
        bool builtIn = name == "autocompact";
        for (const InstructionPreset &p : HarnessConfig::builtInPresets()) builtIn |= p.id == name;
        if (builtIn || text.isEmpty() || !allowed.match(name).hasMatch()) {
            return note(QStringLiteral("'%1' was not saved: it needs a new name of letters, digits, - and _, and instructions.").arg(name));
        }
        m_orch->addCustomPreset(name, text);
        setOption(name, true);
        note(QStringLiteral("Option %1 saved and on.").arg(name));
    }

    void removeOption(const QString &id) {
        if (!m_orch->removeCustomPreset(id)) return;
        m_pending.remove(id);
        if (!m_sid.isEmpty()) applyOption(m_sid, id, false);
        note(QStringLiteral("Option %1 removed.").arg(id));
        sendState();
    }

    // --- Git ---

    QString sessionFolder(const QString &id) const {
        const HarnessSession *s = id.isEmpty() ? nullptr : m_orch->session(id);
        const QString own = s ? QFileInfo(s->effectiveCwd()).canonicalFilePath() : QString();
        return own.isEmpty() ? m_options.dir : own;
    }

    static bool inRepository(const QString &folder) {
        QDir dir(folder);
        while (!QFileInfo::exists(dir.filePath(QStringLiteral(".git")))) {
            if (!dir.cdUp()) return false;
        }
        return true;
    }

    // One waiting for an answer has nothing at work yet.
    bool agentWorkingIn(const QString &folder) const {
        const QStringList tabs = m_orch->openTabIds();
        return std::any_of(tabs.begin(), tabs.end(), [&](const QString &id) {
            return !m_asking.contains(id) && m_orch->isSessionBusy(id) && sessionFolder(id) == folder;
        });
    }

    // The files under this session are being rewritten, so no agent may start on them.
    bool pullingIn(const QString &id) const {
        return m_git->busy() && (m_gitAction == "pull" || m_git->modifiesTree()) && sessionFolder(id) == m_gitFolder;
    }

    void openGit() {
        m_git = std::make_unique<GitActions>(
            [this](const QString &cwd, const QString &diff, const QString &recent, std::function<void(const QString &)> done) {
                m_orch->writeCommitMessage(cwd, diff, recent, std::move(done));
            },
            [this](const QString &cwd, const QStringList &files, std::function<void(bool, const QString &)> done) {
                m_orch->resolveConflicts(cwd, files, std::move(done));
            });
        m_git->setCanModifyTree([this](const QString &cwd) { return !agentWorkingIn(cwd); });
        connect(m_git.get(), &GitActions::progress, this, [this](const QString &text) {
            m_gitText = text.simplified();
            m_stateTimer.start();
        });
        connect(m_git.get(), &GitActions::finished, this, [this](bool ok, const QString &summary) {
            m_gitAction.clear();
            m_gitText.clear();
            m_prs.refresh(); // a push may have changed the pull request
            if (m_leaving) return QCoreApplication::exit(0);
            if (const QString command = ok ? QString() : commandIn(summary); !command.isEmpty()) {
                aside({{"kind", "error"}, {"title", "Git"}, {"body", summary}, {"command", command}});
            } else if (!summary.isEmpty()) {
                item(ok ? "note" : "error", ok ? summary : QStringLiteral("Git"), ok ? QString() : summary);
            }
            const QStringList waiting = m_queue.keys();
            for (const QString &id : waiting) drain(id);
            sendState();
        });
    }

    // Pull and push only: the terminal has its own window for committing.
    void git(const QString &action) {
        if ((action != "pull" && action != "push") || m_git->busy()) return;
        const QString folder = sessionFolder(m_sid);
        if (action == "pull" && agentWorkingIn(folder)) return note("An agent is working in this folder. Pull when it has finished.");
        m_gitAction = action;
        m_gitFolder = folder;
        m_gitText = action == "pull" ? QStringLiteral("Pulling…") : QStringLiteral("Pushing…");
        if (action == "pull") m_git->pull(folder);
        else m_git->push(folder);
        sendState();
    }

    void drain(const QString &id) {
        if (m_queue.value(id).isEmpty() || m_orch->isSessionBusy(id) || pullingIn(id)) return;
        run(id, m_queue[id].takeFirst());
    }

    void review(const QString &focus) {
        if (busy()) return note("Wait for the current run to finish before reviewing.");
        if (m_sid.isEmpty()) return note("There is nothing to review yet.");
        if (pullingIn(m_sid)) return note("Wait for the pull to finish before reviewing.");
        m_streamed.remove(m_sid);
        m_orch->runReviewNow(m_sid, focus);
        sendState();
    }

    // --- Settings ---

    QJsonArray settings(const HarnessConfig &cfg) const {
        const auto toggle = [](const QString &id, const QString &label, bool on) {
            return QJsonObject{{"id", id}, {"label", label}, {"on", on}};
        };
        QJsonArray list{toggle("steps", "Split large requests into steps", cfg.planSteps),
                        toggle("memory", "Suggest memories automatically", MemoryStore::automatic())};
        for (const CliAgent cli : AiRunner::detectInstalledClis()) {
            list << toggle(QStringLiteral("agent.") + cliId(cli), QStringLiteral("Use %1").arg(cliLabel(cli)), cfg.isProviderEnabled(cli));
        }
        QJsonArray budgets{QJsonObject{{"id", QString()}, {"label", "Off"}}};
        for (const QString &level : HarnessConfig::budgetLevels()) {
            budgets << QJsonObject{{"id", level}, {"label", level.left(1).toUpper() + level.mid(1)}};
        }
        list << QJsonObject{{"id", "budget"}, {"label", "Budget"}, {"value", cfg.budget}, {"choices", budgets}};
        return list;
    }

    void changeSetting(const QString &id, const QJsonValue &value) {
        if (id == "steps" && value.isBool()) {
            m_orch->setPlanSteps(value.toBool());
        } else if (id == "memory" && value.isBool()) {
            MemoryStore::setAutomatic(value.toBool());
        } else if (id == "budget" && value.isString()
                   && (value.toString().isEmpty() || HarnessConfig::budgetLevels().contains(value.toString()))) {
            HarnessConfig::saveBudget(value.toString());
            m_orch->reloadConfig();
        } else if (id.startsWith("agent.") && value.isBool()) {
            const QString agent = id.mid(6);
            if (cliId(cliFromId(agent)) != agent) return;
            m_orch->setProviderEnabled(cliFromId(agent), value.toBool());
        }
        sendState();
    }

    // --- Commands ---

    bool runCommand(const QString &name, const QString &arg) {
        const HarnessSession *s = m_sid.isEmpty() ? nullptr : m_orch->session(m_sid);
        if (name == "exit" || name == "quit") {
            leave();
        } else if (name == "help") {
            item("card", "Commands",
                 "/new, /clear — start a new session\n/close — close this session\n/resume — pick a session in the list\n"
                 "/cli, /model, /effort <value> — or use the menus above\n/options — switch instructions on and off\n"
                 "/settings — steps, memory, agents and budget\n/review [focus] — have the changes reviewed\n/diff — show the last changes\n/status, /usage\n"
                 "/skills — list skills; /<skill> [arguments] runs one\n/budget <off|level>, /agents <name> on|off, /steps on|off\n"
                 "/exit — back to the terminal\n\nThe microphone beside Send takes what you say.\nFor /memory, /media and /thinking, run: askagents --tui");
        } else if (name == "coderterm") {
            note("This chat is already in CoderTerm.");
        } else if (name == "new" || name == "clear") {
            newSession();
        } else if (name == "close") {
            if (!s) note("There is no session to close yet.");
            else closeSession(m_sid);
        } else if (name == "resume" || name == "sessions") {
            if (!arg.isEmpty()) {
                show(arg);
            } else {
                send({{"type", "pick"}, {"what", "sessions"}});
            }
        } else if (name == "cli" || name == "model" || name == "effort") {
            if (arg.isEmpty()) send({{"type", "pick"}, {"what", name}});
            else set(name, arg);
        } else if (name == "options") {
            send({{"type", "pick"}, {"what", "options"}});
        } else if (name == "settings") {
            if (m_socket->property("settings").toBool()) send({{"type", "pick"}, {"what", "settings"}});
            else note("Update CoderTerm to change settings here, or use /steps, /agents and /budget.");
        } else if (name == "review") {
            review(arg);
        } else if (name == "diff") {
            showLastChanges(s);
        } else if (name == "status" || name == "usage") {
            QStringList lines{QStringLiteral("project  %1").arg(m_options.dir)};
            if (s) {
                lines << QStringLiteral("session  %1 · %2").arg(s->id, s->title)
                      << QStringLiteral("tokens   %1 in, %2 out · $%3")
                             .arg(s->totalInputTokens).arg(s->totalOutputTokens).arg(s->totalCostUsd, 0, 'f', 2);
            } else {
                lines << "session  starts with your next prompt";
            }
            item("card", "Status", lines.join('\n'));
        } else if (name == "skills") {
            if (!arg.isEmpty()) {
                typed(QLatin1Char('/') + arg, {});
            } else {
                QStringList lines;
                for (const ClaudeSkill &skill : SkillStore(m_options.dir).list()) {
                    if (skill.userInvocable) lines << QStringLiteral("/%1 — %2").arg(skill.name, skill.description.simplified().left(90));
                }
                item("card", "Skills", lines.isEmpty() ? QStringLiteral("No skills found.") : lines.join('\n'));
            }
        } else if (name == "budget") {
            const QStringList levels = HarnessConfig::budgetLevels();
            if (arg != "off" && !levels.contains(arg)) {
                note(QStringLiteral("Use /budget off or one of: %1").arg(levels.join(", ")));
            } else {
                HarnessConfig::saveBudget(arg == "off" ? QString() : arg);
                m_orch->reloadConfig();
                note(QStringLiteral("Budget: %1").arg(arg));
            }
        } else if (name == "agents") {
            const QStringList words = arg.split(' ', Qt::SkipEmptyParts);
            if (words.size() == 2 && cliId(cliFromId(words[0])) == words[0] && (words[1] == "on" || words[1] == "off")) {
                m_orch->setProviderEnabled(cliFromId(words[0]), words[1] == "on");
                note(QStringLiteral("%1 is %2.").arg(cliLabel(cliFromId(words[0])), words[1]));
                sendState();
            } else {
                QStringList lines;
                for (const CliAgent cli : AiRunner::detectInstalledClis()) {
                    lines << QStringLiteral("%1 — %2").arg(cliId(cli), m_orch->config().isProviderEnabled(cli) ? "on" : "off");
                }
                item("card", "Agents", lines.join('\n'));
            }
        } else if (name == "steps") {
            if (arg != "on" && arg != "off") note("Use /steps on or /steps off.");
            else {
                m_orch->setPlanSteps(arg == "on");
                note(QStringLiteral("Steps are %1.").arg(arg));
            }
        } else if (name == "voice") {
            note("Use the microphone beside Send.");
        } else if (name == "memory" || name == "media" || name == "thinking" || name == "image") {
            note(name == "image" ? QStringLiteral("Use the attach button, or drop an image on the box.")
                                 : QStringLiteral("/%1 is not in this view yet. Run: askagents --tui").arg(name));
        } else {
            return false;
        }
        return true;
    }

    // --- Sending what there is to show ---

    static QJsonObject changesItem(const TimelineEvent &ev) {
        QJsonArray files;
        for (const QJsonValue &v : ev.meta.value("files").toArray()) {
            const QJsonObject file = v.toObject();
            files << QJsonObject{{"path", file.value("path")}, {"ins", file.value("ins")}, {"del", file.value("del")},
                                 {"diff", file.value("diff").toString().left(60000)}};
        }
        return {{"kind", "changes"}, {"title", ev.title}, {"files", files}};
    }

    // Empty for what is not shown.
    QJsonObject shown(const TimelineEvent &ev) const {
        const auto make = [](const char *kind, const QString &title, const QString &body = {}) {
            return QJsonObject{{"kind", kind}, {"title", title}, {"body", body}};
        };
        switch (ev.kind) {
        case TimelineEventKind::UserMessage: {
            QJsonObject item = make("user", {}, ev.body);
            if (ev.meta.value("voice").toBool()) item.insert("voice", true);
            return item;
        }
        case TimelineEventKind::AssistantText: return make("assistant", ev.meta.value("whole").toBool() ? ev.title : QString(), ev.body);
        case TimelineEventKind::Reasoning: return {};
        case TimelineEventKind::ToolCall:
            if (ev.meta.value("quiet").toBool()) return {};
            return make("tool", Term::toolLine(ev, m_options.dir, 200, false));
        case TimelineEventKind::ChangesDiff: return changesItem(ev);
        case TimelineEventKind::RouteProposed:
            return make("route", QStringLiteral("%1%2").arg(ev.provider ? cliLabel(*ev.provider) : QStringLiteral("auto"),
                                                            ev.model.isEmpty() ? QString() : QStringLiteral(" · ") + ev.model));
        case TimelineEventKind::Error: return make("error", ev.title, ev.body);
        case TimelineEventKind::SystemNotice:
        case TimelineEventKind::CompactionMarker:
            return make("note", ev.title, ev.collapsed ? QString() : ev.body);
        default: return make("card", ev.title, ev.body);
        }
    }

    void showLastChanges(const HarnessSession *s) {
        if (s) {
            for (auto it = s->timeline.crbegin(); it != s->timeline.crend(); ++it) {
                if (it->kind == TimelineEventKind::ChangesDiff) return aside(changesItem(*it));
            }
        }
        note("No changes in this session yet.");
    }

    void sendTranscript() {
        QJsonArray items;
        if (const HarnessSession *s = m_sid.isEmpty() ? nullptr : m_orch->session(m_sid)) {
            const qsizetype from = qMax<qsizetype>(0, s->timeline.size() - 300);
            for (qsizetype i = from; i < s->timeline.size(); ++i) {
                if (const QJsonObject o = shown(s->timeline[i]); !o.isEmpty()) items << o;
            }
        }
        send({{"type", "reset"}, {"items", items}});
        // A reply still being written is not in the transcript yet.
        if (const QString partial = m_partial.value(m_sid); !partial.isEmpty()) send({{"type", "delta"}, {"text", partial}});
        if (m_asking.contains(m_sid)) ask(*m_asking.value(m_sid));
        m_shownAsk.clear(); // the transcript was drawn afresh, and the request with it
        showApproval();
    }

    // Something to approve, or a reply that ended by asking.
    bool waitingForUser(const QString &id) const {
        if (m_asking.contains(id)) return true;
        const HarnessSession *s = m_orch->session(id);
        if (!s) return false;
        if (s->state == SessionRunState::AwaitingRouteConfirm) return true;
        for (qsizetype i = s->timeline.size(); i-- > 0;) {
            const TimelineEvent &ev = s->timeline[i];
            if (ev.kind == TimelineEventKind::UserMessage) break;
            if (ev.kind != TimelineEventKind::AssistantText) continue;
            QString end = ev.body.trimmed();
            while (!end.isEmpty() && QStringLiteral("*_`\")").contains(end.back())) end.chop(1); // "**Shall I?**"
            return end.endsWith(QLatin1Char('?'));
        }
        return false;
    }

    // The last turn started an async/background tool (timer or subagent) and then ended.
    bool backgroundEnded(const QString &id) const {
        const HarnessSession *s = m_orch->session(id);
        if (!s) return false;
        for (qsizetype i = s->timeline.size(); i-- > 0;) {
            const TimelineEvent &ev = s->timeline[i];
            if (ev.kind == TimelineEventKind::UserMessage) break;
            if (ev.kind != TimelineEventKind::ToolCall) continue;
            const QString tool = ev.title.section(QLatin1Char(':'), 0, 0).trimmed();
            if (tool == QLatin1String("schedule") || tool == QLatin1String("invoke_subagent")) return true;
        }
        return false;
    }

    void ask(const RouteProposal &p) {
        send({{"type", "ask"}, {"question", QStringLiteral("Run with %1%2?")
                                                .arg(cliLabel(p.provider), p.model.isEmpty() ? QString() : QStringLiteral(" · ") + p.model)}});
    }

    void sendState() {
        m_done.remove(m_sid); // on screen is seen
        if (!m_sid.isEmpty()) m_opened.insert(m_sid);
        const HarnessSession *s = m_sid.isEmpty() ? nullptr : m_orch->session(m_sid);
        const HarnessConfig cfg = m_orch->config();

        const HarnessSessionStore store;
        QList<SessionSummary> mine;
        for (SessionSummary summary : store.listAllSessions()) {
            if (summary.deletedAtMs != 0 || QFileInfo(summary.projectPath).canonicalFilePath() != m_options.dir) continue;
            // A turn is recorded only when the agent starts, and a scout can hold that up for seconds. What you
            // have sent is listed at once, under the name it has here.
            if (summary.turnCount == 0) {
                const HarnessSession *live = m_orch->session(summary.id);
                if (!live || std::none_of(live->timeline.cbegin(), live->timeline.cend(),
                                          [](const TimelineEvent &ev) { return ev.kind == TimelineEventKind::UserMessage; })) continue;
                summary.title = live->title;
                summary.updatedMs = live->updatedMs;
            }
            mine << summary;
        }
        std::sort(mine.begin(), mine.end(), [](const SessionSummary &a, const SessionSummary &b) { return a.updatedMs > b.updatedMs; });
        QJsonArray sessions;
        for (const SessionSummary &summary : std::as_const(mine)) {
            const bool asks = awaitsApproval(summary.id); // the run stands still until you answer
            const bool running = !asks && m_orch->isSessionBusy(summary.id), open = isOpen(summary);
            const bool waiting = asks || (!running && open && waitingForUser(summary.id));
            sessions << QJsonObject{{"id", summary.id}, {"title", summary.title}, {"updated", summary.updatedMs},
                                    {"running", running}, {"open", open}, {"waiting", waiting},
                                    {"done", !running && !waiting && open && m_done.contains(summary.id)}};
        }

        QJsonArray agents;
        for (const CliAgent cli : AiRunner::detectInstalledClis()) {
            agents << QJsonObject{{"id", cliId(cli)}, {"label", cliLabel(cli)}, {"on", cfg.isProviderEnabled(cli)}};
        }
        QJsonArray options;
        for (const auto &[id, label] : allOptions()) {
            const bool own = std::any_of(cfg.customPresets.begin(), cfg.customPresets.end(),
                                         [&id](const InstructionPreset &p) { return p.id == id; });
            options << QJsonObject{{"id", id}, {"label", label}, {"on", optionOn(id)}, {"own", own}};
        }
        QJsonArray commands;
        for (const char *name : {"new", "close", "resume", "cli", "model", "effort", "options", "settings", "review", "diff", "status",
                                 "skills", "budget", "agents", "steps", "help", "exit"}) {
            commands << QString::fromLatin1(name);
        }
        for (const ClaudeSkill &skill : SkillStore(m_options.dir).list()) {
            if (skill.userInvocable) commands << skill.name;
        }

        QJsonArray queue;
        for (const Queued &q : m_queue.value(m_sid)) {
            queue << QJsonObject{{"id", q.id}, {"text", q.shownAs.isEmpty() ? q.text : q.shownAs}, {"images", q.images.size()}};
        }

        QJsonObject state{{"type", "state"},
              {"project", m_options.dir},
              {"session", m_sid},
              {"title", s ? s->title : QStringLiteral("New session")},
              {"running", busy()},
              {"cli", m_cli ? cliId(*m_cli) : QString()},
              {"model", m_model},
              {"effort", m_effort ? reasoningEffortString(*m_effort) : QString()},
              {"models", QJsonArray::fromStringList(m_models)},
              {"agents", agents},
              {"sessions", sessions},
              {"options", options},
              {"settings", settings(cfg)},
              {"commands", commands},
              {"queue", queue},
              {"compactModels", pasteModels()},
              {"compactModel", QSettings().value("ai/harness/pasteModel").toString()},
              {"rename", true},
              {"fork", true},
              {"voice", true},
              {"sendNow", true}};
        // Absent outside a repository, and from an askagents that cannot do it.
        if (inRepository(sessionFolder(m_sid))) {
            state.insert("git", QJsonObject{{"folder", sessionFolder(m_sid)}, {"action", m_gitAction}, {"text", m_gitText}});
        }
        if (!busy() && backgroundEnded(m_sid)) {
            state.insert("status", QStringLiteral("Turn ended — background tasks won't auto-resume; send a message to check"));
        }
        // The pull request this session is about, once its host has answered.
        if (std::exchange(m_prBusy, busy()) && !busy()) m_prs.refresh();
        if (s) {
            QStringList said;
            for (const TimelineEvent &ev : s->timeline) {
                if (ev.kind == TimelineEventKind::UserMessage) said << ev.body.left(2000);
            }
            m_prs.look(sessionFolder(m_sid), s->title, said);
            if (const QJsonObject pr = m_prs.current(); !pr.isEmpty()) state.insert("pr", pr);
            if (m_prs.reading()) state.insert("prReading", true);
        }
        send(state);
        showApproval();
        sendSide(s);
    }

    // For the pane beside the conversation, sent only when the session has moved on.
    void sendSide(const HarnessSession *s) {
        const QString revision = !s || s->timeline.isEmpty() ? m_sid
            : QStringLiteral("%1/%2/%3/%4").arg(m_sid).arg(s->timeline.size()).arg(s->timeline.last().id).arg(busy());
        if (revision == m_sideRevision) return;
        m_sideRevision = revision;
        QJsonArray changes, media, activity;
        if (s) {
            qsizetype budget = 1'000'000; // of diff text, across the files
            for (const QJsonObject &file : SessionContent::changedFiles(s)) {
                const QString diff = file.value("diff").toString().left(std::min<qsizetype>(60000, budget));
                budget -= diff.size();
                changes << QJsonObject{{"path", file.value("path")}, {"ins", file.value("ins")}, {"del", file.value("del")}, {"diff", diff}};
            }
            for (const SessionContent::Shared &one : SessionContent::sharedMedia(*s, m_options.dir)) {
                media << QJsonObject{{"path", one.path}, {"name", QFileInfo(one.path).fileName()}, {"by", one.by}};
            }
            for (qsizetype i = s->timeline.size(); i-- > 0 && activity.size() < 300;) {
                const TimelineEvent &ev = s->timeline[i];
                if (ev.kind == TimelineEventKind::ToolCall) {
                    if (!ev.meta.value("quiet").toBool()) activity.prepend(Term::toolLine(ev, m_options.dir, 4000, false)); // the pane opens a line in full
                } else if (ev.kind != TimelineEventKind::UserMessage && ev.kind != TimelineEventKind::AssistantText
                           && ev.kind != TimelineEventKind::Reasoning && !ev.title.isEmpty()) {
                    activity.prepend(ev.title);
                }
            }
        }
        send({{"type", "side"}, {"changes", changes}, {"media", media}, {"activity", activity}});
    }

    void connectOrchestrator() {
        HarnessOrchestrator *orch = m_orch.get();
        connect(orch, &HarnessOrchestrator::liveTextDelta, this, [this](const QString &id, const QString &delta) {
            const HarnessSession *s = m_orch->session(id);
            // Reviewers and verifiers answer with a report; its card is shown instead.
            if (!s || (s->state != SessionRunState::Running && s->state != SessionRunState::Fixing)) return;
            m_streamed.insert(id);
            m_partial[id] += delta;
            if (id != m_sid) return;
            send({{"type", "delta"}, {"text", delta}});
        });
        connect(orch, &HarnessOrchestrator::timelineEventAdded, this, [this](const QString &id, const TimelineEvent &ev) {
            if (ev.kind == TimelineEventKind::AssistantText) m_partial.remove(id); // the transcript has it now
            if (id != m_sid) return; // read back from the session when it is opened again
            m_stateTimer.start();
            // Already streamed, unless other steps were at work too.
            if (ev.kind == TimelineEventKind::AssistantText && m_streamed.contains(id) && !ev.meta.value("whole").toBool()) return;
            if (const QJsonObject o = shown(ev); !o.isEmpty()) send({{"type", "item"}, {"item", o}});
        });
        orch->setCanAsk(m_socket->property("ask").toBool());
        connect(orch, &HarnessOrchestrator::permissionAsked, this,
                [this](const QString &session, const QString &request, const QString &tool, const QJsonObject &input) {
            const QString command = input.value("command").toString();
            m_approvals << Approval{session, request,
                                    QStringLiteral("Claude asks to use %1%2").arg(tool, input.contains("description")
                                        ? QStringLiteral(": ") + input.value("description").toString() : QString()),
                                    !command.isEmpty() ? command
                                                       : QString::fromUtf8(QJsonDocument(input).toJson(QJsonDocument::Indented))};
            m_stateTimer.start();
        });
        connect(orch, &HarnessOrchestrator::askWithdrawn, this, [this] { m_stateTimer.start(); });
        connect(orch, &HarnessOrchestrator::routeProposed, this, [this](const QString &id, const RouteProposal &proposal) {
            // Answered from the event loop, after the orchestrator has finished proposing.
            QTimer::singleShot(0, this, [this, id, proposal] {
                if (m_options.yes) return m_orch->confirmRoute(id, proposal);
                m_asking.insert(id, proposal);
                if (id == m_sid) ask(proposal);
            });
        });
        connect(orch, &HarnessOrchestrator::sessionUpdated, this, [this](const QString &id) {
            if (id == m_sid) m_stateTimer.start();
        });
        connect(orch, &HarnessOrchestrator::sessionSettled, this, [this](const QString &id) {
            if (m_leaving) return;
            if (!m_queue.value(id).isEmpty()) {
                QTimer::singleShot(0, this, [this, id] { drain(id); });
            } else if (const HarnessSession *s = m_orch->session(id); id != m_sid && s && s->state == SessionRunState::Completed) {
                m_done.insert(id);
            }
            m_stateTimer.start();
        });
    }

    void openEngine() {
        m_orch = std::make_unique<HarnessOrchestrator>();
        connectOrchestrator();
        m_orch->setPlanningSupported(true);
        m_orch->setProjectPath(m_options.dir);
    }

    Options m_options;
    VoiceRecorder m_recorder;
    SpeechToText m_speech;
    PullRequest::Watcher m_prs;
    bool m_prBusy = false;
    QTimer m_prTimer;
    QString m_voice = QStringLiteral("idle");
    int m_percent = 0;
    int m_voiceRun = 0; // tells a late correction from the one awaited
    std::unique_ptr<QLocalSocket> m_socket;
    std::unique_ptr<HarnessOrchestrator> m_orch;
    QString m_sid; // empty until the first prompt, so leaving at once leaves nothing behind
    std::optional<CliAgent> m_cli;
    QString m_model;
    std::optional<ReasoningEffort> m_effort;
    QStringList m_models;
    QJsonArray m_pasteModels;
    QJsonArray pasteModels() const {
        QJsonArray all{QJsonObject{{"id", ""}, {"label", "Default cheap model"}}};
        for (const QJsonValue &v : m_pasteModels) all << v;
        return all;
    }
    QSet<QString> m_existing;
    QSet<QString> m_opened; // sessions shown since this chat started
    QSet<QString> m_streamed;
    struct Approval {
        QString session, request, question, detail;
    };
    QList<Approval> m_approvals;
    QString m_shownAsk; // the request on the card
    QSet<QString> m_done; // finished while another was shown, and not looked at since
    QMap<QString, QString> m_partial; // the reply being written, per session
    QMap<QString, QList<Queued>> m_queue;
    int m_lastQueued = 0;
    QMap<QString, std::optional<RouteProposal>> m_asking;
    QMap<QString, bool> m_pending;
    std::unique_ptr<GitActions> m_git; // after the engine, which it asks for help: destroyed first
    QString m_gitAction, m_gitFolder, m_gitText;
    QString m_sideRevision;
    QTimer m_stateTimer;
    bool m_leaving = false;
};

} // namespace NativeChat
