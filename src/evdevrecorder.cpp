#include "linuxautoclicker/evdevrecorder.h"

#include "linuxautoclicker/coordinates.h"

#include <libevdev/libevdev.h>
#include <xkbcommon/xkbcommon.h>

#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <unistd.h>

#include <QDir>

#include <algorithm>
#include <cerrno>
#include <limits>

namespace lac {
namespace {

// How often the pointer position may be sampled while the pointer is moving.
// Every sample costs a round trip to the compositor, and a motion burst is
// only ever collapsed into a single move action anyway.
constexpr qint64 kMotionSampleIntervalMs = 50;

// A press and release closer together than this is one click; anything longer
// was a deliberate hold or drag and stays a separate press and release.
constexpr qint64 kMaxClickHoldMs = 400;

bool isMouseButton(quint16 code)
{
    return code >= BTN_MOUSE && code <= BTN_TASK;
}

// Touchpads and tablets report which tool is in contact (BTN_TOUCH,
// BTN_TOOL_FINGER, BTN_TOOL_DOUBLETAP …) alongside the button that was
// actually pressed. Those are device state, not something the user pressed, so
// recording them turns a single tap into a handful of bogus key actions.
bool isToolState(quint16 code)
{
    return code >= BTN_DIGI && code <= BTN_TOOL_QUADTAP;
}

bool isModifier(quint16 code)
{
    return code == KEY_LEFTCTRL || code == KEY_RIGHTCTRL
        || code == KEY_LEFTSHIFT || code == KEY_RIGHTSHIFT
        || code == KEY_LEFTALT || code == KEY_RIGHTALT
        || code == KEY_LEFTMETA || code == KEY_RIGHTMETA;
}

int mouseButtonNumber(quint16 code)
{
    switch (code) {
    case BTN_LEFT: return 1;
    case BTN_MIDDLE: return 2;
    case BTN_RIGHT: return 3;
    case BTN_SIDE: return 8;
    case BTN_EXTRA: return 9;
    default: return std::max(1, static_cast<int>(code - BTN_MOUSE + 1));
    }
}

QString chordForCode(quint16 code)
{
    const char *name = libevdev_event_code_get_name(EV_KEY, code);
    QString value = name ? QString::fromLatin1(name).toLower()
                         : QStringLiteral("code:%1").arg(code);
    value.remove(QStringLiteral("key_"));
    static const QHash<QString, QString> replacements{
        {QStringLiteral("leftctrl"), QStringLiteral("ctrl")},
        {QStringLiteral("rightctrl"), QStringLiteral("ctrl")},
        {QStringLiteral("leftshift"), QStringLiteral("shift")},
        {QStringLiteral("rightshift"), QStringLiteral("shift")},
        {QStringLiteral("leftalt"), QStringLiteral("alt")},
        {QStringLiteral("rightalt"), QStringLiteral("altgr")},
        {QStringLiteral("leftmeta"), QStringLiteral("super")},
        {QStringLiteral("rightmeta"), QStringLiteral("super")},
        {QStringLiteral("space"), QStringLiteral("space")},
        {QStringLiteral("enter"), QStringLiteral("Return")},
        {QStringLiteral("esc"), QStringLiteral("Escape")},
    };
    value = replacements.value(value, value);
    const QByteArray candidate = value.toLatin1();
    const xkb_keysym_t symbol = xkb_keysym_from_name(
        candidate.constData(), XKB_KEYSYM_CASE_INSENSITIVE);
    if (symbol != XKB_KEY_NoSymbol) {
        char normalized[128]{};
        if (xkb_keysym_get_name(symbol, normalized, sizeof(normalized)) > 0) {
            return QString::fromLatin1(normalized);
        }
    }
    return value;
}

// evdev reports a press and a release; a macro wants the click. Collapse a
// press that is immediately undone by its own release into one action, leaving
// genuine holds and drags (anything with motion or a long pause between the
// two) as the separate press and release they were.
QVector<Action> coalescePressRelease(const QVector<Action> &actions)
{
    QVector<Action> result;
    result.reserve(actions.size());
    // Waiting twice in a row is one wait; keeping them apart only makes the
    // recorded macro harder to read.
    const auto append = [&result](const Action &action) {
        if (action.type == ActionType::Delay && !result.isEmpty()
            && result.last().type == ActionType::Delay) {
            result.last().delayMs += action.delayMs;
            return;
        }
        result.append(action);
    };
    for (qsizetype index = 0; index < actions.size(); ++index) {
        const Action &press = actions.at(index);
        const bool mouse = press.type == ActionType::MouseDown;
        const bool key = press.type == ActionType::KeyDown;
        if (!mouse && !key) {
            append(press);
            continue;
        }
        qsizetype cursor = index + 1;
        qint64 heldMs = 0;
        while (cursor < actions.size()
               && actions.at(cursor).type == ActionType::Delay) {
            heldMs += actions.at(cursor).delayMs;
            ++cursor;
        }
        const bool released =
            cursor < actions.size() && heldMs <= kMaxClickHoldMs
            && ((mouse && actions.at(cursor).type == ActionType::MouseUp
                 && actions.at(cursor).mouseButton == press.mouseButton)
                || (key && actions.at(cursor).type == ActionType::KeyUp
                    && actions.at(cursor).chord == press.chord));
        if (!released) {
            append(press);
            continue;
        }
        Action combined = press;
        combined.type = mouse ? ActionType::MouseClick : ActionType::KeyPress;
        append(combined);
        // Keep the timeline honest: the time the button was held becomes a
        // delay after the click rather than disappearing from the macro.
        if (heldMs > 0) {
            Action held;
            held.type = ActionType::Delay;
            held.delayMs = heldMs;
            append(held);
        }
        index = cursor;
    }
    return result;
}

bool eventAllowed(const RecordedEvent &event, const EventFilters &filters)
{
    if (event.type == EV_KEY) {
        if (isToolState(event.code)) {
            return false;
        }
        return isMouseButton(event.code) ? filters.mouseButtons : filters.keyboard;
    }
    if (event.type == EV_REL) {
        if (event.code == REL_X || event.code == REL_Y) {
            return filters.pointerMotion;
        }
        if (event.code == REL_WHEEL || event.code == REL_HWHEEL
            || event.code == REL_WHEEL_HI_RES
            || event.code == REL_HWHEEL_HI_RES) {
            return filters.scroll;
        }
    }
    return false;
}

} // namespace

struct EvdevRecorder::OpenDevice {
    int fd = -1;
    libevdev *device = nullptr;
    std::unique_ptr<QSocketNotifier> notifier;

    ~OpenDevice()
    {
        notifier.reset();
        if (device) {
            libevdev_free(device);
        }
        if (fd >= 0) {
            ::close(fd);
        }
    }
};

EvdevRecorder::EvdevRecorder(QObject *parent)
    : IRecorderBackend(parent)
{
}

EvdevRecorder::~EvdevRecorder()
{
    closeDevices();
}

QList<InputDevice> EvdevRecorder::devices() const
{
    return devices_;
}

void EvdevRecorder::setSelectedDevices(const QStringList &paths)
{
    selected_ = paths;
}

void EvdevRecorder::setFilters(const EventFilters &filters)
{
    filters_ = filters;
}

void EvdevRecorder::setSuppressedCodes(const QSet<quint16> &codes)
{
    suppressedCodes_ = codes;
}

void EvdevRecorder::setCursorPositionProvider(
    const ICursorPositionProvider *provider)
{
    cursor_ = provider;
}

void EvdevRecorder::setScreenLayout(const QVector<ScreenSnapshot> &layout)
{
    layout_ = layout;
}

void EvdevRecorder::refreshDevices()
{
    devices_.clear();
    QDir directory(QStringLiteral("/dev/input"));
    const auto entries = directory.entryInfoList(
        {QStringLiteral("event*")}, QDir::System | QDir::Files, QDir::Name);
    for (const auto &entry : entries) {
        InputDevice info;
        info.path = entry.absoluteFilePath();
        const int fd = ::open(info.path.toLocal8Bit().constData(),
                              O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            info.name = entry.fileName();
            info.readable = false;
            devices_.append(info);
            continue;
        }
        libevdev *device = nullptr;
        if (libevdev_new_from_fd(fd, &device) < 0 || !device) {
            ::close(fd);
            continue;
        }
        info.name = QString::fromLocal8Bit(libevdev_get_name(device));
        info.vendor = static_cast<quint16>(libevdev_get_id_vendor(device));
        info.product = static_cast<quint16>(libevdev_get_id_product(device));
        info.keyboard =
            libevdev_has_event_code(device, EV_KEY, KEY_A)
            && libevdev_has_event_code(device, EV_KEY, KEY_ENTER);
        info.pointer =
            libevdev_has_event_code(device, EV_REL, REL_X)
            || libevdev_has_event_code(device, EV_ABS, ABS_X);
        info.buttons =
            libevdev_has_event_code(device, EV_KEY, BTN_LEFT)
            || libevdev_has_event_code(device, EV_KEY, BTN_RIGHT);
        info.scroll =
            libevdev_has_event_code(device, EV_REL, REL_WHEEL)
            || libevdev_has_event_code(device, EV_REL, REL_HWHEEL);
        info.readable = true;
        devices_.append(info);
        libevdev_free(device);
        ::close(fd);
    }
    emit devicesChanged(devices_);
}

void EvdevRecorder::startRecording()
{
    if (recording_) {
        emit recordingError(QStringLiteral("Recording is already active"));
        return;
    }
    events_.clear();
    openDevices_.clear();
    QStringList failures;
    const QStringList targets = selected_.isEmpty()
        ? [&] {
              QStringList readable;
              for (const auto &device : devices_) {
                  if (device.readable) {
                      readable.append(device.path);
                  }
              }
              return readable;
          }()
        : selected_;

    for (const auto &path : targets) {
        auto openDevice = std::make_unique<OpenDevice>();
        openDevice->fd =
            ::open(path.toLocal8Bit().constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (openDevice->fd < 0
            || libevdev_new_from_fd(openDevice->fd, &openDevice->device) < 0) {
            failures.append(QStringLiteral("%1: %2")
                                .arg(path, QString::fromLocal8Bit(strerror(errno))));
            continue;
        }
        OpenDevice *raw = openDevice.get();
        openDevice->notifier =
            std::make_unique<QSocketNotifier>(openDevice->fd, QSocketNotifier::Read, this);
        connect(openDevice->notifier.get(), &QSocketNotifier::activated,
                this, [this, raw] { drainDevice(raw); });
        openDevices_.push_back(std::move(openDevice));
    }
    if (openDevices_.empty()) {
        emit recordingError(
            failures.isEmpty()
                ? QStringLiteral("No readable input devices are selected")
                : QStringLiteral("Could not open input devices:\n%1")
                      .arg(failures.join(QLatin1Char('\n'))));
        return;
    }
    clock_.start();
    hasLastPosition_ = false;
    lastSampleMs_ = 0;
    firstEventUs_ = 0;
    if (cursor_) {
        if (const auto position = cursor_->currentPosition()) {
            lastPosition_ = *position;
            hasLastPosition_ = true;
        }
    }
    paused_ = false;
    recording_ = true;
    emit recordingStarted();
}

void EvdevRecorder::pauseRecording(bool paused)
{
    paused_ = paused;
}

void EvdevRecorder::stopRecording()
{
    if (!recording_) {
        return;
    }
    recording_ = false;
    closeDevices();
    emit recordingStopped(
        normalize(events_, filters_, suppressedCodes_, layout_));
}

void EvdevRecorder::stampPosition(RecordedEvent &event, bool forceSample)
{
    if (!cursor_) {
        return;
    }
    const bool due =
        forceSample || !hasLastPosition_
        || event.timestampMs - lastSampleMs_ >= kMotionSampleIntervalMs;
    if (due) {
        if (const auto position = cursor_->currentPosition()) {
            lastPosition_ = *position;
            hasLastPosition_ = true;
        }
        lastSampleMs_ = event.timestampMs;
    }
    event.hasPosition = hasLastPosition_;
    event.globalPosition = lastPosition_;
}

void EvdevRecorder::drainDevice(OpenDevice *device)
{
    if (!device || !recording_) {
        return;
    }
    input_event event{};
    const auto capture = [this](const input_event &input) {
        if (paused_) {
            return;
        }
        RecordedEvent captured;
        captured.type = static_cast<quint16>(input.type);
        captured.code = static_cast<quint16>(input.code);
        captured.value = static_cast<qint32>(input.value);
        if (!eventAllowed(captured, filters_)) {
            return;
        }
        // Timestamps come from the kernel rather than from the wall clock, so
        // the time spent sampling the pointer position below cannot smear the
        // timing of the events that follow it.
        const qint64 eventUs =
            static_cast<qint64>(input.time.tv_sec) * 1'000'000 + input.time.tv_usec;
        if (firstEventUs_ == 0) {
            firstEventUs_ = eventUs;
        }
        captured.timestampMs = eventUs >= firstEventUs_
            ? (eventUs - firstEventUs_) / 1000
            : clock_.elapsed();

        const bool pointerButton =
            captured.type == EV_KEY && isMouseButton(captured.code);
        const bool motion =
            captured.type == EV_REL
            && (captured.code == REL_X || captured.code == REL_Y);
        const bool scroll = captured.type == EV_REL && !motion;
        if (pointerButton || motion || scroll) {
            stampPosition(captured, pointerButton || scroll);
        }
        events_.append(captured);
        emit eventCaptured(events_.size());
    };

    int status = 0;
    while ((status = libevdev_next_event(
                device->device, LIBEVDEV_READ_FLAG_NORMAL, &event))
           >= 0) {
        if (status == LIBEVDEV_READ_STATUS_SUCCESS) {
            capture(event);
        } else if (status == LIBEVDEV_READ_STATUS_SYNC) {
            do {
                capture(event);
                status = libevdev_next_event(
                    device->device, LIBEVDEV_READ_FLAG_SYNC, &event);
            } while (status == LIBEVDEV_READ_STATUS_SYNC);
        }
    }
    if (status == -ENODEV) {
        emit recordingError(
            QStringLiteral("An input device disconnected while recording"));
        stopRecording();
    } else if (status != -EAGAIN) {
        emit recordingError(
            QStringLiteral("Input capture failed: %1")
                .arg(QString::fromLocal8Bit(strerror(-status))));
        stopRecording();
    }
}

void EvdevRecorder::closeDevices()
{
    openDevices_.clear();
}

QVector<Action> EvdevRecorder::normalize(
    const QVector<RecordedEvent> &events,
    const EventFilters &filters,
    const QSet<quint16> &suppressedCodes,
    const QVector<ScreenSnapshot> &layout)
{
    QVector<Action> actions;
    qint64 previousTime = 0;
    double relativeX = 0;
    double relativeY = 0;
    bool motionHasPosition = false;
    QPointF motionPosition;
    QPointF lastMoveTarget;
    QString lastMoveScreen;
    bool hasLastMoveTarget = false;
    QSet<qsizetype> suppressedIndices;

    // Remove the complete shortcut chord, including modifiers pressed before
    // the trigger and released after it. This avoids leaking Ctrl/Shift holds
    // into the resulting macro when the global recording toggle is captured.
    for (qsizetype index = 0; index < events.size(); ++index) {
        const auto &event = events.at(index);
        if (event.type != EV_KEY || event.value != 1
            || !suppressedCodes.contains(event.code)) {
            continue;
        }
        suppressedIndices.insert(index);
        QSet<quint16> chordModifiers;
        QSet<quint16> releasedBeforeTrigger;
        for (qsizetype prior = index; prior-- > 0;) {
            const auto &candidate = events.at(prior);
            if (event.timestampMs - candidate.timestampMs > 1000) {
                break;
            }
            if (candidate.type == EV_KEY && isModifier(candidate.code)) {
                if (candidate.value == 0) {
                    releasedBeforeTrigger.insert(candidate.code);
                } else if (candidate.value == 1
                           && releasedBeforeTrigger.contains(candidate.code)) {
                    releasedBeforeTrigger.remove(candidate.code);
                } else if (candidate.value == 1) {
                    chordModifiers.insert(candidate.code);
                    suppressedIndices.insert(prior);
                }
            }
        }
        QSet<quint16> pendingReleases = chordModifiers;
        bool triggerReleased = false;
        for (qsizetype following = index + 1;
             following < events.size(); ++following) {
            const auto &candidate = events.at(following);
            if (candidate.type != EV_KEY) {
                continue;
            }
            if (candidate.code == event.code) {
                suppressedIndices.insert(following);
                if (candidate.value == 0) {
                    triggerReleased = true;
                }
            } else if (chordModifiers.contains(candidate.code)) {
                suppressedIndices.insert(following);
                if (candidate.value == 0) {
                    pendingReleases.remove(candidate.code);
                }
            }
            if (triggerReleased && pendingReleases.isEmpty()) {
                break;
            }
        }
    }

    const auto flushMotion = [&] {
        if (qFuzzyIsNull(relativeX) && qFuzzyIsNull(relativeY)) {
            return;
        }
        Action movement;
        movement.type = ActionType::PointerMove;
        if (motionHasPosition) {
            // The sampled position is where the burst of relative motion
            // ended, which is exactly the target of the move action.
            movement.position = CoordinateMapper::resolve(motionPosition, layout);
        }
        const QPointF accumulated{relativeX, relativeY};
        relativeX = 0;
        relativeY = 0;
        motionHasPosition = false;
        if (movement.position.resolved) {
            // Sampling the compositor is throttled, so two quick bursts can
            // report the same target. Moving there twice is just noise.
            if (hasLastMoveTarget && lastMoveTarget == movement.position.local
                && lastMoveScreen == movement.position.screenId) {
                return;
            }
            lastMoveTarget = movement.position.local;
            lastMoveScreen = movement.position.screenId;
            hasLastMoveTarget = true;
        } else {
            movement.position.local = accumulated;
            movement.position.resolved = false;
        }
        actions.append(movement);
    };

    for (qsizetype eventIndex = 0; eventIndex < events.size(); ++eventIndex) {
        const auto &event = events.at(eventIndex);
        if (!eventAllowed(event, filters)) {
            continue;
        }
        if (suppressedIndices.contains(eventIndex)) {
            continue;
        }
        const bool relativeMotion =
            event.type == EV_REL
            && (event.code == REL_X || event.code == REL_Y);
        const bool motionPending =
            !qFuzzyIsNull(relativeX) || !qFuzzyIsNull(relativeY);
        const qint64 gap = event.timestampMs - previousTime;
        if (gap > 0) {
            if (!(relativeMotion && motionPending && gap <= 16)) {
                flushMotion();
                Action delay;
                delay.type = ActionType::Delay;
                delay.delayMs = gap;
                actions.append(delay);
            }
        }
        previousTime = event.timestampMs;

        if (event.type == EV_REL
            && (event.code == REL_X || event.code == REL_Y)) {
            if (event.code == REL_X) {
                relativeX += event.value;
            } else {
                relativeY += event.value;
            }
            if (event.hasPosition) {
                motionPosition = event.globalPosition;
                motionHasPosition = true;
            }
            continue;
        }
        flushMotion();
        Action action;
        if (event.hasPosition) {
            action.position = CoordinateMapper::resolve(event.globalPosition, layout);
        }
        if (event.type == EV_KEY && isMouseButton(event.code)) {
            action.type =
                event.value == 0 ? ActionType::MouseUp : ActionType::MouseDown;
            action.mouseButton = mouseButtonNumber(event.code);
            actions.append(action);
        } else if (event.type == EV_KEY && event.value != 2) {
            action.type =
                event.value == 0 ? ActionType::KeyUp : ActionType::KeyDown;
            action.chord = chordForCode(event.code);
            actions.append(action);
        } else if (event.type == EV_REL
                   && (event.code == REL_WHEEL || event.code == REL_WHEEL_HI_RES
                       || event.code == REL_HWHEEL
                       || event.code == REL_HWHEEL_HI_RES)) {
            action.type = ActionType::Scroll;
            const double scale =
                (event.code == REL_WHEEL_HI_RES || event.code == REL_HWHEEL_HI_RES)
                ? 120.0 : 1.0;
            if (event.code == REL_HWHEEL || event.code == REL_HWHEEL_HI_RES) {
                action.scrollX = static_cast<double>(event.value) / scale;
            } else {
                action.scrollY = -static_cast<double>(event.value) / scale;
            }
            actions.append(action);
        }
    }
    flushMotion();
    return coalescePressRelease(actions);
}

std::optional<quint16> EvdevRecorder::keyCodeFromName(const QString &name)
{
    QString normalized = name.trimmed().toUpper();
    if (normalized == QStringLiteral("RETURN")) {
        normalized = QStringLiteral("ENTER");
    } else if (normalized == QStringLiteral("ESCAPE")) {
        normalized = QStringLiteral("ESC");
    }
    normalized.prepend(QStringLiteral("KEY_"));
    const QByteArray nativeName = normalized.toLatin1();
    const int code = libevdev_event_code_from_name(
        EV_KEY, nativeName.constData());
    if (code < 0 || code > std::numeric_limits<quint16>::max()) {
        return std::nullopt;
    }
    return static_cast<quint16>(code);
}

} // namespace lac
