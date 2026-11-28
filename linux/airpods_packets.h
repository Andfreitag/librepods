// airpods_packets.h
#ifndef AIRPODS_PACKETS_H
#define AIRPODS_PACKETS_H

#include <QByteArray>
#include <QList>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <optional>
#include <climits>

#include "enums.h"
#include "BasicControlCommand.hpp"

namespace AirPodsPackets
{
    // Noise Control Mode Packets
    namespace NoiseControl
    {
        using NoiseControlMode = AirpodsTrayApp::Enums::NoiseControlMode;
        static const QByteArray HEADER = ControlCommand::HEADER + 0x0D;
        static const QByteArray OFF = ControlCommand::createCommand(0x0D, 0x01);
        static const QByteArray NOISE_CANCELLATION = ControlCommand::createCommand(0x0D, 0x02);
        static const QByteArray TRANSPARENCY = ControlCommand::createCommand(0x0D, 0x03);
        static const QByteArray ADAPTIVE = ControlCommand::createCommand(0x0D, 0x04);

        static const QByteArray getPacketForMode(AirpodsTrayApp::Enums::NoiseControlMode mode)
        {
            switch (mode)
            {
            case NoiseControlMode::Off:
                return OFF;
            case NoiseControlMode::NoiseCancellation:
                return NOISE_CANCELLATION;
            case NoiseControlMode::Transparency:
                return TRANSPARENCY;
            case NoiseControlMode::Adaptive:
                return ADAPTIVE;
            default:
                return QByteArray();
            }
        }

        inline std::optional<NoiseControlMode> parseMode(const QByteArray &data)
        {
            char mode = ControlCommand::parseActive(data).value_or(CHAR_MAX) - 1;
            if (mode < static_cast<quint8>(NoiseControlMode::MinValue) ||
                mode > static_cast<quint8>(NoiseControlMode::MaxValue))
            {
                return std::nullopt;
            }
            return static_cast<NoiseControlMode>(mode);
        }
    }

    // One Bud ANC Mode
    namespace OneBudANCMode
    {
        using Type = BasicControlCommand<0x1B>;
        static const QByteArray ENABLED = Type::ENABLED;
        static const QByteArray DISABLED = Type::DISABLED;
        static const QByteArray HEADER = Type::HEADER;
        inline std::optional<bool> parseState(const QByteArray &data) { return Type::parseState(data); }
    }

    // Volume Swipe (partial - still needs custom interval function)
    namespace VolumeSwipe
    {
        using Type = BasicControlCommand<0x25>;
        static const QByteArray ENABLED = Type::ENABLED;
        static const QByteArray DISABLED = Type::DISABLED;
        static const QByteArray HEADER = Type::HEADER;
        inline std::optional<bool> parseState(const QByteArray &data) { return Type::parseState(data); }

        // Keep custom interval function
        static QByteArray getIntervalPacket(quint8 interval)
        {
            return ControlCommand::createCommand(0x23, interval);
        }
    }

    // Adaptive Volume Config
    namespace AdaptiveVolume
    {
        using Type = BasicControlCommand<0x26>;
        static const QByteArray ENABLED = Type::ENABLED;
        static const QByteArray DISABLED = Type::DISABLED;
        static const QByteArray HEADER = Type::HEADER;
        inline std::optional<bool> parseState(const QByteArray &data) { return Type::parseState(data); }
    }

    // Conversational Awareness
    namespace ConversationalAwareness
    {
        using Type = BasicControlCommand<0x28>;
        static const QByteArray ENABLED = Type::ENABLED;
        static const QByteArray DISABLED = Type::DISABLED;
        static const QByteArray HEADER = Type::HEADER;
        static const QByteArray DATA_HEADER = QByteArray::fromHex("040004004B00020001");
        inline std::optional<bool> parseState(const QByteArray &data) { return Type::parseState(data); }
    }

    // Hearing Assist
    namespace HearingAssist
    {
        using Type = BasicControlCommand<0x33>;
        static const QByteArray ENABLED = Type::ENABLED;
        static const QByteArray DISABLED = Type::DISABLED;
        static const QByteArray HEADER = Type::HEADER;
        inline std::optional<bool> parseState(const QByteArray &data) { return Type::parseState(data); }
    }

    // Hearing Aid
    namespace HearingAid
    {
        static const QByteArray HEADER = ControlCommand::HEADER + static_cast<char>(0x2C);
        static const QByteArray ENABLED = ControlCommand::createCommand(0x2C, 0x01, 0x01);
        static const QByteArray DISABLED = ControlCommand::createCommand(0x2C, 0x02, 0x02);

        inline std::optional<bool> parseState(const QByteArray &data)
        {
            if (!data.startsWith(HEADER) || data.size() < HEADER.size() + 2)
                return std::nullopt;

            QByteArray value = data.mid(HEADER.size(), 2);
            if (value.size() != 2)
                return std::nullopt;

            char b1 = value.at(0);
            char b2 = value.at(1);

            if (b1 == 0x01 && b2 == 0x01)
                return true;
            if (b1 == 0x02 || b2 == 0x02)
                return false;

            return std::nullopt;
        }
    }

    // Allow Off Option
    namespace AllowOffOption
    {
        using Type = BasicControlCommand<0x34>;
        static const QByteArray ENABLED = Type::ENABLED;
        static const QByteArray DISABLED = Type::DISABLED;
        static const QByteArray HEADER = Type::HEADER;
        inline std::optional<bool> parseState(const QByteArray &data) { return Type::parseState(data); }
    }

    // Connection Packets
    namespace Connection
    {
        static const QByteArray HANDSHAKE = QByteArray::fromHex("00000400010002000000000000000000");
        static const QByteArray SET_SPECIFIC_FEATURES = QByteArray::fromHex("040004004d00d700000000000000");
        static const QByteArray REQUEST_NOTIFICATIONS = QByteArray::fromHex("040004000f00ffffffffff");
        static const QByteArray AIRPODS_DISCONNECTED = QByteArray::fromHex("00010000");
    }

    // Phone Communication Packets
    namespace Phone
    {
        static const QByteArray NOTIFICATION = QByteArray::fromHex("00040001");
        static const QByteArray CONNECTED = QByteArray::fromHex("00010001");
        static const QByteArray DISCONNECTED = QByteArray::fromHex("00010000");
        static const QByteArray STATUS_REQUEST = QByteArray::fromHex("00020003");
        static const QByteArray DISCONNECT_REQUEST = QByteArray::fromHex("00020000");
    }

    // Adaptive Noise Packets
    namespace AdaptiveNoise
    {
        const QByteArray HEADER = QByteArray::fromHex("0400040009002E");

        inline QByteArray getPacket(int level)
        {
            return HEADER + static_cast<char>(level) + QByteArray::fromHex("000000");
        }
    }

    namespace Rename
    {
        static QByteArray getPacket(const QString &newName)
        {
            QByteArray nameBytes = newName.toUtf8();                   // Convert name to UTF-8
            quint8 size = static_cast<char>(nameBytes.size());         // Name length (1 byte)
            QByteArray packet = QByteArray::fromHex("040004001A0001"); // Header
            packet.append(size);                                       // Append size byte
            packet.append('\0');                                       // Append null byte
            packet.append(nameBytes);                                  // Append name bytes
            return packet;
        }
    }

    namespace MagicPairing {
        static const QByteArray REQUEST_MAGIC_CLOUD_KEYS = QByteArray::fromHex("0400040030000500");
        static const QByteArray MAGIC_CLOUD_KEYS_HEADER = QByteArray::fromHex("04000400310002");

        struct MagicCloudKeys {
            QByteArray magicAccIRK;      // 16 bytes
            QByteArray magicAccEncKey;    // 16 bytes
        };

        inline MagicCloudKeys parseMagicCloudKeysPacket(const QByteArray &data)
        {
            MagicCloudKeys keys;

            if (data.size() < 47 || !data.startsWith(MAGIC_CLOUD_KEYS_HEADER))
            {
                return keys;
            }

            int index = MAGIC_CLOUD_KEYS_HEADER.size();

            // First TLV block (MagicAccIRK)
            if (static_cast<quint8>(data.at(index)) != 0x01)
                return keys;
            index += 1;

            quint16 len1 = (static_cast<quint8>(data.at(index)) << 8) | static_cast<quint8>(data.at(index + 1));
            if (len1 != 16)
                return keys;
            index += 3; // Skip length (2 bytes) and reserved byte (1 byte)

            keys.magicAccIRK = data.mid(index, 16);
            index += 16;

            // Second TLV block (MagicAccEncKey)
            if (static_cast<quint8>(data.at(index)) != 0x04)
                return keys;
            index += 1;

            quint16 len2 = (static_cast<quint8>(data.at(index)) << 8) | static_cast<quint8>(data.at(index + 1));
            if (len2 != 16)
                return keys;
            index += 3; // Skip length (2 bytes) and reserved byte (1 byte)

            keys.magicAccEncKey = data.mid(index, 16);

            return keys;
        }
    }

    // Parsing Headers
    namespace Parse
    {
        static const QByteArray EAR_DETECTION = QByteArray::fromHex("040004000600");
        static const QByteArray BATTERY_STATUS = QByteArray::fromHex("040004000400");
        static const QByteArray METADATA = QByteArray::fromHex("040004001d");
        static const QByteArray HANDSHAKE_ACK = QByteArray::fromHex("01000400");
        static const QByteArray FEATURES_ACK = QByteArray::fromHex("040004002b00"); // Note: Only tested with airpods pro 2
    }

    // Ownership Control Command (0x06) - uses 0x01 for own, 0x00 for relinquish
    namespace OwnsConnection
    {
        static const QByteArray HEADER = ControlCommand::HEADER + static_cast<char>(0x06);
        static const QByteArray OWN = ControlCommand::createCommand(0x06, 0x01);
        static const QByteArray RELINQUISH = ControlCommand::createCommand(0x06, 0x00);

        inline std::optional<bool> parseState(const QByteArray &data)
        {
            if (data.size() < 8 || !data.startsWith(HEADER))
                return std::nullopt;

            const quint8 val = static_cast<quint8>(data.at(7));
            if (val == 0x01)
                return true;
            if (val == 0x00)
                return false;
            return std::nullopt;
        }
    }

    // Apple Smart Routing (TiPi) protocol
    namespace SmartRouting
    {
        static const QByteArray CONNECTED_DEVICES_HEADER = QByteArray::fromHex("040004002E00");
        static const QByteArray AUDIO_SOURCE_HEADER = QByteArray::fromHex("040004000E00");
        static const QByteArray SMART_ROUTING_SEND_HEADER = QByteArray::fromHex("040004001000");
        static const QByteArray SMART_ROUTING_RESP_HEADER = QByteArray::fromHex("040004001100");

        enum class AudioSourceType : quint8
        {
            None = 0x00,
            Call = 0x01,
            Media = 0x02
        };

        struct AudioSource
        {
            QString mac;
            AudioSourceType type = AudioSourceType::None;
        };

        struct ConnectedDevice
        {
            static constexpr quint8 ACTIVE_AUDIO_PROFILE_FLAG = 0x07;

            QString mac;
            quint8 info1 = 0;
            quint8 info2 = 0;
            QString type;

            bool isActiveAudioHost() const { return info2 == ACTIVE_AUDIO_PROFILE_FLAG; }
        };

        struct SmartRoutingResponse
        {
            QString senderMac;
            QString deviceType;
            bool setOwnershipToFalse = false;
            bool reasonReverseTapped = false;
            bool showNearbyUI = false;
            QString rawPayload;
        };

        inline bool isValidMac(const QString &mac)
        {
            static const QRegularExpression re("^([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}$");
            return mac.size() == 17 && re.match(mac).hasMatch();
        }

        inline QByteArray macToReversedBytes(const QString &mac)
        {
            if (!isValidMac(mac))
                return QByteArray();

            const QStringList parts = mac.split(':');
            QByteArray bytes(6, 0);
            for (int i = 0; i < 6; ++i)
            {
                bool ok = false;
                const quint8 val = static_cast<quint8>(parts.at(5 - i).toUInt(&ok, 16));
                if (!ok)
                    return QByteArray();
                bytes[i] = static_cast<char>(val);
            }
            return bytes;
        }

        inline QString bytesToMac(const QByteArray &bytes, bool reversed = false)
        {
            if (bytes.size() < 6)
                return QString();

            QStringList octets;
            octets.reserve(6);
            for (int i = 0; i < 6; ++i)
            {
                const int idx = reversed ? (5 - i) : i;
                const quint8 b = static_cast<quint8>(bytes.at(idx));
                octets.append(QString("%1").arg(b, 2, 16, QChar('0')).toUpper());
            }
            return octets.join(':');
        }

        inline QByteArray opackString(const QByteArray &str)
        {
            if (str.size() > 31)
                return QByteArray();

            QByteArray out;
            out.reserve(1 + str.size());
            out.append(static_cast<char>(0x40 + str.size()));
            out.append(str);
            return out;
        }

        inline QByteArray wrapPacket(const QString &targetMac, const QByteArray &opackPayload)
        {
            const QByteArray reversedMac = macToReversedBytes(targetMac);
            if (reversedMac.size() != 6 || opackPayload.isEmpty())
                return QByteArray();

            const quint16 len = static_cast<quint16>(opackPayload.size());
            QByteArray packet = SMART_ROUTING_SEND_HEADER;
            packet.reserve(SMART_ROUTING_SEND_HEADER.size() + 6 + 2 + opackPayload.size());
            packet.append(reversedMac);
            packet.append(static_cast<char>(len & 0xFF));
            packet.append(static_cast<char>((len >> 8) & 0xFF));
            packet.append(opackPayload);
            return packet;
        }

        inline QByteArray createMediaInformationNewDevicePacket(const QString &selfMac, const QString &targetMac)
        {
            if (!isValidMac(selfMac) || !isValidMac(targetMac))
                return QByteArray();

            const QByteArray selfMacUpper = selfMac.toUpper().toUtf8();
            QByteArray payload;
            payload.append(QByteArray::fromHex("01E5"));
            payload.append(opackString("playingApp"));
            payload.append(opackString("NA"));
            payload.append(opackString("hostStreamingState"));
            payload.append(opackString("NO"));
            payload.append(opackString("btAddress"));
            payload.append(opackString(selfMacUpper));
            payload.append(opackString("btName"));
            payload.append(opackString("Mac"));
            payload.append(opackString("otherDeviceAudioCategory"));
            payload.append(QByteArray::fromHex("3064"));
            return wrapPacket(targetMac, payload);
        }

        inline QByteArray createAddTiPiDevicePacket(const QString &selfMac, const QString &targetMac)
        {
            if (!isValidMac(selfMac) || !isValidMac(targetMac))
                return QByteArray();

            const QByteArray selfMacUpper = selfMac.toUpper().toUtf8();
            QByteArray payload;
            payload.append(QByteArray::fromHex("01E5"));
            payload.append(opackString("idleTime"));
            payload.append(static_cast<char>(0x08));
            payload.append(opackString("newTipi"));
            payload.append(static_cast<char>(0x01));
            payload.append(opackString("btAddress"));
            payload.append(opackString(selfMacUpper));
            payload.append(opackString("btName"));
            payload.append(opackString("Mac"));
            payload.append(opackString("nearbyAudioScore"));
            payload.append(static_cast<char>(0x0E));
            return wrapPacket(targetMac, payload);
        }

        inline QByteArray createMediaInformationPacket(const QString &selfMac, const QString &targetMac, bool streamingState = true)
        {
            if (!isValidMac(selfMac) || !isValidMac(targetMac))
                return QByteArray();

            const QByteArray selfMacUpper = selfMac.toUpper().toUtf8();
            QByteArray payload;
            payload.append(QByteArray::fromHex("01E5"));
            payload.append(opackString("PlayingApp"));
            payload.append(opackString("com.google.ios.youtube"));
            payload.append(opackString("HostStreamingState"));
            payload.append(opackString(streamingState ? "YES" : "NO"));
            payload.append(opackString("btAddress"));
            payload.append(opackString(selfMacUpper));
            payload.append(opackString("btName"));
            payload.append(opackString("Mac"));
            payload.append(opackString("otherDeviceAudioCategory"));
            payload.append(QByteArray::fromHex("312D01"));
            return wrapPacket(targetMac, payload);
        }

        inline QByteArray createSmartRoutingShowUIPacket(const QString &targetMac)
        {
            if (!isValidMac(targetMac))
                return QByteArray();

            QByteArray payload;
            payload.append(QByteArray::fromHex("01E6"));
            payload.append(opackString("SmartRoutingKeyShowNearbyUI"));
            payload.append(static_cast<char>(0x01));
            payload.append(opackString("localscore"));
            payload.append(QByteArray::fromHex("312D01"));
            payload.append(opackString("reason"));
            payload.append(opackString("hijackv2"));
            payload.append(opackString("audioRoutingScore"));
            payload.append(static_cast<char>(0xA2));
            payload.append(opackString("audioRoutingSetOwnershipToFalse"));
            payload.append(static_cast<char>(0x01));
            payload.append(opackString("remotescore"));
            payload.append(static_cast<char>(0xA2));
            return wrapPacket(targetMac, payload);
        }

        inline QByteArray createHijackRequestPacket(const QString &targetMac)
        {
            if (!isValidMac(targetMac))
                return QByteArray();

            QByteArray payload;
            payload.append(QByteArray::fromHex("01E5"));
            payload.append(opackString("localscore"));
            payload.append(QByteArray::fromHex("3064"));
            payload.append(opackString("reason"));
            payload.append(opackString("Hijackv2"));
            payload.append(opackString("audioRoutingScore"));
            payload.append(QByteArray::fromHex("312D01"));
            payload.append(opackString("audioRoutingSetOwnershipToFalse"));
            payload.append(static_cast<char>(0x01));
            payload.append(opackString("remotescore"));
            payload.append(static_cast<char>(0xA5));
            return wrapPacket(targetMac, payload);
        }

        inline QByteArray createHijackReversedPacket(const QString &targetMac)
        {
            if (!isValidMac(targetMac))
                return QByteArray();

            QByteArray payload;
            payload.append(QByteArray::fromHex("01E3"));
            payload.append(opackString("audioRoutingSetOwnershipToFalse"));
            payload.append(static_cast<char>(0x01));
            payload.append(opackString("audioRoutingShowReverseUI"));
            payload.append(static_cast<char>(0x01));
            payload.append(opackString("reason"));
            payload.append(opackString("ReverseBannerTapped"));
            return wrapPacket(targetMac, payload);
        }

        inline QList<ConnectedDevice> parseConnectedDevices(const QByteArray &data)
        {
            QList<ConnectedDevice> devices;
            if (data.size() < 9 || !data.startsWith(CONNECTED_DEVICES_HEADER))
                return devices;

            const quint8 count = static_cast<quint8>(data.at(8));
            int offset = 9;
            for (quint8 i = 0; i < count; ++i)
            {
                if (offset + 8 > data.size())
                    break;

                ConnectedDevice dev;
                dev.mac = bytesToMac(data.mid(offset, 6), false);
                dev.info1 = static_cast<quint8>(data.at(offset + 6));
                dev.info2 = static_cast<quint8>(data.at(offset + 7));
                devices.append(dev);
                offset += 8;
            }
            return devices;
        }

        inline std::optional<AudioSource> parseAudioSource(const QByteArray &data)
        {
            if (data.size() < 13 || !data.startsWith(AUDIO_SOURCE_HEADER))
                return std::nullopt;

            AudioSource source;
            source.mac = bytesToMac(data.mid(6, 6), true);
            const quint8 typeByte = static_cast<quint8>(data.at(12));
            switch (typeByte)
            {
            case 0x01:
                source.type = AudioSourceType::Call;
                break;
            case 0x02:
                source.type = AudioSourceType::Media;
                break;
            case 0x00:
            default:
                source.type = AudioSourceType::None;
                break;
            }
            return source;
        }

        inline std::optional<SmartRoutingResponse> parseSmartRoutingResponse(const QByteArray &data)
        {
            if (data.size() < 12 || !data.startsWith(SMART_ROUTING_RESP_HEADER))
                return std::nullopt;

            SmartRoutingResponse resp;
            resp.senderMac = bytesToMac(data.mid(6, 6), true);
            resp.rawPayload = QString::fromLatin1(data.mid(12));

            if (resp.rawPayload.contains(QStringLiteral("iPhone")))
                resp.deviceType = QStringLiteral("iPhone");
            else if (resp.rawPayload.contains(QStringLiteral("iPad")))
                resp.deviceType = QStringLiteral("iPad");
            else if (resp.rawPayload.contains(QStringLiteral("Mac")))
                resp.deviceType = QStringLiteral("Mac");
            else if (resp.rawPayload.contains(QStringLiteral("Android")))
                resp.deviceType = QStringLiteral("Android");
            else if (resp.rawPayload.contains(QStringLiteral("Linux")))
                resp.deviceType = QStringLiteral("Linux");

            resp.setOwnershipToFalse = resp.rawPayload.contains(QStringLiteral("SetOwnershipToFalse"));
            resp.reasonReverseTapped = resp.rawPayload.contains(QStringLiteral("ReverseBannerTapped"));
            resp.showNearbyUI = resp.rawPayload.contains(QStringLiteral("ShowNearbyUI"));
            return resp;
        }
    }
}

#endif // AIRPODS_PACKETS_H
