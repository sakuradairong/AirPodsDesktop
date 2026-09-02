#include <array>
#include <cstdint>
#include <vector>

#include <QtTest>

#include "Source/Core/Aap/AapPackets.h"
#include "Source/Core/Aap/AapNotificationParser.h"

class AapDomainTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void HandshakePacketMatchesLibrePods();
    void SetSpecificFeaturesIsFourteenBytes();
    void RequestNotificationsMatchesLinuxVariant();
    void BuildsAllListeningModePackets();
    void ParsesInboundListeningModes();
    void ParsesConversationalAwarenessStates();
    void RejectsWrongControlIdentifier();
    void DistinguishesIdentifierFromValueByte();
    void RejectsTruncatedControlPackets();
    void RejectsUnknownListeningModeValues();
    void RejectsOversizedControlPackets();
    void ParsesBatteryNotifications12And17Bytes();
    void ParsesEarDetectionPacket();
    void ParsesEarDetectionStatusBytes();
    void RejectsMalformedEarDetectionPackets();
    void RejectsBatteryLevelAbove100();
    void DropsDisconnectedBatteryComponents();
    void RenameDoesNotSplitUtf8Codepoint();
};

void AapDomainTests::HandshakePacketMatchesLibrePods()
{
    const auto &handshake = Core::Aap::Packets::Connection::kHandshake;
    QCOMPARE(handshake.size(), 16U);
    QCOMPARE(static_cast<int>(handshake[4]), 0x01);
    QCOMPARE(static_cast<int>(handshake[6]), 0x02);
}

void AapDomainTests::SetSpecificFeaturesIsFourteenBytes()
{
    const auto &packet = Core::Aap::Packets::Connection::kSetSpecificFeatures;
    QCOMPARE(packet.size(), 14U);
    QCOMPARE(static_cast<int>(packet[4]), 0x4D);
    QCOMPARE(static_cast<int>(packet[6]), 0xD7);
}

void AapDomainTests::RequestNotificationsMatchesLinuxVariant()
{
    const auto &packet = Core::Aap::Packets::Connection::kRequestNotifications;
    QCOMPARE(packet.size(), 11U);
    QCOMPARE(static_cast<int>(packet[4]), 0x0F);
}

void AapDomainTests::BuildsAllListeningModePackets()
{
    const std::array<std::pair<Core::Aap::ListeningMode, uint8_t>, 4> expectations{{
        {Core::Aap::ListeningMode::Off, 0x01},
        {Core::Aap::ListeningMode::NoiseCancellation, 0x02},
        {Core::Aap::ListeningMode::Transparency, 0x03},
        {Core::Aap::ListeningMode::Adaptive, 0x04},
    }};

    for (const auto &[mode, value] : expectations) {
        const auto packet = Core::Aap::Packets::NoiseControl::ForMode(mode);
        QCOMPARE(packet.size(), 11U);
        QCOMPARE(static_cast<int>(packet[6]), 0x0D);
        QCOMPARE(static_cast<int>(packet[7]), static_cast<int>(value));
    }
}

void AapDomainTests::ParsesInboundListeningModes()
{
    for (uint8_t value = 1; value <= 4; ++value) {
        const auto packet = Core::Aap::Packets::CreateControlCommand(0x0D, value);
        const auto notification = Core::Aap::NotificationParser::Parse(packet);
        QVERIFY(notification.has_value());
        QCOMPARE(notification->kind, Core::Aap::NotificationKind::ListeningModeChanged);
        QVERIFY(notification->listeningMode.has_value());
        QCOMPARE(
            static_cast<int>(*notification->listeningMode),
            static_cast<int>(value - 1));
    }
}

void AapDomainTests::ParsesConversationalAwarenessStates()
{
    const auto enabled = Core::Aap::Packets::ConversationalAwareness::Enabled();
    const auto disabled = Core::Aap::Packets::ConversationalAwareness::Disabled();

    const auto enabledNotification = Core::Aap::NotificationParser::Parse(enabled);
    QVERIFY(enabledNotification.has_value());
    QCOMPARE(*enabledNotification->conversationalAwareness, true);

    const auto disabledNotification = Core::Aap::NotificationParser::Parse(disabled);
    QVERIFY(disabledNotification.has_value());
    QCOMPARE(*disabledNotification->conversationalAwareness, false);
}

void AapDomainTests::RejectsWrongControlIdentifier()
{
    const auto packet = Core::Aap::Packets::CreateControlCommand(0x0E, 0x02);
    QVERIFY(!Core::Aap::Packets::NoiseControl::ParseMode(packet).has_value());
    QVERIFY(!Core::Aap::Packets::ConversationalAwareness::ParseState(packet).has_value());
}

void AapDomainTests::DistinguishesIdentifierFromValueByte()
{
    auto packet = Core::Aap::Packets::CreateControlCommand(0x0D, 0x02);
    packet[6] = 0x02;
    packet[7] = 0x0D;
    QVERIFY(!Core::Aap::Packets::NoiseControl::ParseMode(packet).has_value());
}

void AapDomainTests::RejectsTruncatedControlPackets()
{
    const auto packet = Core::Aap::Packets::CreateControlCommand(0x0D, 0x02);
    QVERIFY(!Core::Aap::Packets::NoiseControl::ParseMode(
                   std::span<const uint8_t>{packet.data(), packet.size() - 2})
                   .has_value());
}

void AapDomainTests::RejectsUnknownListeningModeValues()
{
    const auto packet = Core::Aap::Packets::CreateControlCommand(0x0D, 0x09);
    QVERIFY(!Core::Aap::Packets::NoiseControl::ParseMode(packet).has_value());
}

void AapDomainTests::RejectsOversizedControlPackets()
{
    auto packet = Core::Aap::Packets::CreateControlCommand(0x0D, 0x02);
    packet.push_back(0x00);
    QVERIFY(!Core::Aap::Packets::NoiseControl::ParseMode(packet).has_value());
    QVERIFY(!Core::Aap::NotificationParser::Parse(packet).has_value());
}

void AapDomainTests::ParsesBatteryNotifications12And17Bytes()
{
    std::vector<uint8_t> packet12 = {0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x01,
                                     0x04, 0x01, 0x55, 0x02, 0x01};
    const auto notification12 = Core::Aap::NotificationParser::Parse(packet12);
    QVERIFY(notification12.has_value());
    QCOMPARE(notification12->batteries.size(), 1);

    std::vector<uint8_t> packet17 = {0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x02,
                                     0x04, 0x01, 0x55, 0x02, 0x01,
                                     0x02, 0x01, 0x44, 0x02, 0x01};
    const auto notification17 = Core::Aap::NotificationParser::Parse(packet17);
    QVERIFY(notification17.has_value());
    QCOMPARE(notification17->batteries.size(), 2);

    std::vector<uint8_t> packet22 = {0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x03,
                                     0x04, 0x01, 0x55, 0x02, 0x01,
                                     0x02, 0x01, 0x44, 0x02, 0x01,
                                     0x08, 0x01, 0x33, 0x02, 0x01};
    const auto notification22 = Core::Aap::NotificationParser::Parse(packet22);
    QVERIFY(notification22.has_value());
    QCOMPARE(notification22->batteries.size(), 3);
}

void AapDomainTests::ParsesEarDetectionPacket()
{
    std::vector<uint8_t> packet = {0x04, 0x00, 0x04, 0x00, 0x06, 0x00, 0x01, 0x02};
    const auto notification = Core::Aap::NotificationParser::Parse(packet);
    QVERIFY(notification.has_value());
    QCOMPARE(notification->kind, Core::Aap::NotificationKind::EarDetection);
}

void AapDomainTests::RenameDoesNotSplitUtf8Codepoint()
{
    const std::array<char, 9> utf8Name = {'\xe6', '\x97', '\xa5', '\xe6', '\x9c', '\xac', '\xe8', '\xaa', '\x9e'};
    const std::string name = std::string(utf8Name.begin(), utf8Name.end()) + std::string(40, 'x');
    const auto packet = Core::Aap::Packets::Rename::ForName(name);
    QCOMPARE(static_cast<int>(packet[7]), 32);
    QCOMPARE(packet.size(), 7U + 2U + 32U);
}

void AapDomainTests::ParsesEarDetectionStatusBytes()
{
    std::vector<uint8_t> bothInEar = {0x04, 0x00, 0x04, 0x00, 0x06, 0x00, 0x00, 0x00};
    const auto inEar = Core::Aap::NotificationParser::Parse(bothInEar);
    QVERIFY(inEar.has_value());
    QVERIFY(inEar->earDetection.has_value());
    QCOMPARE(inEar->earDetection->primary, Core::Aap::EarDetectionStatus::InEar);
    QCOMPARE(inEar->earDetection->secondary, Core::Aap::EarDetectionStatus::InEar);

    std::vector<uint8_t> mixed = {0x04, 0x00, 0x04, 0x00, 0x06, 0x00, 0x01, 0x02};
    const auto split = Core::Aap::NotificationParser::Parse(mixed);
    QVERIFY(split.has_value());
    QCOMPARE(split->earDetection->primary, Core::Aap::EarDetectionStatus::OutOfEar);
    QCOMPARE(split->earDetection->secondary, Core::Aap::EarDetectionStatus::InCase);
}

void AapDomainTests::RejectsMalformedEarDetectionPackets()
{
    std::vector<uint8_t> unknownStatus = {0x04, 0x00, 0x04, 0x00, 0x06, 0x00, 0x03, 0x00};
    QVERIFY(!Core::Aap::NotificationParser::Parse(unknownStatus).has_value());

    std::vector<uint8_t> truncated = {0x04, 0x00, 0x04, 0x00, 0x06, 0x00, 0x00};
    QVERIFY(!Core::Aap::NotificationParser::Parse(truncated).has_value());

    std::vector<uint8_t> overlong = {0x04, 0x00, 0x04, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00};
    QVERIFY(!Core::Aap::NotificationParser::Parse(overlong).has_value());
}

void AapDomainTests::RejectsBatteryLevelAbove100()
{
    std::vector<uint8_t> packet = {0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x01,
                                   0x04, 0x01, 0x65, 0x02, 0x01};
    QVERIFY(!Core::Aap::NotificationParser::Parse(packet).has_value());
}

void AapDomainTests::DropsDisconnectedBatteryComponents()
{
    std::vector<uint8_t> packet = {0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x01,
                                   0x04, 0x01, 0x55, 0x04, 0x01};
    const auto notification = Core::Aap::NotificationParser::Parse(packet);
    QVERIFY(notification.has_value());
    QCOMPARE(notification->kind, Core::Aap::NotificationKind::BatteryStatus);
    QVERIFY(notification->batteries.empty());
}

QTEST_GUILESS_MAIN(AapDomainTests)

#include "AapDomainTests.moc"
