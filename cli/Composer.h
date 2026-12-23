#pragma once

// The chat's input box. It owns a small region under the normal output: the unfinished reply line,
// the working line, queued messages, the box and a footer. Everything else scrolls up above it, so
// the terminal's scrollback and copy and paste keep working.

#include "Term.h"

#include <QList>
#include <QSocketNotifier>
#include <QStringList>

#include <cstdlib>
#include <poll.h>
#include <termios.h>
#include <wchar.h>

namespace Term {

struct Command {
    const char *name;
    const char *args;
    const char *help;
};

// One line of a list to pick from.
struct Choice {
    QString label;
    QString hint;
    std::function<void()> run;
    std::function<bool()> checked; // set for a checkbox: picking it toggles and the list stays open
};

// One of the clickable words above the box.
struct Button {
    QString label;
    const char *code; // its colour
    std::function<void()> run; // none: nothing to click
};

// Terminal cells a character takes.
inline int cells(char32_t c) {
    if (c >= 0x1F300 && c <= 0x1FAFF) return 2; // emoji, which older width tables miss
    const int width = ::wcwidth(static_cast<wchar_t>(c));
    return width < 0 ? 1 : width;
}

// The start of a plain text, cut to fit; with fromEnd, its end.
inline QString fit(const QString &text, int width, bool fromEnd = false) {
    const QList<uint> chars = text.toUcs4();
    int used = 0;
    qsizetype n = 0;
    for (; n < chars.size(); ++n) {
        used += cells(chars[fromEnd ? chars.size() - 1 - n : n]);
        if (used > width) break;
    }
    const auto *data = reinterpret_cast<const char32_t *>(chars.constData());
    return QString::fromUcs4(fromEnd ? data + chars.size() - n : data, n);
}

inline int widthOf(const QString &text) {
    int width = 0;
    for (const uint c : text.toUcs4()) width += cells(c);
    return width;
}

class Composer : public QObject {
public:
    std::function<void(const QString &)> onSubmit;
    std::function<void(bool)> onAnswer;    // to ask()
    std::function<void()> onEscape;        // Esc with nothing else to dismiss
    std::function<void()> onEof;           // Ctrl-D on an empty box
    std::function<void()> onOptions;       // Ctrl-O
    std::function<QString()> activity;     // the working line; empty hides it
    std::function<QString()> partial;      // the reply line still being written
    std::function<QString()> footer;
    std::function<QStringList()> queued;
    std::function<QList<Button>()> buttons; // an empty list hides the strip
    std::function<bool()> busy;
    QList<Command> commands;

    ~Composer() override { stop(); }

    bool active() const { return m_active; }

    void start() {
        if (m_active || ::tcgetattr(STDIN_FILENO, &s_saved) != 0) return;
        termios raw = s_saved;
        raw.c_lflag &= ~(ICANON | ECHO | IEXTEN); // ISIG stays, so Ctrl-C is still a signal
        raw.c_iflag &= ~(ICRNL | IXON);
        raw.c_cc[VSUSP] = _POSIX_VDISABLE;
        raw.c_cc[VQUIT] = _POSIX_VDISABLE;
        raw.c_cc[VMIN] = 1;
        raw.c_cc[VTIME] = 0;
        ::tcsetattr(STDIN_FILENO, TCSANOW, &raw);
        s_raw = true;
        std::atexit(&Composer::restore);
        write(QStringLiteral("\x1b[?2004h")); // pastes arrive marked, so their newlines do not send
        m_active = true;
        m_input = std::make_unique<QSocketNotifier>(STDIN_FILENO, QSocketNotifier::Read);
        connect(m_input.get(), &QSocketNotifier::activated, this, [this] { read(); });
        m_escape.setSingleShot(true);
        m_escape.setInterval(60);
        connect(&m_escape, &QTimer::timeout, this, [this] { loneEscape(); });
        m_tick.setInterval(90);
        connect(&m_tick, &QTimer::timeout, this, [this] { refresh(); });
        m_tick.start(); // the first tick draws it, or the first print, which puts text above
    }

    void stop() {
        if (!m_active) return;
        m_active = false;
        m_tick.stop();
        m_input.reset();
        write(erase());
        restore();
    }

    // Writes whole lines above the region.
    void print(const QString &text) {
        QString out = erase() + text;
        if (!text.isEmpty() && !text.endsWith(QLatin1Char('\n'))) out += QLatin1Char('\n');
        write(out + draw());
    }

    void clearScreen() {
        erase();
        write(QStringLiteral("\x1b[2J\x1b[H") + draw());
    }

    void refresh() {
        if (!m_active) return;
        ++m_frame;
        const Frame frame = render();
        if (frame.text == m_shown.text && frame.cursorRow == m_shown.cursorRow && frame.cursorColumn == m_shown.cursorColumn
            && columns() == m_columns) {
            return;
        }
        const QString clear = erase();
        write(clear + place(frame));
    }

    // A yes-or-no question in place of the box. The draft is kept.
    void ask(const QString &question) {
        m_question = question;
        m_quiet.start();
        refresh();
    }

    // A list in place of the box: arrows move, typing filters, Enter runs one, Esc leaves.
    void pick(const QString &title, const QList<Choice> &choices, int current = 0) {
        m_title = title;
        m_choices = choices;
        m_filter.clear();
        m_at = qBound(0, current, qMax(0, int(choices.size()) - 1));
        m_top = 0;
        refresh();
    }

    bool closeList() {
        if (m_choices.isEmpty()) return false;
        m_choices.clear();
        refresh();
        return true;
    }

    void dismiss() {
        m_question.clear();
        refresh();
    }

    bool empty() const { return m_text.isEmpty(); }
    QString draft() const { return QString::fromUcs4(m_text.constData(), m_text.size()); }

    void setDraft(const QString &text) {
        const QList<uint> chars = text.toUcs4();
        m_text = QList<char32_t>(chars.begin(), chars.end());
        m_cursor = m_text.size();
        m_selected = 0;
        refresh();
    }

private:
    struct Frame {
        QString text;         // rows joined by newlines
        QList<int> widths;    // cells used by each row
        int cursorRow = 0;
        int cursorColumn = 0;
        int firstChoiceRow = 0; // where the list's rows are, for the mouse
        int firstChoice = 0;    // which of the filtered choices the first of them shows
        int choiceRows = 0;
        struct Hit {
            int row, from, to; // cells from..to-1 of that row
            std::function<void()> run;
        };
        QList<Hit> hits; // the buttons on screen
    };

    static void restore() {
        if (!s_raw) return;
        s_raw = false;
        if (s_mouse) std::fputs("\x1b[?1000l\x1b[?1006l", stderr);
        s_mouse = false;
        std::fputs("\x1b[?2004l\x1b[?25h", stderr);
        std::fflush(stderr);
        ::tcsetattr(STDIN_FILENO, TCSANOW, &s_saved);
    }

    static void write(const QString &text) {
        const QByteArray bytes = text.toUtf8();
        std::fwrite(bytes.constData(), 1, bytes.size(), stderr);
        std::fflush(stderr);
    }

    static winsize size() {
        winsize s{};
        if (::ioctl(STDERR_FILENO, TIOCGWINSZ, &s) != 0 || !s.ws_col) s = {24, 80, 0, 0};
        return s;
    }
    static int columns() { return qMax<int>(size().ws_col, 20); }

    // Moves to where the region started and clears from there down.
    QString erase() {
        if (m_shown.widths.isEmpty()) return {};
        // A narrower terminal has rewrapped what was drawn, so rows are counted again.
        const int now = columns();
        int up = m_shown.cursorColumn / now;
        for (int i = 0; i < m_shown.cursorRow; ++i) up += qMax(1, (m_shown.widths[i] + now - 1) / now);
        m_shown = {};
        return (up > 0 ? QStringLiteral("\x1b[%1A").arg(up) : QString()) + QStringLiteral("\r\x1b[J");
    }

    QString draw() { return m_active ? place(render()) : QString(); }

    QString place(const Frame &frame) {
        m_shown = frame;
        m_top = frame.firstChoice;
        m_columns = columns();
        QString out = frame.text;
        const int up = frame.widths.size() - 1 - frame.cursorRow;
        if (up > 0) out += QStringLiteral("\x1b[%1A").arg(up);
        out += QLatin1Char('\r');
        if (frame.cursorColumn > 0) out += QStringLiteral("\x1b[%1C").arg(frame.cursorColumn);
        // Clicks are only asked for while there is something to click: otherwise the terminal keeps
        // its own selecting and scrolling.
        if (const bool mouse = !m_choices.isEmpty() || !frame.hits.isEmpty(); mouse != s_mouse) {
            s_mouse = mouse;
            out += mouse ? QStringLiteral("\x1b[?1000h\x1b[?1006h") : QStringLiteral("\x1b[?1000l\x1b[?1006l");
        }
        return out;
    }

    Frame render() const {
        const int width = columns() - 1; // the last column stays free, so no row wraps by itself
        Frame frame;
        QStringList rows;
        const auto add = [&](const QString &painted, int used) {
            rows << painted;
            frame.widths << used;
        };
        const auto plain = [&](const QString &text, const char *code) {
            const QString shown = fit(text, width);
            add(paint(shown, code), widthOf(shown));
        };

        if (const QString text = partial ? partial() : QString(); !text.isEmpty()) {
            const QString shown = fit(sanitized(text).replace(QLatin1Char('\t'), QLatin1Char(' ')), width, true);
            add(shown, widthOf(shown));
        }
        if (const QString text = activity ? activity() : QString(); !text.isEmpty()) {
            static const char *frames[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
            const QString shown = fit(text, width - 2);
            add(paint(QString::fromUtf8(frames[m_frame % 10]), "36") + QLatin1Char(' ') + shown, widthOf(shown) + 2);
        }
        const QStringList waiting = queued ? queued() : QStringList();
        for (const QString &message : waiting.mid(0, 3)) {
            plain(QStringLiteral("  queued: ") + sanitized(message).replace(QLatin1Char('\n'), QLatin1Char(' ')), "2");
        }
        if (waiting.size() > 3) plain(QStringLiteral("  and %1 more").arg(waiting.size() - 3), "2");

        if (const QList<Button> strip = buttons && m_choices.isEmpty() && m_question.isEmpty() ? buttons() : QList<Button>();
            !strip.isEmpty()) {
            QString line;
            int used = 0;
            for (const Button &button : strip) {
                const QString label = fit(sanitized(button.label), width - 2);
                const int wide = widthOf(label);
                if (used > 0 && used + 3 + wide > width) {
                    add(line, used);
                    line.clear();
                    used = 0;
                }
                const int gap = used > 0 ? 3 : 2;
                if (button.run) frame.hits << Frame::Hit{int(rows.size()), used + gap, used + gap + wide, button.run};
                line += QString(gap, QLatin1Char(' ')) + paint(label, button.code);
                used += gap + wide;
            }
            add(line, used);
        }

        const QString rule = QString(width - 2, QChar(0x2500));
        add(paint(QStringLiteral("╭") + rule + QStringLiteral("╮"), "2"), width);
        const int inner = width - 4;
        const auto boxed = [&](const QString &lead, const char *leadCode, const QString &body, const char *bodyCode) {
            const int used = widthOf(lead) + widthOf(body);
            add(paint(QStringLiteral("│ "), "2") + paint(lead, leadCode)
                    + (bodyCode ? paint(body, bodyCode) : body) + QString(qMax(0, inner - used), QLatin1Char(' '))
                    + paint(QStringLiteral(" │"), "2"),
                width);
        };
        if (!m_choices.isEmpty()) {
            const QString title = fit(m_title + QStringLiteral(": "), inner - 1);
            const QString filter = fit(m_filter, qMax(0, inner - widthOf(title) - 1), true);
            frame.cursorRow = rows.size();
            frame.cursorColumn = 2 + widthOf(title) + widthOf(filter);
            boxed(title, "1", filter, nullptr);
        } else if (!m_question.isEmpty()) {
            const QString question = fit(m_question, inner - 8);
            frame.cursorRow = rows.size();
            frame.cursorColumn = 2 + widthOf(question) + 7;
            boxed(question, "1", QStringLiteral(" [Y/n] "), nullptr);
        } else if (m_text.isEmpty()) {
            frame.cursorRow = rows.size();
            frame.cursorColumn = 4;
            boxed(QStringLiteral("> "), "1;36",
                  fit(busy && busy() ? QStringLiteral("Type to queue a message") : QStringLiteral("Ask anything, or / for commands"), inner - 2),
                  "2");
        } else {
            int cursorLine = 0, cursorCell = 0;
            const QStringList lines = wrap(inner - 2, &cursorLine, &cursorCell);
            const int visible = qBound(1, size().ws_row - 14, 8);
            const int first = qMax(0, cursorLine - visible + 1);
            for (int i = first; i < qMin<int>(lines.size(), first + visible); ++i) {
                if (i == cursorLine) {
                    frame.cursorRow = rows.size();
                    frame.cursorColumn = 4 + cursorCell;
                }
                boxed(i == 0 ? QStringLiteral("> ") : QStringLiteral("  "), "1;36", lines[i], nullptr);
            }
        }
        add(paint(QStringLiteral("╰") + rule + QStringLiteral("╯"), "2"), width);

        if (!m_choices.isEmpty()) {
            const QList<int> found = filtered();
            const int shown = qBound(3, size().ws_row - 10, 10);
            // Scrolls only when the selection leaves the window, so a click never moves the rows.
            const int top = qBound(0, qBound(m_at - shown + 1, m_top, m_at), qMax(0, int(found.size()) - shown));
            frame.firstChoiceRow = rows.size();
            frame.firstChoice = top;
            for (int i = top; i < top + shown && i < found.size(); ++i) {
                const Choice &choice = m_choices[found[i]];
                QString line = i == m_at ? QStringLiteral("❯ ") : QStringLiteral("  ");
                if (choice.checked) line += choice.checked() ? QStringLiteral("[x] ") : QStringLiteral("[ ] ");
                line += sanitized(choice.label);
                if (!choice.hint.isEmpty()) line += QStringLiteral("  ") + sanitized(choice.hint);
                plain(line, i == m_at ? "36" : "0");
                ++frame.choiceRows;
            }
            const QString keys = checklist() ? QStringLiteral("  %1 of %2 · ↑↓ move · click or Space toggles · type to filter · Esc done")
                                             : QStringLiteral("  %1 of %2 · ↑↓ move · type to filter · Enter select · Esc cancel");
            plain(found.isEmpty() ? QStringLiteral("  Nothing matches · Esc to leave") : keys.arg(m_at + 1).arg(found.size()), "2");
            frame.text = rows.join(QLatin1Char('\n'));
            return frame;
        }

        const QList<Command> matches = m_question.isEmpty() ? menu() : QList<Command>();
        const int listed = qMin<int>(matches.size(), qMax(3, size().ws_row - 10));
        const int from = qMax(0, m_selected - listed + 1);
        for (int i = from; i < from + listed && i < matches.size(); ++i) {
            const QString usage = QStringLiteral("/%1 %2").arg(QLatin1String(matches[i].name), QLatin1String(matches[i].args));
            plain((i == m_selected ? QStringLiteral("❯ ") : QStringLiteral("  ")) + usage.leftJustified(24)
                      + QLatin1String(matches[i].help),
                  i == m_selected ? "36" : "2");
        }
        if (matches.isEmpty()) {
            plain(QStringLiteral("  ") + (m_question.isEmpty() ? (footer ? footer() : QString())
                                                             : QStringLiteral("y or Enter to run · n or Esc to decline")),
                  "2");
        }
        frame.text = rows.join(QLatin1Char('\n'));
        return frame;
    }

    // The draft as box rows, and where the cursor falls in them.
    QStringList wrap(int width, int *cursorLine, int *cursorCell) const {
        QStringList lines{QString()};
        int used = 0;
        for (qsizetype i = 0; i <= m_text.size(); ++i) {
            const char32_t c = i < m_text.size() ? m_text[i] : U'\0';
            const int w = i < m_text.size() && c != U'\n' ? cells(c) : 0;
            if (used + w > width || (i == m_cursor && used >= width)) {
                lines << QString();
                used = 0;
            }
            if (i == m_cursor) {
                *cursorLine = lines.size() - 1;
                *cursorCell = used;
            }
            if (i == m_text.size()) break;
            if (c == U'\n') {
                lines << QString();
                used = 0;
            } else {
                lines.last() += QString::fromUcs4(&c, 1);
                used += w;
            }
        }
        return lines;
    }

    // Commands matching what is typed, while it is still just a command name.
    QList<Command> menu() const {
        QList<Command> matches;
        if (m_text.isEmpty() || m_text[0] != U'/' || m_menuClosed || m_text.contains(U' ') || m_text.contains(U'\n')) return matches;
        const QString typed = draft().mid(1);
        for (const Command &command : commands) {
            if (QString::fromLatin1(command.name).startsWith(typed)) matches << command;
        }
        return matches;
    }

    // The choices holding every word of the filter.
    QList<int> filtered() const {
        const QStringList words = m_filter.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        QList<int> found;
        for (int i = 0; i < m_choices.size(); ++i) {
            const QString text = m_choices[i].label + QLatin1Char(' ') + m_choices[i].hint;
            bool all = true;
            for (const QString &word : words) all = all && text.contains(word, Qt::CaseInsensitive);
            if (all) found << i;
        }
        return found;
    }

    void move(int step) { m_at = qBound(0, m_at + step, qMax(0, int(filtered().size()) - 1)); }

    void choose() {
        const QList<int> found = filtered();
        if (m_at >= found.size()) return;
        const auto run = m_choices[found[m_at]].run;
        if (!m_choices[found[m_at]].checked) m_choices.clear();
        if (run) run();
    }

    bool checklist() const { return !m_choices.isEmpty() && m_choices.first().checked != nullptr; }

    // "<button;column;rowM" for a press, ending in "m" for a release.
    void mouse(const QByteArray &code) {
        const QList<QByteArray> fields = code.mid(1, code.size() - 2).split(';');
        if ((m_choices.isEmpty() && m_shown.hits.isEmpty()) || !code.endsWith('M') || fields.size() != 3) return;
        const int button = fields[0].toInt();
        if (button == 64) move(-1); // the wheel
        else if (button == 65) move(1);
        else if (button == 0) {
            // Rows are counted from the top of the screen and the region does not know where it is,
            // so the click waits until the terminal says which row the cursor is on.
            m_click = fields[2].toInt();
            m_clickColumn = fields[1].toInt() - 1;
            write(QStringLiteral("\x1b[6n"));
        }
    }

    // "row;columnR", the answer to that question.
    void clicked(const QByteArray &code) {
        const int cursorRow = code.left(code.indexOf(';')).toInt();
        const int clickedRow = m_click - (cursorRow - m_shown.cursorRow);
        m_click = 0;
        for (const Frame::Hit &hit : std::as_const(m_shown.hits)) {
            if (hit.row != clickedRow || m_clickColumn < hit.from || m_clickColumn >= hit.to) continue;
            const auto run = hit.run; // running it may redraw
            run();
            return;
        }
        const int row = clickedRow - m_shown.firstChoiceRow;
        if (m_choices.isEmpty() || row < 0 || row >= m_shown.choiceRows) return;
        m_at = m_shown.firstChoice + row;
        choose();
    }

    void read() {
        char chunk[4096];
        const auto n = ::read(STDIN_FILENO, chunk, sizeof chunk);
        if (n == 0) {
            m_input->setEnabled(false);
            if (onEof) onEof();
            return;
        }
        if (n < 0) return;
        m_escape.stop();
        m_bytes.append(chunk, n);
        parse();
        refresh();
    }

    void parse() {
        while (m_active && !m_bytes.isEmpty()) {
            if (m_pasting) {
                const int end = m_bytes.indexOf("\x1b[201~");
                if (end < 0) return;
                paste(QString::fromUtf8(m_bytes.left(end)));
                m_bytes.remove(0, end + 6);
                m_pasting = false;
                continue;
            }
            const uchar c = m_bytes[0];
            if (c == 0x1b) {
                if (!escapeSequence()) {
                    m_escape.start(); // alone, or the rest is still on its way
                    return;
                }
                continue;
            }
            const int length = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
            if (m_bytes.size() < length) return;
            const QByteArray one = m_bytes.left(length);
            m_bytes.remove(0, length);
            if (length > 1 || (c >= 0x20 && c != 0x7f)) {
                const QList<uint> chars = QString::fromUtf8(one).toUcs4();
                if (!chars.isEmpty()) typed(chars[0]);
            } else {
                control(c);
            }
        }
    }

    // False while the sequence is incomplete.
    bool escapeSequence() {
        if (m_bytes.size() < 2) return false;
        const char second = m_bytes[1];
        if (second == '[' || second == 'O') {
            int end = 2;
            while (end < m_bytes.size() && (m_bytes[end] < 0x40 || m_bytes[end] > 0x7e)) ++end;
            if (end >= m_bytes.size()) return false;
            const QByteArray code = m_bytes.mid(2, end - 1);
            m_bytes.remove(0, end + 1);
            if (code == "200~") m_pasting = true;
            else if (code.startsWith('<')) mouse(code);
            else if (m_click && code.endsWith('R')) clicked(code);
            else if (m_question.isEmpty()) key(code);
            return true;
        }
        m_bytes.remove(0, 2);
        if (!m_question.isEmpty() || !m_choices.isEmpty()) return true;
        if (second == '\r' || second == '\n') insert(U'\n');
        else if (second == 'b') wordLeft();
        else if (second == 'f') wordRight();
        else if (second == 0x7f) deleteWord();
        return true;
    }

    void key(const QByteArray &code) {
        if (!m_choices.isEmpty()) {
            if (code == "A") move(-1);
            else if (code == "B") move(1);
            else if (code == "5~") move(-10);
            else if (code == "6~") move(10);
            return;
        }
        const QList<Command> matches = menu();
        if (code == "A") {
            if (!matches.isEmpty()) m_selected = qMax(0, m_selected - 1);
            else if (!moveLine(-1)) recall(-1);
        } else if (code == "B") {
            if (!matches.isEmpty()) m_selected = qMin<int>(matches.size() - 1, m_selected + 1);
            else if (!moveLine(1)) recall(1);
        } else if (code == "C") {
            m_cursor = qMin<qsizetype>(m_text.size(), m_cursor + 1);
        } else if (code == "D") {
            m_cursor = qMax<qsizetype>(0, m_cursor - 1);
        } else if (code == "1;3C" || code == "1;5C") {
            wordRight();
        } else if (code == "1;3D" || code == "1;5D") {
            wordLeft();
        } else if (code == "H" || code == "1~") {
            lineStart();
        } else if (code == "F" || code == "4~") {
            lineEnd();
        } else if (code == "3~" && m_cursor < m_text.size()) {
            m_text.removeAt(m_cursor);
        }
    }

    void loneEscape() {
        if (m_bytes != "\x1b") return;
        m_bytes.clear();
        if (!m_choices.isEmpty()) m_choices.clear();
        else if (!m_question.isEmpty()) answer(false);
        else if (!menu().isEmpty()) m_menuClosed = true;
        else if (onEscape) onEscape();
        refresh();
    }

    void typed(char32_t c) {
        if (checklist() && c == U' ') return choose();
        if (!m_choices.isEmpty()) {
            m_filter += QString::fromUcs4(&c, 1);
            m_at = 0;
            return;
        }
        if (!m_question.isEmpty()) {
            // Only after a pause: words still being typed must not answer the question.
            const bool settled = m_quiet.elapsed() > 500;
            m_quiet.start();
            if (settled && (c == U'y' || c == U'Y')) return answer(true);
            if (settled && (c == U'n' || c == U'N')) return answer(false);
        }
        insert(c);
    }

    void answer(bool yes) {
        m_question.clear();
        if (onAnswer) onAnswer(yes);
    }

    void control(uchar c) {
        if (!m_choices.isEmpty()) {
            if (c == '\r') choose();
            else if (c == 0x10) move(-1);
            else if (c == 0x0e) move(1);
            else if (c == 0x7f || c == 0x08) {
                m_filter.chop(1);
                m_at = 0;
            }
            return;
        }
        if (!m_question.isEmpty()) {
            if (c == '\r' && m_quiet.elapsed() > 500) answer(true);
            return;
        }
        switch (c) {
        case '\r': enter(); break;
        case '\n': insert(U'\n'); break;
        case '\t': complete(); break;
        case 0x7f:
        case 0x08:
            if (m_cursor > 0) m_text.removeAt(--m_cursor);
            edited();
            break;
        case 0x01: lineStart(); break;
        case 0x05: lineEnd(); break;
        case 0x02: m_cursor = qMax<qsizetype>(0, m_cursor - 1); break;
        case 0x06: m_cursor = qMin<qsizetype>(m_text.size(), m_cursor + 1); break;
        case 0x10: recall(-1); break;
        case 0x0e: recall(1); break;
        case 0x0b:
            while (m_cursor < m_text.size() && m_text[m_cursor] != U'\n') m_text.removeAt(m_cursor);
            edited();
            break;
        case 0x15:
            while (m_cursor > 0 && m_text[m_cursor - 1] != U'\n') m_text.removeAt(--m_cursor);
            edited();
            break;
        case 0x17: deleteWord(); break;
        case 0x0c: clearScreen(); break;
        case 0x0f:
            if (onOptions) onOptions();
            break;
        case 0x04:
            if (m_text.isEmpty()) {
                if (!(busy && busy()) && onEof) onEof();
            } else if (m_cursor < m_text.size()) {
                m_text.removeAt(m_cursor);
                edited();
            }
            break;
        default: break;
        }
    }

    void insert(char32_t c) {
        m_text.insert(m_cursor++, c);
        edited();
    }

    void edited() {
        m_selected = 0;
        m_menuClosed = false;
        m_recalled = m_history.size();
    }

    void paste(const QString &pasted) {
        if (!m_choices.isEmpty()) {
            m_filter += sanitized(pasted).simplified();
            m_at = 0;
            return;
        }
        QString text = pasted;
        text.replace(QLatin1String("\r\n"), QLatin1String("\n")).replace(QLatin1Char('\r'), QLatin1Char('\n'));
        text.replace(QLatin1Char('\t'), QLatin1String("    "));
        for (const uint c : text.toUcs4()) {
            if (c == U'\n' || (c >= 0x20 && (c < 0x7f || c > 0x9f))) m_text.insert(m_cursor++, c);
        }
        edited();
    }

    void complete() {
        const QList<Command> matches = menu();
        if (matches.isEmpty()) return;
        const Command &chosen = matches[qBound(0, m_selected, matches.size() - 1)];
        setDraft(QLatin1Char('/') + QString::fromLatin1(chosen.name) + (*chosen.args ? QStringLiteral(" ") : QString()));
    }

    void enter() {
        if (m_cursor > 0 && m_text[m_cursor - 1] == U'\\') { // a trailing backslash continues the line
            m_text[m_cursor - 1] = U'\n';
            return;
        }
        QString text = draft();
        if (const QList<Command> matches = menu(); !matches.isEmpty()) {
            text = QLatin1Char('/') + QString::fromLatin1(matches[qBound(0, m_selected, matches.size() - 1)].name);
        }
        if (text.trimmed().isEmpty()) return;
        if (m_history.isEmpty() || m_history.last() != text) m_history << text;
        m_text.clear();
        m_cursor = 0;
        edited();
        if (onSubmit) onSubmit(text);
    }

    void recall(int step) {
        const int to = qBound(0, m_recalled + step, m_history.size());
        if (to == m_recalled) return;
        if (m_recalled == m_history.size()) m_stash = draft();
        const QString text = to == m_history.size() ? m_stash : m_history[to];
        setDraft(text);
        m_menuClosed = true;
        m_recalled = to;
    }

    qsizetype startOfLine(qsizetype at) const {
        while (at > 0 && m_text[at - 1] != U'\n') --at;
        return at;
    }
    void lineStart() { m_cursor = startOfLine(m_cursor); }
    void lineEnd() {
        while (m_cursor < m_text.size() && m_text[m_cursor] != U'\n') ++m_cursor;
    }

    bool moveLine(int step) {
        const qsizetype start = startOfLine(m_cursor), column = m_cursor - start;
        qsizetype target = start;
        if (step < 0) {
            if (start == 0) return false;
            target = startOfLine(start - 1);
        } else {
            while (target < m_text.size() && m_text[target] != U'\n') ++target;
            if (target == m_text.size()) return false;
            ++target;
        }
        m_cursor = target;
        while (m_cursor < m_text.size() && m_text[m_cursor] != U'\n' && m_cursor - target < column) ++m_cursor;
        return true;
    }

    static bool space(char32_t c) { return c == U' ' || c == U'\n'; }
    void wordLeft() {
        while (m_cursor > 0 && space(m_text[m_cursor - 1])) --m_cursor;
        while (m_cursor > 0 && !space(m_text[m_cursor - 1])) --m_cursor;
    }
    void wordRight() {
        while (m_cursor < m_text.size() && space(m_text[m_cursor])) ++m_cursor;
        while (m_cursor < m_text.size() && !space(m_text[m_cursor])) ++m_cursor;
    }
    void deleteWord() {
        const qsizetype end = m_cursor;
        wordLeft();
        m_text.remove(m_cursor, end - m_cursor);
        edited();
    }

    static inline termios s_saved{};
    static inline bool s_raw = false;
    static inline bool s_mouse = false;

    bool m_active = false;
    bool m_pasting = false;
    bool m_menuClosed = false;
    QList<char32_t> m_text;
    qsizetype m_cursor = 0;
    QStringList m_history;
    QString m_stash;
    int m_recalled = 0;
    int m_selected = 0;
    QString m_question;
    QString m_title;
    QString m_filter;
    QList<Choice> m_choices;
    int m_at = 0;
    int m_top = 0;   // the first choice on show
    int m_click = 0; // the screen row of a click not yet placed
    int m_clickColumn = 0;
    QElapsedTimer m_quiet;
    QByteArray m_bytes;
    std::unique_ptr<QSocketNotifier> m_input;
    QTimer m_tick;
    QTimer m_escape;
    Frame m_shown;
    int m_columns = 0;
    int m_frame = 0;
};

} // namespace Term
