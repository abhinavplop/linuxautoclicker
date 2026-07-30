#include "linuxautoclicker/script.h"

#include "linuxautoclicker/coordinates.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>

#include <algorithm>
#include <cmath>
#include <limits>

namespace lac {
namespace {

QJsonObject positionToJson(const AbsolutePosition &position)
{
    return {
        {QStringLiteral("screen_id"), position.screenId},
        {QStringLiteral("x"), position.local.x()},
        {QStringLiteral("y"), position.local.y()},
        {QStringLiteral("recorded_geometry"),
         QJsonArray{position.recordedGeometry.x(), position.recordedGeometry.y(),
                    position.recordedGeometry.width(), position.recordedGeometry.height()}},
        {QStringLiteral("recorded_scale"), position.recordedScale},
        {QStringLiteral("resolved"), position.resolved},
    };
}

AbsolutePosition positionFromJson(const QJsonObject &object)
{
    AbsolutePosition result;
    result.screenId = object.value(QStringLiteral("screen_id")).toString();
    result.local = {object.value(QStringLiteral("x")).toDouble(),
                    object.value(QStringLiteral("y")).toDouble()};
    const auto geometry = object.value(QStringLiteral("recorded_geometry")).toArray();
    if (geometry.size() == 4) {
        result.recordedGeometry = {geometry.at(0).toDouble(), geometry.at(1).toDouble(),
                                   geometry.at(2).toDouble(), geometry.at(3).toDouble()};
    }
    result.recordedScale = object.value(QStringLiteral("recorded_scale")).toDouble(1.0);
    result.resolved = object.value(QStringLiteral("resolved")).toBool(false);
    return result;
}

QJsonObject actionToJson(const Action &action)
{
    QJsonObject result{{QStringLiteral("type"), actionTypeName(action.type)}};
    switch (action.type) {
    case ActionType::Delay:
        result.insert(QStringLiteral("duration_ms"), action.delayMs);
        break;
    case ActionType::PointerMove:
        result.insert(QStringLiteral("position"), positionToJson(action.position));
        break;
    case ActionType::MouseClick:
    case ActionType::MouseDoubleClick:
    case ActionType::MouseDown:
    case ActionType::MouseUp:
        result.insert(QStringLiteral("button"), action.mouseButton);
        if (action.position.resolved || !action.position.screenId.isEmpty()) {
            result.insert(QStringLiteral("position"), positionToJson(action.position));
        }
        break;
    case ActionType::Scroll:
        result.insert(QStringLiteral("dx"), action.scrollX);
        result.insert(QStringLiteral("dy"), action.scrollY);
        if (action.position.resolved || !action.position.screenId.isEmpty()) {
            result.insert(QStringLiteral("position"), positionToJson(action.position));
        }
        break;
    case ActionType::KeyPress:
    case ActionType::KeyDown:
    case ActionType::KeyUp:
        result.insert(QStringLiteral("chord"), action.chord);
        break;
    case ActionType::TypeText:
        result.insert(QStringLiteral("text"), action.text);
        result.insert(QStringLiteral("character_delay_ms"), action.characterDelayMs);
        break;
    case ActionType::Repeat: {
        result.insert(QStringLiteral("count"), action.repeatCount);
        QJsonArray children;
        for (const auto &child : action.children) {
            children.append(actionToJson(child));
        }
        result.insert(QStringLiteral("actions"), children);
        break;
    }
    }
    return result;
}

int boundedJsonInt(const QJsonValue &value, int fallback)
{
    if (value.isUndefined()) {
        return fallback;
    }
    if (!value.isDouble()) {
        return std::numeric_limits<int>::min();
    }
    const double number = value.toDouble();
    if (!std::isfinite(number) || std::floor(number) != number
        || number < static_cast<double>(std::numeric_limits<int>::min())
        || number > static_cast<double>(std::numeric_limits<int>::max())) {
        return std::numeric_limits<int>::min();
    }
    return static_cast<int>(number);
}

qint64 boundedJsonInt64(const QJsonValue &value, qint64 fallback)
{
    if (value.isUndefined()) {
        return fallback;
    }
    if (!value.isDouble()) {
        return -1;
    }
    const double number = value.toDouble();
    constexpr double minimum =
        static_cast<double>(std::numeric_limits<qint64>::min());
    constexpr double maximum =
        static_cast<double>(std::numeric_limits<qint64>::max());
    if (!std::isfinite(number) || std::floor(number) != number
        || number < minimum || number >= maximum) {
        return -1;
    }
    return static_cast<qint64>(number);
}

Action actionFromJson(const QJsonObject &object, bool *knownType, int depth)
{
    Action result;
    if (depth > kMaxActionNesting) {
        *knownType = false;
        return result;
    }
    const auto type = actionTypeFromName(object.value(QStringLiteral("type")).toString());
    *knownType = type.has_value();
    if (!type) {
        return result;
    }
    result.type = *type;
    result.delayMs =
        boundedJsonInt64(object.value(QStringLiteral("duration_ms")), -1);
    result.mouseButton =
        boundedJsonInt(object.value(QStringLiteral("button")), 0);
    result.scrollX = object.value(QStringLiteral("dx")).toDouble();
    result.scrollY = object.value(QStringLiteral("dy")).toDouble();
    result.chord = object.value(QStringLiteral("chord")).toString();
    result.text = object.value(QStringLiteral("text")).toString();
    result.characterDelayMs = boundedJsonInt(
        object.value(QStringLiteral("character_delay_ms")), 12);
    result.repeatCount =
        boundedJsonInt(object.value(QStringLiteral("count")), 0);
    if (object.value(QStringLiteral("position")).isObject()) {
        result.position =
            positionFromJson(object.value(QStringLiteral("position")).toObject());
    }
    for (const auto &child : object.value(QStringLiteral("actions")).toArray()) {
        bool childKnown = false;
        if (!child.isObject()) {
            *knownType = false;
            continue;
        }
        result.children.append(
            actionFromJson(child.toObject(), &childKnown, depth + 1));
        if (!childKnown) {
            *knownType = false;
        }
    }
    return result;
}

void validateActions(const QVector<Action> &actions,
                     int depth,
                     QString path,
                     ValidationResult &result,
                     quint64 &expandedCount)
{
    if (depth > kMaxActionNesting) {
        result.errors.append(
            QStringLiteral("%1 exceeds maximum nesting depth %2")
                .arg(path)
                .arg(kMaxActionNesting));
        return;
    }
    for (qsizetype index = 0; index < actions.size(); ++index) {
        const auto &action = actions.at(index);
        const QString actionPath =
            QStringLiteral("%1[%2]").arg(path).arg(index);
        ++expandedCount;
        switch (action.type) {
        case ActionType::Delay:
            if (action.delayMs < 0 || action.delayMs > kMaxDelayMs) {
                result.errors.append(
                    QStringLiteral("%1 has an invalid delay").arg(actionPath));
            }
            break;
        case ActionType::PointerMove:
            if (!action.position.resolved) {
                result.errors.append(
                    QStringLiteral("%1 needs a resolved position").arg(actionPath));
            }
            break;
        case ActionType::MouseClick:
        case ActionType::MouseDoubleClick:
        case ActionType::MouseDown:
        case ActionType::MouseUp:
            if (action.mouseButton < 1 || action.mouseButton > 32) {
                result.errors.append(
                    QStringLiteral("%1 has an invalid mouse button").arg(actionPath));
            }
            if (!action.position.resolved) {
                result.errors.append(
                    QStringLiteral("%1 needs a resolved position").arg(actionPath));
            }
            break;
        case ActionType::Scroll:
            if (!std::isfinite(action.scrollX) || !std::isfinite(action.scrollY)
                || (qFuzzyIsNull(action.scrollX) && qFuzzyIsNull(action.scrollY))) {
                result.errors.append(
                    QStringLiteral("%1 has invalid scroll values").arg(actionPath));
            }
            if (!action.position.resolved) {
                result.errors.append(
                    QStringLiteral("%1 needs a resolved position").arg(actionPath));
            }
            break;
        case ActionType::KeyPress:
        case ActionType::KeyDown:
        case ActionType::KeyUp:
            if (action.chord.trimmed().isEmpty() || action.chord.size() > 256
                || action.chord.contains(QChar::Null)) {
                result.errors.append(
                    QStringLiteral("%1 has an invalid key chord").arg(actionPath));
            }
            break;
        case ActionType::TypeText:
            if (action.text.isEmpty() || action.text.size() > 1'000'000
                || action.text.contains(QChar::Null)) {
                result.errors.append(
                    QStringLiteral("%1 contains invalid or excessive text").arg(actionPath));
            }
            if (action.characterDelayMs < 0 || action.characterDelayMs > 60'000) {
                result.errors.append(
                    QStringLiteral("%1 has an invalid character delay").arg(actionPath));
            }
            break;
        case ActionType::Repeat: {
            if (action.repeatCount < 1 || action.repeatCount > kMaxRepeatCount) {
                result.errors.append(
                    QStringLiteral("%1 has an invalid repeat count").arg(actionPath));
            }
            if (action.children.isEmpty()) {
                result.errors.append(
                    QStringLiteral("%1 is an empty repeat block").arg(actionPath));
            }
            quint64 childCount = 0;
            validateActions(action.children, depth + 1,
                            actionPath + QStringLiteral(".actions"), result, childCount);
            const quint64 repeat = static_cast<quint64>(
                std::max(action.repeatCount, 0));
            if (childCount > 0
                && repeat > static_cast<quint64>(kMaxActionsExpanded) / childCount) {
                expandedCount = static_cast<quint64>(kMaxActionsExpanded) + 1;
            } else {
                expandedCount += childCount * repeat;
            }
            break;
        }
        }
        if (action.position.resolved) {
            const auto point = action.position.local;
            if (!std::isfinite(point.x()) || !std::isfinite(point.y())
                || point.x() < 0 || point.y() < 0
                || action.position.screenId.trimmed().isEmpty()
                || action.position.recordedGeometry.width() < 1
                || action.position.recordedGeometry.height() < 1
                || action.position.recordedScale <= 0) {
                result.errors.append(
                    QStringLiteral("%1 has an invalid absolute position").arg(actionPath));
            } else if (point.x() >= action.position.recordedGeometry.width()
                       || point.y() >= action.position.recordedGeometry.height()) {
                result.errors.append(
                    QStringLiteral("%1 falls outside its recorded screen")
                        .arg(actionPath));
            }
        }
    }
}

void expandInto(const QVector<Action> &actions,
                QVector<Action> &output,
                QStringList *errors)
{
    for (const auto &action : actions) {
        if (output.size() >= kMaxActionsExpanded) {
            if (errors) {
                errors->append(QStringLiteral("Expanded action limit exceeded"));
            }
            return;
        }
        if (action.type != ActionType::Repeat) {
            output.append(action);
            continue;
        }
        for (int iteration = 0; iteration < action.repeatCount; ++iteration) {
            expandInto(action.children, output, errors);
            if (output.size() >= kMaxActionsExpanded) {
                return;
            }
        }
    }
}

} // namespace

QString actionTypeName(ActionType type)
{
    switch (type) {
    case ActionType::Delay: return QStringLiteral("delay");
    case ActionType::PointerMove: return QStringLiteral("pointer_move");
    case ActionType::MouseClick: return QStringLiteral("mouse_click");
    case ActionType::MouseDoubleClick: return QStringLiteral("mouse_double_click");
    case ActionType::MouseDown: return QStringLiteral("mouse_down");
    case ActionType::MouseUp: return QStringLiteral("mouse_up");
    case ActionType::Scroll: return QStringLiteral("scroll");
    case ActionType::KeyPress: return QStringLiteral("key_press");
    case ActionType::KeyDown: return QStringLiteral("key_down");
    case ActionType::KeyUp: return QStringLiteral("key_up");
    case ActionType::TypeText: return QStringLiteral("type_text");
    case ActionType::Repeat: return QStringLiteral("repeat");
    }
    return QStringLiteral("unknown");
}

std::optional<ActionType> actionTypeFromName(const QString &name)
{
    for (const auto type : {ActionType::Delay, ActionType::PointerMove,
                            ActionType::MouseClick, ActionType::MouseDoubleClick,
                            ActionType::MouseDown, ActionType::MouseUp,
                            ActionType::Scroll, ActionType::KeyPress,
                            ActionType::KeyDown, ActionType::KeyUp,
                            ActionType::TypeText, ActionType::Repeat}) {
        if (actionTypeName(type) == name) {
            return type;
        }
    }
    return std::nullopt;
}

QString actionSummary(const Action &action)
{
    switch (action.type) {
    case ActionType::Delay:
        return QStringLiteral("Delay %1 ms").arg(action.delayMs);
    case ActionType::PointerMove:
        return action.position.resolved
            ? QStringLiteral("Move to %1, %2 on %3")
                  .arg(action.position.local.x(), 0, 'f', 0)
                  .arg(action.position.local.y(), 0, 'f', 0)
                  .arg(action.position.screenId)
            : QStringLiteral("Move to unresolved position");
    case ActionType::MouseClick:
        return action.position.resolved
            ? QStringLiteral("Click button %1 at %2, %3 on %4")
                  .arg(action.mouseButton)
                  .arg(action.position.local.x(), 0, 'f', 0)
                  .arg(action.position.local.y(), 0, 'f', 0)
                  .arg(action.position.screenId)
            : QStringLiteral("Click button %1 at unresolved position")
                  .arg(action.mouseButton);
    case ActionType::MouseDoubleClick:
        return action.position.resolved
            ? QStringLiteral("Double-click button %1 at %2, %3 on %4")
                  .arg(action.mouseButton)
                  .arg(action.position.local.x(), 0, 'f', 0)
                  .arg(action.position.local.y(), 0, 'f', 0)
                  .arg(action.position.screenId)
            : QStringLiteral("Double-click button %1 at unresolved position")
                  .arg(action.mouseButton);
    case ActionType::MouseDown:
        return action.position.resolved
            ? QStringLiteral("Hold mouse button %1 at %2, %3")
                  .arg(action.mouseButton)
                  .arg(action.position.local.x(), 0, 'f', 0)
                  .arg(action.position.local.y(), 0, 'f', 0)
            : QStringLiteral("Hold mouse button %1 at unresolved position")
                  .arg(action.mouseButton);
    case ActionType::MouseUp:
        return action.position.resolved
            ? QStringLiteral("Release mouse button %1 at %2, %3")
                  .arg(action.mouseButton)
                  .arg(action.position.local.x(), 0, 'f', 0)
                  .arg(action.position.local.y(), 0, 'f', 0)
            : QStringLiteral("Release mouse button %1 at unresolved position")
                  .arg(action.mouseButton);
    case ActionType::Scroll:
        return action.position.resolved
            ? QStringLiteral("Scroll %1, %2 at %3, %4")
                  .arg(action.scrollX)
                  .arg(action.scrollY)
                  .arg(action.position.local.x(), 0, 'f', 0)
                  .arg(action.position.local.y(), 0, 'f', 0)
            : QStringLiteral("Scroll %1, %2 at unresolved position")
                  .arg(action.scrollX)
                  .arg(action.scrollY);
    case ActionType::KeyPress:
        return QStringLiteral("Press %1").arg(action.chord);
    case ActionType::KeyDown:
        return QStringLiteral("Hold %1").arg(action.chord);
    case ActionType::KeyUp:
        return QStringLiteral("Release %1").arg(action.chord);
    case ActionType::TypeText:
        return QStringLiteral("Type “%1”").arg(action.text.left(40));
    case ActionType::Repeat:
        return QStringLiteral("Repeat %1 × (%2 actions)")
            .arg(action.repeatCount)
            .arg(action.children.size());
    }
    return {};
}

QJsonObject scriptToJson(const MacroDocument &document)
{
    QJsonArray layout;
    for (const auto &screen : document.capturedLayout) {
        layout.append(QJsonObject{
            {QStringLiteral("id"), screen.id},
            {QStringLiteral("geometry"),
             QJsonArray{screen.geometry.x(), screen.geometry.y(),
                        screen.geometry.width(), screen.geometry.height()}},
            {QStringLiteral("scale"), screen.scale},
        });
    }
    QJsonArray actions;
    for (const auto &action : document.actions) {
        actions.append(actionToJson(action));
    }
    return {
        {QStringLiteral("schema_version"), document.schemaVersion},
        {QStringLiteral("uuid"), document.uuid.toString(QUuid::WithoutBraces)},
        {QStringLiteral("name"), document.name},
        {QStringLiteral("description"), document.description},
        {QStringLiteral("created_at"), document.createdAt.toString(Qt::ISODateWithMs)},
        {QStringLiteral("updated_at"), document.updatedAt.toString(Qt::ISODateWithMs)},
        {QStringLiteral("hotkey"), document.hotkey},
        {QStringLiteral("playback"),
         QJsonObject{{QStringLiteral("until_stopped"), document.playback.untilStopped},
                     {QStringLiteral("repeat_count"), document.playback.repeatCount},
                     {QStringLiteral("speed"), document.playback.speed}}},
        {QStringLiteral("captured_layout"), layout},
        {QStringLiteral("actions"), actions},
    };
}

ParseResult scriptFromJson(const QJsonObject &object)
{
    ParseResult result;
    MacroDocument document;
    document.schemaVersion =
        boundedJsonInt(object.value(QStringLiteral("schema_version")), -1);
    document.uuid = QUuid(object.value(QStringLiteral("uuid")).toString());
    document.name = object.value(QStringLiteral("name")).toString();
    document.description = object.value(QStringLiteral("description")).toString();
    document.createdAt = QDateTime::fromString(
        object.value(QStringLiteral("created_at")).toString(), Qt::ISODateWithMs);
    document.updatedAt = QDateTime::fromString(
        object.value(QStringLiteral("updated_at")).toString(), Qt::ISODateWithMs);
    document.hotkey = object.value(QStringLiteral("hotkey")).toString();
    const auto playbackValue = object.value(QStringLiteral("playback"));
    if (!playbackValue.isObject()) {
        result.validation.errors.append(QStringLiteral("playback must be an object"));
    }
    const auto playback = playbackValue.toObject();
    document.playback.untilStopped =
        playback.value(QStringLiteral("until_stopped")).toBool(false);
    document.playback.repeatCount = boundedJsonInt(
        playback.value(QStringLiteral("repeat_count")), 0);
    document.playback.speed = playback.value(QStringLiteral("speed")).toDouble(1.0);
    if (!playback.value(QStringLiteral("until_stopped")).isBool()
        || !playback.value(QStringLiteral("speed")).isDouble()) {
        result.validation.errors.append(
            QStringLiteral("playback fields are missing or invalid"));
    }

    for (const auto &entry : object.value(QStringLiteral("captured_layout")).toArray()) {
        const auto screenObject = entry.toObject();
        const auto geometry = screenObject.value(QStringLiteral("geometry")).toArray();
        ScreenSnapshot screen;
        screen.id = screenObject.value(QStringLiteral("id")).toString();
        if (geometry.size() == 4) {
            screen.geometry =
                {geometry.at(0).toDouble(), geometry.at(1).toDouble(),
                 geometry.at(2).toDouble(), geometry.at(3).toDouble()};
        }
        screen.scale = screenObject.value(QStringLiteral("scale")).toDouble(1.0);
        document.capturedLayout.append(screen);
    }

    const auto actionsValue = object.value(QStringLiteral("actions"));
    if (!actionsValue.isArray()) {
        result.validation.errors.append(QStringLiteral("actions must be an array"));
    } else {
        qsizetype index = 0;
        for (const auto &entry : actionsValue.toArray()) {
            if (!entry.isObject()) {
                result.validation.errors.append(
                    QStringLiteral("actions[%1] must be an object").arg(index));
                ++index;
                continue;
            }
            bool knownType = false;
            const auto action = actionFromJson(entry.toObject(), &knownType, 1);
            if (!knownType) {
                result.validation.errors.append(
                    QStringLiteral("actions[%1] contains an unknown action type").arg(index));
            } else {
                document.actions.append(action);
            }
            ++index;
        }
    }
    const auto validation = validateScript(document);
    result.validation.errors.append(validation.errors);
    result.validation.warnings.append(validation.warnings);
    if (result.validation.ok()) {
        result.document = document;
    }
    return result;
}

ValidationResult validateScript(const MacroDocument &document)
{
    ValidationResult result;
    if (document.schemaVersion != kScriptSchemaVersion) {
        result.errors.append(
            QStringLiteral("Unsupported schema version %1 (expected %2)")
                .arg(document.schemaVersion)
                .arg(kScriptSchemaVersion));
    }
    if (document.uuid.isNull()) {
        result.errors.append(QStringLiteral("uuid is missing or invalid"));
    }
    if (document.name.trimmed().isEmpty() || document.name.size() > 200) {
        result.errors.append(QStringLiteral("name is missing or too long"));
    }
    if (document.description.size() > 1'000'000
        || document.description.contains(QChar::Null)
        || document.hotkey.size() > 256
        || document.hotkey.contains(QChar::Null)) {
        result.errors.append(
            QStringLiteral("description or hotkey metadata is invalid"));
    }
    if (!document.createdAt.isValid() || !document.updatedAt.isValid()) {
        result.errors.append(QStringLiteral("timestamps are missing or invalid"));
    } else if (document.updatedAt < document.createdAt) {
        result.errors.append(
            QStringLiteral("updated_at precedes created_at"));
    }
    if (document.playback.repeatCount < 1
        || document.playback.repeatCount > kMaxRepeatCount
        || !std::isfinite(document.playback.speed)
        || document.playback.speed <= 0.01 || document.playback.speed > 100.0) {
        result.errors.append(QStringLiteral("playback defaults are invalid"));
    }
    for (const auto &screen : document.capturedLayout) {
        if (screen.id.trimmed().isEmpty()
            || !std::isfinite(screen.geometry.x())
            || !std::isfinite(screen.geometry.y())
            || !std::isfinite(screen.geometry.width())
            || !std::isfinite(screen.geometry.height())
            || screen.geometry.width() < 1
            || screen.geometry.height() < 1 || screen.scale <= 0
            || !std::isfinite(screen.scale)) {
            result.errors.append(QStringLiteral("captured display layout is invalid"));
            break;
        }
    }
    quint64 expandedCount = 0;
    validateActions(document.actions, 1, QStringLiteral("actions"),
                    result, expandedCount);
    if (expandedCount > static_cast<quint64>(kMaxActionsExpanded)) {
        result.errors.append(
            QStringLiteral("Macro expands beyond %1 actions").arg(kMaxActionsExpanded));
    }
    if (document.actions.isEmpty()) {
        result.warnings.append(QStringLiteral("Macro has no actions"));
    }
    return result;
}

QVector<Action> expandActions(const QVector<Action> &actions, QStringList *errors)
{
    QVector<Action> result;
    expandInto(actions, result, errors);
    return result;
}

ParseResult importWdotoolTrace(const QByteArray &json,
                               const QString &suggestedName,
                               const QVector<ScreenSnapshot> &layout)
{
    ParseResult result;
    QJsonParseError parseError;
    const auto parsed = QJsonDocument::fromJson(json, &parseError);
    if (parseError.error != QJsonParseError::NoError || !parsed.isArray()) {
        result.validation.errors.append(
            QStringLiteral("Invalid wdotool trace: %1").arg(parseError.errorString()));
        return result;
    }

    MacroDocument document;
    document.name = suggestedName.trimmed().isEmpty()
        ? QStringLiteral("Imported recording") : suggestedName.trimmed();
    qint64 previousTimestampMs = 0;
    for (const auto &value : parsed.array()) {
        if (!value.isObject()) {
            result.validation.errors.append(QStringLiteral("Trace event is not an object"));
            continue;
        }
        const auto event = value.toObject();
        const QString kind = event.value(QStringLiteral("kind")).toString();
        if (kind != QStringLiteral("gap")
            && event.contains(QStringLiteral("t_ms"))) {
            const qint64 timestamp =
                boundedJsonInt64(event.value(QStringLiteral("t_ms")), -1);
            if (timestamp < previousTimestampMs || timestamp > kMaxDelayMs) {
                result.validation.errors.append(
                    QStringLiteral("Trace contains an invalid event timestamp"));
                continue;
            }
            const qint64 gap = timestamp - previousTimestampMs;
            if (gap > 0) {
                Action delay;
                delay.type = ActionType::Delay;
                delay.delayMs = gap;
                document.actions.append(delay);
            }
            previousTimestampMs = timestamp;
        }
        Action action;
        if (kind == QStringLiteral("gap")) {
            action.type = ActionType::Delay;
            // wdotool names the field `ms`; older traces used `duration_ms`.
            action.delayMs = boundedJsonInt64(
                event.value(QStringLiteral("ms")),
                boundedJsonInt64(
                    event.value(QStringLiteral("duration_ms")),
                    boundedJsonInt64(event.value(QStringLiteral("t_ms")), -1)));
            if (action.delayMs > 0) {
                previousTimestampMs += action.delayMs;
            }
        } else if (kind == QStringLiteral("key")) {
            action.type = ActionType::KeyPress;
            action.chord = event.value(QStringLiteral("chord")).toString();
        } else if (kind == QStringLiteral("key_down")) {
            action.type = ActionType::KeyDown;
            action.chord = event.value(QStringLiteral("chord")).toString();
        } else if (kind == QStringLiteral("key_up")) {
            action.type = ActionType::KeyUp;
            action.chord = event.value(QStringLiteral("chord")).toString();
        } else if (kind == QStringLiteral("button")
                   || kind == QStringLiteral("click")) {
            action.type = ActionType::MouseClick;
            action.mouseButton = event.value(QStringLiteral("button")).toInt(1);
        } else if (kind == QStringLiteral("button_down")) {
            action.type = ActionType::MouseDown;
            action.mouseButton = event.value(QStringLiteral("button")).toInt(1);
        } else if (kind == QStringLiteral("button_up")) {
            action.type = ActionType::MouseUp;
            action.mouseButton = event.value(QStringLiteral("button")).toInt(1);
        } else if (kind == QStringLiteral("scroll")) {
            action.type = ActionType::Scroll;
            action.scrollX = event.value(QStringLiteral("dx")).toDouble();
            action.scrollY = event.value(QStringLiteral("dy")).toDouble();
        } else if (kind == QStringLiteral("move_abs")
                   || kind == QStringLiteral("pointer_move")) {
            action.type = ActionType::PointerMove;
        } else if (kind == QStringLiteral("move_delta")) {
            // Relative motion cannot be placed on a screen, and replaying it
            // from an unknown starting point would land anywhere. Drop it
            // rather than failing the whole import.
            result.validation.warnings.append(
                QStringLiteral("Relative pointer movement was dropped because it "
                               "has no position on screen"));
            continue;
        } else {
            result.validation.errors.append(
                QStringLiteral("Unsupported wdotool event kind: %1").arg(kind));
            continue;
        }
        if (action.type == ActionType::MouseClick
            || action.type == ActionType::MouseDown
            || action.type == ActionType::MouseUp
            || action.type == ActionType::Scroll
            || action.type == ActionType::PointerMove) {
            const QString screenId =
                event.value(QStringLiteral("screen_id")).toString();
            const bool hasCoordinates =
                event.contains(QStringLiteral("x"))
                && event.contains(QStringLiteral("y"));
            if (hasCoordinates && screenId.isEmpty()) {
                // wdotool reports pointer coordinates in the compositor's
                // global space without naming a screen, so the screen has to
                // be looked up in the layout the recording was made on.
                action.position = CoordinateMapper::resolve(
                    {event.value(QStringLiteral("x")).toDouble(),
                     event.value(QStringLiteral("y")).toDouble()},
                    layout);
            } else if (hasCoordinates) {
                action.position.screenId = screenId;
                action.position.local = {
                    event.value(QStringLiteral("x")).toDouble(),
                    event.value(QStringLiteral("y")).toDouble()};
                action.position.recordedGeometry = {
                    0, 0,
                    event.value(QStringLiteral("screen_width")).toDouble(),
                    event.value(QStringLiteral("screen_height")).toDouble()};
                action.position.recordedScale =
                    event.value(QStringLiteral("screen_scale")).toDouble(1.0);
                action.position.resolved =
                    action.position.recordedGeometry.width() > 0
                    && action.position.recordedGeometry.height() > 0;
            }
            if (!action.position.resolved) {
                result.validation.warnings.append(
                    QStringLiteral(
                        "A pointer action needs an exact position before saving"));
            }
        }
        document.actions.append(action);
    }
    if (!result.validation.errors.isEmpty()) {
        return result;
    }
    const auto validation = validateScript(document);
    for (const auto &error : validation.errors) {
        if (!error.contains(QStringLiteral("needs a resolved position"))) {
            result.validation.errors.append(error);
        }
    }
    result.validation.warnings.append(validation.warnings);
    if (result.validation.errors.isEmpty()) {
        result.document = document;
    }
    return result;
}

} // namespace lac
