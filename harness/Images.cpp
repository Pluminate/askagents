#include "Images.h"
#include "ScreenshotCodeLocator.h"

#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>

namespace AiAgent {

namespace {

const QRegularExpression &blockPattern() {
    static const QRegularExpression pattern(QStringLiteral("<scoped_images>\\n.*?\\n</scoped_images>"),
                                            QRegularExpression::DotMatchesEverythingOption);
    return pattern;
}

} // namespace

bool isImageFile(const QString &path) {
    static const QSet<QString> suffixes = {
        QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
        QStringLiteral("webp"), QStringLiteral("gif"), QStringLiteral("bmp"),
        QStringLiteral("tif"), QStringLiteral("tiff"), QStringLiteral("heic"),
        QStringLiteral("avif"), QStringLiteral("ico"), QStringLiteral("svg")
    };
    return suffixes.contains(QFileInfo(path).suffix().toLower());
}

QString imageBlock(const QStringList &lines) {
    return QStringLiteral("<scoped_images>\nThe user attached these images. Inspect each once with your image/vision or file-reading capability; do not re-read the same image unless a new crop or detail is needed:\n%1\n</scoped_images>")
        .arg(lines.join(QLatin1Char('\n')));
}

QStringList imagesIn(const QString &prompt) {
    static const QRegularExpression line(QStringLiteral("^- `(.+)` \\([^)]*\\)$"), QRegularExpression::MultilineOption);
    QStringList paths;
    for (auto block = blockPattern().globalMatch(prompt); block.hasNext();) {
        for (auto it = line.globalMatch(block.next().captured()); it.hasNext();) paths << it.next().captured(1);
    }
    return paths;
}

QString withImagesRead(const QString &prompt, QStringList *summary) {
    const QStringList paths = imagesIn(prompt);
    if (paths.isEmpty()) return prompt;
    QStringList sections;
    for (const QString &path : paths) {
        const QString name = QFileInfo(path).fileName();
        const QStringList lines = ScreenshotCodeLocator::recognizeImageText(path);
        sections << QStringLiteral("=== %1 ===\n%2").arg(name, lines.isEmpty() ? QStringLiteral("(no text was found in this image)")
                                                                              : lines.join(QLatin1Char('\n')));
        if (summary) {
            *summary << (lines.isEmpty() ? QStringLiteral("%1: no text found, so the agent knows nothing about it").arg(name)
                                         : QStringLiteral("%1: %2 of text").arg(name, lines.size() == 1 ? QStringLiteral("1 line") : QStringLiteral("%1 lines").arg(lines.size())));
        }
    }
    const QString read = QStringLiteral(
        "<screenshot_ocr_text>\nThe user attached images, which you cannot see. This is the text in them, recognized locally. "
        "Do not try to open or convert the images; if the answer depends on how they look, say so:\n%1\n</screenshot_ocr_text>")
        .arg(sections.join(QStringLiteral("\n\n")));
    // Spliced by position: the recognized text may hold anything, even a block of its own.
    QString result;
    qsizetype at = 0;
    for (auto it = blockPattern().globalMatch(prompt); it.hasNext();) {
        const auto m = it.next();
        result += prompt.mid(at, m.capturedStart() - at) + (at == 0 ? read : QString());
        at = m.capturedEnd();
    }
    result += prompt.mid(at);
    return result;
}

} // namespace AiAgent
