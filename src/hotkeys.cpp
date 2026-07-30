#include "linuxautoclicker/hotkeys.h"

#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusVariant>
#include <QDebug>
#include <QRandomGenerator>

struct PortalShortcut {
    QString id;
    QVariantMap options;
};
using PortalShortcutList = QList<PortalShortcut>;

Q_DECLARE_METATYPE(PortalShortcut)
Q_DECLARE_METATYPE(PortalShortcutList)

QDBusArgument &operator<<(QDBusArgument &argument, const PortalShortcut &shortcut)
{
    argument.beginStructure();
    argument << shortcut.id << shortcut.options;
    argument.endStructure();
    return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument,
                                PortalShortcut &shortcut)
{
    argument.beginStructure();
    argument >> shortcut.id >> shortcut.options;
    argument.endStructure();
    return argument;
}

namespace lac {
namespace {

QString uniqueToken(const QString &prefix)
{
    return prefix
        + QString::number(QCoreApplication::applicationPid())
        + QString::number(QRandomGenerator::global()->generate(), 16);
}

QString requestPathForToken(const QString &token)
{
    QString sender = QDBusConnection::sessionBus().baseService();
    sender.remove(QLatin1Char(':'));
    sender.replace(QLatin1Char('.'), QLatin1Char('_'));
    return QStringLiteral("/org/freedesktop/portal/desktop/request/%1/%2")
        .arg(sender, token);
}

} // namespace

PortalHotkeyProvider::PortalHotkeyProvider(QObject *parent)
    : IHotkeyProvider(parent)
{
    qDBusRegisterMetaType<PortalShortcut>();
    qDBusRegisterMetaType<PortalShortcutList>();
    refreshAvailability();
    QDBusConnection::sessionBus().connect(
        QStringLiteral("org.freedesktop.portal.Desktop"),
        QStringLiteral("/org/freedesktop/portal/desktop"),
        QStringLiteral("org.freedesktop.portal.GlobalShortcuts"),
        QStringLiteral("Activated"),
        this,
        SLOT(onPortalActivated(QDBusObjectPath,QString,qulonglong,QVariantMap)));
}

bool PortalHotkeyProvider::available() const
{
    return available_;
}

QString PortalHotkeyProvider::diagnostic() const
{
    return diagnostic_;
}

QString PortalHotkeyProvider::sessionPathFromResults(
    const QVariantMap &results)
{
    QVariant handle = results.value(QStringLiteral("session_handle"));
    if (handle.canConvert<QDBusVariant>()) {
        handle = handle.value<QDBusVariant>().variant();
    }
    if (handle.canConvert<QDBusObjectPath>()) {
        const QString path = handle.value<QDBusObjectPath>().path();
        if (!path.isEmpty()) {
            return path;
        }
    }
    // The portal API intentionally returns this object path as a string for
    // compatibility with its original D-Bus signature.
    return handle.toString();
}

void PortalHotkeyProvider::setControlShortcuts(
    const QString &toggleAutoclicker,
    const QString &toggleRecording,
    const QString &emergencyStop)
{
    const QString nextAutoclicker = toggleAutoclicker.trimmed();
    const QString nextRecording = toggleRecording.trimmed();
    const QString nextStop = emergencyStop.trimmed();
    if (nextAutoclicker.isEmpty() || nextRecording.isEmpty()
        || nextStop.isEmpty()
        || (toggleAutoclicker_ == nextAutoclicker
            && toggleRecording_ == nextRecording
            && emergencyStop_ == nextStop)) {
        return;
    }
    toggleAutoclicker_ = nextAutoclicker;
    toggleRecording_ = nextRecording;
    emergencyStop_ = nextStop;
    if (!session_.path().isEmpty()) {
        QDBusInterface session(
            QStringLiteral("org.freedesktop.portal.Desktop"),
            session_.path(),
            QStringLiteral("org.freedesktop.portal.Session"),
            QDBusConnection::sessionBus());
        session.call(QDBus::NoBlock, QStringLiteral("Close"));
        session_ = {};
        registerDefaults();
    }
}

void PortalHotkeyProvider::setMacroShortcuts(
    const QList<QPair<QString, QString>> &idAndPreferredTrigger)
{
    if (macroShortcuts_ == idAndPreferredTrigger) {
        return;
    }
    macroShortcuts_ = idAndPreferredTrigger;
    if (!session_.path().isEmpty()) {
        QDBusInterface session(
            QStringLiteral("org.freedesktop.portal.Desktop"),
            session_.path(),
            QStringLiteral("org.freedesktop.portal.Session"),
            QDBusConnection::sessionBus());
        session.call(QDBus::NoBlock, QStringLiteral("Close"));
        session_ = {};
        registerDefaults();
    }
}

void PortalHotkeyProvider::refreshAvailability()
{
    auto *connectionInterface = QDBusConnection::sessionBus().interface();
    available_ = connectionInterface
        && connectionInterface->isServiceRegistered(
               QStringLiteral("org.freedesktop.portal.Desktop"));
    diagnostic_ = available_
        ? QStringLiteral("GlobalShortcuts portal service is available")
        : QStringLiteral(
              "GlobalShortcuts portal is unavailable. Configure compositor binds "
              "to the documented command-line actions.");
    emit availabilityChanged();
}

void PortalHotkeyProvider::registerDefaults()
{
    refreshAvailability();
    if (!available_) {
        return;
    }
    if (!session_.path().isEmpty()) {
        diagnostic_ = QStringLiteral("Global shortcuts are already registered");
        emit availabilityChanged();
        return;
    }
    QDBusInterface portal(
        QStringLiteral("org.freedesktop.portal.Desktop"),
        QStringLiteral("/org/freedesktop/portal/desktop"),
        QStringLiteral("org.freedesktop.portal.GlobalShortcuts"),
        QDBusConnection::sessionBus());
    if (!portal.isValid()) {
        available_ = false;
        diagnostic_ = portal.lastError().message();
        emit availabilityChanged();
        return;
    }
    const QString requestToken = uniqueToken(QStringLiteral("request"));
    const QVariantMap options{
        {QStringLiteral("handle_token"), requestToken},
        {QStringLiteral("session_handle_token"),
         uniqueToken(QStringLiteral("linuxautoclicker"))},
    };
    QDBusConnection::sessionBus().connect(
        QStringLiteral("org.freedesktop.portal.Desktop"),
        requestPathForToken(requestToken),
        QStringLiteral("org.freedesktop.portal.Request"),
        QStringLiteral("Response"),
        this,
        SLOT(onCreateResponse(uint,QVariantMap)));
    auto *watcher = new QDBusPendingCallWatcher(
        portal.asyncCall(QStringLiteral("CreateSession"), options), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this](QDBusPendingCallWatcher *finished) {
                QDBusPendingReply<QDBusObjectPath> reply = *finished;
                finished->deleteLater();
                if (reply.isError()) {
                    diagnostic_ = QStringLiteral("GlobalShortcuts session failed: %1")
                                      .arg(reply.error().message());
                    emit availabilityChanged();
                    return;
                }
            });
}

void PortalHotkeyProvider::onCreateResponse(
    uint response, const QVariantMap &results)
{
    if (response != 0) {
        diagnostic_ =
            QStringLiteral("Global shortcut consent was declined or cancelled");
        emit availabilityChanged();
        return;
    }
    session_ = QDBusObjectPath(sessionPathFromResults(results));
    if (session_.path().isEmpty()) {
        diagnostic_ = QStringLiteral("Portal returned no shortcut session");
        emit availabilityChanged();
        return;
    }

    bindShortcuts();
}

void PortalHotkeyProvider::bindShortcuts()
{
    const auto makeShortcut = [](QString id, QString description, QString trigger) {
        return PortalShortcut{
            std::move(id),
            {{QStringLiteral("description"), std::move(description)},
             {QStringLiteral("preferred_trigger"), std::move(trigger)}}};
    };
    PortalShortcutList shortcuts{
        makeShortcut(QStringLiteral("toggle-autoclicker"),
                     QStringLiteral("Toggle Auto Clicker"),
                     toggleAutoclicker_),
        makeShortcut(QStringLiteral("toggle-recording"),
                     QStringLiteral("Toggle Recording"),
                     toggleRecording_),
        makeShortcut(QStringLiteral("stop-all"),
                     QStringLiteral("Emergency Stop"),
                     emergencyStop_),
    };
    for (const auto &[id, trigger] : macroShortcuts_) {
        shortcuts.append(makeShortcut(
            QStringLiteral("script-") + id,
            QStringLiteral("Run macro %1").arg(id),
            trigger));
    }
    QDBusInterface portal(
        QStringLiteral("org.freedesktop.portal.Desktop"),
        QStringLiteral("/org/freedesktop/portal/desktop"),
        QStringLiteral("org.freedesktop.portal.GlobalShortcuts"),
        QDBusConnection::sessionBus());
    const QString requestToken = uniqueToken(QStringLiteral("bind"));
    const QVariantMap options{
        {QStringLiteral("handle_token"), requestToken}};
    QDBusConnection::sessionBus().connect(
        QStringLiteral("org.freedesktop.portal.Desktop"),
        requestPathForToken(requestToken),
        QStringLiteral("org.freedesktop.portal.Request"),
        QStringLiteral("Response"),
        this,
        SLOT(onBindResponse(uint,QVariantMap)));
    auto *watcher = new QDBusPendingCallWatcher(
        portal.asyncCall(QStringLiteral("BindShortcuts"),
                         QVariant::fromValue(session_),
                         QVariant::fromValue(shortcuts),
                         QString(),
                         options),
        this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this](QDBusPendingCallWatcher *finished) {
                QDBusPendingReply<QDBusObjectPath> reply = *finished;
                finished->deleteLater();
                if (reply.isError()) {
                    diagnostic_ =
                        QStringLiteral("Global shortcut binding failed: %1")
                            .arg(reply.error().message());
                    emit availabilityChanged();
                    return;
                }
            });
}

void PortalHotkeyProvider::onBindResponse(
    uint response, const QVariantMap &results)
{
    if (response != 0) {
        diagnostic_ =
            QStringLiteral("Global shortcut binding was declined or cancelled");
    } else if (!results.contains(QStringLiteral("shortcuts"))) {
        diagnostic_ = QStringLiteral(
            "The portal completed binding but returned no shortcut list");
    } else {
        diagnostic_ = QStringLiteral("Global shortcuts are registered");
    }
    emit availabilityChanged();
}

void PortalHotkeyProvider::onPortalActivated(
    const QDBusObjectPath &session,
    const QString &shortcutId,
    qulonglong timestamp,
    const QVariantMap &options)
{
    Q_UNUSED(timestamp)
    Q_UNUSED(options)
    if (!session_.path().isEmpty() && session.path() == session_.path()) {
        qInfo().noquote() << "Global shortcut activated:" << shortcutId;
        emit activated(shortcutId);
    }
}

} // namespace lac
