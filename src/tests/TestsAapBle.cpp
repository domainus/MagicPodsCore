// MagicPodsCore: https://github.com/steam3d/MagicPodsCore
// Copyright: 2020-2025 Aleksandr Maslov <https://magicpods.app> & Andrei Litvintsev <a.a.litvintsev@gmail.com>
// License: GPL-3.0

#include "TestsAapBle.h"
#include "device/capabilities/aap/AppAnimationCapability.h"
#include "device/capabilities/aap/AapAutoSwitchCapability.h"
#include "device/capabilities/aap/AutoSwitchPolicy.h"
#include "device/capabilities/aap/AapHighResolutionMicrophoneCapability.h"
#include "device/capabilities/aap/AapCustomEqCapability.h"
#include "device/capabilities/aap/AapStemControlCapability.h"
#include "sdk/aap/enums/AapModelIds.h"
#include "sdk/aap/setters/AapSetCustomEq.h"
#include "sdk/aap/setters/AapSetAncOffMode.h"
#include "sdk/aap/setters/AapSetDigitalCrown.h"
#include "sdk/aap/setters/AapSetHearingProtection.h"
#include "sdk/aap/setters/AapSetOptimizedCharge.h"
#include "sdk/aap/setters/AapSetSleepDetection.h"
#include "sdk/aap/setters/AapSetMicrophoneOff.h"
#include "sdk/aap/setters/AapSetMicrophoneOn.h"
#include "sdk/aap/setters/AapSetPressAndHoldAirPodMode.h"
#include "sdk/aap/setters/AapSetPressAndHoldAirPodModeAnc.h"
#include "sdk/aap/setters/AapSetStemControl.h"
#include "sdk/aap/watchers/AapCustomEqWatcher.h"
#include "sdk/aap/watchers/AapHearingProtectionStrengthWatcher.h"
#include "sdk/aap/watchers/AapHearingProtectionWatcher.h"
#include "sdk/aap/watchers/AapMicrophoneWatcher.h"
#include "sdk/aap/watchers/AapOptimizedChargeWatcher.h"
#include "sdk/aap/watchers/AapPressAndHoldAirPodModeWatcher.h"
#include "sdk/aap/watchers/AapSleepDetectionWatcher.h"
#include "sdk/aap/watchers/AapStemControlStateWatcher.h"
#include "StringUtils.h"
#include "Logger.h"
#include <cstring>
#include <optional>
#include <string>

using namespace MagicPodsCore;

TestsAapBle::TestsAapBle()
{
    std::string enc = "";

    Test("TestAirPodsMaxInEar_utp_22", TestAirPodsMaxInEar_utp_22());
    Test("TestAirPodsMaxPopupAnimation", TestAirPodsMaxPopupAnimation());
    Test("TestAirPods2_utp_53", TestAirPods2_utp_53());
    Test("TestAirPods2_utp_33", TestAirPods2_utp_33());
    Test("TestBeatsSolo4", TestBeatsSolo4());
    Test("TestBeatsSoloBuds", TestBeatsSoloBuds());
    Test("TestPowerBeatsPro2", TestPowerBeatsPro2());
    Test("TestBeatsStudioBudsPlus", TestBeatsStudioBudsPlus());
    Test("TestBeatsStudioPro", TestBeatsStudioPro());
    Test("TestPowerBeatsPro", TestPowerBeatsPro());
    Test("TestPowerBeats4", TestPowerBeats4());
    Test("TestPrivateAirPods2_1", TestPrivateAirPods2_1(enc));
    Test("TestPrivateAirPods2_2", TestPrivateAirPods2_2(enc));
    Test("TestPrivateAirPods2_3", TestPrivateAirPods2_3(enc));
    Test("TestPrivateAirPods2_4", TestPrivateAirPods2_4(enc));
    Test("TestPrivateAirPods2_5", TestPrivateAirPods2_5(enc));
    Test("TestPrivateAirPods2_6", TestPrivateAirPods2_6(enc));
    Test("TestPrivateAirPods2_7", TestPrivateAirPods2_7(enc));
    Test("TestPrivateAirPods2_8", TestPrivateAirPods2_8(enc));
    Test("TestMicrophoneWatcherDemux", TestMicrophoneWatcherDemux());
    Test("TestMicrophoneWatcherRejectsTruncatedFrame", TestMicrophoneWatcherRejectsTruncatedFrame());
    Test("TestMicrophoneStreamRequests", TestMicrophoneStreamRequests());
    Test("TestHighResolutionMicrophoneSupport", TestHighResolutionMicrophoneSupport());
    Test("TestCustomEqPacket", TestCustomEqPacket());    
    Test("TestHearingProtectionPackets", TestHearingProtectionPackets());
    Test("TestHearingProtectionWatcher", TestHearingProtectionWatcher());
    Test("TestHearingProtectionStrengthWatcher", TestHearingProtectionStrengthWatcher());
    Test("TestOptimizedChargePackets", TestOptimizedChargePackets());
    Test("TestSleepDetectionPackets", TestSleepDetectionPackets());
    Test("TestAncOffModePackets", TestAncOffModePackets());
    Test("TestDigitalCrownPackets", TestDigitalCrownPackets());
    Test("TestPressAndHoldAirPodMode", TestPressAndHoldAirPodMode());
    Test("TestPressAndHoldAirPodModeWatcher", TestPressAndHoldAirPodModeWatcher());
    Test("TestPressAndHoldAirPodModeAnc", TestPressAndHoldAirPodModeAnc());
    Test("TestStemControlPackets", TestStemControlPackets());
    Test("TestBleInEarDetection", TestBleInEarDetection());
    Test("TestAutoSwitchStreamFilter", TestAutoSwitchStreamFilter());
    Test("TestAutoSwitchStateMachine", TestAutoSwitchStateMachine());
    Test("TestAutoSwitchTipiPackets", TestAutoSwitchTipiPackets());
    Test("TestAutoSwitchIntentAndPolicy", TestAutoSwitchIntentAndPolicy());
    Test("TestAutoSwitchPeerSyncPacket", TestAutoSwitchPeerSyncPacket());
}

bool TestsAapBle::TestMicrophoneWatcherDemux()
{
    std::vector<unsigned char> packet(22, 0);
    packet[0] = 0x04;
    packet[2] = 0x04;
    packet[4] = 0x58;
    packet[6] = 0x01;
    packet.insert(packet.end(), {0x01, 0x02, 0x03, 0x04, 0x03, 0xAA, 0xBB, 0xCC});
    packet.insert(packet.end(), {0x05, 0x06, 0x07, 0x08, 0x02, 0xDD, 0xEE});

    AapMicrophoneWatcher watcher{};
    AapMicrophoneWatcher::AudioFrames receivedFrames{};
    size_t eventCount = 0;
    const size_t eventId = watcher.GetEvent().Subscribe(
        [&receivedFrames, &eventCount](size_t, const AapMicrophoneWatcher::AudioFrames& frames)
        {
            receivedFrames = frames;
            ++eventCount;
        });

    watcher.ProcessResponse(packet);
    watcher.ProcessResponse(std::vector<unsigned char>{0x04, 0x00});
    watcher.GetEvent().Unsubscribe(eventId);

    return eventCount == 1 &&
           receivedFrames == AapMicrophoneWatcher::AudioFrames{
               {0xAA, 0xBB, 0xCC},
               {0xDD, 0xEE}
           };
}

bool TestsAapBle::TestMicrophoneWatcherRejectsTruncatedFrame()
{
    std::vector<unsigned char> packet(22, 0);
    packet[0] = 0x04;
    packet[2] = 0x04;
    packet[4] = 0x58;
    packet[6] = 0x01;
    packet.insert(packet.end(), {0x01, 0x02, 0x03, 0x04, 0x04, 0xAA, 0xBB});

    AapMicrophoneWatcher watcher{};
    size_t eventCount = 0;
    const size_t eventId = watcher.GetEvent().Subscribe(
        [&eventCount](size_t, const AapMicrophoneWatcher::AudioFrames&)
        {
            ++eventCount;
        });

    watcher.ProcessResponse(packet);
    watcher.GetEvent().Unsubscribe(eventId);

    return AapMicrophoneWatcher::IsAudioPacket(packet) && eventCount == 0;
}

bool TestsAapBle::TestMicrophoneStreamRequests()
{
    const std::vector<unsigned char> expectedStart{
        0x04, 0x00, 0x04, 0x00, 0x58, 0x00, 0x00, 0x00, 0x09, 0x00,
        0x00, 0x01, 0x82, 0x00, 0x00, 0x00, 0x04, 0x96, 0x00
    };
    const std::vector<unsigned char> expectedStop{
        0x04, 0x00, 0x04, 0x00, 0x58, 0x00, 0x00, 0x00, 0x02, 0x00, 0x03, 0x01
    };

    return AapSetMicrophoneOn{}.Request() == expectedStart &&
           AapSetMicrophoneOff{}.Request() == expectedStop;
}

bool TestsAapBle::TestHighResolutionMicrophoneSupport()
{
    return AapHighResolutionMicrophoneCapability::IsSupported(
               static_cast<unsigned short>(AapModelIds::airpods5)) &&
           !AapHighResolutionMicrophoneCapability::IsSupported(
               static_cast<unsigned short>(AapModelIds::beatssolo4));
}

bool TestsAapBle::TestCustomEqPacket()
{
    const AapCustomEq expected{
        AapCustomEqState::Enabled,
        25,
        50,
        75
    };
    const std::vector<unsigned char> expectedPacket{
        0x04, 0x00, 0x04, 0x00, 0x63, 0x00,
        0x05, 0x00, 0x01, 0x02, 0x19, 0x32, 0x4b
    };

    AapCustomEqWatcher watcher{};
    AapCustomEq received{};
    size_t eventCount = 0;
    const size_t eventId = watcher.GetEvent().Subscribe(
        [&received, &eventCount](size_t, AapCustomEq customEq)
        {
            received = customEq;
            ++eventCount;
        });

    watcher.ProcessResponse(expectedPacket);
    watcher.ProcessResponse(std::vector<unsigned char>{0x04, 0x00, 0x04, 0x00, 0x63});
    watcher.GetEvent().Unsubscribe(eventId);

    return AapSetCustomEq(expected).Request() == expectedPacket &&
           eventCount == 1 &&
           received.AreStatesEqual(expected);
}

bool TestsAapBle::TestHearingProtectionPackets()
{
    const std::vector<unsigned char> expectedEnabled{
        0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x37, 0x01, 0x00, 0x00, 0x00
    };
    const std::vector<unsigned char> expectedDisabled{
        0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x37, 0x02, 0x00, 0x00, 0x00
    };

    return AapSetHearingProtection(AapHearingProtectionMode::On).Request() == expectedEnabled &&
           AapSetHearingProtection(AapHearingProtectionMode::Off).Request() == expectedDisabled;
}

bool TestsAapBle::TestHearingProtectionWatcher()
{
    AapHearingProtectionWatcher protectionWatcher{};
    std::vector<AapHearingProtectionMode> receivedModes{};
    const size_t modeEventId = protectionWatcher.GetEvent().Subscribe(
        [&receivedModes](size_t, AapHearingProtectionMode mode)
        {
            receivedModes.push_back(mode);
        });

    protectionWatcher.ProcessResponse(
        {0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x37, 0x00, 0x00, 0x00, 0x00});
    protectionWatcher.ProcessResponse(
        {0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x37, 0x01, 0x00, 0x00, 0x00});
    protectionWatcher.ProcessResponse(
        {0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x37, 0x02, 0x00, 0x00, 0x00});
    protectionWatcher.ProcessResponse(
        {0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x37, 0x03, 0x00, 0x00, 0x00});
    protectionWatcher.ProcessResponse(
        {0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x37});
    protectionWatcher.GetEvent().Unsubscribe(modeEventId);

    return receivedModes == std::vector<AapHearingProtectionMode>{
        AapHearingProtectionMode::Unknown,
        AapHearingProtectionMode::On,
        AapHearingProtectionMode::Off
    };
}

bool TestsAapBle::TestHearingProtectionStrengthWatcher()
{
    AapHearingProtectionStrengthWatcher strengthWatcher{};
    std::vector<unsigned char> receivedStrengths{};
    const size_t strengthEventId = strengthWatcher.GetEvent().Subscribe(
        [&receivedStrengths](size_t, unsigned char strength)
        {
            receivedStrengths.push_back(strength);
        });

    strengthWatcher.ProcessResponse(
        {0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x38, 0x52, 0x00, 0x00, 0x00});
    strengthWatcher.ProcessResponse(
        {0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x38});
    strengthWatcher.GetEvent().Unsubscribe(strengthEventId);

    return receivedStrengths == std::vector<unsigned char>{82};
}

bool TestsAapBle::TestOptimizedChargePackets()
{
    const std::vector<unsigned char> expectedEnabled{
        0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x3b, 0x01, 0x00, 0x00, 0x00
    };
    const std::vector<unsigned char> expectedDisabled{
        0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x3b, 0x02, 0x00, 0x00, 0x00
    };

    AapOptimizedChargeWatcher watcher{};
    AapOptimizedChargeMode receivedMode{};
    size_t eventCount = 0;
    const size_t eventId = watcher.GetEvent().Subscribe(
        [&receivedMode, &eventCount](size_t, AapOptimizedChargeMode mode)
        {
            receivedMode = mode;
            ++eventCount;
        });

    watcher.ProcessResponse(expectedDisabled);
    watcher.ProcessResponse(
        {0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x3b, 0x00, 0x00, 0x00, 0x00});
    watcher.ProcessResponse(
        {0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x3b});
    watcher.GetEvent().Unsubscribe(eventId);

    return AapSetOptimizedCharge(AapOptimizedChargeMode::On).Request() == expectedEnabled &&
           AapSetOptimizedCharge(AapOptimizedChargeMode::Off).Request() == expectedDisabled &&
           eventCount == 1 &&
           receivedMode == AapOptimizedChargeMode::Off;
}

bool TestsAapBle::TestSleepDetectionPackets()
{
    const std::vector<unsigned char> expectedEnabled{
        0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x35, 0x01, 0x00, 0x00, 0x00
    };
    const std::vector<unsigned char> expectedDisabled{
        0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x35, 0x02, 0x00, 0x00, 0x00
    };

    AapSleepDetectionWatcher watcher{};
    AapSleepDetectionMode receivedMode{};
    size_t eventCount = 0;
    const size_t eventId = watcher.GetEvent().Subscribe(
        [&receivedMode, &eventCount](size_t, AapSleepDetectionMode mode)
        {
            receivedMode = mode;
            ++eventCount;
        });

    watcher.ProcessResponse(expectedDisabled);
    watcher.ProcessResponse(
        {0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x35, 0x00, 0x00, 0x00, 0x00});
    watcher.ProcessResponse(
        {0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x35});
    watcher.GetEvent().Unsubscribe(eventId);

    return AapSetSleepDetection(AapSleepDetectionMode::On).Request() == expectedEnabled &&
           AapSetSleepDetection(AapSleepDetectionMode::Off).Request() == expectedDisabled &&
           eventCount == 1 &&
           receivedMode == AapSleepDetectionMode::Off;
}

bool TestsAapBle::TestAncOffModePackets()
{
    const std::vector<unsigned char> expectedEnabled{
        0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x34, 0x01, 0x00, 0x00, 0x00
    };
    const std::vector<unsigned char> expectedDisabled{
        0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x34, 0x02, 0x00, 0x00, 0x00
    };

    return AapSetAncOffMode(AapAncOffMode::Enabled).Request() == expectedEnabled &&
           AapSetAncOffMode(AapAncOffMode::Disabled).Request() == expectedDisabled;
}

bool TestsAapBle::TestDigitalCrownPackets()
{
    const std::vector<unsigned char> expectedBackToFront{
        0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x1c, 0x01, 0x00, 0x00, 0x00
    };
    const std::vector<unsigned char> expectedFrontToBack{
        0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x1c, 0x02, 0x00, 0x00, 0x00
    };

    return AapSetDigitalCrown(AapDigitalCrownMode::BackToFront).Request() == expectedBackToFront &&
           AapSetDigitalCrown(AapDigitalCrownMode::FrontToBack).Request() == expectedFrontToBack;
}

bool TestsAapBle::TestPressAndHoldAirPodMode()
{
    const std::vector<unsigned char> expectedPacket{
        0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x16, 0x05, 0x05, 0x07, 0x06
    };

    const auto standardState = AapPressAndHoldAirPodModeState::Create(0x05, 0x05, 0x07, 0x06);
    const auto volumeState = AapPressAndHoldAirPodModeState::Create(0x07, 0x06, 0x05, 0x05);
    if (!standardState.has_value() || !volumeState.has_value())
        return false;

    const auto volumeToStandard = volumeState->SetRight(0x05);
    const auto standardToVolume = standardState->SetLeft(0x07);
    const auto invalidState = AapPressAndHoldAirPodModeState::Create(0x05, 0x05, 0x07, 0x07);

    return AapSetPressAndHoldAirPodMode(standardState.value()).Request() == expectedPacket &&
           volumeToStandard == standardState.value() &&
           standardToVolume == AapPressAndHoldAirPodModeState::Create(0x06, 0x07, 0x05, 0x05).value() &&
           !invalidState.has_value();
}

bool TestsAapBle::TestPressAndHoldAirPodModeWatcher()
{
    AapPressAndHoldAirPodModeWatcher watcher{};
    std::optional<AapPressAndHoldAirPodModeState> receivedState{};
    size_t eventCount = 0;
    const size_t eventId = watcher.GetEvent().Subscribe(
        [&receivedState, &eventCount](size_t, const AapPressAndHoldAirPodModeState& state)
        {
            receivedState = state;
            ++eventCount;
        });

    watcher.ProcessResponse({
        0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x16, 0x05, 0x05, 0x07, 0x06
    });
    watcher.ProcessResponse({
        0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x16, 0x05, 0x05, 0x07, 0x00
    });
    watcher.ProcessResponse({0x04, 0x00, 0x04});
    watcher.GetEvent().Unsubscribe(eventId);

    return eventCount == 1 &&
           receivedState == AapPressAndHoldAirPodModeState::Create(0x05, 0x05, 0x07, 0x06);
}

bool TestsAapBle::TestPressAndHoldAirPodModeAnc()
{
    const std::vector<unsigned char> expectedPacket{
        0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x1a, 0x0f, 0x00, 0x00, 0x00
    };

    return AapSetPressAndHoldAirPodModeAnc(0x0f).Request() == expectedPacket;
}

bool TestsAapBle::TestStemControlPackets()
{
    const std::vector<unsigned char> expectedConfig{
        0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x39, 0x0b, 0x00, 0x00, 0x00
    };
    const std::vector<unsigned char> expectedState{
        0x04, 0x00, 0x04, 0x00, 0x19, 0x00, 0x06, 0x02
    };

    AapStemControlStateWatcher stateWatcher{};
    AapStemControlState receivedState{};
    size_t stateEventCount = 0;
    const size_t stateEventId = stateWatcher.GetEvent().Subscribe(
        [&receivedState, &stateEventCount](size_t, AapStemControlState state)
        {
            receivedState = state;
            ++stateEventCount;
        });

    stateWatcher.ProcessResponse(expectedState);
    stateWatcher.ProcessResponse(expectedState);
    stateWatcher.ProcessResponse(std::vector<unsigned char>{0x04, 0x00, 0x04, 0x00, 0x19, 0x00, 0x06});
    stateWatcher.ProcessResponse(std::vector<unsigned char>{0x04, 0x00, 0x04, 0x00, 0x19, 0x00, 0x04, 0x02});

    stateWatcher.GetEvent().Unsubscribe(stateEventId);

    return AapSetStemControl(0x0b).Request() == expectedConfig &&
           stateEventCount == 2 &&
           receivedState.Press == AapStemControlPress::DoublePress &&
           receivedState.Bud == AapStemControlBud::Right;
}

bool TestsAapBle::TestAirPodsMaxInEar_utp_22()
{
    bleData expected;
    expected.animation = false;
    expected.color = 0x0f;
    expected.model = AapModelIds::airpodsmax;
    expected.batteryData.emplace_back(
        DeviceBatteryType::Single,
        DeviceBatteryStatus::Connected,
        50,
        false);

    std::optional<bleData> actual = AppAnimationCapability::ParseBle(StringUtils::HexStringToBytes("0719010a20220580000f45e80d9bb8e51897326a99455bb1cff367"), static_cast<unsigned short>(expected.model));
    return (actual.has_value() && actual.value() == expected);
}

bool TestsAapBle::TestAirPodsMaxPopupAnimation()
{
    bleData expected;
    expected.animation = true;
    expected.color = 0x0f;
    expected.model = AapModelIds::airpodsmax;
    expected.batteryData.emplace_back(
        DeviceBatteryType::Single,
        DeviceBatteryStatus::Connected,
        40,
        false);

    std::optional<bleData> actual = AppAnimationCapability::ParseBle(StringUtils::HexStringToBytes("0719010a20020480820f400185c65a0aff9097826bd7c542e1cc55"), static_cast<unsigned short>(expected.model));
    return (actual.has_value() && actual.value() == expected);
}

bool TestsAapBle::TestAirPods2_utp_53()
{
    bleData expected;
    expected.animation = false;
    expected.color = 0x00;
    expected.model = AapModelIds::airpods2;
    expected.batteryData.emplace_back(
        DeviceBatteryType::Left,
        DeviceBatteryStatus::Connected,
        100,
        false);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Right,
        DeviceBatteryStatus::Connected,
        90,
        true);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Case,
        DeviceBatteryStatus::Connected,
        60,
        false);
    std::optional<bleData> actual = AppAnimationCapability::ParseBle(StringUtils::HexStringToBytes("0719010f2053a9960200050185c65a0aff9097826bd7c542e1cc55"), static_cast<unsigned short>(expected.model));
    return (actual.has_value() && actual.value() == expected);
}

bool TestsAapBle::TestAirPods2_utp_33()
{
    bleData expected;
    expected.animation = false;
    expected.color = 0x00;
    expected.model = AapModelIds::airpods2;
    expected.batteryData.emplace_back(
        DeviceBatteryType::Left,
        DeviceBatteryStatus::Connected,
        100,
        false);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Right,
        DeviceBatteryStatus::Connected,
        90,
        true);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Case,
        DeviceBatteryStatus::Connected,
        60,
        false);
    std::optional<bleData> actual = AppAnimationCapability::ParseBle(StringUtils::HexStringToBytes("0719010f20339aa60100050185c65a0aff9097826bd7c542e1cc55"), static_cast<unsigned short>(expected.model));
    return (actual.has_value() && actual.value() == expected);
}

bool TestsAapBle::TestBeatsSolo4()
{
    bleData expected;
    expected.animation = false;
    expected.color = 0x00;
    expected.model = AapModelIds::beatssolo4;
    expected.batteryData.emplace_back(
        DeviceBatteryType::Single,
        DeviceBatteryStatus::Connected,
        90,
        false);
    std::optional<bleData> actual = AppAnimationCapability::ParseBle(StringUtils::HexStringToBytes("07190125200009800400041ed3edebd0bc052b11618fc29f861d8a"), static_cast<unsigned short>(expected.model));
    return (actual.has_value() && actual.value() == expected);
}

bool TestsAapBle::TestBeatsSoloBuds()
{
    bleData expected;
    expected.animation = false;
    expected.color = 0x03;
    expected.model = AapModelIds::beatssolobuds;
    expected.batteryData.emplace_back(
        DeviceBatteryType::Left,
        DeviceBatteryStatus::Connected,
        90,
        false);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Right,
        DeviceBatteryStatus::Connected,
        80,
        false);
    std::optional<bleData> actual = AppAnimationCapability::ParseBle(StringUtils::HexStringToBytes("071901262033898001030496bfb2c5f7b2365d80676c748ebcda28"), static_cast<unsigned short>(expected.model));
    return (actual.has_value() && actual.value() == expected);
}

bool TestsAapBle::TestPowerBeatsPro2()
{
    bleData expected;
    expected.animation = false;
    expected.color = 0x01;
    expected.model = AapModelIds::powerbeatspro2;
    expected.batteryData.emplace_back(
        DeviceBatteryType::Left,
        DeviceBatteryStatus::Connected,
        90,
        false);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Right,
        DeviceBatteryStatus::Connected,
        100,
        false);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Case,
        DeviceBatteryStatus::Disconnected,
        0,
        false);
    std::optional<bleData> actual = AppAnimationCapability::ParseBle(StringUtils::HexStringToBytes("0719011d20019a8f02010489f29d3a59d0fb608af4215871356c34"), static_cast<unsigned short>(expected.model));
    return (actual.has_value() && actual.value() == expected);
}

bool TestsAapBle::TestBeatsStudioBudsPlus()
{
    bleData expected;
    expected.animation = false;
    expected.color = 0x00;
    expected.model = AapModelIds::beatsstudiobudsplus;
    expected.batteryData.emplace_back(
        DeviceBatteryType::Left,
        DeviceBatteryStatus::Connected,
        100,
        false);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Right,
        DeviceBatteryStatus::Disconnected,
        0,
        false);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Case,
        DeviceBatteryStatus::Connected,
        10,
        false);
    std::optional<bleData> actual = AppAnimationCapability::ParseBle(StringUtils::HexStringToBytes("07190116203cfa01060000db15f83d01f00da7fa30b667a1313ecd"), static_cast<unsigned short>(expected.model));
    return (actual.has_value() && actual.value() == expected);
}

bool TestsAapBle::TestBeatsStudioPro()
{
    bleData expected;
    expected.animation = false;
    expected.color = 0x01;
    expected.model = AapModelIds::beatsstudiopro;
    expected.batteryData.emplace_back(
        DeviceBatteryType::Single,
        DeviceBatteryStatus::Connected,
        60,
        false);
    std::optional<bleData> actual = AppAnimationCapability::ParseBle(StringUtils::HexStringToBytes("0719011720000600010100eb63a515bf0f416a06574cf37bc55a22"), static_cast<unsigned short>(expected.model));
    return (actual.has_value() && actual.value() == expected);
}

bool TestsAapBle::TestPowerBeatsPro()
{
    bleData expected;
    expected.animation = false;
    expected.color = 0x1f;
    expected.model = AapModelIds::powerbeatspro;
    expected.batteryData.emplace_back(
        DeviceBatteryType::Left,
        DeviceBatteryStatus::Connected,
        100,
        true);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Right,
        DeviceBatteryStatus::Connected,
        100,
        false);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Case,
        DeviceBatteryStatus::Connected,
        50,
        false);
    std::optional<bleData> actual = AppAnimationCapability::ParseBle(StringUtils::HexStringToBytes("0719010b2013aaa5011f255b2524f9b6d960d3b047ff447133b345"), static_cast<unsigned short>(expected.model));
    return (actual.has_value() && actual.value() == expected);
}

bool TestsAapBle::TestPowerBeats4()
{
    bleData expected;
    expected.animation = false;
    expected.color = 0x01;
    expected.model = AapModelIds::powerbeats4;
    expected.batteryData.emplace_back(
        DeviceBatteryType::Single,
        DeviceBatteryStatus::Connected,
        70,
        false);
    std::optional<bleData> actual = AppAnimationCapability::ParseBle(StringUtils::HexStringToBytes("0719010d20000780050105d8c07399be0547113083d7b84bde576e"), static_cast<unsigned short>(expected.model));
    return (actual.has_value() && actual.value() == expected);
}

bool TestsAapBle::TestPrivateAirPods2_1(const std::string &enc)
{
    // extract private failed
    bleData expected;
    expected.animation = true;
    expected.color = 0x00;
    expected.model = AapModelIds::airpods2;
    expected.batteryData.emplace_back(
        DeviceBatteryType::Left,
        DeviceBatteryStatus::Connected,
        100,
        true);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Right,
        DeviceBatteryStatus::Connected,
        100,
        true);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Case,
        DeviceBatteryStatus::Connected,
        70,
        false);
    std::optional<bleData> actual = AppAnimationCapability::ParseBle(StringUtils::HexStringToBytes("0719010f2075aab7010000fc5e182d7502ec13733292d933061b3c"), static_cast<unsigned short>(expected.model), enc);
    return (actual.has_value() && actual.value() == expected);
}

bool TestsAapBle::TestPrivateAirPods2_2(const std::string &enc)
{
    bleData expected;
    expected.animation = false;
    expected.color = 0x00;
    expected.model = AapModelIds::airpods2;
    expected.batteryData.emplace_back(
        DeviceBatteryType::Left,
        DeviceBatteryStatus::Connected,
        100,
        true);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Right,
        DeviceBatteryStatus::Connected,
        100,
        false);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Case,
        DeviceBatteryStatus::Connected,
        72,
        false);
    std::optional<bleData> actual = AppAnimationCapability::ParseBle(StringUtils::HexStringToBytes("0719010f2071aa9709000439e77f8663dcc46c531ef4f2869e1473"), static_cast<unsigned short>(expected.model), enc);
    return (actual.has_value() && actual.value() == expected);
}

bool TestsAapBle::TestPrivateAirPods2_3(const std::string &enc)
{
    bleData expected;
    expected.animation = false;
    expected.color = 0x00;
    expected.model = AapModelIds::airpods2;
    expected.batteryData.emplace_back(
        DeviceBatteryType::Left,
        DeviceBatteryStatus::Connected,
        100,
        true);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Right,
        DeviceBatteryStatus::Connected,
        99,
        false);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Case,
        DeviceBatteryStatus::Connected,
        72,
        false);
    std::optional<bleData> actual = AppAnimationCapability::ParseBle(StringUtils::HexStringToBytes("0719010f20719a9709000418b9477e7df5caab57f7bdfc05bad3c4"), static_cast<unsigned short>(expected.model), enc);
    return (actual.has_value() && actual.value() == expected);
}

bool TestsAapBle::TestPrivateAirPods2_4(const std::string &enc)
{
    bleData expected;
    expected.animation = false;
    expected.color = 0x00;
    expected.model = AapModelIds::airpods2;
    expected.batteryData.emplace_back(
        DeviceBatteryType::Left,
        DeviceBatteryStatus::Disconnected,
        0,
        false);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Right,
        DeviceBatteryStatus::Connected,
        99,
        false);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Case,
        DeviceBatteryStatus::Disconnected,
        0,
        false);
    std::optional<bleData> actual = AppAnimationCapability::ParseBle(StringUtils::HexStringToBytes("0719010f2000f98f010004a8d828263f10af19a01375e3cac56acc"), static_cast<unsigned short>(expected.model), enc);
    return (actual.has_value() && actual.value() == expected);
}

bool TestsAapBle::TestPrivateAirPods2_5(const std::string &enc)
{
    bleData expected;
    expected.animation = false;
    expected.color = 0x00;
    expected.model = AapModelIds::airpods2;
    expected.batteryData.emplace_back(
        DeviceBatteryType::Left,
        DeviceBatteryStatus::Connected,
        99,
        false);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Right,
        DeviceBatteryStatus::Connected,
        99,
        true);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Case,
        DeviceBatteryStatus::Connected,
        72,
        false);
    std::optional<bleData> actual = AppAnimationCapability::ParseBle(StringUtils::HexStringToBytes("0719010f205199970a00044ab2fd1614bc36a17df1b5a22a5556e6"), static_cast<unsigned short>(expected.model), enc);
    return (actual.has_value() && actual.value() == expected);
}

bool TestsAapBle::TestPrivateAirPods2_6(const std::string &enc)
{
    bleData expected;
    expected.animation = false;
    expected.color = 0x00;
    expected.model = AapModelIds::airpods2;
    expected.batteryData.emplace_back(
        DeviceBatteryType::Left,
        DeviceBatteryStatus::Connected,
        99,
        false);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Right,
        DeviceBatteryStatus::Disconnected,
        0,
        false);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Case,
        DeviceBatteryStatus::Disconnected,
        0,
        false);
    std::optional<bleData> actual = AppAnimationCapability::ParseBle(StringUtils::HexStringToBytes("0719010f2021f98f0100042ac1d294f37c7b5f596ebd6876a5c2c6"), static_cast<unsigned short>(expected.model), enc);
    return (actual.has_value() && actual.value() == expected);
}

bool TestsAapBle::TestPrivateAirPods2_7(const std::string &enc)
{
    bleData expected;
    expected.animation = false;
    expected.color = 0x00;
    expected.model = AapModelIds::airpods2;
    expected.batteryData.emplace_back(
        DeviceBatteryType::Left,
        DeviceBatteryStatus::Connected,
        99,
        false);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Right,
        DeviceBatteryStatus::Connected,
        99,
        false);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Case,
        DeviceBatteryStatus::Disconnected,
        0,
        false);
    std::optional<bleData> actual = AppAnimationCapability::ParseBle(StringUtils::HexStringToBytes("0719010f2021998f0100044f8e71ff6d69604976eb7eb8cc959e59"), static_cast<unsigned short>(expected.model), enc);
    return (actual.has_value() && actual.value() == expected);
}

bool TestsAapBle::TestPrivateAirPods2_8(const std::string &enc)
{
    bleData expected;
    expected.animation = true;
    expected.color = 0x00;
    expected.model = AapModelIds::airpods2;
    expected.batteryData.emplace_back(
        DeviceBatteryType::Left,
        DeviceBatteryStatus::Connected,
        100,
        true);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Right,
        DeviceBatteryStatus::Connected,
        100,
        true);
    expected.batteryData.emplace_back(
        DeviceBatteryType::Case,
        DeviceBatteryStatus::Connected,
        71,
        true);
    std::optional<bleData> actual = AppAnimationCapability::ParseBle(StringUtils::HexStringToBytes("0719010f2055aaf701000474a70931b203722fe2d40dda81d0e64c"), static_cast<unsigned short>(expected.model), enc);
    return (actual.has_value() && actual.value() == expected);
}

bool TestsAapBle::TestBleInEarDetection()
{
    // AirPods Max worn (utp=0x22, capCount=0x00) -> true
    auto maxInEar = AppAnimationCapability::ParseBleInEar(
        StringUtils::HexStringToBytes("0719010a20220580000f45e80d9bb8e51897326a99455bb1cff367"),
        static_cast<unsigned short>(AapModelIds::airpodsmax));

    // AirPods Max popup (utp=0x02, capCount=0x82) -> false
    auto maxPopup = AppAnimationCapability::ParseBleInEar(
        StringUtils::HexStringToBytes("0719010a20020480820f400185c65a0aff9097826bd7c542e1cc55"),
        static_cast<unsigned short>(AapModelIds::airpodsmax));

    // AirPods 2 in ear (utp=0x53: bit 1 set, bit 2 clear) -> true
    auto pods2InEar = AppAnimationCapability::ParseBleInEar(
        StringUtils::HexStringToBytes("0719010f2053a9960200050185c65a0aff9097826bd7c542e1cc55"),
        static_cast<unsigned short>(AapModelIds::airpods2));

    // AirPods 2 both in case (utp=0x75: bit 2 set) -> false
    auto pods2InCase = AppAnimationCapability::ParseBleInEar(
        StringUtils::HexStringToBytes("0719010f2075aab7010000fc5e182d7502ec13733292d933061b3c"),
        static_cast<unsigned short>(AapModelIds::airpods2));

    // AirPods 2 out of case but not worn (utp=0x21) -> false
    auto pods2NotWorn = AppAnimationCapability::ParseBleInEar(
        StringUtils::HexStringToBytes("0719010f2021998f0100044f8e71ff6d69604976eb7eb8cc959e59"),
        static_cast<unsigned short>(AapModelIds::airpods2));

    // BLE byte 10 connection state: hostCount + audioState
    auto maxState = AppAnimationCapability::ParseBleConnectionState(
        StringUtils::HexStringToBytes("0719010a20220580000f45e80d9bb8e51897326a99455bb1cff367"),
        static_cast<unsigned short>(AapModelIds::airpodsmax));
    auto pods2Music = AppAnimationCapability::ParseBleConnectionState(
        StringUtils::HexStringToBytes("0719010f2053a9960200050185c65a0aff9097826bd7c542e1cc55"),
        static_cast<unsigned short>(AapModelIds::airpods2));
    auto pods2InCaseState = AppAnimationCapability::ParseBleConnectionState(
        StringUtils::HexStringToBytes("0719010f2075aab7010000fc5e182d7502ec13733292d933061b3c"),
        static_cast<unsigned short>(AapModelIds::airpods2));
    auto pods2IdleState = AppAnimationCapability::ParseBleConnectionState(
        StringUtils::HexStringToBytes("0719010f2021998f0100044f8e71ff6d69604976eb7eb8cc959e59"),
        static_cast<unsigned short>(AapModelIds::airpods2));
    auto pods2TwoHostCall = AppAnimationCapability::ParseBleConnectionState(
        StringUtils::HexStringToBytes("0719010f2053a99602000a0185c65a0aff9097826bd7c542e1cc55"),
        static_cast<unsigned short>(AapModelIds::airpods2));

    auto pods2InCaseFlag = AppAnimationCapability::ParseBleInCase(
        StringUtils::HexStringToBytes("0719010f2075aab7010000fc5e182d7502ec13733292d933061b3c"),
        static_cast<unsigned short>(AapModelIds::airpods2));
    auto pods2OutCaseFlag = AppAnimationCapability::ParseBleInCase(
        StringUtils::HexStringToBytes("0719010f2053a9960200050185c65a0aff9097826bd7c542e1cc55"),
        static_cast<unsigned short>(AapModelIds::airpods2));
    auto maxCaseFlag = AppAnimationCapability::ParseBleInCase(
        StringUtils::HexStringToBytes("0719010a20220580000f45e80d9bb8e51897326a99455bb1cff367"),
        static_cast<unsigned short>(AapModelIds::airpodsmax));

    return maxInEar.has_value() && maxInEar.value() &&
           maxPopup.has_value() && !maxPopup.value() &&
           pods2InEar.has_value() && pods2InEar.value() &&
           pods2InCase.has_value() && !pods2InCase.value() &&
           pods2NotWorn.has_value() && !pods2NotWorn.value() &&
           maxState == std::optional<std::pair<uint8_t, uint8_t>>{{1, 1}} &&
           pods2Music == std::optional<std::pair<uint8_t, uint8_t>>{{1, 1}} &&
           pods2InCaseState == std::optional<std::pair<uint8_t, uint8_t>>{{0, 0}} &&
           pods2IdleState == std::optional<std::pair<uint8_t, uint8_t>>{{1, 0}} &&
           pods2TwoHostCall == std::optional<std::pair<uint8_t, uint8_t>>{{2, 2}} &&
           pods2InCaseFlag == std::optional<bool>{true} &&
           pods2OutCaseFlag == std::optional<bool>{false} &&
           maxCaseFlag == std::optional<bool>{false};
}

bool TestsAapBle::TestAutoSwitchStreamFilter()
{
    SinkInputInfo gameStream{};
    gameStream.corked = false;
    gameStream.muted = false;
    gameStream.applicationName = "Hollow Knight";
    gameStream.mediaRole = "game";

    SinkInputInfo corkedStream = gameStream;
    corkedStream.corked = true;

    SinkInputInfo mutedStream = gameStream;
    mutedStream.muted = true;

    SinkInputInfo uiClick{};
    uiClick.corked = false;
    uiClick.muted = false;
    uiClick.applicationName = "Steam";
    uiClick.mediaRole = "event";

    SinkInputInfo notifyDaemon{};
    notifyDaemon.corked = false;
    notifyDaemon.muted = false;
    notifyDaemon.applicationName = "libcanberra";

    SinkInputInfo spatialPodsOutput{};
    spatialPodsOutput.corked = false;
    spatialPodsOutput.muted = false;
    spatialPodsOutput.nodeName = "spatialpods_output";
    spatialPodsOutput.mediaName = "SpatialPods Virtual 7.1";

    SinkInputInfo podsKeepalive{};
    podsKeepalive.corked = false;
    podsKeepalive.muted = false;
    podsKeepalive.applicationName = "pods";
    podsKeepalive.nodeName = "pods_a2dp_keepalive";

    SinkInputInfo blipIdle{};
    blipIdle.corked = false;
    blipIdle.muted = false;
    blipIdle.applicationName = "PipeWire ALSA [blip]";
    blipIdle.nodeName = "alsa_playback.blip";

    SinkInputInfo effectOutput{};
    effectOutput.corked = false;
    effectOutput.muted = false;
    effectOutput.nodeName = "effect_output.spatializer";
    effectOutput.mediaName = "Virtual Headphone Surround";

    SinkInputInfo steamUiChime{};
    steamUiChime.corked = false;
    steamUiChime.muted = false;
    steamUiChime.applicationName = "Steam";
    steamUiChime.processBinary = "steam";

    SinkInputInfo steamWebHelperUi{};
    steamWebHelperUi.corked = false;
    steamWebHelperUi.muted = false;
    steamWebHelperUi.applicationName = "Chromium input";
    steamWebHelperUi.processBinary = "steamwebhelper";

    SinkInputInfo clientlessFilter = gameStream;
    clientlessFilter.hasClient = false;

    return PulseAudioClient::IsAutoSwitchTriggerStream(gameStream) &&
           !PulseAudioClient::IsAutoSwitchTriggerStream(corkedStream) &&
           !PulseAudioClient::IsAutoSwitchTriggerStream(mutedStream) &&
           !PulseAudioClient::IsAutoSwitchTriggerStream(uiClick) &&
           !PulseAudioClient::IsAutoSwitchTriggerStream(notifyDaemon) &&
           !PulseAudioClient::IsAutoSwitchTriggerStream(spatialPodsOutput) &&
           !PulseAudioClient::IsAutoSwitchTriggerStream(podsKeepalive) &&
           !PulseAudioClient::IsAutoSwitchTriggerStream(blipIdle) &&
           !PulseAudioClient::IsAutoSwitchTriggerStream(effectOutput) &&
           !PulseAudioClient::IsAutoSwitchTriggerStream(steamUiChime) &&
           !PulseAudioClient::IsAutoSwitchTriggerStream(steamWebHelperUi) &&
           !PulseAudioClient::IsAutoSwitchTriggerStream(clientlessFilter);
}

bool TestsAapBle::TestAutoSwitchStateMachine()
{
    using Clock = AapAutoSwitchStateMachine::Clock;
    AapAutoSwitchStateMachine sm{};
    AapAutoSwitchSettings settings{};
    settings.enabled = true;
    settings.requireInEarBle = true;
    settings.pauseOnExternalTakeover = true;

    const auto t0 = Clock::now();

    // Stream starts -> must wait for debounce (100ms)
    sm.OnStreamStarted(101, t0);
    if (sm.ShouldTriggerTakeover(settings, false, true, true, t0 + std::chrono::milliseconds(50)))
        return false;

    // Must still be active after debounce, and requires BLE in-ear when requireInEarBle=true
    if (sm.ShouldTriggerTakeover(settings, false, false, true, t0 + std::chrono::milliseconds(300)))
        return false;
    if (sm.ShouldTriggerTakeover(settings, false, true, false, t0 + std::chrono::milliseconds(300)))
        return false;
    if (!sm.ShouldTriggerTakeover(settings, false, true, true, t0 + std::chrono::milliseconds(300)))
        return false;

    // Never triggers if already connected or disabled
    if (sm.ShouldTriggerTakeover(settings, true, true, true, t0 + std::chrono::milliseconds(300)))
        return false;
    AapAutoSwitchSettings disabled = settings;
    disabled.enabled = false;
    if (sm.ShouldTriggerTakeover(disabled, false, true, true, t0 + std::chrono::milliseconds(300)))
        return false;

    // While takeover is in flight, do not double-trigger
    sm.OnTakeoverStarted();
    if (sm.ShouldTriggerTakeover(settings, false, true, true, t0 + std::chrono::milliseconds(400)))
        return false;
    sm.OnConnected();

    // External Apple takeover: enforces cooldown (5s) AND rejects pre-existing streams
    const auto t1 = t0 + std::chrono::seconds(5);
    sm.OnExternalTakeover(t1);
    if (sm.ShouldTriggerTakeover(settings, false, true, true, t1 + std::chrono::seconds(3)))
        return false;
    if (sm.ShouldTriggerTakeover(settings, false, true, true, t1 + std::chrono::seconds(20)))
        return false;

    // A new stream starting during cooldown is rejected until cooldown expires, then a fresh start works
    sm.OnStreamStarted(102, t1 + std::chrono::seconds(2));
    if (sm.ShouldTriggerTakeover(settings, false, true, true, t1 + std::chrono::seconds(3)))
        return false;
    sm.OnStreamStarted(103, t1 + std::chrono::seconds(6));
    if (!sm.ShouldTriggerTakeover(settings, false, true, true, t1 + std::chrono::seconds(7)))
        return false;

    // Failed takeover applies backoff (15s) and requires a new stream start
    sm.OnTakeoverStarted();
    sm.OnTakeoverAttemptFinished(false, t1 + std::chrono::seconds(8));
    if (sm.ShouldTriggerTakeover(settings, false, true, true, t1 + std::chrono::seconds(15)))
        return false;
    sm.OnStreamStarted(104, t1 + std::chrono::seconds(15));
    if (sm.ShouldTriggerTakeover(settings, false, true, true, t1 + std::chrono::seconds(16)))
        return false;
    if (!sm.ShouldTriggerTakeover(settings, false, true, true, t1 + std::chrono::seconds(24)))
        return false;

    // Dynamic debounce & custom Undo cooldown checks
    const auto t2 = t1 + std::chrono::seconds(30);
    sm.OnStreamStarted(105, t2);
    if (sm.ShouldTriggerTakeover(settings, false, true, true, t2 + std::chrono::milliseconds(400), std::chrono::milliseconds(900)))
        return false;
    if (!sm.ShouldTriggerTakeover(settings, false, true, true, t2 + std::chrono::milliseconds(950), std::chrono::milliseconds(900)))
        return false;
    sm.ApplyCooldown(std::chrono::seconds(15), t2 + std::chrono::seconds(1));
    sm.OnStreamStarted(106, t2 + std::chrono::seconds(2));
    if (sm.ShouldTriggerTakeover(settings, false, true, true, t2 + std::chrono::seconds(10)))
        return false;
    if (!sm.ShouldTriggerTakeover(settings, false, true, true, t2 + std::chrono::seconds(17)))
        return false;

    return true;
}

bool TestsAapBle::TestAutoSwitchTipiPackets()
{
    const auto ownsTrue = AapAutoSwitchCapability::BuildOwnsConnectionPacket(true);
    const auto ownsFalse = AapAutoSwitchCapability::BuildOwnsConnectionPacket(false);
    if (AapAutoSwitchCapability::ParseOwnsConnectionControl(ownsTrue) != std::optional<bool>{true})
        return false;
    if (AapAutoSwitchCapability::ParseOwnsConnectionControl(ownsFalse) != std::optional<bool>{false})
        return false;

    // 0x2E CONNECTED_DEVICES: 1 peer AA:BB:CC:DD:EE:FF + info1/info2
    const std::vector<unsigned char> connectedPkt{
        0x04, 0x00, 0x04, 0x00, 0x2E, 0x00, 0x00, 0x00, 0x01,
        0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x01, 0x02
    };
    const auto peers = AapAutoSwitchCapability::ParseConnectedDevicesPacket(connectedPkt);
    if (peers.size() != 1 || peers[0] != "AA:BB:CC:DD:EE:FF")
        return false;

    // 0x0E AUDIO_SOURCE: reversed MAC + type 0x02 (MEDIA)
    const std::vector<unsigned char> audioSrcPkt{
        0x04, 0x00, 0x04, 0x00, 0x0E, 0x00,
        0xFF, 0xEE, 0xDD, 0xCC, 0xBB, 0xAA, 0x02
    };
    const auto audioSrc = AapAutoSwitchCapability::ParseAudioSourcePacket(audioSrcPkt);
    if (!audioSrc.has_value() || audioSrc->first != "AA:BB:CC:DD:EE:FF" || audioSrc->second != 0x02)
        return false;

    // 0x4D TiPi feature flags (0xFF) & 0x10 ShowNearbyUI packet checks
    const auto flagsPkt = AapAutoSwitchCapability::BuildTipiFeatureFlagsPacket();
    if (flagsPkt.size() != 14 || flagsPkt[4] != 0x4D || flagsPkt[6] != 0xFF)
        return false;

    const auto showUi = AapAutoSwitchCapability::BuildTipiShowUiPacket("AA:BB:CC:DD:EE:FF");
    if (showUi.size() != 45 || showUi[4] != 0x10 || showUi[12] != 31 || showUi[16] != 0x5B || showUi.back() != 0x01)
        return false;

    // 0x10 Hijack packet length & header check (matches OPACK 98-byte payload)
    const auto hijack = AapAutoSwitchCapability::BuildTipiHijackPacket("AA:BB:CC:DD:EE:FF");
    if (hijack.size() != 112 || hijack[4] != 0x10 || hijack[6] != 0xFF || hijack[11] != 0xAA || hijack[12] != 0x62)
        return false;

    // 0x11 SMART_ROUTING_RESP sender MAC & ownership release detection
    std::vector<unsigned char> releaseResp = hijack;
    releaseResp[4] = 0x11;
    if (AapAutoSwitchCapability::ParseSmartRoutingSenderMac(releaseResp) != std::optional<std::string>{"AA:BB:CC:DD:EE:FF"})
        return false;
    if (!AapAutoSwitchCapability::IsSmartRoutingOwnershipRelease(releaseResp))
        return false;

    // 0x10 NewDevice & AddDevice & MediaInfo packets
    const auto newDev = AapAutoSwitchCapability::BuildTipiNewDevicePacket("11:22:33:44:55:66", "AA:BB:CC:DD:EE:FF");
    const auto addDev = AapAutoSwitchCapability::BuildTipiAddDevicePacket("11:22:33:44:55:66", "AA:BB:CC:DD:EE:FF");
    const auto mediaYes = AapAutoSwitchCapability::BuildTipiMediaInfoPacket("11:22:33:44:55:66", "AA:BB:CC:DD:EE:FF", true);
    const auto mediaNo = AapAutoSwitchCapability::BuildTipiMediaInfoPacket("11:22:33:44:55:66", "AA:BB:CC:DD:EE:FF", false);
    if (newDev.empty() || addDev.empty() || mediaYes.empty() || mediaNo.empty())
        return false;
    if (newDev[12] != static_cast<unsigned char>(newDev.size() - 14) ||
        addDev[12] != static_cast<unsigned char>(addDev.size() - 14) ||
        mediaYes[12] != static_cast<unsigned char>(mediaYes.size() - 14) ||
        mediaNo[12] != static_cast<unsigned char>(mediaNo.size() - 14))
        return false;

    return true;
}

bool TestsAapBle::TestAutoSwitchIntentAndPolicy()
{
    SinkInputInfo game{};
    game.mediaRole = "game";
    game.processBinary = "HollowKnight.x86_64";
    if (AutoSwitchPolicy::ClassifyStreamIntent(game) != StreamIntent::High)
        return false;

    SinkInputInfo proton{};
    proton.processBinary = "/usr/bin/wine64-preloader";
    if (AutoSwitchPolicy::ClassifyStreamIntent(proton) != StreamIntent::High)
        return false;

    SinkInputInfo discordPing{};
    discordPing.applicationName = "vesktop";
    discordPing.processBinary = "vesktop.bin";
    discordPing.mediaName = "Playback";
    if (AutoSwitchPolicy::ClassifyStreamIntent(discordPing) != StreamIntent::Low)
        return false;

    SinkInputInfo discordCall = discordPing;
    discordCall.mediaRole = "communication";
    if (AutoSwitchPolicy::ClassifyStreamIntent(discordCall) != StreamIntent::High)
        return false;

    SinkInputInfo t3{};
    t3.applicationName = "T3 Code";
    t3.processBinary = "t3code";
    if (AutoSwitchPolicy::ClassifyStreamIntent(t3) != StreamIntent::Low)
        return false;

    SinkInputInfo term{};
    term.processBinary = "kitty";
    if (AutoSwitchPolicy::ClassifyStreamIntent(term) != StreamIntent::Low)
        return false;

    SinkInputInfo browser{};
    browser.applicationName = "Ardia";
    browser.processBinary = "ardia";
    if (AutoSwitchPolicy::ClassifyStreamIntent(browser) != StreamIntent::Normal)
        return false;

    // Screen locked blocks even High intent
    TakeoverPolicyContext ctx{};
    ctx.intent = StreamIntent::High;
    ctx.isConnected = true;
    ctx.screenLocked = true;
    if (AutoSwitchPolicy::Evaluate(ctx).allowed)
        return false;

    // Active remote call (remoteScore=100) blocks EVERYTHING including focused MPRIS Play (localScore=85)
    ctx = {};
    ctx.isMprisPlay = true;
    ctx.isFocusedWindow = true;
    ctx.hasFocusTracking = true;
    ctx.isConnected = true;
    ctx.remoteCallActive = true;
    auto overCall = AutoSwitchPolicy::Evaluate(ctx);
    if (overCall.allowed || overCall.remoteScore != AutoSwitchPolicy::SCORE_REMOTE_CALL)
        return false;

    // Teams / VoIP TiPi detection (regression: macOS normal playback category otherDeviceAudioCategory1
    // with com.ardia.browser / com.vorssaint.utils MUST NOT trigger a false-positive VoIP lockout!)
    if (!AutoSwitchPolicy::IsRemoteVoipApp("JplayingApp_com.microsoft.teams2.modulehostRhostStreamingStateCYES") ||
        !AutoSwitchPolicy::IsRemoteVoipApp("JplayingApp_us.zoom.xosRhostStreamingStateCYES") ||
        AutoSwitchPolicy::IsRemoteVoipApp("JplayingAppQcom.ardia.browserRhostStreamingStateBNOIbtAddressQFC:B2:14:98:C2:A5FbtNameCMacXotherDeviceAudioCategory1") ||
        AutoSwitchPolicy::IsRemoteVoipApp("JplayingAppScom.vorssaint.utilsRhostStreamingStateCYESXotherDeviceAudioCategory1") ||
        AutoSwitchPolicy::IsRemoteVoipApp("JplayingApp_com.google.ios.youtubeRhostStreamingStateCYES"))
    {
        return false;
    }

    // TiPi peer idleTime parsing + deep-idle remote score reduction
    if (AutoSwitchPolicy::ParseTipiPeerIdleSeconds("HidleTime 120 GnewTipi") != std::optional<uint32_t>{120u} ||
        AutoSwitchPolicy::ParseTipiPeerIdleSeconds("HidleTime GnewTipi").has_value())
    {
        return false;
    }
    ctx = {};
    ctx.hasFocusTracking = true;
    ctx.isFocusedWindow = true;
    ctx.intent = StreamIntent::Normal;
    ctx.isConnected = false;
    ctx.idleSeconds = 0;
    ctx.remoteConnected = true;
    ctx.remoteIdleSeconds = 120;
    auto overDeepIdle = AutoSwitchPolicy::Evaluate(ctx);
    if (!overDeepIdle.allowed || overDeepIdle.remoteScore != AutoSwitchPolicy::SCORE_REMOTE_DEEP_IDLE ||
        overDeepIdle.requiredDebounce != AutoSwitchPolicy::FAST_DEBOUNCE)
    {
        return false;
    }

    // AirPods Pro 3 BLE audioState=2 (remoteMedia=70) allows focused high-intent video (85 > 70)
    ctx = {};
    ctx.hasFocusTracking = true;
    ctx.isFocusedWindow = true;
    ctx.isMprisPlay = true;
    ctx.isConnected = false;
    ctx.idleSeconds = 0;
    ctx.remoteConnected = true;
    ctx.remoteMediaActive = true;
    ctx.remoteCallActive = false;
    auto videoOverBleState2 = AutoSwitchPolicy::Evaluate(ctx);
    if (!videoOverBleState2.allowed || videoOverBleState2.localScore != AutoSwitchPolicy::SCORE_LOCAL_HIGH ||
        videoOverBleState2.remoteScore != AutoSwitchPolicy::SCORE_REMOTE_MEDIA)
    {
        return false;
    }

    // Charging case blocks cold takeover
    ctx = {};
    ctx.intent = StreamIntent::High;
    ctx.isMprisPlay = true;
    ctx.isConnected = false;
    ctx.inCaseFresh = true;
    if (AutoSwitchPolicy::Evaluate(ctx).allowed)
        return false;

    // Away (>=45s idle) blocks ALL streams including High / MPRIS
    ctx = {};
    ctx.intent = StreamIntent::Normal;
    ctx.isConnected = true;
    ctx.idleSeconds = 60;
    if (AutoSwitchPolicy::Evaluate(ctx).allowed)
        return false;
    ctx.intent = StreamIntent::High;
    ctx.isMprisPlay = true;
    if (AutoSwitchPolicy::Evaluate(ctx).allowed)
        return false;

    // Desktop focus tracking: unfocused background window (e.g. mon_que.exe / background tab)
    // gets localScore=0 when disconnected (cannot cold-steal) and localScore=35 when warm (cannot beat remote media=70)
    ctx = {};
    ctx.hasFocusTracking = true;
    ctx.isFocusedWindow = false;
    ctx.intent = StreamIntent::Normal;
    ctx.isConnected = false;
    ctx.idleSeconds = 1;
    if (AutoSwitchPolicy::Evaluate(ctx).allowed)
        return false;

    ctx.isConnected = true;
    ctx.remoteMediaActive = true;
    if (AutoSwitchPolicy::Evaluate(ctx).allowed)
        return false;

    ctx.remoteMediaActive = false;
    ctx.remoteConnected = true; // remoteScore=20 -> unfocused warm localScore=35 beats idle remote
    auto unfocusedOverIdle = AutoSwitchPolicy::Evaluate(ctx);
    if (!unfocusedOverIdle.allowed || unfocusedOverIdle.requiredDebounce != AutoSwitchPolicy::UNFOCUSED_DEBOUNCE)
        return false;

    // Focused foreground browser over active remote media (75 > 70, 800ms debounce)
    ctx = {};
    ctx.hasFocusTracking = true;
    ctx.isFocusedWindow = true;
    ctx.intent = StreamIntent::Normal;
    ctx.isConnected = false;
    ctx.remoteMediaActive = true;
    ctx.idleSeconds = 2;
    auto focusedOverMedia = AutoSwitchPolicy::Evaluate(ctx);
    if (!focusedOverMedia.allowed ||
        focusedOverMedia.localScore != AutoSwitchPolicy::SCORE_LOCAL_FOCUSED ||
        focusedOverMedia.remoteScore != AutoSwitchPolicy::SCORE_REMOTE_MEDIA ||
        focusedOverMedia.requiredDebounce != AutoSwitchPolicy::FOCUSED_OVER_MEDIA_DEBOUNCE)
    {
        return false;
    }

    // SteamOS active game over remote media (85 > 70, 250ms debounce)
    ctx = {};
    ctx.hasFocusTracking = true;
    ctx.isFocusedWindow = true;
    ctx.isSteamGame = true;
    ctx.remoteMediaActive = true;
    ctx.idleSeconds = std::nullopt;
    auto steamGameOverMedia = AutoSwitchPolicy::Evaluate(ctx);
    if (!steamGameOverMedia.allowed ||
        steamGameOverMedia.localScore != AutoSwitchPolicy::SCORE_LOCAL_HIGH ||
        steamGameOverMedia.requiredDebounce != AutoSwitchPolicy::FAST_DEBOUNCE)
    {
        return false;
    }

    // Low-intent (Vesktop/Discord ping) blocked on cold takeover and over remote media
    ctx = {};
    ctx.intent = StreamIntent::Low;
    ctx.hasFocusTracking = true;
    ctx.isFocusedWindow = false;
    ctx.isConnected = false;
    ctx.idleSeconds = 1;
    if (AutoSwitchPolicy::Evaluate(ctx).allowed)
        return false;

    ctx.isConnected = true;
    ctx.isFocusedWindow = true;
    ctx.remoteMediaActive = true;
    if (AutoSwitchPolicy::Evaluate(ctx).allowed)
        return false;

    ctx.remoteMediaActive = false;
    ctx.remoteConnected = true;
    auto warmLow = AutoSwitchPolicy::Evaluate(ctx);
    if (!warmLow.allowed || warmLow.requiredDebounce != AutoSwitchPolicy::LOW_INTENT_DEBOUNCE)
        return false;

    return true;
}

bool TestsAapBle::TestAutoSwitchPeerSyncPacket()
{
    PeerSyncPacket in{"takeover", "f8:d3:f0:aa:57:fc", "c8:94:02:15:ef:54", "bazzite"};
    const std::string raw = AutoSwitchPolicy::SerializePeerSyncPacket(in);
    const auto out = AutoSwitchPolicy::ParsePeerSyncPacket(raw);
    if (!out.has_value())
        return false;
    if (out->op != "takeover" ||
        out->airpodsMac != "F8:D3:F0:AA:57:FC" ||
        out->fromMac != "C8:94:02:15:EF:54" ||
        out->host != "bazzite")
    {
        return false;
    }

    if (AutoSwitchPolicy::ParsePeerSyncPacket("not json").has_value())
        return false;
    if (AutoSwitchPolicy::ParsePeerSyncPacket("{\"v\":2,\"op\":\"takeover\",\"airpods\":\"F8:D3:F0:AA:57:FC\",\"from\":\"C8:94:02:15:EF:54\"}").has_value())
        return false;
    if (AutoSwitchPolicy::ParsePeerSyncPacket("{\"v\":1,\"op\":\"takeover\",\"airpods\":\"short\",\"from\":\"C8:94:02:15:EF:54\"}").has_value())
        return false;

    return true;
}

void TestsAapBle::Test(const char *name, bool b)
{
    int spaceCount = 50 - std::strlen(name);
    std::string space = "";
    for (int i = 0; i < spaceCount; i++)
    {
        space += " ";
    }

    if (b)
    {
        Logger::Debug("%s%s: PASS", name, space.c_str());
    }
    else
    {
        Logger::Debug("%s%s: FAIL", name, space.c_str());
    }
}
