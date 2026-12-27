#pragma once

// How pluminate-ai draws on a terminal: colours, a working line and Markdown.
// Everything here is plain text when the stream is not a terminal.

#include <QElapsedTimer>
#include <QObject>
#include <QRegularExpression>
#include <QString>
#include <QTimer>

#include <cstdio>
#include <functional>
#include <sys/ioctl.h>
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

// What the user put between backticks is painted gray, the backticks included.
inline constexpr const char *quotedCode = "90";

// Which characters of a text are quoted like that. A pair does not reach over a line break.
inline QList<bool> quoted(const QList<char32_t> &text) {
    QList<bool> marks(text.size(), false);
    qsizetype open = -1;
    for (qsizetype i = 0; i < text.size(); ++i) {
        if (text[i] == U'\n') open = -1;
        if (text[i] != U'`') continue;
        if (open >= 0 && i > open + 1) {
            std::fill(marks.begin() + open, marks.begin() + i + 1, true);
            open = -1;
        } else {
            open = i;
        }
    }
    return marks;
}

// A message of the user's in one SGR code, its quoted parts in gray.
inline QString paintQuoted(const QString &line, const char *code, int fd = STDERR_FILENO) {
    static const QRegularExpression span(QStringLiteral("`[^`\n]+`"));
    QString result;
    qsizetype at = 0;
    for (auto it = span.globalMatch(line); it.hasNext();) {
        const auto m = it.next();
        result += paint(line.mid(at, m.capturedStart() - at), code, fd) + paint(m.captured(), quotedCode, fd);
        at = m.capturedEnd();
    }
    return result + paint(line.mid(at), code, fd);
}

// Agents echo file contents and command output; their escape codes must not drive the terminal.
inline QString sanitized(QString text) {
    // Whole colour and title sequences first, so their tails do not stay behind as text.
    static const QRegularExpression sequence(
        QStringLiteral("\\x1b(?:\\[[0-?]*[ -/]*[@-~]|\\][^\\x07\\x1b]*(?:\\x07|\\x1b\\\\))"));
    text.remove(sequence);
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

    void restart() { m_elapsed.restart(); }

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
        // A line that wraps cannot be cleared again, so it is cut to the terminal's width.
        struct winsize size {};
        const int columns = ::ioctl(STDERR_FILENO, TIOCGWINSZ, &size) == 0 && size.ws_col ? size.ws_col : 80;
        const QString tail = QStringLiteral("  %1s · Ctrl-C to stop").arg(m_elapsed.elapsed() / 1000);
        const QString shown = label.left(qMax(0, columns - 3));
        const QString line = paint(QString::fromUtf8(frames[m_frame++ % 10]), "36") + QLatin1Char(' ') + shown
            + (shown.size() + tail.size() + 3 <= columns ? paint(tail, "2") : QString());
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

    // Ends an unfinished line. An open code block stays open: events can arrive inside one.
    QString flush() {
        const QString rest = m_pending.isEmpty() ? QString() : line(m_pending) + QLatin1Char('\n');
        m_pending.clear();
        return rest;
    }

    void reset() { m_inCode = false; }

    // The line still being written.
    QString pending() const { return m_pending; }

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
        if (const auto m = heading.match(text); m.hasMatch()) return color(m.captured(1), "1;36");
        static const QRegularExpression bullet(QStringLiteral("^(\\s*)[-*+]\\s+(.*)$"));
        if (const auto m = bullet.match(text); m.hasMatch()) {
            return m.captured(1) + color(QStringLiteral("• "), "36") + inlined(m.captured(2));
        }
        return inlined(text);
    }

    // `code`, **bold** and [links](url); markers inside code are left alone.
    static QString inlined(const QString &text) {
        static const QRegularExpression span(QStringLiteral("`([^`]+)`|\\*\\*([^*]+)\\*\\*|\\[([^\\]]+)\\]\\(([^)\\s]+)\\)"));
        QString result;
        qsizetype at = 0;
        for (auto it = span.globalMatch(text); it.hasNext();) {
            const auto m = it.next();
            result += text.mid(at, m.capturedStart() - at);
            if (m.capturedStart(1) >= 0) {
                result += color(m.captured(1), "33");
            } else if (m.capturedStart(2) >= 0) {
                result += color(m.captured(2), "1");
            } else {
                // A local file's address only repeats its name; a web address is worth keeping.
                result += color(m.captured(3), "4");
                if (m.captured(4).startsWith(QLatin1String("http"))) result += color(QStringLiteral(" (%1)").arg(m.captured(4)), "2");
            }
            at = m.capturedEnd();
        }
        return result + text.mid(at);
    }

    QString m_pending;
    bool m_inCode = false;
};

} // namespace Term
