#include "mainwindow.h"

#include "linuxautoclicker/coordinates.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDebug>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QSaveFile>
#include <QScreen>
#include <QSettings>
#include <QSpinBox>
#include <QStatusBar>
#include <QSplitter>
#include <QStandardPaths>
#include <QStyle>
#include <QTabWidget>
#include <QTextEdit>
#include <QTimer>
#include <QToolBar>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <functional>

namespace lac {
namespace {

class PositionOverlay final : public QWidget {
public:
    explicit PositionOverlay(std::function<void(QPointF, QScreen *)> callback)
        : callback_(std::move(callback))
    {
        setWindowFlags(Qt::Tool | Qt::FramelessWindowHint
                       | Qt::WindowStaysOnTopHint);
        setAttribute(Qt::WA_DeleteOnClose);
        setCursor(Qt::CrossCursor);
        setStyleSheet(QStringLiteral(
            "background: rgba(25, 118, 210, 55);"
            "border: 2px solid rgba(255,255,255,180);"));
        QRect virtualGeometry;
        for (const auto *screen : QGuiApplication::screens()) {
            virtualGeometry = virtualGeometry.united(screen->geometry());
        }
        setGeometry(virtualGeometry);
        auto *label = new QLabel(
            QStringLiteral("Click the exact playback position\nPress Esc to cancel"), this);
        label->setAlignment(Qt::AlignCenter);
        label->setStyleSheet(QStringLiteral(
            "QLabel { color: white; background: rgba(0,0,0,180);"
            "font-size: 18px; padding: 18px; border-radius: 8px; }"));
        auto *layout = new QVBoxLayout(this);
        layout->addStretch();
        layout->addWidget(label, 0, Qt::AlignCenter);
        layout->addStretch();
    }

protected:
    void mousePressEvent(QMouseEvent *event) override
    {
        const QPointF global = event->globalPosition();
        QScreen *screen = QGuiApplication::screenAt(global.toPoint());
        if (screen && callback_) {
            callback_(global, screen);
        }
        close();
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        if (event->key() == Qt::Key_Escape) {
            close();
            return;
        }
        QWidget::keyPressEvent(event);
    }

private:
    std::function<void(QPointF, QScreen *)> callback_;
};

QPushButton *button(const QString &text, QLayout *layout)
{
    auto *result = new QPushButton(text);
    layout->addWidget(result);
    return result;
}

QString desktopName()
{
    const QString desktop = qEnvironmentVariable("XDG_CURRENT_DESKTOP");
    return desktop.isEmpty() ? QStringLiteral("Unknown") : desktop;
}

QString hyprlandExecBind(const QString &trigger,
                         const QString &executable,
                         const QString &command)
{
    QStringList parts =
        trigger.trimmed().split(QLatin1Char('+'), Qt::SkipEmptyParts);
    QString key = parts.isEmpty() ? trigger.trimmed() : parts.takeLast().trimmed();
    for (QString &part : parts) {
        part = part.trimmed().toUpper();
    }
    QString quotedExecutable = executable;
    quotedExecutable.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return QStringLiteral("bind = %1, %2, exec, \"%3\" %4")
        .arg(parts.join(QLatin1Char(' ')), key, quotedExecutable, command);
}

} // namespace

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , playback_(QStringLiteral("wdotool"), this)
    , cursor_(QStringLiteral("wdotool"))
    , recorder_(this)
    , portalRecorder_(QStringLiteral("wdotool"), this)
    , hotkeys_(this)
    , store_()
{
    setWindowTitle(QStringLiteral("linuxautoclicker"));
    setMinimumSize(980, 640);
    resize(1180, 760);

    pages_ = new QTabWidget(this);
    pages_->setDocumentMode(true);
    pages_->setTabPosition(QTabWidget::West);
    pages_->addTab(buildAutoClickerPage(), QStringLiteral("Auto Clicker"));
    pages_->addTab(buildMacrosPage(), QStringLiteral("Macros"));
    pages_->addTab(buildRecorderPage(), QStringLiteral("Recorder"));
    pages_->addTab(buildSettingsPage(), QStringLiteral("Settings & Diagnostics"));
    setCentralWidget(pages_);

    connect(&playback_, &IPlaybackBackend::started, this,
            [this](const QString &label) { setPlaybackUi(true, label); });
    connect(&playback_, &IPlaybackBackend::finished, this,
            [this] { setPlaybackUi(false); });
    connect(&playback_, &IPlaybackBackend::failed, this,
            [this](const QString &message) {
                setPlaybackUi(false);
                if (isVisible()) {
                    QMessageBox::critical(
                        this, QStringLiteral("Playback failed"), message);
                } else if (tray_) {
                    tray_->showMessage(
                        QStringLiteral("Playback failed"), message,
                        QSystemTrayIcon::Critical);
                } else {
                    qWarning().noquote() << "Playback failed:" << message;
                }
                refreshDiagnostics();
            });
    connect(&playback_, &IPlaybackBackend::capabilitiesChanged,
            this, [this](const PlaybackCapabilities &capabilities) {
                autoStartStop_->setEnabled(
                    capabilities.available || playback_.isBusy());
                refreshDiagnostics();
                if (!pendingPlaybackCommand_) {
                    return;
                }
                const InstanceCommand pending = *pendingPlaybackCommand_;
                pendingPlaybackCommand_.reset();
                if (!capabilities.available) {
                    const QString message = capabilities.diagnostic.isEmpty()
                        ? QStringLiteral(
                              "No wdotool playback backend is available")
                        : capabilities.diagnostic;
                    playbackStatus_->setText(QStringLiteral("Unavailable"));
                    if (isVisible()) {
                        QMessageBox::critical(
                            this, QStringLiteral("Playback unavailable"), message);
                    } else if (tray_) {
                        tray_->showMessage(
                            QStringLiteral("Playback unavailable"), message,
                            QSystemTrayIcon::Critical);
                    } else {
                        qWarning().noquote()
                            << "Playback unavailable:" << message;
                    }
                    return;
                }
                QTimer::singleShot(
                    0, this,
                    [this, pending] { executeCommand(pending); });
            });

    connect(&recorder_, &EvdevRecorder::devicesChanged,
            this, &MainWindow::refreshDevices);
    connect(&recorder_, &IRecorderBackend::recordingStarted, this, [this] {
        recording_ = true;
        recordClock_.restart();
        recordTimer_.start();
        recordStartStop_->setText(QStringLiteral("Stop"));
        recordPause_->setEnabled(true);
    });
    connect(&recorder_, &IRecorderBackend::eventCaptured, this,
            [this](qint64 count) {
                recordEvents_ = count;
                recordEventCount_->setText(QString::number(count));
            });
    connect(&recorder_, &IRecorderBackend::recordingStopped,
            this, &MainWindow::acceptRecording);
    connect(&recorder_, &IRecorderBackend::recordingError, this,
            [this](const QString &message) {
                QMessageBox::warning(this, QStringLiteral("Recording"), message);
                recording_ = false;
                recordTimer_.stop();
                recordStartStop_->setText(QStringLiteral("Start recording"));
                recordPause_->setEnabled(false);
                refreshDiagnostics();
            });
    connect(&portalRecorder_, &IRecorderBackend::recordingStarted, this, [this] {
        recording_ = true;
        recordStartStop_->setEnabled(true);
        recordClock_.restart();
        recordTimer_.start();
        recordStartStop_->setText(QStringLiteral("Stop"));
        recordPause_->setEnabled(false);
    });
    connect(&portalRecorder_, &IRecorderBackend::recordingStopped,
            this, &MainWindow::acceptRecording);
    connect(&portalRecorder_, &IRecorderBackend::recordingError, this,
            [this](const QString &message) {
                QMessageBox::warning(this, QStringLiteral("Recording"), message);
                recording_ = false;
                recordStartStop_->setEnabled(true);
                recordTimer_.stop();
                recordStartStop_->setText(QStringLiteral("Start recording"));
                recordPause_->setEnabled(false);
                refreshDiagnostics();
            });

    connect(&hotkeys_, &IHotkeyProvider::activated, this,
            [this](const QString &id) {
                if (id.startsWith(QStringLiteral("script-"))) {
                    executeCommand(
                        {QStringLiteral("run-script"),
                         id.sliced(QStringLiteral("script-").size())});
                } else {
                    executeCommand({id, {}});
                }
            });
    connect(&hotkeys_, &IHotkeyProvider::availabilityChanged,
            this, [this] {
                qInfo().noquote()
                    << "Global shortcuts:" << hotkeys_.diagnostic();
                refreshDiagnostics();
            });

    connect(&recordTimer_, &QTimer::timeout, this, [this] {
        const qint64 elapsed = recordClock_.elapsed() / 1000;
        recordElapsed_->setText(
            QStringLiteral("%1:%2")
                .arg(elapsed / 60, 2, 10, QLatin1Char('0'))
                .arg(elapsed % 60, 2, 10, QLatin1Char('0')));
    });
    recordTimer_.setInterval(250);

    buildTray();
    loadSettings();
    refreshScripts();
    recorder_.refreshDevices();
    QTimer::singleShot(0, &playback_, &WdotoolBackend::probe);
    QTimer::singleShot(100, &hotkeys_, &PortalHotkeyProvider::registerDefaults);
}

MainWindow::~MainWindow()
{
    saveSettings();
}

QWidget *MainWindow::buildAutoClickerPage()
{
    auto *page = new QWidget;
    auto *outer = new QVBoxLayout(page);
    auto *title = new QLabel(QStringLiteral("<h1>Auto Clicker</h1>"));
    outer->addWidget(title);
    outer->addWidget(new QLabel(
        QStringLiteral("Inject clicks through the active Wayland-capable wdotool backend.")));

    auto *form = new QFormLayout;
    clickButton_ = new QComboBox;
    clickButton_->addItem(QStringLiteral("Left"), 1);
    clickButton_->addItem(QStringLiteral("Middle"), 2);
    clickButton_->addItem(QStringLiteral("Right"), 3);
    form->addRow(QStringLiteral("Mouse button"), clickButton_);

    clickType_ = new QComboBox;
    clickType_->addItems({QStringLiteral("Single click"),
                          QStringLiteral("Double click")});
    form->addRow(QStringLiteral("Click type"), clickType_);

    auto *rateRow = new QWidget;
    auto *rateLayout = new QHBoxLayout(rateRow);
    rateLayout->setContentsMargins(0, 0, 0, 0);
    rateMode_ = new QComboBox;
    rateMode_->addItems({QStringLiteral("Interval (ms)"),
                         QStringLiteral("Clicks per second")});
    rateValue_ = new QDoubleSpinBox;
    rateValue_->setRange(0.1, 60'000);
    rateValue_->setDecimals(2);
    rateValue_->setValue(100);
    rateLayout->addWidget(rateMode_);
    rateLayout->addWidget(rateValue_);
    form->addRow(QStringLiteral("Rate"), rateRow);
    connect(rateMode_, &QComboBox::currentIndexChanged, this, [this](int mode) {
        if (mode == 0) {
            rateValue_->setRange(1, 60'000);
            rateValue_->setValue(100);
            rateValue_->setSuffix(QStringLiteral(" ms"));
        } else {
            rateValue_->setRange(0.1, 1000);
            rateValue_->setValue(10);
            rateValue_->setSuffix(QStringLiteral(" /s"));
        }
    });
    rateValue_->setSuffix(QStringLiteral(" ms"));

    variance_ = new QSpinBox;
    variance_->setRange(0, 99);
    variance_->setSuffix(QStringLiteral(" ms"));
    form->addRow(QStringLiteral("Random variance (±)"), variance_);
    const auto updateVarianceLimit = [this] {
        const int interval = rateMode_->currentIndex() == 0
            ? qRound(rateValue_->value())
            : std::max(1, qRound(1000.0 / rateValue_->value()));
        variance_->setMaximum(std::max(0, interval - 1));
    };
    connect(rateValue_, &QDoubleSpinBox::valueChanged,
            this, [updateVarianceLimit](double) { updateVarianceLimit(); });
    connect(rateMode_, &QComboBox::currentIndexChanged,
            this, [updateVarianceLimit](int) {
                QTimer::singleShot(0, updateVarianceLimit);
            });
    startDelay_ = new QSpinBox;
    startDelay_->setRange(0, 3'600'000);
    startDelay_->setSuffix(QStringLiteral(" ms"));
    form->addRow(QStringLiteral("Start delay"), startDelay_);

    auto *countRow = new QWidget;
    auto *countLayout = new QHBoxLayout(countRow);
    countLayout->setContentsMargins(0, 0, 0, 0);
    finiteClicks_ = new QCheckBox(QStringLiteral("Stop after"));
    clickCount_ = new QSpinBox;
    clickCount_->setRange(1, 10'000'000);
    clickCount_->setValue(100);
    clickCount_->setEnabled(false);
    countLayout->addWidget(finiteClicks_);
    countLayout->addWidget(clickCount_);
    countLayout->addWidget(new QLabel(QStringLiteral("clicks")));
    countLayout->addStretch();
    connect(finiteClicks_, &QCheckBox::toggled,
            clickCount_, &QSpinBox::setEnabled);
    form->addRow(QStringLiteral("Repetition"), countRow);
    outer->addLayout(form);
    outer->addStretch();

    playbackStatus_ = new QLabel(QStringLiteral("Idle"));
    autoStartStop_ = new QPushButton(QStringLiteral("Start"));
    autoStartStop_->setMinimumHeight(44);
    connect(autoStartStop_, &QPushButton::clicked, this, [this] {
        if (playback_.isBusy()) {
            playback_.cancel();
            return;
        }
        AutoClickConfig config;
        config.mouseButton = clickButton_->currentData().toInt();
        config.doubleClick = clickType_->currentIndex() == 1;
        config.intervalMs = rateMode_->currentIndex() == 0
            ? qRound(rateValue_->value())
            : std::max(1, qRound(1000.0 / rateValue_->value()));
        config.varianceMs = variance_->value();
        config.startDelayMs = startDelay_->value();
        config.untilStopped = !finiteClicks_->isChecked();
        config.clickCount = clickCount_->value();
        playback_.runAutoClick(config);
    });
    outer->addWidget(playbackStatus_);
    outer->addWidget(autoStartStop_);
    return page;
}

QWidget *MainWindow::buildMacrosPage()
{
    auto *page = new QWidget;
    auto *outer = new QVBoxLayout(page);
    auto *toolbar = new QHBoxLayout;
    scriptSearch_ = new QLineEdit;
    scriptSearch_->setPlaceholderText(QStringLiteral("Search macros…"));
    toolbar->addWidget(scriptSearch_, 1);
    auto *newButton = button(QStringLiteral("New"), toolbar);
    auto *duplicateButton = button(QStringLiteral("Duplicate"), toolbar);
    auto *importButton = button(QStringLiteral("Import"), toolbar);
    auto *exportButton = button(QStringLiteral("Export"), toolbar);
    auto *deleteButton = button(QStringLiteral("Delete"), toolbar);
    outer->addLayout(toolbar);

    auto *splitter = new QSplitter;
    scriptList_ = new QListWidget;
    scriptList_->setMinimumWidth(220);
    splitter->addWidget(scriptList_);

    auto *editor = new QWidget;
    auto *editorLayout = new QVBoxLayout(editor);
    auto *metadata = new QFormLayout;
    scriptName_ = new QLineEdit;
    scriptDescription_ = new QTextEdit;
    scriptDescription_->setMaximumHeight(72);
    scriptHotkey_ = new QLineEdit;
    scriptHotkey_->setPlaceholderText(
        QStringLiteral("Optional portal trigger, e.g. Ctrl+Alt+M"));
    metadata->addRow(QStringLiteral("Name"), scriptName_);
    metadata->addRow(QStringLiteral("Description"), scriptDescription_);
    metadata->addRow(QStringLiteral("Hotkey"), scriptHotkey_);

    auto *playbackRow = new QWidget;
    auto *playbackLayout = new QHBoxLayout(playbackRow);
    playbackLayout->setContentsMargins(0, 0, 0, 0);
    scriptUntilStopped_ =
        new QCheckBox(QStringLiteral("Repeat macro until stopped"));
    scriptRepeatCount_ = new QSpinBox;
    scriptRepeatCount_->setRange(1, kMaxRepeatCount);
    scriptSpeed_ = new QDoubleSpinBox;
    scriptSpeed_->setRange(0.05, 100);
    scriptSpeed_->setValue(1);
    scriptSpeed_->setSuffix(QStringLiteral("× speed"));
    playbackLayout->addWidget(scriptUntilStopped_);
    playbackLayout->addWidget(new QLabel(QStringLiteral("Count")));
    playbackLayout->addWidget(scriptRepeatCount_);
    playbackLayout->addWidget(scriptSpeed_);
    playbackLayout->addStretch();
    metadata->addRow(QStringLiteral("Playback"), playbackRow);
    connect(scriptUntilStopped_, &QCheckBox::toggled,
            scriptRepeatCount_, &QSpinBox::setDisabled);
    editorLayout->addLayout(metadata);

    actionTree_ = new QTreeWidget;
    actionTree_->setHeaderLabels(
        {QStringLiteral("Action"), QStringLiteral("Details")});
    actionTree_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    actionTree_->header()->setStretchLastSection(true);
    actionTree_->setDragDropMode(QAbstractItemView::InternalMove);
    actionTree_->setDefaultDropAction(Qt::MoveAction);
    actionTree_->setSelectionMode(QAbstractItemView::SingleSelection);
    editorLayout->addWidget(actionTree_, 1);

    auto *actionBar = new QHBoxLayout;
    newActionType_ = new QComboBox;
    for (const auto type :
         {ActionType::Delay, ActionType::PointerMove, ActionType::MouseClick,
          ActionType::MouseDoubleClick, ActionType::MouseDown,
          ActionType::MouseUp, ActionType::Scroll, ActionType::KeyPress,
          ActionType::KeyDown, ActionType::KeyUp, ActionType::TypeText,
          ActionType::Repeat}) {
        newActionType_->addItem(actionTypeName(type), static_cast<int>(type));
    }
    actionBar->addWidget(newActionType_);
    auto *addButton = button(QStringLiteral("Add action"), actionBar);
    auto *editButton = button(QStringLiteral("Edit / pick position"), actionBar);
    auto *removeButton = button(QStringLiteral("Remove"), actionBar);
    auto *saveButton = button(QStringLiteral("Save"), actionBar);
    auto *runButton = button(QStringLiteral("Run"), actionBar);
    editorLayout->addLayout(actionBar);
    actionProperties_ = new QLabel(QStringLiteral("Select an action to edit it."));
    actionProperties_->setWordWrap(true);
    editorLayout->addWidget(actionProperties_);
    splitter->addWidget(editor);
    splitter->setStretchFactor(1, 1);
    outer->addWidget(splitter);

    connect(scriptSearch_, &QLineEdit::textChanged, this, [this](const QString &text) {
        for (int index = 0; index < scriptList_->count(); ++index) {
            auto *item = scriptList_->item(index);
            item->setHidden(!item->text().contains(text, Qt::CaseInsensitive));
        }
    });
    connect(scriptList_, &QListWidget::currentRowChanged,
            this, [this] { loadSelectedScript(); });
    connect(actionTree_, &QTreeWidget::itemSelectionChanged, this, [this] {
        auto *item = actionTree_->currentItem();
        actionProperties_->setText(
            item ? actionSummary(item->data(0, Qt::UserRole).value<Action>())
                 : QStringLiteral("Select an action to edit it."));
    });
    connect(actionTree_, &QTreeWidget::itemDoubleClicked,
            this, [this] { editSelectedAction(); });
    connect(addButton, &QPushButton::clicked, this, &MainWindow::addAction);
    connect(editButton, &QPushButton::clicked,
            this, &MainWindow::editSelectedAction);
    connect(removeButton, &QPushButton::clicked, this, [this] {
        auto *item = actionTree_->currentItem();
        if (!item) {
            return;
        }
        if (item->parent()) {
            item->parent()->removeChild(item);
            delete item;
        } else {
            delete actionTree_->takeTopLevelItem(
                actionTree_->indexOfTopLevelItem(item));
        }
    });
    connect(saveButton, &QPushButton::clicked,
            this, &MainWindow::saveCurrentScript);
    connect(runButton, &QPushButton::clicked, this, [this] {
        const auto document = currentDocumentFromUi();
        const auto validation = validateScript(document);
        if (!validation.ok()) {
            QMessageBox::warning(this, QStringLiteral("Cannot run macro"),
                                 validation.errors.join(QLatin1Char('\n')));
            return;
        }
        if (playback_.isBusy()) {
            if (QMessageBox::question(
                    this, QStringLiteral("Replace active playback?"),
                    QStringLiteral(
                        "Another playback job is running. Stop it and run “%1”?")
                        .arg(document.name))
                != QMessageBox::Yes) {
                return;
            }
            playback_.cancel();
        }
        playback_.runMacro(document, currentLayout());
    });

    connect(newButton, &QPushButton::clicked, this, [this] {
        currentDocument_ = MacroDocument{};
        scriptList_->clearSelection();
        scriptName_->setText(currentDocument_->name);
        scriptDescription_->clear();
        scriptHotkey_->clear();
        scriptUntilStopped_->setChecked(false);
        scriptRepeatCount_->setValue(1);
        scriptSpeed_->setValue(1);
        rebuildActionTree();
    });
    connect(duplicateButton, &QPushButton::clicked, this, [this] {
        auto copy = currentDocumentFromUi();
        copy.uuid = QUuid::createUuid();
        copy.name += QStringLiteral(" (copy)");
        copy.createdAt = QDateTime::currentDateTimeUtc();
        copy.updatedAt = copy.createdAt;
        QString error;
        if (!store_.save(copy, &error)) {
            QMessageBox::warning(this, QStringLiteral("Duplicate failed"), error);
            return;
        }
        refreshScripts();
        selectScript(copy.uuid);
    });
    connect(importButton, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(
            this, QStringLiteral("Import macro"), {},
            QStringLiteral("linuxautoclicker scripts (*.lac.json *.json);;All files (*)"));
        if (path.isEmpty()) {
            return;
        }
        auto result = store_.loadFile(path);
        bool nativeScript = result.document.has_value();
        if (!nativeScript) {
            QFile file(path);
            if (file.open(QIODevice::ReadOnly)) {
                result = importWdotoolTrace(
                    file.readAll(), QFileInfo(path).completeBaseName());
            }
        }
        if (!result.document) {
            QMessageBox::warning(this, QStringLiteral("Import failed"),
                                 result.validation.errors.join(QLatin1Char('\n')));
            return;
        }
        result.document->uuid = QUuid::createUuid();
        result.document->createdAt = QDateTime::currentDateTimeUtc();
        result.document->updatedAt = result.document->createdAt;
        currentDocument_ = *result.document;
        scriptList_->clearSelection();
        scriptName_->setText(currentDocument_->name);
        scriptDescription_->setPlainText(currentDocument_->description);
        scriptHotkey_->setText(currentDocument_->hotkey);
        scriptUntilStopped_->setChecked(currentDocument_->playback.untilStopped);
        scriptRepeatCount_->setValue(currentDocument_->playback.repeatCount);
        scriptSpeed_->setValue(currentDocument_->playback.speed);
        rebuildActionTree();
        if (nativeScript) {
            saveCurrentScript();
        }
        if (!result.validation.warnings.isEmpty()) {
            QMessageBox::information(
                this, QStringLiteral("Import notes"),
                result.validation.warnings.join(QLatin1Char('\n')));
        }
    });
    connect(exportButton, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getSaveFileName(
            this, QStringLiteral("Export macro"),
            scriptName_->text() + QStringLiteral(".lac.json"),
            QStringLiteral("linuxautoclicker script (*.lac.json)"));
        if (path.isEmpty()) {
            return;
        }
        QString error;
        if (!store_.exportFile(currentDocumentFromUi(), path, &error)) {
            QMessageBox::warning(this, QStringLiteral("Export failed"), error);
        }
    });
    connect(deleteButton, &QPushButton::clicked, this, [this] {
        if (!currentDocument_
            || QMessageBox::question(
                   this, QStringLiteral("Delete macro"),
                   QStringLiteral("Delete “%1”?").arg(currentDocument_->name))
                != QMessageBox::Yes) {
            return;
        }
        QString error;
        if (!store_.remove(currentDocument_->uuid, &error)) {
            QMessageBox::warning(this, QStringLiteral("Delete failed"), error);
        }
        currentDocument_.reset();
        refreshScripts();
    });
    return page;
}

QWidget *MainWindow::buildRecorderPage()
{
    auto *page = new QWidget;
    auto *outer = new QVBoxLayout(page);
    outer->addWidget(new QLabel(QStringLiteral("<h1>Recorder</h1>")));
    auto *form = new QFormLayout;
    recorderBackend_ = new QComboBox;
    recorderBackend_->addItem(
        QStringLiteral("Portal / automatic (all approved devices)"),
        QStringLiteral("portal"));
    recorderBackend_->addItem(
        QStringLiteral("Physical devices (libevdev)"), QStringLiteral("evdev"));
    form->addRow(QStringLiteral("Capture backend"), recorderBackend_);

    deviceList_ = new QListWidget;
    deviceList_->setMinimumHeight(150);
    form->addRow(QStringLiteral("Physical devices"), deviceList_);

    auto *filters = new QWidget;
    auto *filterLayout = new QHBoxLayout(filters);
    filterLayout->setContentsMargins(0, 0, 0, 0);
    recordKeyboard_ = new QCheckBox(QStringLiteral("Keyboard"));
    recordButtons_ = new QCheckBox(QStringLiteral("Mouse buttons"));
    recordMotion_ = new QCheckBox(QStringLiteral("Pointer movement"));
    recordScroll_ = new QCheckBox(QStringLiteral("Scroll"));
    for (auto *filter :
         {recordKeyboard_, recordButtons_, recordMotion_, recordScroll_}) {
        filter->setChecked(true);
        filterLayout->addWidget(filter);
    }
    filterLayout->addStretch();
    form->addRow(QStringLiteral("Event categories"), filters);

    recordCountdown_ = new QSpinBox;
    recordCountdown_->setRange(0, 10);
    recordCountdown_->setValue(3);
    recordCountdown_->setSuffix(QStringLiteral(" seconds"));
    form->addRow(QStringLiteral("Countdown"), recordCountdown_);
    outer->addLayout(form);

    auto *live = new QHBoxLayout;
    recordElapsed_ = new QLabel(QStringLiteral("00:00"));
    recordEventCount_ = new QLabel(QStringLiteral("0"));
    live->addWidget(new QLabel(QStringLiteral("Elapsed:")));
    live->addWidget(recordElapsed_);
    live->addSpacing(30);
    live->addWidget(new QLabel(QStringLiteral("Events:")));
    live->addWidget(recordEventCount_);
    live->addStretch();
    outer->addLayout(live);
    outer->addStretch();

    auto *controls = new QHBoxLayout;
    recordStartStop_ = button(QStringLiteral("Start recording"), controls);
    recordPause_ = button(QStringLiteral("Pause"), controls);
    recordPause_->setEnabled(false);
    outer->addLayout(controls);
    connect(recordStartStop_, &QPushButton::clicked,
            this, &MainWindow::startRecording);
    connect(recordPause_, &QPushButton::clicked, this, [this] {
        recordPaused_ = !recordPaused_;
        recorder_.pauseRecording(recordPaused_);
        recordPause_->setText(recordPaused_ ? QStringLiteral("Resume")
                                           : QStringLiteral("Pause"));
    });
    connect(recorderBackend_, &QComboBox::currentIndexChanged, this, [this] {
        deviceList_->setEnabled(
            recorderBackend_->currentData().toString() == QStringLiteral("evdev"));
    });
    deviceList_->setEnabled(false);
    return page;
}

QWidget *MainWindow::buildSettingsPage()
{
    auto *page = new QWidget;
    auto *outer = new QVBoxLayout(page);
    outer->addWidget(new QLabel(QStringLiteral("<h1>Settings & Diagnostics</h1>")));
    auto *shortcutForm = new QFormLayout;
    toggleAutoHotkey_ = new QLineEdit;
    toggleRecordingHotkey_ = new QLineEdit;
    emergencyStopHotkey_ = new QLineEdit;
    shortcutForm->addRow(
        QStringLiteral("Toggle autoclicker"), toggleAutoHotkey_);
    shortcutForm->addRow(
        QStringLiteral("Toggle recording"), toggleRecordingHotkey_);
    shortcutForm->addRow(
        QStringLiteral("Emergency stop"), emergencyStopHotkey_);
    outer->addLayout(shortcutForm);
    backgroundMode_ =
        new QCheckBox(QStringLiteral("Keep running when the window is closed"));
    autostart_ =
        new QCheckBox(QStringLiteral("Start linuxautoclicker when I sign in"));
    outer->addWidget(backgroundMode_);
    outer->addWidget(autostart_);
    hotkeyStatus_ = new QLabel;
    hotkeyStatus_->setWordWrap(true);
    outer->addWidget(hotkeyStatus_);
    diagnostics_ = new QTextEdit;
    diagnostics_->setReadOnly(true);
    diagnostics_->setFontFamily(QStringLiteral("monospace"));
    outer->addWidget(diagnostics_, 1);
    auto *actions = new QHBoxLayout;
    auto *refreshButton = button(QStringLiteral("Recheck capabilities"), actions);
    auto *copyButton = button(QStringLiteral("Copy diagnostics"), actions);
    actions->addStretch();
    outer->addLayout(actions);
    connect(refreshButton, &QPushButton::clicked, this, [this] {
        recorder_.refreshDevices();
        playback_.probe();
        hotkeys_.registerDefaults();
        refreshDiagnostics();
    });
    connect(copyButton, &QPushButton::clicked, this, [this] {
        QGuiApplication::clipboard()->setText(diagnostics_->toPlainText());
    });
    const auto updateShortcuts = [this] {
        hotkeys_.setControlShortcuts(
            toggleAutoHotkey_->text(),
            toggleRecordingHotkey_->text(),
            emergencyStopHotkey_->text());
    };
    for (auto *field :
         {toggleAutoHotkey_, toggleRecordingHotkey_, emergencyStopHotkey_}) {
        connect(field, &QLineEdit::editingFinished,
                this, updateShortcuts);
    }
    connect(autostart_, &QCheckBox::toggled, this, [this](bool enabled) {
        const QString directory =
            QStandardPaths::writableLocation(QStandardPaths::ConfigLocation)
            + QStringLiteral("/autostart");
        const QString path =
            directory + QStringLiteral("/org.linuxautoclicker.App.desktop");
        if (!enabled) {
            QFile::remove(path);
            return;
        }
        QDir().mkpath(directory);
        QSaveFile file(path);
        if (file.open(QIODevice::WriteOnly)) {
            const QByteArray entry =
                "[Desktop Entry]\nType=Application\nName=linuxautoclicker\n"
                "Exec=linuxautoclicker --background\n"
                "Icon=org.linuxautoclicker.App\n"
                "X-GNOME-Autostart-enabled=true\n";
            file.write(entry);
            file.commit();
        }
    });
    return page;
}

void MainWindow::buildTray()
{
    if (!QSystemTrayIcon::isSystemTrayAvailable()) {
        return;
    }
    tray_ = new QSystemTrayIcon(
        style()->standardIcon(QStyle::SP_ComputerIcon), this);
    tray_->setToolTip(QStringLiteral("linuxautoclicker"));
    auto *menu = new QMenu(this);
    menu->addAction(QStringLiteral("Show"), this, [this] {
        executeCommand({QStringLiteral("show"), {}});
    });
    menu->addAction(QStringLiteral("Emergency stop"), &playback_,
                    &WdotoolBackend::cancel);
    menu->addSeparator();
    menu->addAction(QStringLiteral("Quit"), qApp, &QCoreApplication::quit);
    tray_->setContextMenu(menu);
    connect(tray_, &QSystemTrayIcon::activated, this,
            [this](QSystemTrayIcon::ActivationReason reason) {
                if (reason == QSystemTrayIcon::Trigger) {
                    executeCommand({QStringLiteral("show"), {}});
                }
            });
    tray_->show();
}

void MainWindow::loadSettings()
{
    QSettings settings;
    backgroundMode_->setChecked(settings.value(
        QStringLiteral("background/enabled"), true).toBool());
    autostart_->setChecked(QFileInfo::exists(
        QStandardPaths::writableLocation(QStandardPaths::ConfigLocation)
        + QStringLiteral("/autostart/org.linuxautoclicker.App.desktop")));
    toggleAutoHotkey_->setText(settings.value(
        QStringLiteral("hotkeys/toggleAutoclicker"),
        QStringLiteral("CTRL+SHIFT+F6")).toString());
    toggleRecordingHotkey_->setText(settings.value(
        QStringLiteral("hotkeys/toggleRecording"),
        QStringLiteral("CTRL+SHIFT+F7")).toString());
    emergencyStopHotkey_->setText(settings.value(
        QStringLiteral("hotkeys/emergencyStop"),
        QStringLiteral("CTRL+SHIFT+F8")).toString());
    hotkeys_.setControlShortcuts(
        toggleAutoHotkey_->text(),
        toggleRecordingHotkey_->text(),
        emergencyStopHotkey_->text());
    clickButton_->setCurrentIndex(
        settings.value(QStringLiteral("autoclick/button"), 0).toInt());
    clickType_->setCurrentIndex(
        settings.value(QStringLiteral("autoclick/type"), 0).toInt());
    rateValue_->setValue(
        settings.value(QStringLiteral("autoclick/rate"), 100).toDouble());
    variance_->setValue(
        settings.value(QStringLiteral("autoclick/variance"), 0).toInt());
    startDelay_->setValue(
        settings.value(QStringLiteral("autoclick/startDelay"), 0).toInt());
}

void MainWindow::saveSettings()
{
    QSettings settings;
    settings.setValue(QStringLiteral("background/enabled"),
                      backgroundMode_->isChecked());
    settings.setValue(QStringLiteral("autoclick/button"),
                      clickButton_->currentIndex());
    settings.setValue(QStringLiteral("autoclick/type"),
                      clickType_->currentIndex());
    settings.setValue(QStringLiteral("autoclick/rate"), rateValue_->value());
    settings.setValue(QStringLiteral("autoclick/variance"), variance_->value());
    settings.setValue(QStringLiteral("autoclick/startDelay"), startDelay_->value());
    settings.setValue(QStringLiteral("hotkeys/toggleAutoclicker"),
                      toggleAutoHotkey_->text());
    settings.setValue(QStringLiteral("hotkeys/toggleRecording"),
                      toggleRecordingHotkey_->text());
    settings.setValue(QStringLiteral("hotkeys/emergencyStop"),
                      emergencyStopHotkey_->text());
}

void MainWindow::refreshScripts()
{
    const QUuid selected = currentDocument_ ? currentDocument_->uuid : QUuid{};
    QStringList errors;
    scripts_ = store_.loadAll(&errors);
    scriptList_->clear();
    for (const auto &script : scripts_) {
        auto *item = new QListWidgetItem(script.document.name, scriptList_);
        item->setData(Qt::UserRole,
                      script.document.uuid.toString(QUuid::WithoutBraces));
        item->setToolTip(script.document.description);
    }
    QList<QPair<QString, QString>> macroHotkeys;
    for (const auto &script : scripts_) {
        if (!script.document.hotkey.trimmed().isEmpty()) {
            macroHotkeys.append(
                {script.document.uuid.toString(QUuid::WithoutBraces),
                 script.document.hotkey.trimmed()});
        }
    }
    hotkeys_.setMacroShortcuts(macroHotkeys);
    if (!selected.isNull()) {
        selectScript(selected);
    } else if (!scripts_.isEmpty()) {
        scriptList_->setCurrentRow(0);
    } else {
        currentDocument_ = MacroDocument{};
        scriptName_->setText(currentDocument_->name);
        rebuildActionTree();
    }
    if (!errors.isEmpty()) {
        statusBar()->showMessage(
            QStringLiteral("Some scripts could not be loaded: %1").arg(errors.first()),
            10'000);
    }
}

void MainWindow::selectScript(const QUuid &uuid)
{
    for (int index = 0; index < scriptList_->count(); ++index) {
        if (QUuid(scriptList_->item(index)->data(Qt::UserRole).toString()) == uuid) {
            scriptList_->setCurrentRow(index);
            return;
        }
    }
}

void MainWindow::loadSelectedScript()
{
    const auto *item = scriptList_->currentItem();
    if (!item) {
        return;
    }
    const QUuid uuid(item->data(Qt::UserRole).toString());
    const auto found = std::find_if(
        scripts_.cbegin(), scripts_.cend(),
        [&uuid](const StoredScript &script) { return script.document.uuid == uuid; });
    if (found == scripts_.cend()) {
        return;
    }
    currentDocument_ = found->document;
    scriptName_->setText(currentDocument_->name);
    scriptDescription_->setPlainText(currentDocument_->description);
    scriptHotkey_->setText(currentDocument_->hotkey);
    scriptUntilStopped_->setChecked(currentDocument_->playback.untilStopped);
    scriptRepeatCount_->setValue(currentDocument_->playback.repeatCount);
    scriptSpeed_->setValue(currentDocument_->playback.speed);
    rebuildActionTree();
}

void MainWindow::saveCurrentScript()
{
    auto document = currentDocumentFromUi();
    document.updatedAt = QDateTime::currentDateTimeUtc();
    QString error;
    if (!store_.save(document, &error)) {
        QMessageBox::warning(this, QStringLiteral("Save failed"), error);
        return;
    }
    currentDocument_ = document;
    refreshScripts();
    selectScript(document.uuid);
    statusBar()->showMessage(QStringLiteral("Macro saved"), 3000);
}

MacroDocument MainWindow::currentDocumentFromUi() const
{
    MacroDocument document = currentDocument_.value_or(MacroDocument{});
    document.name = scriptName_->text().trimmed();
    document.description = scriptDescription_->toPlainText();
    document.hotkey = scriptHotkey_->text().trimmed();
    document.playback.untilStopped = scriptUntilStopped_->isChecked();
    document.playback.repeatCount = scriptRepeatCount_->value();
    document.playback.speed = scriptSpeed_->value();
    document.actions = actionsFromTree();
    if (document.capturedLayout.isEmpty()) {
        document.capturedLayout = currentLayout();
    }
    return document;
}

QTreeWidgetItem *MainWindow::itemForAction(const Action &action) const
{
    auto *item = new QTreeWidgetItem(
        {actionTypeName(action.type), actionSummary(action)});
    item->setData(0, Qt::UserRole, QVariant::fromValue(action));
    item->setFlags(item->flags() | Qt::ItemIsDragEnabled);
    if (action.type == ActionType::Repeat) {
        item->setFlags(item->flags() | Qt::ItemIsDropEnabled);
        for (const auto &child : action.children) {
            item->addChild(itemForAction(child));
        }
        item->setExpanded(true);
    }
    return item;
}

void MainWindow::rebuildActionTree()
{
    actionTree_->clear();
    if (!currentDocument_) {
        return;
    }
    for (const auto &action : currentDocument_->actions) {
        actionTree_->addTopLevelItem(itemForAction(action));
    }
}

QVector<Action> MainWindow::actionsFromTree(const QTreeWidgetItem *parent) const
{
    QVector<Action> result;
    const int count = parent ? parent->childCount() : actionTree_->topLevelItemCount();
    for (int index = 0; index < count; ++index) {
        const auto *item =
            parent ? parent->child(index) : actionTree_->topLevelItem(index);
        Action action = item->data(0, Qt::UserRole).value<Action>();
        if (action.type == ActionType::Repeat) {
            action.children = actionsFromTree(item);
        } else {
            action.children.clear();
        }
        result.append(action);
    }
    return result;
}

void MainWindow::addAction()
{
    Action action;
    action.type = static_cast<ActionType>(newActionType_->currentData().toInt());
    if (action.type == ActionType::Delay) {
        action.delayMs = 100;
    } else if (action.type == ActionType::Scroll) {
        action.scrollY = 1;
    } else if (action.type == ActionType::KeyPress
               || action.type == ActionType::KeyDown
               || action.type == ActionType::KeyUp) {
        action.chord = QStringLiteral("ctrl+c");
    } else if (action.type == ActionType::TypeText) {
        action.text = QStringLiteral("Text");
    } else if (action.type == ActionType::Repeat) {
        action.repeatCount = 2;
    }
    auto *item = itemForAction(action);
    auto *selected = actionTree_->currentItem();
    if (selected
        && selected->data(0, Qt::UserRole).value<Action>().type
               == ActionType::Repeat) {
        selected->addChild(item);
        selected->setExpanded(true);
    } else {
        actionTree_->addTopLevelItem(item);
    }
    actionTree_->setCurrentItem(item);
    if (action.type == ActionType::PointerMove) {
        pickPositionFor(item);
    } else {
        editSelectedAction();
    }
}

void MainWindow::editSelectedAction()
{
    auto *item = actionTree_->currentItem();
    if (!item) {
        return;
    }
    Action action = item->data(0, Qt::UserRole).value<Action>();
    bool ok = false;
    bool pickAfterEdit = false;
    switch (action.type) {
    case ActionType::Delay:
        action.delayMs = QInputDialog::getInt(
            this, QStringLiteral("Delay"), QStringLiteral("Duration (ms)"),
            static_cast<int>(action.delayMs), 0,
            static_cast<int>(kMaxDelayMs), 1, &ok);
        break;
    case ActionType::PointerMove:
        pickPositionFor(item);
        return;
    case ActionType::MouseClick:
    case ActionType::MouseDoubleClick:
    case ActionType::MouseDown:
    case ActionType::MouseUp:
        action.mouseButton = QInputDialog::getInt(
            this, QStringLiteral("Mouse action"), QStringLiteral("Button number"),
            action.mouseButton, 1, 32, 1, &ok);
        pickAfterEdit = true;
        break;
    case ActionType::Scroll:
        {
            QDialog dialog(this);
            dialog.setWindowTitle(QStringLiteral("Scroll"));
            auto *layout = new QFormLayout(&dialog);
            auto *horizontal = new QDoubleSpinBox;
            auto *vertical = new QDoubleSpinBox;
            for (auto *field : {horizontal, vertical}) {
                field->setRange(-10'000, 10'000);
                field->setDecimals(3);
            }
            horizontal->setValue(action.scrollX);
            vertical->setValue(action.scrollY);
            layout->addRow(QStringLiteral("Horizontal amount"), horizontal);
            layout->addRow(QStringLiteral("Vertical amount"), vertical);
            auto *buttons = new QDialogButtonBox(
                QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
            layout->addRow(buttons);
            connect(buttons, &QDialogButtonBox::accepted,
                    &dialog, &QDialog::accept);
            connect(buttons, &QDialogButtonBox::rejected,
                    &dialog, &QDialog::reject);
            ok = dialog.exec() == QDialog::Accepted;
            if (ok) {
                action.scrollX = horizontal->value();
                action.scrollY = vertical->value();
            }
            pickAfterEdit = true;
        }
        break;
    case ActionType::KeyPress:
    case ActionType::KeyDown:
    case ActionType::KeyUp:
        action.chord = QInputDialog::getText(
            this, QStringLiteral("Keyboard action"),
            QStringLiteral("Key or chord"), QLineEdit::Normal,
            action.chord, &ok);
        break;
    case ActionType::TypeText:
        action.text = QInputDialog::getMultiLineText(
            this, QStringLiteral("Type text"), QStringLiteral("Literal text"),
            action.text, &ok);
        if (ok) {
            bool delayOk = false;
            const int delay = QInputDialog::getInt(
                this, QStringLiteral("Type text"),
                QStringLiteral("Character delay (ms)"),
                action.characterDelayMs, 0, 60'000, 1, &delayOk);
            if (delayOk) {
                action.characterDelayMs = delay;
            }
        }
        break;
    case ActionType::Repeat:
        action.repeatCount = QInputDialog::getInt(
            this, QStringLiteral("Repeat block"), QStringLiteral("Repeat count"),
            action.repeatCount, 1, kMaxRepeatCount, 1, &ok);
        break;
    }
    if (!ok) {
        return;
    }
    item->setData(0, Qt::UserRole, QVariant::fromValue(action));
    item->setText(1, actionSummary(action));
    actionProperties_->setText(actionSummary(action));
    if (pickAfterEdit) {
        pickPositionFor(item);
    }
}

void MainWindow::pickPositionFor(QTreeWidgetItem *item)
{
    if (!item) {
        return;
    }
    hide();
    auto *overlay = new PositionOverlay(
        [this, item](QPointF global, QScreen *screen) {
            Action action = item->data(0, Qt::UserRole).value<Action>();
            const QRect geometry = screen->geometry();
            action.position = {
                screen->name(),
                global - geometry.topLeft(),
                geometry,
                screen->devicePixelRatio(),
                true};
            item->setData(0, Qt::UserRole, QVariant::fromValue(action));
            item->setText(1, actionSummary(action));
            show();
            raise();
            activateWindow();
            if (resolvingRecordedPositions_) {
                QTimer::singleShot(
                    0, this, &MainWindow::resolveNextRecordedPosition);
            }
        });
    connect(overlay, &QObject::destroyed, this, [this, item] {
        if (!isVisible()) {
            show();
        }
        if (resolvingRecordedPositions_
            && !item->data(0, Qt::UserRole).value<Action>().position.resolved) {
            resolvingRecordedPositions_ = false;
            statusBar()->showMessage(
                QStringLiteral("Position resolution cancelled"), 5000);
        }
    });
    overlay->show();
    overlay->raise();
    overlay->activateWindow();
}

void MainWindow::resolveNextRecordedPosition()
{
    QList<QTreeWidgetItem *> pending;
    for (int index = 0; index < actionTree_->topLevelItemCount(); ++index) {
        pending.append(actionTree_->topLevelItem(index));
    }
    while (!pending.isEmpty()) {
        QTreeWidgetItem *item = pending.takeFirst();
        for (int child = 0; child < item->childCount(); ++child) {
            pending.append(item->child(child));
        }
        const Action action = item->data(0, Qt::UserRole).value<Action>();
        const bool positional =
            action.type == ActionType::PointerMove
            || action.type == ActionType::MouseClick
            || action.type == ActionType::MouseDoubleClick
            || action.type == ActionType::MouseDown
            || action.type == ActionType::MouseUp
            || action.type == ActionType::Scroll;
        if (positional && !action.position.resolved) {
            actionTree_->setCurrentItem(item);
            pickPositionFor(item);
            return;
        }
    }
    resolvingRecordedPositions_ = false;
    statusBar()->showMessage(
        QStringLiteral("All recorded positions are resolved. Review and save the macro."),
        8000);
}

void MainWindow::refreshDevices(const QList<InputDevice> &devices)
{
    const QSet<QString> checked = [&] {
        QSet<QString> paths;
        for (int index = 0; index < deviceList_->count(); ++index) {
            auto *item = deviceList_->item(index);
            if (item->checkState() == Qt::Checked) {
                paths.insert(item->data(Qt::UserRole).toString());
            }
        }
        return paths;
    }();
    deviceList_->clear();
    for (const auto &device : devices) {
        QStringList capabilities;
        if (device.keyboard) capabilities.append(QStringLiteral("keyboard"));
        if (device.pointer) capabilities.append(QStringLiteral("pointer"));
        if (device.buttons) capabilities.append(QStringLiteral("buttons"));
        if (device.scroll) capabilities.append(QStringLiteral("scroll"));
        auto *item = new QListWidgetItem(
            QStringLiteral("%1 — %2 [%3:%4]%5")
                .arg(device.name, capabilities.join(QStringLiteral(", ")))
                .arg(device.vendor, 4, 16, QLatin1Char('0'))
                .arg(device.product, 4, 16, QLatin1Char('0'))
                .arg(device.readable ? QString() : QStringLiteral(" (permission denied)")),
            deviceList_);
        item->setData(Qt::UserRole, device.path);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(
            checked.contains(device.path) ? Qt::Checked : Qt::Unchecked);
        if (!device.readable) {
            item->setForeground(QApplication::palette().color(
                QPalette::Disabled, QPalette::Text));
        }
    }
    refreshDiagnostics();
}

void MainWindow::startRecording()
{
    if (recordCountdownPending_) {
        recordCountdownPending_ = false;
        ++recordCountdownGeneration_;
        recordStartStop_->setEnabled(true);
        recordStartStop_->setText(QStringLiteral("Start recording"));
        return;
    }
    if (recording_) {
        if (recorderBackend_->currentData().toString()
            == QStringLiteral("evdev")) {
            recorder_.stopRecording();
        } else {
            portalRecorder_.stopRecording();
        }
        return;
    }
    recordEvents_ = 0;
    recordEventCount_->setText(QStringLiteral("0"));
    recordElapsed_->setText(QStringLiteral("00:00"));
    const int delayMs = recordCountdown_->value() * 1000;
    recordStartStop_->setEnabled(true);
    recordStartStop_->setText(
        QStringLiteral("Cancel (%1 s)").arg(recordCountdown_->value()));
    recordCountdownPending_ = true;
    const quint64 countdownGeneration = ++recordCountdownGeneration_;
    QTimer::singleShot(delayMs, this, [this, countdownGeneration] {
        if (!recordCountdownPending_
            || countdownGeneration != recordCountdownGeneration_) {
            return;
        }
        recordCountdownPending_ = false;
        recordStartStop_->setEnabled(true);
        const bool physical =
            recorderBackend_->currentData().toString() == QStringLiteral("evdev");
        if (physical) {
            QStringList selected;
            for (int index = 0; index < deviceList_->count(); ++index) {
                auto *item = deviceList_->item(index);
                if (item->checkState() == Qt::Checked) {
                    selected.append(item->data(Qt::UserRole).toString());
                }
            }
            if (selected.isEmpty()) {
                recordStartStop_->setText(QStringLiteral("Start recording"));
                QMessageBox::warning(
                    this, QStringLiteral("Recording"),
                    QStringLiteral("Select at least one readable physical device."));
                return;
            }
            recorder_.setSelectedDevices(selected);
            recorder_.setFilters(
                {recordKeyboard_->isChecked(), recordButtons_->isChecked(),
                 recordMotion_->isChecked(), recordScroll_->isChecked()});
            QSet<quint16> suppressedCodes;
            const auto triggerCode = EvdevRecorder::keyCodeFromName(
                toggleRecordingHotkey_->text().section(QLatin1Char('+'), -1));
            if (triggerCode) {
                suppressedCodes.insert(*triggerCode);
            }
            recorder_.setSuppressedCodes(suppressedCodes);
            recorder_.setCursorPositionProvider(&cursor_);
            recorder_.setScreenLayout(currentLayout());
            recorder_.startRecording();
            return;
        }

        portalRecorder_.setFilters(
            {recordKeyboard_->isChecked(), recordButtons_->isChecked(),
             recordMotion_->isChecked(), recordScroll_->isChecked()});
        portalRecorder_.setSuppressedChord(toggleRecordingHotkey_->text());
        portalRecorder_.setScreenLayout(currentLayout());
        recordStartStop_->setEnabled(false);
        recording_ = true;
        portalRecorder_.startRecording();
    });
}

void MainWindow::acceptRecording(const QVector<Action> &actions)
{
    recording_ = false;
    recordTimer_.stop();
    recordStartStop_->setText(QStringLiteral("Start recording"));
    recordPause_->setEnabled(false);
    recordPaused_ = false;
    recordPause_->setText(QStringLiteral("Pause"));
    MacroDocument document;
    document.name =
        QStringLiteral("Recording %1")
            .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm")));
    document.actions = actions;
    document.capturedLayout = currentLayout();
    currentDocument_ = document;
    pages_->setCurrentIndex(1);
    scriptList_->clearSelection();
    scriptName_->setText(document.name);
    scriptDescription_->setPlainText(
        QStringLiteral("Captured input; review timing and resolve highlighted positions."));
    scriptHotkey_->clear();
    scriptUntilStopped_->setChecked(false);
    scriptRepeatCount_->setValue(1);
    scriptSpeed_->setValue(1);
    rebuildActionTree();
    int unresolvedPositions = 0;
    for (const auto &action : actions) {
        const bool positional =
            action.type == ActionType::PointerMove
            || action.type == ActionType::MouseClick
            || action.type == ActionType::MouseDoubleClick
            || action.type == ActionType::MouseDown
            || action.type == ActionType::MouseUp
            || action.type == ActionType::Scroll;
        if (positional && !action.position.resolved) {
            ++unresolvedPositions;
        }
    }
    if (unresolvedPositions > 0
        && QMessageBox::question(
               this, QStringLiteral("Resolve recorded positions"),
               QStringLiteral(
                   "The compositor did not expose %1 exact pointer position(s). "
                   "Pick them now?")
                   .arg(unresolvedPositions))
               == QMessageBox::Yes) {
        resolvingRecordedPositions_ = true;
        resolveNextRecordedPosition();
    }
    statusBar()->showMessage(
        QStringLiteral("Recording captured %1 visual actions. Review and save it.")
            .arg(actions.size()),
        10'000);
}

QVector<ScreenSnapshot> MainWindow::currentLayout() const
{
    QVector<ScreenSnapshot> result;
    for (const auto *screen : QGuiApplication::screens()) {
        result.append(
            {screen->name(), screen->geometry(), screen->devicePixelRatio()});
    }
    return result;
}

void MainWindow::refreshDiagnostics()
{
    if (!diagnostics_) {
        return;
    }
    const auto capabilities = playback_.capabilities();
    int readable = 0;
    for (const auto &device : recorder_.devices()) {
        if (device.readable) {
            ++readable;
        }
    }
    const bool hyprland =
        desktopName().contains(QStringLiteral("Hyprland"),
                               Qt::CaseInsensitive);
    QString hotkeySummary =
        QStringLiteral("<b>Global shortcuts:</b> %1<br>"
                       "Requested triggers: %2, %3, %4")
            .arg(hotkeys_.diagnostic().toHtmlEscaped(),
                 toggleAutoHotkey_->text().toHtmlEscaped(),
                 toggleRecordingHotkey_->text().toHtmlEscaped(),
                 emergencyStopHotkey_->text().toHtmlEscaped());
    if (hyprland) {
        hotkeySummary += QStringLiteral(
            "<br><b>Hyprland:</b> preferred triggers are not assigned "
            "automatically. Add the bind commands shown in the diagnostics "
            "to <code>hyprland.conf</code>.");
    }
    hotkeyStatus_->setText(hotkeySummary);
    QString diagnosticText =
        QStringLiteral(
            "linuxautoclicker %1\n"
            "Application ID: %2\n"
            "Session: %3\n"
            "Compositor / desktop: %4\n\n"
            "PLAYBACK\n"
            "wdotool: %5\n"
            "Available: %6\n"
            "Backend: %7\n"
            "Pointer / absolute / scroll: %8 / %9 / %10\n"
            "Keyboard / text: %11 / %12\n"
            "%13\n\n"
            "RECORDING\n"
            "Portal service: %14\n"
            "Pointer position source: %15\n"
            "Input devices: %16 detected, %17 readable\n"
            "Physical-device capture requires read access to /dev/input/event*.\n"
            "This application never requests root. On distributions using an "
            "input group, add your user to that group and sign in again; otherwise "
            "install a distro-appropriate udev rule, then use Recheck capabilities.\n"
            "Debian/Ubuntu: sudo usermod -aG input $USER\n"
            "Fedora: sudo usermod -aG input $USER\n"
            "Arch: sudo usermod -aG input $USER\n"
            "Group changes take effect after signing out and back in. Prefer a "
            "narrow administrator-provided udev rule on multi-user systems.\n\n"
            "COMPOSITOR-BINDABLE FALLBACK COMMANDS\n"
            "linuxautoclicker --toggle-autoclicker\n"
            "linuxautoclicker --toggle-recording\n"
            "linuxautoclicker --stop-all\n"
            "linuxautoclicker --run-script <uuid>\n"
            "linuxautoclicker --show\n")
            .arg(QStringLiteral(LAC_VERSION),
                 QStringLiteral(LAC_APP_ID),
                 qEnvironmentVariable("XDG_SESSION_TYPE", QStringLiteral("unknown")),
                 desktopName(),
                 capabilities.version.isEmpty() ? QStringLiteral("not detected")
                                                : capabilities.version,
                 capabilities.available ? QStringLiteral("yes") : QStringLiteral("no"),
                 capabilities.backend.isEmpty() ? QStringLiteral("not selected")
                                                : capabilities.backend,
                 capabilities.pointer ? QStringLiteral("yes") : QStringLiteral("no"),
                 capabilities.absolutePointer ? QStringLiteral("yes")
                                              : QStringLiteral("no"),
                 capabilities.scroll ? QStringLiteral("yes") : QStringLiteral("no"),
                 capabilities.keyboard ? QStringLiteral("yes")
                                       : QStringLiteral("no"),
                 capabilities.text ? QStringLiteral("yes") : QStringLiteral("no"),
                 capabilities.diagnostic,
                 hotkeys_.available() ? QStringLiteral("available")
                                      : QStringLiteral("unavailable"),
                 cursor_.available()
                     ? cursor_.diagnostic()
                     : QStringLiteral("unavailable — %1").arg(cursor_.diagnostic()))
            .arg(recorder_.devices().size())
            .arg(readable);
    if (hyprland) {
        const QString executable = QCoreApplication::applicationFilePath();
        const QString toggleAutoBind = hyprlandExecBind(
            toggleAutoHotkey_->text(), executable,
            QStringLiteral("--toggle-autoclicker"));
        const QString toggleRecordingBind = hyprlandExecBind(
            toggleRecordingHotkey_->text(), executable,
            QStringLiteral("--toggle-recording"));
        const QString emergencyStopBind = hyprlandExecBind(
            emergencyStopHotkey_->text(), executable,
            QStringLiteral("--stop-all"));
        diagnosticText += QStringLiteral(
            "\nHYPRLAND GLOBAL SHORTCUT SETUP\n"
            "Hyprland requires explicit compositor binds.\n"
            "For this executable, add these to hyprland.conf, then reload:\n"
            "%1\n"
            "%2\n"
            "%3\n"
            "Installed packages may instead bind the portal actions shown by "
            "hyprctl globalshortcuts with Hyprland's global dispatcher.\n")
                             .arg(toggleAutoBind, toggleRecordingBind,
                                  emergencyStopBind);
    }
    diagnostics_->setPlainText(diagnosticText);
}

void MainWindow::setPlaybackUi(bool active, const QString &label)
{
    autoStartStop_->setEnabled(active || playback_.capabilities().available);
    autoStartStop_->setText(active ? QStringLiteral("Emergency stop")
                                   : QStringLiteral("Start"));
    playbackStatus_->setText(
        active ? QStringLiteral("Running: %1").arg(label) : QStringLiteral("Idle"));
}

void MainWindow::executeCommand(const InstanceCommand &command)
{
    const auto deferUntilPlaybackProbeCompletes = [this, &command] {
        if (playback_.capabilities().available) {
            return false;
        }
        if (pendingPlaybackCommand_
            && pendingPlaybackCommand_->command == command.command
            && pendingPlaybackCommand_->argument == command.argument) {
            pendingPlaybackCommand_.reset();
            playbackStatus_->setText(QStringLiteral("Idle"));
            return true;
        }
        pendingPlaybackCommand_ = command;
        playbackStatus_->setText(
            QStringLiteral("Checking pointer-injection backend…"));
        playback_.probe();
        return true;
    };

    if (command.command == QStringLiteral("show")) {
        showNormal();
        raise();
        activateWindow();
    } else if (command.command == QStringLiteral("toggle-autoclicker")) {
        if (playback_.isBusy()) {
            playback_.cancel();
        } else if (!deferUntilPlaybackProbeCompletes()) {
            pages_->setCurrentIndex(0);
            autoStartStop_->click();
        }
    } else if (command.command == QStringLiteral("toggle-recording")) {
        pages_->setCurrentIndex(2);
        startRecording();
    } else if (command.command == QStringLiteral("stop-all")) {
        pendingPlaybackCommand_.reset();
        playback_.cancel();
        if (recording_ || recordCountdownPending_) {
            startRecording();
        }
    } else if (command.command == QStringLiteral("run-script")) {
        const QUuid uuid(command.argument);
        const auto found = std::find_if(
            scripts_.cbegin(), scripts_.cend(),
            [&uuid](const StoredScript &script) { return script.document.uuid == uuid; });
        if (found == scripts_.cend()) {
            if (tray_) {
                tray_->showMessage(
                    QStringLiteral("linuxautoclicker"),
                    QStringLiteral("Macro %1 was not found").arg(command.argument));
            }
            return;
        }
        if (playback_.isBusy()) {
            showNormal();
            if (QMessageBox::question(
                    this, QStringLiteral("Replace active playback?"),
                    QStringLiteral(
                        "Another playback job is running. Stop it and run “%1”?")
                        .arg(found->document.name))
                != QMessageBox::Yes) {
                return;
            }
            playback_.cancel();
        }
        if (deferUntilPlaybackProbeCompletes()) {
            return;
        }
        playback_.runMacro(found->document, currentLayout());
    }
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    saveSettings();
    if (backgroundMode_->isChecked()) {
        hide();
        event->ignore();
        if (tray_) {
            tray_->showMessage(
                QStringLiteral("linuxautoclicker"),
                QStringLiteral("Still running in the background"));
        }
        return;
    }
    qApp->quit();
    event->accept();
}

} // namespace lac
