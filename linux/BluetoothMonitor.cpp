#include "BluetoothMonitor.h"
#include "logger.h"

#include <QDebug>
#include <QDBusObjectPath>
#include <QDBusMetaType>

namespace {
constexpr const char *AIRPODS_AACP_UUID = "74ec2172-0bad-4d01-8f77-997b2be0722a";
constexpr const char *A2DP_SINK_UUID = "0000110b-0000-1000-8000-00805f9b34fb";
} // namespace

BluetoothMonitor::BluetoothMonitor(QObject *parent)
    : QObject(parent), m_dbus(QDBusConnection::systemBus())
{
    // Register meta-types for D-Bus interaction
    qDBusRegisterMetaType<QDBusObjectPath>();
    qDBusRegisterMetaType<ManagedObjectList>();

    if (!m_dbus.isConnected())
    {
        LOG_WARN("Failed to connect to system D-Bus");
        return;
    }

    registerDBusService();
    checkAlreadyConnectedDevices(); // Check for already connected devices on startup
}

BluetoothMonitor::~BluetoothMonitor()
{
    m_dbus.disconnectFromBus(m_dbus.name());
}

void BluetoothMonitor::registerDBusService()
{
    // Match signals for PropertiesChanged on any BlueZ Device interface
    if (!m_dbus.connect("", "", "org.freedesktop.DBus.Properties", "PropertiesChanged",
                        this, SLOT(onPropertiesChanged(QString, QVariantMap, QStringList))))
    {
        LOG_WARN("Failed to connect to D-Bus PropertiesChanged signal");
    }
}

bool BluetoothMonitor::fetchManagedObjects(ManagedObjectList &objects) const
{
    QDBusInterface objectManager("org.bluez", "/", "org.freedesktop.DBus.ObjectManager", m_dbus);
    QDBusMessage reply = objectManager.call("GetManagedObjects");
    if (reply.type() == QDBusMessage::ErrorMessage || reply.arguments().isEmpty())
    {
        LOG_WARN("Failed to get managed objects: " << reply.errorMessage());
        return false;
    }

    const QDBusArgument arg = reply.arguments().constFirst().value<QDBusArgument>();
    arg >> objects;
    return true;
}

bool BluetoothMonitor::isAirPodsDevice(const QString &devicePath)
{
    QDBusInterface deviceInterface("org.bluez", devicePath, "org.freedesktop.DBus.Properties", m_dbus);

    // Get UUIDs to check if it's an AirPods device
    QDBusReply<QVariant> uuidsReply = deviceInterface.call("Get", "org.bluez.Device1", "UUIDs");
    if (!uuidsReply.isValid())
    {
        return false;
    }

    QStringList uuids = uuidsReply.value().toStringList();
    return uuids.contains(AIRPODS_AACP_UUID);
}

QString BluetoothMonitor::getDeviceName(const QString &devicePath)
{
    QDBusInterface deviceInterface("org.bluez", devicePath, "org.freedesktop.DBus.Properties", m_dbus);
    QDBusReply<QVariant> nameReply = deviceInterface.call("Get", "org.bluez.Device1", "Name");
    if (nameReply.isValid())
    {
        return nameReply.value().toString();
    }
    return "Unknown";
}

bool BluetoothMonitor::checkAlreadyConnectedDevices()
{
    ManagedObjectList managedObjects;
    if (!fetchManagedObjects(managedObjects))
    {
        return false;
    }

    bool deviceFound = false;

    for (auto it = managedObjects.constBegin(); it != managedObjects.constEnd(); ++it)
    {
        const QMap<QString, QVariantMap> &interfaces = it.value();

        if (interfaces.contains("org.bluez.Device1"))
        {
            const QVariantMap &deviceProps = interfaces.value("org.bluez.Device1");

            // Check if the device has the necessary properties
            if (!deviceProps.contains("UUIDs") || !deviceProps.contains("Connected") ||
                !deviceProps.contains("Address") || !deviceProps.contains("Name"))
            {
                continue;
            }

            QStringList uuids = deviceProps["UUIDs"].toStringList();
            bool isAirPods = uuids.contains(AIRPODS_AACP_UUID);

            if (isAirPods)
            {
                bool connected = deviceProps["Connected"].toBool();
                if (connected)
                {
                    QString macAddress = deviceProps["Address"].toString();
                    QString deviceName = deviceProps["Name"].toString();
                    emit deviceConnected(macAddress, deviceName);
                    LOG_DEBUG("Found already connected AirPods: " << macAddress << " Name: " << deviceName);
                    deviceFound = true;
                }
            }
        }
    }
    return deviceFound;
}

void BluetoothMonitor::onPropertiesChanged(const QString &interface, const QVariantMap &changedProps, const QStringList &invalidatedProps)
{
    Q_UNUSED(invalidatedProps);

    if (interface != "org.bluez.Device1")
    {
        return;
    }

    const bool shouldHandleConnected = changedProps.contains("Connected");
    const bool shouldHandleResolved = !shouldHandleConnected &&
                                      changedProps.contains("ServicesResolved") &&
                                      changedProps["ServicesResolved"].toBool();
    if (!shouldHandleConnected && !shouldHandleResolved)
    {
        return;
    }

    QString path = QDBusContext::message().path();
    if (!isAirPodsDevice(path))
    {
        return;
    }

    QDBusInterface deviceInterface("org.bluez", path, "org.freedesktop.DBus.Properties", m_dbus);
    bool connected = false;
    if (shouldHandleConnected)
    {
        connected = changedProps["Connected"].toBool();
    }
    else
    {
        QDBusReply<QVariant> connReply = deviceInterface.call("Get", "org.bluez.Device1", "Connected");
        if (!connReply.isValid() || !connReply.value().toBool())
        {
            return;
        }
        connected = true;
    }

    QDBusReply<QVariant> addrReply = deviceInterface.call("Get", "org.bluez.Device1", "Address");
    if (!addrReply.isValid())
    {
        return;
    }
    QString macAddress = addrReply.value().toString();
    QString deviceName = getDeviceName(path);

    if (connected)
    {
        emit deviceConnected(macAddress, deviceName);
        LOG_DEBUG((shouldHandleConnected ? "AirPods device connected:" : "AirPods services resolved while connected:")
                  << macAddress << " Name:" << deviceName);
    }
    else
    {
        emit deviceDisconnected(macAddress, deviceName);
        LOG_DEBUG("AirPods device disconnected:" << macAddress << " Name:" << deviceName);
    }
}

QString BluetoothMonitor::findPairedAirPodsAddress()
{
    ManagedObjectList managedObjects;
    if (!fetchManagedObjects(managedObjects))
    {
        return QString();
    }

    QString fallbackMac;
    for (auto it = managedObjects.constBegin(); it != managedObjects.constEnd(); ++it)
    {
        const QMap<QString, QVariantMap> &interfaces = it.value();
        if (!interfaces.contains("org.bluez.Device1"))
            continue;

        const QVariantMap &props = interfaces.value("org.bluez.Device1");
        QStringList uuids = props.value("UUIDs").toStringList();
        if (!uuids.contains(AIRPODS_AACP_UUID))
            continue;

        if (!props.value("Paired", false).toBool())
            continue;

        QString mac = props.value("Address").toString().toUpper();
        if (mac.isEmpty())
            continue;

        if (props.value("Connected", false).toBool())
            return mac;

        if (fallbackMac.isEmpty())
            fallbackMac = mac;
    }

    return fallbackMac;
}

QString BluetoothMonitor::getLocalAdapterAddress()
{
    ManagedObjectList managedObjects;
    if (!fetchManagedObjects(managedObjects))
    {
        return QString();
    }

    QString fallbackMac;
    for (auto it = managedObjects.constBegin(); it != managedObjects.constEnd(); ++it)
    {
        const QMap<QString, QVariantMap> &interfaces = it.value();
        if (!interfaces.contains("org.bluez.Adapter1"))
            continue;

        const QVariantMap &props = interfaces.value("org.bluez.Adapter1");
        QString mac = props.value("Address").toString().toUpper();
        if (mac.isEmpty())
            continue;

        if (props.value("Powered", false).toBool())
            return mac;

        if (fallbackMac.isEmpty())
            fallbackMac = mac;
    }

    return fallbackMac;
}

QString BluetoothMonitor::findDeviceObjectPath(const QString &macAddress)
{
    if (macAddress.isEmpty())
        return QString();

    ManagedObjectList managedObjects;
    if (!fetchManagedObjects(managedObjects))
    {
        return QString();
    }

    for (auto it = managedObjects.constBegin(); it != managedObjects.constEnd(); ++it)
    {
        const QMap<QString, QVariantMap> &interfaces = it.value();
        if (!interfaces.contains("org.bluez.Device1"))
            continue;

        const QVariantMap &props = interfaces.value("org.bluez.Device1");
        if (props.value("Address").toString().compare(macAddress, Qt::CaseInsensitive) == 0)
        {
            return it.key().path();
        }
    }

    return QString();
}

bool BluetoothMonitor::isDeviceConnected(const QString &macAddress)
{
    QString path = findDeviceObjectPath(macAddress);
    if (path.isEmpty())
        return false;

    QDBusInterface deviceInterface("org.bluez", path, "org.freedesktop.DBus.Properties", m_dbus);
    QDBusReply<QVariant> connectedReply = deviceInterface.call("Get", "org.bluez.Device1", "Connected");
    return connectedReply.isValid() && connectedReply.value().toBool();
}

void BluetoothMonitor::connectDeviceAsync(const QString &macAddress)
{
    QString path = findDeviceObjectPath(macAddress);
    if (path.isEmpty())
    {
        emit deviceConnectFinished(macAddress, false, tr("Device not found in BlueZ"));
        return;
    }

    QDBusInterface deviceInterface("org.bluez", path, "org.bluez.Device1", m_dbus);
    QDBusPendingCall call = deviceInterface.asyncCall("Connect");
    QDBusPendingCallWatcher *watcher = new QDBusPendingCallWatcher(call, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, macAddress, watcher]() {
        QDBusPendingReply<> reply = *watcher;
        if (reply.isError())
        {
            emit deviceConnectFinished(macAddress, false, reply.error().message());
        }
        else
        {
            emit deviceConnectFinished(macAddress, true, QString());
        }
        watcher->deleteLater();
    });
}

void BluetoothMonitor::connectA2dpProfileAsync(const QString &macAddress)
{
    QString path = findDeviceObjectPath(macAddress);
    if (path.isEmpty())
    {
        emit a2dpProfileConnectFinished(macAddress, false, tr("Device not found in BlueZ"));
        return;
    }

    QDBusInterface deviceInterface("org.bluez", path, "org.bluez.Device1", m_dbus);
    QDBusPendingCall call = deviceInterface.asyncCall("ConnectProfile", QString::fromLatin1(A2DP_SINK_UUID));
    QDBusPendingCallWatcher *watcher = new QDBusPendingCallWatcher(call, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, macAddress, watcher]() {
        QDBusPendingReply<> reply = *watcher;
        if (reply.isError())
        {
            emit a2dpProfileConnectFinished(macAddress, false, reply.error().message());
        }
        else
        {
            emit a2dpProfileConnectFinished(macAddress, true, QString());
        }
        watcher->deleteLater();
    });
}