#include "linuxautoclicker/coordinates.h"

#include <algorithm>
#include <cmath>

namespace lac {

AbsolutePosition CoordinateMapper::resolve(
    const QPointF &global, const QVector<ScreenSnapshot> &layout)
{
    const auto screen = std::find_if(
        layout.cbegin(), layout.cend(),
        [&global](const ScreenSnapshot &candidate) {
            return candidate.geometry.width() > 0
                && candidate.geometry.height() > 0
                && candidate.geometry.contains(global);
        });
    if (screen == layout.cend()) {
        return {};
    }
    AbsolutePosition position;
    position.screenId = screen->id;
    position.recordedGeometry = {0, 0, screen->geometry.width(),
                                 screen->geometry.height()};
    position.recordedScale = screen->scale;
    // map() rejects a normalised coordinate of exactly 1, so a point on the
    // far edge of a screen has to stay just inside it.
    position.local = {
        std::clamp(global.x() - screen->geometry.x(), 0.0,
                   screen->geometry.width() - 1.0),
        std::clamp(global.y() - screen->geometry.y(), 0.0,
                   screen->geometry.height() - 1.0)};
    position.resolved = true;
    return position;
}

CoordinateMapping CoordinateMapper::map(
    const AbsolutePosition &recorded,
    const QVector<ScreenSnapshot> &currentLayout)
{
    if (!recorded.resolved) {
        return {std::nullopt, QStringLiteral("Position has not been resolved")};
    }
    const auto screen = std::find_if(
        currentLayout.cbegin(), currentLayout.cend(),
        [&recorded](const ScreenSnapshot &candidate) {
            return candidate.id == recorded.screenId;
        });
    if (screen == currentLayout.cend()) {
        return {std::nullopt,
                QStringLiteral("Recorded screen “%1” is not connected")
                    .arg(recorded.screenId)};
    }
    if (recorded.recordedGeometry.width() <= 0
        || recorded.recordedGeometry.height() <= 0
        || screen->geometry.width() < 1 || screen->geometry.height() < 1) {
        return {std::nullopt, QStringLiteral("Screen geometry is invalid")};
    }

    const qreal normalizedX =
        recorded.local.x() / recorded.recordedGeometry.width();
    const qreal normalizedY =
        recorded.local.y() / recorded.recordedGeometry.height();
    if (!std::isfinite(normalizedX) || !std::isfinite(normalizedY)
        || normalizedX < 0 || normalizedY < 0
        || normalizedX >= 1 || normalizedY >= 1) {
        return {std::nullopt,
                QStringLiteral("Position falls outside its recorded screen")};
    }
    QPointF mapped{
        screen->geometry.x() + normalizedX * screen->geometry.width(),
        screen->geometry.y() + normalizedY * screen->geometry.height(),
    };
    mapped.setX(std::clamp(
        mapped.x(), screen->geometry.x(),
        screen->geometry.x() + screen->geometry.width() - 1.0));
    mapped.setY(std::clamp(
        mapped.y(), screen->geometry.y(),
        screen->geometry.y() + screen->geometry.height() - 1.0));
    return {mapped, {}};
}

} // namespace lac
