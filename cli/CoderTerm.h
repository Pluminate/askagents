#pragma once

// CoderTerm draws this chat with real widgets (see NativeChat.h). Elsewhere we say so in one line, and
// open the chat there when asked to.

#include <QDir>
#include <QFileInfo>
#include <QLocalSocket>
#include <QProcess>
#include <QStandardPaths>
#include <QString>

namespace CoderTerm {

inline const char *downloadUrl() { return "https://github.com/Pluminate/coderterm/releases/latest"; }

// The app to start; empty when it is not installed.
inline QString installed() {
#ifdef Q_OS_MACOS
    for (const QString &dir : {QStringLiteral("/Applications"), QDir::homePath() + QStringLiteral("/Applications")}) {
        const QString app = dir + QStringLiteral("/CoderTerm.app");
        if (QFileInfo(app).isDir()) return app;
    }
    return {};
#elif defined(Q_OS_WIN)
    const QString base = qEnvironmentVariable("LOCALAPPDATA");
    for (const char *path : {"/Programs/CoderTerm/coderterm.exe", "/CoderTerm/coderterm.exe"}) {
        const QString exe = base + QLatin1String(path);
        if (QFileInfo(exe).isFile()) return exe;
    }
    return QStandardPaths::findExecutable(QStringLiteral("coderterm"));
#else
    return QStandardPaths::findExecutable(QStringLiteral("coderterm"));
#endif
}

// One line for the chat's banner; empty when there is nothing to say.
inline QString tip() {
    if (qEnvironmentVariable("PL_AI_CODERTERM_TIP") == QLatin1String("off")) return {};
    const QString program = qEnvironmentVariable("TERM_PROGRAM");
    // Pluminate's terminal is the CoderTerm engine: it draws the chat too, so it needs no hint.
    if (program == QLatin1String("Pluminate") && qEnvironmentVariableIsSet("CODERTERM_CHAT")) return {};
    if (program == QLatin1String("CoderTerm")) {
        // A CoderTerm that can draw the chat says so in the environment; --tui or tmux chose this view.
        if (qEnvironmentVariableIsSet("CODERTERM_CHAT")) return {};
        return QStringLiteral("Update CoderTerm for a native chat view: %1").arg(QLatin1String(downloadUrl()));
    }
    if (qEnvironmentVariableIsSet("SSH_CONNECTION") || installed().isEmpty())
        return QStringLiteral("Looks and works better in CoderTerm: %1").arg(QLatin1String(downloadUrl()));
    return QStringLiteral("Looks and works better in CoderTerm · /coderterm opens this chat there");
}

// Opens a CoderTerm tab on the folder with the chat in it. Returns what to tell the user when it could not.
inline QString open(const QString &dir, const QString &session) {
    // A running CoderTerm takes the request itself: a second copy would fight it over the saved tabs.
    QString user = qEnvironmentVariable("USER");
    if (user.isEmpty()) user = qEnvironmentVariable("USERNAME");
    QLocalSocket socket;
    socket.connectToServer(QStringLiteral("coderterm-toggle-") + user);
    if (socket.waitForConnected(500)) {
        socket.write(QStringLiteral("chat\t%1\t%2\n").arg(dir, session).toUtf8());
        while (!socket.canReadLine()) {
            if (!socket.waitForReadyRead(2000)) return QStringLiteral("The running CoderTerm is too old for this. Update it, then try again.");
        }
        return socket.readLine().trimmed() == "ok" ? QString() : QStringLiteral("CoderTerm could not open that folder.");
    }
    const QString app = installed();
    if (app.isEmpty()) return QStringLiteral("CoderTerm is not installed: %1").arg(QLatin1String(downloadUrl()));
    QStringList args{QStringLiteral("--chat"), dir};
    if (!session.isEmpty()) args << QStringLiteral("--chat-session") << session;
#ifdef Q_OS_MACOS
    const bool started = QProcess::startDetached(QStringLiteral("/usr/bin/open"), QStringList{QStringLiteral("-a"), app, QStringLiteral("--args")} + args);
#else
    const bool started = QProcess::startDetached(app, args);
#endif
    return started ? QString() : QStringLiteral("CoderTerm could not be started.");
}

} // namespace CoderTerm
