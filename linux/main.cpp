#include <QSettings>
#include <QLocalServer>
#include <QLocalSocket>
#include <QApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QBluetoothLocalDevice>
#include <QBluetoothDeviceInfo>
#include <QBluetoothSocket>
#include <QQuickWindow>
#include <QLoggingCategory>
#include <QThread>
#include <QTimer>
#include <QProcess>
#include <QRegularExpression>
#include <QTranslator>
#include <QLibraryInfo>
#include <QDir>
#include <QStandardPaths>
#include <QDateTime>
#include <QSet>
#include <QHash>
#include <QQueue>

#include "airpods_packets.h"
#include "logger.h"
#include "media/mediacontroller.h"
#include "trayiconmanager.h"
#include "enums.h"
#include "battery.hpp"
#include "BluetoothMonitor.h"
#include "autostartmanager.hpp"
#include "deviceinfo.hpp"
#include "ble/blemanager.h"
#include "ble/bleutils.h"
#include "QRCodeImageProvider.hpp"
#include "systemsleepmonitor.hpp"

using namespace AirpodsTrayApp::Enums;

Q_LOGGING_CATEGORY(librepods, "librepods")

class AirPodsTrayApp : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool airpodsConnected READ areAirpodsConnected NOTIFY airPodsStatusChanged)
    Q_PROPERTY(int earDetectionBehavior READ earDetectionBehavior WRITE setEarDetectionBehavior NOTIFY earDetectionBehaviorChanged)
    Q_PROPERTY(bool crossDeviceEnabled READ crossDeviceEnabled WRITE setCrossDeviceEnabled NOTIFY crossDeviceEnabledChanged)
    Q_PROPERTY(AutoStartManager *autoStartManager READ autoStartManager CONSTANT)
    Q_PROPERTY(bool notificationsEnabled READ notificationsEnabled WRITE setNotificationsEnabled NOTIFY notificationsEnabledChanged)
    Q_PROPERTY(int retryAttempts READ retryAttempts WRITE setRetryAttempts NOTIFY retryAttemptsChanged)
    Q_PROPERTY(bool hideOnStart READ hideOnStart CONSTANT)
    Q_PROPERTY(DeviceInfo *deviceInfo READ deviceInfo CONSTANT)
    Q_PROPERTY(QString phoneMacStatus READ phoneMacStatus NOTIFY phoneMacStatusChanged)
    Q_PROPERTY(bool hearingAidEnabled READ hearingAidEnabled WRITE setHearingAidEnabled NOTIFY hearingAidEnabledChanged)

public:
    AirPodsTrayApp(bool debugMode, bool hideOnStart, QQmlApplicationEngine *parent = nullptr)
        : QObject(parent), debugMode(debugMode), m_settings(new QSettings("AirPodsTrayApp", "AirPodsTrayApp"))
        , m_autoStartManager(new AutoStartManager(this)), m_hideOnStart(hideOnStart), parent(parent)
        , m_deviceInfo(new DeviceInfo(this)), m_bleManager(new BleManager(this))
        , m_systemSleepMonitor(new SystemSleepMonitor(this))
    {
        QLoggingCategory::setFilterRules(QString("librepods.debug=%1").arg(debugMode ? "true" : "false"));
        LOG_INFO("Initializing LibrePods");

        // Initialize tray icon and connect signals
        trayManager = new TrayIconManager(this);
        trayManager->setNotificationsEnabled(loadNotificationsEnabled());
        connect(trayManager, &TrayIconManager::trayClicked, this, &AirPodsTrayApp::onTrayIconActivated);
        connect(trayManager, &TrayIconManager::openApp, this, &AirPodsTrayApp::onOpenApp);
        connect(trayManager, &TrayIconManager::openSettings, this, &AirPodsTrayApp::onOpenSettings);
        connect(trayManager, &TrayIconManager::takeControlRequested, this, [this]() { takeControl(true); });
        connect(trayManager, &TrayIconManager::noiseControlChanged, this, &AirPodsTrayApp::setNoiseControlMode);
        connect(trayManager, &TrayIconManager::conversationalAwarenessToggled, this, &AirPodsTrayApp::setConversationalAwareness);
        connect(m_deviceInfo, &DeviceInfo::batteryStatusChanged, trayManager, &TrayIconManager::updateBatteryStatus);
        connect(m_deviceInfo, &DeviceInfo::noiseControlModeChanged, trayManager, &TrayIconManager::updateNoiseControlState);
        connect(m_deviceInfo, &DeviceInfo::conversationalAwarenessChanged, trayManager, &TrayIconManager::updateConversationalAwareness);
        connect(trayManager, &TrayIconManager::notificationsEnabledChanged, this, &AirPodsTrayApp::saveNotificationsEnabled);
        connect(trayManager, &TrayIconManager::notificationsEnabledChanged, this, &AirPodsTrayApp::notificationsEnabledChanged);

        m_ownershipLossTimer = new QTimer(this);
        m_ownershipLossTimer->setSingleShot(true);
        connect(m_ownershipLossTimer, &QTimer::timeout, this, [this]() {
            m_recentlyLostOwnership = false;
        });

        m_pendingTakeoverTimer = new QTimer(this);
        m_pendingTakeoverTimer->setSingleShot(true);
        connect(m_pendingTakeoverTimer, &QTimer::timeout, this, [this]() {
            if (m_pendingTakeover && areAirpodsConnected()) {
                LOG_INFO("Pending takeover fallback timer fired, completing takeover");
                performConnectedTakeover(m_pendingTakeoverManual);
            }
        });

        m_takeoverGraceTimer = new QTimer(this);
        m_takeoverGraceTimer->setSingleShot(true);
        connect(m_takeoverGraceTimer, &QTimer::timeout, this, [this]() {
            m_recentlyTookControl = false;
        });

        m_a2dpRetryTimer = new QTimer(this);
        m_a2dpRetryTimer->setSingleShot(true);
        connect(m_a2dpRetryTimer, &QTimer::timeout, this, &AirPodsTrayApp::attemptA2dpAndSinkActivation);

        m_socketRetryTimer = new QTimer(this);
        m_socketRetryTimer->setSingleShot(true);
        connect(m_socketRetryTimer, &QTimer::timeout, this, [this]() {
            if (!m_pendingRetryDevice.address().isNull()) {
                connectToDevice(m_pendingRetryDevice);
            }
        });

        m_txTimer = new QTimer(this);
        m_txTimer->setSingleShot(true);
        connect(m_txTimer, &QTimer::timeout, this, &AirPodsTrayApp::flushTxQueue);

        m_aclWatchdogTimer = new QTimer(this);
        m_aclWatchdogTimer->setInterval(kAclWatchdogIntervalMs);
        connect(m_aclWatchdogTimer, &QTimer::timeout, this, [this]() {
            if (areAirpodsConnected() || m_socketRetryTimer->isActive() ||
                (socket && socket->state() == QBluetoothSocket::SocketState::ConnectingState)) {
                return;
            }
            const QString targetMac = resolveTargetAirPodsMac(false);
            if (!targetMac.isEmpty() && monitor->isDeviceConnected(targetMac)) {
                LOG_INFO("BlueZ ACL is connected while L2CAP is disconnected; reconnecting L2CAP to " << targetMac);
                connectToDevice(targetMac);
            }
        });
        m_aclWatchdogTimer->start();

        // Initialize MediaController and connect signals
        mediaController = new MediaController(this);
        connect(mediaController, &MediaController::mediaStateChanged, this, &AirPodsTrayApp::handleMediaStateChange);
        mediaController->followMediaChanges();

        monitor = new BluetoothMonitor(this);
        connect(monitor, &BluetoothMonitor::deviceConnected, this, &AirPodsTrayApp::bluezDeviceConnected);
        connect(monitor, &BluetoothMonitor::deviceDisconnected, this, &AirPodsTrayApp::bluezDeviceDisconnected);
        connect(monitor, &BluetoothMonitor::deviceConnectFinished, this, &AirPodsTrayApp::onDeviceConnectFinished);
        connect(monitor, &BluetoothMonitor::a2dpProfileConnectFinished, this, &AirPodsTrayApp::onA2dpProfileConnectFinished);

        m_localBluetoothAddress = monitor->getLocalAdapterAddress();
        if (m_localBluetoothAddress.isEmpty()) {
            m_localBluetoothAddress = QBluetoothLocalDevice().address().toString().toUpper();
        }
        LOG_INFO("Local Bluetooth adapter address: " << m_localBluetoothAddress);

        connect(m_bleManager, &BleManager::deviceFound, this, &AirPodsTrayApp::bleDeviceFound);
        connect(m_deviceInfo->getBattery(), &Battery::primaryChanged, this, &AirPodsTrayApp::primaryChanged);
        connect(m_systemSleepMonitor, &SystemSleepMonitor::systemGoingToSleep, this, &AirPodsTrayApp::onSystemGoingToSleep);
        connect(m_systemSleepMonitor, &SystemSleepMonitor::systemWakingUp, this, &AirPodsTrayApp::onSystemWakingUp);

        // Load settings
        m_deviceInfo->loadFromSettings(*m_settings);
        m_settings->beginGroup("KnownPeers");
        for (const QString &suffixKey : m_settings->childKeys()) {
            const QString peerName = m_settings->value(suffixKey).toString();
            if (!peerName.isEmpty()) {
                m_knownPeerNamesBySuffix.insert(suffixKey.toUpper(), peerName);
            }
        }
        m_settings->endGroup();
        if (m_deviceInfo->lastBluetoothAddress().isEmpty()) {
            QString pairedMac = monitor->findPairedAirPodsAddress();
            if (!pairedMac.isEmpty()) {
                m_deviceInfo->setLastBluetoothAddress(pairedMac);
                m_deviceInfo->saveToSettings(*m_settings);
                LOG_INFO("Found paired AirPods address from BlueZ: " << pairedMac);
            }
        }
        CrossDevice.isEnabled = loadCrossDeviceEnabled();
        setEarDetectionBehavior(loadEarDetectionSettings());
        setRetryAttempts(loadRetryAttempts());

        monitor->checkAlreadyConnectedDevices();
        LOG_INFO("AirPodsTrayApp initialized");

        initializeDBus();
        initializeBluetooth();
    }

    ~AirPodsTrayApp() {
        saveCrossDeviceEnabled();
        saveEarDetectionSettings();

        if (socket) {
            socket->disconnect(this);
            delete socket;
            socket = nullptr;
        }
        delete phoneSocket;
    }

    bool areAirpodsConnected() const { return socket && socket->isOpen() && socket->state() == QBluetoothSocket::SocketState::ConnectedState; }
    int earDetectionBehavior() const { return mediaController->getEarDetectionBehavior(); }
    bool crossDeviceEnabled() const { return CrossDevice.isEnabled; }
    AutoStartManager *autoStartManager() const { return m_autoStartManager; }
    bool notificationsEnabled() const { return trayManager->notificationsEnabled(); }
    void setNotificationsEnabled(bool enabled) { trayManager->setNotificationsEnabled(enabled); }
    int retryAttempts() const { return m_retryAttempts; }
    bool hideOnStart() const { return m_hideOnStart; }
    DeviceInfo *deviceInfo() const { return m_deviceInfo; }
    QString phoneMacStatus() const { return m_phoneMacStatus; }
    bool hearingAidEnabled() const { return m_deviceInfo->hearingAidEnabled(); }

private:
    bool debugMode;
    bool isConnectedLocally = false;

    QQmlApplicationEngine *parent = nullptr;

    struct {
        bool isAvailable = true;
        bool isEnabled = true; // Ability to disable the feature
    } CrossDevice;

    void initializeDBus() { }

    bool isAirPodsDevice(const QBluetoothDeviceInfo &device)
    {
        return device.serviceUuids().contains(QBluetoothUuid("74ec2172-0bad-4d01-8f77-997b2be0722a"));
    }

    void notifyAndroidDevice()
    {
        if (!CrossDevice.isEnabled) {
            return;
        }

        if (phoneSocket && phoneSocket->isOpen())
        {
            phoneSocket->write(AirPodsPackets::Phone::NOTIFICATION);
            LOG_DEBUG("Sent notification packet to Android: " << AirPodsPackets::Phone::NOTIFICATION.toHex());
        }
        else
        {
            LOG_WARN("Phone socket is not open, cannot send notification packet");
        }
    }

    void disconnectDevice(const QString &devicePath) {
        LOG_INFO("Disconnecting device at " << devicePath);
    }

public slots:
    void connectToDevice(const QString &address) {
        LOG_INFO("Connecting to device with address: " << address);
        QBluetoothAddress btAddress(address);
        QBluetoothDeviceInfo device(btAddress, "", 0);
        connectToDevice(device);
    }

    void setNoiseControlMode(NoiseControlMode mode)
    {
        if (m_deviceInfo->noiseControlMode() == mode)
        {
            LOG_INFO("Noise control mode is already set to: " << static_cast<int>(mode));
            return;
        }
        LOG_INFO("Setting noise control mode to: " << mode);
        QByteArray packet = AirPodsPackets::NoiseControl::getPacketForMode(mode);
        writePacketToSocket(packet, "Noise control mode packet written: ");
    }
    void setNoiseControlModeInt(int mode)
    {
        if (mode < 0 || mode > static_cast<int>(NoiseControlMode::Adaptive))
        {
            LOG_ERROR("Invalid noise control mode: " << mode);
            return;
        }
        setNoiseControlMode(static_cast<NoiseControlMode>(mode));
    }

    void setConversationalAwareness(bool enabled)
    {
        LOG_INFO("Setting conversational awareness to: " << (enabled ? "enabled" : "disabled"));
        QByteArray packet = enabled ? AirPodsPackets::ConversationalAwareness::ENABLED
                                    : AirPodsPackets::ConversationalAwareness::DISABLED;

        writePacketToSocket(packet, "Conversational awareness packet written: ");
        m_deviceInfo->setConversationalAwareness(enabled);
    }

    void setOneBudANCMode(bool enabled)
    {
        if (m_deviceInfo->oneBudANCMode() == enabled)
        {
            LOG_INFO("One Bud ANC mode is already " << (enabled ? "enabled" : "disabled"));
            return;
        }

        LOG_INFO("Setting One Bud ANC mode to: " << (enabled ? "enabled" : "disabled"));
        QByteArray packet = enabled ? AirPodsPackets::OneBudANCMode::ENABLED
                                    : AirPodsPackets::OneBudANCMode::DISABLED;

        if (writePacketToSocket(packet, "One Bud ANC mode packet written: "))
        {
            m_deviceInfo->setOneBudANCMode(enabled);
        }
        else
        {
            LOG_ERROR("Failed to send One Bud ANC mode command: socket not open");
        }
    }

    void setRetryAttempts(int attempts)
    {
        if (m_retryAttempts != attempts)
        {
            LOG_DEBUG("Setting retry attempts to: " << attempts);
            m_retryAttempts = attempts;
            emit retryAttemptsChanged(attempts);
            saveRetryAttempts(attempts);
        }
    }

    void initiateMagicPairing()
    {
        if (!socket || !socket->isOpen())
        {
            LOG_ERROR("Socket nicht offen, Magic Pairing kann nicht gestartet werden");
            return;
        }

        writePacketToSocket(AirPodsPackets::MagicPairing::REQUEST_MAGIC_CLOUD_KEYS, "Magic Pairing packet written: ");
    }

    void setAdaptiveNoiseLevel(int level)
    {
        level = qBound(0, level, 100);
        if (m_deviceInfo->adaptiveNoiseLevel() != level && m_deviceInfo->adaptiveModeActive())
        {
            QByteArray packet = AirPodsPackets::AdaptiveNoise::getPacket(level);
            writePacketToSocket(packet, "Adaptive noise level packet written: ");
            m_deviceInfo->setAdaptiveNoiseLevel(level);
        }
    }

    void renameAirPods(const QString &newName)
    {
        if (newName.isEmpty())
        {
            LOG_WARN("Cannot set empty name");
            return;
        }
        if (newName.size() > 32)
        {
            LOG_WARN("Name is too long, must be 32 characters or less");
            return;
        }
        if (newName == m_deviceInfo->deviceName())
        {
            LOG_INFO("Name is already set to: " << newName);
            return;
        }

        QByteArray packet = AirPodsPackets::Rename::getPacket(newName);
        if (writePacketToSocket(packet, "Rename packet written: "))
        {
            LOG_INFO("Sent rename command for new name: " << newName);
            m_deviceInfo->setDeviceName(newName);
        }
        else
        {
            LOG_ERROR("Failed to send rename command: socket not open");
        }
    }

    void setEarDetectionBehavior(int behavior)
    {
        if (behavior == earDetectionBehavior())
        {
            LOG_INFO("Ear detection behavior is already set to: " << behavior);
            return;
        }

        mediaController->setEarDetectionBehavior(static_cast<MediaController::EarDetectionBehavior>(behavior));
        saveEarDetectionSettings();
        emit earDetectionBehaviorChanged(behavior);
    }

    void setCrossDeviceEnabled(bool enabled)
    {
        if (CrossDevice.isEnabled == enabled)
        {
            LOG_INFO("Cross-device feature is already " << (enabled ? "enabled" : "disabled"));
            return;
        }

        CrossDevice.isEnabled = enabled;
        saveCrossDeviceEnabled();
        connectToPhone();
        emit crossDeviceEnabledChanged(enabled);
    }

    void setPhoneMac(const QString &mac)
    {
        if (mac.isEmpty()) {
            LOG_WARN("Empty MAC provided, ignoring");
            m_phoneMacStatus = QStringLiteral("No MAC provided (ignoring)");
            emit phoneMacStatusChanged();
            return;
        }

        // Basic MAC address validation (accepts formats like AA:BB:CC:DD:EE:FF, AABBCCDDEEFF, AA-BB-CC-DD-EE-FF)
        QRegularExpression re("^([0-9A-Fa-f]{2}([-:]?)){5}[0-9A-Fa-f]{2}$");
        if (!re.match(mac).hasMatch()) {
            LOG_ERROR("Invalid MAC address format: " << mac);
            m_phoneMacStatus = QStringLiteral("Invalid MAC: ") + mac;
            emit phoneMacStatusChanged();
            return;
        }

        // Set environment variable for the running process
        qputenv("PHONE_MAC_ADDRESS", mac.toUtf8());
        LOG_INFO("PHONE_MAC_ADDRESS environment variable set to: " << mac);

        m_phoneMacStatus = QStringLiteral("Updated MAC: ") + mac;
        emit phoneMacStatusChanged();

        // Update QML context property so UI placeholders reflect the new value
        if (parent) {
            parent->rootContext()->setContextProperty("PHONE_MAC_ADDRESS", mac);
        }

        // If a phone socket exists, restart connection using the new MAC
        if (phoneSocket && phoneSocket->isOpen()) {
            phoneSocket->close();
            phoneSocket->deleteLater();
            phoneSocket = nullptr;
        }
        connectToPhone();
    }

    void updatePhoneMacStatus(const QString &status)
    {
        m_phoneMacStatus = status;
        emit phoneMacStatusChanged();
    }

    void setHearingAidEnabled(bool enabled)
    {
        LOG_INFO("Setting hearing aid to: " << (enabled ? "enabled" : "disabled"));
        QByteArray packet = enabled ? AirPodsPackets::HearingAid::ENABLED
                                    : AirPodsPackets::HearingAid::DISABLED;

        writePacketToSocket(packet, "Hearing aid packet written: ");
        m_deviceInfo->setHearingAidEnabled(enabled);
    }

    void flushTxQueue()
    {
        if (!socket || !socket->isOpen() ||
            socket->state() != QBluetoothSocket::SocketState::ConnectedState)
        {
            m_txQueue.clear();
            m_txTimer->stop();
            return;
        }

        if (m_txQueue.isEmpty() || m_txTimer->isActive())
        {
            return;
        }

        if (socket->bytesToWrite() > 0)
        {
            m_txTimer->start(kTxBusyRetryMs);
            return;
        }

        const QueuedPacket pkt = m_txQueue.dequeue();
        socket->write(pkt.data);
        if (pkt.infoLog)
        {
            LOG_INFO(pkt.logMessage << pkt.data.toHex());
        }
        else
        {
            LOG_DEBUG(pkt.logMessage << pkt.data.toHex());
        }

        m_txTimer->start(kTxPaceIntervalMs);
    }

    bool writePacketToSocket(const QByteArray &packet, const QString &logMessage, bool infoLog = false)
    {
        if (socket && socket->isOpen())
        {
            m_txQueue.enqueue({packet, logMessage, infoLog});
            flushTxQueue();
            return true;
        }
        else
        {
            LOG_ERROR("Socket is not open, cannot write packet");
            return false;
        }
    }

    bool loadCrossDeviceEnabled() { return m_settings->value("crossdevice/enabled", false).toBool(); }
    void saveCrossDeviceEnabled() { m_settings->setValue("crossdevice/enabled", CrossDevice.isEnabled); }

    int loadEarDetectionSettings() { return m_settings->value("earDetection/setting", MediaController::EarDetectionBehavior::PauseWhenOneRemoved).toInt(); }
    void saveEarDetectionSettings() { m_settings->setValue("earDetection/setting", mediaController->getEarDetectionBehavior()); }

    bool loadNotificationsEnabled() const { return m_settings->value("notifications/enabled", true).toBool(); }
    void saveNotificationsEnabled(bool enabled) { m_settings->setValue("notifications/enabled", enabled); }

    int loadRetryAttempts() const { return m_settings->value("bluetooth/retryAttempts", 3).toInt(); }
    void saveRetryAttempts(int attempts) { m_settings->setValue("bluetooth/retryAttempts", attempts); }

    void onSystemGoingToSleep()
    {
        if (m_bleManager->isScanning())
        {
            LOG_INFO("Stopping BLE scan before going to sleep");
            m_bleManager->stopScan();
        }
    }
    void onSystemWakingUp()
    {
        LOG_INFO("System is waking up, starting ble scan");
        m_bleManager->startScan();

        // Check if AirPods are already connected and activate A2DP profile
        if (areAirpodsConnected() && m_deviceInfo && !m_deviceInfo->bluetoothAddress().isEmpty())
        {
            LOG_INFO("AirPods already connected after wake-up, re-activating A2DP profile");
            mediaController->setConnectedDeviceMacAddress(m_deviceInfo->bluetoothAddress().replace(":", "_"));

            // Always activate A2DP profile after system wake since the profile might have been lost
            QTimer::singleShot(1000, this, [this]()
            {
                mediaController->activateA2dpProfile();
                LOG_INFO("A2DP profile activation attempted after system wake-up");
            });
        }

        // Also check for already connected devices via BlueZ
        monitor->checkAlreadyConnectedDevices();
    }

private slots:
    void onTrayIconActivated()
    {
        QQuickWindow *window = qobject_cast<QQuickWindow *>(
            QGuiApplication::topLevelWindows().constFirst());
        if (window)
        {
            window->show();
            window->raise();
            window->requestActivate();
        }
    }

    void onOpenApp()
    {
        QObject *rootObject = parent->rootObjects().first();
        if (rootObject) {
            QMetaObject::invokeMethod(rootObject, "reopen", Q_ARG(QVariant, "app"));
        }
        else
        {
            loadMainModule();
        }
    }

    void onOpenSettings()
    {
        QObject *rootObject = parent->rootObjects().first();
        if (rootObject) {
            QMetaObject::invokeMethod(rootObject, "reopen", Q_ARG(QVariant, "settings"));
        }
        else
        {
            loadMainModule();
        }
    }

    void sendHandshake() {
        LOG_INFO("Connected to device, sending initial packets");
        writePacketToSocket(AirPodsPackets::Connection::HANDSHAKE, "Handshake packet written: ");
    }

    void bluezDeviceConnected(const QString &address, const QString &name)
    {
        QBluetoothDeviceInfo device(QBluetoothAddress(address), name, 0);
        connectToDevice(device);

        // After system reboot, AirPods might be connected but A2DP profile not active
        // Attempt to activate A2DP profile after a delay to ensure connection is established
        QTimer::singleShot(2000, this, [this, address]()
        {
            if (!address.isEmpty() && !m_recentlyLostOwnership && !m_pendingTakeover)
            {
                bool hasRemotePeer = false;
                for (const auto &dev : m_connectedDevices) {
                    if (!dev.mac.isEmpty() && !isLocalAdapterMac(dev.mac)) {
                        hasRemotePeer = true;
                        break;
                    }
                }
                if (!m_deviceInfo->ownsConnection() && hasRemotePeer) {
                    LOG_INFO("Skipping startup A2DP activation because Linux does not own connection with remote TiPi peer present");
                    return;
                }
                if (!hasRemotePeer && areAirpodsConnected() && !m_deviceInfo->ownsConnection()) {
                    m_deviceInfo->setOwnsConnection(true);
                    m_deviceInfo->setActiveOwnerName(QString());
                }
                QString formattedAddress = address;
                formattedAddress = formattedAddress.replace(":", "_");
                mediaController->setConnectedDeviceMacAddress(formattedAddress);
                mediaController->activateA2dpProfile();
                LOG_INFO("A2DP profile activation attempted for newly connected device");
            }
        });
    }

    void onDeviceDisconnected(const QBluetoothAddress &address)
    {
        LOG_INFO("Device disconnected: " << address.toString());
        if (socket)
        {
            LOG_WARN("Socket is still open, closing it");
            QBluetoothSocket *oldSocket = socket;
            socket = nullptr;
            oldSocket->disconnect(this);
            oldSocket->close();
            oldSocket->deleteLater();
        }
        if (phoneSocket && phoneSocket->isOpen())
        {
            phoneSocket->write(AirPodsPackets::Connection::AIRPODS_DISCONNECTED);
            LOG_DEBUG("AIRPODS_DISCONNECTED packet written: " << AirPodsPackets::Connection::AIRPODS_DISCONNECTED.toHex());
        }

        m_connectedDevices.clear();
        m_oldConnectedDevices.clear();
        m_audioSource.reset();
        m_pendingTakeover = false;
        m_recentlyTookControl = false;
        m_takeoverGraceTimer->stop();
        m_pendingTakeoverTimer->stop();
        m_a2dpRetryTimer->stop();
        m_socketRetryTimer->stop();
        m_txQueue.clear();
        m_txTimer->stop();
        m_socketRetryCount = 0;

        // Clear the device name and model (preserves lastBluetoothAddress)
        m_deviceInfo->reset();
        m_bleManager->startScan();
        emit airPodsStatusChanged();

        // Show system notification
        trayManager->showNotification(
            tr("AirPods Disconnected"),
            tr("Your AirPods have been disconnected"));
        trayManager->resetTrayIcon();
    }

    void bluezDeviceDisconnected(const QString &address, const QString &name)
    {
        if (address == m_deviceInfo->bluetoothAddress())
        {
            onDeviceDisconnected(QBluetoothAddress(address));
        } else {
            LOG_WARN("Disconnected device does not match connected device: " << address << " != " << m_deviceInfo->bluetoothAddress());
        }
    }

    void parseMetadata(const QByteArray &data)
    {
        // Verify the data starts with the METADATA header
        if (!data.startsWith(AirPodsPackets::Parse::METADATA))
        {
            LOG_ERROR("Invalid metadata packet: Incorrect header");
            return;
        }

        int pos = AirPodsPackets::Parse::METADATA.size(); // Start after the header

        // Check if there is enough data to skip the initial bytes (based on example structure)
        if (data.size() < pos + 6)
        {
            LOG_ERROR("Metadata packet too short to parse initial bytes");
            return;
        }
        pos += 6; // Skip 6 bytes after the header as per example structure

        auto extractString = [&data, &pos]() -> QString
        {
            if (pos >= data.size())
            {
                return QString();
            }
            int start = pos;
            while (pos < data.size() && data.at(pos) != '\0')
            {
                ++pos;
            }
            QString str = QString::fromUtf8(data.mid(start, pos - start));
            if (pos < data.size())
            {
                ++pos; // Move past the null terminator
            }
            return str;
        };

        m_deviceInfo->setDeviceName(extractString());
        m_deviceInfo->setModelNumber(extractString());
        m_deviceInfo->setManufacturer(extractString());

        m_deviceInfo->setModel(parseModelNumber(m_deviceInfo->modelNumber()));
        emit modelChanged();

        // Log extracted metadata
        LOG_INFO("Parsed AirPods metadata:");
        LOG_INFO("Device Name: " << m_deviceInfo->deviceName());
        LOG_INFO("Model Number: " << m_deviceInfo->modelNumber());
        LOG_INFO("Manufacturer: " << m_deviceInfo->manufacturer());
    }

    QString getEarStatus(char value)
    {
        return (value == 0x00) ? "In Ear" : (value == 0x01) ? "Out of Ear"
                                                            : "In case";
    }

    void connectToDevice(const QBluetoothDeviceInfo &device)
    {
        if (socket &&
            (socket->state() == QBluetoothSocket::SocketState::ConnectedState ||
             socket->state() == QBluetoothSocket::SocketState::ConnectingState) &&
            socket->peerAddress() == device.address())
        {
            LOG_INFO("Already connected to the device: " << device.name());
            return;
        }

        m_socketRetryTimer->stop();
        LOG_INFO("Connecting to device: " << device.name());

        // Clean up any existing socket safely without triggering null dereference on close()
        m_txQueue.clear();
        m_txTimer->stop();
        if (socket)
        {
            QBluetoothSocket *oldSocket = socket;
            socket = nullptr;
            oldSocket->disconnect(this);
            oldSocket->close();
            oldSocket->deleteLater();
        }

        QBluetoothSocket *localSocket = new QBluetoothSocket(QBluetoothServiceInfo::L2capProtocol);
        socket = localSocket;

        // Connection handler
        auto handleConnection = [this, localSocket]()
        {
            if (socket != localSocket)
                return;
            m_socketRetryCount = 0;
            m_socketRetryTimer->stop();
            connect(localSocket, &QBluetoothSocket::readyRead, this, [this, localSocket]()
                    {
            if (socket != localSocket)
                return;
            QByteArray data = localSocket->readAll();
            QMetaObject::invokeMethod(this, "parseData", Qt::QueuedConnection, Q_ARG(QByteArray, data));
            QMetaObject::invokeMethod(this, "relayPacketToPhone", Qt::QueuedConnection, Q_ARG(QByteArray, data)); });
            sendHandshake();
        };

        connect(localSocket, &QBluetoothSocket::disconnected, this, [this, localSocket]() {
            LOG_INFO("L2CAP socket disconnected");
            if (socket == localSocket) {
                socket = nullptr;
                m_connectedDevices.clear();
                m_oldConnectedDevices.clear();
                m_audioSource.reset();
                m_recentlyTookControl = false;
                m_takeoverGraceTimer->stop();
                m_a2dpRetryTimer->stop();
                m_txQueue.clear();
                m_txTimer->stop();
                m_deviceInfo->setOwnsConnection(false);
                m_deviceInfo->setActiveOwnerName(QString());
                emit airPodsStatusChanged();
            }
            localSocket->deleteLater();
        });

        // Error handler with retry
        auto handleError = [this, device, localSocket](QBluetoothSocket::SocketError error)
        {
            if (socket != localSocket)
                return;
            LOG_ERROR("Socket error: " << error << ", " << localSocket->errorString());

            const int maxAttempts = (error == QBluetoothSocket::SocketError::HostNotFoundError)
                                      ? qMax(m_retryAttempts, kMinHostNotFoundRetries)
                                      : m_retryAttempts;
            if (m_socketRetryCount < maxAttempts)
            {
                m_socketRetryCount++;
                LOG_INFO("Retrying connection (attempt " << m_socketRetryCount << "/" << maxAttempts << ")");
                m_pendingRetryDevice = device;
                m_socketRetryTimer->start(kSocketRetryIntervalMs);
            }
            else
            {
                LOG_ERROR("Failed to connect after " << maxAttempts << " attempts");
                m_socketRetryCount = 0;
                if (m_pendingTakeover) {
                    m_pendingTakeover = false;
                    m_pendingTakeoverTimer->stop();
                    if (m_pendingTakeoverManual) {
                        trayManager->showNotification(tr("AirPods"), tr("Failed to connect to AirPods"));
                    }
                }
            }
        };

        connect(localSocket, &QBluetoothSocket::connected, this, handleConnection);
        connect(localSocket, QOverload<QBluetoothSocket::SocketError>::of(&QBluetoothSocket::errorOccurred),
                this, handleError);

        localSocket->connectToService(device.address(), QBluetoothUuid("74ec2172-0bad-4d01-8f77-997b2be0722a"));
        m_deviceInfo->setBluetoothAddress(device.address().toString().toUpper());
        m_deviceInfo->saveToSettings(*m_settings);
        notifyAndroidDevice();
    }

    QString findDeviceTypeForMac(const QString &mac) const
    {
        for (const auto &dev : m_connectedDevices) {
            if (dev.mac.compare(mac, Qt::CaseInsensitive) == 0 && !dev.type.isEmpty()) {
                return dev.type;
            }
        }
        return QString();
    }

    void onOwnershipLost(const QString &otherDeviceName)
    {
        LOG_INFO("Ownership lost to: " << otherDeviceName);
        const bool wasOwning = m_deviceInfo->ownsConnection();
        const bool alreadyLost = !wasOwning && m_recentlyLostOwnership;

        m_recentlyTookControl = false;
        m_takeoverGraceTimer->stop();
        m_recentlyLostOwnership = true;
        m_ownershipLossTimer->start(kOwnershipLossCooldownMs);
        m_a2dpRetryTimer->stop();
        m_deviceInfo->setOwnsConnection(false);

        if (!otherDeviceName.isEmpty() &&
            (m_deviceInfo->activeOwnerName().isEmpty() || otherDeviceName != QStringLiteral("Another Device"))) {
            m_deviceInfo->setActiveOwnerName(otherDeviceName);
        } else if (m_deviceInfo->activeOwnerName().isEmpty()) {
            m_deviceInfo->setActiveOwnerName(QStringLiteral("Another Device"));
        }

        if (!alreadyLost) {
            mediaController->pauseWithoutResumeTracking();
            mediaController->removeAudioOutputDevice();
        }
    }

    void attemptA2dpAndSinkActivation()
    {
        if (!areAirpodsConnected() || !m_deviceInfo->ownsConnection()) {
            m_a2dpRetryTimer->stop();
            return;
        }

        if (mediaController->activateA2dpProfile(false)) {
            if (mediaController->isActiveOutputDeviceAirPods()) {
                LOG_INFO("AirPods A2DP profile and default sink active");
                m_a2dpRetryCount = 0;
                return;
            }
        }

        if (m_a2dpRetryCount < kA2dpMaxRetries) {
            m_a2dpRetryCount++;
            LOG_DEBUG("Retrying A2DP/sink activation (attempt " << m_a2dpRetryCount << "/" << kA2dpMaxRetries << ")");
            m_a2dpRetryTimer->start(kA2dpRetryIntervalMs);
        } else {
            LOG_WARN("A2DP/sink activation did not complete after retries");
            m_a2dpRetryCount = 0;
        }
    }

    void activateA2dpWithRetries(const QString &targetMac)
    {
        m_a2dpRetryTimer->stop();
        m_a2dpRetryCount = 0;
        if (!mediaController->activateA2dpProfile(false)) {
            if (!targetMac.isEmpty()) {
                monitor->connectA2dpProfileAsync(targetMac);
            }
            m_a2dpRetryTimer->start(kA2dpRetryIntervalMs);
        } else if (!mediaController->isActiveOutputDeviceAirPods()) {
            m_a2dpRetryTimer->start(kA2dpRetryIntervalMs);
        }
    }

    void performConnectedTakeover(bool manual)
    {
        m_pendingTakeover = false;
        m_pendingTakeoverTimer->stop();
        m_recentlyTookControl = true;
        m_takeoverGraceTimer->start(kTakeoverGraceMs);

        LOG_INFO("Performing Smart Routing takeover (" << (manual ? "manual" : "auto") << ")");
        writePacketToSocket(AirPodsPackets::OwnsConnection::OWN, "OwnsConnection=1 packet written: ", true);
        m_deviceInfo->setOwnsConnection(true);
        m_deviceInfo->setActiveOwnerName(QString());

        QSet<QString> targetMacs;
        for (const auto &dev : m_connectedDevices) {
            if (!dev.mac.isEmpty() && !isLocalAdapterMac(dev.mac)) {
                targetMacs.insert(dev.mac.toUpper());
            }
        }
        if (m_audioSource && !m_audioSource->mac.isEmpty() && !isLocalAdapterMac(m_audioSource->mac)) {
            targetMacs.insert(m_audioSource->mac.toUpper());
        }

        if (!targetMacs.isEmpty()) {
            LOG_INFO("Smart Routing takeover targets: " << QStringList(targetMacs.begin(), targetMacs.end()).join(", "));
        }

        for (const QString &targetMac : targetMacs) {
            if (!m_localBluetoothAddress.isEmpty()) {
                QByteArray mediaInfo = AirPodsPackets::SmartRouting::createMediaInformationPacket(
                    m_localBluetoothAddress, targetMac, true);
                if (!mediaInfo.isEmpty()) {
                    writePacketToSocket(mediaInfo, "SmartRouting MediaInformation packet written: ", true);
                }
            }
            QByteArray showUi = AirPodsPackets::SmartRouting::createSmartRoutingShowUIPacket(targetMac);
            if (!showUi.isEmpty()) {
                writePacketToSocket(showUi, "SmartRouting ShowUI packet written: ", true);
            }
            QByteArray hijack = AirPodsPackets::SmartRouting::createHijackRequestPacket(targetMac);
            if (!hijack.isEmpty()) {
                writePacketToSocket(hijack, "SmartRouting HijackRequest packet written: ", true);
            }
        }

        const QString activeMac = resolveTargetAirPodsMac(false);
        if (!activeMac.isEmpty()) {
            mediaController->setConnectedDeviceMacAddress(QString(activeMac).replace(":", "_"));
            if (!targetMacs.isEmpty()) {
                QTimer::singleShot(kPostHijackA2dpDelayMs, this, [this, activeMac]() {
                    if (areAirpodsConnected() && m_deviceInfo->ownsConnection()) {
                        activateA2dpWithRetries(activeMac);
                    }
                });
            } else {
                activateA2dpWithRetries(activeMac);
            }
        }
    }

    void onDeviceConnectFinished(const QString &macAddress, bool success, const QString &error)
    {
        if (success) {
            LOG_INFO("BlueZ Connect() succeeded for " << macAddress);
            if (!areAirpodsConnected() &&
                !(socket && socket->state() == QBluetoothSocket::SocketState::ConnectingState)) {
                connectToDevice(macAddress);
            }
            return;
        }
        LOG_ERROR("BlueZ Connect() failed for " << macAddress << ": " << error);
        if (m_pendingTakeover) {
            m_pendingTakeover = false;
            m_pendingTakeoverTimer->stop();
            if (m_pendingTakeoverManual) {
                trayManager->showNotification(tr("AirPods"), tr("Could not connect to AirPods: %1").arg(error));
            }
        }
    }

    void onA2dpProfileConnectFinished(const QString &macAddress, bool success, const QString &error)
    {
        if (success) {
            LOG_INFO("BlueZ A2DP ConnectProfile succeeded for " << macAddress);
            if (areAirpodsConnected() && m_deviceInfo->ownsConnection()) {
                QTimer::singleShot(300, this, &AirPodsTrayApp::attemptA2dpAndSinkActivation);
            }
        } else {
            LOG_WARN("BlueZ A2DP ConnectProfile failed for " << macAddress << ": " << error);
        }
    }

    void parseData(const QByteArray &data)
    {
        LOG_DEBUG("Received: " << data.toHex());

        if (data.startsWith(AirPodsPackets::Parse::HANDSHAKE_ACK))
        {
            writePacketToSocket(AirPodsPackets::Connection::SET_SPECIFIC_FEATURES, "Set specific features packet written: ");
        }
        else if (data.startsWith(AirPodsPackets::Parse::FEATURES_ACK))
        {
            writePacketToSocket(AirPodsPackets::Connection::REQUEST_NOTIFICATIONS, "Request notifications packet written: ");

            if (m_pendingTakeover) {
                m_pendingTakeoverTimer->start(kPendingTakeoverFallbackMs);
            }

            QTimer::singleShot(2000, this, [this]() {
                if (m_deviceInfo->batteryStatus().isEmpty()) {
                    writePacketToSocket(AirPodsPackets::Connection::REQUEST_NOTIFICATIONS, "Request notifications packet written: ");
                }
            });
        }
        else if (data.startsWith(AirPodsPackets::OwnsConnection::HEADER))
        {
            if (auto owns = AirPodsPackets::OwnsConnection::parseState(data)) {
                LOG_INFO("OwnsConnection received: " << (owns.value() ? "true" : "false"));
                if (owns.value()) {
                    m_deviceInfo->setOwnsConnection(true);
                    m_deviceInfo->setActiveOwnerName(QString());
                } else if (m_recentlyTookControl) {
                    LOG_INFO("Ignoring stale OwnsConnection=0 during takeover grace window");
                } else {
                    onOwnershipLost(QStringLiteral("Another Device"));
                }
            }
        }
        else if (data.startsWith(AirPodsPackets::SmartRouting::CONNECTED_DEVICES_HEADER))
        {
            auto newDevices = AirPodsPackets::SmartRouting::parseConnectedDevices(data);
            for (auto &dev : newDevices) {
                QString knownType = findDeviceTypeForMac(dev.mac);
                if (!knownType.isEmpty()) {
                    dev.type = knownType;
                }
                LOG_INFO("Connected TiPi device: " << dev.mac << " info1=" << dev.info1 << " info2=" << dev.info2 << " type=" << dev.type);
            }

            m_oldConnectedDevices = m_connectedDevices;
            m_connectedDevices = newDevices;

            bool registeredNewPeer = false;
            bool hasRemoteDevice = false;
            bool localHasActiveProfile = false;
            bool remoteHasActiveProfile = false;
            for (const auto &dev : m_connectedDevices) {
                if (isLocalAdapterMac(dev.mac)) {
                    if (dev.isActiveAudioHost()) {
                        localHasActiveProfile = true;
                    }
                    continue;
                }
                hasRemoteDevice = true;
                if (dev.isActiveAudioHost()) {
                    remoteHasActiveProfile = true;
                }

                bool inOld = false;
                for (const auto &oldDev : m_oldConnectedDevices) {
                    if (oldDev.mac.compare(dev.mac, Qt::CaseInsensitive) == 0) {
                        inOld = true;
                        break;
                    }
                }
                if (!inOld && !m_localBluetoothAddress.isEmpty()) {
                    LOG_INFO("Registering Linux host as TiPi peer for remote device: " << dev.mac);
                    QByteArray mediaNew = AirPodsPackets::SmartRouting::createMediaInformationNewDevicePacket(
                        m_localBluetoothAddress, dev.mac);
                    if (!mediaNew.isEmpty()) {
                        writePacketToSocket(mediaNew, "SmartRouting MediaInfoNewDevice packet written: ");
                    }
                    QByteArray addTipi = AirPodsPackets::SmartRouting::createAddTiPiDevicePacket(
                        m_localBluetoothAddress, dev.mac);
                    if (!addTipi.isEmpty()) {
                        writePacketToSocket(addTipi, "SmartRouting AddTiPiDevice packet written: ");
                    }
                    registeredNewPeer = true;
                }
            }

            if (!m_recentlyLostOwnership && !m_pendingTakeover) {
                if (!hasRemoteDevice || (localHasActiveProfile && !remoteHasActiveProfile)) {
                    if (!m_deviceInfo->ownsConnection()) {
                        LOG_INFO("Inferring local ownership from TiPi connected devices (hasRemote="
                                 << hasRemoteDevice << ", localActive=" << localHasActiveProfile << ")");
                        m_deviceInfo->setOwnsConnection(true);
                        m_deviceInfo->setActiveOwnerName(QString());
                    }
                } else if (remoteHasActiveProfile && !localHasActiveProfile &&
                           !m_recentlyTookControl && m_deviceInfo->ownsConnection()) {
                    QString ownerName;
                    for (const auto &dev : m_connectedDevices) {
                        if (!isLocalAdapterMac(dev.mac) && dev.isActiveAudioHost()) {
                            ownerName = dev.type;
                            break;
                        }
                    }
                    if (ownerName.isEmpty()) {
                        ownerName = QStringLiteral("Another Device");
                    }
                    onOwnershipLost(ownerName);
                }
            }

            if (m_pendingTakeover) {
                if (registeredNewPeer) {
                    LOG_INFO("Registered new TiPi peer during pending takeover, delaying hijack");
                    m_pendingTakeoverTimer->start(kPendingTakeoverPeerDelayMs);
                } else {
                    performConnectedTakeover(m_pendingTakeoverManual);
                }
            }
        }
        else if (data.startsWith(AirPodsPackets::SmartRouting::AUDIO_SOURCE_HEADER))
        {
            if (auto source = AirPodsPackets::SmartRouting::parseAudioSource(data)) {
                m_audioSource = source;
                LOG_INFO("AudioSource received: mac=" << source->mac << " type=" << static_cast<int>(source->type));
                if (isLocalAdapterMac(source->mac)) {
                    if (!m_recentlyLostOwnership &&
                        (source->type != AirPodsPackets::SmartRouting::AudioSourceType::None ||
                         mediaController->isActiveOutputDeviceAirPods())) {
                        if (!m_deviceInfo->ownsConnection()) {
                            LOG_INFO("Local device is active AudioSource, marking connection as owned");
                            m_deviceInfo->setOwnsConnection(true);
                            m_deviceInfo->setActiveOwnerName(QString());
                        }
                    }
                } else if (!m_localBluetoothAddress.isEmpty() &&
                           source->type != AirPodsPackets::SmartRouting::AudioSourceType::None)
                {
                    if (m_recentlyTookControl) {
                        LOG_INFO("Ignoring stale AudioSource from other device during takeover grace window");
                    } else {
                        QString ownerName = findDeviceTypeForMac(source->mac);
                        if (ownerName.isEmpty()) {
                            ownerName = QStringLiteral("Another Device");
                        }
                        if (m_deviceInfo->ownsConnection()) {
                            LOG_INFO("Audio source is another device (" << source->mac << "), relinquishing ownership");
                            writePacketToSocket(AirPodsPackets::OwnsConnection::RELINQUISH, "OwnsConnection=0 packet written: ");
                            onOwnershipLost(ownerName);
                        } else if (m_deviceInfo->activeOwnerName().isEmpty() || ownerName != QStringLiteral("Another Device")) {
                            m_deviceInfo->setActiveOwnerName(ownerName);
                        }
                    }
                }
            }
        }
        else if (data.startsWith(AirPodsPackets::SmartRouting::SMART_ROUTING_RESP_HEADER))
        {
            if (auto resp = AirPodsPackets::SmartRouting::parseSmartRoutingResponse(data)) {
                QString printable;
                bool inSpace = false;
                for (QChar ch : resp->rawPayload) {
                    ushort code = ch.unicode();
                    if (code >= 0x20 && code <= 0x7E) {
                        printable.append(ch);
                        inSpace = false;
                    } else if (!inSpace && !printable.isEmpty()) {
                        printable.append(' ');
                        inSpace = true;
                    }
                }
                LOG_INFO("SmartRoutingResp from " << resp->senderMac << " type=" << resp->deviceType
                         << " setOwnershipToFalse=" << resp->setOwnershipToFalse
                         << " reverse=" << resp->reasonReverseTapped
                         << " payload=[" << printable.trimmed() << "]");

                bool updated = false;
                for (auto &dev : m_connectedDevices) {
                    if (dev.mac.compare(resp->senderMac, Qt::CaseInsensitive) == 0) {
                        if (!resp->deviceType.isEmpty()) {
                            dev.type = resp->deviceType;
                        }
                        updated = true;
                        break;
                    }
                }
                if (!updated && !resp->senderMac.isEmpty()) {
                    AirPodsPackets::SmartRouting::ConnectedDevice dev;
                    dev.mac = resp->senderMac;
                    dev.type = resp->deviceType;
                    m_connectedDevices.append(dev);
                }
                if (!resp->senderMac.isEmpty() && !resp->deviceType.isEmpty()) {
                    const QByteArray suffix = macSuffix3Bytes(resp->senderMac);
                    if (suffix.size() == 3) {
                        const QString key = QString::fromLatin1(suffix.toHex().toUpper());
                        if (m_knownPeerNamesBySuffix.value(key) != resp->deviceType) {
                            m_knownPeerNamesBySuffix.insert(key, resp->deviceType);
                            m_settings->setValue(QStringLiteral("KnownPeers/") + key, resp->deviceType);
                        }
                    }
                }

                if (resp->setOwnershipToFalse) {
                    if (m_recentlyTookControl && !resp->reasonReverseTapped) {
                        LOG_INFO("Ignoring non-reverse SetOwnershipToFalse during takeover grace window");
                    } else {
                        writePacketToSocket(AirPodsPackets::OwnsConnection::RELINQUISH, "OwnsConnection=0 packet written: ");
                        QString ownerName = !resp->deviceType.isEmpty() ? resp->deviceType : findDeviceTypeForMac(resp->senderMac);
                        if (ownerName.isEmpty()) {
                            ownerName = QStringLiteral("Another Device");
                        }
                        onOwnershipLost(ownerName);
                    }
                }
            }
        }
        // Magic Cloud Keys Response
        else if (data.startsWith(AirPodsPackets::MagicPairing::MAGIC_CLOUD_KEYS_HEADER))
        {
            auto keys = AirPodsPackets::MagicPairing::parseMagicCloudKeysPacket(data);
            LOG_INFO("Received Magic Cloud Keys:");
            LOG_INFO("MagicAccIRK: " << keys.magicAccIRK.toHex());
            LOG_INFO("MagicAccEncKey: " << keys.magicAccEncKey.toHex());

            // Store the keys
            m_deviceInfo->setMagicAccIRK(keys.magicAccIRK);
            m_deviceInfo->setMagicAccEncKey(keys.magicAccEncKey);
            m_deviceInfo->saveToSettings(*m_settings);
            if (!m_bleManager->isScanning() && !keys.magicAccIRK.isEmpty()) {
                m_bleManager->startScan();
            } else if (m_bleManager->isScanning()) {
                m_bleManager->scanExistingDevices();
            }
        }
        // Get CA state
        else if (data.startsWith(AirPodsPackets::ConversationalAwareness::HEADER)) {
            if (auto result = AirPodsPackets::ConversationalAwareness::parseState(data))
            {
                m_deviceInfo->setConversationalAwareness(result.value());
                LOG_INFO("Conversational awareness state received: " << m_deviceInfo->conversationalAwareness());
            }
        }
        // Hearing Aid state
        else if (data.startsWith(AirPodsPackets::HearingAid::HEADER)) {
            if (auto result = AirPodsPackets::HearingAid::parseState(data))
            {
                m_deviceInfo->setHearingAidEnabled(result.value());
                LOG_INFO("Hearing aid state received: " << m_deviceInfo->hearingAidEnabled());
            }
        }
        // Noise Control Mode
        else if (data.size() == 11 && data.startsWith(AirPodsPackets::NoiseControl::HEADER))
        {
            if (auto value = AirPodsPackets::NoiseControl::parseMode(data))
            {
                m_deviceInfo->setNoiseControlMode(value.value());
                LOG_INFO("Noise control mode received: " << m_deviceInfo->noiseControlMode());
            }
        }
        // Ear Detection
        else if (data.size() == 8 && data.startsWith(AirPodsPackets::Parse::EAR_DETECTION))
        {
            m_deviceInfo->getEarDetection()->parseData(data);
            if (m_deviceInfo->ownsConnection()) {
                mediaController->handleEarDetection(m_deviceInfo->getEarDetection());
            }
        }
        // Battery Status
        else if (data.size() >= 12 && data.startsWith(AirPodsPackets::Parse::BATTERY_STATUS))
        {
            if (m_deviceInfo->getBattery()->parsePacket(data)) {
                m_deviceInfo->updateBatteryStatus();
                LOG_INFO("Battery status: " << m_deviceInfo->batteryStatus());
            }
        }
        // Conversational Awareness Data
        else if (data.size() == 10 && data.startsWith(AirPodsPackets::ConversationalAwareness::DATA_HEADER))
        {
            LOG_INFO("Received conversational awareness data");
            mediaController->handleConversationalAwareness(data);
        }
        else if (data.startsWith(AirPodsPackets::Parse::METADATA))
        {
            parseMetadata(data);
            initiateMagicPairing();
            mediaController->setConnectedDeviceMacAddress(m_deviceInfo->bluetoothAddress().replace(":", "_"));
            if (m_pendingTakeover)
            {
                if (!m_connectedDevices.isEmpty() && !m_pendingTakeoverTimer->isActive()) {
                    performConnectedTakeover(m_pendingTakeoverManual);
                }
            }
            else if (m_deviceInfo->ownsConnection() && m_deviceInfo->getEarDetection()->oneOrMorePodsInEar()) // AirPods get added as output device only after this
            {
                mediaController->activateA2dpProfile();
            }
            if (!m_bleManager->isScanning() && !m_deviceInfo->magicAccIRK().isEmpty()) {
                m_bleManager->startScan();
            }
            emit airPodsStatusChanged();
        }
        else if (data.startsWith(AirPodsPackets::OneBudANCMode::HEADER)) {
            if (auto value = AirPodsPackets::OneBudANCMode::parseState(data))
            {
                m_deviceInfo->setOneBudANCMode(value.value());
                LOG_INFO("One Bud ANC mode received: " << m_deviceInfo->oneBudANCMode());
            }
        }
        else
        {
            LOG_DEBUG("Unrecognized packet format: " << data.toHex());
        }
    }

    void connectToPhone() {
        if (!CrossDevice.isEnabled) {
            return;
        }

        if (phoneSocket && phoneSocket->isOpen()) {
            LOG_INFO("Already connected to the phone");
            return;
        }
        QBluetoothAddress phoneAddress("00:00:00:00:00:00"); // Default address, will be overwritten if PHONE_MAC_ADDRESS is set
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();

        if (!env.value("PHONE_MAC_ADDRESS").isEmpty())
        {
            phoneAddress = QBluetoothAddress(env.value("PHONE_MAC_ADDRESS"));
        }
        phoneSocket = new QBluetoothSocket(QBluetoothServiceInfo::L2capProtocol);
        connect(phoneSocket, &QBluetoothSocket::connected, this, [this]() {
            LOG_INFO("Connected to phone");
            if (!lastBatteryStatus.isEmpty()) {
                phoneSocket->write(lastBatteryStatus);
                LOG_DEBUG("Sent last battery status to phone: " << lastBatteryStatus.toHex());
            }
            if (!lastEarDetectionStatus.isEmpty()) {
                phoneSocket->write(lastEarDetectionStatus);
                LOG_DEBUG("Sent last ear detection status to phone: " << lastEarDetectionStatus.toHex());
            }
        });

        connect(phoneSocket, QOverload<QBluetoothSocket::SocketError>::of(&QBluetoothSocket::errorOccurred), this, [this](QBluetoothSocket::SocketError error) {
            LOG_ERROR("Phone socket error: " << error << ", " << phoneSocket->errorString());
        });

        phoneSocket->connectToService(phoneAddress, QBluetoothUuid("1abbb9a4-10e4-4000-a75c-8953c5471342"));
    }

    void relayPacketToPhone(const QByteArray &packet)
    {
        if (!CrossDevice.isEnabled) {
            return;
        }
        if (phoneSocket && phoneSocket->isOpen())
        {
            phoneSocket->write(AirPodsPackets::Phone::NOTIFICATION + packet);
        }
        else
        {
            connectToPhone();
            LOG_WARN("Phone socket is not open, cannot relay packet");
        }
    }

    void handlePhonePacket(const QByteArray &packet) {
        if (packet.startsWith(AirPodsPackets::Phone::NOTIFICATION))
        {
            QByteArray airpodsPacket = packet.mid(4);
            if (socket && socket->isOpen()) {
                socket->write(airpodsPacket);
                LOG_DEBUG("Relayed packet to AirPods: " << airpodsPacket.toHex());
            } else {
                LOG_ERROR("Socket is not open, cannot relay packet to AirPods");
            }
        }
        else if (packet.startsWith(AirPodsPackets::Phone::CONNECTED))
        {
            LOG_INFO("AirPods connected");
            isConnectedLocally = true;
            CrossDevice.isAvailable = false;
        }
        else if (packet.startsWith(AirPodsPackets::Phone::DISCONNECTED))
        {
            LOG_INFO("AirPods disconnected");
            isConnectedLocally = false;
            CrossDevice.isAvailable = true;
        }
        else if (packet.startsWith(AirPodsPackets::Phone::STATUS_REQUEST))
        {
            LOG_INFO("Connection status request received");
            QByteArray response = (socket && socket->isOpen()) ? AirPodsPackets::Phone::CONNECTED
                                                               : AirPodsPackets::Phone::DISCONNECTED;
            phoneSocket->write(response);
            LOG_DEBUG("Sent connection status response: " << response.toHex());
        }
        else if (packet.startsWith(AirPodsPackets::Phone::DISCONNECT_REQUEST))
        {
            LOG_INFO("Disconnect request received");
            if (socket && socket->isOpen()) {
                socket->close();
                LOG_INFO("Disconnected from AirPods");
                QProcess process;
                process.start("bluetoothctl", QStringList() << "disconnect" << m_deviceInfo->bluetoothAddress());
                process.waitForFinished();
                QString output = process.readAllStandardOutput().trimmed();
                LOG_INFO("Bluetoothctl output: " << output);
                isConnectedLocally = false;
                CrossDevice.isAvailable = true;
            }
        }
        else
        {
            if (socket && socket->isOpen()) {
                socket->write(packet);
                LOG_DEBUG("Relayed packet to AirPods: " << packet.toHex());
            } else {
                LOG_ERROR("Socket is not open, cannot relay packet to AirPods");
            }
        }
    }

    void onPhoneDataReceived() {
        QByteArray data = phoneSocket->readAll();
        LOG_DEBUG("Data received from phone: " << data.toHex());
        QMetaObject::invokeMethod(this, "handlePhonePacket", Qt::QueuedConnection, Q_ARG(QByteArray, data));
    }

    void bleDeviceFound(const BleInfo &device)
    {
        if (device.isCaseBeacon) {
            if (m_deviceInfo->magicAccEncKey().size() == 16) {
                const QByteArray decrypted = BLEUtils::decryptLastBytes(device.encryptedPayload, m_deviceInfo->magicAccEncKey());
                if (decrypted.size() == 16 &&
                    static_cast<quint8>(decrypted[1]) == 0x20 &&
                    decrypted[8] == 0x00 && decrypted[9] == 0x00 &&
                    decrypted[10] == 0x00 && decrypted[11] == 0x00)
                {
                    if (m_deviceInfo->model() == AirPodsModel::Unknown) {
                        const quint16 casePid = (static_cast<quint8>(decrypted[0]) << 8) | static_cast<quint8>(decrypted[1]);
                        const AirPodsModel caseModel = parseCaseProductId(casePid);
                        if (caseModel != AirPodsModel::Unknown) {
                            m_deviceInfo->setModel(caseModel);
                        } else {
                            const auto savedModel = static_cast<AirPodsModel>(
                                m_settings->value("DeviceInfo/model", static_cast<int>(AirPodsModel::Unknown)).toInt());
                            if (savedModel != AirPodsModel::Unknown) {
                                m_deviceInfo->setModel(savedModel);
                            }
                        }
                    }

                    const bool connected = areAirpodsConnected();
                    if (m_deviceInfo->getBattery()->updateFromCaseBeacon(decrypted, !connected)) {
                        m_deviceInfo->updateBatteryStatus();
                        if (!connected) {
                            m_deviceInfo->getEarDetection()->overrideEarDetectionStatus(false, false);
                        }
                        LOG_INFO("BLE case beacon battery updated: " << m_deviceInfo->batteryStatus());
                    }
                    if (!connected &&
                        static_cast<quint8>(decrypted[4]) != 0xFF &&
                        static_cast<quint8>(decrypted[5]) != 0xFF) {
                        m_deviceInfo->setActiveOwnerName(QString());
                    }
                }
            }
            return;
        }

        if (BLEUtils::isValidIrkRpa(m_deviceInfo->magicAccIRK(), device.address)) {
            auto decryptet = BLEUtils::decryptLastBytes(device.encryptedPayload, m_deviceInfo->magicAccEncKey());
            if (areAirpodsConnected()) {
                if (m_deviceInfo->getBattery()->updateCaseFromEncryptedPacket(decryptet)) {
                    m_deviceInfo->updateBatteryStatus();
                    LOG_INFO("BLE case battery updated: " << m_deviceInfo->batteryStatus());
                }
                return;
            }
            m_deviceInfo->setModel(device.modelName);
            m_deviceInfo->getBattery()->parseEncryptedPacket(decryptet, device.primaryLeft, device.isThisPodInTheCase, isModelHeadset(m_deviceInfo->model()));
            m_deviceInfo->updateBatteryStatus();
            m_deviceInfo->getEarDetection()->overrideEarDetectionStatus(device.isPrimaryInEar, device.isSecondaryInEar);

            const QByteArray activeHostSuffix = decryptet.size() >= 7 ? decryptet.mid(4, 3) : QByteArray();
            const QByteArray localSuffix = macSuffix3Bytes(m_localBluetoothAddress);
            const bool hasRemoteHost = activeHostSuffix.size() == 3 &&
                                       activeHostSuffix != QByteArray(3, '\0') &&
                                       activeHostSuffix != localSuffix;
            if (device.connectionState != BleInfo::ConnectionState::DISCONNECTED &&
                hasRemoteHost &&
                !device.areBothPodsInCase) {
                const QString suffixKey = QString::fromLatin1(activeHostSuffix.toHex().toUpper());
                const QString peerName = m_knownPeerNamesBySuffix.value(suffixKey);
                m_deviceInfo->setActiveOwnerName(peerName.isEmpty() ? QStringLiteral("Another Device") : peerName);
            } else {
                m_deviceInfo->setActiveOwnerName(QString());
            }

            const bool wasInEar = m_lastBleInEar;
            const bool nowInEar = device.isPrimaryInEar || device.isSecondaryInEar;
            m_lastBleInEar = nowInEar;
            m_lastBleUpdate = QDateTime::currentDateTime();

            if (!wasInEar && nowInEar && !m_recentlyLostOwnership && !m_pendingTakeover &&
                mediaController->getCurrentMediaState() == MediaController::MediaState::Playing) {
                LOG_INFO("AirPods placed in ear while media is playing, taking control");
                takeControl(false);
            }
        }
    }

public slots:
    Q_INVOKABLE void takeControl(bool manual = true)
    {
        if (manual) {
            m_recentlyLostOwnership = false;
            m_ownershipLossTimer->stop();
        }

        if (areAirpodsConnected()) {
            performConnectedTakeover(manual);
            return;
        }

        const QString targetMac = resolveTargetAirPodsMac(true);
        if (targetMac.isEmpty()) {
            LOG_WARN("No paired AirPods address known, cannot take control");
            if (manual) {
                trayManager->showNotification(tr("AirPods"), tr("No paired AirPods found"));
            }
            return;
        }

        m_deviceInfo->setLastBluetoothAddress(targetMac);
        m_deviceInfo->saveToSettings(*m_settings);
        m_pendingTakeover = true;
        m_pendingTakeoverManual = manual;

        if (monitor->isDeviceConnected(targetMac)) {
            LOG_INFO("AirPods ACL connected, opening L2CAP and A2DP for takeover: " << targetMac);
            connectToDevice(targetMac);
            monitor->connectA2dpProfileAsync(targetMac);
        } else {
            LOG_INFO("AirPods disconnected, initiating BlueZ Connect() for takeover: " << targetMac);
            monitor->connectDeviceAsync(targetMac);
        }
    }

public:
    void handleMediaStateChange(MediaController::MediaState state) {
        if (state != MediaController::MediaState::Playing) {
            return;
        }
        if (m_recentlyLostOwnership) {
            LOG_INFO("Skipping playback takeover due to recent ownership loss");
            return;
        }

        if (CrossDevice.isEnabled) {
            sendDisconnectRequestToAndroid();
        }

        if (areAirpodsConnected()) {
            EarDetection *ear = m_deviceInfo->getEarDetection();
            bool earStatusKnown = !(ear->getprimaryStatus() == EarDetection::EarDetectionStatus::Disconnected &&
                                    ear->getsecondaryStatus() == EarDetection::EarDetectionStatus::Disconnected);
            if (earStatusKnown && !ear->oneOrMorePodsInEar()) {
                LOG_DEBUG("Media started playing, but AirPods are not in ear; skipping takeover");
                return;
            }

            bool anotherAudioSource = m_audioSource &&
                m_audioSource->type != AirPodsPackets::SmartRouting::AudioSourceType::None &&
                !isLocalAdapterMac(m_audioSource->mac);
            bool needsTakeover = !m_deviceInfo->ownsConnection() ||
                                 anotherAudioSource ||
                                 !mediaController->isActiveOutputDeviceAirPods();

            if (needsTakeover) {
                LOG_INFO("Media started playing, taking control of connected AirPods");
                takeControl(false);
            }
        } else {
            m_bleManager->scanExistingDevices();
            bool recentBleInEar = m_lastBleUpdate.isValid() &&
                                  m_lastBleUpdate.secsTo(QDateTime::currentDateTime()) <= kBleInEarFreshnessSecs &&
                                  m_lastBleInEar;
            const QString targetMac = resolveTargetAirPodsMac(false);
            bool aclConnected = !targetMac.isEmpty() && monitor->isDeviceConnected(targetMac);
            if (CrossDevice.isEnabled || recentBleInEar || aclConnected) {
                LOG_INFO("Media started playing while AirPods disconnected (in ear / ACL / cross-device), taking control");
                takeControl(false);
            }
        }
    }

    void sendDisconnectRequestToAndroid()
    {
        if (!CrossDevice.isEnabled) return;

        if (phoneSocket && phoneSocket->isOpen())
        {
            phoneSocket->write(AirPodsPackets::Phone::DISCONNECT_REQUEST);
            LOG_DEBUG("Sent disconnect request to Android: " << AirPodsPackets::Phone::DISCONNECT_REQUEST.toHex());
        }
        else
        {
            LOG_WARN("Phone socket is not open, cannot send disconnect request");
        }
    }

    bool isPhoneConnected() {
        return phoneSocket && phoneSocket->isOpen();
    }

    void connectToAirPods(bool force) {
        takeControl(force);
    }

    void initializeBluetooth() {
        connectToPhone();

        m_deviceInfo->loadFromSettings(*m_settings);
        if (!areAirpodsConnected()) {
            m_bleManager->startScan();
        }
    }

    void loadMainModule() {
        parent->load(QUrl(QStringLiteral("qrc:/linux/Main.qml")));
    }

signals:
    void noiseControlModeChanged(NoiseControlMode mode);
    void earDetectionStatusChanged(const QString &status);
    void batteryStatusChanged(const QString &status);
    void conversationalAwarenessChanged(bool enabled);
    void adaptiveNoiseLevelChanged(int level);
    void deviceNameChanged(const QString &name);
    void modelChanged();
    void primaryChanged();
    void airPodsStatusChanged();
    void earDetectionBehaviorChanged(int behavior);
    void crossDeviceEnabledChanged(bool enabled);
    void notificationsEnabledChanged(bool enabled);
    void retryAttemptsChanged(int attempts);
    void oneBudANCModeChanged(bool enabled);
    void phoneMacStatusChanged();
    void hearingAidEnabledChanged(bool enabled);

private:
    static constexpr int kOwnershipLossCooldownMs = 3000;
    static constexpr int kTakeoverGraceMs = 4500;
    static constexpr int kPendingTakeoverFallbackMs = 800;
    static constexpr int kPendingTakeoverPeerDelayMs = 300;
    static constexpr int kPostHijackA2dpDelayMs = 600;
    static constexpr int kA2dpRetryIntervalMs = 500;
    static constexpr int kA2dpMaxRetries = 6;
    static constexpr int kSocketRetryIntervalMs = 1000;
    static constexpr int kMinHostNotFoundRetries = 5;
    static constexpr int kTxPaceIntervalMs = 45;
    static constexpr int kTxBusyRetryMs = 20;
    static constexpr int kAclWatchdogIntervalMs = 5000;
    static constexpr int kBleInEarFreshnessSecs = 180;

    bool isLocalAdapterMac(const QString &mac) const
    {
        return !m_localBluetoothAddress.isEmpty() &&
               mac.compare(m_localBluetoothAddress, Qt::CaseInsensitive) == 0;
    }

    QString resolveTargetAirPodsMac(bool queryBluezFallback = false) const
    {
        if (!m_deviceInfo->bluetoothAddress().isEmpty()) {
            return m_deviceInfo->bluetoothAddress();
        }
        if (!m_deviceInfo->lastBluetoothAddress().isEmpty()) {
            return m_deviceInfo->lastBluetoothAddress();
        }
        return queryBluezFallback ? monitor->findPairedAirPodsAddress() : QString();
    }

    static QByteArray macSuffix3Bytes(const QString &mac)
    {
        const QStringList parts = mac.split(':');
        if (parts.size() != 6) {
            return QByteArray();
        }
        QByteArray out(3, 0);
        for (int i = 0; i < 3; ++i) {
            bool ok = false;
            const uint byteVal = parts[3 + i].toUInt(&ok, 16);
            if (!ok || byteVal > 0xFF) {
                return QByteArray();
            }
            out[i] = static_cast<char>(byteVal);
        }
        return out;
    }

    QBluetoothSocket *socket = nullptr;
    QBluetoothSocket *phoneSocket = nullptr;
    QByteArray lastBatteryStatus;
    QByteArray lastEarDetectionStatus;
    MediaController* mediaController;
    TrayIconManager *trayManager;
    BluetoothMonitor *monitor;
    QSettings *m_settings;
    AutoStartManager *m_autoStartManager;
    int m_retryAttempts = 3;
    bool m_hideOnStart = false;
    DeviceInfo *m_deviceInfo;
    BleManager *m_bleManager;
    SystemSleepMonitor *m_systemSleepMonitor = nullptr;
    QString m_phoneMacStatus;
    QString m_localBluetoothAddress;
    QHash<QString, QString> m_knownPeerNamesBySuffix;
    QList<AirPodsPackets::SmartRouting::ConnectedDevice> m_connectedDevices;
    QList<AirPodsPackets::SmartRouting::ConnectedDevice> m_oldConnectedDevices;
    std::optional<AirPodsPackets::SmartRouting::AudioSource> m_audioSource;
    bool m_recentlyLostOwnership = false;
    QTimer *m_ownershipLossTimer = nullptr;
    bool m_recentlyTookControl = false;
    QTimer *m_takeoverGraceTimer = nullptr;
    bool m_pendingTakeover = false;
    bool m_pendingTakeoverManual = false;
    QTimer *m_pendingTakeoverTimer = nullptr;
    int m_a2dpRetryCount = 0;
    QTimer *m_a2dpRetryTimer = nullptr;
    int m_socketRetryCount = 0;
    QTimer *m_socketRetryTimer = nullptr;
    QBluetoothDeviceInfo m_pendingRetryDevice;
    struct QueuedPacket {
        QByteArray data;
        QString logMessage;
        bool infoLog = false;
    };
    QQueue<QueuedPacket> m_txQueue;
    QTimer *m_txTimer = nullptr;
    bool m_lastBleInEar = false;
    QDateTime m_lastBleUpdate;
    QTimer *m_aclWatchdogTimer = nullptr;
};

int main(int argc, char *argv[]) {
    QApplication app(argc, argv);

    // Load translations
    QTranslator *translator = new QTranslator(&app);
    QString locale = QLocale::system().name();

    // Try to load translation from various locations
    QStringList translationPaths = {
        QCoreApplication::applicationDirPath() + "/translations",
        QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/librepods/translations",
        "/usr/share/librepods/translations",
        "/usr/local/share/librepods/translations"
    };

    for (const QString &path : translationPaths) {
        if (translator->load("librepods_" + locale, path)) {
            app.installTranslator(translator);
            break;
        }
    }

    QLocalServer::removeServer("app_server");

    QFile stale("/tmp/app_server");
    if (stale.exists())
        stale.remove();

    QLocalSocket socket_check;
    socket_check.connectToServer("app_server");

    if (socket_check.waitForConnected(300)) {
        LOG_INFO("Another instance already running! Reopening window...");

        socket_check.write("reopen");
        socket_check.flush();
        socket_check.waitForBytesWritten(200);
        socket_check.disconnectFromServer();

        return 0;
    }
    app.setDesktopFileName("me.kavishdevar.librepods");
    app.setQuitOnLastWindowClosed(false);

    bool debugMode = false;
    bool hideOnStart = false;
    for (int i = 1; i < argc; ++i) {
        if (QString(argv[i]) == "--debug")
            debugMode = true;

        if (QString(argv[i]) == "--hide")
            hideOnStart = true;
    }

    QQmlApplicationEngine engine;
    qmlRegisterType<Battery>("me.kavishdevar.Battery", 1, 0, "Battery");
    qmlRegisterType<DeviceInfo>("me.kavishdevar.DeviceInfo", 1, 0, "DeviceInfo");
    AirPodsTrayApp *trayApp = new AirPodsTrayApp(debugMode, hideOnStart, &engine);
    engine.rootContext()->setContextProperty("airPodsTrayApp", trayApp);

    // Expose PHONE_MAC_ADDRESS environment variable to QML for placeholder in settings
    {
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        QString phoneMacEnv = env.value("PHONE_MAC_ADDRESS", "");
        engine.rootContext()->setContextProperty("PHONE_MAC_ADDRESS", phoneMacEnv);
        // Initialize the visible status in the GUI
        trayApp->updatePhoneMacStatus(phoneMacEnv.isEmpty() ? QStringLiteral("No phone MAC set") : phoneMacEnv);
    }

    engine.addImageProvider("qrcode", new QRCodeImageProvider());
    trayApp->loadMainModule();

    QLocalServer server;
    QLocalServer::removeServer("app_server");

    if (!server.listen("app_server"))
    {
        LOG_ERROR("Unable to start the listening server");
        LOG_DEBUG("Server error: " << server.errorString());
    }
    else
    {
        LOG_DEBUG("Server started, waiting for connections...");
    }
    QObject::connect(&server, &QLocalServer::newConnection, [&]() {
        QLocalSocket* socket = server.nextPendingConnection();
        // Handles Proper Connection
        QObject::connect(socket, &QLocalSocket::readyRead, [socket, &engine, &trayApp]() {
            QString msg = socket->readAll();
            // Check if the message is "reopen", if so, trigger onOpenApp function
            if (msg == "reopen") {
                LOG_INFO("Reopening app window");
                QObject *rootObject = engine.rootObjects().first();
                if (rootObject) {
                    QMetaObject::invokeMethod(rootObject, "reopen", Q_ARG(QVariant, "app"));
                }
                else
                {
                    trayApp->loadMainModule();
                }
            }
            else if (msg == "noise:off") {
                trayApp->setNoiseControlModeInt(0);
            }
            else if (msg == "noise:anc") {
                trayApp->setNoiseControlModeInt(1);
            }
            else if (msg == "noise:transparency") {
                trayApp->setNoiseControlModeInt(2);
            }
            else if (msg == "noise:adaptive") {
                trayApp->setNoiseControlModeInt(3);
            }
            else if (msg == "takeover") {
                trayApp->takeControl(true);
            }
            else
            {
                LOG_ERROR("Unknown message received: " << msg);
            }
            socket->disconnectFromServer();
        });
        // Handles connection errors
        QObject::connect(socket, &QLocalSocket::errorOccurred, [socket]() {
            LOG_ERROR("Failed to connect to the duplicate app instance");
            LOG_DEBUG("Connection error: " << socket->errorString());
        });

        // Handle server-level errors
        QObject::connect(&server, &QLocalServer::serverError, [&]() {
            LOG_ERROR("Server failed to accept a new connection");
            LOG_DEBUG("Server error: " << server.errorString());
        });
    });

    QObject::connect(&app, &QCoreApplication::aboutToQuit, [&]() {
        LOG_DEBUG("Application quitting. Cleaning up local server...");

        if (server.isListening()) {
            server.close();
        }

        QLocalServer::removeServer("app_server");
        QFile stale("/tmp/app_server");
        if (stale.exists())
            stale.remove();
    });
    return app.exec();
}

#include "main.moc"
