#include "linuxautoclicker/wdotoolbackend.h"

#include "linuxautoclicker/coordinates.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryFile>

#include <algorithm>

namespace lac {
namespace {

QString mouseToken(int button)
{
    return QStringLiteral("mouse:%1").arg(button);
}

QString keyToken(const QString &chord)
{
    return QStringLiteral("key:%1").arg(chord);
}

QStringList moveArguments(const QPointF &point)
{
    return {QStringLiteral("mousemove"),
            QString::number(qRound(point.x())),
            QString::number(qRound(point.y()))};
}

QVector<ProcessCommand> compactKeyReplaySegments(
    const QVector<ProcessCommand> &commands,
    const QString &executable)
{
    QVector<ProcessCommand> result;
    qsizetype index = 0;
    while (index < commands.size()) {
        QJsonArray events;
        qint64 timestampMs = 0;
        qsizetype cursor = index;
        qsizetype consumedThrough = index - 1;
        int keys = 0;
        while (cursor < commands.size()) {
            const auto &candidate = commands.at(cursor);
            if (candidate.arguments.isEmpty() && candidate.delayBeforeMs >= 0
                && candidate.pressedToken.isEmpty()
                && candidate.releasedToken.isEmpty()) {
                timestampMs += candidate.delayBeforeMs;
                ++cursor;
                continue;
            }
            if (candidate.delayBeforeMs == 0
                && candidate.arguments.size() == 2
                && candidate.arguments.first() == QStringLiteral("key")
                && candidate.pressedToken.isEmpty()
                && candidate.releasedToken.isEmpty()) {
                events.append(QJsonObject{
                    {QStringLiteral("kind"), QStringLiteral("key")},
                    {QStringLiteral("t_ms"), timestampMs},
                    {QStringLiteral("chord"), candidate.arguments.at(1)}});
                ++keys;
                consumedThrough = cursor;
                ++cursor;
                continue;
            }
            break;
        }

        const qsizetype span = consumedThrough - index + 1;
        if (keys > 0 && span > 1) {
            ProcessCommand replay(
                executable, {QStringLiteral("replay"), QString()});
            replay.replayTrace =
                QJsonDocument(events).toJson(QJsonDocument::Compact);
            result.append(std::move(replay));
            index = consumedThrough + 1;
        } else {
            result.append(commands.at(index));
            ++index;
        }
    }
    return result;
}

} // namespace

IntervalGenerator::IntervalGenerator(quint32 seed)
    : generator_(seed)
{
}

int IntervalGenerator::next(int baseMs, int varianceMs)
{
    baseMs = std::max(baseMs, 1);
    varianceMs = std::clamp(varianceMs, 0, baseMs - 1);
    if (varianceMs == 0) {
        return baseMs;
    }
    std::uniform_int_distribution<int> distribution(-varianceMs, varianceMs);
    return std::max(1, baseMs + distribution(generator_));
}

WdotoolBackend::WdotoolBackend(QString executable, QObject *parent)
    : IPlaybackBackend(parent)
    , executable_(std::move(executable))
{
    delayTimer_.setSingleShot(true);
    autoTimer_.setSingleShot(true);
    probeTimer_.setSingleShot(true);
    connect(&delayTimer_, &QTimer::timeout, this, &WdotoolBackend::runNext);
    connect(&autoTimer_, &QTimer::timeout, this, &WdotoolBackend::autoClickTick);
    connect(&probeTimer_, &QTimer::timeout,
            this, &WdotoolBackend::probeTimedOut);
    connect(&process_, &QProcess::finished, this, &WdotoolBackend::processFinished);
    connect(&probeProcess_, &QProcess::finished,
            this, &WdotoolBackend::probeFinished);
    connect(&probeProcess_, &QProcess::errorOccurred, this,
            [this](QProcess::ProcessError error) {
                if (error != QProcess::FailedToStart
                    || probeStage_ == ProbeStage::Idle) {
                    return;
                }
                PlaybackCapabilities unavailable = probingCapabilities_;
                unavailable.diagnostic =
                    QStringLiteral("Could not start wdotool: %1")
                        .arg(probeProcess_.errorString());
                finishProbe(unavailable);
            });
}

WdotoolBackend::~WdotoolBackend()
{
    delayTimer_.stop();
    autoTimer_.stop();
    if (process_.state() != QProcess::NotRunning) {
        process_.kill();
        process_.waitForFinished(500);
    }
    if (probeProcess_.state() != QProcess::NotRunning) {
        probeStage_ = ProbeStage::Idle;
        probeProcess_.kill();
        probeProcess_.waitForFinished(500);
    }
    cleanupPressed();
    if (prime_.state() != QProcess::NotRunning) {
        prime_.terminate();
        if (!prime_.waitForFinished(500)) {
            prime_.kill();
        }
    }
}

PlaybackCapabilities WdotoolBackend::capabilities() const
{
    return capabilities_;
}

bool WdotoolBackend::isBusy() const
{
    return busy_;
}

void WdotoolBackend::probe()
{
    if (probeStage_ != ProbeStage::Idle) {
        return;
    }
    probingCapabilities_ = {};
    QString resolved = executable_;
    if (!QFileInfo(executable_).isAbsolute()) {
        resolved = QStandardPaths::findExecutable(executable_);
    }
    if (resolved.isEmpty()) {
        probingCapabilities_.diagnostic =
            QStringLiteral("wdotool was not found. Install wdotool 0.5.3 or newer.");
        finishProbe(probingCapabilities_);
        return;
    }
    executable_ = resolved;
    probeStage_ = ProbeStage::Version;
    probeProcess_.start(executable_, {QStringLiteral("--version")});
    probeTimer_.start(3000);
}

void WdotoolBackend::probeFinished(
    int exitCode, QProcess::ExitStatus status)
{
    if (probeStage_ == ProbeStage::Idle) {
        return;
    }
    probeTimer_.stop();
    if (status != QProcess::NormalExit || exitCode != 0) {
        probingCapabilities_.diagnostic =
            QStringLiteral("Could not probe wdotool: %1")
                .arg(QString::fromUtf8(
                         probeProcess_.readAllStandardError()).trimmed());
        finishProbe(probingCapabilities_);
        return;
    }
    if (probeStage_ == ProbeStage::Capabilities) {
        const QByteArray output = probeProcess_.readAllStandardOutput();
        QJsonParseError parseError;
        const auto reportDocument =
            QJsonDocument::fromJson(output, &parseError);
        if (parseError.error != QJsonParseError::NoError
            || !reportDocument.isObject()) {
            probingCapabilities_.diagnostic =
                QStringLiteral("wdotool returned an invalid capabilities report");
            finishProbe(probingCapabilities_);
            return;
        }
        const auto report = reportDocument.object();
        probingCapabilities_.available = true;
        probingCapabilities_.pointer = true;
        probingCapabilities_.keyboard = true;
        probingCapabilities_.absolutePointer = true;
        probingCapabilities_.scroll = true;
        probingCapabilities_.text = true;
        probingCapabilities_.backend =
            report.value(QStringLiteral("backend")).toString(
                report.value(QStringLiteral("selected_backend")).toString());
        probingCapabilities_.diagnostic = QString::fromUtf8(output).trimmed();
        finishProbe(probingCapabilities_);
        return;
    }

    probingCapabilities_.version =
        QString::fromUtf8(probeProcess_.readAllStandardOutput()).trimmed();
    const QRegularExpression versionPattern(
        QStringLiteral(R"((\d+)\.(\d+)\.(\d+))"));
    const auto match = versionPattern.match(probingCapabilities_.version);
    if (!match.hasMatch()
        || std::tuple{match.captured(1).toInt(), match.captured(2).toInt(),
                      match.captured(3).toInt()}
               < std::tuple{0, 5, 3}) {
        probingCapabilities_.diagnostic =
            QStringLiteral("wdotool 0.5.3 or newer is required; found %1")
                .arg(probingCapabilities_.version);
        finishProbe(probingCapabilities_);
        return;
    }
    probeStage_ = ProbeStage::Capabilities;
    probeProcess_.start(executable_, {QStringLiteral("capabilities")});
    probeTimer_.start(5000);
}

void WdotoolBackend::probeTimedOut()
{
    if (probeStage_ == ProbeStage::Idle) {
        return;
    }
    const ProbeStage timedOutStage = probeStage_;
    probeStage_ = ProbeStage::Idle;
    probeProcess_.kill();
    probingCapabilities_.diagnostic =
        timedOutStage == ProbeStage::Version
        ? QStringLiteral("wdotool --version timed out")
        : QStringLiteral(
              "wdotool capability detection timed out. Check portal consent "
              "and the compositor backend.");
    capabilities_ = probingCapabilities_;
    emit capabilitiesChanged(capabilities_);
}

void WdotoolBackend::finishProbe(
    const PlaybackCapabilities &capabilities)
{
    probeTimer_.stop();
    probeStage_ = ProbeStage::Idle;
    capabilities_ = capabilities;
    emit capabilitiesChanged(capabilities_);
    if (capabilities_.available) {
        maybeStartPrime();
    }
}

void WdotoolBackend::maybeStartPrime()
{
    const QString desktop =
        qEnvironmentVariable("XDG_CURRENT_DESKTOP").toLower();
    const bool wlrSession =
        desktop.contains(QStringLiteral("sway"))
        || desktop.contains(QStringLiteral("hyprland"))
        || !qEnvironmentVariable("SWAYSOCK").isEmpty()
        || !qEnvironmentVariable("HYPRLAND_INSTANCE_SIGNATURE").isEmpty();
    if (!capabilities_.available || !wlrSession
        || prime_.state() != QProcess::NotRunning) {
        return;
    }
    prime_.setProgram(executable_);
    prime_.setArguments({QStringLiteral("prime")});
    prime_.start();
}

QVector<ProcessCommand> WdotoolBackend::compileMacro(
    const MacroDocument &document,
    const QVector<ScreenSnapshot> &layout,
    QStringList *errors) const
{
    QVector<ProcessCommand> commands;
    const auto validation = validateScript(document);
    if (!validation.ok()) {
        if (errors) {
            errors->append(validation.errors);
        }
        return commands;
    }
    QStringList expansionErrors;
    const auto expanded = expandActions(document.actions, &expansionErrors);
    if (!expansionErrors.isEmpty()) {
        if (errors) {
            errors->append(expansionErrors);
        }
        return commands;
    }

    const int repeats = document.playback.untilStopped
        ? 1 : document.playback.repeatCount;
    for (int repeat = 0; repeat < repeats; ++repeat) {
        for (const auto &action : expanded) {
            ProcessCommand command;
            command.program = executable_;
            switch (action.type) {
            case ActionType::Delay:
                command.delayBeforeMs = std::max(
                    0, qRound(static_cast<double>(action.delayMs)
                              / document.playback.speed));
                commands.append(command);
                break;
            case ActionType::PointerMove: {
                const auto mapping = CoordinateMapper::map(action.position, layout);
                if (!mapping.global) {
                    if (errors) {
                        errors->append(mapping.error);
                    }
                    return {};
                }
                command.arguments = moveArguments(*mapping.global);
                commands.append(command);
                break;
            }
            case ActionType::MouseClick:
            case ActionType::MouseDoubleClick:
            case ActionType::MouseDown:
            case ActionType::MouseUp: {
                if (action.position.resolved) {
                    const auto mapping = CoordinateMapper::map(action.position, layout);
                    if (!mapping.global) {
                        if (errors) {
                            errors->append(mapping.error);
                        }
                        return {};
                    }
                    commands.append(
                        {executable_, moveArguments(*mapping.global), 0, {}, {}});
                }
                QString subcommand = QStringLiteral("click");
                if (action.type == ActionType::MouseDown) {
                    subcommand = QStringLiteral("mousedown");
                    command.pressedToken = mouseToken(action.mouseButton);
                } else if (action.type == ActionType::MouseUp) {
                    subcommand = QStringLiteral("mouseup");
                    command.releasedToken = mouseToken(action.mouseButton);
                }
                command.arguments =
                    {subcommand, QString::number(action.mouseButton)};
                commands.append(command);
                if (action.type == ActionType::MouseDoubleClick) {
                    commands.append({{}, {}, 50, {}, {}});
                    commands.append(command);
                }
                break;
            }
            case ActionType::Scroll: {
                if (action.position.resolved) {
                    const auto mapping = CoordinateMapper::map(action.position, layout);
                    if (!mapping.global) {
                        if (errors) {
                            errors->append(mapping.error);
                        }
                        return {};
                    }
                    commands.append(
                        {executable_, moveArguments(*mapping.global), 0, {}, {}});
                }
                command.arguments =
                    {QStringLiteral("scroll"),
                     QString::number(action.scrollX, 'f', 3),
                     QString::number(action.scrollY, 'f', 3)};
                commands.append(command);
                break;
            }
            case ActionType::KeyPress:
                command.arguments = {QStringLiteral("key"), action.chord};
                commands.append(command);
                break;
            case ActionType::KeyDown:
                command.arguments = {QStringLiteral("keydown"), action.chord};
                command.pressedToken = keyToken(action.chord);
                commands.append(command);
                break;
            case ActionType::KeyUp:
                command.arguments = {QStringLiteral("keyup"), action.chord};
                command.releasedToken = keyToken(action.chord);
                commands.append(command);
                break;
            case ActionType::TypeText:
                command.arguments =
                    {QStringLiteral("type"), QStringLiteral("--delay"),
                     QString::number(action.characterDelayMs), action.text};
                commands.append(command);
                break;
            case ActionType::Repeat:
                break;
            }
        }
    }
    return compactKeyReplaySegments(commands, executable_);
}

void WdotoolBackend::runMacro(const MacroDocument &document,
                              const QVector<ScreenSnapshot> &layout)
{
    if (busy_) {
        emit failed(QStringLiteral("Another playback job is already active"));
        return;
    }
    if (!capabilities_.available) {
        emit failed(capabilities_.diagnostic.isEmpty()
                        ? QStringLiteral("No wdotool playback backend is available")
                        : capabilities_.diagnostic);
        return;
    }
    QStringList errors;
    const auto compiled = compileMacro(document, layout, &errors);
    if (!errors.isEmpty()) {
        emit failed(errors.join(QStringLiteral("\n")));
        return;
    }
    if (compiled.isEmpty()) {
        emit failed(QStringLiteral("The macro has no playable actions"));
        return;
    }
    for (const auto &command : compiled) {
        queue_.enqueue(command);
    }
    loopCommands_ = document.playback.untilStopped ? compiled
                                                   : QVector<ProcessCommand>{};
    macroUntilStopped_ = document.playback.untilStopped;
    busy_ = true;
    cancelled_ = false;
    autoClick_ = false;
    completed_ = 0;
    total_ = macroUntilStopped_ ? -1 : queue_.size();
    emit started(document.name);
    runNext();
}

void WdotoolBackend::runAutoClick(const AutoClickConfig &config)
{
    if (busy_) {
        emit failed(QStringLiteral("Another playback job is already active"));
        return;
    }
    if (!capabilities_.available || !capabilities_.pointer) {
        emit failed(capabilities_.diagnostic.isEmpty()
                        ? QStringLiteral("Pointer injection is unavailable")
                        : capabilities_.diagnostic);
        return;
    }
    if (config.mouseButton < 1 || config.mouseButton > 32
        || config.intervalMs < 1 || config.varianceMs < 0
        || config.startDelayMs < 0
        || (!config.untilStopped && config.clickCount < 1)) {
        emit failed(QStringLiteral("The autoclicker settings are invalid"));
        return;
    }
    autoConfig_ = config;
    loopCommands_.clear();
    macroUntilStopped_ = false;
    remainingClicks_ = config.untilStopped ? -1 : config.clickCount;
    busy_ = true;
    cancelled_ = false;
    autoClick_ = true;
    autoSecondClick_ = false;
    completed_ = 0;
    total_ = config.untilStopped ? -1 : config.clickCount;
    emit started(QStringLiteral("Auto Clicker"));
    autoTimer_.start(config.startDelayMs);
}

void WdotoolBackend::autoClickTick()
{
    if (!busy_ || cancelled_ || !autoClick_) {
        return;
    }
    if (remainingClicks_ == 0) {
        setIdle(true);
        return;
    }
    ProcessCommand command{
        executable_,
        {QStringLiteral("click"), QString::number(autoConfig_.mouseButton)},
        0,
        {},
        {}};
    autoSecondClick_ = false;
    runCommand(command);
}

void WdotoolBackend::runNext()
{
    if (!busy_ || cancelled_) {
        return;
    }
    if (queue_.isEmpty()) {
        if (macroUntilStopped_ && !loopCommands_.isEmpty()) {
            for (const auto &command : loopCommands_) {
                queue_.enqueue(command);
            }
            QTimer::singleShot(0, this, &WdotoolBackend::runNext);
            return;
        }
        setIdle(true);
        return;
    }
    const ProcessCommand command = queue_.dequeue();
    if (command.delayBeforeMs > 0) {
        if (command.arguments.isEmpty()) {
            ++completed_;
            emit progress(completed_, total_);
            delayTimer_.start(command.delayBeforeMs);
        } else {
            delayTimer_.start(command.delayBeforeMs);
            queue_.prepend(command);
            queue_.head().delayBeforeMs = 0;
        }
        return;
    }
    if (command.arguments.isEmpty()) {
        ++completed_;
        emit progress(completed_, total_);
        runNext();
        return;
    }
    runCommand(command);
}

void WdotoolBackend::runCommand(const ProcessCommand &command)
{
    if (!command.pressedToken.isEmpty()) {
        pressed_.insert(command.pressedToken);
    }
    currentReleasedToken_ = command.releasedToken;
    QStringList arguments = command.arguments;
    if (!command.replayTrace.isEmpty()) {
        activeTrace_ = std::make_unique<QTemporaryFile>(
            QDir::tempPath()
            + QStringLiteral("/linuxautoclicker-replay-XXXXXX.json"));
        activeTrace_->setAutoRemove(true);
        if (!activeTrace_->open()
            || activeTrace_->write(command.replayTrace)
                   != command.replayTrace.size()
            || !activeTrace_->flush()) {
            activeTrace_.reset();
            setIdle(false);
            emit failed(QStringLiteral("Could not create a temporary replay trace"));
            return;
        }
        activeTrace_->close();
        arguments = {QStringLiteral("replay"), activeTrace_->fileName()};
    }
    process_.setProgram(command.program.isEmpty() ? executable_ : command.program);
    process_.setArguments(arguments);
    process_.start();
}

void WdotoolBackend::processFinished(int exitCode, QProcess::ExitStatus status)
{
    if (!busy_) {
        return;
    }
    if (cancelled_) {
        return;
    }
    if (status != QProcess::NormalExit || exitCode != 0) {
        const QString error =
            QString::fromUtf8(process_.readAllStandardError()).trimmed();
        activeTrace_.reset();
        setIdle(false);
        emit failed(error.isEmpty()
                        ? QStringLiteral("wdotool exited with code %1").arg(exitCode)
                        : error);
        return;
    }
    activeTrace_.reset();
    if (!currentReleasedToken_.isEmpty()) {
        pressed_.remove(currentReleasedToken_);
        currentReleasedToken_.clear();
    }

    if (autoClick_) {
        if (autoConfig_.doubleClick && !autoSecondClick_) {
            autoSecondClick_ = true;
            ProcessCommand second{
                executable_,
                {QStringLiteral("click"), QString::number(autoConfig_.mouseButton)},
                50,
                {},
                {}};
            queue_.enqueue(second);
            runNext();
            return;
        }
        autoSecondClick_ = false;
        ++completed_;
        emit progress(completed_, total_);
        if (remainingClicks_ > 0) {
            --remainingClicks_;
        }
        if (!queue_.isEmpty()) {
            runNext();
            return;
        }
        if (remainingClicks_ == 0) {
            setIdle(true);
            return;
        }
        autoTimer_.start(
            intervals_.next(autoConfig_.intervalMs, autoConfig_.varianceMs));
        return;
    }
    ++completed_;
    emit progress(completed_, total_);
    runNext();
}

void WdotoolBackend::cancel()
{
    if (!busy_) {
        return;
    }
    cancelled_ = true;
    delayTimer_.stop();
    autoTimer_.stop();
    queue_.clear();
    loopCommands_.clear();
    if (process_.state() != QProcess::NotRunning) {
        process_.kill();
        process_.waitForFinished(500);
    }
    activeTrace_.reset();
    cleanupPressed();
    setIdle(true);
}

void WdotoolBackend::cleanupPressed()
{
    const auto tokens = pressed_;
    pressed_.clear();
    for (const auto &token : tokens) {
        QStringList arguments;
        if (token.startsWith(QStringLiteral("mouse:"))) {
            arguments = {QStringLiteral("mouseup"),
                         token.sliced(QStringLiteral("mouse:").size())};
        } else if (token.startsWith(QStringLiteral("key:"))) {
            arguments = {QStringLiteral("keyup"),
                         token.sliced(QStringLiteral("key:").size())};
        }
        if (!arguments.isEmpty()) {
            QProcess::startDetached(executable_, arguments);
        }
    }
}

void WdotoolBackend::setIdle(bool emitFinishedSignal)
{
    delayTimer_.stop();
    autoTimer_.stop();
    queue_.clear();
    loopCommands_.clear();
    cleanupPressed();
    busy_ = false;
    autoClick_ = false;
    macroUntilStopped_ = false;
    currentReleasedToken_.clear();
    remainingClicks_ = 0;
    if (emitFinishedSignal) {
        emit finished();
    }
}

} // namespace lac
