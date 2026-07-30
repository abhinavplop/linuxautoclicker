#include "linuxautoclicker/ipc.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QThread>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

namespace lac {
namespace {

// The socket and the instance lock live in a private per-user directory, and
// the directory permissions are what keep other users out. The socket itself
// is deliberately created with the default socket options:
// QLocalServer::UserAccessOption binds inside a throwaway directory and then
// renames the result over the requested path, so it silently replaces the
// socket of an instance that is already listening instead of failing with
// AddressInUseError. Every command-line invocation would then become a second
// primary instance rather than forwarding its command.
QString runtimeDirectory()
{
#ifdef Q_OS_UNIX
    QString path = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (path.isEmpty()) {
        path = QDir::tempPath()
            + QStringLiteral("/linuxautoclicker-%1")
                  .arg(static_cast<qulonglong>(::getuid()));
    } else {
        path += QStringLiteral("/linuxautoclicker");
    }
    QDir().mkpath(path);
    QFile::setPermissions(path,
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner
                              | QFileDevice::ExeOwner);
    return path;
#else
    const QString path =
        QDir::tempPath() + QStringLiteral("/linuxautoclicker");
    QDir().mkpath(path);
    return path;
#endif
}

} // namespace

InstanceServer::InstanceServer(QObject *parent)
    : QObject(parent)
{
    connect(&server_, &QLocalServer::newConnection,
            this, &InstanceServer::acceptConnection);
}

QString InstanceServer::serverName()
{
    return runtimeDirectory()
        + QStringLiteral("/instance-v%1").arg(kIpcProtocolVersion);
}

QString InstanceServer::lockFileName()
{
    return serverName() + QStringLiteral(".lock");
}

bool InstanceServer::listen(QString *error)
{
    if (server_.isListening()) {
        return true;
    }

    // Elect the primary instance with a lock file rather than with the socket
    // itself. The holder keeps the lock for its whole lifetime, so a later
    // process can never take over a socket that a live instance still serves.
    // A lock whose owner died is detected as stale and reclaimed here.
    auto lock = std::make_unique<QLockFile>(lockFileName());
    lock->setStaleLockTime(0);
    if (!lock->tryLock(0)) {
        if (error) {
            *error = QStringLiteral("Another instance is running");
        }
        return false;
    }

    // Holding the lock proves nothing is listening, so a socket left behind by
    // a killed instance is stale and safe to replace.
    QLocalServer::removeServer(serverName());
    if (!server_.listen(serverName())) {
        if (error) {
            *error = server_.errorString();
        }
        return false;
    }
    lock_ = std::move(lock);
    return true;
}

bool InstanceServer::isPrimary() const
{
    return server_.isListening();
}

bool InstanceServer::send(const InstanceCommand &command, QString *error)
{
    // The primary instance may still be between taking the instance lock and
    // listening on the socket, so give it a moment before giving up.
    constexpr int kAttempts = 5;
    QLocalSocket socket;
    for (int attempt = 0; attempt < kAttempts; ++attempt) {
        socket.connectToServer(serverName());
        if (socket.waitForConnected(200)) {
            break;
        }
        socket.abort();
        if (attempt + 1 == kAttempts) {
            if (error) {
                *error = socket.errorString();
            }
            return false;
        }
        QThread::msleep(100);
    }
    const QJsonObject message{
        {QStringLiteral("version"), kIpcProtocolVersion},
        {QStringLiteral("command"), command.command},
        {QStringLiteral("argument"), command.argument},
    };
    QByteArray bytes = QJsonDocument(message).toJson(QJsonDocument::Compact);
    bytes.append('\n');
    if (socket.write(bytes) != bytes.size() || !socket.waitForBytesWritten(1000)) {
        if (error) {
            *error = socket.errorString();
        }
        return false;
    }
    socket.disconnectFromServer();
    return true;
}

void InstanceServer::acceptConnection()
{
    while (server_.hasPendingConnections()) {
        QLocalSocket *socket = server_.nextPendingConnection();
        if (!socket) {
            continue;
        }
        const auto consume = [this, socket] {
            QByteArray buffer = socket->property("lac.ipc.buffer").toByteArray();
            buffer.append(socket->readAll());
            if (buffer.size() > 65'536) {
                socket->abort();
                socket->deleteLater();
                return;
            }
            const qsizetype delimiter = buffer.indexOf('\n');
            if (delimiter < 0) {
                socket->setProperty("lac.ipc.buffer", buffer);
                return;
            }
            const auto json =
                QJsonDocument::fromJson(buffer.first(delimiter));
            if (!json.isObject()) {
                socket->abort();
                return;
            }
            const auto object = json.object();
            if (object.value(QStringLiteral("version")).toInt()
                != kIpcProtocolVersion) {
                return;
            }
            emit commandReceived(
                {object.value(QStringLiteral("command")).toString(),
                 object.value(QStringLiteral("argument")).toString()});
            socket->disconnectFromServer();
        };
        connect(socket, &QLocalSocket::readyRead, this, consume);
        connect(socket, &QLocalSocket::disconnected,
                socket, &QLocalSocket::deleteLater);
        if (socket->bytesAvailable() > 0) {
            consume();
        }
    }
}

InstanceCommand commandFromArguments(const QStringList &arguments, QString *error)
{
    if (arguments.isEmpty()) {
        return {QStringLiteral("show"), {}};
    }
    const QString command = arguments.first();
    if (command == QStringLiteral("--show")) {
        return {QStringLiteral("show"), {}};
    }
    if (command == QStringLiteral("--toggle-autoclicker")) {
        return {QStringLiteral("toggle-autoclicker"), {}};
    }
    if (command == QStringLiteral("--toggle-recording")) {
        return {QStringLiteral("toggle-recording"), {}};
    }
    if (command == QStringLiteral("--stop-all")) {
        return {QStringLiteral("stop-all"), {}};
    }
    if (command == QStringLiteral("--background")) {
        return {QStringLiteral("background"), {}};
    }
    if (command == QStringLiteral("--run-script") && arguments.size() == 2) {
        return {QStringLiteral("run-script"), arguments.at(1)};
    }
    if (error) {
        *error = QStringLiteral("Invalid command-line action");
    }
    return {};
}

} // namespace lac
