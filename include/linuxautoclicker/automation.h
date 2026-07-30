#pragma once

#include "linuxautoclicker/script.h"

#include <QObject>
#include <QStringList>

#include <random>

namespace lac {

struct PlaybackCapabilities {
    bool available = false;
    bool pointer = false;
    bool keyboard = false;
    bool absolutePointer = false;
    bool scroll = false;
    bool text = false;
    QString backend;
    QString version;
    QString diagnostic;
};

struct AutoClickConfig {
    int mouseButton = 1;
    bool doubleClick = false;
    int intervalMs = 100;
    int varianceMs = 0;
    int startDelayMs = 0;
    bool untilStopped = true;
    int clickCount = 1;
};

class IntervalGenerator final {
public:
    explicit IntervalGenerator(quint32 seed = std::random_device{}());
    [[nodiscard]] int next(int baseMs, int varianceMs);

private:
    std::mt19937 generator_;
};

class IPlaybackBackend : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    ~IPlaybackBackend() override = default;

    [[nodiscard]] virtual PlaybackCapabilities capabilities() const = 0;
    [[nodiscard]] virtual bool isBusy() const = 0;

public slots:
    virtual void probe() = 0;
    virtual void runAutoClick(const AutoClickConfig &config) = 0;
    virtual void runMacro(const MacroDocument &document,
                          const QVector<ScreenSnapshot> &layout) = 0;
    virtual void cancel() = 0;

signals:
    void capabilitiesChanged(const lac::PlaybackCapabilities &capabilities);
    void started(const QString &description);
    void finished();
    void failed(const QString &message);
    void progress(qint64 completed, qint64 total);
};

struct RecorderCapabilities {
    bool portalAvailable = false;
    bool evdevAvailable = false;
    QString diagnostic;
};

class IRecorderBackend : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    ~IRecorderBackend() override = default;

public slots:
    virtual void refreshDevices() = 0;
    virtual void startRecording() = 0;
    virtual void pauseRecording(bool paused) = 0;
    virtual void stopRecording() = 0;

signals:
    void recordingStarted();
    void recordingStopped(const QVector<lac::Action> &actions);
    void recordingError(const QString &message);
    void eventCaptured(qint64 eventCount);
};

class IHotkeyProvider : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    ~IHotkeyProvider() override = default;
    [[nodiscard]] virtual bool available() const = 0;
    [[nodiscard]] virtual QString diagnostic() const = 0;

public slots:
    virtual void registerDefaults() = 0;

signals:
    void activated(const QString &actionId);
    void availabilityChanged();
};

class ICursorPositionProvider {
public:
    virtual ~ICursorPositionProvider() = default;
    [[nodiscard]] virtual std::optional<QPointF> currentPosition() const = 0;
    [[nodiscard]] virtual QString diagnostic() const = 0;
};

} // namespace lac

Q_DECLARE_METATYPE(lac::PlaybackCapabilities)
Q_DECLARE_METATYPE(lac::Action)
Q_DECLARE_METATYPE(QVector<lac::Action>)

