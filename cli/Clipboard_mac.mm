#include "Clipboard.h"
#include "harness/Images.h"

#import <AppKit/AppKit.h>
#include <CoreGraphics/CoreGraphics.h>
#include <libproc.h>
#include <unistd.h>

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

bool macCmdCPressed() {
    constexpr CGKeyCode kKeyC = 0x08; // kVK_ANSI_C
    return macSeesCmdC() && isTerminalFrontmost() && isCommandKeyDown(kKeyC);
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
