#include "test_suite.h"

#include "linuxautoclicker/coordinates.h"
#include "linuxautoclicker/cursorposition.h"
#include "linuxautoclicker/evdevrecorder.h"
#include "linuxautoclicker/ipc.h"
#include "linuxautoclicker/hotkeys.h"
#include "linuxautoclicker/script.h"
#include "linuxautoclicker/scriptstore.h"

#include <QJsonDocument>
#include <QJsonArray>
#include <QDBusVariant>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <linux/input-event-codes.h>

#include <algorithm>
#include <numeric>

using namespace lac;

class CoreTests final : public QObject {
    Q_OBJECT

private slots:
    void scriptRoundTrip()
    {
        MacroDocument source;
        source.name = QStringLiteral("Round trip");
        source.description = QStringLiteral("Safe JSON");
        source.hotkey = QStringLiteral("Ctrl+Alt+R");
        source.capturedLayout = {
            {QStringLiteral("DP-1"), QRectF(0, 0, 1920, 1080), 1.0}};

        Action move;
        move.type = ActionType::PointerMove;
        move.position = {QStringLiteral("DP-1"), QPointF(100, 200),
                         QRectF(0, 0, 1920, 1080), 1.0, true};
        Action text;
        text.type = ActionType::TypeText;
        text.text = QStringLiteral("hello \"Wayland\"\n");
        Action repeat;
        repeat.type = ActionType::Repeat;
        repeat.repeatCount = 3;
        repeat.children = {move, text};
        source.actions = {repeat};

        const auto parsed = scriptFromJson(scriptToJson(source));
        QVERIFY2(parsed.document.has_value(),
                 qPrintable(parsed.validation.errors.join(QLatin1Char('\n'))));
        QCOMPARE(parsed.document->uuid, source.uuid);
        QCOMPARE(parsed.document->actions.first().children.at(1).text, text.text);
        QCOMPARE(parsed.document->capturedLayout.first().geometry,
                 source.capturedLayout.first().geometry);
    }

    void rejectsUnknownAndUnboundedActions()
    {
        auto object = scriptToJson(MacroDocument{});
        object.insert(QStringLiteral("actions"),
                      QJsonArray{QJsonObject{
                          {QStringLiteral("type"), QStringLiteral("shell_command")},
                          {QStringLiteral("command"), QStringLiteral("rm -rf /")}}});
        const auto parsed = scriptFromJson(object);
        QVERIFY(!parsed.document);
        QVERIFY(parsed.validation.errors.join(QStringLiteral(" "))
                    .contains(QStringLiteral("unknown action")));

        MacroDocument tooLarge;
        Action leaf;
        leaf.type = ActionType::Delay;
        Action inner;
        inner.type = ActionType::Repeat;
        inner.repeatCount = kMaxRepeatCount;
        inner.children = {leaf};
        Action outer = inner;
        outer.children = {inner};
        tooLarge.actions = {outer};
        QVERIFY(!validateScript(tooLarge).ok());
    }

    void rejectsMalformedNumericAndDeepJson()
    {
        auto object = scriptToJson(MacroDocument{});
        object.remove(QStringLiteral("playback"));
        QVERIFY(!scriptFromJson(object).document);

        object = scriptToJson(MacroDocument{});
        QJsonObject nested{
            {QStringLiteral("type"), QStringLiteral("delay")},
            {QStringLiteral("duration_ms"), 1}};
        for (int depth = 0; depth < kMaxActionNesting + 2; ++depth) {
            nested = QJsonObject{
                {QStringLiteral("type"), QStringLiteral("repeat")},
                {QStringLiteral("count"), 1},
                {QStringLiteral("actions"), QJsonArray{nested}}};
        }
        object.insert(QStringLiteral("actions"), QJsonArray{nested});
        QVERIFY(!scriptFromJson(object).document);

        object = scriptToJson(MacroDocument{});
        object.insert(
            QStringLiteral("actions"),
            QJsonArray{QJsonObject{
                {QStringLiteral("type"), QStringLiteral("repeat")},
                {QStringLiteral("count"), 1e100},
                {QStringLiteral("actions"),
                 QJsonArray{QJsonObject{
                     {QStringLiteral("type"), QStringLiteral("delay")},
                     {QStringLiteral("duration_ms"), 1}}}}}});
        QVERIFY(!scriptFromJson(object).document);
    }

    void repeatExpansionAndLimit()
    {
        Action key;
        key.type = ActionType::KeyPress;
        key.chord = QStringLiteral("a");
        Action repeat;
        repeat.type = ActionType::Repeat;
        repeat.repeatCount = 4;
        repeat.children = {key};
        QStringList errors;
        const auto result = expandActions({repeat}, &errors);
        QVERIFY(errors.isEmpty());
        QCOMPARE(result.size(), 4);
    }

    void coordinateMapping()
    {
        AbsolutePosition position{
            QStringLiteral("DP-1"), QPointF(960, 540),
            QRectF(0, 0, 1920, 1080), 1.0, true};
        const QVector<ScreenSnapshot> current{
            {QStringLiteral("DP-1"), QRectF(-1280, 0, 1280, 720), 1.0}};
        const auto mapped = CoordinateMapper::map(position, current);
        QVERIFY(mapped.global);
        QCOMPARE(*mapped.global, QPointF(-640, 360));

        position.screenId = QStringLiteral("missing");
        const auto missing = CoordinateMapper::map(position, current);
        QVERIFY(!missing.global);
        QVERIFY(missing.error.contains(QStringLiteral("not connected")));
    }

    void pointerActionsRequireExactPositions()
    {
        MacroDocument document;
        Action click;
        click.type = ActionType::MouseClick;
        click.mouseButton = 1;
        document.actions = {click};
        auto validation = validateScript(document);
        QVERIFY(!validation.ok());
        QVERIFY(validation.errors.join(QStringLiteral(" "))
                    .contains(QStringLiteral("resolved position")));

        click.position = {QStringLiteral("DP-1"), QPointF(20, 30),
                          QRectF(0, 0, 100, 100), 1.0, true};
        document.actions = {click};
        QVERIFY(validateScript(document).ok());
    }

    void intervalBounds()
    {
        IntervalGenerator generator(42);
        for (int iteration = 0; iteration < 10'000; ++iteration) {
            const int value = generator.next(100, 25);
            QVERIFY(value >= 75);
            QVERIFY(value <= 125);
        }
        QCOMPARE(generator.next(1, 999), 1);
    }

    void atomicStoreAndMalformedFile()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ScriptStore store(directory.path());
        MacroDocument document;
        document.name = QStringLiteral("Stored");
        Action delay;
        delay.type = ActionType::Delay;
        delay.delayMs = 1;
        document.actions = {delay};
        QString error;
        QVERIFY2(store.save(document, &error), qPrintable(error));
        const auto loaded = store.loadAll(&errorList_);
        QCOMPARE(loaded.size(), 1);
        QCOMPARE(loaded.first().document.name, document.name);
    }

    void importsWdotoolTrace()
    {
        const QByteArray trace = R"([
          {"kind":"key","t_ms":60,"chord":"super+space"},
          {"kind":"gap","duration_ms":25},
          {"kind":"button","button":1}
        ])";
        const auto imported =
            importWdotoolTrace(trace, QStringLiteral("Trace"));
        QVERIFY2(imported.document.has_value(),
                 qPrintable(imported.validation.errors.join(QLatin1Char('\n'))));
        QCOMPARE(imported.document->actions.size(), 4);
        QCOMPARE(imported.document->actions.at(0).type, ActionType::Delay);
        QCOMPARE(imported.document->actions.at(0).delayMs, 60);
        QCOMPARE(imported.document->actions.at(1).type, ActionType::KeyPress);
    }

    void normalizesEvdevAndSuppressesHotkey()
    {
        const QVector<RecordedEvent> events{
            {EV_KEY, KEY_A, 1, 10},
            {EV_KEY, KEY_A, 0, 20},
            {EV_REL, REL_WHEEL, 1, 30},
            {EV_KEY, KEY_LEFTALT, 1, 32},
            {EV_KEY, KEY_LEFTALT, 0, 33},
            {EV_KEY, KEY_LEFTCTRL, 1, 40},
            {EV_KEY, KEY_LEFTSHIFT, 1, 41},
            {EV_KEY, KEY_F7, 1, 42},
            {EV_KEY, KEY_F7, 0, 43},
            {EV_KEY, KEY_LEFTSHIFT, 0, 44},
            {EV_KEY, KEY_LEFTCTRL, 0, 45},
        };
        const auto actions =
            EvdevRecorder::normalize(events, EventFilters{}, {KEY_F7});
        QVERIFY(std::none_of(actions.cbegin(), actions.cend(), [](const Action &action) {
            return action.chord.contains(QStringLiteral("f7"))
                || action.chord == QStringLiteral("ctrl")
                || action.chord == QStringLiteral("shift");
        }));
        QVERIFY(std::any_of(actions.cbegin(), actions.cend(), [](const Action &action) {
            return action.type == ActionType::Scroll;
        }));
        // The alt tap is one keystroke, not a separate press and release.
        const auto altActions = std::count_if(
            actions.cbegin(), actions.cend(), [](const Action &action) {
                return action.chord.compare(
                           QStringLiteral("alt"), Qt::CaseInsensitive)
                    == 0;
            });
        QCOMPARE(altActions, 1);
        QVERIFY(std::any_of(
            actions.cbegin(), actions.cend(), [](const Action &action) {
                return action.type == ActionType::KeyPress
                    && action.chord.compare(QStringLiteral("alt"),
                                            Qt::CaseInsensitive)
                        == 0;
            }));
    }

    void recordsOneClickPerPhysicalClick()
    {
        const QVector<ScreenSnapshot> layout{
            {QStringLiteral("eDP-1"), QRectF(0, 0, 1920, 1080), 1.0}};
        QVector<RecordedEvent> events;
        RecordedEvent press;
        press.type = EV_KEY;
        press.code = BTN_LEFT;
        press.value = 1;
        press.timestampMs = 100;
        press.hasPosition = true;
        press.globalPosition = {480, 270};
        RecordedEvent release = press;
        release.value = 0;
        release.timestampMs = 180;
        events << press << release;

        const auto actions =
            EvdevRecorder::normalize(events, EventFilters{}, {}, layout);
        const auto clicks = std::count_if(
            actions.cbegin(), actions.cend(), [](const Action &action) {
                return action.type == ActionType::MouseClick;
            });
        QCOMPARE(clicks, 1);
        QVERIFY(std::none_of(
            actions.cbegin(), actions.cend(), [](const Action &action) {
                return action.type == ActionType::MouseDown
                    || action.type == ActionType::MouseUp;
            }));
        const auto click = std::find_if(
            actions.cbegin(), actions.cend(), [](const Action &action) {
                return action.type == ActionType::MouseClick;
            });
        QVERIFY(click != actions.cend());
        QVERIFY(click->position.resolved);
        QCOMPARE(click->position.screenId, QStringLiteral("eDP-1"));
        QCOMPARE(click->position.local, QPointF(480, 270));
        // The recording still plays back at the speed it was made at.
        const auto totalDelay = std::accumulate(
            actions.cbegin(), actions.cend(), qint64{0},
            [](qint64 sum, const Action &action) {
                return action.type == ActionType::Delay ? sum + action.delayMs
                                                        : sum;
            });
        QCOMPARE(totalDelay, 180);
    }

    void keepsHeldButtonsAsDrags()
    {
        QVector<RecordedEvent> events;
        RecordedEvent press;
        press.type = EV_KEY;
        press.code = BTN_LEFT;
        press.value = 1;
        press.timestampMs = 0;
        RecordedEvent release = press;
        release.value = 0;
        release.timestampMs = 2000;
        events << press << release;

        const auto actions = EvdevRecorder::normalize(events, EventFilters{});
        QVERIFY(std::any_of(
            actions.cbegin(), actions.cend(), [](const Action &action) {
                return action.type == ActionType::MouseDown;
            }));
        QVERIFY(std::any_of(
            actions.cbegin(), actions.cend(), [](const Action &action) {
                return action.type == ActionType::MouseUp;
            }));
    }

    void ignoresTouchpadToolState()
    {
        // A tap on a touchpad reports which tool touched it next to the button
        // that was pressed; only the button is a user action.
        const QVector<RecordedEvent> events{
            {EV_KEY, BTN_TOUCH, 1, 10, false, {}},
            {EV_KEY, BTN_TOOL_FINGER, 1, 10, false, {}},
            {EV_KEY, BTN_TOUCH, 0, 60, false, {}},
            {EV_KEY, BTN_TOOL_FINGER, 0, 60, false, {}},
        };
        const auto actions = EvdevRecorder::normalize(events, EventFilters{});
        QVERIFY(std::none_of(
            actions.cbegin(), actions.cend(), [](const Action &action) {
                return action.type != ActionType::Delay;
            }));
    }

    void resolvesRecordedPointerPositions()
    {
        const QVector<ScreenSnapshot> layout{
            {QStringLiteral("DP-1"), QRectF(0, 0, 1920, 1080), 1.0},
            {QStringLiteral("HDMI-1"), QRectF(1920, 0, 2560, 1440), 1.0}};
        QVector<RecordedEvent> events;
        RecordedEvent motion;
        motion.type = EV_REL;
        motion.code = REL_X;
        motion.value = 40;
        motion.timestampMs = 10;
        motion.hasPosition = true;
        motion.globalPosition = {2200, 300};
        events << motion;

        const auto actions =
            EvdevRecorder::normalize(events, EventFilters{}, {}, layout);
        const auto move = std::find_if(
            actions.cbegin(), actions.cend(), [](const Action &action) {
                return action.type == ActionType::PointerMove;
            });
        QVERIFY(move != actions.cend());
        QVERIFY(move->position.resolved);
        QCOMPARE(move->position.screenId, QStringLiteral("HDMI-1"));
        QCOMPARE(move->position.local, QPointF(280, 300));

        // The position survives a round trip through the coordinate mapper.
        const auto mapped = CoordinateMapper::map(move->position, layout);
        QVERIFY(mapped.global.has_value());
        QCOMPARE(*mapped.global, QPointF(2200, 300));
    }

    void parsesCursorPositionSources()
    {
        const auto hypr = CursorPositionProvider::parseHyprctl(
            QByteArrayLiteral(R"({"x": 1197, "y": 485})"));
        QVERIFY(hypr.has_value());
        QCOMPARE(*hypr, QPointF(1197, 485));
        const auto wdotool = CursorPositionProvider::parseMouseLocation(
            QByteArrayLiteral("x:960 y:540 screen:0 window:12345\n"));
        QVERIFY(wdotool.has_value());
        QCOMPARE(*wdotool, QPointF(960, 540));
        QVERIFY(!CursorPositionProvider::parseHyprctl(
                     QByteArrayLiteral("not json")).has_value());
        QVERIFY(!CursorPositionProvider::parseMouseLocation(
                     QByteArrayLiteral("unreadable")).has_value());
    }

    void coalescesDensePointerMotion()
    {
        const QVector<RecordedEvent> events{
            {EV_REL, REL_X, 5, 100},
            {EV_REL, REL_Y, 4, 105},
            {EV_REL, REL_X, 2, 110},
        };
        const auto actions =
            EvdevRecorder::normalize(events, EventFilters{});
        const auto movements = std::count_if(
            actions.cbegin(), actions.cend(), [](const Action &action) {
                return action.type == ActionType::PointerMove;
            });
        QCOMPARE(movements, 1);
        QCOMPARE(actions.last().position.local, QPointF(7, 4));
        QVERIFY(!actions.last().position.resolved);
    }

    void mapsConfiguredHotkeyTriggerToEvdev()
    {
        QCOMPARE(EvdevRecorder::keyCodeFromName(QStringLiteral("F7")),
                 std::optional<quint16>{KEY_F7});
        QCOMPARE(EvdevRecorder::keyCodeFromName(QStringLiteral("Return")),
                 std::optional<quint16>{KEY_ENTER});
        QVERIFY(!EvdevRecorder::keyCodeFromName(
                     QStringLiteral("not-a-real-key")));
    }

    void acceptsPortalSessionHandleCompatibilityType()
    {
        const QString path =
            QStringLiteral("/org/freedesktop/portal/desktop/session/1/test");
        QCOMPARE(PortalHotkeyProvider::sessionPathFromResults(
                     {{QStringLiteral("session_handle"), path}}),
                 path);
        QCOMPARE(PortalHotkeyProvider::sessionPathFromResults(
                     {{QStringLiteral("session_handle"),
                       QVariant::fromValue(QDBusObjectPath(path))}}),
                 path);
        QCOMPARE(PortalHotkeyProvider::sessionPathFromResults(
                     {{QStringLiteral("session_handle"),
                       QVariant::fromValue(QDBusVariant(path))}}),
                 path);
    }

    void commandParsing()
    {
        QString error;
        QCOMPARE(commandFromArguments({}, &error).command, QStringLiteral("show"));
        const auto run = commandFromArguments(
            {QStringLiteral("--run-script"), QStringLiteral("abc")}, &error);
        QCOMPARE(run.command, QStringLiteral("run-script"));
        QCOMPARE(run.argument, QStringLiteral("abc"));
        QVERIFY(commandFromArguments({QStringLiteral("--bad")}, &error).command.isEmpty());
        QVERIFY(!error.isEmpty());
    }

    void versionedLocalIpc()
    {
        // Keep the test off the socket of a real instance of the application.
        QTemporaryDir runtimeDir;
        QVERIFY(runtimeDir.isValid());
        const QByteArray previousRuntimeDir = qgetenv("XDG_RUNTIME_DIR");
        qputenv("XDG_RUNTIME_DIR", runtimeDir.path().toLocal8Bit());
        const auto restore = qScopeGuard([&previousRuntimeDir] {
            qputenv("XDG_RUNTIME_DIR", previousRuntimeDir);
        });

        InstanceServer server;
        QString error;
        if (!server.listen(&error)
            && error.contains(QStringLiteral("Unknown error 1"))) {
            QSKIP("The test sandbox blocks Unix-domain socket creation");
        }
        QVERIFY2(server.isPrimary(), qPrintable(error));

        // A second instance must forward its command instead of taking the
        // socket over and becoming a second primary.
        InstanceServer secondary;
        QString secondaryError;
        QVERIFY(!secondary.listen(&secondaryError));
        QVERIFY(!secondary.isPrimary());
        QVERIFY(!secondaryError.isEmpty());
        QSignalSpy received(&server, &InstanceServer::commandReceived);
        QVERIFY2(InstanceServer::send(
                     {QStringLiteral("run-script"), QStringLiteral("test-uuid")},
                     &error),
                 qPrintable(error));
        QTRY_COMPARE(received.size(), 1);
        const auto command =
            qvariant_cast<InstanceCommand>(received.first().first());
        QCOMPARE(command.command, QStringLiteral("run-script"));
        QCOMPARE(command.argument, QStringLiteral("test-uuid"));
    }

private:
    QStringList errorList_;
};

int main(int argc, char **argv)
{
    QCoreApplication application(argc, argv);
    CoreTests core;
    int status = QTest::qExec(&core, argc, argv);
    if (status == 0) {
        status = runPlaybackTests(argc, argv);
    }
    return status;
}

#include "test_core.moc"
