#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QUuid>
#include <QVector>

#include <optional>

namespace lac {

inline constexpr int kScriptSchemaVersion = 1;
inline constexpr int kMaxActionNesting = 8;
inline constexpr int kMaxRepeatCount = 100'000;
inline constexpr int kMaxActionsExpanded = 1'000'000;
inline constexpr qint64 kMaxDelayMs = 86'400'000;

enum class ActionType {
    Delay,
    PointerMove,
    MouseClick,
    MouseDoubleClick,
    MouseDown,
    MouseUp,
    Scroll,
    KeyPress,
    KeyDown,
    KeyUp,
    TypeText,
    Repeat
};

struct ScreenSnapshot {
    QString id;
    QRectF geometry;
    qreal scale = 1.0;
};

struct AbsolutePosition {
    QString screenId;
    QPointF local;
    QRectF recordedGeometry;
    qreal recordedScale = 1.0;
    bool resolved = false;
};

struct Action {
    ActionType type = ActionType::Delay;
    qint64 delayMs = 0;
    AbsolutePosition position;
    int mouseButton = 1;
    double scrollX = 0.0;
    double scrollY = 0.0;
    QString chord;
    QString text;
    int characterDelayMs = 12;
    int repeatCount = 1;
    QVector<Action> children;
};

struct PlaybackDefaults {
    bool untilStopped = false;
    int repeatCount = 1;
    double speed = 1.0;
};

struct MacroDocument {
    int schemaVersion = kScriptSchemaVersion;
    QUuid uuid = QUuid::createUuid();
    QString name = QStringLiteral("Untitled macro");
    QString description;
    QDateTime createdAt = QDateTime::currentDateTimeUtc();
    QDateTime updatedAt = createdAt;
    QString hotkey;
    PlaybackDefaults playback;
    QVector<ScreenSnapshot> capturedLayout;
    QVector<Action> actions;
};

struct ValidationResult {
    QStringList errors;
    QStringList warnings;
    [[nodiscard]] bool ok() const { return errors.isEmpty(); }
};

struct ParseResult {
    std::optional<MacroDocument> document;
    ValidationResult validation;
};

[[nodiscard]] QString actionTypeName(ActionType type);
[[nodiscard]] std::optional<ActionType> actionTypeFromName(const QString &name);
[[nodiscard]] QString actionSummary(const Action &action);

[[nodiscard]] QJsonObject scriptToJson(const MacroDocument &document);
[[nodiscard]] ParseResult scriptFromJson(const QJsonObject &object);
[[nodiscard]] ValidationResult validateScript(const MacroDocument &document);
[[nodiscard]] QVector<Action> expandActions(const QVector<Action> &actions,
                                            QStringList *errors = nullptr);

// Imports the event array produced by `wdotool record`. Pointer coordinates in
// the trace are compositor-global, so the layout they were recorded on is
// needed to anchor them to a screen.
[[nodiscard]] ParseResult importWdotoolTrace(
    const QByteArray &json, const QString &suggestedName,
    const QVector<ScreenSnapshot> &layout = {});

} // namespace lac

