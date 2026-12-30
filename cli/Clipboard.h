#pragma once

#include <QFile>
#include <QDir>
#include <QFileInfo>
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
inline QStringList clipboardImages(const QString &savePath) {
    // PowerShell, which every Windows has: the console program links no image library of its own.
    static const char script[] =
        "[Console]::OutputEncoding=[Text.Encoding]::UTF8;"
        "Add-Type -AssemblyName System.Windows.Forms,System.Drawing;"
        "$c=[System.Windows.Forms.Clipboard];"
        "if($c::ContainsFileDropList()){$c::GetFileDropList()}"
        "elseif($c::ContainsImage()){$c::GetImage().Save($env:PL_PASTE,[System.Drawing.Imaging.ImageFormat]::Png);$env:PL_PASTE}";
    const QString tool = QStandardPaths::findExecutable(QStringLiteral("powershell"));
    if (tool.isEmpty()) return {};
    QProcess paste;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("PL_PASTE"), QDir::toNativeSeparators(savePath)); // never part of the script
    paste.setProcessEnvironment(env);
    paste.setStandardInputFile(QProcess::nullDevice());
    paste.start(tool, {QStringLiteral("-NoProfile"), QStringLiteral("-NonInteractive"), QStringLiteral("-STA"),
                       QStringLiteral("-Command"), QString::fromLatin1(script)});
    if (!paste.waitForFinished(10000) || paste.exitCode() != 0) return {};
    QStringList images;
    static const QStringList kinds{"png", "jpg", "jpeg", "gif", "webp", "bmp"};
    const QStringList lines = QString::fromUtf8(paste.readAllStandardOutput()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString &line : lines) {
        const QFileInfo file(line.trimmed());
        if (file.isFile() && kinds.contains(file.suffix().toLower())) images << file.absoluteFilePath();
    }
    return images;
}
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
