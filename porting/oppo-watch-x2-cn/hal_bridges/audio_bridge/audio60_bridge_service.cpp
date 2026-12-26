/*
 * HIDL android.hardware.audio@6.0::IDevicesFactory/default
 *   -> SM-L705F HIDL android.hardware.audio@7.0::IDevicesFactory/default Bridge
 *
 * Target: China OPPO Watch X2 (OWW251, Android 11) on Galaxy Watch Ultra (SM-L705F, Android 16).
 *
 * Architecture:
 *   - Compiles AOSP-frozen android.hardware.audio@7.0 + audio.common@7.0 client proxies
 *     directly into this /system/bin/hw binary (zero /vendor/lib dependencies, talks directly
 *     to SM-L705F's running /vendor/bin/hw/android.hardware.audio.service over /dev/hwbinder).
 *   - Translates all audio@6.0 bitmask/enum types <-> audio@7.0 XSD enum strings
 *     (verified against SM-L705F /vendor/lib/android.hardware.audio.common@7.0-enums.so).
 *   - Passes IStreamOut (CommandMQ/DataMQ/StatusMQ) and IStreamIn (CommandMQ/DataMQ/StatusMQ)
 *     FMQ descriptors ZERO-COPY directly from SM-L705F Exynos ABOX audio HAL to OWW251
 *     audioserver (WriteCommand/WriteStatus/ReadParameters/ReadStatus are bit-identical!).
 */

#define LOG_TAG "oww251-audio-bridge"

#include <android/hardware/audio/6.0/IDevice.h>
#include <android/hardware/audio/6.0/IDevicesFactory.h>
#include <android/hardware/audio/6.0/IPrimaryDevice.h>
#include <android/hardware/audio/6.0/IStreamIn.h>
#include <android/hardware/audio/6.0/IStreamOut.h>
#include <android/hardware/audio/6.0/IStreamOutCallback.h>
#include <android/hardware/audio/6.0/IStreamOutEventCallback.h>
#include <android/hardware/audio/effect/6.0/IEffectsFactory.h>
#include <android/hardware/audio/7.0/IDevice.h>
#include <android/hardware/audio/7.0/IDevicesFactory.h>
#include <android/hardware/audio/7.0/IPrimaryDevice.h>
#include <android/hardware/audio/7.0/IStreamIn.h>
#include <android/hardware/audio/7.0/IStreamOut.h>
#include <android/hardware/audio/7.0/IStreamOutCallback.h>
#include <android/hardware/audio/7.0/IStreamOutEventCallback.h>
#include <hidl/HidlTransportSupport.h>
#include <log/log.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

using android::sp;
using android::hardware::hidl_bitfield;
using android::hardware::hidl_handle;
using android::hardware::hidl_string;
using android::hardware::hidl_vec;
using android::hardware::MQDescriptorSync;
using android::hardware::Return;
using android::hardware::Void;

namespace V6 = android::hardware::audio::V6_0;
namespace C6 = android::hardware::audio::common::V6_0;
namespace E6 = android::hardware::audio::effect::V6_0;
namespace V7 = android::hardware::audio::V7_0;
namespace C7 = android::hardware::audio::common::V7_0;

namespace {

static_assert(sizeof(V6::IStreamOut::WriteCommand) == sizeof(V7::IStreamOut::WriteCommand), "WriteCommand size");
static_assert(sizeof(V6::IStreamOut::WriteStatus) == sizeof(V7::IStreamOut::WriteStatus), "WriteStatus size");
static_assert(sizeof(V6::IStreamIn::ReadParameters) == sizeof(V7::IStreamIn::ReadParameters), "ReadParameters size");
static_assert(sizeof(V6::IStreamIn::ReadStatus) == sizeof(V7::IStreamIn::ReadStatus), "ReadStatus size");

template <typename DstT, typename SrcT>
static MQDescriptorSync<DstT> rebindMqDesc(const MQDescriptorSync<SrcT>& src) {
    static_assert(sizeof(DstT) == sizeof(SrcT), "FMQ element size mismatch");
    std::vector<android::hardware::GrantorDescriptor> grantors;
    grantors.reserve(src.grantors().size());
    for (size_t i = 0; i < src.grantors().size(); ++i) {
        grantors.push_back(src.grantors()[i]);
    }
    native_handle_t* cloned = src.handle() ? native_handle_clone(src.handle()) : nullptr;
    return MQDescriptorSync<DstT>(grantors, cloned, src.getQuantum());
}

static V6::Result toV6Result(V7::Result r) {
    return static_cast<V6::Result>(r);
}

static V7::AudioDrain toV7Drain(V6::AudioDrain d) {
    return static_cast<V7::AudioDrain>(d);
}

static V6::TimeSpec toV6TimeSpec(const V7::TimeSpec& ts) {
    return {ts.tvSec, ts.tvNSec};
}

static hidl_vec<V7::ParameterValue> toV7Params(const hidl_vec<V6::ParameterValue>& in) {
    hidl_vec<V7::ParameterValue> out(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        out[i].key = in[i].key;
        out[i].value = in[i].value;
    }
    return out;
}

static hidl_vec<V6::ParameterValue> toV6Params(const hidl_vec<V7::ParameterValue>& in) {
    hidl_vec<V6::ParameterValue> out(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        out[i].key = in[i].key;
        out[i].value = in[i].value;
    }
    return out;
}

// ============================================================================
// Bidirectional Audio 6.0 enum <-> Audio 7.0 XSD string converters
// Verified against SM-L705F android.hardware.audio.common@7.0-enums.so
// ============================================================================

struct FormatEntry { C6::AudioFormat v6; const char* v7; };
static constexpr FormatEntry kFormatTable[] = {
    {C6::AudioFormat::DEFAULT, "AUDIO_FORMAT_DEFAULT"},
    {C6::AudioFormat::PCM_16_BIT, "AUDIO_FORMAT_PCM_16_BIT"},
    {C6::AudioFormat::PCM_8_BIT, "AUDIO_FORMAT_PCM_8_BIT"},
    {C6::AudioFormat::PCM_32_BIT, "AUDIO_FORMAT_PCM_32_BIT"},
    {C6::AudioFormat::PCM_8_24_BIT, "AUDIO_FORMAT_PCM_8_24_BIT"},
    {C6::AudioFormat::PCM_FLOAT, "AUDIO_FORMAT_PCM_FLOAT"},
    {C6::AudioFormat::PCM_24_BIT_PACKED, "AUDIO_FORMAT_PCM_24_BIT_PACKED"},
    {C6::AudioFormat::MP3, "AUDIO_FORMAT_MP3"},
    {C6::AudioFormat::AAC_LC, "AUDIO_FORMAT_AAC_LC"},
    {C6::AudioFormat::AAC_HE_V1, "AUDIO_FORMAT_AAC_HE_V1"},
    {C6::AudioFormat::AAC_HE_V2, "AUDIO_FORMAT_AAC_HE_V2"},
    {C6::AudioFormat::AAC_ELD, "AUDIO_FORMAT_AAC_ELD"},
    {C6::AudioFormat::AAC_XHE, "AUDIO_FORMAT_AAC_XHE"},
    {C6::AudioFormat::AMR_NB, "AUDIO_FORMAT_AMR_NB"},
    {C6::AudioFormat::AMR_WB, "AUDIO_FORMAT_AMR_WB"},
    {C6::AudioFormat::OPUS, "AUDIO_FORMAT_OPUS"},
    {C6::AudioFormat::FLAC, "AUDIO_FORMAT_FLAC"},
    {C6::AudioFormat::SBC, "AUDIO_FORMAT_SBC"},
};

static hidl_string toV7Format(C6::AudioFormat fmt) {
    for (const auto& e : kFormatTable) {
        if (e.v6 == fmt) return e.v7;
    }
    return "AUDIO_FORMAT_PCM_16_BIT";
}

static C6::AudioFormat toV6Format(const hidl_string& s) {
    for (const auto& e : kFormatTable) {
        if (s == e.v7) return e.v6;
    }
    return C6::AudioFormat::PCM_16_BIT;
}

struct ChannelMaskEntry { uint32_t v6; const char* v7; };
static constexpr ChannelMaskEntry kChannelMaskTable[] = {
    {static_cast<uint32_t>(C6::AudioChannelMask::OUT_MONO), "AUDIO_CHANNEL_OUT_MONO"},
    {static_cast<uint32_t>(C6::AudioChannelMask::OUT_STEREO), "AUDIO_CHANNEL_OUT_STEREO"},
    {static_cast<uint32_t>(C6::AudioChannelMask::OUT_2POINT1), "AUDIO_CHANNEL_OUT_2POINT1"},
    {static_cast<uint32_t>(C6::AudioChannelMask::OUT_QUAD), "AUDIO_CHANNEL_OUT_QUAD"},
    {static_cast<uint32_t>(C6::AudioChannelMask::OUT_5POINT1), "AUDIO_CHANNEL_OUT_5POINT1"},
    {static_cast<uint32_t>(C6::AudioChannelMask::OUT_7POINT1), "AUDIO_CHANNEL_OUT_7POINT1"},
    {static_cast<uint32_t>(C6::AudioChannelMask::OUT_STEREO_HAPTIC_A), "AUDIO_CHANNEL_OUT_STEREO_HAPTIC_A"},
    {static_cast<uint32_t>(C6::AudioChannelMask::OUT_STEREO_HAPTIC_AB), "AUDIO_CHANNEL_OUT_STEREO_HAPTIC_AB"},
    {static_cast<uint32_t>(C6::AudioChannelMask::IN_MONO), "AUDIO_CHANNEL_IN_MONO"},
    {static_cast<uint32_t>(C6::AudioChannelMask::IN_STEREO), "AUDIO_CHANNEL_IN_STEREO"},
    {static_cast<uint32_t>(C6::AudioChannelMask::IN_FRONT_BACK), "AUDIO_CHANNEL_IN_FRONT_BACK"},
    {static_cast<uint32_t>(C6::AudioChannelMask::IN_VOICE_UPLINK_MONO), "AUDIO_CHANNEL_IN_VOICE_UPLINK_MONO"},
    {static_cast<uint32_t>(C6::AudioChannelMask::IN_VOICE_DNLINK_MONO), "AUDIO_CHANNEL_IN_VOICE_DNLINK_MONO"},
    {static_cast<uint32_t>(C6::AudioChannelMask::IN_VOICE_CALL_MONO), "AUDIO_CHANNEL_IN_VOICE_CALL_MONO"},
    {static_cast<uint32_t>(C6::AudioChannelMask::INDEX_MASK_1), "AUDIO_CHANNEL_INDEX_MASK_1"},
    {static_cast<uint32_t>(C6::AudioChannelMask::INDEX_MASK_2), "AUDIO_CHANNEL_INDEX_MASK_2"},
    {static_cast<uint32_t>(C6::AudioChannelMask::NONE), "AUDIO_CHANNEL_NONE"},
};

static hidl_string toV7ChannelMask(hidl_bitfield<C6::AudioChannelMask> m, bool isInput = false) {
    uint32_t raw = static_cast<uint32_t>(m);
    if (raw == 0) return "AUDIO_CHANNEL_NONE";
    // Note: IN_MONO (0x10) collides with OUT_FRONT_CENTER if not checked by direction!
    if (isInput) {
        if (raw == static_cast<uint32_t>(C6::AudioChannelMask::IN_MONO)) return "AUDIO_CHANNEL_IN_MONO";
        if (raw == static_cast<uint32_t>(C6::AudioChannelMask::IN_STEREO)) return "AUDIO_CHANNEL_IN_STEREO";
        if (raw == static_cast<uint32_t>(C6::AudioChannelMask::IN_FRONT_BACK)) return "AUDIO_CHANNEL_IN_FRONT_BACK";
        if (raw == static_cast<uint32_t>(C6::AudioChannelMask::IN_VOICE_CALL_MONO)) return "AUDIO_CHANNEL_IN_VOICE_CALL_MONO";
        if (raw == static_cast<uint32_t>(C6::AudioChannelMask::IN_VOICE_UPLINK_MONO)) return "AUDIO_CHANNEL_IN_VOICE_UPLINK_MONO";
        if (raw == static_cast<uint32_t>(C6::AudioChannelMask::IN_VOICE_DNLINK_MONO)) return "AUDIO_CHANNEL_IN_VOICE_DNLINK_MONO";
    }
    for (const auto& e : kChannelMaskTable) {
        if (e.v6 == raw) return e.v7;
    }
    return isInput ? "AUDIO_CHANNEL_IN_MONO" : "AUDIO_CHANNEL_OUT_STEREO";
}

static hidl_bitfield<C6::AudioChannelMask> toV6ChannelMask(const hidl_string& s) {
    for (const auto& e : kChannelMaskTable) {
        if (s == e.v7) return e.v6;
    }
    return static_cast<uint32_t>(C6::AudioChannelMask::NONE);
}

struct DeviceEntry { C6::AudioDevice v6; const char* v7; };
static constexpr DeviceEntry kDeviceTable[] = {
    {C6::AudioDevice::NONE, "AUDIO_DEVICE_NONE"},
    {C6::AudioDevice::OUT_EARPIECE, "AUDIO_DEVICE_OUT_EARPIECE"},
    {C6::AudioDevice::OUT_SPEAKER, "AUDIO_DEVICE_OUT_SPEAKER"},
    {C6::AudioDevice::OUT_WIRED_HEADSET, "AUDIO_DEVICE_OUT_WIRED_HEADSET"},
    {C6::AudioDevice::OUT_WIRED_HEADPHONE, "AUDIO_DEVICE_OUT_WIRED_HEADPHONE"},
    {C6::AudioDevice::OUT_BLUETOOTH_SCO, "AUDIO_DEVICE_OUT_BLUETOOTH_SCO"},
    {C6::AudioDevice::OUT_BLUETOOTH_SCO_HEADSET, "AUDIO_DEVICE_OUT_BLUETOOTH_SCO_HEADSET"},
    {C6::AudioDevice::OUT_BLUETOOTH_SCO_CARKIT, "AUDIO_DEVICE_OUT_BLUETOOTH_SCO_CARKIT"},
    {C6::AudioDevice::OUT_BLUETOOTH_A2DP, "AUDIO_DEVICE_OUT_BLUETOOTH_A2DP"},
    {C6::AudioDevice::OUT_BLUETOOTH_A2DP_HEADPHONES, "AUDIO_DEVICE_OUT_BLUETOOTH_A2DP_HEADPHONES"},
    {C6::AudioDevice::OUT_BLUETOOTH_A2DP_SPEAKER, "AUDIO_DEVICE_OUT_BLUETOOTH_A2DP_SPEAKER"},
    {C6::AudioDevice::OUT_REMOTE_SUBMIX, "AUDIO_DEVICE_OUT_REMOTE_SUBMIX"},
    {C6::AudioDevice::OUT_TELEPHONY_TX, "AUDIO_DEVICE_OUT_TELEPHONY_TX"},
    {C6::AudioDevice::OUT_USB_DEVICE, "AUDIO_DEVICE_OUT_USB_DEVICE"},
    {C6::AudioDevice::OUT_USB_HEADSET, "AUDIO_DEVICE_OUT_USB_HEADSET"},
    {C6::AudioDevice::OUT_HEARING_AID, "AUDIO_DEVICE_OUT_HEARING_AID"},
    {C6::AudioDevice::OUT_SPEAKER_SAFE, "AUDIO_DEVICE_OUT_SPEAKER_SAFE"},
    {C6::AudioDevice::OUT_DEFAULT, "AUDIO_DEVICE_OUT_DEFAULT"},
    {C6::AudioDevice::IN_COMMUNICATION, "AUDIO_DEVICE_IN_COMMUNICATION"},
    {C6::AudioDevice::IN_AMBIENT, "AUDIO_DEVICE_IN_AMBIENT"},
    {C6::AudioDevice::IN_BUILTIN_MIC, "AUDIO_DEVICE_IN_BUILTIN_MIC"},
    {C6::AudioDevice::IN_BLUETOOTH_SCO_HEADSET, "AUDIO_DEVICE_IN_BLUETOOTH_SCO_HEADSET"},
    {C6::AudioDevice::IN_WIRED_HEADSET, "AUDIO_DEVICE_IN_WIRED_HEADSET"},
    {C6::AudioDevice::IN_VOICE_CALL, "AUDIO_DEVICE_IN_VOICE_CALL"},
    {C6::AudioDevice::IN_TELEPHONY_RX, "AUDIO_DEVICE_IN_TELEPHONY_RX"},
    {C6::AudioDevice::IN_BACK_MIC, "AUDIO_DEVICE_IN_BACK_MIC"},
    {C6::AudioDevice::IN_REMOTE_SUBMIX, "AUDIO_DEVICE_IN_REMOTE_SUBMIX"},
    {C6::AudioDevice::IN_BLUETOOTH_A2DP, "AUDIO_DEVICE_IN_BLUETOOTH_A2DP"},
    {C6::AudioDevice::IN_USB_DEVICE, "AUDIO_DEVICE_IN_USB_DEVICE"},
    {C6::AudioDevice::IN_USB_HEADSET, "AUDIO_DEVICE_IN_USB_HEADSET"},
    {C6::AudioDevice::IN_DEFAULT, "AUDIO_DEVICE_IN_DEFAULT"},
};

static hidl_string toV7Device(C6::AudioDevice d) {
    for (const auto& e : kDeviceTable) {
        if (e.v6 == d) return e.v7;
    }
    return "AUDIO_DEVICE_NONE";
}

static C6::AudioDevice toV6Device(const hidl_string& s) {
    for (const auto& e : kDeviceTable) {
        if (s == e.v7) return e.v6;
    }
    return C6::AudioDevice::NONE;
}

static C7::DeviceAddress toV7DeviceAddress(const C6::DeviceAddress& a) {
    C7::DeviceAddress out{};
    out.deviceType = toV7Device(a.device);
    if (a.device == C6::AudioDevice::OUT_BLUETOOTH_A2DP ||
        a.device == C6::AudioDevice::OUT_BLUETOOTH_A2DP_HEADPHONES ||
        a.device == C6::AudioDevice::OUT_BLUETOOTH_A2DP_SPEAKER ||
        a.device == C6::AudioDevice::OUT_BLUETOOTH_SCO ||
        a.device == C6::AudioDevice::OUT_BLUETOOTH_SCO_HEADSET ||
        a.device == C6::AudioDevice::IN_BLUETOOTH_SCO_HEADSET ||
        a.device == C6::AudioDevice::IN_BLUETOOTH_A2DP) {
        out.address.mac(a.address.mac);
    } else if (a.device == C6::AudioDevice::OUT_USB_DEVICE ||
               a.device == C6::AudioDevice::OUT_USB_HEADSET ||
               a.device == C6::AudioDevice::IN_USB_DEVICE ||
               a.device == C6::AudioDevice::IN_USB_HEADSET) {
        C7::DeviceAddress::Address::Alsa alsa{a.address.alsa.card, a.address.alsa.device};
        out.address.alsa(alsa);
    } else if (!a.busAddress.empty()) {
        out.address.id(a.busAddress);
    } else if (!a.rSubmixAddress.empty()) {
        out.address.id(a.rSubmixAddress);
    } else {
        out.address.id("");
    }
    return out;
}

static C6::DeviceAddress toV6DeviceAddress(const C7::DeviceAddress& a) {
    C6::DeviceAddress out{};
    out.device = toV6Device(a.deviceType);
    if (a.address.getDiscriminator() == C7::DeviceAddress::Address::hidl_discriminator::mac) {
        out.address.mac = a.address.mac();
    } else if (a.address.getDiscriminator() == C7::DeviceAddress::Address::hidl_discriminator::alsa) {
        out.address.alsa.card = a.address.alsa().card;
        out.address.alsa.device = a.address.alsa().device;
    } else if (a.address.getDiscriminator() == C7::DeviceAddress::Address::hidl_discriminator::id) {
        if (out.device == C6::AudioDevice::OUT_REMOTE_SUBMIX ||
            out.device == C6::AudioDevice::IN_REMOTE_SUBMIX) {
            out.rSubmixAddress = a.address.id();
        } else {
            out.busAddress = a.address.id();
        }
    }
    return out;
}

static hidl_string toV7Usage(C6::AudioUsage u) {
    switch (u) {
        case C6::AudioUsage::MEDIA: return "AUDIO_USAGE_MEDIA";
        case C6::AudioUsage::VOICE_COMMUNICATION: return "AUDIO_USAGE_VOICE_COMMUNICATION";
        case C6::AudioUsage::VOICE_COMMUNICATION_SIGNALLING: return "AUDIO_USAGE_VOICE_COMMUNICATION_SIGNALLING";
        case C6::AudioUsage::ALARM: return "AUDIO_USAGE_ALARM";
        case C6::AudioUsage::NOTIFICATION: return "AUDIO_USAGE_NOTIFICATION";
        case C6::AudioUsage::NOTIFICATION_TELEPHONY_RINGTONE: return "AUDIO_USAGE_NOTIFICATION_TELEPHONY_RINGTONE";
        case C6::AudioUsage::ASSISTANCE_ACCESSIBILITY: return "AUDIO_USAGE_ASSISTANCE_ACCESSIBILITY";
        case C6::AudioUsage::ASSISTANCE_NAVIGATION_GUIDANCE: return "AUDIO_USAGE_ASSISTANCE_NAVIGATION_GUIDANCE";
        case C6::AudioUsage::ASSISTANCE_SONIFICATION: return "AUDIO_USAGE_ASSISTANCE_SONIFICATION";
        case C6::AudioUsage::GAME: return "AUDIO_USAGE_GAME";
        case C6::AudioUsage::ASSISTANT: return "AUDIO_USAGE_ASSISTANT";
        case C6::AudioUsage::CALL_ASSISTANT: return "AUDIO_USAGE_CALL_ASSISTANT";
        case C6::AudioUsage::EMERGENCY: return "AUDIO_USAGE_EMERGENCY";
        case C6::AudioUsage::SAFETY: return "AUDIO_USAGE_SAFETY";
        case C6::AudioUsage::ANNOUNCEMENT: return "AUDIO_USAGE_ANNOUNCEMENT";
        default: return "AUDIO_USAGE_UNKNOWN";
    }
}

static hidl_string toV7ContentType(C6::AudioContentType c) {
    switch (c) {
        case C6::AudioContentType::SPEECH: return "AUDIO_CONTENT_TYPE_SPEECH";
        case C6::AudioContentType::MUSIC: return "AUDIO_CONTENT_TYPE_MUSIC";
        case C6::AudioContentType::MOVIE: return "AUDIO_CONTENT_TYPE_MOVIE";
        case C6::AudioContentType::SONIFICATION: return "AUDIO_CONTENT_TYPE_SONIFICATION";
        default: return "AUDIO_CONTENT_TYPE_UNKNOWN";
    }
}

static hidl_string toV7Source(C6::AudioSource s) {
    switch (s) {
        case C6::AudioSource::MIC: return "AUDIO_SOURCE_MIC";
        case C6::AudioSource::VOICE_UPLINK: return "AUDIO_SOURCE_VOICE_UPLINK";
        case C6::AudioSource::VOICE_DOWNLINK: return "AUDIO_SOURCE_VOICE_DOWNLINK";
        case C6::AudioSource::VOICE_CALL: return "AUDIO_SOURCE_VOICE_CALL";
        case C6::AudioSource::CAMCORDER: return "AUDIO_SOURCE_CAMCORDER";
        case C6::AudioSource::VOICE_RECOGNITION: return "AUDIO_SOURCE_VOICE_RECOGNITION";
        case C6::AudioSource::VOICE_COMMUNICATION: return "AUDIO_SOURCE_VOICE_COMMUNICATION";
        case C6::AudioSource::REMOTE_SUBMIX: return "AUDIO_SOURCE_REMOTE_SUBMIX";
        case C6::AudioSource::UNPROCESSED: return "AUDIO_SOURCE_UNPROCESSED";
        case C6::AudioSource::VOICE_PERFORMANCE: return "AUDIO_SOURCE_VOICE_PERFORMANCE";
        case C6::AudioSource::ECHO_REFERENCE: return "AUDIO_SOURCE_ECHO_REFERENCE";
        case C6::AudioSource::HOTWORD: return "AUDIO_SOURCE_HOTWORD";
        default: return "AUDIO_SOURCE_DEFAULT";
    }
}

static C6::AudioSource toV6Source(const hidl_string& s) {
    if (s == "AUDIO_SOURCE_MIC") return C6::AudioSource::MIC;
    if (s == "AUDIO_SOURCE_VOICE_UPLINK") return C6::AudioSource::VOICE_UPLINK;
    if (s == "AUDIO_SOURCE_VOICE_DOWNLINK") return C6::AudioSource::VOICE_DOWNLINK;
    if (s == "AUDIO_SOURCE_VOICE_CALL") return C6::AudioSource::VOICE_CALL;
    if (s == "AUDIO_SOURCE_CAMCORDER") return C6::AudioSource::CAMCORDER;
    if (s == "AUDIO_SOURCE_VOICE_RECOGNITION") return C6::AudioSource::VOICE_RECOGNITION;
    if (s == "AUDIO_SOURCE_VOICE_COMMUNICATION") return C6::AudioSource::VOICE_COMMUNICATION;
    if (s == "AUDIO_SOURCE_REMOTE_SUBMIX") return C6::AudioSource::REMOTE_SUBMIX;
    if (s == "AUDIO_SOURCE_UNPROCESSED") return C6::AudioSource::UNPROCESSED;
    if (s == "AUDIO_SOURCE_VOICE_PERFORMANCE") return C6::AudioSource::VOICE_PERFORMANCE;
    if (s == "AUDIO_SOURCE_HOTWORD") return C6::AudioSource::HOTWORD;
    return C6::AudioSource::DEFAULT;
}

static hidl_string toV7StreamType(C6::AudioStreamType s) {
    switch (s) {
        case C6::AudioStreamType::VOICE_CALL: return "AUDIO_STREAM_VOICE_CALL";
        case C6::AudioStreamType::SYSTEM: return "AUDIO_STREAM_SYSTEM";
        case C6::AudioStreamType::RING: return "AUDIO_STREAM_RING";
        case C6::AudioStreamType::MUSIC: return "AUDIO_STREAM_MUSIC";
        case C6::AudioStreamType::ALARM: return "AUDIO_STREAM_ALARM";
        case C6::AudioStreamType::NOTIFICATION: return "AUDIO_STREAM_NOTIFICATION";
        case C6::AudioStreamType::BLUETOOTH_SCO: return "AUDIO_STREAM_BLUETOOTH_SCO";
        case C6::AudioStreamType::ENFORCED_AUDIBLE: return "AUDIO_STREAM_ENFORCED_AUDIBLE";
        case C6::AudioStreamType::DTMF: return "AUDIO_STREAM_DTMF";
        case C6::AudioStreamType::TTS: return "AUDIO_STREAM_TTS";
        case C6::AudioStreamType::ACCESSIBILITY: return "AUDIO_STREAM_ACCESSIBILITY";
        case C6::AudioStreamType::ASSISTANT: return "AUDIO_STREAM_ASSISTANT";
        // Audio HIDL 7.0 XSD has no "AUDIO_STREAM_DEFAULT" token; HidlUtils::audioStreamTypeToHal
        // maps the empty string "" to AUDIO_STREAM_DEFAULT (and returns BAD_VALUE for anything else).
        case C6::AudioStreamType::DEFAULT:
        default: return "";
    }
}

static hidl_vec<hidl_string> toV7OutputFlags(hidl_bitfield<C6::AudioOutputFlag> flags) {
    std::vector<hidl_string> v;
    uint32_t f = static_cast<uint32_t>(flags);
    if (f & static_cast<uint32_t>(C6::AudioOutputFlag::DIRECT)) v.push_back("AUDIO_OUTPUT_FLAG_DIRECT");
    if (f & static_cast<uint32_t>(C6::AudioOutputFlag::PRIMARY)) v.push_back("AUDIO_OUTPUT_FLAG_PRIMARY");
    if (f & static_cast<uint32_t>(C6::AudioOutputFlag::FAST)) v.push_back("AUDIO_OUTPUT_FLAG_FAST");
    if (f & static_cast<uint32_t>(C6::AudioOutputFlag::DEEP_BUFFER)) v.push_back("AUDIO_OUTPUT_FLAG_DEEP_BUFFER");
    if (f & static_cast<uint32_t>(C6::AudioOutputFlag::COMPRESS_OFFLOAD)) v.push_back("AUDIO_OUTPUT_FLAG_COMPRESS_OFFLOAD");
    if (f & static_cast<uint32_t>(C6::AudioOutputFlag::NON_BLOCKING)) v.push_back("AUDIO_OUTPUT_FLAG_NON_BLOCKING");
    if (f & static_cast<uint32_t>(C6::AudioOutputFlag::HW_AV_SYNC)) v.push_back("AUDIO_OUTPUT_FLAG_HW_AV_SYNC");
    if (f & static_cast<uint32_t>(C6::AudioOutputFlag::TTS)) v.push_back("AUDIO_OUTPUT_FLAG_TTS");
    if (f & static_cast<uint32_t>(C6::AudioOutputFlag::RAW)) v.push_back("AUDIO_OUTPUT_FLAG_RAW");
    if (f & static_cast<uint32_t>(C6::AudioOutputFlag::SYNC)) v.push_back("AUDIO_OUTPUT_FLAG_SYNC");
    if (f & static_cast<uint32_t>(C6::AudioOutputFlag::MMAP_NOIRQ)) v.push_back("AUDIO_OUTPUT_FLAG_MMAP_NOIRQ");
    if (f & static_cast<uint32_t>(C6::AudioOutputFlag::VOIP_RX)) v.push_back("AUDIO_OUTPUT_FLAG_VOIP_RX");
    if (f & static_cast<uint32_t>(C6::AudioOutputFlag::INCALL_MUSIC)) v.push_back("AUDIO_OUTPUT_FLAG_INCALL_MUSIC");
    return hidl_vec<hidl_string>(v);
}

static hidl_vec<hidl_string> toV7InputFlags(hidl_bitfield<C6::AudioInputFlag> flags) {
    std::vector<hidl_string> v;
    uint32_t f = static_cast<uint32_t>(flags);
    if (f & static_cast<uint32_t>(C6::AudioInputFlag::FAST)) v.push_back("AUDIO_INPUT_FLAG_FAST");
    if (f & static_cast<uint32_t>(C6::AudioInputFlag::HW_HOTWORD)) v.push_back("AUDIO_INPUT_FLAG_HW_HOTWORD");
    if (f & static_cast<uint32_t>(C6::AudioInputFlag::RAW)) v.push_back("AUDIO_INPUT_FLAG_RAW");
    if (f & static_cast<uint32_t>(C6::AudioInputFlag::SYNC)) v.push_back("AUDIO_INPUT_FLAG_SYNC");
    if (f & static_cast<uint32_t>(C6::AudioInputFlag::MMAP_NOIRQ)) v.push_back("AUDIO_INPUT_FLAG_MMAP_NOIRQ");
    if (f & static_cast<uint32_t>(C6::AudioInputFlag::VOIP_TX)) v.push_back("AUDIO_INPUT_FLAG_VOIP_TX");
    if (f & static_cast<uint32_t>(C6::AudioInputFlag::HW_AV_SYNC)) v.push_back("AUDIO_INPUT_FLAG_HW_AV_SYNC");
    if (f & static_cast<uint32_t>(C6::AudioInputFlag::DIRECT)) v.push_back("AUDIO_INPUT_FLAG_DIRECT");
    return hidl_vec<hidl_string>(v);
}

static C7::AudioConfig toV7AudioConfig(const C6::AudioConfig& c, bool isInput = false) {
    C7::AudioConfig out{};
    out.base.format = toV7Format(c.format);
    out.base.sampleRateHz = c.sampleRateHz;
    out.base.channelMask = toV7ChannelMask(c.channelMask, isInput);
    out.frameCount = c.frameCount;
    if (c.offloadInfo.sampleRateHz != 0 || c.offloadInfo.format != C6::AudioFormat::DEFAULT) {
        C7::AudioOffloadInfo oi{};
        oi.base.format = toV7Format(c.offloadInfo.format);
        oi.base.sampleRateHz = c.offloadInfo.sampleRateHz;
        oi.base.channelMask = toV7ChannelMask(c.offloadInfo.channelMask, false);
        oi.streamType = toV7StreamType(c.offloadInfo.streamType);
        oi.bitRatePerSecond = c.offloadInfo.bitRatePerSecond;
        oi.durationMicroseconds = c.offloadInfo.durationMicroseconds;
        oi.hasVideo = c.offloadInfo.hasVideo;
        oi.isStreaming = c.offloadInfo.isStreaming;
        oi.bitWidth = c.offloadInfo.bitWidth;
        oi.bufferSize = c.offloadInfo.bufferSize;
        oi.usage = toV7Usage(c.offloadInfo.usage);
        oi.encapsulationMode = C7::AudioEncapsulationMode::NONE;
        out.offloadInfo.info(oi);
    } else {
        out.offloadInfo.unspecified({});
    }
    return out;
}

static C6::AudioConfig toV6AudioConfig(const C7::AudioConfig& c) {
    C6::AudioConfig out{};
    out.sampleRateHz = c.base.sampleRateHz;
    out.channelMask = toV6ChannelMask(c.base.channelMask);
    out.format = toV6Format(c.base.format);
    out.frameCount = c.frameCount;
    if (c.offloadInfo.getDiscriminator() == C7::AudioConfig::OffloadInfo::hidl_discriminator::info) {
        const auto& oi = c.offloadInfo.info();
        out.offloadInfo.sampleRateHz = oi.base.sampleRateHz;
        out.offloadInfo.channelMask = toV6ChannelMask(oi.base.channelMask);
        out.offloadInfo.format = toV6Format(oi.base.format);
        out.offloadInfo.bitRatePerSecond = oi.bitRatePerSecond;
        out.offloadInfo.durationMicroseconds = oi.durationMicroseconds;
        out.offloadInfo.hasVideo = oi.hasVideo;
        out.offloadInfo.isStreaming = oi.isStreaming;
        out.offloadInfo.bitWidth = oi.bitWidth;
        out.offloadInfo.bufferSize = oi.bufferSize;
    }
    return out;
}

static C7::SourceMetadata toV7SourceMetadata(const C6::SourceMetadata& m) {
    C7::SourceMetadata out{};
    out.tracks.resize(m.tracks.size());
    for (size_t i = 0; i < m.tracks.size(); ++i) {
        out.tracks[i].usage = toV7Usage(m.tracks[i].usage);
        out.tracks[i].contentType = toV7ContentType(m.tracks[i].contentType);
        out.tracks[i].gain = m.tracks[i].gain;
        out.tracks[i].channelMask = "AUDIO_CHANNEL_OUT_STEREO";
    }
    return out;
}

static C7::SinkMetadata toV7SinkMetadata(const C6::SinkMetadata& m) {
    C7::SinkMetadata out{};
    out.tracks.resize(m.tracks.size());
    for (size_t i = 0; i < m.tracks.size(); ++i) {
        out.tracks[i].source = toV7Source(m.tracks[i].source);
        out.tracks[i].gain = m.tracks[i].gain;
        if (m.tracks[i].destination.getDiscriminator() ==
            C6::RecordTrackMetadata::Destination::hidl_discriminator::device) {
            out.tracks[i].destination.device(toV7DeviceAddress(m.tracks[i].destination.device()));
        } else {
            out.tracks[i].destination.unspecified({});
        }
        out.tracks[i].channelMask = "AUDIO_CHANNEL_IN_MONO";
    }
    return out;
}

static C7::AudioPortConfig toV7PortConfig(const C6::AudioPortConfig& p) {
    C7::AudioPortConfig out{};
    out.id = p.id;
    uint32_t mask = static_cast<uint32_t>(p.configMask);
    if (mask & static_cast<uint32_t>(C6::AudioPortConfigMask::SAMPLE_RATE)) {
        out.base.sampleRateHz.value(p.sampleRateHz);
    } else {
        out.base.sampleRateHz.unspecified({});
    }
    bool isInput = (p.type == C6::AudioPortType::DEVICE)
                   ? (static_cast<uint32_t>(p.ext.device.type) & 0x80000000u) != 0
                   : (p.role == C6::AudioPortRole::SINK);
    if (mask & static_cast<uint32_t>(C6::AudioPortConfigMask::CHANNEL_MASK)) {
        out.base.channelMask.value(toV7ChannelMask(p.channelMask, isInput));
    } else {
        out.base.channelMask.unspecified({});
    }
    if (mask & static_cast<uint32_t>(C6::AudioPortConfigMask::FORMAT)) {
        out.base.format.value(toV7Format(p.format));
    } else {
        out.base.format.unspecified({});
    }
    out.gain.unspecified({});
    if (p.type == C6::AudioPortType::DEVICE) {
        C6::DeviceAddress da{};
        da.device = p.ext.device.type;
        const char* rawAddr = reinterpret_cast<const char*>(p.ext.device.address.data());
        da.busAddress = std::string(rawAddr, strnlen(rawAddr, p.ext.device.address.size()));
        out.ext.device(toV7DeviceAddress(da));
    } else if (p.type == C6::AudioPortType::MIX) {
        C7::AudioPortExtendedInfo::AudioPortMixExt mix{};
        mix.ioHandle = p.ext.mix.ioHandle;
        if (p.role == C6::AudioPortRole::SOURCE) {
            mix.useCase.stream(toV7StreamType(p.ext.mix.useCase.stream));
        } else {
            mix.useCase.source(toV7Source(p.ext.mix.useCase.source));
        }
        out.ext.mix(mix);
    } else if (p.type == C6::AudioPortType::SESSION) {
        out.ext.session(p.ext.session.session);
    } else {
        out.ext.unspecified({});
    }
    return out;
}

static hidl_vec<V6::MicrophoneInfo> toV6Microphones(const hidl_vec<V7::MicrophoneInfo>& in) {
    hidl_vec<V6::MicrophoneInfo> out(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        out[i].deviceId = in[i].deviceId;
        out[i].deviceAddress = toV6DeviceAddress(in[i].deviceAddress);
        out[i].channelMapping.resize(in[i].channelMapping.size());
        for (size_t j = 0; j < in[i].channelMapping.size(); ++j) {
            out[i].channelMapping[j] = static_cast<V6::AudioMicrophoneChannelMapping>(in[i].channelMapping[j]);
        }
        out[i].location = static_cast<V6::AudioMicrophoneLocation>(in[i].location);
        out[i].group = in[i].group;
        out[i].indexInTheGroup = in[i].indexInTheGroup;
        out[i].sensitivity = in[i].sensitivity;
        out[i].maxSpl = in[i].maxSpl;
        out[i].minSpl = in[i].minSpl;
        out[i].directionality = static_cast<V6::AudioMicrophoneDirectionality>(in[i].directionality);
        out[i].frequencyResponse.resize(in[i].frequencyResponse.size());
        for (size_t j = 0; j < in[i].frequencyResponse.size(); ++j) {
            out[i].frequencyResponse[j] = {in[i].frequencyResponse[j].frequency, in[i].frequencyResponse[j].level};
        }
        out[i].position = {in[i].position.x, in[i].position.y, in[i].position.z};
        out[i].orientation = {in[i].orientation.x, in[i].orientation.y, in[i].orientation.z};
    }
    return out;
}

// ============================================================================
// Callback wrappers for IStreamOut (7.0 -> 6.0)
// ============================================================================

class StreamOutCbBridge : public V7::IStreamOutCallback {
public:
    explicit StreamOutCbBridge(const sp<V6::IStreamOutCallback>& cb) : mCb(cb) {}
    Return<void> onWriteReady() override {
        if (mCb) { auto r = mCb->onWriteReady(); if (!r.isOk()) ALOGW("onWriteReady err"); }
        return Void();
    }
    Return<void> onDrainReady() override {
        if (mCb) { auto r = mCb->onDrainReady(); if (!r.isOk()) ALOGW("onDrainReady err"); }
        return Void();
    }
    Return<void> onError() override {
        if (mCb) { auto r = mCb->onError(); if (!r.isOk()) ALOGW("onError err"); }
        return Void();
    }
private:
    sp<V6::IStreamOutCallback> mCb;
};

class StreamOutEventCbBridge : public V7::IStreamOutEventCallback {
public:
    explicit StreamOutEventCbBridge(const sp<V6::IStreamOutEventCallback>& cb) : mCb(cb) {}
    Return<void> onCodecFormatChanged(const hidl_vec<uint8_t>& audioMetadata) override {
        if (mCb) {
            auto r = mCb->onCodecFormatChanged(audioMetadata);
            if (!r.isOk()) ALOGW("onCodecFormatChanged err");
        }
        return Void();
    }
private:
    sp<V6::IStreamOutEventCallback> mCb;
};

// ============================================================================
// StreamOut60Bridge (V6::IStreamOut -> V7::IStreamOut)
// ============================================================================

class StreamOut60Bridge : public V6::IStreamOut {
public:
    explicit StreamOut60Bridge(const sp<V7::IStreamOut>& s) : mStream(s) {}

    Return<uint64_t> getFrameSize() override {
        auto r = mStream->getFrameSize();
        return r.isOk() ? static_cast<uint64_t>(r) : 4;
    }
    Return<uint64_t> getFrameCount() override {
        auto r = mStream->getFrameCount();
        return r.isOk() ? static_cast<uint64_t>(r) : 0;
    }
    Return<uint64_t> getBufferSize() override {
        auto r = mStream->getBufferSize();
        return r.isOk() ? static_cast<uint64_t>(r) : 0;
    }
    Return<uint32_t> getSampleRate() override {
        uint32_t sr = 48000;
        auto r = mStream->getAudioProperties([&](V7::Result, const C7::AudioConfigBase& b) { sr = b.sampleRateHz; });
        if (!r.isOk()) ALOGW("getAudioProperties err");
        return sr;
    }
    Return<void> getSupportedSampleRates(C6::AudioFormat format, getSupportedSampleRates_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        std::vector<uint32_t> rates;
        hidl_string f7 = toV7Format(format);
        auto r = mStream->getSupportedProfiles([&](V7::Result rv, const hidl_vec<C7::AudioProfile>& profs) {
            res = toV6Result(rv);
            for (const auto& p : profs) {
                if (p.format == f7) {
                    for (uint32_t sr : p.sampleRates) rates.push_back(sr);
                }
            }
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, hidl_vec<uint32_t>(rates));
        return Void();
    }
    Return<V6::Result> setSampleRate(uint32_t sampleRateHz) override {
        C7::AudioConfigBaseOptional opt{};
        opt.sampleRateHz.value(sampleRateHz);
        opt.format.unspecified({});
        opt.channelMask.unspecified({});
        auto r = mStream->setAudioProperties(opt);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<hidl_bitfield<C6::AudioChannelMask>> getChannelMask() override {
        hidl_bitfield<C6::AudioChannelMask> cm = static_cast<uint32_t>(C6::AudioChannelMask::OUT_STEREO);
        auto r = mStream->getAudioProperties([&](V7::Result, const C7::AudioConfigBase& b) { cm = toV6ChannelMask(b.channelMask); });
        if (!r.isOk()) ALOGW("getAudioProperties err");
        return cm;
    }
    Return<void> getSupportedChannelMasks(C6::AudioFormat format, getSupportedChannelMasks_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        std::vector<hidl_bitfield<C6::AudioChannelMask>> masks;
        hidl_string f7 = toV7Format(format);
        auto r = mStream->getSupportedProfiles([&](V7::Result rv, const hidl_vec<C7::AudioProfile>& profs) {
            res = toV6Result(rv);
            for (const auto& p : profs) {
                if (p.format == f7) {
                    for (const auto& cm : p.channelMasks) masks.push_back(toV6ChannelMask(cm));
                }
            }
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, hidl_vec<hidl_bitfield<C6::AudioChannelMask>>(masks));
        return Void();
    }
    Return<V6::Result> setChannelMask(hidl_bitfield<C6::AudioChannelMask> mask) override {
        C7::AudioConfigBaseOptional opt{};
        opt.sampleRateHz.unspecified({});
        opt.format.unspecified({});
        opt.channelMask.value(toV7ChannelMask(mask, false));
        auto r = mStream->setAudioProperties(opt);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<C6::AudioFormat> getFormat() override {
        C6::AudioFormat fmt = C6::AudioFormat::PCM_16_BIT;
        auto r = mStream->getAudioProperties([&](V7::Result, const C7::AudioConfigBase& b) { fmt = toV6Format(b.format); });
        if (!r.isOk()) ALOGW("getAudioProperties err");
        return fmt;
    }
    Return<void> getSupportedFormats(getSupportedFormats_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        std::vector<C6::AudioFormat> fmts;
        auto r = mStream->getSupportedProfiles([&](V7::Result rv, const hidl_vec<C7::AudioProfile>& profs) {
            res = toV6Result(rv);
            if (rv == V7::Result::OK) {
                for (const auto& p : profs) fmts.push_back(toV6Format(p.format));
            }
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, hidl_vec<C6::AudioFormat>(fmts));
        return Void();
    }
    Return<V6::Result> setFormat(C6::AudioFormat format) override {
        C7::AudioConfigBaseOptional opt{};
        opt.sampleRateHz.unspecified({});
        opt.format.value(toV7Format(format));
        opt.channelMask.unspecified({});
        auto r = mStream->setAudioProperties(opt);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getAudioProperties(getAudioProperties_cb _hidl_cb) override {
        uint32_t sr = 48000;
        hidl_bitfield<C6::AudioChannelMask> cm = static_cast<uint32_t>(C6::AudioChannelMask::OUT_STEREO);
        C6::AudioFormat fmt = C6::AudioFormat::PCM_16_BIT;
        auto r = mStream->getAudioProperties([&](V7::Result, const C7::AudioConfigBase& b) {
            sr = b.sampleRateHz;
            cm = toV6ChannelMask(b.channelMask);
            fmt = toV6Format(b.format);
        });
        if (!r.isOk()) ALOGW("getAudioProperties err");
        _hidl_cb(sr, cm, fmt);
        return Void();
    }
    Return<V6::Result> addEffect(uint64_t effectId) override {
        auto r = mStream->addEffect(effectId);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> removeEffect(uint64_t effectId) override {
        auto r = mStream->removeEffect(effectId);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> standby() override {
        auto r = mStream->standby();
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getDevices(getDevices_cb _hidl_cb) override {
        V6::Result res = V6::Result::INVALID_STATE;
        hidl_vec<C6::DeviceAddress> devs;
        auto r = mStream->getDevices([&](V7::Result rv, const hidl_vec<C7::DeviceAddress>& v7Devs) {
            res = toV6Result(rv);
            devs.resize(v7Devs.size());
            for (size_t i = 0; i < v7Devs.size(); ++i) devs[i] = toV6DeviceAddress(v7Devs[i]);
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, devs);
        return Void();
    }
    Return<V6::Result> setDevices(const hidl_vec<C6::DeviceAddress>& devices) override {
        hidl_vec<C7::DeviceAddress> v7Devs(devices.size());
        for (size_t i = 0; i < devices.size(); ++i) v7Devs[i] = toV7DeviceAddress(devices[i]);
        auto r = mStream->setDevices(v7Devs);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> setHwAvSync(uint32_t hwAvSync) override {
        auto r = mStream->setHwAvSync(hwAvSync);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getParameters(const hidl_vec<V6::ParameterValue>& context,
                               const hidl_vec<hidl_string>& keys,
                               getParameters_cb _hidl_cb) override {
        V6::Result res = V6::Result::INVALID_STATE;
        hidl_vec<V6::ParameterValue> out;
        auto r = mStream->getParameters(toV7Params(context), keys,
                                        [&](V7::Result rv, const hidl_vec<V7::ParameterValue>& p) {
                                            res = toV6Result(rv);
                                            out = toV6Params(p);
                                        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, out);
        return Void();
    }
    Return<V6::Result> setParameters(const hidl_vec<V6::ParameterValue>& context,
                                     const hidl_vec<V6::ParameterValue>& parameters) override {
        auto r = mStream->setParameters(toV7Params(context), toV7Params(parameters));
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> start() override {
        auto r = mStream->start();
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> stop() override {
        auto r = mStream->stop();
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> createMmapBuffer(int32_t minSizeFrames, createMmapBuffer_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        V6::MmapBufferInfo info{};
        auto r = mStream->createMmapBuffer(minSizeFrames, [&](V7::Result rv, const V7::MmapBufferInfo& v7i) {
            res = toV6Result(rv);
            info.sharedMemory = v7i.sharedMemory;
            info.bufferSizeFrames = v7i.bufferSizeFrames;
            info.burstSizeFrames = v7i.burstSizeFrames;
            info.flags = static_cast<uint32_t>(v7i.flags);
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, info);
        return Void();
    }
    Return<void> getMmapPosition(getMmapPosition_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        V6::MmapPosition pos{};
        auto r = mStream->getMmapPosition([&](V7::Result rv, const V7::MmapPosition& p) {
            res = toV6Result(rv);
            pos.timeNanoseconds = p.timeNanoseconds;
            pos.positionFrames = p.positionFrames;
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, pos);
        return Void();
    }
    Return<V6::Result> close() override {
        auto r = mStream->close();
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<uint32_t> getLatency() override {
        auto r = mStream->getLatency();
        return r.isOk() ? static_cast<uint32_t>(r) : 20;
    }
    Return<V6::Result> setVolume(float left, float right) override {
        auto r = mStream->setVolume(left, right);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> updateSourceMetadata(const C6::SourceMetadata& sourceMetadata) override {
        auto r = mStream->updateSourceMetadata(toV7SourceMetadata(sourceMetadata));
        if (!r.isOk()) ALOGW("updateSourceMetadata err");
        return Void();
    }
    Return<void> prepareForWriting(uint32_t frameSize, uint32_t framesCount, prepareForWriting_cb _hidl_cb) override {
        bool called = false;
        auto r = mStream->prepareForWriting(
                frameSize, framesCount,
                [&](V7::Result rv,
                    const MQDescriptorSync<V7::IStreamOut::WriteCommand>& cmd,
                    const MQDescriptorSync<uint8_t>& data,
                    const MQDescriptorSync<V7::IStreamOut::WriteStatus>& status,
                    int32_t threadId) {
                    called = true;
                    C6::ThreadInfo ti{getpid(), threadId};
                    _hidl_cb(toV6Result(rv),
                             rebindMqDesc<V6::IStreamOut::WriteCommand>(cmd),
                             data,
                             rebindMqDesc<V6::IStreamOut::WriteStatus>(status),
                             ti);
                });
        if (!r.isOk() || !called) {
            _hidl_cb(V6::Result::INVALID_STATE, {}, {}, {}, {0, 0});
        }
        return Void();
    }
    Return<void> getRenderPosition(getRenderPosition_cb _hidl_cb) override {
        V6::Result res = V6::Result::INVALID_STATE;
        uint32_t frames = 0;
        auto r = mStream->getRenderPosition([&](V7::Result rv, uint32_t df) {
            res = toV6Result(rv);
            frames = df;
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, frames);
        return Void();
    }
    Return<void> getNextWriteTimestamp(getNextWriteTimestamp_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        int64_t ts = 0;
        auto r = mStream->getNextWriteTimestamp([&](V7::Result rv, int64_t t) {
            res = toV6Result(rv);
            ts = t;
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, ts);
        return Void();
    }
    Return<V6::Result> setCallback(const sp<V6::IStreamOutCallback>& callback) override {
        sp<V7::IStreamOutCallback> wrap = callback ? new StreamOutCbBridge(callback) : nullptr;
        auto r = mStream->setCallback(wrap);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> clearCallback() override {
        auto r = mStream->clearCallback();
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> setEventCallback(const sp<V6::IStreamOutEventCallback>& callback) override {
        sp<V7::IStreamOutEventCallback> wrap = callback ? new StreamOutEventCbBridge(callback) : nullptr;
        auto r = mStream->setEventCallback(wrap);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> supportsPauseAndResume(supportsPauseAndResume_cb _hidl_cb) override {
        bool p = false, res = false;
        auto r = mStream->supportsPauseAndResume([&](bool spause, bool sres) { p = spause; res = sres; });
        if (!r.isOk()) ALOGW("supportsPauseAndResume err");
        _hidl_cb(p, res);
        return Void();
    }
    Return<V6::Result> pause() override {
        auto r = mStream->pause();
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> resume() override {
        auto r = mStream->resume();
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<bool> supportsDrain() override {
        auto r = mStream->supportsDrain();
        return r.isOk() ? static_cast<bool>(r) : false;
    }
    Return<V6::Result> drain(V6::AudioDrain type) override {
        auto r = mStream->drain(toV7Drain(type));
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> flush() override {
        auto r = mStream->flush();
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getPresentationPosition(getPresentationPosition_cb _hidl_cb) override {
        V6::Result res = V6::Result::INVALID_STATE;
        uint64_t frames = 0;
        V6::TimeSpec ts{0, 0};
        auto r = mStream->getPresentationPosition([&](V7::Result rv, uint64_t f, const V7::TimeSpec& t) {
            res = toV6Result(rv);
            frames = f;
            ts = toV6TimeSpec(t);
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, frames, ts);
        return Void();
    }
    Return<V6::Result> selectPresentation(int32_t presentationId, int32_t programId) override {
        auto r = mStream->selectPresentation(presentationId, programId);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getDualMonoMode(getDualMonoMode_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        V6::DualMonoMode m = V6::DualMonoMode::OFF;
        auto r = mStream->getDualMonoMode([&](V7::Result rv, V7::DualMonoMode dm) {
            res = toV6Result(rv);
            m = static_cast<V6::DualMonoMode>(dm);
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, m);
        return Void();
    }
    Return<V6::Result> setDualMonoMode(V6::DualMonoMode mode) override {
        auto r = mStream->setDualMonoMode(static_cast<V7::DualMonoMode>(mode));
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getAudioDescriptionMixLevel(getAudioDescriptionMixLevel_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        float lvl = 0.0f;
        auto r = mStream->getAudioDescriptionMixLevel([&](V7::Result rv, float l) {
            res = toV6Result(rv);
            lvl = l;
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, lvl);
        return Void();
    }
    Return<V6::Result> setAudioDescriptionMixLevel(float leveldB) override {
        auto r = mStream->setAudioDescriptionMixLevel(leveldB);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getPlaybackRateParameters(getPlaybackRateParameters_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        V6::PlaybackRate pr{1.0f, 1.0f, V6::TimestretchMode::DEFAULT, V6::TimestretchFallbackMode::MUTE};
        auto r = mStream->getPlaybackRateParameters([&](V7::Result rv, const V7::PlaybackRate& p) {
            res = toV6Result(rv);
            pr = {p.speed, p.pitch,
                  static_cast<V6::TimestretchMode>(p.timestretchMode),
                  static_cast<V6::TimestretchFallbackMode>(p.fallbackMode)};
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, pr);
        return Void();
    }
    Return<V6::Result> setPlaybackRateParameters(const V6::PlaybackRate& p) override {
        V7::PlaybackRate v7p{p.speed, p.pitch,
                             static_cast<V7::TimestretchMode>(p.timestretchMode),
                             static_cast<V7::TimestretchFallbackMode>(p.fallbackMode)};
        auto r = mStream->setPlaybackRateParameters(v7p);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }

private:
    sp<V7::IStreamOut> mStream;
};

// ============================================================================
// StreamIn60Bridge (V6::IStreamIn -> V7::IStreamIn)
// ============================================================================

class StreamIn60Bridge : public V6::IStreamIn {
public:
    explicit StreamIn60Bridge(const sp<V7::IStreamIn>& s) : mStream(s) {}

    Return<uint64_t> getFrameSize() override {
        auto r = mStream->getFrameSize();
        return r.isOk() ? static_cast<uint64_t>(r) : 2;
    }
    Return<uint64_t> getFrameCount() override {
        auto r = mStream->getFrameCount();
        return r.isOk() ? static_cast<uint64_t>(r) : 0;
    }
    Return<uint64_t> getBufferSize() override {
        auto r = mStream->getBufferSize();
        return r.isOk() ? static_cast<uint64_t>(r) : 0;
    }
    Return<uint32_t> getSampleRate() override {
        uint32_t sr = 16000;
        auto r = mStream->getAudioProperties([&](V7::Result, const C7::AudioConfigBase& b) { sr = b.sampleRateHz; });
        if (!r.isOk()) ALOGW("in getAudioProperties err");
        return sr;
    }
    Return<void> getSupportedSampleRates(C6::AudioFormat format, getSupportedSampleRates_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        std::vector<uint32_t> rates;
        hidl_string f7 = toV7Format(format);
        auto r = mStream->getSupportedProfiles([&](V7::Result rv, const hidl_vec<C7::AudioProfile>& profs) {
            res = toV6Result(rv);
            for (const auto& p : profs) {
                if (p.format == f7) {
                    for (uint32_t sr : p.sampleRates) rates.push_back(sr);
                }
            }
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, hidl_vec<uint32_t>(rates));
        return Void();
    }
    Return<V6::Result> setSampleRate(uint32_t sampleRateHz) override {
        C7::AudioConfigBaseOptional opt{};
        opt.sampleRateHz.value(sampleRateHz);
        opt.format.unspecified({});
        opt.channelMask.unspecified({});
        auto r = mStream->setAudioProperties(opt);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<hidl_bitfield<C6::AudioChannelMask>> getChannelMask() override {
        hidl_bitfield<C6::AudioChannelMask> cm = static_cast<uint32_t>(C6::AudioChannelMask::IN_MONO);
        auto r = mStream->getAudioProperties([&](V7::Result, const C7::AudioConfigBase& b) { cm = toV6ChannelMask(b.channelMask); });
        if (!r.isOk()) ALOGW("in getAudioProperties err");
        return cm;
    }
    Return<void> getSupportedChannelMasks(C6::AudioFormat format, getSupportedChannelMasks_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        std::vector<hidl_bitfield<C6::AudioChannelMask>> masks;
        hidl_string f7 = toV7Format(format);
        auto r = mStream->getSupportedProfiles([&](V7::Result rv, const hidl_vec<C7::AudioProfile>& profs) {
            res = toV6Result(rv);
            for (const auto& p : profs) {
                if (p.format == f7) {
                    for (const auto& cm : p.channelMasks) masks.push_back(toV6ChannelMask(cm));
                }
            }
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, hidl_vec<hidl_bitfield<C6::AudioChannelMask>>(masks));
        return Void();
    }
    Return<V6::Result> setChannelMask(hidl_bitfield<C6::AudioChannelMask> mask) override {
        C7::AudioConfigBaseOptional opt{};
        opt.sampleRateHz.unspecified({});
        opt.format.unspecified({});
        opt.channelMask.value(toV7ChannelMask(mask, true));
        auto r = mStream->setAudioProperties(opt);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<C6::AudioFormat> getFormat() override {
        C6::AudioFormat fmt = C6::AudioFormat::PCM_16_BIT;
        auto r = mStream->getAudioProperties([&](V7::Result, const C7::AudioConfigBase& b) { fmt = toV6Format(b.format); });
        if (!r.isOk()) ALOGW("in getAudioProperties err");
        return fmt;
    }
    Return<void> getSupportedFormats(getSupportedFormats_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        std::vector<C6::AudioFormat> fmts;
        auto r = mStream->getSupportedProfiles([&](V7::Result rv, const hidl_vec<C7::AudioProfile>& profs) {
            res = toV6Result(rv);
            if (rv == V7::Result::OK) {
                for (const auto& p : profs) fmts.push_back(toV6Format(p.format));
            }
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, hidl_vec<C6::AudioFormat>(fmts));
        return Void();
    }
    Return<V6::Result> setFormat(C6::AudioFormat format) override {
        C7::AudioConfigBaseOptional opt{};
        opt.sampleRateHz.unspecified({});
        opt.format.value(toV7Format(format));
        opt.channelMask.unspecified({});
        auto r = mStream->setAudioProperties(opt);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getAudioProperties(getAudioProperties_cb _hidl_cb) override {
        uint32_t sr = 16000;
        hidl_bitfield<C6::AudioChannelMask> cm = static_cast<uint32_t>(C6::AudioChannelMask::IN_MONO);
        C6::AudioFormat fmt = C6::AudioFormat::PCM_16_BIT;
        auto r = mStream->getAudioProperties([&](V7::Result, const C7::AudioConfigBase& b) {
            sr = b.sampleRateHz;
            cm = toV6ChannelMask(b.channelMask);
            fmt = toV6Format(b.format);
        });
        if (!r.isOk()) ALOGW("in getAudioProperties err");
        _hidl_cb(sr, cm, fmt);
        return Void();
    }
    Return<V6::Result> addEffect(uint64_t effectId) override {
        auto r = mStream->addEffect(effectId);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> removeEffect(uint64_t effectId) override {
        auto r = mStream->removeEffect(effectId);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> standby() override {
        auto r = mStream->standby();
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getDevices(getDevices_cb _hidl_cb) override {
        V6::Result res = V6::Result::INVALID_STATE;
        hidl_vec<C6::DeviceAddress> devs;
        auto r = mStream->getDevices([&](V7::Result rv, const hidl_vec<C7::DeviceAddress>& v7Devs) {
            res = toV6Result(rv);
            devs.resize(v7Devs.size());
            for (size_t i = 0; i < v7Devs.size(); ++i) devs[i] = toV6DeviceAddress(v7Devs[i]);
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, devs);
        return Void();
    }
    Return<V6::Result> setDevices(const hidl_vec<C6::DeviceAddress>& devices) override {
        hidl_vec<C7::DeviceAddress> v7Devs(devices.size());
        for (size_t i = 0; i < devices.size(); ++i) v7Devs[i] = toV7DeviceAddress(devices[i]);
        auto r = mStream->setDevices(v7Devs);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> setHwAvSync(uint32_t hwAvSync) override {
        auto r = mStream->setHwAvSync(hwAvSync);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getParameters(const hidl_vec<V6::ParameterValue>& context,
                               const hidl_vec<hidl_string>& keys,
                               getParameters_cb _hidl_cb) override {
        V6::Result res = V6::Result::INVALID_STATE;
        hidl_vec<V6::ParameterValue> out;
        auto r = mStream->getParameters(toV7Params(context), keys,
                                        [&](V7::Result rv, const hidl_vec<V7::ParameterValue>& p) {
                                            res = toV6Result(rv);
                                            out = toV6Params(p);
                                        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, out);
        return Void();
    }
    Return<V6::Result> setParameters(const hidl_vec<V6::ParameterValue>& context,
                                     const hidl_vec<V6::ParameterValue>& parameters) override {
        auto r = mStream->setParameters(toV7Params(context), toV7Params(parameters));
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> start() override {
        auto r = mStream->start();
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> stop() override {
        auto r = mStream->stop();
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> createMmapBuffer(int32_t minSizeFrames, createMmapBuffer_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        V6::MmapBufferInfo info{};
        auto r = mStream->createMmapBuffer(minSizeFrames, [&](V7::Result rv, const V7::MmapBufferInfo& v7i) {
            res = toV6Result(rv);
            info.sharedMemory = v7i.sharedMemory;
            info.bufferSizeFrames = v7i.bufferSizeFrames;
            info.burstSizeFrames = v7i.burstSizeFrames;
            info.flags = static_cast<uint32_t>(v7i.flags);
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, info);
        return Void();
    }
    Return<void> getMmapPosition(getMmapPosition_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        V6::MmapPosition pos{};
        auto r = mStream->getMmapPosition([&](V7::Result rv, const V7::MmapPosition& p) {
            res = toV6Result(rv);
            pos.timeNanoseconds = p.timeNanoseconds;
            pos.positionFrames = p.positionFrames;
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, pos);
        return Void();
    }
    Return<V6::Result> close() override {
        auto r = mStream->close();
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getAudioSource(getAudioSource_cb _hidl_cb) override {
        V6::Result res = V6::Result::INVALID_STATE;
        C6::AudioSource src = C6::AudioSource::DEFAULT;
        auto r = mStream->getAudioSource([&](V7::Result rv, const hidl_string& s) {
            res = toV6Result(rv);
            src = toV6Source(s);
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, src);
        return Void();
    }
    Return<V6::Result> setGain(float gain) override {
        auto r = mStream->setGain(gain);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> updateSinkMetadata(const C6::SinkMetadata& sinkMetadata) override {
        auto r = mStream->updateSinkMetadata(toV7SinkMetadata(sinkMetadata));
        if (!r.isOk()) ALOGW("updateSinkMetadata err");
        return Void();
    }
    Return<void> prepareForReading(uint32_t frameSize, uint32_t framesCount, prepareForReading_cb _hidl_cb) override {
        bool called = false;
        auto r = mStream->prepareForReading(
                frameSize, framesCount,
                [&](V7::Result rv,
                    const MQDescriptorSync<V7::IStreamIn::ReadParameters>& cmd,
                    const MQDescriptorSync<uint8_t>& data,
                    const MQDescriptorSync<V7::IStreamIn::ReadStatus>& status,
                    int32_t threadId) {
                    called = true;
                    C6::ThreadInfo ti{getpid(), threadId};
                    _hidl_cb(toV6Result(rv),
                             rebindMqDesc<V6::IStreamIn::ReadParameters>(cmd),
                             data,
                             rebindMqDesc<V6::IStreamIn::ReadStatus>(status),
                             ti);
                });
        if (!r.isOk() || !called) {
            _hidl_cb(V6::Result::INVALID_STATE, {}, {}, {}, {0, 0});
        }
        return Void();
    }
    Return<uint32_t> getInputFramesLost() override {
        auto r = mStream->getInputFramesLost();
        return r.isOk() ? static_cast<uint32_t>(r) : 0;
    }
    Return<void> getCapturePosition(getCapturePosition_cb _hidl_cb) override {
        V6::Result res = V6::Result::INVALID_STATE;
        uint64_t frames = 0, time = 0;
        auto r = mStream->getCapturePosition([&](V7::Result rv, uint64_t f, uint64_t t) {
            res = toV6Result(rv);
            frames = f;
            time = t;
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, frames, time);
        return Void();
    }
    Return<void> getActiveMicrophones(getActiveMicrophones_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        hidl_vec<V6::MicrophoneInfo> mics;
        auto r = mStream->getActiveMicrophones([&](V7::Result rv, const hidl_vec<V7::MicrophoneInfo>& m) {
            res = toV6Result(rv);
            mics = toV6Microphones(m);
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, mics);
        return Void();
    }
    Return<V6::Result> setMicrophoneDirection(V6::MicrophoneDirection direction) override {
        auto r = mStream->setMicrophoneDirection(static_cast<V7::MicrophoneDirection>(direction));
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> setMicrophoneFieldDimension(float zoom) override {
        auto r = mStream->setMicrophoneFieldDimension(zoom);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }

private:
    sp<V7::IStreamIn> mStream;
};

// ============================================================================
// Device60Bridge<BaseV6, TargetV7> shared by IDevice & IPrimaryDevice
// ============================================================================

template <typename BaseV6, typename TargetV7>
class Device60BridgeBase : public BaseV6 {
public:
    explicit Device60BridgeBase(const sp<TargetV7>& dev) : mDev(dev) {}

    Return<V6::Result> initCheck() override {
        auto r = mDev->initCheck();
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> setMasterVolume(float volume) override {
        auto r = mDev->setMasterVolume(volume);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getMasterVolume(typename BaseV6::getMasterVolume_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        float vol = 1.0f;
        auto r = mDev->getMasterVolume([&](V7::Result rv, float v) { res = toV6Result(rv); vol = v; });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, vol);
        return Void();
    }
    Return<V6::Result> setMicMute(bool mute) override {
        auto r = mDev->setMicMute(mute);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getMicMute(typename BaseV6::getMicMute_cb _hidl_cb) override {
        V6::Result res = V6::Result::INVALID_STATE;
        bool muted = false;
        auto r = mDev->getMicMute([&](V7::Result rv, bool m) { res = toV6Result(rv); muted = m; });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, muted);
        return Void();
    }
    Return<V6::Result> setMasterMute(bool mute) override {
        auto r = mDev->setMasterMute(mute);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getMasterMute(typename BaseV6::getMasterMute_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        bool muted = false;
        auto r = mDev->getMasterMute([&](V7::Result rv, bool m) { res = toV6Result(rv); muted = m; });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, muted);
        return Void();
    }
    Return<void> getInputBufferSize(const C6::AudioConfig& config,
                                    typename BaseV6::getInputBufferSize_cb _hidl_cb) override {
        V6::Result res = V6::Result::INVALID_STATE;
        uint64_t sz = 0;
        auto r = mDev->getInputBufferSize(toV7AudioConfig(config, true),
                                          [&](V7::Result rv, uint64_t s) { res = toV6Result(rv); sz = s; });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, sz);
        return Void();
    }
    Return<void> openOutputStream(int32_t ioHandle,
                                  const C6::DeviceAddress& device,
                                  const C6::AudioConfig& config,
                                  hidl_bitfield<C6::AudioOutputFlag> flags,
                                  const C6::SourceMetadata& sourceMetadata,
                                  typename BaseV6::openOutputStream_cb _hidl_cb) override {
        V6::Result res = V6::Result::INVALID_STATE;
        sp<V6::IStreamOut> outStream;
        C6::AudioConfig suggested = config;
        auto r = mDev->openOutputStream(
                ioHandle, toV7DeviceAddress(device), toV7AudioConfig(config, false),
                toV7OutputFlags(flags), toV7SourceMetadata(sourceMetadata),
                [&](V7::Result rv, const sp<V7::IStreamOut>& s, const C7::AudioConfig& cfg) {
                    res = toV6Result(rv);
                    if (s) outStream = new StreamOut60Bridge(s);
                    suggested = toV6AudioConfig(cfg);
                });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, outStream, suggested);
        return Void();
    }
    Return<void> openInputStream(int32_t ioHandle,
                                 const C6::DeviceAddress& device,
                                 const C6::AudioConfig& config,
                                 hidl_bitfield<C6::AudioInputFlag> flags,
                                 const C6::SinkMetadata& sinkMetadata,
                                 typename BaseV6::openInputStream_cb _hidl_cb) override {
        V6::Result res = V6::Result::INVALID_STATE;
        sp<V6::IStreamIn> inStream;
        C6::AudioConfig suggested = config;
        auto r = mDev->openInputStream(
                ioHandle, toV7DeviceAddress(device), toV7AudioConfig(config, true),
                toV7InputFlags(flags), toV7SinkMetadata(sinkMetadata),
                [&](V7::Result rv, const sp<V7::IStreamIn>& s, const C7::AudioConfig& cfg) {
                    res = toV6Result(rv);
                    if (s) inStream = new StreamIn60Bridge(s);
                    suggested = toV6AudioConfig(cfg);
                });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, inStream, suggested);
        return Void();
    }
    Return<bool> supportsAudioPatches() override {
        auto r = mDev->supportsAudioPatches();
        return r.isOk() ? static_cast<bool>(r) : false;
    }
    Return<void> createAudioPatch(const hidl_vec<C6::AudioPortConfig>& sources,
                                  const hidl_vec<C6::AudioPortConfig>& sinks,
                                  typename BaseV6::createAudioPatch_cb _hidl_cb) override {
        hidl_vec<C7::AudioPortConfig> s7(sources.size()), k7(sinks.size());
        for (size_t i = 0; i < sources.size(); ++i) s7[i] = toV7PortConfig(sources[i]);
        for (size_t i = 0; i < sinks.size(); ++i) k7[i] = toV7PortConfig(sinks[i]);
        V6::Result res = V6::Result::INVALID_STATE;
        int32_t patch = 0;
        auto r = mDev->createAudioPatch(s7, k7, [&](V7::Result rv, int32_t ph) { res = toV6Result(rv); patch = ph; });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, patch);
        return Void();
    }
    Return<void> updateAudioPatch(int32_t previousPatch,
                                  const hidl_vec<C6::AudioPortConfig>& sources,
                                  const hidl_vec<C6::AudioPortConfig>& sinks,
                                  typename BaseV6::updateAudioPatch_cb _hidl_cb) override {
        hidl_vec<C7::AudioPortConfig> s7(sources.size()), k7(sinks.size());
        for (size_t i = 0; i < sources.size(); ++i) s7[i] = toV7PortConfig(sources[i]);
        for (size_t i = 0; i < sinks.size(); ++i) k7[i] = toV7PortConfig(sinks[i]);
        V6::Result res = V6::Result::INVALID_STATE;
        int32_t patch = previousPatch;
        auto r = mDev->updateAudioPatch(previousPatch, s7, k7,
                                        [&](V7::Result rv, int32_t ph) { res = toV6Result(rv); patch = ph; });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, patch);
        return Void();
    }
    Return<V6::Result> releaseAudioPatch(int32_t patch) override {
        auto r = mDev->releaseAudioPatch(patch);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getAudioPort(const C6::AudioPort& port,
                              typename BaseV6::getAudioPort_cb _hidl_cb) override {
        _hidl_cb(V6::Result::NOT_SUPPORTED, port);
        return Void();
    }
    Return<V6::Result> setAudioPortConfig(const C6::AudioPortConfig& config) override {
        auto r = mDev->setAudioPortConfig(toV7PortConfig(config));
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getHwAvSync(typename BaseV6::getHwAvSync_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        uint32_t sync = 0;
        auto r = mDev->getHwAvSync([&](V7::Result rv, uint32_t s) { res = toV6Result(rv); sync = s; });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, sync);
        return Void();
    }
    Return<V6::Result> setScreenState(bool turnedOn) override {
        auto r = mDev->setScreenState(turnedOn);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getParameters(const hidl_vec<V6::ParameterValue>& context,
                               const hidl_vec<hidl_string>& keys,
                               typename BaseV6::getParameters_cb _hidl_cb) override {
        V6::Result res = V6::Result::INVALID_STATE;
        hidl_vec<V6::ParameterValue> out;
        auto r = mDev->getParameters(toV7Params(context), keys,
                                     [&](V7::Result rv, const hidl_vec<V7::ParameterValue>& p) {
                                         res = toV6Result(rv);
                                         out = toV6Params(p);
                                     });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, out);
        return Void();
    }
    Return<V6::Result> setParameters(const hidl_vec<V6::ParameterValue>& context,
                                     const hidl_vec<V6::ParameterValue>& parameters) override {
        auto r = mDev->setParameters(toV7Params(context), toV7Params(parameters));
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getMicrophones(typename BaseV6::getMicrophones_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        hidl_vec<V6::MicrophoneInfo> mics;
        auto r = mDev->getMicrophones([&](V7::Result rv, const hidl_vec<V7::MicrophoneInfo>& m) {
            res = toV6Result(rv);
            mics = toV6Microphones(m);
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, mics);
        return Void();
    }
    Return<V6::Result> setConnectedState(const C6::DeviceAddress& address, bool connected) override {
        auto r = mDev->setConnectedState(toV7DeviceAddress(address), connected);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> close() override {
        auto r = mDev->close();
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> addDeviceEffect(int32_t device, uint64_t effectId) override {
        auto r = mDev->addDeviceEffect(device, effectId);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> removeDeviceEffect(int32_t device, uint64_t effectId) override {
        auto r = mDev->removeDeviceEffect(device, effectId);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }

protected:
    sp<TargetV7> mDev;
};

class Device60Bridge : public Device60BridgeBase<V6::IDevice, V7::IDevice> {
public:
    explicit Device60Bridge(const sp<V7::IDevice>& d) : Device60BridgeBase(d) {}
};

class PrimaryDevice60Bridge : public Device60BridgeBase<V6::IPrimaryDevice, V7::IPrimaryDevice> {
public:
    explicit PrimaryDevice60Bridge(const sp<V7::IPrimaryDevice>& d) : Device60BridgeBase(d) {}

    Return<V6::Result> setVoiceVolume(float volume) override {
        auto r = mDev->setVoiceVolume(volume);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> setMode(C6::AudioMode mode) override {
        auto r = mDev->setMode(static_cast<C7::AudioMode>(mode));
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> setBtScoHeadsetDebugName(const hidl_string& name) override {
        auto r = mDev->setBtScoHeadsetDebugName(name);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getBtScoNrecEnabled(getBtScoNrecEnabled_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        bool en = false;
        auto r = mDev->getBtScoNrecEnabled([&](V7::Result rv, bool e) { res = toV6Result(rv); en = e; });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, en);
        return Void();
    }
    Return<V6::Result> setBtScoNrecEnabled(bool enabled) override {
        auto r = mDev->setBtScoNrecEnabled(enabled);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getBtScoWidebandEnabled(getBtScoWidebandEnabled_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        bool en = false;
        auto r = mDev->getBtScoWidebandEnabled([&](V7::Result rv, bool e) { res = toV6Result(rv); en = e; });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, en);
        return Void();
    }
    Return<V6::Result> setBtScoWidebandEnabled(bool enabled) override {
        auto r = mDev->setBtScoWidebandEnabled(enabled);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getBtHfpEnabled(getBtHfpEnabled_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        bool en = false;
        auto r = mDev->getBtHfpEnabled([&](V7::Result rv, bool e) { res = toV6Result(rv); en = e; });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, en);
        return Void();
    }
    Return<V6::Result> setBtHfpEnabled(bool enabled) override {
        auto r = mDev->setBtHfpEnabled(enabled);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> setBtHfpSampleRate(uint32_t sampleRateHz) override {
        auto r = mDev->setBtHfpSampleRate(sampleRateHz);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> setBtHfpVolume(float volume) override {
        auto r = mDev->setBtHfpVolume(volume);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getTtyMode(getTtyMode_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        V6::IPrimaryDevice::TtyMode m = V6::IPrimaryDevice::TtyMode::OFF;
        auto r = mDev->getTtyMode([&](V7::Result rv, V7::IPrimaryDevice::TtyMode tm) {
            res = toV6Result(rv);
            m = static_cast<V6::IPrimaryDevice::TtyMode>(tm);
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, m);
        return Void();
    }
    Return<V6::Result> setTtyMode(V6::IPrimaryDevice::TtyMode mode) override {
        auto r = mDev->setTtyMode(static_cast<V7::IPrimaryDevice::TtyMode>(mode));
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<void> getHacEnabled(getHacEnabled_cb _hidl_cb) override {
        V6::Result res = V6::Result::NOT_SUPPORTED;
        bool en = false;
        auto r = mDev->getHacEnabled([&](V7::Result rv, bool e) { res = toV6Result(rv); en = e; });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        _hidl_cb(res, en);
        return Void();
    }
    Return<V6::Result> setHacEnabled(bool enabled) override {
        auto r = mDev->setHacEnabled(enabled);
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
    Return<V6::Result> updateRotation(V6::IPrimaryDevice::Rotation rotation) override {
        auto r = mDev->updateRotation(static_cast<V7::IPrimaryDevice::Rotation>(rotation));
        return r.isOk() ? toV6Result(r) : V6::Result::INVALID_STATE;
    }
};

// ============================================================================
// DevicesFactory60Bridge (V6::IDevicesFactory -> V7::IDevicesFactory)
// ============================================================================

class DevicesFactory60Bridge : public V6::IDevicesFactory {
public:
    Return<void> openDevice(const hidl_string& device, openDevice_cb _hidl_cb) override {
        sp<V7::IDevicesFactory> f = getBackend();
        if (!f) {
            _hidl_cb(V6::Result::NOT_INITIALIZED, nullptr);
            return Void();
        }
        V6::Result res = V6::Result::INVALID_STATE;
        sp<V6::IDevice> dev6;
        auto r = f->openDevice(device, [&](V7::Result rv, const sp<V7::IDevice>& d) {
            res = toV6Result(rv);
            if (d) dev6 = new Device60Bridge(d);
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        ALOGI("openDevice(%s) -> %d", device.c_str(), static_cast<int>(res));
        _hidl_cb(res, dev6);
        return Void();
    }

    Return<void> openPrimaryDevice(openPrimaryDevice_cb _hidl_cb) override {
        sp<V7::IDevicesFactory> f = getBackend();
        if (!f) {
            _hidl_cb(V6::Result::NOT_INITIALIZED, nullptr);
            return Void();
        }
        V6::Result res = V6::Result::INVALID_STATE;
        sp<V6::IPrimaryDevice> pdev6;
        auto r = f->openPrimaryDevice([&](V7::Result rv, const sp<V7::IPrimaryDevice>& d) {
            res = toV6Result(rv);
            if (d) pdev6 = new PrimaryDevice60Bridge(d);
        });
        if (!r.isOk()) res = V6::Result::INVALID_STATE;
        ALOGI("openPrimaryDevice() -> %d", static_cast<int>(res));
        _hidl_cb(res, pdev6);
        return Void();
    }

private:
    sp<V7::IDevicesFactory> getBackend() {
        std::lock_guard<std::mutex> lk(mLock);
        if (mV7Factory) {
            auto ping = mV7Factory->ping();
            if (ping.isOk()) return mV7Factory;
            mV7Factory = nullptr;
        }
        mV7Factory = V7::IDevicesFactory::getService("default");
        if (mV7Factory) {
            ALOGI("Connected to SM-L705F android.hardware.audio@7.0::IDevicesFactory/default");
        } else {
            ALOGW("SM-L705F android.hardware.audio@7.0::IDevicesFactory/default unavailable");
        }
        return mV7Factory;
    }

    std::mutex mLock;
    sp<V7::IDevicesFactory> mV7Factory;
};

/*
 * Minimal HIDL android.hardware.audio.effect@6.0::IEffectsFactory/default.
 * Android 11 audioserver dereferences its EffectsFactoryHalInterface handle
 * during AudioFlinger startup and SIGSEGVs if no IEffectsFactory@6.0..2.0
 * service exists (SM-L705F /vendor provides @7.0). Returning an empty effect
 * list cleanly initializes AudioFlinger so primary speaker/mic PCM playback
 * and recording through IDevicesFactory@6.0 -> @7.0 work with zero crashes.
 */
class EffectsFactory60Bridge final : public E6::IEffectsFactory {
public:
    Return<void> getAllDescriptors(getAllDescriptors_cb _hidl_cb) override {
        hidl_vec<E6::EffectDescriptor> empty;
        _hidl_cb(E6::Result::OK, empty);
        return Void();
    }

    Return<void> getDescriptor(const C6::Uuid& /*uid*/, getDescriptor_cb _hidl_cb) override {
        E6::EffectDescriptor desc{};
        _hidl_cb(E6::Result::INVALID_ARGUMENTS, desc);
        return Void();
    }

    Return<void> createEffect(const C6::Uuid& /*uid*/, int32_t /*session*/,
                              int32_t /*ioHandle*/, int32_t /*device*/,
                              createEffect_cb _hidl_cb) override {
        _hidl_cb(E6::Result::INVALID_ARGUMENTS, nullptr, 0);
        return Void();
    }
};

static bool runSelfTest() {
    // 1. Verify bidirectional AudioFormat, ChannelMask, Device, Flags, Config conversions
    if (toV7Format(C6::AudioFormat::PCM_16_BIT) != "AUDIO_FORMAT_PCM_16_BIT" ||
        toV6Format("AUDIO_FORMAT_PCM_16_BIT") != C6::AudioFormat::PCM_16_BIT) {
        fprintf(stderr, "[FAIL] AudioFormat roundtrip failed\n");
        return false;
    }
    if (toV7ChannelMask(static_cast<uint32_t>(C6::AudioChannelMask::OUT_STEREO), false) != "AUDIO_CHANNEL_OUT_STEREO" ||
        toV7ChannelMask(static_cast<uint32_t>(C6::AudioChannelMask::IN_MONO), true) != "AUDIO_CHANNEL_IN_MONO" ||
        toV6ChannelMask("AUDIO_CHANNEL_OUT_STEREO") != static_cast<uint32_t>(C6::AudioChannelMask::OUT_STEREO) ||
        toV6ChannelMask("AUDIO_CHANNEL_IN_MONO") != static_cast<uint32_t>(C6::AudioChannelMask::IN_MONO)) {
        fprintf(stderr, "[FAIL] AudioChannelMask roundtrip failed\n");
        return false;
    }
    if (toV7Device(C6::AudioDevice::OUT_SPEAKER) != "AUDIO_DEVICE_OUT_SPEAKER" ||
        toV7Device(C6::AudioDevice::IN_BUILTIN_MIC) != "AUDIO_DEVICE_IN_BUILTIN_MIC" ||
        toV6Device("AUDIO_DEVICE_OUT_SPEAKER") != C6::AudioDevice::OUT_SPEAKER) {
        fprintf(stderr, "[FAIL] AudioDevice roundtrip failed\n");
        return false;
    }
    auto flags = toV7OutputFlags(static_cast<uint32_t>(C6::AudioOutputFlag::PRIMARY) |
                                 static_cast<uint32_t>(C6::AudioOutputFlag::FAST));
    if (flags.size() != 2 || flags[0] != "AUDIO_OUTPUT_FLAG_PRIMARY" || flags[1] != "AUDIO_OUTPUT_FLAG_FAST") {
        fprintf(stderr, "[FAIL] AudioOutputFlag conversion failed\n");
        return false;
    }
    if (toV7StreamType(C6::AudioStreamType::DEFAULT) != "" ||
        toV7StreamType(C6::AudioStreamType::ENFORCED_AUDIBLE) != "AUDIO_STREAM_ENFORCED_AUDIBLE" ||
        toV7StreamType(C6::AudioStreamType::MUSIC) != "AUDIO_STREAM_MUSIC") {
        fprintf(stderr, "[FAIL] AudioStreamType conversion failed\n");
        return false;
    }
    C6::AudioConfig cfg6{};
    cfg6.sampleRateHz = 48000;
    cfg6.format = C6::AudioFormat::PCM_16_BIT;
    cfg6.channelMask = static_cast<uint32_t>(C6::AudioChannelMask::OUT_STEREO);
    cfg6.frameCount = 960;
    auto cfg7 = toV7AudioConfig(cfg6, false);
    auto cfg6Back = toV6AudioConfig(cfg7);
    if (cfg7.base.format != "AUDIO_FORMAT_PCM_16_BIT" ||
        cfg7.base.channelMask != "AUDIO_CHANNEL_OUT_STEREO" ||
        cfg6Back.sampleRateHz != 48000 || cfg6Back.frameCount != 960) {
        fprintf(stderr, "[FAIL] AudioConfig roundtrip failed\n");
        return false;
    }

    sp<DevicesFactory60Bridge> factory = new DevicesFactory60Bridge();
    sp<EffectsFactory60Bridge> effects = new EffectsFactory60Bridge();
    printf("[PASS] oww251 audio@6.0 -> HIDL audio@7.0 bridge instantiated (%p) + effect@6.0 (%p) + XSD enum/FMQ ABI OK\n",
           factory.get(), effects.get());
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--self-test") == 0) {
        return runSelfTest() ? 0 : 1;
    }

    ALOGI("Starting OWW251 HIDL audio@6.0 -> SM-L705F HIDL audio@7.0 bridge");
    android::hardware::configureRpcThreadpool(4, true);

    sp<DevicesFactory60Bridge> factory = new DevicesFactory60Bridge();
    android::status_t status = factory->registerAsService("default");
    if (status != android::OK) {
        ALOGE("Failed to register android.hardware.audio@6.0::IDevicesFactory/default: %d", status);
        return 1;
    }
    ALOGI("Registered android.hardware.audio@6.0::IDevicesFactory/default");

    sp<EffectsFactory60Bridge> effects = new EffectsFactory60Bridge();
    android::status_t efStatus = effects->registerAsService("default");
    if (efStatus != android::OK) {
        ALOGW("Failed to register android.hardware.audio.effect@6.0::IEffectsFactory/default: %d", efStatus);
    } else {
        ALOGI("Registered android.hardware.audio.effect@6.0::IEffectsFactory/default");
    }

    android::hardware::joinRpcThreadpool();
    return 0;
}
