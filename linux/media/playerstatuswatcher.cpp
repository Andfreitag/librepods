#include "playerstatuswatcher.h"
#include <QDBusConnection>
#include <QDBusPendingReply>
#include <QVariantMap>
#include <QDBusReply>
#include <QDBusConnectionInterface>
#include <QTimer>

PlayerStatusWatcher::PlayerStatusWatcher(const QString &playerService, QObject *parent)
    : QObject(parent),
      m_playerService(playerService),
      m_iface(new QDBusInterface(playerService, "/org/mpris/MediaPlayer2",
                                 "org.mpris.MediaPlayer2.Player", QDBusConnection::sessionBus(), this)),
      m_serviceWatcher(new QDBusServiceWatcher(playerService, QDBusConnection::sessionBus(),
                                               QDBusServiceWatcher::WatchForOwnerChange, this))
{
    QDBusConnection::sessionBus().connect(
        playerService, "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties",
        "PropertiesChanged", this, SLOT(onPropertiesChanged(QString,QVariantMap,QStringList))
    );
    if (m_playerService.isEmpty()) {
        QDBusConnection::sessionBus().connect(
            "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
            "NameOwnerChanged", this, SLOT(onServiceOwnerChanged(QString,QString,QString))
        );
    }
    connect(m_serviceWatcher, &QDBusServiceWatcher::serviceOwnerChanged,
            this, &PlayerStatusWatcher::onServiceOwnerChanged);
    updateStatus();
}

void PlayerStatusWatcher::onPropertiesChanged(const QString &interface,
                                              const QVariantMap &changed,
                                              const QStringList &)
{
    if (interface == "org.mpris.MediaPlayer2.Player" && changed.contains("PlaybackStatus")) {
        emit playbackStatusChanged(changed.value("PlaybackStatus").toString());
    }
}

void PlayerStatusWatcher::updateStatus() {
    QVariant reply = m_iface->property("PlaybackStatus");
    if (reply.isValid()) {
        emit playbackStatusChanged(reply.toString());
    }
}

void PlayerStatusWatcher::onServiceOwnerChanged(const QString &name, const QString &, const QString &newOwner)
{
    if (m_playerService.isEmpty()) {
        if (name.startsWith("org.mpris.MediaPlayer2.") && !newOwner.isEmpty()) {
            auto checkServicePlaying = [this, name]() {
                QDBusInterface iface(name, "/org/mpris/MediaPlayer2",
                                     "org.mpris.MediaPlayer2.Player", QDBusConnection::sessionBus());
                if (iface.isValid()) {
                    QVariant status = iface.property("PlaybackStatus");
                    if (status.isValid() && status.toString() == "Playing") {
                        emit playbackStatusChanged(status.toString());
                    }
                }
            };
            checkServicePlaying();
            QTimer::singleShot(1000, this, checkServicePlaying);
        }
    } else {
        if (name == m_playerService && newOwner.isEmpty()) {
            emit playbackStatusChanged(""); // player disappeared
        } else if (name == m_playerService && !newOwner.isEmpty()) {
            updateStatus(); // player appeared/reappeared
        }
    }
}

QString PlayerStatusWatcher::getCurrentPlaybackStatus(const QString &playerService)
{
    QDBusConnection bus = QDBusConnection::sessionBus();
    QStringList services = bus.interface()->registeredServiceNames().value();

    for (const QString &service : services) {
        if (service.startsWith("org.mpris.MediaPlayer2.")) {
            QDBusInterface iface(service, "/org/mpris/MediaPlayer2",
                               "org.mpris.MediaPlayer2.Player", bus);
            
            if (iface.isValid()) {
                QVariant status = iface.property("PlaybackStatus");
                if (status.isValid() && status.toString() == "Playing") {
                    return status.toString();
                }
            }
        }
    }

    return QString();
}