#pragma once

// The chat's screen: the sessions on the left, and beside them the conversation with the input box under it.
// It has the whole terminal, so it scrolls and selects by itself, and leaves the conversation behind on the way out.

#include "Term.h"

#include <QList>
#include <QPoint>
#include <QSize>
#include <QSocketNotifier>
#include <QStringList>

#include <csignal>
#include <cstdlib>
#include <functional>
#ifdef _WIN32
#include <io.h>
struct winsize {
    unsigned short ws_row;
    unsigned short ws_col;
    unsigned short ws_xpixel;
    unsigned short ws_ypixel;
};
#else
#include <poll.h>
#include <termios.h>
#endif
#include <tuple>
#include <utility>
#include <wchar.h>

#ifdef __APPLE__
#include <CoreGraphics/CoreGraphics.h>
uint64_t macKeyModifiers(); // Clipboard_mac.mm
bool macCmdVPressed();      // Clipboard_mac.mm
bool macCmdCPressed();
bool macSeesCmdC();
bool macCanReadCmdC();
bool macNaturalScrolling(); // Clipboard_mac.mm
bool hasClipboardImage();   // Clipboard_mac.mm
bool macCmdLeftPressed();   // Clipboard_mac.mm
bool macCmdRightPressed();
bool macStartKeyTap(std::function<void(int key)> onKey); // 0 = Cmd-C, 1 = Cmd-Left, 2 = Cmd-Right
void macStopKeyTap();
void macSetKeyTapState(bool focused, bool hasSelection, bool boxActive);
#endif

namespace Term {

struct Command {
    QString name;
    QString args;
    QString help;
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
    bool joined = false;       // belongs to the one before it, and stays on its row
    bool newRow = false;
    std::function<void()> middle; // middle-click action, if any
};

// Terminal cells a character takes.
inline int cells(char32_t c) {
    if (c >= 0x1F300 && c <= 0x1FAFF) return 2; // emoji, which older width tables miss
#ifdef _WIN32
    if (c == 0) return 0;
    if (c < 0x20 || (c >= 0x7F && c < 0xA0)) return 0;
    if (QChar::isMark(c) || c == 0x200D || c == 0xFE0F) return 0;
    if ((c >= 0x1100 && c <= 0x115F) || (c >= 0x2E80 && c <= 0xA4CF) || (c >= 0xAC00 && c <= 0xD7A3)
        || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE10 && c <= 0xFE19) || (c >= 0xFE30 && c <= 0xFE6F)
        || (c >= 0xFF00 && c <= 0xFF60) || (c >= 0xFFE0 && c <= 0xFFE6) || (c >= 0x20000 && c <= 0x3FFFD)) {
        return 2;
    }
    return 1;
#else
    const int width = ::wcwidth(static_cast<wchar_t>(c));
    return width < 0 ? 1 : width;
#endif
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

// The start of a plain text, with … where it was cut.
inline QString elided(const QString &text, int width) {
    if (width <= 0) return {};
    return widthOf(text) <= width ? text : fit(text, width - 1) + QChar(0x2026);
}

// Breaks lines between words, where a terminal would cut through them. What follows a bullet or an
// indent lines up with it. Code, which starts with a bar, is left to the terminal.
inline QString wrapped(const QString &text, int width) {
    static const QRegularExpression escape(QStringLiteral("\\x1b\\[[0-9;]*m"));
    static const QRegularExpression lead(QStringLiteral("^ *(?:(?:[⏺•◆✓✗✻■▲>-]|\\d+\\.) )?"));
    QStringList lines = text.split(QLatin1Char('\n'));
    for (QString &line : lines) {
        const QString plain = QString(line).remove(escape);
        if (widthOf(plain) <= width || plain.startsWith(QStringLiteral("│"))) continue;
        const int hang = qMin(widthOf(lead.match(plain).captured()), width / 2);
        QString out, word, spaces, colour; // colour: what is in force where the line would break
        int column = 0;
        const auto place = [&] {
            const int wide = widthOf(QString(word).remove(escape));
            if (wide > 0 && column > hang && column + spaces.size() + wide > width) {
                out += (colour.isEmpty() ? QString() : QStringLiteral("\x1b[0m")) + QLatin1Char('\n') + QString(hang, QLatin1Char(' ')) + colour;
                column = hang;
            } else {
                out += spaces;
                column += spaces.size();
            }
            out += word;
            column += wide;
            if (column > width) column %= width; // longer than a line: the terminal cuts it
            for (auto it = escape.globalMatch(word); it.hasNext();) {
                const QString code = it.next().captured();
                colour = code == QLatin1String("\x1b[0m") ? QString() : code;
            }
            word.clear();
            spaces.clear();
        };
        for (const QChar c : std::as_const(line)) {
            if (c == QLatin1Char(' ')) {
                if (!word.isEmpty()) place();
                spaces += c;
            } else {
                word += c;
            }
        }
        place();
        line = out;
    }
    return lines.join(QLatin1Char('\n'));
}

inline int paintedWidth(const QString &painted) {
    static const QRegularExpression escape(QStringLiteral("\\x1b\\[[0-9;]*m"));
    return widthOf(QString(painted).remove(escape));
}

// The cells from..to-1 of a painted line, in its colours, or as bare text.
inline QString cellsOf(const QString &painted, int from, int to, bool bare = false) {
    static const QRegularExpression escape(QStringLiteral("\\x1b\\[[0-9;]*m"));
    QString out, colour;
    int at = 0;
    for (qsizetype i = 0; i < painted.size() && at < to;) {
        if (painted[i] == QLatin1Char('\x1b')) {
            const auto m = escape.match(painted, i, QRegularExpression::NormalMatch, QRegularExpression::AnchorAtOffsetMatchOption);
            if (m.hasMatch()) {
                colour = m.captured() == QLatin1String("\x1b[0m") ? QString() : m.captured();
                if (!bare && at >= from) out += m.captured();
                i = m.capturedEnd();
                continue;
            }
        }
        const int length = painted[i].isHighSurrogate() && i + 1 < painted.size() ? 2 : 1;
        const QString one = painted.mid(i, length);
        if (at >= from) {
            if (out.isEmpty() && !bare) out = colour;
            out += one;
        }
        at += widthOf(one);
        i += length;
    }
    return bare || colour.isEmpty() ? out : out + QStringLiteral("\x1b[0m");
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
    struct Step {
        QString mark; // empty: it is running
        const char *code;
        QString text, note;
    };
    std::function<QList<Step>()> steps;    // the plan at work, one row each
    std::function<void(const QString &)> onCopy; // the selected text, when asked to
    std::function<QString()> footer;
    std::function<QString()> notice;       // takes the footer's place for a moment
    std::function<QString()> suggestion;   // ghost text shown when the box is empty and idle; Tab or → accepts
    std::function<QList<Button>()> status; // the facts under the box, the most telling first
    std::function<QString(const QString &)> onPaste; // what to insert for a paste
    std::function<void()> onPasteImage;    // Ctrl-V, Alt-V, or a paste with no text in it
    std::function<void()> onVoice;         // Ctrl-R, to start recording and again to stop
    std::function<bool()> onEnter;         // true: Enter was taken, and nothing is sent yet
    std::function<QStringList()> queued;
    std::function<void(int, const QString &)> onUnqueue; // the × on a queued row
    std::function<QList<Button>()> buttons; // an empty list hides the strip
    std::function<bool()> busy;
    // A session in the pane on the left.
    struct Item {
        QString mark; // what it is doing, in one cell
        const char *code;
        QString title;
        bool current;
        std::function<void()> open, close;
        bool running = false; // a moving spinner takes the mark's place
        const char *markCode = nullptr; // the mark's own colour, else the row's
        QString fullTitle; // untruncated title for search filtering; falls back to title
    };
    // The frame of the moment.
    QString spinner() const {
        static const char *frames[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
        return QString::fromUtf8(frames[m_frame % 10]);
    }
    std::function<QList<Item>(int width, int most)> items; // titles cut to width; more than `most` are counted only
    std::function<QList<Item>(int width, int most)> history; // previous sessions in this folder, newest first
    std::function<void()> onNew;
    std::function<void()> onMore;
    // Header at the top of the left pane: Open in Pluminate button, git branch and +M -M diff count.
    struct PaneHeader {
        QString branch;
        int insertions = 0;
        int deletions = 0;
        std::function<void()> openChanges;
        std::function<void()> openPluminate;
    };
    std::function<PaneHeader()> paneHeader;
    // Buttons pinned to the bottom of the left pane; shown only when all are set.
    struct PaneFooter {
        std::function<void()> pull, commit, push;
        bool pullRunning = false, commitRunning = false, pushRunning = false;
    };
    std::function<PaneFooter()> paneFooter;
    // Something to browse in the pane on the right: it unfolds to show body, or else a click runs act.
    struct SideItem {
        QString key, label;
        QString stats; // painted, after the label
        QString note;  // a row of its own under it
        QStringList body;
        std::function<void()> act;
    };
    // What the right pane holds: one list per tab. The revision changes whenever the lists do.
    struct Side {
        QString session, revision;
        QList<SideItem> changes, media;
    };
    enum Tab { Changes, Media };
    enum class Zone { Side, Conversation, Sessions, History }; // what can be scrolled
    std::function<Side()> side;
    QList<Command> commands;

    // One item in the conversation log; a collapsible one also holds its open header and body.
    struct Entry {
        QString lines;
        QString openHeader;
        QString body;
        bool keep = true;
        bool open = false;
        int rows = 0;       // how many it takes right now
        int headerRows = 0; // clickable header rows, when collapsible
        quint64 id = 0;
    };
    using Page = QList<Entry>;

    ~Composer() override { stop(); }

    bool active() const { return m_active; }

    // The pane's cells, its edge included. A narrow terminal goes without one.
    static int paneWidth() {
        const int all = size().ws_col;
        return !s_alone || all < 72 ? 0 : all < 90 ? 24 : 27;
    }

    // Where the conversation starts: past the pane, with a blank cell after its edge.
    static int textLeft() { return paneWidth() > 0 ? paneWidth() + 1 : 0; }

    // The right pane's cells, its edge included. It takes a wide terminal and something to show.
    static int sideWidth() { return s_side && sideFits() ? qBound(50, (size().ws_col - textLeft()) * 2 / 5, size().ws_col - textLeft() - 80) : 0; }
    static bool sideFits() { return s_alone && size().ws_col - textLeft() >= 130; }

    // What is left for the conversation.
    static int columns() { return qMax<int>(size().ws_col - textLeft() - sideWidth(), 20); }

    // Opens a tab of the right pane, with those items unfolded and the first of them at the top.
    // Says no when there is no room for the pane or nothing for the tab.
    bool showSide(Tab tab, const QStringList &keys = {}) {
        if (!m_active || !sideFits() || !side) return false;
        updateSide();
        if ((tab == Changes ? m_sideData.changes : m_sideData.media).isEmpty()) return false;
        m_sideClosed = false;
        m_tab = tab;
        for (const QString &key : keys) m_sideOpen.insert(key);
        m_sideSeek = keys.value(0);
        ++m_sideFolds;
        refresh();
        return true;
    }

    void start() {
#ifdef _WIN32
        HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
        if (m_active || hIn == INVALID_HANDLE_VALUE || !GetConsoleMode(hIn, &s_savedMode)) return;
        DWORD raw = (s_savedMode & ~(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT))
            | ENABLE_VIRTUAL_TERMINAL_INPUT | ENABLE_WINDOW_INPUT;
        SetConsoleMode(hIn, raw);
#else
        if (m_active || ::tcgetattr(STDIN_FILENO, &s_saved) != 0) return;
        termios raw = s_saved;
        raw.c_lflag &= ~(ICANON | ECHO | IEXTEN); // ISIG stays, so Ctrl-C is still a signal
        raw.c_iflag &= ~(ICRNL | IXON);
        raw.c_cc[VSUSP] = _POSIX_VDISABLE;
        raw.c_cc[VQUIT] = _POSIX_VDISABLE;
        raw.c_cc[VMIN] = 1;
        raw.c_cc[VTIME] = 0;
        ::tcsetattr(STDIN_FILENO, TCSANOW, &raw);
#endif
        s_raw = true;
        std::atexit(&Composer::restore);
        // A screen of its own, the mouse, marked pastes, focus reports, and modifyOtherKeys (for Shift-Enter).
        m_focused = true; // until told otherwise
        write(QStringLiteral("\x1b[?1049h\x1b[2J\x1b[H\x1b[?1002h\x1b[?1006h\x1b[?2004h\x1b[?1004h\x1b[>4;1m"));
        s_alone = true;
        m_active = true;
#ifdef _WIN32
        m_winInput.setInterval(15);
        connect(&m_winInput, &QTimer::timeout, this, [this] { read(); });
        m_winInput.start();
#else
        m_input = std::make_unique<QSocketNotifier>(STDIN_FILENO, QSocketNotifier::Read);
        connect(m_input.get(), &QSocketNotifier::activated, this, [this] { read(); });
#endif
        m_escape.setSingleShot(true);
        m_escape.setInterval(60);
        connect(&m_escape, &QTimer::timeout, this, [this] { loneEscape(); });
        m_glide.timer.setInterval(40);
        connect(&m_glide.timer, &QTimer::timeout, this, [this] { glide(); });
        m_tick.setInterval(90);
        connect(&m_tick, &QTimer::timeout, this, [this] { refresh(); });
        m_tick.start(); // the first tick draws it, or the first print, which puts text above
#ifdef __APPLE__
        m_cmdVPaste.setSingleShot(true);
        m_cmdVPaste.setInterval(60);
        connect(&m_cmdVPaste, &QTimer::timeout, this, [this] {
            if (!m_active || !m_question.isEmpty() || !m_choices.isEmpty() || !onPasteImage) return;
            if (m_lastPasteAge.isValid() && m_lastPasteAge.elapsed() < 300) return;
            if (!hasClipboardImage()) return;
            m_lastPasteAge.start();
            onPasteImage();
            refresh();
        });
        m_pastePoll.setInterval(40);
        connect(&m_pastePoll, &QTimer::timeout, this, [this] {
            const bool down = macCmdVPressed();
            if (down && !m_cmdVDown && m_question.isEmpty() && m_choices.isEmpty() && onPasteImage) {
                if (!m_lastPasteAge.isValid() || m_lastPasteAge.elapsed() >= 300) m_cmdVPaste.start();
            }
            m_cmdVDown = down;

            // The terminal keeps Cmd-C to itself, and cannot see what is selected here. Without the tap, which
            // takes these keys, they are read here. Always noted, so that a key still held is not a new press.
            const bool poll = !m_keyTap && m_focused;
            const bool copy = macCmdCPressed();
            if (poll && copy && !m_cmdCDown) copySelected();
            m_cmdCDown = copy;
            const bool left = macCmdLeftPressed();
            if (poll && left && !m_cmdLeftDown) tapped(1);
            m_cmdLeftDown = left;
            const bool right = macCmdRightPressed();
            if (poll && right && !m_cmdRightDown) tapped(2);
            m_cmdRightDown = right;
            syncKeyTap(); // for what changed without a repaint
        });
        m_pastePoll.start();
        // Called on the tap's own thread, which must not wait for this one.
        const bool tap = qgetenv("PL_AI_KEY_TAP") != "off"; // tests leave the real keyboard alone
        m_keyTap = tap && macStartKeyTap([this](int key) {
            QMetaObject::invokeMethod(this, [this, key] { tapped(key); }, Qt::QueuedConnection);
        });
        m_tapNoticeAge.invalidate();
        if (tap && !m_keyTap && macSeesCmdC()) m_tapNoticeAge.start(); // elsewhere no permission would help
        syncKeyTap();
#endif
    }

    void stop() {
        if (!m_active) return;
        endGlide();
        m_active = false;
        m_tick.stop();
#ifdef __APPLE__
        m_pastePoll.stop();
        m_cmdVPaste.stop();
        m_keyTap = false; // restore() ends it
#endif
#ifdef _WIN32
        m_winInput.stop();
#else
        m_input.reset();
#endif
        restore();
        // Gone with its screen otherwise.
        const int width = qMax<int>(size().ws_col, 20) - 1;
        for (const Entry &entry : std::as_const(m_log)) {
            if (!entry.keep) continue;
            const QString text = !entry.body.isEmpty() && entry.open ? entry.openHeader + entry.body : entry.lines;
            for (const QString &line : text.chopped(1).split(QLatin1Char('\n'))) write(wrapped(line, width) + QLatin1Char('\n'));
        }
    }

    // Adds whole lines to the conversation. They stay on its page unless told otherwise.
    void print(const QString &text, bool keep = true) {
        append(Entry{normalize(text), {}, {}, keep});
    }

    // Adds a line that expands to show body when clicked, and collapses again on the next click.
    void printCollapsible(const QString &closedHeader, const QString &openHeader, const QString &body, bool keep = true) {
        const QString closed = normalize(closedHeader);
        if (closed.isEmpty()) return;
        const QString open = normalize(openHeader.isEmpty() ? closedHeader : openHeader);
        const QString detail = normalize(body);
        append(Entry{closed, open, detail, keep});
    }

    // Shows another page, such as another tab's, in place of this one, which is returned.
    Page turnPage(const Page &page) {
        m_mouse = {};
        m_kept = {};
        Page old;
        for (const Entry &entry : std::as_const(m_log)) {
            if (entry.keep) old << entry;
        }
        for (const Entry &entry : std::exchange(m_waiting, {})) {
            if (entry.keep) old << entry;
        }
        m_log.clear();
        m_rows.clear();
        m_view = -1;
        for (Entry entry : page) {
            if (!entry.body.isEmpty() && entry.id == 0) entry.id = ++m_nextId;
            layEntry(entry, m_rows);
            m_log << std::move(entry);
        }
        paintAll();
        return old;
    }

    void refresh() {
        if (!m_active) return;
        if (m_mouse.down) {
            if (m_mouse.moved.elapsed() < 15000) return;
            letGo(false); // the release got lost
        }
        ++m_frame;
        paintAll();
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

    // The key that copies a selection, as the user presses it.
    static QString copyKey() {
#ifdef __APPLE__
        if (macCanReadCmdC()) return QStringLiteral("Cmd-C");
#endif
        return QStringLiteral("Ctrl-C");
    }

    // Copies what is selected, if anything is.
    bool copySelected() {
        QString text;
        if (std::exchange(m_kept, {}).some) {
            text = m_keptText;
        } else if (m_mouse.down && m_mouse.selected.some) {
            text = textOf(std::exchange(m_mouse.selected, {}));
            if (text.trimmed().isEmpty()) return false;
        } else {
            return false;
        }
        if (onCopy) onCopy(text);
        if (m_mouse.down) paintAll();
        else refresh();
        return true;
    }

    void dismiss() {
        m_question.clear();
        refresh();
    }

    // Inserts text at the cursor, as if typed.
    void type(const QString &text) {
        for (const uint c : text.toUcs4()) insert(c);
        refresh();
    }

    // What Enter does, for input that did not come from the keys. Nothing while a question or a list is up.
    void submit() {
        if (!m_question.isEmpty() || !m_choices.isEmpty()) return;
        enter();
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
    enum class Join { None, Word, Cut }; // how a row follows the one above: anew, or as part of it
    struct Row {
        QString painted;
        Join join = Join::None;
    };

    // Text marked with the mouse, in the conversation or in what is under it. Both ends are a cell and a row
    // of that part, wherever it is on screen.
    struct Selection {
        bool some = false;
        bool below = false;
        QPoint from, to;
    };

    struct Frame {
        QStringList rows;
        QList<int> widths;    // cells used by each row
        int cursorRow = 0;
        int cursorColumn = 0;
        int firstChoiceRow = 0; // where the list's rows are, for the mouse
        int firstChoice = 0;    // which of the filtered choices the first of them shows
        int choiceRows = 0;
        struct Hit {
            int row, from, to; // cells from..to-1 of that row
            std::function<void()> run;
            std::function<void()> middle;
        };
        QList<Hit> hits; // the buttons
        QList<std::pair<int, int>> spans; // what can be selected in each row: not the frame of the box
        QList<bool> goesOn; // rows that carry on the one above without a break
    };

    // No question, list or search of the pane has the keys.
    bool boxActive() const { return m_question.isEmpty() && m_choices.isEmpty() && !m_paneSearchActive; }

    // Tells the tap which keys are wanted here, the others going to the terminal as ever.
    void syncKeyTap() const {
#ifdef __APPLE__
        if (!m_active || !m_keyTap) return;
        macSetKeyTapState(m_focused, m_kept.some || (m_mouse.down && m_mouse.selected.some), boxActive());
#endif
    }

#ifdef __APPLE__
    // Cmd-C, Cmd-Left or Cmd-Right, numbered as macStartKeyTap() does.
    void tapped(int key) {
        if (!m_active) return; // it was on its way when we stopped
        if (key == 0) {
            copySelected();
            return;
        }
        if (!boxActive()) return;
        endGlide();
        m_kept = {}; // as any key does
        if (key == 1) lineStart();
        else lineEnd();
        refresh();
    }
#endif

    static void restore() {
        if (!s_raw) return;
        s_raw = false;
        s_alone = false;
        s_side = false;
#ifdef __APPLE__
        macStopKeyTap();
#endif
        std::fputs("\x1b[>4;0m\x1b[?1004l\x1b[?1003l\x1b[?1002l\x1b[?1006l\x1b[?2004l\x1b[?25h\x1b[?1049l", stderr);
        std::fflush(stderr);
#ifdef _WIN32
        SetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), s_savedMode);
#else
        ::tcsetattr(STDIN_FILENO, TCSANOW, &s_saved);
#endif
    }

    static void write(const QString &text) {
        const QByteArray bytes = text.toUtf8();
        std::fwrite(bytes.constData(), 1, bytes.size(), stderr);
        std::fflush(stderr);
    }

    static winsize size() {
        winsize s{};
#ifdef _WIN32
        CONSOLE_SCREEN_BUFFER_INFO csbi{};
        if (GetConsoleScreenBufferInfo(GetStdHandle(STD_ERROR_HANDLE), &csbi)) {
            s.ws_col = static_cast<unsigned short>(qMax(1, csbi.srWindow.Right - csbi.srWindow.Left + 1));
            s.ws_row = static_cast<unsigned short>(qMax(1, csbi.srWindow.Bottom - csbi.srWindow.Top + 1));
        }
        if (!s.ws_col) s = {24, 80, 0, 0};
#else
        if (::ioctl(STDERR_FILENO, TIOCGWINSZ, &s) != 0 || !s.ws_col) s = {24, 80, 0, 0};
#endif
        return s;
    }

    static QString normalize(const QString &text) {
        QString lines = QString(text).replace(QLatin1Char('\t'), QLatin1String("    "));
        if (!lines.isEmpty() && !lines.endsWith(QLatin1Char('\n'))) lines += QLatin1Char('\n');
        return lines;
    }

    void append(Entry entry) {
        if (entry.lines.isEmpty()) return;
        if (m_mouse.down) { // nothing may move under a selection
            m_waiting << std::move(entry);
            return;
        }
        if (!entry.body.isEmpty() && entry.id == 0) entry.id = ++m_nextId;
        layEntry(entry, m_rows);
        m_log << std::move(entry);
        while (m_rows.size() > 20000 && m_log.size() > 1) drop();
        paintAll();
    }

    // Breaks lines into rows as wide as the conversation.
    static int layTo(const QString &lines, QList<Row> &out) { return layTo(lines, out, columns() - 1); } // the last column stays free

    static int layTo(const QString &lines, QList<Row> &out, int width) {
        if (lines.isEmpty()) return 0;
        const qsizetype before = out.size();
        for (const QString &line : lines.chopped(1).split(QLatin1Char('\n'))) {
            Join join = Join::None;
            for (QString row : wrapped(line, width).split(QLatin1Char('\n'))) {
                for (int wide = paintedWidth(row); wide > width; wide = paintedWidth(row)) { // a word longer than a row
                    out << Row{cellsOf(row, 0, width), join};
                    row = cellsOf(row, width, wide);
                    join = Join::Cut;
                }
                out << Row{row, join};
                join = Join::Word;
            }
        }
        return out.size() - before;
    }

    void layEntry(Entry &entry, QList<Row> &out) const {
        if (entry.body.isEmpty()) {
            entry.headerRows = 0;
            entry.rows = layTo(entry.lines, out);
            return;
        }
        entry.headerRows = layTo(entry.open ? entry.openHeader : entry.lines, out);
        entry.rows = entry.headerRows + (entry.open ? layTo(entry.body, out) : 0);
    }

    void toggle(quint64 id) {
        int start = 0;
        for (int i = 0; i < m_log.size(); ++i) {
            Entry &entry = m_log[i];
            if (entry.id != id) {
                start += entry.rows;
                continue;
            }
            if (entry.body.isEmpty()) return;
            const int oldRows = entry.rows;
            entry.open = !entry.open;
            QList<Row> fresh;
            layEntry(entry, fresh);
            QList<Row> updated;
            updated.reserve(m_rows.size() - oldRows + fresh.size());
            for (qsizetype r = 0; r < start; ++r) updated << m_rows[r];
            updated += fresh;
            for (qsizetype r = start + oldRows; r < m_rows.size(); ++r) updated << m_rows[r];
            m_rows = std::move(updated);
            if (entry.open) {
                if (m_view < 0 && end() > start) m_view = start;
            } else {
                if (m_view >= 0 && m_view >= end()) m_view = -1;
            }
            if (m_kept.some && !m_kept.below) m_kept = {};
            paintAll();
            return;
        }
    }

    // Lets go of the oldest.
    void drop() {
        const int rows = m_log.takeFirst().rows;
        m_rows.remove(0, rows);
        if (m_view >= 0) m_view = qMax(0, m_view - rows);
        if (m_kept.some && !m_kept.below) {
            m_kept.from.ry() -= rows;
            m_kept.to.ry() -= rows;
            if (m_kept.from.y() < 0 || m_kept.to.y() < 0) m_kept = {};
        }
    }

    // The conversation has changed its width.
    void layAgain() {
        // What was at the top stays there.
        int entry = 0, row = 0;
        while (m_view >= 0 && entry < m_log.size() && row + m_log[entry].rows <= m_view) row += m_log[entry++].rows;
        m_rows.clear();
        int view = -1;
        for (int i = 0; i < m_log.size(); ++i) {
            if (m_view >= 0 && i == entry) view = m_rows.size();
            layEntry(m_log[i], m_rows);
        }
        m_view = view;
    }

    // How many rows of the conversation fit above the box.
    int room() const { return qMax(0, size().ws_row - int(m_shown.rows.size())); }
    int end() const { return qMax(0, int(m_rows.size()) - room()); }
    int top() const { return m_view < 0 ? end() : qMin(m_view, end()); }

    // To rows further up or down; at the end it follows what is added.
    void scroll(int rows) {
        const int to = qBound(0, top() + rows, end());
        m_view = to >= end() ? -1 : to;
    }

    // Takes in what there is to browse, which decides whether the right pane is there at all.
    void updateSide() {
        Side now = side ? side() : Side();
        const bool fresh = now.session != m_sideData.session || (m_sideData.changes.isEmpty() && m_sideData.media.isEmpty());
        if (fresh && now.changes.isEmpty() != now.media.isEmpty()) m_tab = now.media.isEmpty() ? Changes : Media;
        if (now.session != m_sideData.session) {
            endGlide();
            m_sideOpen.clear();
            m_sideTop[Changes] = m_sideTop[Media] = 0;
            m_sideSeek.clear();
            m_paneTop[0] = 0; // the one just opened goes first
        }
        m_sideData = std::move(now);
        s_side = !m_sideClosed && !(m_sideData.changes.isEmpty() && m_sideData.media.isEmpty());
    }

    // The open tab as rows as wide as the pane, laid out again only when something in it changes.
    void laySide(int width) {
        const QString key = m_sideData.session + QLatin1Char('|') + m_sideData.revision
            + QStringLiteral("|%1|%2|%3").arg(int(m_tab)).arg(width).arg(m_sideFolds);
        if (key == m_sideKey) return;
        m_sideKey = key;
        m_sideRows.clear();
        for (const SideItem &item : m_tab == Changes ? std::as_const(m_sideData.changes) : std::as_const(m_sideData.media)) {
            const bool folds = !item.body.isEmpty(), open = folds && m_sideOpen.contains(item.key);
            const std::function<void()> run = folds ? std::function<void()>([this, id = item.key] {
                if (!m_sideOpen.remove(id)) m_sideOpen.insert(id);
                ++m_sideFolds;
            }) : item.act;
            if (item.key == m_sideSeek) m_sideTop[m_tab] = m_sideRows.size();
            const int stats = item.stats.isEmpty() ? 0 : paintedWidth(item.stats) + 2;
            const QString label = fit(sanitized(item.label), qMax(8, width - 2 - stats), true); // its end says most
            m_sideRows << SideRow{paint(open ? QStringLiteral("▾ ") : folds ? QStringLiteral("▸ ") : QStringLiteral("◇ "), open ? "36" : "2")
                                      + (open ? paint(label, "1") : label) + (stats ? QStringLiteral("  ") + item.stats : QString()),
                                  run};
            if (!item.note.isEmpty()) m_sideRows << SideRow{paint(QStringLiteral("  ") + fit(sanitized(item.note), width - 2), "2"), run};
            if (!open) continue;
            QList<Row> body;
            layTo(normalize(item.body.join(QLatin1Char('\n'))), body, width - 2); // tabs as spaces
            for (const Row &row : std::as_const(body)) m_sideRows << SideRow{QStringLiteral("  ") + row.painted, {}};
        }
        m_sideSeek.clear();
    }

    // The right pane: its two tabs, then as much of the open one as fits.
    QStringList drawSide(int width, int high) {
        QStringList rows(high);
        const int inner = width - 3; // the edge, a space after it, and the last column left free
        QString tabs;
        int used = 0;
        for (const Tab tab : {Changes, Media}) {
            const QString label = tab == Changes ? QStringLiteral(" Changes (%1) ").arg(m_sideData.changes.size())
                                                 : QStringLiteral(" Media (%1) ").arg(m_sideData.media.size());
            tabs += paint(label, tab == m_tab ? "1;7" : "2") + QLatin1Char(' ');
            m_sideHits << Frame::Hit{0, 2 + used, 2 + used + widthOf(label), [this, tab] { m_tab = tab; }};
            used += widthOf(label) + 1;
        }
        rows[0] = tabs + QString(qMax(0, inner - used - 3), QLatin1Char(' ')) + paint(QStringLiteral(" × "), "2");
        m_sideHits << Frame::Hit{0, 2 + inner - 3, 2 + inner, [this] { m_sideClosed = true; }};
        rows[1] = paint(QString(inner, QChar(0x2500)), "2");

        laySide(inner);
        const int visible = high - 2;
        const int top = qBound(0, m_sideTop[m_tab], qMax(0, int(m_sideRows.size()) - visible));
        m_sideTop[m_tab] = top;
        for (int i = 0; i < visible && top + i < m_sideRows.size(); ++i) {
            const SideRow &row = m_sideRows[top + i];
            rows[i + 2] = row.painted;
            if (row.run) m_sideHits << Frame::Hit{i + 2, 0, width, row.run};
        }
        if (top + visible < m_sideRows.size()) {
            rows[high - 1] = paint(QStringLiteral("  ↓ %1 more rows").arg(m_sideRows.size() - top - visible + 1), "36");
            if (!m_sideHits.isEmpty() && m_sideHits.last().row == high - 1) m_sideHits.removeLast();
        }
        if (m_sideRows.isEmpty()) {
            rows[2] = paint(m_tab == Changes ? QStringLiteral("  No changes yet") : QStringLiteral("  Nothing shared yet"), "2");
        }
        if (m_glide.on && m_glide.zone == Zone::Side) {
            const int y = qBound(2, m_glide.anchor.y(), high - 1);
            rows[y] = marked(rows[y], m_glide.anchor.x() - textLeft() - columns() - 2, inner);
        }
        for (QString &row : rows) row = paint(QStringLiteral("│ "), "2") + row;
        return rows;
    }

    bool inSide(QPoint at) const { return sideWidth() > 0 && at.x() >= textLeft() + columns(); }

    // A painted row with the mark of where scrolling started over whatever is at that cell.
    static QString marked(const QString &row, int x, int width) {
        x = qBound(0, x, width - 1);
        const QString before = cellsOf(row, 0, x);
        return before + QString(qMax(0, x - paintedWidth(before)), QLatin1Char(' '))
            + paint(QStringLiteral("◆"), "1;7;36") + cellsOf(row, x + 1, width);
    }

    // Which list of the left pane is meant there: the one under the pointer, or the other if only it scrolls.
    Zone paneZone(QPoint at) const {
        const bool history = m_paneMax[1] > 0 && (at.y() >= m_historyRow || m_paneMax[0] == 0);
        return history ? Zone::History : Zone::Sessions;
    }

    // Moves what is in that zone by so many rows; drawing keeps the panes off their ends.
    void scrollZone(Zone zone, int rows) {
        if (zone == Zone::Conversation) scroll(rows);
        else if (zone == Zone::Side) m_sideTop[m_tab] = qMax(0, m_sideTop[m_tab] + rows);
        else {
            const int list = zone == Zone::History;
            m_paneTop[list] = qBound(0, m_paneTop[list] + rows, m_paneMax[list]);
        }
    }

    // Middle-click scrolling: faster the further the pointer is from where it was clicked, until the next
    // click or key. The view moves towards the pointer as in a browser, or with natural scrolling the
    // content does, so the view moves away from it.
    void startGlide(QPoint at) {
        const Zone zone = inSide(at) ? Zone::Side : at.x() < paneWidth() ? paneZone(at) : Zone::Conversation;
        if ((zone == Zone::Sessions || zone == Zone::History) && at.y() >= m_paneListBottom) return; // the footer
        // Nothing to do where it all fits.
        if (zone == Zone::Side ? m_sideRows.size() <= size().ws_row - 2
                : zone == Zone::Conversation ? end() == 0 : m_paneMax[zone == Zone::History] == 0) return;
        m_glide.on = true;
        m_glide.zone = zone;
        m_glide.anchor = m_glide.pointer = at;
        m_glide.owed = 0;
#ifdef __APPLE__
        m_glide.natural = macNaturalScrolling(); // asked each time: it can be changed while we run
#endif
        m_glide.timer.start();
        write(QStringLiteral("\x1b[?1003h")); // the pointer is told with no button held
    }

    void endGlide() {
        if (!m_glide.on) return;
        m_glide.on = false;
        m_glide.timer.stop();
        write(QStringLiteral("\x1b[?1003l\x1b[?1002h")); // to some terminals the first one ends all of it
    }

    void glide() {
        const int away = m_glide.pointer.y() - m_glide.anchor.y();
        if (qAbs(away) < 2) { // near enough to rest
            m_glide.owed = 0;
            return;
        }
        m_glide.owed += ((away > 0) != m_glide.natural ? 1 : -1) * (qAbs(away) - 1) * 0.12; // 3 rows a second for each row away
        const int rows = int(m_glide.owed);
        if (!rows) return;
        m_glide.owed -= rows;
        scrollZone(m_glide.zone, rows);
        paintAll();
    }

    // Puts everything on screen, writing only the rows that differ from what is there.
    void paintAll() {
        if (!m_active) return;
        const winsize now = size();
        const int pane = paneWidth(), left = textLeft(), high = qMax<int>(now.ws_row, 4);
        QString out;
        const bool resized = now.ws_col != m_size.ws_col || now.ws_row != m_size.ws_row;
        if (!m_mouse.down || resized) updateSide(); // nothing may move under a selection
        const int right = sideWidth(), wide = columns();
        if (resized || right != m_rightWide) endGlide();
        if (resized || m_content.size() != high || wide != m_wide || right != m_rightWide) {
            m_size = now;
            m_mouse = {};
            m_kept = {};
            if (wide != m_wide) layAgain();
            m_wide = wide;
            m_rightWide = right;
            m_content = m_left = m_right = QStringList(high, QString());
            out += QStringLiteral("\x1b[2J");
        }
        if (!m_mouse.down) {
            Frame frame = render();
            if (m_kept.some && m_kept.below && frame.rows.size() != m_shown.rows.size()) m_kept = {};
            m_shown = frame;
            m_top = frame.firstChoice;
        }

        const int from = top(), shown = qMin(int(m_rows.size()) - from, room());
        m_above = shown;
        m_skipped = qMax(0, int(m_shown.rows.size()) - high); // a terminal too small even for the box
        const Selection &selected = m_mouse.selected.some ? m_mouse.selected : m_kept;
        for (int y = 0; y < high; ++y) {
            QString text;
            const bool below = y >= shown;
            const int row = below ? y - shown + m_skipped : from + y;
            if (row < (below ? m_shown.rows.size() : m_rows.size())) {
                text = below ? m_shown.rows[row] : m_rows[row].painted;
                if (selected.some && selected.below == below) {
                    if (const auto [a, b] = selectedIn(selected, row); b > a) {
                        text = cellsOf(text, 0, a) + QStringLiteral("\x1b[7m") + cellsOf(text, a, b, true) + QStringLiteral("\x1b[0m")
                            + cellsOf(text, b, columns());
                    }
                }
            }
            if (m_glide.on && m_glide.zone == Zone::Conversation && shown > 0 && y == qBound(0, m_glide.anchor.y(), shown - 1)) {
                text = marked(text, m_glide.anchor.x() - left, wide - 1);
            }
            // Erasing to the end of the line would take the right pane with it.
            const QString rest = right ? QString(qMax(0, wide - paintedWidth(text)), QLatin1Char(' ')) : QStringLiteral("\x1b[K");
            if (text == m_content[y]) continue;
            m_content[y] = text;
            out += QStringLiteral("\x1b[%1;%2H").arg(y + 1).arg(left + 1) + text + QStringLiteral("\x1b[0m") + rest;
        }
        m_sideHits.clear();
        if (right > 0) {
            const QStringList beside = drawSide(right, high);
            for (int y = 0; y < high; ++y) {
                if (beside[y] == m_right[y]) continue;
                m_right[y] = beside[y];
                out += QStringLiteral("\x1b[%1;%2H").arg(y + 1).arg(left + wide + 1) + beside[y] + QStringLiteral("\x1b[0m\x1b[K");
            }
        }
        m_paneHits.clear();
        if (pane > 0) {
            const QStringList left = drawPane(pane - 1, high);
            for (int y = 0; y < high; ++y) {
                if (left[y] == m_left[y]) continue;
                m_left[y] = left[y];
                // The edge has its own place, should a title turn out wider than thought.
                out += QStringLiteral("\x1b[%1;1H").arg(y + 1) + left[y]
                    + QStringLiteral("\x1b[%1;%2H").arg(y + 1).arg(pane) + paint(QStringLiteral("│"), "2");
            }
        }
        const QPoint cursor = (m_paneSearchActive && pane > 0 && m_choices.isEmpty())
            ? m_paneSearchCursor
            : QPoint(left + m_shown.cursorColumn + 1, shown + m_shown.cursorRow - m_skipped + 1);
        syncKeyTap(); // painting can drop the selection
        if (out.isEmpty() && cursor == m_cursorAt) return;
        m_cursorAt = cursor;
        const QString place = QStringLiteral("\x1b[%1;%2H").arg(cursor.y()).arg(cursor.x());
        write(out.isEmpty() ? place : QStringLiteral("\x1b[?25l") + out + place + QStringLiteral("\x1b[?25h"));
    }

    // The sessions: a row each, and what a click on it does.
    QStringList drawPane(int width, int high) {
        QStringList rows(high, QString(width, QLatin1Char(' ')));
        const auto put = [&](int y, const QString &text, const char *code, const std::function<void()> &run) {
            if (y >= high) return;
            const QString shown = fit(text, width);
            rows[y] = paint(shown + QString(width - widthOf(shown), QLatin1Char(' ')), code);
            if (run) m_paneHits << Frame::Hit{y, 0, width, run};
        };
        const PaneHeader head = paneHeader ? paneHeader() : PaneHeader();
        const bool hasStats = head.insertions > 0 || head.deletions > 0;
        const bool hasSubHeader = !head.branch.isEmpty() || hasStats;
        const int headerRows = hasSubHeader ? 4 : 2; // a blank row above the branch
        const bool hasHeader = paneHeader && high >= headerRows + 4;
        const int top = hasHeader ? headerRows : 0, searchY = top + 2, first = top + 4; // the search box is a row either side of searchY
        const PaneFooter foot = paneFooter ? paneFooter() : PaneFooter();
        const bool hasFooter = foot.pull && foot.commit && foot.push && high - 2 >= first + 3; // not if too short to list above it
        const int listBottom = m_paneListBottom = hasFooter ? high - 2 : high;
        m_paneSearchRow = searchY;
        put(top, QStringLiteral(" Sessions"), "1", {});
        // A filled button at the end of that line, and only it is clickable.
        const QString newLabel = QStringLiteral(" New ");
        const int newAt = width - 1 - widthOf(newLabel), titleEnd = widthOf(QStringLiteral(" Sessions"));
        if (top < high && newAt > titleEnd) {
            rows[top] = paint(QStringLiteral(" Sessions"), "1") + QString(newAt - titleEnd, QLatin1Char(' '))
                + paint(newLabel, "1;38;5;16;46") + QLatin1Char(' ');
            if (onNew) m_paneHits << Frame::Hit{top, newAt, width - 1, onNew};
        }
        // Framed like the input box, edge to edge, with no blank row around it.
        if (searchY + 1 < listBottom && width >= 12) {
            const int inner = width - 4; // the frame and the space inside it
            const QString rule(width - 2, QChar(0x2500));
            rows[searchY - 1] = paint(QStringLiteral("╭") + rule + QStringLiteral("╮"), "2");
            rows[searchY + 1] = paint(QStringLiteral("╰") + rule + QStringLiteral("╯"), "2");
            const bool hasClear = !m_paneFilter.isEmpty();
            const int room = inner - (hasClear ? 2 : 0); // before " ×"
            const bool empty = m_paneFilter.isEmpty(); // the placeholder stays until something is typed, as in the input box
            const QString body = empty ? fit(QStringLiteral("Search sessions"), room) : fit(m_paneFilter, room, true);
            rows[searchY] = paint(QStringLiteral("│ "), "2")
                + (empty ? paint(body, "2") : body) + QString(qMax(0, room - widthOf(body)), QLatin1Char(' '))
                + (hasClear ? paint(QStringLiteral(" ×"), "2") : QString())
                + paint(QStringLiteral(" │"), "2");
            m_paneSearchCursor = QPoint(3 + (empty ? 0 : widthOf(body)), searchY + 1);
            if (hasClear) { // ahead of the box's own hits, which it sits inside
                m_paneHits << Frame::Hit{searchY, width - 4, width - 1, [this] {
                    m_paneFilter.clear();
                    m_paneSearchActive = false;
                    m_paneTop[0] = m_paneTop[1] = 0;
                    refresh();
                }};
            }
            for (int y = searchY - 1; y <= searchY + 1; ++y) {
                m_paneHits << Frame::Hit{y, 0, width, [this] {
                    m_paneSearchActive = true;
                    refresh();
                }};
            }
        }
        const auto filterItems = [&](const QList<Item> &list) {
            if (m_paneFilter.isEmpty()) return list;
            const QStringList words = m_paneFilter.split(QLatin1Char(' '), Qt::SkipEmptyParts);
            if (words.isEmpty()) return list;
            QList<Item> out;
            for (const Item &item : list) {
                const QString &haystack = item.fullTitle.isEmpty() ? item.title : item.fullTitle;
                bool ok = true;
                for (const QString &w : words) {
                    if (!haystack.contains(w, Qt::CaseInsensitive)) { ok = false; break; }
                }
                if (ok) out << item;
            }
            return out;
        };
        const int avail = qMax(1, listBottom - first), title = width - 6, histTitle = qMax(1, width - 4);
        const QList<Item> hist = filterItems(history ? history(histTitle, avail) : QList<Item>());
        const bool showHist = m_historyOpen || !m_paneFilter.isEmpty();
        const int histReserve = hist.isEmpty() ? 0
            : showHist ? qMin(int(hist.size()) + 2, qMax(2, avail / 2))
                       : (avail > 4 ? 3 : 0);
        const int fits = qMax(1, avail - histReserve);
        const QList<Item> all = filterItems(items ? items(title, fits) : QList<Item>());
        // Scrolled short of its end, a list gives up a row to say how many are still below.
        m_paneMax[0] = qMax(0, int(all.size()) - fits);
        const int skip = m_paneTop[0] = qBound(0, m_paneTop[0], m_paneMax[0]);
        const int shown = skip < m_paneMax[0] ? fits - 1 : all.size() - skip;
        for (int i = 0; i < shown; ++i) {
            const Item &item = all[skip + i];
            const QString name = fit(item.title, title);
            const QString lead = item.current ? QStringLiteral("▸") : QStringLiteral(" ");
            const QString mark = item.running ? spinner() : item.mark.isEmpty() ? QStringLiteral(" ") : item.mark;
            const QString rest = QLatin1Char(' ') + name + QString(title - widthOf(name), QLatin1Char(' '));
            const int y = first + i;
            if (y >= listBottom) break;
            const QString close = QStringLiteral(" × ");
            // The one on screen stays filled in from end to end.
            rows[y] = item.current ? paint(lead + mark + rest + close, item.code)
                : paint(lead, item.code) + paint(mark, item.markCode ? item.markCode : item.code) + paint(rest, item.code) + paint(close, "2");
            m_paneHits << Frame::Hit{y, width - 3, width, item.close, item.close}
                       << Frame::Hit{y, 0, width - 3, item.open, item.close};
        }
        int y = first + shown;
        if (all.isEmpty() && hist.isEmpty() && !m_paneFilter.isEmpty() && y < listBottom) {
            put(y++, QStringLiteral("   no matches"), "2", {});
        }
        if (skip + shown < all.size() && y < listBottom) put(y++, QStringLiteral("   +%1 more").arg(all.size() - skip - shown), "2", onMore);
        m_paneMax[1] = 0;
        m_historyRow = listBottom;
        if (!hist.isEmpty() && y + 1 < listBottom) {
            ++y; // blank separator under open sessions
            m_historyRow = y;
            const QString header = QStringLiteral(" %1 History (%2)")
                .arg(showHist ? QStringLiteral("▾") : QStringLiteral("▸")).arg(hist.size());
            put(y++, header, "36", [this] { m_historyOpen = !m_historyOpen; refresh(); });
            ++y; // the blank row goes under the title, which also keeps a closed one off the footer
            if (showHist && y < listBottom) {
                const int room = listBottom - y;
                m_paneMax[1] = qMax(0, int(hist.size()) - room);
                const int past = m_paneTop[1] = qBound(0, m_paneTop[1], m_paneMax[1]);
                const int shownHist = past < m_paneMax[1] ? room - 1 : hist.size() - past;
                for (int i = 0; i < shownHist; ++i) {
                    const Item &item = hist[past + i];
                    const QString name = fit(item.title, histTitle);
                    if (item.close) {
                        const QString body = QStringLiteral(" ") + name + QString(histTitle - widthOf(name), QLatin1Char(' '));
                        rows[y] = paint(body + QStringLiteral(" × "), item.code);
                        m_paneHits << Frame::Hit{y, width - 3, width, item.close}
                                   << Frame::Hit{y, 0, width - 3, item.open};
                        ++y;
                    } else {
                        put(y++, QStringLiteral(" ") + name, item.code, item.open);
                    }
                }
                if (past + shownHist < hist.size() && y < listBottom) {
                    put(y, QStringLiteral(" +%1 more").arg(hist.size() - past - shownHist), "2", onMore);
                }
            }
        }
        if (hasFooter) {
            rows[listBottom] = paint(QString(width, QChar(0x2500)), "2");
            // Three buttons across the row: Pull on the left, Commit in the middle, Push on the right.
            const QString spin = spinner();
            const QString left = foot.pullRunning ? QStringLiteral(" ") + spin + QStringLiteral(" Pull") : QStringLiteral(" Pull");
            const QString mid = foot.commitRunning ? spin + QStringLiteral(" Commit") : QStringLiteral("Commit");
            const QString right = foot.pushRunning ? spin + QStringLiteral(" Push ") : QStringLiteral("Push ");
            const int totalGap = qMax(2, width - widthOf(left) - widthOf(mid) - widthOf(right));
            const int leftGap = totalGap / 2;
            const int rightGap = totalGap - leftGap;
            const QString allThree = fit(left + QString(leftGap, QLatin1Char(' ')) + mid
                                             + QString(rightGap, QLatin1Char(' ')) + right,
                                         width);
            rows[listBottom + 1] = paint(allThree + QString(width - widthOf(allThree), QLatin1Char(' ')), "36");
            const int split1 = qMin(width, widthOf(left) + leftGap / 2);
            const int split2 = qMin(width, widthOf(left) + leftGap + widthOf(mid) + rightGap / 2);
            m_paneHits << Frame::Hit{listBottom + 1, 0, split1, foot.pull}
                       << Frame::Hit{listBottom + 1, split1, split2, foot.commit}
                       << Frame::Hit{listBottom + 1, split2, width, foot.push};
        }
        if (hasHeader) {
            const int headY = 0;
            put(headY, QStringLiteral(" ✻ Open in Pluminate"), "1;36", head.openPluminate);
            if (hasSubHeader) {
                const int subY = 2;
                if (hasStats) {
                    const QString ins = QStringLiteral("+%1").arg(head.insertions);
                    const QString del = QStringLiteral("-%1").arg(head.deletions);
                    const QString statsPlain = ins + QLatin1Char(' ') + del;
                    const int statsW = widthOf(statsPlain);
                    const int maxStats = qMax(0, width - 2);
                    QString statsPainted;
                    int rightW = 0;
                    if (statsW <= maxStats) {
                        statsPainted = paint(ins, "32") + QLatin1Char(' ') + paint(del, "31");
                        rightW = statsW;
                    } else {
                        const QString clipped = fit(statsPlain, maxStats);
                        statsPainted = paint(clipped, "32");
                        rightW = widthOf(clipped);
                    }
                    const int maxBranch = qMax(0, width - rightW - 3);
                    const QString branchShown = head.branch.isEmpty() ? QString() : fit(head.branch, maxBranch);
                    const int branchW = widthOf(branchShown);
                    const int leftUsed = 1 + branchW;
                    const int statsStart = qMax(leftUsed, width - rightW - 1);
                    const int gap = statsStart - leftUsed;
                    const int trail = qMax(0, width - statsStart - rightW);
                    const QString leftPainted = branchShown.isEmpty()
                        ? QStringLiteral(" ")
                        : QStringLiteral(" ") + paint(branchShown, "2");
                    rows[subY] = leftPainted + QString(gap, QLatin1Char(' ')) + statsPainted
                        + QString(trail, QLatin1Char(' '));
                    if (head.openChanges) m_paneHits << Frame::Hit{subY, statsStart, width, head.openChanges};
                } else {
                    const QString branchShown = fit(head.branch, qMax(0, width - 2));
                    const int trail = qMax(0, width - 1 - widthOf(branchShown));
                    rows[subY] = QStringLiteral(" ") + paint(branchShown, "2") + QString(trail, QLatin1Char(' '));
                }
            }
            const int sepY = headerRows - 1;
            rows[sepY] = paint(QString(width, QChar(0x2500)), "2");
        }
        if (m_glide.on && (m_glide.zone == Zone::Sessions || m_glide.zone == Zone::History)) {
            const int at = qBound(first, m_glide.anchor.y(), listBottom - 1);
            rows[at] = marked(rows[at], m_glide.anchor.x(), width);
        }
        return rows;
    }

    Frame render() const {
        const int width = columns() - 1; // the last column stays free, so no row wraps by itself
        Frame frame;
        const auto add = [&](const QString &painted, int used) {
            frame.rows << painted;
            frame.widths << used;
            frame.spans << std::pair(0, used);
            frame.goesOn << false;
        };
        const auto plain = [&](const QString &text, const char *code) {
            const QString shown = fit(text, width);
            add(paint(shown, code), widthOf(shown));
        };

        if (const QString text = partial ? partial() : QString(); !text.isEmpty()) {
            const QString shown = fit(sanitized(text).replace(QLatin1Char('\t'), QLatin1Char(' ')).replace(QLatin1Char('\n'), QLatin1Char(' ')), width, true);
            add(shown, widthOf(shown));
        }
        const QString spinner = this->spinner();
        if (const QList<Step> plan = steps && m_choices.isEmpty() ? steps() : QList<Step>(); !plan.isEmpty()) {
            // On a short terminal, those around the first that is not over.
            const int room = qBound(1, size().ws_row - 14, int(plan.size()));
            int at = 0;
            while (at < plan.size() && !plan[at].mark.isEmpty() && plan[at].mark != QStringLiteral("○")) ++at;
            const int first = qBound(0, at - 1, int(plan.size()) - room);
            add(QString(), 0);
            for (int i = first; i < first + room; ++i) {
                const Step &step = plan[i];
                const QString note = step.note.isEmpty() ? QString() : QStringLiteral("  ") + sanitized(step.note).simplified();
                const QString text = fit(sanitized(step.text), width - 4);
                const QString rest = fit(note, qMax(0, width - 4 - widthOf(text)));
                add(QStringLiteral("  ") + paint(step.mark.isEmpty() ? spinner : step.mark, step.code) + QLatin1Char(' ')
                        + (step.mark == QStringLiteral("○") ? paint(text, "2") : step.mark.isEmpty() ? paint(text, "1") : text) + paint(rest, "2"),
                    4 + widthOf(text) + widthOf(rest));
            }
        }
        if (const QString text = activity ? activity() : QString(); !text.isEmpty()) {
            const QString shown = fit(text, width - 2);
            add(paint(spinner, "36") + QLatin1Char(' ') + shown, widthOf(shown) + 2);
        }
        const QStringList waiting = queued ? queued() : QStringList();
        for (int i = 0; i < qMin<int>(waiting.size(), 3); ++i) {
            const QString message = waiting.at(i);
            // The text gives way, so the × is always there to click.
            const QString shown = fit(QStringLiteral("  queued: ") + sanitized(message).replace(QLatin1Char('\n'), QLatin1Char(' ')),
                                      width - 3);
            const int at = widthOf(shown);
            if (onUnqueue) frame.hits << Frame::Hit{int(frame.rows.size()), at, at + 3, [this, i, message] { onUnqueue(i, message); }};
            add(paint(shown, "2") + paint(QStringLiteral(" × "), "31"), at + 3);
        }
        if (waiting.size() > 3) plain(QStringLiteral("  and %1 more").arg(waiting.size() - 3), "2");

        if (const QList<Button> strip = buttons && m_choices.isEmpty() && m_question.isEmpty() ? buttons() : QList<Button>();
            !strip.isEmpty()) {
            add(QString(), 0); // sets the tabs apart from the conversation
            QString line;
            int used = 0;
            for (int i = 0; i < strip.size(); ++i) {
                const Button &button = strip.at(i);
                const QString label = fit(sanitized(button.label), width - 2);
                const int wide = widthOf(label);
                const int tail = i + 1 < strip.size() && strip.at(i + 1).joined ? 1 + widthOf(sanitized(strip.at(i + 1).label)) : 0;
                if (used > 0 && !button.joined && (button.newRow || used + 3 + wide + tail > width)) {
                    add(line, used);
                    line.clear();
                    used = 0;
                }
                const int gap = used == 0 ? 2 : button.joined ? 1 : 3;
                if (button.run || button.middle)
                    frame.hits << Frame::Hit{int(frame.rows.size()), used + gap, used + gap + wide, button.run, button.middle};
                line += QString(gap, QLatin1Char(' ')) + paint(label, button.code);
                used += gap + wide;
            }
            add(line, used);
        }

        const QString rule = QString(width - 2, QChar(0x2500));
        add(paint(QStringLiteral("╭") + rule + QStringLiteral("╮"), "2"), width);
        frame.spans.last() = {0, 0};
        const int inner = width - 4;
        const auto boxed = [&](const QString &lead, const char *leadCode, const QString &body, const char *bodyCode) {
            const int used = widthOf(lead) + paintedWidth(body); // a draft comes already coloured
            add(paint(QStringLiteral("│ "), "2") + paint(lead, leadCode)
                    + (bodyCode ? paint(body, bodyCode) : body) + QString(qMax(0, inner - used), QLatin1Char(' '))
                    + paint(QStringLiteral(" │"), "2"),
                width);
            frame.spans.last() = {2 + widthOf(lead), 2 + used};
        };
        if (!m_choices.isEmpty()) {
            const QString title = fit(m_title + QStringLiteral(": "), inner - 1);
            const QString filter = fit(m_filter, qMax(0, inner - widthOf(title) - 1), true);
            frame.cursorRow = frame.rows.size();
            frame.cursorColumn = 2 + widthOf(title) + widthOf(filter);
            boxed(title, "1", filter, nullptr);
        } else if (!m_question.isEmpty()) {
            const QString question = fit(m_question, inner - 8);
            frame.cursorRow = frame.rows.size();
            frame.cursorColumn = 2 + widthOf(question) + 7;
            boxed(question, "1", QStringLiteral(" [Y/n] "), nullptr);
        } else if (m_text.isEmpty()) {
            frame.cursorRow = frame.rows.size();
            frame.cursorColumn = 4;
            const QString sug = activeSuggestion();
            const QString placeholder = !sug.isEmpty() ? sug
                : (busy && busy() ? QStringLiteral("Type to queue a message, or / for commands")
                                  : QStringLiteral("Ask anything, or / for commands"));
            boxed(QStringLiteral("> "), "1;36", fit(placeholder, inner - 2), "2");
        } else {
            int cursorLine = 0, cursorCell = 0;
            const QStringList lines = wrap(inner - 2, &cursorLine, &cursorCell);
            const int visible = qBound(1, size().ws_row - 8 - int(frame.rows.size()), 8);
            const int first = qMax(0, cursorLine - visible + 1);
            for (int i = first; i < qMin<int>(lines.size(), first + visible); ++i) {
                if (i == cursorLine) {
                    frame.cursorRow = frame.rows.size();
                    frame.cursorColumn = 4 + cursorCell;
                }
                boxed(i == 0 ? QStringLiteral("> ") : QStringLiteral("  "), "1;36", lines[i], nullptr);
                frame.goesOn.last() = i > first && paintedWidth(lines[i - 1]) >= inner - 3;
            }
        }
        add(paint(QStringLiteral("╰") + rule + QStringLiteral("╯"), "2"), width);
        frame.spans.last() = {0, 0};

        if (!m_choices.isEmpty()) {
            const QList<int> found = filtered();
            const int shown = qBound(3, size().ws_row - 10, 10);
            // Scrolls only when the selection leaves the window, so a click never moves the rows.
            const int top = qBound(0, qBound(m_at - shown + 1, m_top, m_at), qMax(0, int(found.size()) - shown));
            frame.firstChoiceRow = frame.rows.size();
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
            return frame;
        }

        if (const QList<Button> facts = status ? status() : QList<Button>(); !facts.isEmpty()) {
            QString line = QStringLiteral("  ");
            int used = 2;
            for (const Button &fact : facts) {
                const QString label = fit(sanitized(fact.label), width - 2);
                const int gap = used > 2 ? (fact.joined ? 1 : 3) : 0;
                if (used + gap + widthOf(label) > width) continue; // a narrow terminal goes without
                if (gap == 3) line += paint(QStringLiteral(" │ "), "2");
                else if (gap == 1) line += QLatin1Char(' ');
                line += paint(label, fact.code);
                used += gap + widthOf(label);
            }
            add(line, used);
        }

        const QList<Command> matches = m_question.isEmpty() ? menu() : QList<Command>();
        if (!matches.isEmpty()) {
            // A few rows, and a count of the rest, which takes one of the rows there is room for.
            const int height = qMax(3, size().ws_row - 4 - int(frame.rows.size()));
            int listed = qMin<int>(matches.size(), qMin(8, height));
            const bool more = matches.size() > listed;
            if (more) listed = qMin(listed, height - 1);
            const int selected = qBound(0, m_selected, int(matches.size()) - 1);
            const int from = qMax(0, selected - listed + 1);
            for (int i = from; i < from + listed; ++i) {
                QString usage = QLatin1Char('/') + matches[i].name;
                const QString args = sanitized(matches[i].args).simplified();
                if (!args.isEmpty() && widthOf(usage) + 1 + widthOf(args) <= 23) usage += QLatin1Char(' ') + args;
                usage = elided(usage, 23);
                plain((i == selected ? QStringLiteral("❯ ") : QStringLiteral("  ")) + usage
                          + QString(24 - widthOf(usage), QLatin1Char(' ')) + elided(matches[i].help, width - 26),
                      i == selected ? "36" : "2");
            }
            if (more) plain(QStringLiteral("  %1 of %2").arg(selected + 1).arg(matches.size()), "2");
        } else {
            if (const QString said = notice ? notice() : QString(); !said.isEmpty()) {
                plain(said, "2");
            } else if (m_kept.some) {
                const qsizetype n = m_keptText.toUcs4().size();
                plain(QStringLiteral("  %1 character%2 selected · %3 copies").arg(n).arg(n == 1 ? QString() : QStringLiteral("s"), copyKey()), "36");
            } else if (m_view >= 0) {
                plain(QStringLiteral("  ↓ %1 more rows · Esc for the latest").arg(end() - top()), "36");
#ifdef __APPLE__
            } else if (m_question.isEmpty() && m_tapNoticeAge.isValid() && m_tapNoticeAge.elapsed() < 8000) {
                plain(QStringLiteral("  Stop beeps: grant terminal Accessibility access"), "33");
#endif
            } else plain(QStringLiteral("  ") + (m_question.isEmpty() ? (footer ? footer() : QString())
                                                             : QStringLiteral("y or Enter to run · n or Esc to decline")),
                  "2");
        }
        return frame;
    }

    // The draft as box rows, and where the cursor falls in them.
    QStringList wrap(int width, int *cursorLine, int *cursorCell) const {
        QStringList lines{QString()};
        int used = 0;
        const QList<bool> gray = quoted(m_text);
        QString run; // quoted characters of this row, painted together
        const auto paintRun = [&] {
            lines.last() += paint(run, quotedCode);
            run.clear();
        };
        for (qsizetype i = 0; i <= m_text.size(); ++i) {
            const char32_t c = i < m_text.size() ? m_text[i] : U'\0';
            const int w = i < m_text.size() && c != U'\n' ? cells(c) : 0;
            if (used + w > width || (i == m_cursor && used >= width)) {
                paintRun();
                lines << QString();
                used = 0;
            }
            if (i == m_cursor) {
                *cursorLine = lines.size() - 1;
                *cursorCell = used;
            }
            if (i == m_text.size()) break;
            if (!gray[i]) paintRun();
            if (c == U'\n') {
                lines << QString();
                used = 0;
            } else {
                (gray[i] ? run : lines.last()) += QString::fromUcs4(&c, 1);
                used += w;
            }
        }
        paintRun();
        return lines;
    }

    // Commands matching what is typed, while it is still just a command name.
    QList<Command> menu() const {
        QList<Command> matches;
        if (m_text.isEmpty() || m_text[0] != U'/' || m_menuClosed || m_text.contains(U' ') || m_text.contains(U'\n')) return matches;
        const QString typed = draft().mid(1);
        for (const Command &command : commands) {
            if (command.name.startsWith(typed, Qt::CaseInsensitive)) matches << command;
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

    // "<button;column;rowM" for a press or a move, ending in "m" for a release.
    void mouse(const QByteArray &code) {
        const QList<QByteArray> fields = code.mid(1, code.size() - 2).split(';');
        if (fields.size() != 3) return;
        const int button = fields[0].toInt() & ~28; // whichever of Shift, Alt and Ctrl is held
        const QPoint at(fields[1].toInt() - 1, fields[2].toInt() - 1);
        if (m_glide.on) {
            if (button == 32 + 3 || button == 32 + 1) { // moved, with no button or the middle one held
                m_glide.pointer = at;
                return;
            }
            if (button >= 0 && button <= 2 && code.endsWith('M')) { // a click only ends it
                endGlide();
                paintAll();
                return;
            }
            if (button == 64 || button == 65) endGlide(); // and the wheel takes over
        }
        if (button == 1 && code.endsWith('M') && !m_mouse.down) {
            if (const auto run = middleUnder(at)) run();
            else startGlide(at);
            paintAll();
        } else if (button == 64 || button == 65) { // the wheel
            if (inSide(at)) {
                scrollZone(Zone::Side, button == 64 ? -3 : 3);
                paintAll();
            } else if (at.x() < paneWidth() && (m_paneMax[0] > 0 || m_paneMax[1] > 0)) {
                if (at.y() < m_paneListBottom) // the footer doesn't scroll
                    scrollZone(paneZone(at), button == 64 ? -1 : 1);
                paintAll();
            } else if (!m_choices.isEmpty()) move(button == 64 ? -1 : 1);
            else if (!m_mouse.down) scroll(button == 64 ? -2 : 2);
        } else if (button == 0 && code.endsWith('M')) {
            const bool again = m_lastClickAge.isValid() && m_lastClickAge.elapsed() < 500 && at.y() == m_lastClick.y()
                && qAbs(at.x() - m_lastClick.x()) <= 1;
            m_clicks = again ? m_clicks % 3 + 1 : 1;
            m_lastClick = at;
            m_lastClickAge.start();
            m_kept = {};
            m_mouse = {};
            m_mouse.down = true;
            m_mouse.pressed = at;
            m_mouse.held.start();
            m_mouse.moved.start();
            if (m_paneSearchActive && (at.x() >= paneWidth() || qAbs(at.y() - m_paneSearchRow) > 1)) {
                m_paneSearchActive = false;
            }
            m_mouse.run = under(at);
            m_mouse.inPane = at.x() < paneWidth() || inSide(at); // nothing there can be selected
            if (m_clicks > 1 && !m_mouse.run && !m_mouse.inPane) m_clicks == 2 ? selectWord(at) : selectLine(at);
            paintAll();
        } else if (button == 32 && m_mouse.down) {
            m_mouse.moved.start();
            // A hand is rarely still while it clicks.
            const QPoint slip = at - m_mouse.pressed;
            if (m_mouse.inPane) return;
            if (m_mouse.word || !m_mouse.selected.some) {
                if ((m_mouse.run || m_mouse.word) && qAbs(slip.x()) <= 2 && qAbs(slip.y()) <= 1) return;
                if (qAbs(slip.x()) <= 1 && slip.y() == 0 && m_mouse.held.elapsed() < 250) return;
            }
            Selection &selected = m_mouse.selected;
            if (!selected.some) {
                selected.some = true;
                selected.below = m_mouse.pressed.y() >= m_above;
                selected.from = within(m_mouse.pressed, selected.below);
            }
            selected.to = within(at, selected.below);
            m_mouse.word = false;
            paintAll();
        } else if (code.endsWith('m') && m_mouse.down) {
            m_mouse.released = at;
            letGo(true);
        }
    }

    // What a middle click there does (e.g. closing a closable session tab).
    std::function<void()> middleUnder(QPoint at) {
        const int pane = paneWidth(), left = textLeft();
        if (inSide(at) || (at.x() >= pane && at.y() < m_above)) return {};
        const int row = at.x() < pane ? at.y() : at.y() - m_above + m_skipped, x = at.x() < pane ? at.x() : at.x() - left;
        for (const Frame::Hit &hit : std::as_const(at.x() < pane ? m_paneHits : m_shown.hits)) {
            if (hit.row != row || x < hit.from || x >= hit.to) continue;
            if (!hit.middle) return {};
            if (at.x() >= pane) return hit.middle;
            return [this, run = hit.middle] {
                m_choices.clear();
                run();
            };
        }
        return {};
    }

    // What a click there does.
    std::function<void()> under(QPoint at) {
        const int pane = paneWidth(), left = textLeft();
        if (inSide(at)) {
            const int x = at.x() - left - columns();
            for (const Frame::Hit &hit : std::as_const(m_sideHits)) {
                if (hit.row == at.y() && x >= hit.from && x < hit.to) return hit.run;
            }
            return {};
        }
        if (at.x() >= pane && at.y() < m_above) {
            const int convRow = top() + at.y();
            const int x = at.x() - left;
            if (x < 0) return {};
            if (convRow >= 0 && convRow < m_rows.size() && x < paintedWidth(m_rows[convRow].painted)) {
                int start = 0;
                for (const Entry &entry : std::as_const(m_log)) {
                    if (convRow < start + entry.rows) {
                        if (!entry.body.isEmpty() && convRow < start + entry.headerRows) {
                            return [this, id = entry.id] { toggle(id); };
                        }
                        break;
                    }
                    start += entry.rows;
                }
            }
            return {};
        }
        const int row = at.x() < pane ? at.y() : at.y() - m_above + m_skipped, x = at.x() < pane ? at.x() : at.x() - left;
        for (const Frame::Hit &hit : std::as_const(at.x() < pane ? m_paneHits : m_shown.hits)) {
            if (hit.row != row || x < hit.from || x >= hit.to) continue;
            if (at.x() >= pane) return hit.run;
            return [this, run = hit.run] {
                m_choices.clear(); // a list belongs to the session being left
                if (run) run();
            };
        }
        const int choice = row - m_shown.firstChoiceRow;
        if (at.x() < pane || m_choices.isEmpty() || choice < 0 || choice >= m_shown.choiceRows) return {};
        return [this, index = m_shown.firstChoice + choice] {
            m_at = index;
            choose();
        };
    }

    // A place on screen as one in the conversation, or in what is below it, and never outside of that part.
    QPoint within(QPoint at, bool below) const {
        const int x = qBound(0, at.x() - textLeft(), columns() - 1);
        if (below) {
            if (at.y() < m_above) return {0, m_skipped};
            return {x, qMin(at.y() - m_above + m_skipped, int(m_shown.rows.size()) - 1)};
        }
        if (at.y() >= m_above) return {columns() - 1, top() + qMax(0, m_above - 1)};
        return {x, top() + at.y()};
    }

    void selectWord(QPoint at) {
        const bool below = at.y() >= m_above;
        const QPoint cell = within(at, below);
        const QString text = cellsOf(rowAt(below, cell.y()).painted, 0, columns(), true);
        const auto blank = [&](int x) {
            const QString one = cellsOf(text, x, x + 1, true);
            return one.isEmpty() || one[0].isSpace();
        };
        if (blank(cell.x())) return;
        int a = cell.x(), b = a;
        while (a > 0 && !blank(a - 1)) --a;
        while (!blank(b + 1)) ++b;
        // Without the punctuation around it, unless that is what was clicked.
        static const QString around = QStringLiteral(".,;:!?()[]{}<>\"'`“”‘’…│");
        int first = a, last = b;
        while (first < last && around.contains(cellsOf(text, first, first + 1, true))) ++first;
        while (last > first && around.contains(cellsOf(text, last, last + 1, true))) --last;
        if (cell.x() >= first && cell.x() <= last) {
            a = first;
            b = last;
        }
        m_mouse.word = true;
        m_mouse.selected = {true, below, QPoint(a, cell.y()), QPoint(b, cell.y())};
    }

    // All of a line, however many rows it takes.
    void selectLine(QPoint at) {
        const bool below = at.y() >= m_above;
        const int row = within(at, below).y();
        std::pair<int, int> span{0, 0};
        rowAt(below, row, &span);
        if (span.second <= span.first) return; // nothing on it
        int first = row, last = row;
        while (rowAt(below, first).join != Join::None) --first;
        while (rowAt(below, last + 1).join != Join::None) ++last;
        m_mouse.word = true;
        m_mouse.selected = {true, below, QPoint(0, first), QPoint(columns() - 1, last)};
    }

    // The button is up, or as good as.
    void letGo(bool act) {
        const Mouse was = std::exchange(m_mouse, {});
        const QString text = act && was.selected.some ? textOf(was.selected) : QString();
        if (!text.trimmed().isEmpty()) { // stays marked
            m_kept = was.selected;
            m_keptText = text;
#ifdef __APPLE__
            // Without a permission a Cmd-C is never seen here, so selecting is what copies.
            if (macSeesCmdC() && !macCanReadCmdC() && onCopy) onCopy(text);
#endif
        }
        for (const Entry &entry : std::exchange(m_waiting, {})) append(entry);
        const QPoint slip = was.released - was.pressed;
        if (act && !was.selected.some && was.run && qAbs(slip.x()) <= 2 && qAbs(slip.y()) <= 1) {
            m_lastClickAge.invalidate(); // a button pressed twice is pressed twice
            was.run();
        }
        paintAll();
    }

    // A row of the conversation or of what is below it, and which of its cells can be selected.
    Row rowAt(bool below, int row, std::pair<int, int> *span = nullptr) const {
        if (row < 0 || row >= (below ? m_shown.rows.size() : m_rows.size())) return {};
        if (span) *span = below ? m_shown.spans[row] : std::pair(0, paintedWidth(m_rows[row].painted));
        return below ? Row{m_shown.rows[row], m_shown.goesOn[row] ? Join::Cut : Join::None} : m_rows[row];
    }

    std::pair<int, int> selectedIn(const Selection &selected, int row) const {
        QPoint a = selected.from, b = selected.to;
        if (b.y() < a.y() || (b.y() == a.y() && b.x() < a.x())) std::swap(a, b);
        if (row < a.y() || row > b.y()) return {0, 0};
        std::pair<int, int> span{0, 0};
        rowAt(selected.below, row, &span);
        const int from = row == a.y() ? qMax(span.first, a.x()) : span.first;
        const int to = row == b.y() ? qMin(span.second, b.x() + 1) : span.second;
        return to > from ? std::pair(from, to) : std::pair(0, 0);
    }

    QString textOf(const Selection &selected) const {
        QString text;
        bool first = true;
        for (int row = qMin(selected.from.y(), selected.to.y()); row <= qMax(selected.from.y(), selected.to.y()); ++row) {
            const auto [from, to] = selectedIn(selected, row);
            std::pair<int, int> span{0, 0};
            const Row line = rowAt(selected.below, row, &span);
            if (selected.below && span.second == 0 && m_shown.widths.value(row) > 0) continue; // the frame of the box
            QString part = cellsOf(line.painted, from, to, true);
            if (!first) {
                if (line.join == Join::Word) {
                    part = QLatin1Char(' ') + part.trimmed();
                } else if (line.join == Join::None) {
                    while (text.endsWith(QLatin1Char(' '))) text.chop(1);
                    text += QLatin1Char('\n');
                }
            }
            text += part;
            first = false;
        }
        while (text.endsWith(QLatin1Char(' '))) text.chop(1);
        return text;
    }

    void read() {
        char chunk[4096];
#ifdef _WIN32
        HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
        DWORD avail = 0;
        if (!GetNumberOfConsoleInputEvents(hIn, &avail) || avail == 0) return;
        INPUT_RECORD recs[64];
        DWORD peeked = 0;
        if (!PeekConsoleInputW(hIn, recs, qMin<DWORD>(avail, 64), &peeked) || peeked == 0) return;
        bool hasKey = false;
        bool resized = false;
        for (DWORD i = 0; i < peeked; ++i) {
            if (recs[i].EventType == KEY_EVENT && recs[i].Event.KeyEvent.bKeyDown) {
                hasKey = true;
                break;
            }
            if (recs[i].EventType == WINDOW_BUFFER_SIZE_EVENT) resized = true;
        }
        if (!hasKey) {
            DWORD drained = 0;
            ReadConsoleInputW(hIn, recs, peeked, &drained);
            if (resized) refresh();
            return;
        }
        DWORD n = 0;
        if (!ReadFile(hIn, chunk, sizeof chunk, &n, nullptr)) {
            m_winInput.stop();
            if (onEof) onEof();
            return;
        }
        if (n == 0) return;
#else
        const auto n = ::read(STDIN_FILENO, chunk, sizeof chunk);
        if (n == 0) {
            m_input->setEnabled(false);
            if (onEof) onEof();
            return;
        }
        if (n < 0) return;
#endif
        m_escape.stop();
        m_chunkSize = static_cast<int>(n);
        m_bytes.append(chunk, static_cast<qsizetype>(n));
        parse();
        refresh();
        syncKeyTap(); // refresh() does not paint while the mouse is down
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
            if (c != 0x1b) endGlide();
            if (c != 0x1b && c != 0x03) m_kept = {};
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
            if (code.startsWith('<')) {
                mouse(code);
                return true;
            }
            if (second == '[' && (code == "I" || code == "O")) { // focus came or went: not a key
                m_focused = code == "I";
                syncKeyTap();
                return true;
            }
            endGlide();
            if (code == "99;5u" || code == "27;5;99~") {
                if (!copySelected()) ::raise(SIGINT);
                return true;
            }
            if (code == "99;9u") {
                copySelected();
                return true;
            }
            if (code == "114;5u" || code == "27;5;114~") {
                m_kept = {};
                if (m_question.isEmpty() && m_choices.isEmpty() && onVoice) onVoice();
                return true;
            }
            if (code == "118;9u" || code == "27;9;118~" || code == "118;9~" || code == "118;3u" || code == "27;3;118~") {
                m_kept = {};
                if (m_question.isEmpty() && m_choices.isEmpty() && onPasteImage) {
                    m_lastPasteAge.start();
                    onPasteImage();
                }
                return true;
            }
            m_kept = {};
            // Mac Terminal keeps the plain keys for itself, and sends them with Shift.
            if (m_choices.isEmpty() && (code == "5~" || code == "5;2~" || code == "6~" || code == "6;2~")) {
                scroll((code[0] == '5' ? -1 : 1) * qMax(1, room() - 2));
                return true;
            }
            if (code == "200~") m_pasting = true;
            else if (m_question.isEmpty()) key(code);
            return true;
        }
        m_bytes.remove(0, 2);
        endGlide();
        if (!m_question.isEmpty() || !m_choices.isEmpty()) return true;
        if (second == '\r' || second == '\n') insert(U'\n');
        else if (second == 'b') wordLeft();
        else if (second == 'f') wordRight();
        else if (second == 'v' && onPasteImage) { // Alt-V, where the terminal keeps Ctrl-V for itself
            m_lastPasteAge.start();
            onPasteImage();
        } else if (second == 0x7f) deleteWord();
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
            if (m_text.isEmpty()) {
                if (const QString sug = activeSuggestion(); !sug.isEmpty()) setDraft(sug);
            } else if (m_chunkSize <= 3 && commandHeld()) lineEnd();
            else m_cursor = qMin<qsizetype>(m_text.size(), m_cursor + 1);
        } else if (code == "D") {
            if (m_chunkSize <= 3 && commandHeld()) lineStart();
            else m_cursor = qMax<qsizetype>(0, m_cursor - 1);
        } else if (code == "1;3C" || code == "1;5C") {
            wordRight();
        } else if (code == "1;3D" || code == "1;5D") {
            wordLeft();
        } else if (code == "H" || code == "1~" || code == "7~" || code == "1;9D" || code == "9D") {
            lineStart();
        } else if (code == "F" || code == "4~" || code == "8~" || code == "1;9C" || code == "9C") {
            lineEnd();
        } else if (code == "13;2u" || code == "27;2;13~" || code == "13;2~") {
            insert(U'\n');
        } else if (code == "3~" && m_cursor < m_text.size()) {
            deleteAt();
            edited();
        }
    }

    void loneEscape() {
        if (m_bytes != "\x1b") return;
        m_bytes.clear();
        if (m_glide.on) { // that and no more: a run must not be stopped by it
            endGlide();
            return refresh();
        }
        const bool marked = std::exchange(m_kept, {}).some, working = busy && busy();
        if (m_paneSearchActive) {
            m_paneSearchActive = false;
            m_paneFilter.clear();
            m_paneTop[0] = m_paneTop[1] = 0;
        } else if (!m_choices.isEmpty()) m_choices.clear();
        else if (!m_question.isEmpty()) answer(false);
        else if (!menu().isEmpty()) m_menuClosed = true;
        else if (marked && !working) {} // that was all
        else if (m_view >= 0 && !working) m_view = -1;
        else if (onEscape) onEscape();
        refresh();
    }

    void typed(char32_t c) {
        if (m_paneSearchActive && m_choices.isEmpty()) {
            m_paneFilter += QString::fromUcs4(&c, 1);
            m_paneTop[0] = m_paneTop[1] = 0;
            return;
        }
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
        m_view = -1;
        if (onAnswer) onAnswer(yes);
    }

    void control(uchar c) {
        if (m_paneSearchActive && m_choices.isEmpty()) {
            if (c == '\r' || c == '\n') {
                m_paneSearchActive = false;
            } else if (c == 0x7f || c == 0x08) {
                m_paneFilter.chop(1);
                m_paneTop[0] = m_paneTop[1] = 0;
            } else if (c == 0x15) {
                m_paneFilter.clear();
                m_paneTop[0] = m_paneTop[1] = 0;
            } else if (c == 0x17) {
                while (!m_paneFilter.isEmpty() && m_paneFilter.back().isSpace()) m_paneFilter.chop(1);
                while (!m_paneFilter.isEmpty() && !m_paneFilter.back().isSpace()) m_paneFilter.chop(1);
                m_paneTop[0] = m_paneTop[1] = 0;
            } else if (c == 0x03) {
                if (!copySelected()) {
                    m_paneSearchActive = false;
                    m_paneFilter.clear();
                    m_paneTop[0] = m_paneTop[1] = 0;
                }
            }
            return;
        }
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
        case 0x03:
            if (!copySelected()) ::raise(SIGINT);
            break;
        case '\r':
            if (m_chunkSize == 1 && shiftHeld()) insert(U'\n');
            else if (!onEnter || !onEnter()) enter();
            break;
        case '\n': insert(U'\n'); break;
        case '\t': complete(); break;
        case 0x7f:
        case 0x08:
            backspace();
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
        case 0x0c: m_content.clear(); break; // draws everything anew
        case 0x16:
            m_lastPasteAge.start();
            if (onPasteImage) onPasteImage();
            break;
        case 0x12:
            if (onVoice) onVoice(); // a question or a list has returned above
            break;
        case 0x0f:
            if (onOptions) onOptions();
            break;
        case 0x04:
            if (m_text.isEmpty()) {
                if (!(busy && busy()) && onEof) onEof();
            } else if (m_cursor < m_text.size()) {
                deleteAt();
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
        m_lastPasteAge.start();
        if (m_paneSearchActive && m_choices.isEmpty()) {
            m_paneFilter += sanitized(pasted).simplified();
            m_paneTop[0] = m_paneTop[1] = 0;
            return;
        }
        if (!m_choices.isEmpty()) {
            m_filter += sanitized(pasted).simplified();
            m_at = 0;
            return;
        }
        if (pasted.isEmpty()) { // some terminals send this when the clipboard holds an image
            if (onPasteImage && m_question.isEmpty()) onPasteImage();
            return;
        }
        QString text = onPaste ? onPaste(pasted) : pasted;
        text.replace(QLatin1String("\r\n"), QLatin1String("\n")).replace(QLatin1Char('\r'), QLatin1Char('\n'));
        text.replace(QLatin1Char('\t'), QLatin1String("    "));
        for (const uint c : text.toUcs4()) {
            if (c == U'\n' || (c >= 0x20 && (c < 0x7f || c > 0x9f))) m_text.insert(m_cursor++, c);
        }
        edited();
    }

    QString activeSuggestion() const {
        if (!m_text.isEmpty() || (busy && busy()) || !suggestion) return {};
        return sanitized(suggestion()).simplified();
    }

    void complete() {
        if (m_text.isEmpty()) {
            if (const QString sug = activeSuggestion(); !sug.isEmpty()) setDraft(sug);
            return;
        }
        const QList<Command> matches = menu();
        if (matches.isEmpty()) return;
        const Command &chosen = matches[qBound(0, m_selected, matches.size() - 1)];
        setDraft(QLatin1Char('/') + chosen.name + (!chosen.args.isEmpty() ? QStringLiteral(" ") : QString()));
    }

    void enter() {
        if (m_cursor > 0 && m_text[m_cursor - 1] == U'\\') { // a trailing backslash continues the line
            m_text[m_cursor - 1] = U'\n';
            return;
        }
        QString text = draft();
        if (const QList<Command> matches = menu(); !matches.isEmpty()) {
            text = QLatin1Char('/') + matches[qBound(0, m_selected, matches.size() - 1)].name;
        }
        if (text.trimmed().isEmpty()) return;
        if (m_history.isEmpty() || m_history.last() != text) m_history << text;
        m_text.clear();
        m_cursor = 0;
        edited();
        m_view = -1; // to see what comes of it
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
#ifdef __APPLE__
    static bool shiftHeld() { return (macKeyModifiers() & kCGEventFlagMaskShift) != 0; }
    static bool commandHeld() { return (macKeyModifiers() & kCGEventFlagMaskCommand) != 0; }
#else
    static bool shiftHeld() { return false; }
    static bool commandHeld() { return false; }
#endif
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
        const auto [start, stop] = imageTag(m_cursor);
        if (start >= 0) m_cursor = start; // the space inside a tag does not end a word
        m_text.remove(m_cursor, end - m_cursor);
        edited();
    }

    // Where the "[Image #1]" holding the character at this position starts and ends, or {-1, -1}.
    std::pair<qsizetype, qsizetype> imageTag(qsizetype at) const {
        static constexpr char32_t head[] = U"[Image #";
        constexpr qsizetype length = std::size(head) - 1;
        if (at < 0 || at >= m_text.size()) return {-1, -1};
        qsizetype start = at;
        while (start >= 0 && m_text[start] != U'[') --start;
        if (start < 0 || start + length > m_text.size() || !std::equal(head, head + length, m_text.begin() + start))
            return {-1, -1};
        qsizetype end = start + length;
        while (end < m_text.size() && m_text[end] >= U'0' && m_text[end] <= U'9') ++end;
        if (end == start + length || end >= m_text.size() || m_text[end] != U']' || at > end) return {-1, -1};
        return {start, end + 1};
    }

    // A tag goes as one, and so does the space that came with it.
    void backspace() {
        if (m_cursor == 0) return;
        auto [start, end] = imageTag(m_cursor - 1);
        if (start < 0 && m_text[m_cursor - 1] == U' ') {
            std::tie(start, end) = imageTag(m_cursor - 2);
            if (end != m_cursor - 1) start = -1;
            end = m_cursor;
        }
        if (start < 0) {
            m_text.removeAt(--m_cursor);
            return;
        }
        m_text.remove(start, end - start);
        m_cursor = start;
    }

    void deleteAt() {
        const auto [start, end] = imageTag(m_cursor);
        if (start < 0) {
            m_text.removeAt(m_cursor);
            return;
        }
        m_text.remove(start, end - start);
        m_cursor = start;
    }

#ifdef _WIN32
    static inline DWORD s_savedMode = 0;
#else
    static inline termios s_saved{};
#endif
    static inline bool s_raw = false;
    static inline bool s_alone = false; // the terminal is showing this and nothing else
    static inline bool s_side = false;  // there is something for the right pane, and it was not closed

    bool m_active = false;
    bool m_focused = true; // the terminal has the keyboard, in this tab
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
    struct Mouse {
        bool down = false;
        bool word = false;         // a double click, or a triple one for the line
        bool inPane = false;
        std::function<void()> run; // what was pressed
        QPoint pressed, released;
        Selection selected;
        QElapsedTimer moved, held;
    } m_mouse;
    int m_paneTop[2] = {}, m_paneMax[2] = {}; // the left pane's two lists: rows scrolled past, and how many can be
    int m_historyRow = 0;                     // where the second one's header is
    int m_paneListBottom = 0;                 // the row after the lists: the footer's, if there is one
    QString m_paneFilter;                     // search filter for the left pane's session lists
    bool m_paneSearchActive = false;          // whether typing goes into the left pane's search filter
    int m_paneSearchRow = -1;                 // row of the search filter in the left pane
    QPoint m_paneSearchCursor{1, 1};          // 1-indexed cursor position when searching in the left pane
    struct Glide {
        bool on = false, natural = false;
        Zone zone = Zone::Side;
        QPoint anchor, pointer;
        double owed = 0; // the part of a row not yet scrolled
        QTimer timer;
    } m_glide;
    Selection m_kept; // what was selected, until the next click or key
    QString m_keptText;
    QPoint m_lastClick{-1, -1};
    QElapsedTimer m_lastClickAge;
    int m_clicks = 0; // in quick succession
    QList<Entry> m_log; // the conversation
    QList<Row> m_rows;  // and the rows it takes
    int m_view = -1;    // the row at the top when scrolled up; -1 follows the end
    int m_above = 0;    // how many are on screen, the box coming next
    int m_skipped = 0;  // rows of the box and what goes with it that do not fit
    QList<Entry> m_waiting; // to print once the mouse is let go
    quint64 m_nextId = 0;
    winsize m_size{};
    QStringList m_content, m_left; // what is on each row of the screen, right and left of the edge
    QList<Frame::Hit> m_paneHits;
    int m_wide = 0, m_rightWide = 0; // the widths the screen was last laid out for
    struct SideRow {
        QString painted;
        std::function<void()> run;
    };
    Side m_sideData;
    Tab m_tab = Changes;
    bool m_sideClosed = false;
    QSet<QString> m_sideOpen;
    QString m_sideSeek, m_sideKey;
    int m_sideFolds = 0;
    int m_sideTop[2] = {0, 0};
    QList<SideRow> m_sideRows;
    QList<Frame::Hit> m_sideHits;
    QStringList m_right;
    bool m_historyOpen = false;
    QPoint m_cursorAt;
    QElapsedTimer m_quiet;
    QByteArray m_bytes;
    int m_chunkSize = 0;
#ifdef _WIN32
    QTimer m_winInput;
#else
    std::unique_ptr<QSocketNotifier> m_input;
#endif
    QTimer m_tick;
    QTimer m_escape;
    QElapsedTimer m_lastPasteAge;
#ifdef __APPLE__
    QTimer m_pastePoll;
    QTimer m_cmdVPaste;
    bool m_cmdVDown = false;
    bool m_cmdCDown = false;
    bool m_cmdLeftDown = false;
    bool m_cmdRightDown = false;
    bool m_keyTap = false;        // takes Cmd-C and the Cmd arrows before the terminal can beep at them
    QElapsedTimer m_tapNoticeAge; // since we said why it could not start
#endif
    Frame m_shown;
    int m_frame = 0;
};

} // namespace Term
