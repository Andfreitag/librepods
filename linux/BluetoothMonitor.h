#ifndef BLUETOOTHMONITOR_H
#define BLUETOOTHMONITOR_H

#include <QObject>
#include <QtDBus/QtDBus>

// Forward declarations for D-Bus types
typedef QMap<QDBusObjectPath, QMap<QString, QVariantMap>> ManagedObjectList;
Q_DECLARE_METATYPE(ManagedObjectList)

class BluetoothMonitor : public QObject, protected QDBusContext
{
    Q_OBJECT
public:
    explicit BluetoothMonitor(QObject *parent = nullptr);
    ~BluetoothMonitor();

    bool checkAlreadyConnectedDevices();
    QString findPairedAirPodsAddress();
    QString getLocalAdapterAddress();
    QString findDeviceObjectPath(const QString &macAddress);
    bool isDeviceConnected(const QString &macAddress);
    void connectDeviceAsync(const QString &macAddress);
    void connectA2dpProfileAsync(const QString &macAddress);

signals:
    void deviceConnected(const QString &macAddress, const QString &deviceName);
    void deviceDisconnected(const QString &macAddress, const QString &deviceName);
    void deviceConnectFinished(const QString &macAddress, bool success, const QString &error);
    void a2dpProfileConnectFinished(const QString &macAddress, bool success, const QString &error);

private slots:
    void onPropertiesChanged(const QString &interface, const QVariantMap &changedProps, const QStringList &invalidatedProps);

private:
    QDBusConnection m_dbus;
    void registerDBusService();
    bool fetchManagedObjects(ManagedObjectList &objects) const;
    bool isAirPodsDevice(const QString &devicePath);
    QString getDeviceName(const QString &devicePath);
};

#endif // BLUETOOTHMONITOR_H