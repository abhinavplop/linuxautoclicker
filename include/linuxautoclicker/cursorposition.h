#pragma once

#include "linuxautoclicker/automation.h"

#include <QPointF>
#include <QString>

#include <optional>

namespace lac {

// Reads the pointer position from the compositor. Wayland has no protocol that
// lets a regular client query the cursor, so every source here is a per-desktop
// side channel and any of them may be unavailable.
class CursorPositionProvider final : public ICursorPositionProvider {
public:
    explicit CursorPositionProvider(
        QString wdotoolExecutable = QStringLiteral("wdotool"));

    [[nodiscard]] std::optional<QPointF> currentPosition() const override;
    [[nodiscard]] QString diagnostic() const override;
    [[nodiscard]] bool available() const;

    // Parsers for the supported source formats, exposed for tests.
    [[nodiscard]] static std::optional<QPointF> parseHyprctl(
        const QByteArray &json);
    [[nodiscard]] static std::optional<QPointF> parseMouseLocation(
        const QByteArray &text);

private:
    enum class Source { Unknown, Hyprctl, Wdotool, None };

    [[nodiscard]] std::optional<QPointF> readFrom(Source source) const;

    QString wdotoolExecutable_;
    mutable Source source_ = Source::Unknown;
    mutable QString diagnostic_;
};

} // namespace lac
