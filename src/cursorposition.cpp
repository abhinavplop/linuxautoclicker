#include "linuxautoclicker/cursorposition.h"

#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>

namespace lac {
namespace {

// The recorder samples this while input is streaming in, so a source that
// stalls must not stall the capture loop with it.
constexpr int kSampleTimeoutMs = 400;

std::optional<QByteArray> runProgram(const QString &program,
                                     const QStringList &arguments)
{
    if (QStandardPaths::findExecutable(program).isEmpty()
        && !QFileInfo::exists(program)) {
        return std::nullopt;
    }
    QProcess process;
    process.start(program, arguments);
    if (!process.waitForFinished(kSampleTimeoutMs)) {
        process.kill();
        process.waitForFinished(100);
        return std::nullopt;
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        return std::nullopt;
    }
    return process.readAllStandardOutput();
}

} // namespace

CursorPositionProvider::CursorPositionProvider(QString wdotoolExecutable)
    : wdotoolExecutable_(std::move(wdotoolExecutable))
{
}

std::optional<QPointF> CursorPositionProvider::parseHyprctl(
    const QByteArray &json)
{
    const auto document = QJsonDocument::fromJson(json);
    if (!document.isObject()) {
        return std::nullopt;
    }
    const auto object = document.object();
    if (!object.contains(QStringLiteral("x"))
        || !object.contains(QStringLiteral("y"))) {
        return std::nullopt;
    }
    return QPointF(object.value(QStringLiteral("x")).toDouble(),
                   object.value(QStringLiteral("y")).toDouble());
}

std::optional<QPointF> CursorPositionProvider::parseMouseLocation(
    const QByteArray &text)
{
    // xdotool's historical format, which wdotool reproduces: "x:960 y:540 ...".
    static const QRegularExpression pattern(
        QStringLiteral(R"(x:(-?\d+)\s+y:(-?\d+))"));
    const auto match = pattern.match(QString::fromUtf8(text));
    if (!match.hasMatch()) {
        return std::nullopt;
    }
    return QPointF(match.captured(1).toDouble(), match.captured(2).toDouble());
}

std::optional<QPointF> CursorPositionProvider::readFrom(Source source) const
{
    switch (source) {
    case Source::Hyprctl: {
        const auto output = runProgram(QStringLiteral("hyprctl"),
                                       {QStringLiteral("cursorpos"),
                                        QStringLiteral("-j")});
        return output ? parseHyprctl(*output) : std::nullopt;
    }
    case Source::Wdotool: {
        const auto output = runProgram(wdotoolExecutable_,
                                       {QStringLiteral("getmouselocation")});
        return output ? parseMouseLocation(*output) : std::nullopt;
    }
    case Source::Unknown:
    case Source::None:
        break;
    }
    return std::nullopt;
}

std::optional<QPointF> CursorPositionProvider::currentPosition() const
{
    if (source_ == Source::None) {
        return std::nullopt;
    }
    if (source_ != Source::Unknown) {
        return readFrom(source_);
    }

    // Probe once and remember what answered. Hyprland and Sway expose the
    // cursor only through their own IPC; wdotool can read it on the KDE and
    // GNOME backends but not on wlr-protocols, libei or uinput.
    const bool hyprland =
        !qEnvironmentVariable("HYPRLAND_INSTANCE_SIGNATURE").isEmpty();
    QList<Source> candidates;
    if (hyprland) {
        candidates = {Source::Hyprctl, Source::Wdotool};
    } else {
        candidates = {Source::Wdotool, Source::Hyprctl};
    }
    for (const Source candidate : candidates) {
        if (const auto position = readFrom(candidate)) {
            source_ = candidate;
            diagnostic_ = candidate == Source::Hyprctl
                ? QStringLiteral("Pointer positions come from hyprctl cursorpos")
                : QStringLiteral(
                      "Pointer positions come from wdotool getmouselocation");
            return position;
        }
    }
    source_ = Source::None;
    diagnostic_ = QStringLiteral(
        "No compositor exposes the pointer position, so recorded clicks have "
        "no coordinates. Positions must be picked by hand after recording.");
    return std::nullopt;
}

bool CursorPositionProvider::available() const
{
    if (source_ == Source::Unknown) {
        (void)currentPosition();
    }
    return source_ != Source::None;
}

QString CursorPositionProvider::diagnostic() const
{
    if (source_ == Source::Unknown) {
        return QStringLiteral("The pointer position source has not been probed");
    }
    return diagnostic_;
}

} // namespace lac
