#include "test_suite.h"

#include "linuxautoclicker/wdotoolbackend.h"
#include "linuxautoclicker/portalrecorder.h"

#include <QFile>
#include <QFileInfo>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace lac;

class PlaybackTests final : public QObject {
    Q_OBJECT

private slots:
    void compilesSafeArgumentVectors()
    {
        WdotoolBackend backend(QStringLiteral("/usr/bin/wdotool"));
        MacroDocument document;
        document.name = QStringLiteral("Argument safety");
        Action text;
        text.type = ActionType::TypeText;
        text.text = QStringLiteral("$(touch /tmp/should-never-exist); \"hello\"");
        document.actions = {text};
        QStringList errors;
        const auto commands = backend.compileMacro(document, {}, &errors);
        QVERIFY2(errors.isEmpty(), qPrintable(errors.join(QLatin1Char('\n'))));
        QCOMPARE(commands.size(), 1);
        QCOMPARE(commands.first().program, QStringLiteral("/usr/bin/wdotool"));
        QCOMPARE(commands.first().arguments.last(), text.text);
        QVERIFY(!commands.first().arguments.contains(QStringLiteral("sh")));
    }

    void mapsPositionsOrBlocksMissingScreens()
    {
        WdotoolBackend backend(QStringLiteral("wdotool"));
        MacroDocument document;
        Action move;
        move.type = ActionType::PointerMove;
        move.position = {QStringLiteral("HDMI-A-1"), QPointF(10, 20),
                         QRectF(0, 0, 100, 100), 1.0, true};
        document.actions = {move};
        QStringList errors;
        const auto commands = backend.compileMacro(
            document,
            {{QStringLiteral("DP-1"), QRectF(0, 0, 100, 100), 1.0}},
            &errors);
        QVERIFY(commands.isEmpty());
        QVERIFY(errors.join(QStringLiteral(" ")).contains(
            QStringLiteral("not connected")));
    }

    void compactsCompatibleKeySegmentsIntoReplay()
    {
        WdotoolBackend backend(QStringLiteral("/usr/bin/wdotool"));
        MacroDocument document;
        Action first;
        first.type = ActionType::KeyPress;
        first.chord = QStringLiteral("ctrl+a");
        Action delay;
        delay.type = ActionType::Delay;
        delay.delayMs = 125;
        Action second = first;
        second.chord = QStringLiteral("ctrl+c");
        document.actions = {first, delay, second};
        QStringList errors;
        const auto commands = backend.compileMacro(document, {}, &errors);
        QVERIFY(errors.isEmpty());
        QCOMPARE(commands.size(), 1);
        QCOMPARE(commands.first().arguments.first(), QStringLiteral("replay"));
        QVERIFY(commands.first().replayTrace.contains("\"t_ms\":125"));
        QVERIFY(commands.first().replayTrace.contains("\"ctrl+c\""));
    }

    void fakeWdotoolProbeAndPlayback()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString fake = directory.path() + QStringLiteral("/wdotool");
        QFile script(fake);
        QVERIFY(script.open(QIODevice::WriteOnly));
        script.write(
            "#!/bin/sh\n"
            "if [ \"$1\" = \"--version\" ]; then echo 'wdotool 0.5.3'; exit 0; fi\n"
            "if [ \"$1\" = \"capabilities\" ]; then echo '{\"backend\":\"fake\"}'; exit 0; fi\n"
            "if [ \"$1\" = \"key\" ]; then sleep 0.02; fi\n"
            "exit 0\n");
        script.close();
        QVERIFY(script.setPermissions(
            QFileDevice::ReadOwner | QFileDevice::WriteOwner
            | QFileDevice::ExeOwner));

        WdotoolBackend backend(fake);
        backend.probe();
        QTRY_VERIFY_WITH_TIMEOUT(backend.capabilities().available, 2000);
        QCOMPARE(backend.capabilities().backend, QStringLiteral("fake"));

        MacroDocument document;
        Action key;
        key.type = ActionType::KeyPress;
        key.chord = QStringLiteral("ctrl+shift+x");
        document.actions = {key};
        QSignalSpy finished(&backend, &IPlaybackBackend::finished);
        backend.runMacro(document, {});
        QVERIFY(finished.wait(2000));
        QVERIFY(!backend.isBusy());
    }

    void untilStoppedMacroLoopsAndCancels()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString fake = directory.path() + QStringLiteral("/wdotool");
        QFile script(fake);
        QVERIFY(script.open(QIODevice::WriteOnly));
        script.write(
            "#!/bin/sh\n"
            "if [ \"$1\" = \"--version\" ]; then echo 'wdotool 0.5.3'; exit 0; fi\n"
            "if [ \"$1\" = \"capabilities\" ]; then echo '{\"backend\":\"fake\"}'; exit 0; fi\n"
            "sleep 0.02\n"
            "exit 0\n");
        script.close();
        QVERIFY(script.setPermissions(
            QFileDevice::ReadOwner | QFileDevice::WriteOwner
            | QFileDevice::ExeOwner));

        WdotoolBackend backend(fake);
        backend.probe();
        QTRY_VERIFY_WITH_TIMEOUT(backend.capabilities().available, 2000);
        MacroDocument document;
        document.playback.untilStopped = true;
        Action key;
        key.type = ActionType::KeyPress;
        key.chord = QStringLiteral("a");
        document.actions = {key};
        QSignalSpy progress(&backend, &IPlaybackBackend::progress);
        QSignalSpy finished(&backend, &IPlaybackBackend::finished);
        backend.runMacro(document, {});
        QTRY_VERIFY_WITH_TIMEOUT(progress.size() >= 2, 2000);
        QVERIFY(backend.isBusy());
        backend.cancel();
        QCOMPARE(finished.size(), 1);
        QVERIFY(!backend.isBusy());
    }

    void cancellationEmitsHeldKeyCleanup()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString fake = directory.path() + QStringLiteral("/wdotool");
        const QString log = directory.path() + QStringLiteral("/arguments.log");
        QFile script(fake);
        QVERIFY(script.open(QIODevice::WriteOnly));
        const QByteArray body =
            "#!/bin/sh\n"
            "if [ \"$1\" = \"--version\" ]; then echo 'wdotool 0.5.3'; exit 0; fi\n"
            "if [ \"$1\" = \"capabilities\" ]; then echo '{\"backend\":\"fake\"}'; exit 0; fi\n"
            "printf '%s %s\\n' \"$1\" \"$2\" >> '" + log.toUtf8() + "'\n"
            "if [ \"$1\" = \"keydown\" ]; then sleep 2; fi\n"
            "exit 0\n";
        script.write(body);
        script.close();
        QVERIFY(script.setPermissions(
            QFileDevice::ReadOwner | QFileDevice::WriteOwner
            | QFileDevice::ExeOwner));

        WdotoolBackend backend(fake);
        backend.probe();
        QTRY_VERIFY_WITH_TIMEOUT(backend.capabilities().available, 2000);
        MacroDocument document;
        Action hold;
        hold.type = ActionType::KeyDown;
        hold.chord = QStringLiteral("ctrl");
        document.actions = {hold};
        QSignalSpy finished(&backend, &IPlaybackBackend::finished);
        backend.runMacro(document, {});
        QTest::qWait(50);
        backend.cancel();
        QCOMPARE(finished.size(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(log), 1000);
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            QFile contents(log);
            return contents.open(QIODevice::ReadOnly)
                && contents.readAll().contains("keyup ctrl");
        }(), 2000);
    }

    void portalRecorderUsesReplaceableBackend()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString fake = directory.path() + QStringLiteral("/wdotool");
        QFile script(fake);
        QVERIFY(script.open(QIODevice::WriteOnly));
        script.write(
            "#!/bin/sh\n"
            "if [ \"$1\" = \"record\" ]; then\n"
            "  printf '[{\"kind\":\"key\",\"t_ms\":60,\"chord\":\"a\"}]' > \"$5\"\n"
            "  exit 0\n"
            "fi\n"
            "exit 1\n");
        script.close();
        QVERIFY(script.setPermissions(
            QFileDevice::ReadOwner | QFileDevice::WriteOwner
            | QFileDevice::ExeOwner));

        WdotoolRecorder recorder(fake);
        QSignalSpy started(&recorder, &IRecorderBackend::recordingStarted);
        QSignalSpy stopped(&recorder, &IRecorderBackend::recordingStopped);
        QSignalSpy failed(&recorder, &IRecorderBackend::recordingError);
        recorder.startRecording();
        QTRY_COMPARE_WITH_TIMEOUT(stopped.size(), 1, 2000);
        QCOMPARE(started.size(), 1);
        QCOMPARE(failed.size(), 0);
        const auto actions =
            qvariant_cast<QVector<Action>>(stopped.first().first());
        QCOMPARE(actions.size(), 2);
        QCOMPARE(actions.first().type, ActionType::Delay);
        QCOMPARE(actions.last().type, ActionType::KeyPress);
    }
};

int runPlaybackTests(int argc, char **argv)
{
    PlaybackTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "test_playback.moc"
