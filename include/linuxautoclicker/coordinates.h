#pragma once

#include "linuxautoclicker/script.h"

#include <QPointF>
#include <QVector>

#include <optional>

namespace lac {

struct CoordinateMapping {
    std::optional<QPointF> global;
    QString error;
};

class CoordinateMapper final {
public:
    [[nodiscard]] static CoordinateMapping map(
        const AbsolutePosition &recorded,
        const QVector<ScreenSnapshot> &currentLayout);

    // Turns a compositor-global point, as reported while recording, into a
    // position anchored to the screen that contains it. An empty layout or a
    // point outside every screen yields an unresolved position.
    [[nodiscard]] static AbsolutePosition resolve(
        const QPointF &global, const QVector<ScreenSnapshot> &layout);
};

} // namespace lac

