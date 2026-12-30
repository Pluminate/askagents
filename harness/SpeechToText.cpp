#include "SpeechToText.h"

#include "AiDataPaths.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>

namespace AiAgent {

namespace {

const char kModelEnv[] = "PL_AI_WHISPER_MODEL";
const char kModelUrl[] = "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-base.bin";
constexpr qint64 kModelSize = 147951465;
const char kModelSha256[] = "60ed5bc3dd14eea856493d334349b405782ddcaf0028d4b5df4088345fba2efe";

// Drops whisper's non-speech markers. Other brackets are kept, they can be
// dictation ("call main(argc)"). Empty when nothing was said.
QString cleanTranscript(QString text) {
    static const QRegularExpression markers(
        QStringLiteral("(?<!\\w)[\\[(]\\s*(?:blank[_ ]audio|silence|music(?: playing)?|applause|"
                       "laughter|laughs|(?:background )?noise|sound|inaudible|(?:keyboard )?clicking|"
                       "typing|coughs|coughing|sighs|breathing)\\s*[\\])]"),
        QRegularExpression::CaseInsensitiveOption);
    // Any annotation, used only to spot output that consists of nothing else.
    static const QRegularExpression annotations(
        QStringLiteral("\\[[^\\]]*\\]|\\([^)]*\\)|\\*[^*]*\\*"));
    static const QRegularExpression words(QStringLiteral("[\\p{L}\\p{N}]"));

    text.remove(markers);
    if (!QString(text).remove(annotations).contains(words)) return {};
    return text.simplified();
}

// Empty when macOS can do the transcribing, else why not. Never prompts.
QString nativeProblem(const QString &helper) {
    QProcess process;
    process.setStandardInputFile(QProcess::nullDevice());
    process.start(helper, {QStringLiteral("check")});
    if (!process.waitForFinished(5000) || process.exitStatus() != QProcess::NormalExit)
        return QStringLiteral("macOS speech recognition did not answer: %1").arg(process.errorString());
    if (process.exitCode() == 0) return {};
    return QString::fromUtf8(process.readAllStandardError()).trimmed();
}

// Naming a whisper model asks for whisper.
bool wantsWhisper() { return !qEnvironmentVariableIsEmpty(kModelEnv); }

} // namespace

SpeechToText::SpeechToText(QObject *parent) : QObject(parent) {}

SpeechToText::~SpeechToText() { cancel(); }

QString SpeechToText::nativeHelper() {
    QString helper = qEnvironmentVariable("PL_AI_SPEECH_HELPER");
    if (helper == QLatin1String("off")) return {};
#ifdef Q_OS_MACOS
    // Beside the program itself, not beside a link to it.
    if (helper.isEmpty()) {
        const QString program = QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath();
        helper = QFileInfo(program).dir().filePath(QStringLiteral("pluminate-voice"));
    }
#endif
    return QFileInfo(helper).isExecutable() ? helper : QString();
}

QString SpeechToText::findTool() {
    const QString name = QStringLiteral("whisper-cli");
    // The one the installer put beside this program comes first.
    const QString program = QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath();
    QString tool = QStandardPaths::findExecutable(name, {QFileInfo(program).dir().filePath(QStringLiteral("whisper"))});
    if (tool.isEmpty()) tool = QStandardPaths::findExecutable(name);
#ifndef Q_OS_WIN
    // An app started from the desktop gets a short PATH without Homebrew.
    if (tool.isEmpty())
        tool = QStandardPaths::findExecutable(
            name, {QStringLiteral("/opt/homebrew/bin"), QStringLiteral("/usr/local/bin")});
#endif
    return tool;
}

QString SpeechToText::modelPath() {
    const QString override = qEnvironmentVariable(kModelEnv);
    if (!override.isEmpty()) return override;
    return QDir(AiDataPaths::rootDir()).filePath(QStringLiteral("models/ggml-base.bin"));
}

QString SpeechToText::setupProblem() {
    QString native;
    if (const QString helper = nativeHelper(); !helper.isEmpty() && !wantsWhisper()) {
        native = nativeProblem(helper);
        if (native.isEmpty()) return {};
    }
    QStringList problems;
    if (findTool().isEmpty()) {
        problems << QStringLiteral(
            "whisper-cli (from whisper.cpp) was not found on PATH.\n"
            "  macOS:   brew install whisper.cpp\n"
            "  Linux:   download whisper-bin-ubuntu-x64.tar.gz (or -arm64) from\n"
            "           https://github.com/ggml-org/whisper.cpp/releases (the files are on the\n"
            "           releases tagged b...) and add the extracted folder to PATH, or build\n"
            "           it from a clone of that repository:\n"
            "           cmake -B build && cmake --build build -j --config Release\n"
            "           (whisper-cli is then in build/bin)\n"
            "  Windows: download whisper-bin-x64.zip from the same page (a release tagged\n"
            "           b...), unzip it and add the folder containing whisper-cli.exe to PATH");
    }

    const QFileInfo model(modelPath());
    if (!model.isFile() || !model.isReadable() || model.size() == 0) {
        const QString path = QDir::toNativeSeparators(model.absoluteFilePath());
        if (!qEnvironmentVariableIsEmpty(kModelEnv)) {
            problems << QStringLiteral("%1 points to %2, which is not a readable model file. "
                                       "Fix or unset it (macOS, Linux and Windows).")
                            .arg(QLatin1String(kModelEnv), path);
        } else {
            problems << QStringLiteral("The speech model is missing: %1\n"
                                       "  macOS, Linux and Windows: use the model download (about 148 MB), "
                                       "or save\n  %2\n  to that path.")
                            .arg(path, QLatin1String(kModelUrl));
        }
    }
    // whisper.cpp does as well, so a set-up one is no problem.
    if (problems.isEmpty()) return {};
    if (!native.isEmpty()) problems.prepend(native + QStringLiteral("\nOr use whisper.cpp instead:"));
    return problems.join(QStringLiteral("\n\n"));
}

void SpeechToText::transcribe(const QString &wavPath) {
    if (busy()) {
        if (wavPath != m_wavPath) QFile::remove(wavPath);
        emit failed(QStringLiteral("Voice input is busy."));
        return;
    }
    const QString problem = setupProblem();
    if (!problem.isEmpty()) {
        QFile::remove(wavPath);
        emit failed(problem);
        return;
    }

    const QString helper = nativeHelper();
    const bool native = !helper.isEmpty() && !wantsWhisper() && nativeProblem(helper).isEmpty();
    m_wavPath = wavPath;
    m_process = new QProcess(this);
    m_process->setStandardInputFile(QProcess::nullDevice());
    connect(m_process, &QProcess::finished, this, &SpeechToText::finishTranscription);
    // finished is not emitted when the program never starts.
    connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) finishTranscription();
    });
    if (native) {
        m_process->start(helper, {QStringLiteral("transcribe"), wavPath});
        return;
    }
    // -nt no timestamps, -np nothing but the transcript on stdout; the default language is English.
    m_process->start(findTool(), {QStringLiteral("-m"), modelPath(),
                                  QStringLiteral("-l"), QStringLiteral("auto"),
                                  QStringLiteral("-nt"), QStringLiteral("-np"),
                                  QStringLiteral("-f"), wavPath});
}

void SpeechToText::finishTranscription() {
    QProcess *process = m_process;
    if (!process) return;
    m_process = nullptr;
    process->disconnect(this);
    process->deleteLater();
    QFile::remove(m_wavPath);
    m_wavPath.clear();

    const QString errors = QString::fromUtf8(process->readAllStandardError()).trimmed();
    const QString tool = QFileInfo(process->program()).completeBaseName();
    const bool started = process->error() != QProcess::FailedToStart;
    const bool ok = started && process->exitStatus() == QProcess::NormalExit && process->exitCode() == 0;
    const QString text = ok ? cleanTranscript(QString::fromUtf8(process->readAllStandardOutput())) : QString();

    // Older whisper-cli versions exit with 0 when they cannot read the audio.
    if (!ok || (text.isEmpty() && errors.contains(QLatin1String("failed to read audio")))) {
        QString detail = process->errorString();
        if (started && !errors.isEmpty()) {
            // A summary line follows the read error, so look for the cause first.
            const QStringList lines = errors.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
            const QStringList audio = lines.filter(QStringLiteral("failed to read audio"));
            detail = (audio.isEmpty() ? lines.last() : audio.first()).trimmed();
        }
        emit failed(QStringLiteral("%1 failed: %2").arg(tool, detail));
    } else if (text.isEmpty()) {
        emit failed(QStringLiteral("No speech heard."));
    } else {
        emit done(text);
    }
}

void SpeechToText::downloadModel() {
    if (busy()) {
        emit failed(QStringLiteral("Voice input is busy."));
        return;
    }
    // The override may name another model; don't put the base model in its place.
    if (!qEnvironmentVariableIsEmpty(kModelEnv)) {
        emit failed(QStringLiteral("%1 is set. Point it at an existing model, or unset it to "
                                   "download the default one.").arg(QLatin1String(kModelEnv)));
        return;
    }

    // QSaveFile writes to a temporary file and renames it on commit().
    const QString path = modelPath();
    QDir().mkpath(QFileInfo(path).absolutePath());
    m_file = new QSaveFile(path, this);
    if (!m_file->open(QIODevice::WriteOnly)) {
        const QString message = QStringLiteral("Cannot write %1: %2").arg(path, m_file->errorString());
        stopDownload();
        emit failed(message);
        return;
    }
    m_hash.reset();
    m_written = 0;

    if (!m_net) m_net = new QNetworkAccessManager(this);
    QNetworkRequest request{QUrl(QLatin1String(kModelUrl))};
    request.setTransferTimeout(60000); // without any data, not for the whole download
    m_reply = m_net->get(request);
    connect(m_reply, &QNetworkReply::readyRead, this, [this] {
        if (saveDownloadedData()) return;
        const QString message = QStringLiteral("Cannot save the model: %1").arg(m_file->errorString());
        stopDownload();
        emit failed(message);
    });
    connect(m_reply, &QNetworkReply::downloadProgress, this, &SpeechToText::downloadProgress);
    connect(m_reply, &QNetworkReply::finished, this, &SpeechToText::finishDownload);
}

bool SpeechToText::saveDownloadedData() {
    // Leave error pages out of the file; finishDownload() reports them.
    if (m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) return true;
    const QByteArray data = m_reply->readAll();
    if (m_file->write(data) != data.size()) return false;
    m_hash.addData(data);
    m_written += data.size();
    return true;
}

void SpeechToText::finishDownload() {
    QString problem;
    if (m_reply->error() != QNetworkReply::NoError)
        problem = m_reply->errorString();
    else if (!saveDownloadedData())
        problem = m_file->errorString();
    else if (m_written != kModelSize || m_hash.result().toHex() != kModelSha256)
        problem = QStringLiteral("the file is incomplete or not the expected model");
    else if (!m_file->commit())
        problem = m_file->errorString();

    stopDownload();
    if (problem.isEmpty()) emit downloaded();
    else emit failed(QStringLiteral("Model download failed: %1").arg(problem));
}

// Releases the download. An uncommitted file is discarded with its QSaveFile.
void SpeechToText::stopDownload() {
    if (m_reply) {
        m_reply->disconnect(this); // abort() emits finished
        m_reply->abort();
        m_reply->deleteLater();
        m_reply = nullptr;
    }
    delete m_file;
    m_file = nullptr;
}

void SpeechToText::cancel() {
    if (m_process) {
        m_process->disconnect(this);
        m_process->kill();
        // Windows cannot delete the WAV while the process has it open.
        m_process->waitForFinished(2000);
        m_process->deleteLater();
        m_process = nullptr;
        QFile::remove(m_wavPath);
        m_wavPath.clear();
    }
    stopDownload();
}

} // namespace AiAgent
