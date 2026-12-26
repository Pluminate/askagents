#pragma once

#include <QString>
#include <QStringList>

namespace AiAgent {

// Images attached to a prompt, and what a model that cannot look at them gets instead.

bool isImageFile(const QString &path);

// The part of a prompt that names its images, one "- `path` (size)" line each.
QString imageBlock(const QStringList &lines);
QStringList imagesIn(const QString &prompt);

// The same prompt for a model that cannot see: the text in the images, recognized on this computer,
// in place of the images. `summary` gets a line per image saying what was found.
QString withImagesRead(const QString &prompt, QStringList *summary = nullptr);

} // namespace AiAgent
