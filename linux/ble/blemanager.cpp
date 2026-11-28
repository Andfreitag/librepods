#include "blemanager.h"
#include "BluetoothMonitor.h"
#include "enums.h"
#include <QDebug>
#include <QTimer>
#include "logger.h"
#include <QMap>

AirpodsTrayApp::Enums::AirPodsModel getModelName(quint16 modelId)
{
    using namespace AirpodsTrayApp::Enums;
    static const QMap<quint16, AirPodsModel> modelMap = {
        {0x0220, AirPodsModel::AirPods1},
        {0x0F20, AirPodsModel::AirPods2},
        {0x1320, AirPodsModel::AirPods3},
        {0x1920, AirPodsModel::AirPods4},
        {0x1B20, AirPodsModel::AirPods4ANC},
        {0x0A20, AirPodsModel::AirPodsMaxLightning},
        {0x1F20, AirPodsModel::AirPodsMaxUSBC},
        {0x0E20, AirPodsModel::AirPodsPro},
        {0x1420, AirPodsModel::AirPodsPro2Lightning},
        {0x2420, AirPodsModel::AirPodsPro2USBC},
        {0x2720, AirPodsModel::AirPodsPro3}
    };

    return modelMap.value(modelId, AirPodsModel::Unknown);
}

QString getColorName(quint8 colorId)
{
    switch (colorId)
    {
    case 0x00:
        return "White";
    case 0x01:
        return "Black";
    case 0x02:
        return "Red";
    case 0x03:
        return "Blue";
    case 0x04:
        return "Pink";
    case 0x05:
        return "Gray";
    case 0x06:
        return "Silver";
    case 0x07:
        return "Gold";
    case 0x08:
        return "Rose Gold";
    case 0x09:
        return "Space Gray";
    case 0x0A:
        return "Dark Blue";
    case 0x0B:
        return "Light Blue";
    case 0x0C:
        return "Yellow";
    default:
        return "Unknown";
    }
}

QString getConnectionStateName(BleInfo::ConnectionState state)
{
    using ConnectionState = BleInfo::ConnectionState;
    switch (state)
    {
    case ConnectionState::DISCONNECTED:
        return QString("Disconnected");
    case ConnectionState::IDLE:
        return QString("Idle");
    case ConnectionState::MUSIC:
        return QString("Playing Music");
    case ConnectionState::CALL:
        return QString("On Call");
    case ConnectionState::RINGING:
        return QString("Ringing");
    case ConnectionState::HANGING_UP:
        return QString("Hanging Up");
    case ConnectionState::UNKNOWN:
    default:
        return QString("Unknown");
    }
}

BleManager::BleManager(QObject *parent)
    : QObject(parent), m_dbus(QDBusConnection::systemBus())
{
    qDBusRegisterMetaType<QDBusObjectPath>();
    qDBusRegisterMetaType<BluezInterfaceMap>();
    qDBusRegisterMetaType<ManagedObjectList>();

    m_watchdogTimer = new QTimer(this);
    m_watchdogTimer->setInterval(15000);
    connect(m_watchdogTimer, &QTimer::timeout, this, &BleManager::ensureDiscoveryActive);

    if (!m_dbus.isConnected()) {
        LOG_WARN("BleManager: Failed to connect to system D-Bus");
        return;
    }

    if (!m_dbus.connect("org.bluez", "/", "org.freedesktop.DBus.ObjectManager", "InterfacesAdded",
                        this, SLOT(onInterfacesAdded(QDBusObjectPath,BluezInterfaceMap)))) {
        LOG_WARN("BleManager: Failed to connect InterfacesAdded signal");
    }

    if (!m_dbus.connect("org.bluez", "", "org.freedesktop.DBus.Properties", "PropertiesChanged",
                        this, SLOT(onPropertiesChanged(QString,QVariantMap,QStringList)))) {
        LOG_WARN("BleManager: Failed to connect PropertiesChanged signal");
    }
}

BleManager::~BleManager()
{
    stopScan();
}

namespace {

QByteArray extractAppleManufacturerData(const QVariant &var)
{
    if (!var.isValid())
        return QByteArray();

    if (var.canConvert<QDBusArgument>()) {
        const QDBusArgument arg = var.value<QDBusArgument>();
        if (arg.currentType() == QDBusArgument::MapType) {
            QByteArray result;
            arg.beginMap();
            while (!arg.atEnd()) {
                quint16 key = 0;
                QDBusVariant value;
                arg.beginMapEntry();
                arg >> key >> value;
                arg.endMapEntry();
                if (key == 0x004C) {
                    result = value.variant().toByteArray();
                    break;
                }
            }
            arg.endMap();
            return result;
        }
    }
    return QByteArray();
}

QString macFromDevicePath(const QString &path)
{
    const int idx = path.lastIndexOf(QStringLiteral("dev_"));
    if (idx < 0)
        return QString();
    QString mac = path.mid(idx + 4);
    const int slashIdx = mac.indexOf('/');
    if (slashIdx >= 0)
        mac = mac.left(slashIdx);
    mac.replace('_', ':');
    return mac.toUpper();
}

} // namespace

QString BleManager::findAdapterPath()
{
    if (!m_dbus.isConnected())
        return QString();

    QDBusInterface objectManager("org.bluez", "/", "org.freedesktop.DBus.ObjectManager", m_dbus);
    QDBusMessage reply = objectManager.call("GetManagedObjects");
    if (reply.type() == QDBusMessage::ErrorMessage || reply.arguments().isEmpty()) {
        return QString();
    }

    const QDBusArgument arg = reply.arguments().constFirst().value<QDBusArgument>();
    ManagedObjectList managedObjects;
    arg >> managedObjects;

    QString fallbackPath;
    for (auto it = managedObjects.constBegin(); it != managedObjects.constEnd(); ++it) {
        if (!it.value().contains("org.bluez.Adapter1"))
            continue;
        const QVariantMap &props = it.value().value("org.bluez.Adapter1");
        if (props.value("Powered", false).toBool()) {
            return it.key().path();
        }
        if (fallbackPath.isEmpty()) {
            fallbackPath = it.key().path();
        }
    }
    return fallbackPath;
}

void BleManager::startScan()
{
    if (!m_dbus.isConnected())
        return;

    m_adapterPath = findAdapterPath();
    if (m_adapterPath.isEmpty()) {
        LOG_WARN("BleManager: No Bluetooth adapter found for LE scan");
        return;
    }

    m_scanning = true;
    LOG_INFO("Starting BlueZ D-Bus LE scan on " << m_adapterPath);

    QDBusInterface adapter("org.bluez", m_adapterPath, "org.bluez.Adapter1", m_dbus);
    QVariantMap filter;
    filter.insert("Transport", QStringLiteral("le"));
    filter.insert("DuplicateData", true);
    QDBusReply<void> filterReply = adapter.call("SetDiscoveryFilter", filter);
    if (!filterReply.isValid()) {
        LOG_WARN("BleManager: SetDiscoveryFilter failed: " << filterReply.error().message());
    }

    QDBusReply<void> startReply = adapter.call("StartDiscovery");
    if (!startReply.isValid() && startReply.error().name() != QStringLiteral("org.bluez.Error.InProgress")) {
        LOG_WARN("BleManager: StartDiscovery failed: " << startReply.error().message());
    }

    scanExistingDevices();
    if (!m_watchdogTimer->isActive()) {
        m_watchdogTimer->start();
    }
}

void BleManager::stopScan()
{
    if (m_watchdogTimer) {
        m_watchdogTimer->stop();
    }
    if (!m_scanning)
        return;

    m_scanning = false;
    LOG_DEBUG("Stopping BlueZ D-Bus LE scan...");
    if (m_dbus.isConnected() && !m_adapterPath.isEmpty()) {
        QDBusInterface adapter("org.bluez", m_adapterPath, "org.bluez.Adapter1", m_dbus);
        adapter.asyncCall("StopDiscovery");
    }
}

bool BleManager::isScanning() const
{
    return m_scanning;
}

void BleManager::ensureDiscoveryActive()
{
    if (!m_scanning || !m_dbus.isConnected() || m_adapterPath.isEmpty())
        return;

    QDBusInterface props("org.bluez", m_adapterPath, "org.freedesktop.DBus.Properties", m_dbus);
    QDBusReply<QVariant> discovering = props.call("Get", "org.bluez.Adapter1", "Discovering");
    if (!discovering.isValid() || !discovering.value().toBool()) {
        LOG_DEBUG("BleManager: LE discovery stopped externally, restarting");
        startScan();
    }
}

void BleManager::scanExistingDevices()
{
    if (!m_dbus.isConnected())
        return;

    QDBusInterface objectManager("org.bluez", "/", "org.freedesktop.DBus.ObjectManager", m_dbus);
    QDBusMessage reply = objectManager.call("GetManagedObjects");
    if (reply.type() == QDBusMessage::ErrorMessage || reply.arguments().isEmpty()) {
        return;
    }

    const QDBusArgument arg = reply.arguments().constFirst().value<QDBusArgument>();
    ManagedObjectList managedObjects;
    arg >> managedObjects;

    for (auto it = managedObjects.constBegin(); it != managedObjects.constEnd(); ++it) {
        if (!it.value().contains("org.bluez.Device1"))
            continue;
        const QVariantMap &props = it.value().value("org.bluez.Device1");
        if (!props.contains("ManufacturerData"))
            continue;

        const QByteArray appleData = extractAppleManufacturerData(props.value("ManufacturerData"));
        if (appleData.isEmpty())
            continue;

        QString address = props.value("Address").toString().toUpper();
        if (address.isEmpty())
            address = macFromDevicePath(it.key().path());
        const QString name = props.value("Name").toString();
        processManufacturerData(address, name, appleData);
    }
}

void BleManager::onInterfacesAdded(const QDBusObjectPath &objectPath, const BluezInterfaceMap &interfaces)
{
    if (!m_scanning || !interfaces.contains("org.bluez.Device1"))
        return;

    const QVariantMap &props = interfaces.value("org.bluez.Device1");
    if (!props.contains("ManufacturerData"))
        return;

    const QByteArray appleData = extractAppleManufacturerData(props.value("ManufacturerData"));
    if (appleData.isEmpty())
        return;

    QString address = props.value("Address").toString().toUpper();
    if (address.isEmpty())
        address = macFromDevicePath(objectPath.path());
    const QString name = props.value("Name").toString();
    processManufacturerData(address, name, appleData);
}

void BleManager::onPropertiesChanged(const QString &interface, const QVariantMap &changedProps, const QStringList &invalidatedProps)
{
    Q_UNUSED(invalidatedProps);
    if (!m_scanning || interface != QStringLiteral("org.bluez.Device1"))
        return;
    if (!changedProps.contains("ManufacturerData"))
        return;

    const QByteArray appleData = extractAppleManufacturerData(changedProps.value("ManufacturerData"));
    if (appleData.isEmpty())
        return;

    const QString address = macFromDevicePath(QDBusContext::message().path());
    if (address.isEmpty())
        return;

    processManufacturerData(address, QString(), appleData);
}

void BleManager::processManufacturerData(const QString &address, const QString &name, const QByteArray &data)
{
    if (data.size() == 19 &&
        static_cast<quint8>(data[0]) == 0x07 &&
        static_cast<quint8>(data[1]) == 0x11 &&
        static_cast<quint8>(data[2]) == 0x06)
    {
        BleInfo deviceInfo;
        deviceInfo.name = name.isEmpty() ? "AirPods Case" : name;
        deviceInfo.address = address;
        deviceInfo.isCaseBeacon = true;
        deviceInfo.rawData = data.left(3);
        deviceInfo.encryptedPayload = data.right(16);
        deviceInfo.lastSeen = QDateTime::currentDateTime();
        emit deviceFound(deviceInfo);
        return;
    }

    // Ensure data is long enough (11-byte header + 16-byte encrypted payload, or >= 21 bytes) and starts with 0x07
    if (data.size() >= 21 && static_cast<quint8>(data[0]) == 0x07)
    {
        BleInfo deviceInfo;
        deviceInfo.name = name.isEmpty() ? "AirPods" : name;
        deviceInfo.address = address;
        deviceInfo.rawData = data.left(data.size() - 16);
        deviceInfo.encryptedPayload = data.right(16);

        // Check if pairing mode is paired (0x01) or pairing (0x00)
        if (data[2] == 0x00)
        {
            return; // Skip pairing mode devices (the values are differently structured)
        }

        // Parse device model (big-endian: high byte at data[3], low byte at data[4])
        deviceInfo.modelName = getModelName(static_cast<quint16>(static_cast<quint8>(data[4])) | (static_cast<quint8>(data[3]) << 8));

        // Status byte for primary pod and other flags
        quint8 status = static_cast<quint8>(data[5]);
        deviceInfo.status = status;

        // Pods battery byte (upper nibble: one pod, lower nibble: other pod)
        quint8 podsBatteryByte = static_cast<quint8>(data[6]);

        // Flags and case battery byte (upper nibble: flags, lower nibble: case battery)
        quint8 flagsAndCaseBattery = static_cast<quint8>(data[7]);

        // Lid open counter and device color
        quint8 lidIndicator = static_cast<quint8>(data[8]);
        deviceInfo.color = getColorName(static_cast<quint8>(data[9]));

        if (data.size() > 10) {
            deviceInfo.connectionState = static_cast<BleInfo::ConnectionState>(static_cast<quint8>(data[10]));
        }

        // Determine primary pod (bit 5 of status) and value flipping
        bool primaryLeft = (status & 0x20) != 0; // Bit 5: 1 = left primary, 0 = right primary
        bool areValuesFlipped = !primaryLeft;    // Flipped when right pod is primary

        deviceInfo.primaryLeft = primaryLeft; // Store primary pod information

        // Parse battery levels
        int leftNibble = areValuesFlipped ? (podsBatteryByte >> 4) & 0x0F : podsBatteryByte & 0x0F;
        int rightNibble = areValuesFlipped ? podsBatteryByte & 0x0F : (podsBatteryByte >> 4) & 0x0F;
        deviceInfo.leftPodBattery = (leftNibble == 15) ? -1 : leftNibble * 10;
        deviceInfo.rightPodBattery = (rightNibble == 15) ? -1 : rightNibble * 10;
        int caseNibble = flagsAndCaseBattery & 0x0F; // Extracts lower nibble
        deviceInfo.caseBattery = (caseNibble == 15) ? -1 : caseNibble * 10;

        // Parse charging statuses from flags (upper 4 bits of data[7])
        quint8 flags = (flagsAndCaseBattery >> 4) & 0x0F;
        deviceInfo.rightCharging = areValuesFlipped ? (flags & 0x01) != 0 : (flags & 0x02) != 0;
        deviceInfo.leftCharging = areValuesFlipped ? (flags & 0x02) != 0 : (flags & 0x01) != 0;
        deviceInfo.caseCharging = (flags & 0x04) != 0;

        // Additional status flags from status byte (data[5])
        deviceInfo.isThisPodInTheCase = (status & 0x40) != 0; // Bit 6
        deviceInfo.isOnePodInCase = (status & 0x10) != 0;     // Bit 4
        deviceInfo.areBothPodsInCase = (status & 0x04) != 0;  // Bit 2

        // In-ear detection with XOR logic
        bool xorFactor = areValuesFlipped ^ deviceInfo.isThisPodInTheCase;
        deviceInfo.isLeftPodInEar = xorFactor ? (status & 0x08) != 0 : (status & 0x02) != 0;
        deviceInfo.isRightPodInEar = xorFactor ? (status & 0x02) != 0 : (status & 0x08) != 0;

        // Determine primary and secondary in-ear status
        deviceInfo.isPrimaryInEar = primaryLeft ? deviceInfo.isLeftPodInEar : deviceInfo.isRightPodInEar;
        deviceInfo.isSecondaryInEar = primaryLeft ? deviceInfo.isRightPodInEar : deviceInfo.isLeftPodInEar;

        // Microphone status
        deviceInfo.isLeftPodMicrophone = primaryLeft ^ deviceInfo.isThisPodInTheCase;
        deviceInfo.isRightPodMicrophone = !primaryLeft ^ deviceInfo.isThisPodInTheCase;

        deviceInfo.lidOpenCounter = lidIndicator & 0x07; // Extract bits 0-2 (count)
        quint8 lidState = static_cast<quint8>((lidIndicator >> 3) & 0x01); // Extract bit 3 (lid state)
        if (deviceInfo.isThisPodInTheCase) {
            deviceInfo.lidState = static_cast<BleInfo::LidState>(lidState);
        }

        // Update timestamp
        deviceInfo.lastSeen = QDateTime::currentDateTime();

        emit deviceFound(deviceInfo);
    }
}
