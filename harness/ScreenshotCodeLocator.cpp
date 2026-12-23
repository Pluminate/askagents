#include "ScreenshotCodeLocator.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <algorithm>

namespace AiAgent {

#if defined(Q_OS_MACOS)
// Implemented in ScreenshotOcr_mac.mm using Apple's Vision framework.
QStringList recognizeImageTextMac(const QString &imagePath);
#endif

QStringList ScreenshotCodeLocator::recognizeImageText(const QString &imagePath) {
    if (imagePath.isEmpty() || !QFileInfo::exists(imagePath)) return {};
#if defined(Q_OS_MACOS)
    return recognizeImageTextMac(imagePath);
#elif defined(Q_OS_WIN)
    // Uses Windows 10/11 built-in WinRT OCR (Windows.Media.Ocr.OcrEngine) via PowerShell —
    // zero extra installs required. Image path is passed via env var to avoid quoting issues.
    static const QString kWinOcrScript = QStringLiteral(
        "$OutputEncoding = [Console]::OutputEncoding = [System.Text.Encoding]::UTF8; "
        "Add-Type -AssemblyName System.Runtime.WindowsRuntime; "
        "$asTask = ([System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object { "
        "  $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and "
        "  $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1' })[0]; "
        "function Await($op, $t) { $m = $asTask.MakeGenericMethod($t); $task = $m.Invoke($null, @($op)); $task.Wait(-1) | Out-Null; $task.Result }; "
        "[Windows.Storage.StorageFile,Windows.Storage,ContentType=WindowsRuntime] | Out-Null; "
        "[Windows.Graphics.Imaging.BitmapDecoder,Windows.Graphics.Imaging,ContentType=WindowsRuntime] | Out-Null; "
        "[Windows.Graphics.Imaging.SoftwareBitmap,Windows.Graphics.Imaging,ContentType=WindowsRuntime] | Out-Null; "
        "[Windows.Media.Ocr.OcrEngine,Windows.Foundation,ContentType=WindowsRuntime] | Out-Null; "
        "[Windows.Media.Ocr.OcrResult,Windows.Foundation,ContentType=WindowsRuntime] | Out-Null; "
        "$file = Await ([Windows.Storage.StorageFile]::GetFileFromPathAsync($env:PL_OCR_IMAGE_PATH)) ([Windows.Storage.StorageFile]); "
        "$stream = Await ($file.OpenAsync([Windows.Storage.FileAccessMode]::Read)) ([Windows.Storage.Streams.IRandomAccessStream]); "
        "$decoder = Await ([Windows.Graphics.Imaging.BitmapDecoder]::CreateAsync($stream)) ([Windows.Graphics.Imaging.BitmapDecoder]); "
        "$bmp = Await ($decoder.GetSoftwareBitmapAsync()) ([Windows.Graphics.Imaging.SoftwareBitmap]); "
        "$engine = [Windows.Media.Ocr.OcrEngine]::TryCreateFromUserProfileLanguages(); "
        "if ($engine) { $res = Await ($engine.RecognizeAsync($bmp)) ([Windows.Media.Ocr.OcrResult]); "
        "  foreach ($line in $res.Lines) { Write-Output $line.Text } }");

    QProcess proc;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("PL_OCR_IMAGE_PATH"), QDir::toNativeSeparators(QFileInfo(imagePath).absoluteFilePath()));
    proc.setProcessEnvironment(env);
    proc.start(QStringLiteral("powershell.exe"),
               {QStringLiteral("-NoProfile"), QStringLiteral("-NonInteractive"),
                QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
                QStringLiteral("-Command"), kWinOcrScript});
    if (proc.waitForFinished(12000) && proc.exitCode() == 0) {
        QStringList out;
        for (const QString &line : QString::fromUtf8(proc.readAllStandardOutput()).split(QLatin1Char('\n'))) {
            const QString t = line.trimmed();
            if (!t.isEmpty()) out << t;
        }
        if (!out.isEmpty()) return out;
    }
    // Optional fallback if tesseract happens to be installed on PATH
    const QString tess = QStandardPaths::findExecutable(QStringLiteral("tesseract"));
    if (tess.isEmpty()) return {};
    QProcess tp;
    tp.start(tess, {imagePath, QStringLiteral("stdout"), QStringLiteral("--psm"), QStringLiteral("6")});
    if (!tp.waitForFinished(10000) || tp.exitCode() != 0) return {};
    QStringList out;
    for (const QString &line : QString::fromUtf8(tp.readAllStandardOutput()).split(QLatin1Char('\n'))) {
        const QString t = line.trimmed();
        if (!t.isEmpty()) out << t;
    }
    return out;
#else
    // Linux/BSD: uses tesseract if available on PATH (or bundled with the package), otherwise
    // skips silently without prompting the user to install anything.
    const QString tess = QStandardPaths::findExecutable(QStringLiteral("tesseract"));
    if (tess.isEmpty()) return {};
    QProcess proc;
    proc.start(tess, {imagePath, QStringLiteral("stdout"), QStringLiteral("--psm"), QStringLiteral("6")});
    if (!proc.waitForFinished(10000) || proc.exitCode() != 0) return {};
    QStringList out;
    for (const QString &line : QString::fromUtf8(proc.readAllStandardOutput()).split(QLatin1Char('\n'))) {
        const QString t = line.trimmed();
        if (!t.isEmpty()) out << t;
    }
    return out;
#endif
}

QString ScreenshotCodeLocator::locateCodeRefs(const QString &repoDir,
                                              const QStringList &ocrLines,
                                              const QString &prompt,
                                              int maxRefs,
                                              int contextLines) {
    if (repoDir.isEmpty() || ocrLines.isEmpty() || maxRefs <= 0 || !QDir(repoDir).exists()) {
        return QString();
    }

    static const QSet<QString> kGenericPrompt = {
        QStringLiteral("this"), QStringLiteral("that"), QStringLiteral("with"), QStringLiteral("from"),
        QStringLiteral("where"), QStringLiteral("which"), QStringLiteral("what"), QStringLiteral("when"),
        QStringLiteral("does"), QStringLiteral("shows"), QStringLiteral("screenshot"), QStringLiteral("image"),
        QStringLiteral("message"), QStringLiteral("text"), QStringLiteral("error"), QStringLiteral("button"),
        QStringLiteral("buttons"), QStringLiteral("left"), QStringLiteral("right"), QStringLiteral("codebase"),
        QStringLiteral("file"), QStringLiteral("line"), QStringLiteral("function"), QStringLiteral("sentence"),
        QStringLiteral("sentences"), QStringLiteral("panel"), QStringLiteral("look"), QStringLiteral("created"),
        QStringLiteral("sets"), QStringLiteral("under"), QStringLiteral("condition"), QStringLiteral("please"),
        QStringLiteral("check"), QStringLiteral("help")
    };
    static const QSet<QString> kOcrStop = {
        QStringLiteral("file"), QStringLiteral("edit"), QStringLiteral("view"), QStringLiteral("help"),
        QStringLiteral("main"), QStringLiteral("open"), QStringLiteral("close"), QStringLiteral("cancel"),
        QStringLiteral("build"), QStringLiteral("project"), QStringLiteral("commit"), QStringLiteral("terminal"),
        QStringLiteral("history"), QStringLiteral("changes"), QStringLiteral("window"), QStringLiteral("tools")
    };
    static const QStringList kDiagWords = {
        QStringLiteral("failed"), QStringLiteral("error"), QStringLiteral("cannot"), QStringLiteral("unable"),
        QStringLiteral("invalid"), QStringLiteral("exception"), QStringLiteral("crash"), QStringLiteral("denied"),
        QStringLiteral("not found")
    };
    static const QStringList kErrorAskWords = {
        QStringLiteral("error"), QStringLiteral("fail"), QStringLiteral("bug"), QStringLiteral("broken"),
        QStringLiteral("crash"), QStringLiteral("warning"), QStringLiteral("issue"), QStringLiteral("wrong")
    };

    const QString promptLo = prompt.toLower();
    static const QRegularExpression wordRe(QStringLiteral(R"([a-z]{4,})"));
    QSet<QString> promptWords;
    auto wit = wordRe.globalMatch(promptLo);
    while (wit.hasNext()) {
        const QString w = wit.next().captured(0);
        if (!kGenericPrompt.contains(w)) promptWords.insert(w);
    }

    bool asksError = false;
    for (const QString &w : kErrorAskWords) {
        if (promptLo.contains(w)) { asksError = true; break; }
    }

    static const QRegularExpression leadNoiseRe(QStringLiteral(R"(^[^A-Za-z0-9+/]+)"));
    static const QRegularExpression numericOnlyRe(QStringLiteral(R"(^[\d\s.+\-%MBGBKB:]+$)"));

    QStringList phrases;
    QSet<QString> seen;
    for (const QString &raw : ocrLines) {
        QString s = raw;
        s.remove(leadNoiseRe);
        s = s.trimmed();
        if (s.size() < 5 || kOcrStop.contains(s.toLower()) || seen.contains(s)) continue;
        if (numericOnlyRe.match(s).hasMatch()) continue;
        seen.insert(s);
        phrases << s;
        if (phrases.size() >= 35) break;
    }
    if (phrases.isEmpty()) return QString();

    struct Hit {
        int score = 0;
        QString path;
        int line = 0;
        QString phrase;
    };
    QList<Hit> scoredHits;

    const QDir root(repoDir);
    for (const QString &phrase : phrases) {
        QProcess proc;
        proc.setWorkingDirectory(repoDir);
        proc.start(QStringLiteral("git"),
                   {QStringLiteral("grep"), QStringLiteral("-n"), QStringLiteral("-F"),
                    QStringLiteral("--"), phrase});
        if (!proc.waitForFinished(4000) || proc.exitCode() != 0) continue;

        QStringList hits;
        for (const QString &line : QString::fromUtf8(proc.readAllStandardOutput()).split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
            if (line.contains(QStringLiteral("third_party/")) ||
                line.contains(QStringLiteral("node_modules/")) ||
                line.startsWith(QStringLiteral(".claude/")) ||
                line.startsWith(QStringLiteral(".agents/"))) {
                continue;
            }
            hits << line;
        }
        if (hits.isEmpty() || hits.size() > 5) continue;

        const QString phraseLo = phrase.toLower();
        bool isDiag = false;
        for (const QString &d : kDiagWords) {
            if (phraseLo.contains(d)) { isDiag = true; break; }
        }

        const int inspectCount = qMin(2, int(hits.size()));
        for (int i = 0; i < inspectCount; ++i) {
            const QString &h = hits.at(i);
            const int c1 = h.indexOf(QLatin1Char(':'));
            if (c1 <= 0) continue;
            const int c2 = h.indexOf(QLatin1Char(':'), c1 + 1);
            if (c2 <= c1 + 1) continue;
            const QString fpath = h.left(c1);
            bool okLine = false;
            const int lineNo = h.mid(c1 + 1, c2 - c1 - 1).toInt(&okLine);
            if (!okLine || lineNo <= 0) continue;

            const QString fpLo = fpath.toLower();
            int score = 0;
            for (const QString &w : promptWords) {
                if (fpLo.contains(w)) score += 10;
                if (phraseLo.contains(w)) score += 8;
            }
            if (asksError && isDiag) score += 8;
            if (hits.size() == 1) score += 3;

            if (score >= 8) {
                scoredHits.append(Hit{score, fpath, lineNo, phrase});
            }
        }
    }

    if (scoredHits.isEmpty()) return QString();

    std::sort(scoredHits.begin(), scoredHits.end(), [](const Hit &a, const Hit &b) {
        if (a.score != b.score) return a.score > b.score;
        if (a.path != b.path) return a.path < b.path;
        return a.line < b.line;
    });

    QStringList refs;
    QSet<QString> usedRegions;
    for (const Hit &hit : scoredHits) {
        const QString regionKey = QStringLiteral("%1:%2").arg(hit.path).arg(hit.line / 25);
        if (usedRegions.contains(regionKey)) continue;
        usedRegions.insert(regionKey);

        QFile f(root.filePath(hit.path));
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) continue;
        const QStringList lines = QString::fromUtf8(f.read(2 * 1024 * 1024)).split(QLatin1Char('\n'));
        if (lines.isEmpty()) continue;

        const int a = qMax(0, hit.line - 1 - contextLines);
        const int b = qMin(int(lines.size()) - 1, hit.line - 1 + contextLines);
        QString snippet;
        for (int i = a; i <= b; ++i) {
            if (!snippet.isEmpty()) snippet += QLatin1Char('\n');
            snippet += QStringLiteral("%1: %2").arg(i + 1).arg(lines.at(i));
        }
        refs << QStringLiteral("=== %1:%2-%3 (matched OCR: \"%4\") ===\n%5")
                    .arg(hit.path).arg(a + 1).arg(b + 1).arg(hit.phrase, snippet);
        if (refs.size() >= maxRefs) break;
    }

    return refs.join(QStringLiteral("\n\n"));
}

QString ScreenshotCodeLocator::locateFromImages(const QString &repoDir,
                                                const QStringList &imagePaths,
                                                const QString &prompt,
                                                int maxRefs,
                                                int contextLines) {
    if (repoDir.isEmpty() || imagePaths.isEmpty()) return QString();
    QStringList allLines;
    const int limit = qMin(3, int(imagePaths.size()));
    for (int i = 0; i < limit; ++i) {
        allLines.append(recognizeImageText(imagePaths.at(i)));
    }
    return locateCodeRefs(repoDir, allLines, prompt, maxRefs, contextLines);
}

} // namespace AiAgent
