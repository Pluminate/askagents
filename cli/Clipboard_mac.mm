#include "Clipboard.h"
#include "harness/Images.h"

#import <AppKit/AppKit.h>
#include <CoreGraphics/CoreGraphics.h>
#include <libproc.h>
#include <unistd.h>

#include <atomic>
#include <functional>
#include <future>
#include <thread>

QStringList imagesOnPasteboard(NSPasteboard *board, const QString &savePath) {
    @autoreleasepool {
        // Files first: Finder puts a file's icon beside it, which would pass for the image.
        QStringList files;
        NSArray *urls = [board readObjectsForClasses:@[ [NSURL class] ]
                                             options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
        for (NSURL *url in urls) {
            const QString path = QString::fromNSString(url.path);
            if (AiAgent::isImageFile(path)) files << path;
        }
        if (urls.count > 0) return files;

        NSData *png = [board dataForType:NSPasteboardTypePNG];
        if (!png) {
            NSData *tiff = [board dataForType:NSPasteboardTypeTIFF];
            NSBitmapImageRep *bitmap = tiff ? [NSBitmapImageRep imageRepWithData:tiff] : nil;
            png = [bitmap representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
        }
        if (!png || ![png writeToFile:savePath.toNSString() atomically:YES]) return {};
        return {savePath};
    }
}

QStringList clipboardImages(const QString &savePath) { return imagesOnPasteboard([NSPasteboard generalPasteboard], savePath); }

static bool isAncestorProcess(pid_t ancestor) {
    pid_t pid = ::getpid();
    while (pid > 1) {
        if (pid == ancestor) return true;
        struct proc_bsdshortinfo info {};
        if (::proc_pidinfo(pid, PROC_PIDT_SHORTBSDINFO, 0, &info, sizeof(info)) <= 0) break;
        if (info.pbsi_ppid == pid) break;
        pid = static_cast<pid_t>(info.pbsi_ppid);
    }
    return false;
}

static bool isTerminalFrontmost() {
    if (qEnvironmentVariableIsSet("SSH_TTY") || qEnvironmentVariableIsSet("SSH_CONNECTION")) return false;
    @autoreleasepool {
        // Qt's loop here is not Cocoa's, and without a turn of the latter the answer stays what it was first:
        // Cmd-C would be dead if another app was in front then, or be taken from other apps if this one was.
        ::CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, false);
        NSRunningApplication *front = [[NSWorkspace sharedWorkspace] frontmostApplication];
        if (!front) return false;
        return isAncestorProcess(front.processIdentifier)
            || qEnvironmentVariableIsSet("TMUX")
            || qEnvironmentVariableIsSet("STY");
    }
}

// Modifier keys currently held on macOS, only when this terminal's app is frontmost (or inside tmux/screen).
uint64_t macKeyModifiers() {
    if (!isTerminalFrontmost()) return 0;
    return static_cast<uint64_t>(::CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState));
}

// True while Cmd and this key alone are physically held.
static bool isCommandKeyDown(CGKeyCode key) {
    const CGEventFlags flags = ::CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState);
    if ((flags & kCGEventFlagMaskCommand) == 0) return false;
    if ((flags & (kCGEventFlagMaskControl | kCGEventFlagMaskAlternate)) != 0) return false;
    return ::CGEventSourceKeyState(kCGEventSourceStateCombinedSessionState, key);
}

// True while Cmd+V is physically held and this terminal is frontmost.
bool macCmdVPressed() {
    constexpr CGKeyCode kKeyV = 0x09; // kVK_ANSI_V
    return isTerminalFrontmost() && isCommandKeyDown(kKeyV);
}

// Not over SSH, where the keyboard is another machine's, nor in tmux or screen, which hide which app is
// the terminal: a Cmd+C meant for any other app would overwrite the clipboard.
bool macSeesCmdC() {
    return !qEnvironmentVariableIsSet("SSH_TTY") && !qEnvironmentVariableIsSet("SSH_CONNECTION")
        && !qEnvironmentVariableIsSet("TMUX") && !qEnvironmentVariableIsSet("STY");
}

// Whether a Cmd+C can be seen at all. The tap needs a permission, and so does reading a letter key: without one
// only the modifiers are told. A grant takes a restart of the terminal, so asking once is enough.
bool macCanReadCmdC() {
    static const bool can = macSeesCmdC() && (::CGPreflightPostEventAccess() || ::CGPreflightListenEventAccess());
    return can;
}

bool macCmdCPressed() {
    constexpr CGKeyCode kKeyC = 0x08; // kVK_ANSI_C
    return macSeesCmdC() && isTerminalFrontmost() && isCommandKeyDown(kKeyC);
}

// An arrow with Cmd alone. Arrows carry the Fn and numeric pad flags by themselves, so those pass.
static bool isCommandArrowDown(CGKeyCode key) {
    if ((::CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState) & kCGEventFlagMaskShift) != 0) return false;
    return macSeesCmdC() && isTerminalFrontmost() && isCommandKeyDown(key);
}

static constexpr CGKeyCode kKeyLeftArrow = 0x7B;  // kVK_LeftArrow
static constexpr CGKeyCode kKeyRightArrow = 0x7C; // kVK_RightArrow

bool macCmdLeftPressed() { return isCommandArrowDown(kKeyLeftArrow); }
bool macCmdRightPressed() { return isCommandArrowDown(kKeyRightArrow); }

// Polling sees these keys but the terminal gets them too, and beeps at the ones it has no use for. An
// event tap takes them away before it does.
namespace {

enum TappedKey { TapCopy, TapLeft, TapRight, TappedKeys }; // the numbers onKey is given

struct KeyTap {
    std::atomic<bool> focused{false}, hasSelection{false}, boxActive{false};
    std::function<void(int)> onKey;
    CFMachPortRef port = nullptr;
    CFRunLoopSourceRef source = nullptr;
    CFRunLoopRef loop = nullptr;
    std::thread thread;
    bool swallowed[TappedKeys] = {}; // keys whose press was taken, so their repeats and release are too
};

// Never destroyed: an exit() with the tap still running must not meet a joinable thread's destructor.
KeyTap &keyTap() {
    static KeyTap *tap = new KeyTap;
    return *tap;
}

// Runs on the tap's thread, and holds up the whole keyboard until it returns.
CGEventRef onTappedEvent(CGEventTapProxy, CGEventType type, CGEventRef event, void *) {
    KeyTap &tap = keyTap();
    if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
        ::CGEventTapEnable(tap.port, true);
        return event;
    }
    if (type != kCGEventKeyDown && type != kCGEventKeyUp) return event;

    int key;
    switch (::CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode)) {
    case 0x08: key = TapCopy; break; // kVK_ANSI_C
    case kKeyLeftArrow: key = TapLeft; break;
    case kKeyRightArrow: key = TapRight; break;
    default: return event;
    }

    // The release goes the way of the press, even with Cmd let go first.
    if (type == kCGEventKeyUp) return std::exchange(tap.swallowed[key], false) ? nullptr : event;
    // So do repeats: copying clears the selection, and the rest of a held Cmd-C would beep.
    if (::CGEventGetIntegerValueField(event, kCGKeyboardEventAutorepeat) != 0) return tap.swallowed[key] ? nullptr : event;

    tap.swallowed[key] = false;
    const CGEventFlags flags = ::CGEventGetFlags(event);
    if ((flags & kCGEventFlagMaskCommand) == 0) return event;
    if ((flags & (kCGEventFlagMaskControl | kCGEventFlagMaskAlternate | kCGEventFlagMaskShift)) != 0) return event;
    if (!tap.focused || !(key == TapCopy ? tap.hasSelection : tap.boxActive)) return event;
    // The app the key is on its way to. NSWorkspace's frontmost app only follows along where the main run
    // loop turns, and a stale one would take another app's keys.
    const auto target = static_cast<pid_t>(::CGEventGetIntegerValueField(event, kCGEventTargetUnixProcessID));
    if (target <= 0 || !isAncestorProcess(target)) return event;

    tap.swallowed[key] = true;
    if (tap.onKey) tap.onKey(key);
    return nullptr;
}

} // namespace

// What decides which keys the tap takes. It takes none until told.
void macSetKeyTapState(bool focused, bool hasSelection, bool boxActive) {
    KeyTap &tap = keyTap();
    tap.focused = focused;
    tap.hasSelection = hasSelection;
    tap.boxActive = boxActive;
}

// onKey is called on the tap's thread: 0 for Cmd-C, 1 for Cmd-Left, 2 for Cmd-Right. False when there can
// be no tap, most often for want of the Accessibility permission, which this does not prompt for.
bool macStartKeyTap(std::function<void(int key)> onKey) {
    KeyTap &tap = keyTap();
    if (tap.thread.joinable()) return true;
    if (!macSeesCmdC() || !::CGPreflightPostEventAccess()) return false;
    // Annotated session events say which process they are for.
    tap.port = ::CGEventTapCreate(kCGAnnotatedSessionEventTap, kCGHeadInsertEventTap, kCGEventTapOptionDefault,
                                  CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventKeyUp), onTappedEvent, nullptr);
    if (!tap.port) return false;
    tap.source = ::CFMachPortCreateRunLoopSource(kCFAllocatorDefault, tap.port, 0);
    if (!tap.source) {
        ::CFMachPortInvalidate(tap.port);
        ::CFRelease(std::exchange(tap.port, nullptr));
        return false;
    }
    tap.onKey = std::move(onKey);
    std::promise<CFRunLoopRef> started;
    std::future<CFRunLoopRef> loop = started.get_future();
    tap.thread = std::thread([&tap, started = std::move(started)]() mutable {
        @autoreleasepool {
            CFRunLoopRef current = ::CFRunLoopGetCurrent();
            ::CFRunLoopAddSource(current, tap.source, kCFRunLoopCommonModes);
            started.set_value(static_cast<CFRunLoopRef>(const_cast<void *>(::CFRetain(current))));
            ::CFRunLoopRun();
        }
    });
    tap.loop = loop.get();
    return true;
}

// Not to be called from onKey.
void macStopKeyTap() {
    KeyTap &tap = keyTap();
    macSetKeyTapState(false, false, false);
    if (!tap.thread.joinable()) return;
    // Queued rather than called from here: a stop that comes before the loop runs would be lost.
    ::CFRunLoopPerformBlock(tap.loop, kCFRunLoopCommonModes, ^{ ::CFRunLoopStop(::CFRunLoopGetCurrent()); });
    ::CFRunLoopWakeUp(tap.loop);
    tap.thread.join();
    ::CFMachPortInvalidate(tap.port);
    ::CFRelease(std::exchange(tap.source, nullptr));
    ::CFRelease(std::exchange(tap.port, nullptr));
    ::CFRelease(std::exchange(tap.loop, nullptr));
    tap.onKey = nullptr;
    for (bool &swallowed : tap.swallowed) swallowed = false;
}

// The system's "natural scrolling" switch, which is on until turned off. Over SSH the mouse is another
// machine's. PL_AI_NATURAL_SCROLL=0 or 1 overrides it.
bool macNaturalScrolling() {
    if (qEnvironmentVariableIsSet("PL_AI_NATURAL_SCROLL")) return qEnvironmentVariableIntValue("PL_AI_NATURAL_SCROLL") != 0;
    if (qEnvironmentVariableIsSet("SSH_TTY") || qEnvironmentVariableIsSet("SSH_CONNECTION")) return false;
    @autoreleasepool {
        NSNumber *natural = [[NSUserDefaults standardUserDefaults] objectForKey:@"com.apple.swipescrolldirection"];
        return natural ? natural.boolValue : true;
    }
}

bool hasClipboardImage() {
    @autoreleasepool {
        NSPasteboard *board = [NSPasteboard generalPasteboard];
        NSArray *urls = [board readObjectsForClasses:@[ [NSURL class] ]
                                             options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
        for (NSURL *url in urls) {
            if (AiAgent::isImageFile(QString::fromNSString(url.path))) return true;
        }
        if (urls.count > 0) return false;
        return [board dataForType:NSPasteboardTypePNG] != nil || [board dataForType:NSPasteboardTypeTIFF] != nil;
    }
}
