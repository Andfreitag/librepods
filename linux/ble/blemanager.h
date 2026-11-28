#ifndef BLEMANAGER_H
#define BLEMANAGER_H

#include <QObject>
#include <QtDBus/QtDBus>
#include <QMap>
#include <QString>
#include <QDateTime>
#include "enums.h"

class QTimer;

typedef QMap<QString, QVariantMap> BluezInterfaceMap;
Q_DECLARE_METATYPE(BluezInterfaceMap)

class BleInfo
{
public:
    QString name;
    QString address;
    int leftPodBattery = -1; // -1 indicates not available
    int rightPodBattery = -1;
    int caseBattery = -1;
    bool leftCharging = false;
    bool rightCharging = false;
    bool caseCharging = false;
    AirpodsTrayApp::Enums::AirPodsModel modelName = AirpodsTrayApp::Enums::AirPodsModel::Unknown;
    quint8 lidOpenCounter = 0;
    QString color = "Unknown"; // Default color
    quint8 status = 0;
    QByteArray rawData;
    QByteArray encryptedPayload; // 16 bytes of encrypted payload

    // Additional status flags from Kotlin version
    bool isLeftPodInEar = false;
    bool isRightPodInEar = false;
    bool isPrimaryInEar = false;
    bool isSecondaryInEar = false;
    bool isLeftPodMicrophone = false;
    bool isRightPodMicrophone = false;
    bool isThisPodInTheCase = false;
    bool isOnePodInCase = false;
    bool areBothPodsInCase = false;
    bool primaryLeft = true; // True if left pod is primary, false if right pod is primary
    bool isCaseBeacon = false; // Independent 19-byte charging case BLE advertisement

    // Lid state enumeration
    enum class LidState
    {
        OPEN = 0x0,
        CLOSED = 0x1,
        UNKNOWN,
    } lidState = LidState::UNKNOWN;

    // Connection state enumeration
    enum class ConnectionState : uint8_t
    {
        DISCONNECTED = 0x00,
        IDLE = 0x04,
        MUSIC = 0x05,
        CALL = 0x06,
        RINGING = 0x07,
        HANGING_UP = 0x09,
        UNKNOWN = 0xFF // Using 0xFF for representing null in the original
    } connectionState = ConnectionState::UNKNOWN;

    QDateTime lastSeen; // Timestamp of last detection
};

class BleManager : public QObject, protected QDBusContext
{
    Q_OBJECT
public:
    explicit BleManager(QObject *parent = nullptr);
    ~BleManager();

    void startScan();
    void stopScan();
    bool isScanning() const;
    void scanExistingDevices();

private slots:
    void onInterfacesAdded(const QDBusObjectPath &objectPath, const BluezInterfaceMap &interfaces);
    void onPropertiesChanged(const QString &interface, const QVariantMap &changedProps, const QStringList &invalidatedProps);
    void ensureDiscoveryActive();

signals:
    void deviceFound(const BleInfo &device);

private:
    QString findAdapterPath();
    void processManufacturerData(const QString &address, const QString &name, const QByteArray &appleData);

    QDBusConnection m_dbus;
    QString m_adapterPath;
    bool m_scanning = false;
    QTimer *m_watchdogTimer = nullptr;
};

#endif // BLEMANAGER_H