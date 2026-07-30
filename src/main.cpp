#include "mainwindow.h"

#include "linuxautoclicker/ipc.h"

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QDebug>
#include <QMessageBox>

int main(int argc, char **argv)
{
    QApplication application(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("linuxautoclicker"));
    QCoreApplication::setApplicationVersion(QStringLiteral(LAC_VERSION));
    QCoreApplication::setOrganizationName(QStringLiteral("linuxautoclicker"));
    QGuiApplication::setDesktopFileName(QStringLiteral(LAC_APP_ID));
    QApplication::setQuitOnLastWindowClosed(false);

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("Wayland autoclicker and visual macro editor"));
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption showOption(
        QStringLiteral("show"), QStringLiteral("Show the application window"));
    const QCommandLineOption toggleAutoOption(
        QStringLiteral("toggle-autoclicker"),
        QStringLiteral("Toggle the configured autoclicker"));
    const QCommandLineOption toggleRecordingOption(
        QStringLiteral("toggle-recording"),
        QStringLiteral("Toggle recording"));
    const QCommandLineOption stopOption(
        QStringLiteral("stop-all"),
        QStringLiteral("Immediately cancel playback and recording"));
    const QCommandLineOption runScriptOption(
        QStringLiteral("run-script"),
        QStringLiteral("Run the macro identified by UUID"),
        QStringLiteral("uuid"));
    const QCommandLineOption backgroundOption(
        QStringLiteral("background"),
        QStringLiteral("Start without showing the main window"));
    parser.addOptions({showOption, toggleAutoOption, toggleRecordingOption,
                       stopOption, runScriptOption, backgroundOption});
    parser.process(application);

    lac::InstanceCommand command{QStringLiteral("show"), {}};
    if (parser.isSet(toggleAutoOption)) {
        command.command = QStringLiteral("toggle-autoclicker");
    } else if (parser.isSet(toggleRecordingOption)) {
        command.command = QStringLiteral("toggle-recording");
    } else if (parser.isSet(stopOption)) {
        command.command = QStringLiteral("stop-all");
    } else if (parser.isSet(runScriptOption)) {
        const QUuid uuid(parser.value(runScriptOption));
        if (uuid.isNull()) {
            parser.showHelp(2);
        }
        command = {QStringLiteral("run-script"),
                   uuid.toString(QUuid::WithoutBraces)};
    } else if (parser.isSet(backgroundOption)) {
        command.command = QStringLiteral("background");
    }

    lac::InstanceServer instance;
    QString error;
    if (!instance.listen(&error)) {
        if (lac::InstanceServer::send(command, &error)) {
            return 0;
        }
        const QString message =
            QStringLiteral("Could not contact the running instance: %1").arg(error);
        // Compositor key bindings run these commands headlessly; a modal dialog
        // there would keep an invisible process alive until someone dismissed it.
        if (command.command == QStringLiteral("show")) {
            QMessageBox::critical(
                nullptr, QStringLiteral("linuxautoclicker"), message);
        } else {
            qCritical().noquote() << message;
        }
        return 1;
    }

    // Nothing was running, so there is nothing to stop. Starting the whole
    // application to cancel idle playback would only leave a stray process.
    if (command.command == QStringLiteral("stop-all")) {
        return 0;
    }

    lac::MainWindow window;
    QObject::connect(&instance, &lac::InstanceServer::commandReceived,
                     &window, &lac::MainWindow::executeCommand);
    if (command.command == QStringLiteral("show")) {
        window.show();
    } else if (command.command != QStringLiteral("background")) {
        QTimer::singleShot(0, &window,
                           [&window, command] { window.executeCommand(command); });
    }
    return application.exec();
}
