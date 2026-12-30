#include "VoiceRecorder.h"

#include "SpeechToText.h"

#include <QCoreApplication>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QTimer>

namespace AiAgent {

namespace {

constexpr int kSampleRate = 16000;
constexpr int kBytesPerSample = 2; // mono, 16 bits
constexpr int kMaxSeconds = 5 * 60;
constexpr qsizetype kMaxBytes = qsizetype(kSampleRate) * kBytesPerSample * kMaxSeconds;

// The program that only records, beside this one. Transcribing is another matter: see nativeHelper().
QString recorderHelper() {
#ifdef Q_OS_WIN
    if (qEnvironmentVariable("PL_AI_SPEECH_HELPER") == QLatin1String("off")) return {};
    const QString helper = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("pluminate-voice.exe"));
    return QFileInfo(helper).isExecutable() ? helper : QString();
#else
    return {};
#endif
}

QStringList recordArguments(const QString &tool) {
    if (tool == SpeechToText::nativeHelper() || (!tool.isEmpty() && tool == recorderHelper()))
        return {QStringLiteral("record")};
    const QString rate = QString::number(kSampleRate);
    if (QFileInfo(tool).completeBaseName() == QLatin1String("arecord")) {
        return {QStringLiteral("-q"), QStringLiteral("-t"), QStringLiteral("raw"), QStringLiteral("-f"),
                QStringLiteral("S16_LE"), QStringLiteral("-r"), rate, QStringLiteral("-c"), QStringLiteral("1")};
    }
    // -D: without dither, a blocked microphone stays all zeros and can be told apart from a quiet one.
    QStringList arguments{QStringLiteral("-q"), QStringLiteral("-D")};
#ifdef Q_OS_WIN
    arguments << QStringLiteral("-t") << QStringLiteral("waveaudio") << QStringLiteral("default");
#else
    arguments << QStringLiteral("-d");
#endif
    // These describe the output, so SoX converts from whatever the device delivers.
    arguments << QStringLiteral("-t") << QStringLiteral("raw") << QStringLiteral("-r") << rate
              << QStringLiteral("-c") << QStringLiteral("1") << QStringLiteral("-b") << QStringLiteral("16")
              << QStringLiteral("-e") << QStringLiteral("signed-integer") << QStringLiteral("-L")
              << QStringLiteral("-");
    return arguments;
}

QString installHint() {
#if defined(Q_OS_MACOS)
    return QStringLiteral("Install SoX with: brew install sox");
#elif defined(Q_OS_WIN)
    return QStringLiteral("Install SoX from https://sox.sourceforge.net/ and add its folder to PATH.");
#else
    return QStringLiteral("Install SoX (Debian and Ubuntu: sudo apt install sox libsox-fmt-all) "
                          "or arecord (the alsa-utils package).");
#endif
}

QString microphoneHint() {
#if defined(Q_OS_MACOS)
    return QStringLiteral("Allow your terminal app in System Settings > Privacy & Security > Microphone, "
                          "then restart it.");
#elif defined(Q_OS_WIN)
    return QStringLiteral("Check that Settings > Privacy & security > Microphone lets desktop apps use it.");
#else
    return QStringLiteral("Check that the default input device is the right one, is not muted and may be used "
                          "from this terminal.");
#endif
}

QString withToolOutput(const QString &message, const QByteArray &errors) {
    const QString output = QString::fromLocal8Bit(errors).trimmed();
    return output.isEmpty() ? message : message + QLatin1Char('\n') + output;
}

// The path of a new WAV file holding `audio`, or an empty string with the reason in `error`.
QString writeWav(const QByteArray &audio, QString *error) {
    QByteArray header;
    QDataStream out(&header, QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::LittleEndian);
    const quint32 size = quint32(audio.size());
    out.writeRawData("RIFF", 4);
    out << quint32(36 + size);
    out.writeRawData("WAVEfmt ", 8);
    out << quint32(16) << quint16(1) /* PCM */ << quint16(1) /* channel */ << quint32(kSampleRate)
        << quint32(kSampleRate * kBytesPerSample) << quint16(kBytesPerSample) << quint16(8 * kBytesPerSample);
    out.writeRawData("data", 4);
    out << size;

    // Local, so the file is really closed on return: QTemporaryFile::close() keeps it open.
    QTemporaryFile file(QDir::temp().filePath(QStringLiteral("pluminate-voice-XXXXXX.wav")));
    if (!file.open() || file.write(header) != header.size() || file.write(audio) != audio.size() || !file.flush()) {
        *error = QStringLiteral("Could not save the recording: %1").arg(file.errorString());
        return {};
    }
    file.setAutoRemove(false);
    return file.fileName();
}

} // namespace

VoiceRecorder::VoiceRecorder(QObject *parent) : QObject(parent), m_limit(new QTimer(this)) {
    // By time as well as by size, for a device that delivers nothing.
    m_limit->setSingleShot(true);
    m_limit->setInterval(kMaxSeconds * 1000);
    connect(m_limit, &QTimer::timeout, this, &VoiceRecorder::stop);
}

VoiceRecorder::~VoiceRecorder() {
    cancel();
}

QString VoiceRecorder::findTool() {
    if (const QString helper = SpeechToText::nativeHelper(); !helper.isEmpty()) return helper;
    if (const QString helper = recorderHelper(); !helper.isEmpty()) return helper;
    QString tool = QStandardPaths::findExecutable(QStringLiteral("sox"));
#ifdef Q_OS_LINUX
    if (tool.isEmpty()) tool = QStandardPaths::findExecutable(QStringLiteral("arecord"));
#endif
#ifndef Q_OS_WIN
    // An app started from the desktop gets a short PATH without Homebrew.
    if (tool.isEmpty())
        tool = QStandardPaths::findExecutable(
            QStringLiteral("sox"), {QStringLiteral("/opt/homebrew/bin"), QStringLiteral("/usr/local/bin")});
#endif
    return tool;
}

bool VoiceRecorder::start(QString *error) {
    const auto refuse = [error](const QString &reason) {
        if (error) *error = reason;
        return false;
    };
    if (isRecording()) return refuse(QStringLiteral("A recording is already running."));
    const QString tool = findTool();
    if (tool.isEmpty()) return refuse(QStringLiteral("No recording tool was found. %1").arg(installHint()));
    removeFile();

    auto *process = new QProcess(this);
    process->setStandardInputFile(QProcess::nullDevice()); // the terminal stays with the caller
    process->start(tool, recordArguments(tool));
    if (!process->waitForStarted(3000)) {
        const QString reason = QStringLiteral("Could not start %1: %2").arg(tool, process->errorString());
        delete process;
        return refuse(reason);
    }
    m_process = process;
    connect(process, &QProcess::readyReadStandardOutput, this, &VoiceRecorder::readAudio);
    connect(process, &QProcess::readyReadStandardError, this, &VoiceRecorder::readErrors);
    connect(process, &QProcess::finished, this, &VoiceRecorder::processEnded);
    m_limit->start();
    return true;
}

void VoiceRecorder::stop() {
    if (!m_process || m_stopping) return;
    m_stopping = true;
    m_limit->stop();
#ifdef Q_OS_WIN
    m_process->kill(); // terminate() does not reach a console program on Windows
#else
    // Asked first, so the tool can write out the last words it has buffered.
    m_process->terminate();
    QTimer::singleShot(1000, m_process, &QProcess::kill);
#endif
}

void VoiceRecorder::cancel() {
    if (m_process) {
        QProcess *process = m_process;
        release(); // first, so nothing is reported while the process goes down
        process->kill();
        process->waitForFinished(3000);
    }
    removeFile();
}

bool VoiceRecorder::isRecording() const {
    return m_process != nullptr;
}

void VoiceRecorder::readAudio() {
    m_audio += m_process->readAllStandardOutput();
    if (m_audio.size() >= kMaxBytes) {
        m_audio.truncate(kMaxBytes);
        stop();
    }
}

void VoiceRecorder::readErrors() {
    // Only the end is kept: a tool can warn for as long as it records.
    m_errors = (m_errors + m_process->readAllStandardError()).right(2000);
}

void VoiceRecorder::processEnded(int exitCode) {
    readAudio();
    readErrors();
    const bool asked = m_stopping;
    const QByteArray errors = m_errors;
    QByteArray audio = m_audio;
    const QString tool = QFileInfo(m_process->program()).completeBaseName();
    release(); // before any signal, so a slot may start the next recording

    if (!asked) {
        emit failed(withToolOutput(
            QStringLiteral("Recording failed: %1 stopped with exit code %2.").arg(tool).arg(exitCode), errors));
        return;
    }
    audio.truncate(audio.size() - audio.size() % kBytesPerSample);
    if (audio.isEmpty() || audio.count('\0') == audio.size()) {
        const QString what = audio.isEmpty()
            ? QStringLiteral("No audio was recorded. If you stopped right away, try again and speak a little "
                             "longer. Otherwise: ")
            : QStringLiteral("The recording is completely silent. ");
        emit failed(withToolOutput(what + microphoneHint(), errors));
        return;
    }
    QString error;
    // A copy is sent: a slot that starts again or cancels clears m_wavPath.
    const QString wavPath = writeWav(audio, &error);
    m_wavPath = wavPath;
    if (wavPath.isEmpty()) emit failed(error);
    else emit finished(wavPath);
}

void VoiceRecorder::release() {
    m_limit->stop();
    m_process->disconnect(this);
    // Not deleted here: this can run inside one of the process's own signals.
    m_process->setParent(nullptr);
    m_process->deleteLater();
    m_process = nullptr;
    m_audio.clear();
    m_errors.clear();
    m_stopping = false;
}

void VoiceRecorder::removeFile() {
    if (!m_wavPath.isEmpty()) QFile::remove(m_wavPath);
    m_wavPath.clear();
}

} // namespace AiAgent
