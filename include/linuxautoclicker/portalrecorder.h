#pragma once

#include "linuxautoclicker/evdevrecorder.h"

#include <QProcess>

namespace lac {

class WdotoolRecorder final : public IRecorderBackend {
    Q_OBJECT
public:
    explicit WdotoolRecorder(
        QString executable = QStringLiteral("wdotool"),
        QObject *parent = nullptr);
    ~WdotoolRecorder() override;

    void setFilters(const EventFilters &filters);
    void setSuppressedChord(const QString &chord);
    void setScreenLayout(const QVector<ScreenSnapshot> &layout);

public slots:
    void refreshDevices() override;
    void startRecording() override;
    void pauseRecording(bool paused) override;
    void stopRecording() override;

private slots:
    void processFinished(int exitCode, QProcess::ExitStatus status);

private:
    QString executable_;
    QString tracePath_;
    EventFilters filters_;
    QString suppressedChord_ = QStringLiteral("CTRL+SHIFT+F7");
    QVector<ScreenSnapshot> layout_;
    QProcess process_;
    bool recording_ = false;
    bool stopping_ = false;
};

} // namespace lac
