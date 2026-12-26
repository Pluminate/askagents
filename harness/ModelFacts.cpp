#include "ModelFacts.h"
#include "../AiMockBackend.h"
#include "../AiRunner.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStringList>
#include <QThread>

#include <optional>

namespace AiAgent {

namespace {

QString xdgDir(const char *variable, const QString &fallback) {
    const QString set = qEnvironmentVariable(variable);
    return set.isEmpty() ? QDir::home().filePath(fallback) : set;
}

QByteArray contents(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

bool takesImages(const QJsonArray &modalities) { return modalities.contains(QStringLiteral("image")); }

// The list OpenCode 1 kept, and 2 has left behind: it may be months old. It is megabytes long, so
// what it says is kept until the file changes.
struct Facts {
    bool seesImages = false;
    QStringList efforts;
};

std::optional<Facts> listedInOpenCodeFile(const QString &model) {
    static QString readFrom;
    static QDateTime readAt;
    static QHash<QString, Facts> known;
    const QString path = QDir(xdgDir("XDG_CACHE_HOME", QStringLiteral(".cache"))).filePath(QStringLiteral("opencode/models.json"));
    const QDateTime changed = QFileInfo(path).lastModified();
    if (path != readFrom || changed != readAt) {
        known.clear();
        const QJsonObject providers = QJsonDocument::fromJson(contents(path)).object();
        for (auto p = providers.begin(); p != providers.end(); ++p) {
            const QJsonObject models = p.value().toObject().value(QStringLiteral("models")).toObject();
            for (auto m = models.begin(); m != models.end(); ++m) {
                const QJsonObject model = m.value().toObject();
                Facts facts;
                facts.seesImages = takesImages(model.value(QStringLiteral("modalities")).toObject().value(QStringLiteral("input")).toArray());
                for (const QJsonValue &option : model.value(QStringLiteral("reasoning_options")).toArray()) {
                    if (option.toObject().value(QStringLiteral("type")).toString() != QLatin1String("effort")) continue;
                    facts.efforts = option.toObject().value(QStringLiteral("values")).toVariant().toStringList();
                }
                known.insert(p.key() + QLatin1Char('/') + m.key(), facts);
            }
        }
        readFrom = path;
        readAt = changed;
    }
    const auto found = known.constFind(model);
    return found == known.cend() ? std::nullopt : std::optional<Facts>(*found);
}

// OpenCode 2 answers for itself, and exactly. Asked at most every ten minutes, as it takes a moment.
std::optional<Facts> listedByOpenCode(const QString &model) {
    static QHash<QString, Facts> known;
    static QElapsedTimer age;
    static constexpr int freshMs = 10 * 60 * 1000, retryMs = 30 * 1000;
    if (!AiMockBackend::enabled() && (!age.isValid() || age.elapsed() > (known.isEmpty() ? retryMs : freshMs))) {
        for (int attempt = 0; attempt < 2; ++attempt) { // right after it starts, its list is still empty
            const QString command = QStringLiteral("opencode api get /api/model");
            QProcess ask;
            if (!QStandardPaths::findExecutable(QStringLiteral("opencode")).isEmpty()) ask.startCommand(command);
#ifndef Q_OS_WIN
            else ask.start(AiRunner::resolveLoginShell(), {QStringLiteral("-lc"), command});
#endif
            if (!ask.waitForFinished(4000)) {
                ask.kill();
                ask.waitForFinished(500);
                break;
            }
            const QJsonArray models = QJsonDocument::fromJson(ask.readAllStandardOutput()).object().value(QStringLiteral("data")).toArray();
            if (ask.exitCode() != 0) break;
            if (models.isEmpty()) {
                QThread::msleep(300);
                continue;
            }
            known.clear();
            for (const QJsonValue &v : models) {
                const QJsonObject m = v.toObject();
                Facts facts;
                facts.seesImages = takesImages(m.value(QStringLiteral("capabilities")).toObject().value(QStringLiteral("input")).toArray());
                for (const QJsonValue &variant : m.value(QStringLiteral("variants")).toArray()) {
                    facts.efforts << variant.toObject().value(QStringLiteral("id")).toString();
                }
                known.insert(m.value(QStringLiteral("providerID")).toString() + QLatin1Char('/') + m.value(QStringLiteral("id")).toString(), facts);
            }
            break;
        }
        age.start();
    }
    if (const auto found = known.constFind(model); found != known.cend()) return *found;
    if (const auto facts = listedInOpenCodeFile(model)) return facts;
    static const QString free = QStringLiteral("-free"); // newer than the file, but of a model that is in it
    return model.endsWith(free) ? listedInOpenCodeFile(model.chopped(free.size())) : std::nullopt;
}

QString openCodeDefaultModel() {
    const QDir dir(QDir(xdgDir("XDG_CONFIG_HOME", QStringLiteral(".config"))).filePath(QStringLiteral("opencode")));
    // Looked for as text: the file may have comments.
    static const QRegularExpression model(QStringLiteral(R"re(^\s*"model"\s*:\s*"([^"]+)")re"), QRegularExpression::MultilineOption);
    for (const char *name : {"opencode.jsonc", "opencode.json", "config.json"}) {
        const auto m = model.match(QString::fromUtf8(contents(dir.filePath(QLatin1String(name)))));
        if (m.hasMatch()) return m.captured(1);
    }
    return {};
}

bool codexSees(QString model) {
    const QDir dir(xdgDir("CODEX_HOME", QStringLiteral(".codex")));
    if (model.isEmpty()) {
        static const QRegularExpression chosen(QStringLiteral(R"re(^model\s*=\s*"([^"]+)")re"), QRegularExpression::MultilineOption);
        model = chosen.match(QString::fromUtf8(contents(dir.filePath(QStringLiteral("config.toml"))))).captured(1);
    }
    const QJsonArray models = QJsonDocument::fromJson(contents(dir.filePath(QStringLiteral("models_cache.json"))))
                                  .object().value(QStringLiteral("models")).toArray();
    for (const QJsonValue &v : models) {
        const QJsonObject m = v.toObject();
        if (m.value(QStringLiteral("slug")).toString() != model || !m.contains(QStringLiteral("input_modalities"))) continue;
        return takesImages(m.value(QStringLiteral("input_modalities")).toArray());
    }
    return !model.contains(QLatin1String("spark")); // the one text-only line
}

} // namespace

bool modelSeesImages(CliAgent cli, const QString &model) {
    switch (cli) {
    case CliAgent::Claude: return true;
    case CliAgent::Agy: return !model.contains(QLatin1String("gpt-oss")); // its Gemini and Claude models all do
    case CliAgent::Codex: return codexSees(model);
    case CliAgent::OpenCode: break;
    }
    const QString id = (model.isEmpty() ? openCodeDefaultModel() : model).section(QLatin1Char('#'), 0, 0); // "#high" is the effort
    const auto facts = listedByOpenCode(id);
    return facts && facts->seesImages;
}

bool openCodeTakesEffort(const QString &model, ReasoningEffort effort, bool ifUnknown) {
    const auto facts = listedByOpenCode(model);
    return facts ? facts->efforts.contains(reasoningEffortString(effort)) : ifUnknown;
}

} // namespace AiAgent
