#pragma once

#include <QFile>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QStringList>

#include <cstdio>
#include <cstring>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

// Puts text on the clipboard. Without a tool for it the terminal is asked (OSC 52), which cannot tell how it went.
inline bool copyText(const QString &text) {
#ifdef _WIN32
    if (!OpenClipboard(nullptr)) return false;
    EmptyClipboard();
    const std::wstring wide = text.toStdWString();
    const SIZE_T bytes = (wide.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!mem) {
        CloseClipboard();
        return false;
    }
    std::memcpy(GlobalLock(mem), wide.c_str(), bytes);
    GlobalUnlock(mem);
    const bool ok = SetClipboardData(CF_UNICODETEXT, mem) != nullptr;
    if (!ok) GlobalFree(mem);
    CloseClipboard();
    return ok;
#elif defined(__APPLE__)
    const QString tool = QStandardPaths::findExecutable(QStringLiteral("pbcopy"));
    const QStringList args;
#else
    const bool wayland = qEnvironmentVariableIsSet("WAYLAND_DISPLAY");
    const QString tool = QStandardPaths::findExecutable(wayland ? QStringLiteral("wl-copy") : QStringLiteral("xclip"));
    const QStringList args = wayland ? QStringList() : QStringList{QStringLiteral("-selection"), QStringLiteral("clipboard")};
#endif
#ifndef _WIN32
    if (tool.isEmpty()) {
        std::fprintf(stderr, "\x1b]52;c;%s\x07", text.toUtf8().toBase64().constData());
        std::fflush(stderr);
        return true;
    }
    QProcess copy;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("LC_CTYPE"), QStringLiteral("UTF-8")); // pbcopy takes the text for MacRoman otherwise
    copy.setProcessEnvironment(env);
    copy.start(tool, args);
    copy.write(text.toUtf8());
    copy.closeWriteChannel();
    return copy.waitForFinished(3000) && copy.exitCode() == 0;
#endif
}

// The images on the clipboard: files copied in a file manager as they are, pixels saved as `savePath` (a PNG).
#ifdef __APPLE__
QStringList clipboardImages(const QString &savePath); // Clipboard_mac.mm
#elif defined(_WIN32)
inline QStringList clipboardImages(const QString &) { return {}; }
#else
inline QStringList clipboardImages(const QString &savePath) {
    const bool wayland = qEnvironmentVariableIsSet("WAYLAND_DISPLAY");
    const QString tool = QStandardPaths::findExecutable(wayland ? QStringLiteral("wl-paste") : QStringLiteral("xclip"));
    if (tool.isEmpty()) return {};
    QProcess paste;
    paste.start(tool, wayland ? QStringList{QStringLiteral("--type"), QStringLiteral("image/png")}
                              : QStringList{QStringLiteral("-selection"), QStringLiteral("clipboard"), QStringLiteral("-t"),
                                            QStringLiteral("image/png"), QStringLiteral("-o")});
    if (!paste.waitForFinished(3000)) return {};
    const QByteArray png = paste.readAllStandardOutput();
    QFile f(savePath);
    if (!png.startsWith("\x89PNG") || !f.open(QIODevice::WriteOnly) || f.write(png) != png.size()) return {};
    return {savePath};
}
#endif
