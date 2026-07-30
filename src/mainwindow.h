#pragma once

#include "linuxautoclicker/cursorposition.h"
#include "linuxautoclicker/evdevrecorder.h"
#include "linuxautoclicker/hotkeys.h"
#include "linuxautoclicker/ipc.h"
#include "linuxautoclicker/portalrecorder.h"
#include "linuxautoclicker/scriptstore.h"
#include "linuxautoclicker/wdotoolbackend.h"

#include <QElapsedTimer>
#include <QMainWindow>
#include <QPointer>
#include <QSystemTrayIcon>
#include <QTimer>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class QTabWidget;
class QTextEdit;
class QTreeWidget;
class QTreeWidgetItem;

namespace lac {

class MainWindow final : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

public slots:
    void executeCommand(const lac::InstanceCommand &command);

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    QWidget *buildAutoClickerPage();
    QWidget *buildMacrosPage();
    QWidget *buildRecorderPage();
    QWidget *buildSettingsPage();
    void buildTray();
    void loadSettings();
    void saveSettings();
    void refreshScripts();
    void selectScript(const QUuid &uuid);
    void loadSelectedScript();
    void saveCurrentScript();
    void rebuildActionTree();
    void addAction();
    void editSelectedAction();
    void pickPositionFor(QTreeWidgetItem *item);
    void resolveNextRecordedPosition();
    void refreshDevices(const QList<InputDevice> &devices);
    void startRecording();
    void acceptRecording(const QVector<Action> &actions);
    void refreshDiagnostics();
    void setPlaybackUi(bool active, const QString &label = {});
    [[nodiscard]] MacroDocument currentDocumentFromUi() const;
    [[nodiscard]] QVector<Action> actionsFromTree(
        const QTreeWidgetItem *parent = nullptr) const;
    [[nodiscard]] QTreeWidgetItem *itemForAction(const Action &action) const;
    [[nodiscard]] QVector<ScreenSnapshot> currentLayout() const;

    WdotoolBackend playback_;
    CursorPositionProvider cursor_;
    EvdevRecorder recorder_;
    WdotoolRecorder portalRecorder_;
    PortalHotkeyProvider hotkeys_;
    ScriptStore store_;
    QList<StoredScript> scripts_;
    std::optional<MacroDocument> currentDocument_;
    std::optional<InstanceCommand> pendingPlaybackCommand_;

    QTabWidget *pages_ = nullptr;
    QLabel *playbackStatus_ = nullptr;
    QComboBox *clickButton_ = nullptr;
    QComboBox *clickType_ = nullptr;
    QComboBox *rateMode_ = nullptr;
    QDoubleSpinBox *rateValue_ = nullptr;
    QSpinBox *variance_ = nullptr;
    QSpinBox *startDelay_ = nullptr;
    QCheckBox *finiteClicks_ = nullptr;
    QSpinBox *clickCount_ = nullptr;
    QPushButton *autoStartStop_ = nullptr;

    QLineEdit *scriptSearch_ = nullptr;
    QListWidget *scriptList_ = nullptr;
    QLineEdit *scriptName_ = nullptr;
    QTextEdit *scriptDescription_ = nullptr;
    QLineEdit *scriptHotkey_ = nullptr;
    QCheckBox *scriptUntilStopped_ = nullptr;
    QSpinBox *scriptRepeatCount_ = nullptr;
    QDoubleSpinBox *scriptSpeed_ = nullptr;
    QTreeWidget *actionTree_ = nullptr;
    QComboBox *newActionType_ = nullptr;
    QLabel *actionProperties_ = nullptr;

    QComboBox *recorderBackend_ = nullptr;
    QListWidget *deviceList_ = nullptr;
    QCheckBox *recordKeyboard_ = nullptr;
    QCheckBox *recordButtons_ = nullptr;
    QCheckBox *recordMotion_ = nullptr;
    QCheckBox *recordScroll_ = nullptr;
    QSpinBox *recordCountdown_ = nullptr;
    QLabel *recordElapsed_ = nullptr;
    QLabel *recordEventCount_ = nullptr;
    QPushButton *recordStartStop_ = nullptr;
    QPushButton *recordPause_ = nullptr;
    QTimer recordTimer_;
    QElapsedTimer recordClock_;
    qint64 recordEvents_ = 0;
    bool recording_ = false;
    bool recordPaused_ = false;
    bool recordCountdownPending_ = false;
    quint64 recordCountdownGeneration_ = 0;

    QCheckBox *backgroundMode_ = nullptr;
    QCheckBox *autostart_ = nullptr;
    QLineEdit *toggleAutoHotkey_ = nullptr;
    QLineEdit *toggleRecordingHotkey_ = nullptr;
    QLineEdit *emergencyStopHotkey_ = nullptr;
    QTextEdit *diagnostics_ = nullptr;
    QLabel *hotkeyStatus_ = nullptr;
    QSystemTrayIcon *tray_ = nullptr;
    bool resolvingRecordedPositions_ = false;
};

} // namespace lac
