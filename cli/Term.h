#pragma once

// How pluminate-harness draws on a terminal: colours, a working line and Markdown.
// Everything here is plain text when the stream is not a terminal.

#include <QElapsedTimer>
#include <QObject>
#include <QRegularExpression>
#include <QString>
#include <QTimer>

#include <cstdio>
#include <functional>
#include <unistd.h>

namespace Term {

inline bool styled(int fd) {
    static const bool plain = qEnvironmentVariableIsSet("NO_COLOR") || qgetenv("TERM") == "dumb";
    return !plain && ::isatty(fd);
}

// Wraps text in an SGR code ("1" bold, "2" dim, "31" red, ...) for that stream.
inline QString paint(const QString &text, const char *code, int fd = STDERR_FILENO) {
    if (!styled(fd) || text.isEmpty()) return text;
    return QStringLiteral("\x1b[%1m%2\x1b[0m").arg(QLatin1String(code), text);
}

// Agents echo file contents and command output; their escape codes must not drive the terminal.
inline QString sanitized(QString text) {
    static const QRegularExpression control(QStringLiteral("[\\x00-\\x08\\x0b-\\x1f\\x7f-\\x9f]"));
    return text.remove(control);
}

// The "working" line under the output. Anything else printed must call clear() first.
class Spinner : public QObject {
public:
    Spinner() {
        m_timer.setInterval(90);
        connect(&m_timer, &QTimer::timeout, this, [this] { draw(); });
    }

    // label() says what is going on; an empty answer hides the line for now.
    void start(std::function<QString()> label) {
        if (!::isatty(STDERR_FILENO)) return;
        m_label = std::move(label);
        m_elapsed.start();
        m_timer.start();
    }

    void stop() {
        m_timer.stop();
        clear();
    }

    static void clear() {
        if (!s_shown) return;
        std::fputs("\r\x1b[2K", stderr);
        s_shown = false;
    }

private:
    void draw() {
        const QString label = m_label();
        if (label.isEmpty()) {
            clear();
            return;
        }
        static const char *frames[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
        const QString line = paint(QString::fromUtf8(frames[m_frame++ % 10]), "36") + QLatin1Char(' ') + label
            + paint(QStringLiteral("  %1s · Ctrl-C to stop").arg(m_elapsed.elapsed() / 1000), "2");
        std::fputs(("\r\x1b[2K" + line).toUtf8().constData(), stderr);
        std::fflush(stderr);
        s_shown = true;
    }

    static inline bool s_shown = false;
    std::function<QString()> m_label;
    QElapsedTimer m_elapsed;
    QTimer m_timer;
    int m_frame = 0;
};

// Formats streamed Markdown a line at a time.
class Markdown {
public:
    // Returns what is ready to print; an unfinished line is kept back.
    QString feed(const QString &delta) {
        m_pending += delta;
        QString ready;
        for (int i; (i = m_pending.indexOf(QLatin1Char('\n'))) >= 0; m_pending.remove(0, i + 1)) {
            ready += line(m_pending.left(i)) + QLatin1Char('\n');
        }
        return ready;
    }

    QString finish() {
        const QString rest = m_pending.isEmpty() ? QString() : line(m_pending) + QLatin1Char('\n');
        m_pending.clear();
        m_inCode = false;
        return rest;
    }

private:
    static QString color(const QString &text, const char *code) { return paint(text, code, STDOUT_FILENO); }

    QString line(const QString &raw) {
        const QString text = sanitized(raw);
        const QString trimmed = text.trimmed();
        if (trimmed.startsWith(QLatin1String("```"))) {
            m_inCode = !m_inCode;
            const QString language = m_inCode ? trimmed.mid(3).trimmed() : QString();
            return color(m_inCode ? QStringLiteral("╭─ ") + language : QStringLiteral("╰─"), "2");
        }
        if (m_inCode) return color(QStringLiteral("│ "), "2") + color(text, "36");

        static const QRegularExpression heading(QStringLiteral("^#{1,6}\\s+(.*)$"));
        if (const auto m = heading.match(text); m.hasMatch()) return color(m.captured(1), "1;35");
        static const QRegularExpression bullet(QStringLiteral("^(\\s*)[-*+]\\s+(.*)$"));
        if (const auto m = bullet.match(text); m.hasMatch()) {
            return m.captured(1) + color(QStringLiteral("• "), "36") + inlined(m.captured(2));
        }
        return inlined(text);
    }

    // `code` and **bold**; markers inside code are left alone.
    static QString inlined(const QString &text) {
        static const QRegularExpression span(QStringLiteral("`([^`]+)`|\\*\\*([^*]+)\\*\\*"));
        QString result;
        qsizetype at = 0;
        for (auto it = span.globalMatch(text); it.hasNext();) {
            const auto m = it.next();
            result += text.mid(at, m.capturedStart() - at);
            result += m.capturedStart(1) >= 0 ? color(m.captured(1), "33") : color(m.captured(2), "1");
            at = m.capturedEnd();
        }
        return result + text.mid(at);
    }

    QString m_pending;
    bool m_inCode = false;
};

} // namespace Term
