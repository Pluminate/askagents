#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>

class QProcess;
class QTimer;

namespace AiAgent {

// Records the default microphone into a 16 kHz mono 16-bit WAV file, using pluminate-voice on macOS,
// else SoX (or arecord on Linux).
// Needs a running event loop. After a successful start(), one of finished() or failed() follows,
// unless cancel() is called first.
//
// The WAV file belongs to the recorder: it is deleted by the next start(), by cancel() and by the
// destructor, so keep the recorder alive and idle until the file has been read.
class VoiceRecorder : public QObject {
    Q_OBJECT

public:
    explicit VoiceRecorder(QObject *parent = nullptr);
    ~VoiceRecorder() override;

    // The program that would record, or an empty string if none is installed.
    static QString findTool();

    // False, with the reason in `error`, if recording could not start. failed() is not emitted then.
    bool start(QString *error);
    // Ends the recording. finished() or failed() comes later, from the event loop.
    void stop();
    // Ends the recording without a signal and deletes the file.
    void cancel();
    // True from start() until finished(), failed() or cancel(), so also just after stop().
    bool isRecording() const;

signals:
    void finished(const QString &wavPath);
    void failed(const QString &message);

private:
    void readAudio();
    void readErrors();
    void processEnded(int exitCode);
    void release();
    void removeFile();

    QProcess *m_process = nullptr;
    QTimer *m_limit = nullptr;
    QByteArray m_audio;
    QByteArray m_errors;
    QString m_wavPath;
    bool m_stopping = false;
};

} // namespace AiAgent
