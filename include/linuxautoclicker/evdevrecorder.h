#pragma once

#include "linuxautoclicker/automation.h"

#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QPointF>
#include <QSocketNotifier>

#include <memory>
#include <vector>

namespace lac {

struct InputDevice {
    QString path;
    QString name;
    quint16 vendor = 0;
    quint16 product = 0;
    bool keyboard = false;
    bool pointer = false;
    bool buttons = false;
    bool scroll = false;
    bool readable = false;
};

struct EventFilters {
    bool keyboard = true;
    bool mouseButtons = true;
    bool pointerMotion = true;
    bool scroll = true;
};

struct RecordedEvent {
    quint16 type = 0;
    quint16 code = 0;
    qint32 value = 0;
    qint64 timestampMs = 0;
    // Compositor-global pointer position sampled when the event was captured.
    // evdev itself only reports relative motion, so this comes from the
    // cursor-position provider and is absent when no source is available.
    bool hasPosition = false;
    QPointF globalPosition;
};

class EvdevRecorder final : public IRecorderBackend {
    Q_OBJECT
public:
    explicit EvdevRecorder(QObject *parent = nullptr);
    ~EvdevRecorder() override;

    [[nodiscard]] QList<InputDevice> devices() const;
    void setSelectedDevices(const QStringList &paths);
    void setFilters(const EventFilters &filters);
    void setSuppressedCodes(const QSet<quint16> &codes);
    void setCursorPositionProvider(const ICursorPositionProvider *provider);
    void setScreenLayout(const QVector<ScreenSnapshot> &layout);
    [[nodiscard]] static QVector<Action> normalize(
        const QVector<RecordedEvent> &events,
        const EventFilters &filters,
        const QSet<quint16> &suppressedCodes = {},
        const QVector<ScreenSnapshot> &layout = {});
    [[nodiscard]] static std::optional<quint16> keyCodeFromName(
        const QString &name);

public slots:
    void refreshDevices() override;
    void startRecording() override;
    void pauseRecording(bool paused) override;
    void stopRecording() override;

signals:
    void devicesChanged(const QList<lac::InputDevice> &devices);

private:
    struct OpenDevice;
    void drainDevice(OpenDevice *device);
    void closeDevices();
    void stampPosition(RecordedEvent &event, bool forceSample);

    QList<InputDevice> devices_;
    QStringList selected_;
    EventFilters filters_;
    QSet<quint16> suppressedCodes_;
    QVector<RecordedEvent> events_;
    std::vector<std::unique_ptr<OpenDevice>> openDevices_;
    QElapsedTimer clock_;
    const ICursorPositionProvider *cursor_ = nullptr;
    QVector<ScreenSnapshot> layout_;
    QPointF lastPosition_;
    bool hasLastPosition_ = false;
    qint64 lastSampleMs_ = 0;
    qint64 firstEventUs_ = 0;
    bool recording_ = false;
    bool paused_ = false;
};

} // namespace lac

Q_DECLARE_METATYPE(lac::InputDevice)
Q_DECLARE_METATYPE(QList<lac::InputDevice>)
