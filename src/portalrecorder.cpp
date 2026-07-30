#include "linuxautoclicker/portalrecorder.h"

#include "linuxautoclicker/script.h"

#include <QDir>
#include <QFile>
#include <QTemporaryFile>
#include <QTimer>

#ifdef Q_OS_UNIX
#include <csignal>
#include <sys/types.h>
#endif

namespace lac {

WdotoolRecorder::WdotoolRecorder(QString executable, QObject *parent)
    : IRecorderBackend(parent)
    , executable_(std::move(executable))
{
    connect(&process_, &QProcess::started,
            this, &IRecorderBackend::recordingStarted);
    connect(&process_, &QProcess::finished,
            this, &WdotoolRecorder::processFinished);
    connect(&process_, &QProcess::errorOccurred, this,
            [this](QProcess::ProcessError error) {
                if (error == QProcess::FailedToStart && recording_) {
                    recording_ = false;
                    QFile::remove(tracePath_);
                    tracePath_.clear();
                    emit recordingError(process_.errorString());
                }
            });
}

WdotoolRecorder::~WdotoolRecorder()
{
    recording_ = false;
    if (process_.state() != QProcess::NotRunning) {
        process_.kill();
        process_.waitForFinished(500);
    }
    if (!tracePath_.isEmpty()) {
        QFile::remove(tracePath_);
    }
}

void WdotoolRecorder::setFilters(const EventFilters &filters)
{
    filters_ = filters;
}

void WdotoolRecorder::setSuppressedChord(const QString &chord)
{
    suppressedChord_ = chord.trimmed();
}

void WdotoolRecorder::setScreenLayout(const QVector<ScreenSnapshot> &layout)
{
    layout_ = layout;
}

void WdotoolRecorder::refreshDevices()
{
}

void WdotoolRecorder::startRecording()
{
    if (recording_) {
        emit recordingError(QStringLiteral("Recording is already active"));
        return;
    }
    QTemporaryFile trace(
        QDir::tempPath() + QStringLiteral("/linuxautoclicker-record-XXXXXX.json"));
    trace.setAutoRemove(false);
    if (!trace.open()) {
        emit recordingError(trace.errorString());
        return;
    }
    tracePath_ = trace.fileName();
    trace.close();
    recording_ = true;
    stopping_ = false;
    process_.start(
        executable_,
        {QStringLiteral("record"), QStringLiteral("--backend"),
         QStringLiteral("auto"), QStringLiteral("--output"), tracePath_});
}

void WdotoolRecorder::pauseRecording(bool paused)
{
    if (paused) {
        emit recordingError(
            QStringLiteral("Portal recording cannot be paused by this backend"));
    }
}

void WdotoolRecorder::stopRecording()
{
    if (!recording_) {
        return;
    }
    stopping_ = true;
    // `wdotool record` only writes its trace when it is interrupted the way a
    // terminal would interrupt it. On SIGTERM it dies without creating the
    // output file at all, which loses the whole recording.
#ifdef Q_OS_UNIX
    if (process_.processId() > 0) {
        ::kill(static_cast<pid_t>(process_.processId()), SIGINT);
    } else {
        process_.terminate();
    }
#else
    process_.terminate();
#endif
    QTimer::singleShot(1500, this, [this] {
        if (process_.state() != QProcess::NotRunning) {
            process_.kill();
        }
    });
}

void WdotoolRecorder::processFinished(
    int exitCode, QProcess::ExitStatus status)
{
    if (!recording_) {
        return;
    }
    recording_ = false;
    QFile file(tracePath_);
    if (!file.open(QIODevice::ReadOnly) || file.size() == 0) {
        const QString details =
            QString::fromUtf8(process_.readAllStandardError()).trimmed();
        QFile::remove(tracePath_);
        tracePath_.clear();
        emit recordingError(
            details.isEmpty()
                ? QStringLiteral("The portal recorder produced no readable trace")
                : details);
        return;
    }
    const auto imported = importWdotoolTrace(
        file.readAll(), QStringLiteral("Recorded macro"), layout_);
    file.close();
    QFile::remove(tracePath_);
    tracePath_.clear();
    if (!imported.document) {
        emit recordingError(
            imported.validation.errors.join(QLatin1Char('\n')));
        return;
    }
    if (!stopping_
        && (status != QProcess::NormalExit || exitCode != 0)) {
        emit recordingError(
            QStringLiteral("Portal recording exited unexpectedly"));
        return;
    }

    QVector<Action> filtered;
    for (const auto &action : imported.document->actions) {
        const bool keyboardAction =
            action.type == ActionType::KeyPress
            || action.type == ActionType::KeyDown
            || action.type == ActionType::KeyUp
            || action.type == ActionType::TypeText;
        const bool buttonAction =
            action.type == ActionType::MouseClick
            || action.type == ActionType::MouseDoubleClick
            || action.type == ActionType::MouseDown
            || action.type == ActionType::MouseUp;
        const bool motionAction = action.type == ActionType::PointerMove;
        const bool scrollAction = action.type == ActionType::Scroll;
        if ((keyboardAction && !filters_.keyboard)
            || (buttonAction && !filters_.mouseButtons)
            || (motionAction && !filters_.pointerMotion)
            || (scrollAction && !filters_.scroll)) {
            continue;
        }
        if (keyboardAction
            && action.chord.compare(
                   suppressedChord_, Qt::CaseInsensitive)
                   == 0) {
            continue;
        }
        filtered.append(action);
    }
    stopping_ = false;
    emit recordingStopped(filtered);
}

} // namespace lac
