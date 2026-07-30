#pragma once

#include "linuxautoclicker/automation.h"

#include <QDBusInterface>
#include <QDBusPendingCallWatcher>

namespace lac {

class PortalHotkeyProvider final : public IHotkeyProvider {
    Q_OBJECT
public:
    explicit PortalHotkeyProvider(QObject *parent = nullptr);

    [[nodiscard]] bool available() const override;
    [[nodiscard]] QString diagnostic() const override;
    [[nodiscard]] static QString sessionPathFromResults(
        const QVariantMap &results);
    void setControlShortcuts(const QString &toggleAutoclicker,
                             const QString &toggleRecording,
                             const QString &emergencyStop);
    void setMacroShortcuts(
        const QList<QPair<QString, QString>> &idAndPreferredTrigger);

public slots:
    void registerDefaults() override;

private slots:
    void onCreateResponse(uint response, const QVariantMap &results);
    void onBindResponse(uint response, const QVariantMap &results);
    void onPortalActivated(const QDBusObjectPath &session,
                           const QString &shortcutId,
                           qulonglong timestamp,
                           const QVariantMap &options);

private:
    void refreshAvailability();
    void bindShortcuts();

    bool available_ = false;
    QString diagnostic_;
    QDBusObjectPath session_;
    QList<QPair<QString, QString>> macroShortcuts_;
    QString toggleAutoclicker_ = QStringLiteral("CTRL+SHIFT+F6");
    QString toggleRecording_ = QStringLiteral("CTRL+SHIFT+F7");
    QString emergencyStop_ = QStringLiteral("CTRL+SHIFT+F8");
};

} // namespace lac
