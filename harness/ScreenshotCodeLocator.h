#pragma once

#include <QString>
#include <QStringList>

namespace AiAgent {

// Extracts visible text from UI screenshots (macOS Vision framework natively; optional
// `tesseract` CLI fallback elsewhere) and matches distinctive phrases against the git
// repository so the AI receives the exact relevant code excerpts alongside the image.
// Measured with agy on real Pluminate screenshots: -43% total tokens and 1.5x faster.
class ScreenshotCodeLocator {
public:
    // Recognizes text lines in `imagePath` using native OS OCR (macOS Vision) or tesseract.
    static QStringList recognizeImageText(const QString &imagePath);

    // Scores `ocrLines` against `prompt` and `git grep -n -F` hits in `repoDir`, returning
    // numbered code excerpts around the best matching lines. Returns empty if no strong match.
    static QString locateCodeRefs(const QString &repoDir,
                                  const QStringList &ocrLines,
                                  const QString &prompt,
                                  int maxRefs = 2,
                                  int contextLines = 18);

    // Convenience: OCRs up to 3 images and calls locateCodeRefs.
    static QString locateFromImages(const QString &repoDir,
                                    const QStringList &imagePaths,
                                    const QString &prompt,
                                    int maxRefs = 2,
                                    int contextLines = 18);
};

} // namespace AiAgent
