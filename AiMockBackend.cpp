#include "AiMockBackend.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

namespace AiAgent::AiMockBackend {
namespace {

QList<Step> failure(const QString &message) {
    Step step;
    step.event.type = AiEventType::Result;
    step.event.isError = true;
    step.event.text = QStringLiteral("PL_AI_MOCK: ") + message;
    return {step};
}

bool matches(const QJsonObject &fixture, const QString &prompt) {
    if (fixture.contains("match")) return prompt.contains(fixture.value("match").toString());
    if (fixture.contains("regex"))
        return QRegularExpression(fixture.value("regex").toString()).match(prompt).hasMatch();
    return true;
}

QList<Step> parseSteps(const QJsonArray &array) {
    QList<Step> steps;
    QString reply;
    QString errorText;
    for (const QJsonValue &value : array) {
        const QJsonObject o = value.toObject();
        Step step;
        step.delayMs = o.value("delayMs").toInt();
        AiEvent &ev = step.event;
        if (o.contains("text")) {
            ev.type = AiEventType::Text;
            ev.text = o.value("text").toString();
            reply += ev.text;
        } else if (o.contains("reasoning")) {
            ev.type = AiEventType::Reasoning;
            ev.text = o.value("reasoning").toString();
        } else if (o.contains("tool")) {
            ev.type = AiEventType::ToolUse;
            ev.tool = o.value("tool").toString();
            ev.detail = o.value("detail").toString();
            ev.display = o.value("display").toString();
        } else if (o.contains("write")) {
            step.writePath = o.value("write").toString();
            step.writeContent = o.value("content").toString();
        } else if (o.contains("rateLimit")) {
            ev.type = AiEventType::RateLimited;
            ev.detail = o.value("rateLimit").toString();
            const int resetsInMs = o.value("resetsInMs").toInt(60000);
            ev.resetsAt = QDateTime::currentMSecsSinceEpoch() + resetsInMs;
            errorText = ev.detail;
        } else if (o.contains("error")) {
            errorText = o.value("error").toString();
        }
        steps.append(step);
        if (o.contains("error")) break;
    }

    Step result;
    result.event.type = AiEventType::Result;
    result.event.isError = !errorText.isEmpty();
    result.event.text = errorText.isEmpty() ? reply : errorText;
    steps.append(result);
    return steps;
}

} // namespace

QList<Step> scriptFor(const QString &prompt) {
    const QDir dir(qEnvironmentVariable("PL_AI_MOCK"));
    const QStringList files = dir.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name);
    for (const QString &name : files) {
        QFile file(dir.filePath(name));
        if (!file.open(QIODevice::ReadOnly)) return failure(QStringLiteral("cannot read ") + name);
        QJsonParseError error{};
        const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &error);
        if (!doc.isObject()) return failure(name + QStringLiteral(": ") + error.errorString());
        for (const QJsonValue &value : doc.object().value("fixtures").toArray()) {
            const QJsonObject fixture = value.toObject();
            if (matches(fixture, prompt)) return parseSteps(fixture.value("steps").toArray());
        }
    }
    return failure(QStringLiteral("no fixture in '%1' matches this prompt").arg(dir.path()));
}

bool writeFile(const Step &step, const QString &cwd, QString *error) {
    const QString root = QDir::cleanPath(QDir(cwd).absolutePath());
    const QString path = QDir::cleanPath(QDir(root).absoluteFilePath(step.writePath));
    if (cwd.isEmpty() || QDir::isAbsolutePath(step.writePath) || !path.startsWith(root + QLatin1Char('/'))) {
        *error = QStringLiteral("PL_AI_MOCK: refusing to write outside the project: ") + step.writePath;
        return false;
    }
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || file.write(step.writeContent.toUtf8()) < 0) {
        *error = QStringLiteral("PL_AI_MOCK: cannot write ") + step.writePath;
        return false;
    }
    return true;
}

} // namespace AiAgent::AiMockBackend
