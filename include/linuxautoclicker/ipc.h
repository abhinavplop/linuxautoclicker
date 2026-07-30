#pragma once

#include <QLocalServer>
#include <QLockFile>
#include <QObject>
#include <QStringList>

#include <memory>

namespace lac {

inline constexpr int kIpcProtocolVersion = 1;

struct InstanceCommand {
    QString command;
    QString argument;
};

class InstanceServer final : public QObject {
    Q_OBJECT
public:
    explicit InstanceServer(QObject *parent = nullptr);

    [[nodiscard]] bool listen(QString *error = nullptr);
    [[nodiscard]] bool isPrimary() const;
    [[nodiscard]] static bool send(const InstanceCommand &command,
                                   QString *error = nullptr);
    [[nodiscard]] static QString serverName();
    [[nodiscard]] static QString lockFileName();

signals:
    void commandReceived(const lac::InstanceCommand &command);

private slots:
    void acceptConnection();

private:
    QLocalServer server_;
    std::unique_ptr<QLockFile> lock_;
};

[[nodiscard]] InstanceCommand commandFromArguments(const QStringList &arguments,
                                                   QString *error = nullptr);

} // namespace lac

Q_DECLARE_METATYPE(lac::InstanceCommand)
