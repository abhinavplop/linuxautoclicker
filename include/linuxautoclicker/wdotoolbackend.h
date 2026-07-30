#pragma once

#include "linuxautoclicker/automation.h"

#include <QElapsedTimer>
#include <QProcess>
#include <QQueue>
#include <QSet>
#include <QTimer>

#include <memory>

class QTemporaryFile;

namespace lac {

struct ProcessCommand {
    ProcessCommand() = default;
    ProcessCommand(QString programValue,
                   QStringList argumentValues = {},
                   int delayValue = 0,
                   QString pressedValue = {},
                   QString releasedValue = {})
        : program(std::move(programValue))
        , arguments(std::move(argumentValues))
        , delayBeforeMs(delayValue)
        , pressedToken(std::move(pressedValue))
        , releasedToken(std::move(releasedValue))
    {
    }

    QString program;
    QStringList arguments;
    int delayBeforeMs = 0;
    QString pressedToken;
    QString releasedToken;
    QByteArray replayTrace;
};

class WdotoolBackend final : public IPlaybackBackend {
    Q_OBJECT
public:
    explicit WdotoolBackend(QString executable = QStringLiteral("wdotool"),
                            QObject *parent = nullptr);
    ~WdotoolBackend() override;

    [[nodiscard]] PlaybackCapabilities capabilities() const override;
    [[nodiscard]] bool isBusy() const override;
    [[nodiscard]] QVector<ProcessCommand> compileMacro(
        const MacroDocument &document,
        const QVector<ScreenSnapshot> &layout,
        QStringList *errors = nullptr) const;

public slots:
    void probe() override;
    void runAutoClick(const AutoClickConfig &config) override;
    void runMacro(const MacroDocument &document,
                  const QVector<ScreenSnapshot> &layout) override;
    void cancel() override;

private slots:
    void probeFinished(int exitCode, QProcess::ExitStatus status);
    void probeTimedOut();
    void runNext();
    void processFinished(int exitCode, QProcess::ExitStatus status);
    void autoClickTick();

private:
    void setIdle(bool emitFinished);
    void cleanupPressed();
    void runCommand(const ProcessCommand &command);
    void maybeStartPrime();
    void finishProbe(const PlaybackCapabilities &capabilities);

    QString executable_;
    PlaybackCapabilities capabilities_;
    QProcess process_;
    QProcess prime_;
    QProcess probeProcess_;
    QQueue<ProcessCommand> queue_;
    QVector<ProcessCommand> loopCommands_;
    QTimer delayTimer_;
    QTimer autoTimer_;
    QTimer probeTimer_;
    IntervalGenerator intervals_;
    QSet<QString> pressed_;
    bool busy_ = false;
    bool cancelled_ = false;
    bool autoClick_ = false;
    bool autoSecondClick_ = false;
    bool macroUntilStopped_ = false;
    qint64 completed_ = 0;
    qint64 total_ = 0;
    qint64 remainingClicks_ = 0;
    AutoClickConfig autoConfig_;
    QString currentReleasedToken_;
    std::unique_ptr<QTemporaryFile> activeTrace_;

    enum class ProbeStage { Idle, Version, Capabilities };
    ProbeStage probeStage_ = ProbeStage::Idle;
    PlaybackCapabilities probingCapabilities_;
};

} // namespace lac
