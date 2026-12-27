// Voice input against shell-script fakes of sox, arecord and whisper-cli on a temporary PATH:
// no microphone, speech model or network is used.
#include <QtTest>

#include "SpeechToText.h"
#include "VoiceRecorder.h"

#include <memory>

#ifndef Q_OS_WIN
#include <csignal>
#endif

using namespace AiAgent;

#ifdef Q_OS_WIN
#define NEEDS_SHELL() QSKIP("The fake tools are shell scripts.")
#else
#define NEEDS_SHELL() do {} while (false)
#endif

namespace {

QByteArray readFile(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool writeFile(const QString &path, const QByteArray &data) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

quint32 le32(const QByteArray &data, int at) { return qFromLittleEndian<quint32>(data.constData() + at); }
quint16 le16(const QByteArray &data, int at) { return qFromLittleEndian<quint16>(data.constData() + at); }

} // namespace

class VoiceTest : public QObject {
    Q_OBJECT

private:
    std::unique_ptr<QTemporaryDir> m_dir;
    QByteArray m_path, m_tmp, m_model;
    bool m_hadTmp = false, m_hadModel = false;

    QString at(const QString &name) const { return m_dir->filePath(name); }

    // A fake program. In `body`, $DIR is the test's own directory.
    void writeTool(const QString &name, const QByteArray &body) {
        const QString path = at("bin/" + name);
        QVERIFY(writeFile(path, "#!/bin/sh\nPATH=/usr/bin:/bin\nDIR='" + QFile::encodeName(m_dir->path())
                                    + "'\n" + body + '\n'));
        QVERIFY(QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    }

    // A recorder that delivers what `audio` prints and then keeps "listening".
    void writeRecorder(const QString &name, const QByteArray &audio) {
        writeTool(name, "echo \"$*\" > \"$DIR/args\"\necho $$ > \"$DIR/pid\"\n" + audio
                            + "\n: > \"$DIR/ready\"\nexec sleep 30");
    }

    // True once the fake recorder has written its audio. A first launch can be slow.
    bool waitForAudio() {
        const bool ready = QTest::qWaitFor([this] { return QFile::exists(at("ready")); }, 10000);
        QFile::remove(at("ready"));
        return ready;
    }

    // Records with the fake until finished() and returns the WAV path, empty on any failure.
    QString record(VoiceRecorder &recorder) {
        QSignalSpy finished(&recorder, &VoiceRecorder::finished);
        QString error;
        if (!recorder.start(&error) || !waitForAudio()) return {};
        recorder.stop();
        if (!finished.wait(10000)) return {};
        return finished.first().first().toString();
    }

    QString makeWav() {
        const QString path = at("input.wav");
        return writeFile(path, "RIFF fake") ? path : QString();
    }

    void useFakeModel() {
        QVERIFY(writeFile(at("model.bin"), "model"));
        qputenv("PL_AI_WHISPER_MODEL", QFile::encodeName(at("model.bin")));
    }

private slots:
    void initTestCase() {
        // The default model path must not be the user's real one.
        QStandardPaths::setTestModeEnabled(true);
        m_path = qgetenv("PATH");
        m_hadTmp = qEnvironmentVariableIsSet("TMPDIR");
        m_tmp = qgetenv("TMPDIR");
        m_hadModel = qEnvironmentVariableIsSet("PL_AI_WHISPER_MODEL");
        m_model = qgetenv("PL_AI_WHISPER_MODEL");
    }

    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        QVERIFY(QDir(m_dir->path()).mkdir("bin"));
        QVERIFY(QDir(m_dir->path()).mkdir("tmp"));
        qputenv("PATH", QFile::encodeName(at("bin")));
        qputenv("TMPDIR", QFile::encodeName(at("tmp"))); // where the recorder puts its WAV
        qunsetenv("PL_AI_WHISPER_MODEL");
        qputenv("PL_AI_SPEECH_HELPER", "off"); // never the real microphone or a permission prompt
    }

    void cleanup() {
        qputenv("PATH", m_path);
        if (m_hadTmp) qputenv("TMPDIR", m_tmp);
        else qunsetenv("TMPDIR");
        if (m_hadModel) qputenv("PL_AI_WHISPER_MODEL", m_model);
        else qunsetenv("PL_AI_WHISPER_MODEL");
        m_dir.reset();
    }

    void usesTheMacHelperWithNothingInstalled() {
        NEEDS_SHELL();
        writeTool("helper", "case $1 in\n"
                            "check) exit 0 ;;\n"
                            "record) printf 'abcd'; : > \"$DIR/ready\"; exec sleep 30 ;;\n"
                            "transcribe) echo 'said on a mac' ;;\n"
                            "esac");
        qputenv("PL_AI_SPEECH_HELPER", QFile::encodeName(at("bin/helper")));
        QCOMPARE(VoiceRecorder::findTool(), at("bin/helper"));
        QCOMPARE(SpeechToText::setupProblem(), QString());

        VoiceRecorder recorder;
        const QString path = record(recorder);
        QCOMPARE(readFile(path).mid(44), QByteArray("abcd"));

        SpeechToText speech;
        QSignalSpy done(&speech, &SpeechToText::done);
        speech.transcribe(path);
        QVERIFY(done.wait(10000));
        QCOMPARE(done.first().first().toString(), QString("said on a mac"));
        QVERIFY(!QFile::exists(path));
    }

    void saysWhyTheMacHelperCannotBeUsed() {
        NEEDS_SHELL();
        writeTool("helper", "echo 'Speech recognition is not allowed.' >&2\nexit 1");
        qputenv("PL_AI_SPEECH_HELPER", QFile::encodeName(at("bin/helper")));
        const QString problem = SpeechToText::setupProblem();
        if (!SpeechToText::findTool().isEmpty()) QSKIP("A real whisper-cli is installed outside PATH.");
        QVERIFY2(problem.contains("not allowed") && problem.contains("whisper"), qPrintable(problem));
    }

    void recordsAValidWav() {
        NEEDS_SHELL();
        // Seven bytes: the half sample at the end has to be dropped.
        writeRecorder("sox", "printf 'abcdefg'");
        VoiceRecorder recorder;
        const QString path = record(recorder);
        QVERIFY(!path.isEmpty());
        QVERIFY(!recorder.isRecording());

        const QByteArray wav = readFile(path);
        QCOMPARE(wav.size(), 44 + 6);
        QCOMPARE(wav.mid(0, 4), QByteArray("RIFF"));
        QCOMPARE(le32(wav, 4), 36u + 6u);
        QCOMPARE(wav.mid(8, 8), QByteArray("WAVEfmt "));
        QCOMPARE(le32(wav, 16), 16u);
        QCOMPARE(le16(wav, 20), quint16(1));  // PCM
        QCOMPARE(le16(wav, 22), quint16(1));  // mono
        QCOMPARE(le32(wav, 24), 16000u);      // samples per second
        QCOMPARE(le32(wav, 28), 32000u);      // bytes per second
        QCOMPARE(le16(wav, 32), quint16(2));  // bytes per sample
        QCOMPARE(le16(wav, 34), quint16(16)); // bits per sample
        QCOMPARE(wav.mid(36, 4), QByteArray("data"));
        QCOMPARE(le32(wav, 40), 6u);
        QCOMPARE(wav.mid(44), QByteArray("abcdef"));

        const QByteArray args = readFile(at("args")).trimmed();
        QVERIFY2(args.contains("-r 16000") && args.contains("-c 1") && args.endsWith(" -"), args);
    }

    void stopKeepsTheLastWords() {
        NEEDS_SHELL();
        // The tail is only written when the tool is asked to quit.
        writeTool("sox", "trap 'printf tail; exit 0' TERM\nprintf head\n: > \"$DIR/ready\"\n"
                         "i=0\nwhile [ $i -lt 600 ]; do sleep 0.05; i=$((i+1)); done");
        VoiceRecorder recorder;
        QSignalSpy finished(&recorder, &VoiceRecorder::finished);
        QString error;
        QVERIFY2(recorder.start(&error), qPrintable(error));
        QVERIFY(waitForAudio());
        QString second;
        QVERIFY(!recorder.start(&second));
        QVERIFY(!second.isEmpty());

        recorder.stop();
        QVERIFY(recorder.isRecording()); // until the result arrives
        QCOMPARE(finished.count(), 0);
        QVERIFY(finished.wait(10000));
        QVERIFY(!recorder.isRecording());
        QCOMPARE(readFile(finished.first().first().toString()).mid(44), QByteArray("headtail"));
    }

    void cancelEndsWithoutASignal() {
        NEEDS_SHELL();
        writeRecorder("sox", "printf 'abcd'");
        VoiceRecorder recorder;
        QSignalSpy finished(&recorder, &VoiceRecorder::finished);
        QSignalSpy failed(&recorder, &VoiceRecorder::failed);
        QString error;
        QVERIFY2(recorder.start(&error), qPrintable(error));
        QVERIFY(waitForAudio());
#ifndef Q_OS_WIN
        const pid_t pid = readFile(at("pid")).trimmed().toInt();
        QVERIFY(pid > 0);
#endif
        recorder.cancel();
        QVERIFY(!recorder.isRecording());
#ifndef Q_OS_WIN
        QCOMPARE(::kill(pid, 0), -1); // the tool is gone
#endif
        QTest::qWait(200);
        QCOMPARE(finished.count(), 0);
        QCOMPARE(failed.count(), 0);
        QVERIFY(QDir(at("tmp")).isEmpty());

        QVERIFY(!record(recorder).isEmpty()); // usable again
    }

    void removesTheWav() {
        NEEDS_SHELL();
        writeRecorder("sox", "printf 'abcd'");
        auto recorder = std::make_unique<VoiceRecorder>();

        const QString first = record(*recorder);
        QVERIFY(QFile::exists(first));
        QCOMPARE(QFileInfo(first).absolutePath(), QFileInfo(at("tmp")).absoluteFilePath());
        const QString second = record(*recorder);
        QVERIFY(!QFile::exists(first)); // by the next start()
        QVERIFY(QFile::exists(second));
        recorder->cancel();
        QVERIFY(!QFile::exists(second));
        const QString third = record(*recorder);
        QVERIFY(QFile::exists(third));
        recorder.reset();
        QVERIFY(!QFile::exists(third));
    }

    void reportsAMissingRecorder() {
        if (!VoiceRecorder::findTool().isEmpty()) QSKIP("A real SoX is installed outside PATH.");
        VoiceRecorder recorder;
        QSignalSpy failed(&recorder, &VoiceRecorder::failed);
        QVERIFY(VoiceRecorder::findTool().isEmpty());
        QString error;
        QVERIFY(!recorder.start(&error));
        QVERIFY2(error.contains("No recording tool"), qPrintable(error));
        QVERIFY(!recorder.isRecording());
        QCOMPARE(failed.count(), 0);
    }

    void usesArecordOnLinux() {
        NEEDS_SHELL();
        writeRecorder("arecord", "printf 'abcd'");
#ifdef Q_OS_LINUX
        QCOMPARE(VoiceRecorder::findTool(), at("bin/arecord"));
        VoiceRecorder recorder;
        QCOMPARE(readFile(record(recorder)).mid(44), QByteArray("abcd"));
        const QByteArray args = readFile(at("args")).trimmed();
        QCOMPARE(args, QByteArray("-q -t raw -f S16_LE -r 16000 -c 1"));
#else
        QVERIFY(!VoiceRecorder::findTool().endsWith("arecord"));
        QSKIP("arecord is only used on Linux.");
#endif
    }

    void reportsBadRecordings_data() {
        QTest::addColumn<QByteArray>("audio");
        QTest::addColumn<QString>("message");
        QTest::newRow("silent") << QByteArray("head -c 3200 /dev/zero") << "completely silent";
        QTest::newRow("empty") << QByteArray(":") << "No audio was recorded";
    }

    void reportsBadRecordings() {
        NEEDS_SHELL();
        QFETCH(QByteArray, audio);
        QFETCH(QString, message);
        writeRecorder("sox", audio);
        VoiceRecorder recorder;
        QSignalSpy finished(&recorder, &VoiceRecorder::finished);
        QSignalSpy failed(&recorder, &VoiceRecorder::failed);
        QString error;
        QVERIFY2(recorder.start(&error), qPrintable(error));
        QVERIFY(waitForAudio());
        recorder.stop();
        QVERIFY(failed.wait(10000));
        const QString reason = failed.first().first().toString();
        QVERIFY2(reason.contains(message), qPrintable(reason));
        QCOMPARE(finished.count(), 0);
        QVERIFY(!recorder.isRecording());
        QVERIFY(QDir(at("tmp")).isEmpty());
    }

    void reportsARecorderThatQuits() {
        NEEDS_SHELL();
        writeTool("sox", "echo 'no default audio device' >&2\nexit 2");
        VoiceRecorder recorder;
        QSignalSpy failed(&recorder, &VoiceRecorder::failed);
        QString error;
        QVERIFY2(recorder.start(&error), qPrintable(error));
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 10000);
        const QString reason = failed.first().first().toString();
        QVERIFY2(reason.contains("exit code 2") && reason.contains("no default audio device"), qPrintable(reason));
        QVERIFY(!recorder.isRecording());
    }

    void cleansTheTranscript_data() {
        QTest::addColumn<QByteArray>("output");
        QTest::addColumn<QString>("text"); // empty: nothing was said
        QTest::newRow("plain") << QByteArray(" Hello there.\n") << "Hello there.";
        QTest::newRow("lines") << QByteArray(" one\n two   three\n\n") << "one two three";
        QTest::newRow("markers") << QByteArray("[BLANK_AUDIO] run it (keyboard clicking) now [Music]\n")
                                 << "run it now";
        QTest::newRow("dictated brackets") << QByteArray("call main(argc) and a[i]\n") << "call main(argc) and a[i]";
        QTest::newRow("blank audio") << QByteArray(" [BLANK_AUDIO]\n") << "";
        QTest::newRow("only annotations") << QByteArray("(wind blowing) *sigh*\n") << "";
        QTest::newRow("no output") << QByteArray() << "";
    }

    void cleansTheTranscript() {
        NEEDS_SHELL();
        QFETCH(QByteArray, output);
        QFETCH(QString, text);
        useFakeModel();
        QVERIFY(writeFile(at("output"), output));
        // Fails unless the file after -f is there while it runs.
        writeTool("whisper-cli", "echo \"$*\" > \"$DIR/args\"\n"
                                 "while [ $# -gt 1 ]; do [ \"$1\" = -f ] && wav=$2; shift; done\n"
                                 "[ -f \"$wav\" ] || exit 9\ncat \"$DIR/output\"");
        const QString wav = makeWav();
        SpeechToText speech;
        QSignalSpy done(&speech, &SpeechToText::done);
        QSignalSpy failed(&speech, &SpeechToText::failed);
        speech.transcribe(wav);
        QTRY_COMPARE_WITH_TIMEOUT(done.count() + failed.count(), 1, 10000);
        if (text.isEmpty()) {
            QCOMPARE(failed.count(), 1);
            QCOMPARE(failed.first().first().toString(), QString("No speech heard."));
        } else {
            QCOMPARE(done.count(), 1);
            QCOMPARE(done.first().first().toString(), text);
        }
        QVERIFY(!speech.busy());
        QVERIFY(!QFile::exists(wav));
        QCOMPARE(QString::fromUtf8(readFile(at("args"))).trimmed(),
                 QString("-m %1 -l auto -nt -np -f %2").arg(at("model.bin"), wav));
    }

    void removesTheWavWhenWhisperFails() {
        NEEDS_SHELL();
        useFakeModel();
        writeTool("whisper-cli", "echo 'bad model' >&2\nexit 3");
        const QString wav = makeWav();
        SpeechToText speech;
        QSignalSpy failed(&speech, &SpeechToText::failed);
        speech.transcribe(wav);
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 10000);
        const QString reason = failed.first().first().toString();
        QVERIFY2(reason.contains("bad model"), qPrintable(reason));
        QVERIFY(!QFile::exists(wav));
    }

    void cancelStopsTranscription() {
        NEEDS_SHELL();
        useFakeModel();
        writeTool("whisper-cli", ": > \"$DIR/ready\"\nexec sleep 30");
        const QString wav = makeWav();
        SpeechToText speech;
        QSignalSpy done(&speech, &SpeechToText::done);
        QSignalSpy failed(&speech, &SpeechToText::failed);
        speech.transcribe(wav);
        QVERIFY(speech.busy());
        QVERIFY(waitForAudio());
        speech.cancel();
        QVERIFY(!speech.busy());
        QVERIFY(!QFile::exists(wav));
        QTest::qWait(200);
        QCOMPARE(done.count(), 0);
        QCOMPARE(failed.count(), 0);
    }

    void reportsAMissingModel_data() {
        QTest::addColumn<bool>("overridden");
        QTest::newRow("default path") << false;
        QTest::newRow("PL_AI_WHISPER_MODEL") << true;
    }

    void reportsAMissingModel() {
        QFETCH(bool, overridden);
        if (overridden) qputenv("PL_AI_WHISPER_MODEL", QFile::encodeName(at("absent.bin")));
        else if (QFile::exists(SpeechToText::modelPath())) QSKIP("A model is in the test data directory.");
        const QString wav = makeWav();
        SpeechToText speech;
        QSignalSpy failed(&speech, &SpeechToText::failed);
        speech.transcribe(wav);
        QCOMPARE(failed.count(), 1);
        const QString reason = failed.first().first().toString();
        QVERIFY2(reason.contains(overridden ? "not a readable model file" : "speech model is missing"),
                 qPrintable(reason));
        QVERIFY(!speech.busy());
        QVERIFY(!QFile::exists(wav));
        if (!overridden) return;
        speech.downloadModel(); // refused before any network access
        QCOMPARE(failed.count(), 2);
        QVERIFY(!speech.busy());
    }

    void reportsAMissingWhisper() {
        if (!SpeechToText::findTool().isEmpty()) QSKIP("whisper-cli is installed outside PATH.");
        useFakeModel();
        const QString wav = makeWav();
        SpeechToText speech;
        QSignalSpy failed(&speech, &SpeechToText::failed);
        speech.transcribe(wav);
        QCOMPARE(failed.count(), 1);
        const QString reason = failed.first().first().toString();
        QVERIFY2(reason.contains("whisper-cli"), qPrintable(reason));
        QVERIFY(!QFile::exists(wav));
    }
};

QTEST_GUILESS_MAIN(VoiceTest)
#include "voice_test.moc"
