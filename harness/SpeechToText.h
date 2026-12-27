#pragma once

#include <QCryptographicHash>
#include <QObject>
#include <QString>

class QNetworkAccessManager;
class QNetworkReply;
class QProcess;
class QSaveFile;

namespace AiAgent {

// Local speech to text: macOS's own recognition through pluminate-voice, else
// whisper.cpp's whisper-cli. Audio never leaves the machine; its only network access is downloadModel(), when it is called.
//
// One job (transcription or download) runs at a time. Failures found before a
// job starts are emitted synchronously, so connect before calling.
class SpeechToText : public QObject {
    Q_OBJECT
public:
    explicit SpeechToText(QObject *parent = nullptr);
    ~SpeechToText() override;

    // The macOS helper, empty where there is none. PL_AI_SPEECH_HELPER names another, or "off".
    static QString nativeHelper();
    // Full path of whisper-cli, empty when it is not installed.
    static QString findTool();
    // PL_AI_WHISPER_MODEL, else models/ggml-base.bin in the AI data directory.
    static QString modelPath();
    // Empty when transcribe() can run, otherwise what is missing and how to get it.
    static QString setupProblem();

    // Takes ownership of the WAV: it is deleted however this ends.
    void transcribe(const QString &wavPath);
    // Fetches the multilingual base model (about 148 MB) to the default path.
    void downloadModel();
    // Stops the running job without emitting done, failed or downloaded.
    void cancel();
    bool busy() const { return m_process || m_reply; }

signals:
    void done(const QString &text);
    void failed(const QString &message);
    void downloadProgress(qint64 received, qint64 total);
    void downloaded();

private:
    void finishTranscription();
    bool saveDownloadedData();
    void finishDownload();
    void stopDownload();

    QProcess *m_process = nullptr;
    QString m_wavPath;

    QNetworkAccessManager *m_net = nullptr;
    QNetworkReply *m_reply = nullptr;
    QSaveFile *m_file = nullptr;
    QCryptographicHash m_hash{QCryptographicHash::Sha256};
    qint64 m_written = 0;
};

} // namespace AiAgent
