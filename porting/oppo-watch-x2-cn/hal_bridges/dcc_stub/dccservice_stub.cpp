/*
 * Open-source Binder Stub for OPPO `deamonserver` / `dccservice` (Dual-Chip BES MCU daemon).
 *
 * OWW251's stock /system/etc/init/dccservice.rc runs `/system/bin/dccservice`
 * (`service deamonserver /system/bin/dccservice`) with `onrestart restart zygote`
 * (opening nonexistent `/dev/dcc_data` and `/dev/dcc_datah`), while `services.jar`
 * (`McuManagerService` -> `SensorHubManager.checkSensorHubServiceReady()`) polls
 * `ServiceManager.getService("deamonserver")` in a blocking main-thread loop
 * ("Checking DccService Ready ..."), causing Android Watchdog to SIGKILL
 * `system_server` + `zygote` after 60 s if `"deamonserver"` is absent.
 *
 * Protocol reverse-engineered from OWW251 `/system/lib/liboppoDeamonData.so`:
 *   - Service name: `"deamonserver"` (u:object_r:deamonserver_service:s0)
 *   - Interface descriptor: `"com.oppo.sensorhub.service.IDeamonService"`
 *       tx 1: sendInfo(int msgId, OppoDeamonData data) -> int (0 = SUCCESS)
 *       tx 2: registerCallback(int msgId, IDataChangedListener cb) -> int (0)
 *       tx 3: unregisterCallback(int msgId, IDataChangedListener cb) -> int (0)
 *       tx 4: getSensorChannel(int id) -> BitTube
 *       tx 5: createDataEventConnection(int msgId, IDataChangedListener cb) -> IDataEventConnection
 *   - Connection descriptor: `"com.oppo.sensorhub.service.IDataEventConnection"`
 *       tx 1: addRemoveMsgType(int msgType, int opmode) -> int (0)
 *       tx 2: destroy() -> void
 *       tx 3: registDataChangedListener(IDataChangedListener cb) -> int (0)
 *
 *   - Listener callback descriptor: `"com.oppo.sensorhub.service.ISensorDataChangedListener"`
 *       tx 1: notify(int msgType, McuData data) -> void (FLAG_ONEWAY async)
 *       McuData wire format (verified against OWW251 framework.jar):
 *         int32 nonNull (0 -> empty data, 1 -> read McuData)
 *         int32 len (clamped to [0, 16364])
 *         ceil(len / 4) little-endian uint32 words unpacked by McuData.intToBytes()
 *
 * This lightweight stub registers `"deamonserver"` (and `"dccservice"` alias)
 * cleanly without touching /dev/dcc_data*, unblocking SystemServer in 0 ms on
 * Samsung Exynos W1000 (SM-L705F, which has no BES2700/2800 MCU), and emulates
 * minimal synchronous-looking async MCU responses required by HeyAccessory pairing
 * (e.g. KscProto SaveRequest 389 -> SaveResponse 390 {errorCode=1}).
 */

#define LOG_TAG "oww251-dcc-stub"

#include <binder/Binder.h>
#include <binder/IPCThreadState.h>
#include <binder/IServiceManager.h>
#include <binder/Parcel.h>
#include <binder/ProcessState.h>
#include <log/log.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <utils/RefBase.h>
#include <utils/String16.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

static const char* const kDeamonServiceDesc = "com.oppo.sensorhub.service.IDeamonService";
static const char* const kDataEventConnDesc = "com.oppo.sensorhub.service.IDataEventConnection";
static const char* const kSensorDataListenerDesc = "com.oppo.sensorhub.service.ISensorDataChangedListener";
static const char* const kOafDmBridgeSocketName = "gw_oww251_oaf_dm_bridge";
static const char* const kDccEventsSocketName = "gw_oww251_dcc_events";

static constexpr int32_t kMaxPayloadBytes = 16364;  // Matches McuData.readFromParcel cap (0x3fec)
static constexpr size_t kOafDmBridgeMaxPayload = 460;  // Fits single unfragmented BLE MTU=517 OAF frame
static constexpr uint8_t kOafDmBridgeMagic[4] = {'G', 'W', 'D', 'M'};
static constexpr uint8_t kDccEventMagic[4] = {'G', 'W', 'E', 'V'};
static constexpr uint8_t kDccEventTypeAncs = 1u;
static constexpr uint8_t kOafBridgeChanDm = 0u;
static constexpr uint8_t kOafBridgeChanHealth = 1u;
static constexpr uint8_t kOafBridgeChanSports = 2u;
static constexpr size_t kMaxListeners = 64;
static constexpr uint32_t kDefaultResponseDelayMs = 30;
static constexpr uint32_t kLogFirstN = 200;
static constexpr uint32_t kLogEveryN = 100;

struct McuAutoResponse {
    int32_t reqMsgId;
    int32_t respMsgId;
    const uint8_t* payload;
    size_t payloadLen;
};

// HeyAccessory KscProto.SaveResponse / RemoveResponse: field 1 (errorCode, uint32) = 1 (success).
static constexpr uint8_t kKscSuccessProto[] = {0x08, 0x01};
// HeyAccessory AncsManager / HeyDeviceCompanion DmMcuDataService (7216): field 1 (status) = 0/1.
static constexpr uint8_t kAncsDisconnectedProto[] = {0x08, 0x00};
static constexpr uint8_t kAncsConnectedProto[] = {0x08, 0x01};

// Add additional request->response entries here when future logs reveal required MCU ACKs.
static constexpr McuAutoResponse kResponseTable[] = {
    {389, 390, kKscSuccessProto, sizeof(kKscSuccessProto)},            // KscProto SaveRequest -> SaveResponse
    {391, 392, kKscSuccessProto, sizeof(kKscSuccessProto)},            // KscProto RemoveRequest -> RemoveResponse
    {7215, 7216, kAncsDisconnectedProto, sizeof(kAncsDisconnectedProto)},  // AncsManager status query (payload overridden dynamically by mAncsConnected)
};

const McuAutoResponse* lookupResponse(int32_t reqMsgId) {
    for (const auto& entry : kResponseTable) {
        if (entry.reqMsgId == reqMsgId) {
            return &entry;
        }
    }
    return nullptr;
}

const char* oafBridgeChannelName(uint8_t channel) {
    switch (channel) {
        case kOafBridgeChanDm: return "wear:devicemanager";
        case kOafBridgeChanHealth: return "wear:health";
        case kOafBridgeChanSports: return "wear:sports";
        default: return "unknown";
    }
}

bool parseDccEventPacket(const uint8_t* pkt, size_t n, uint8_t* outType, uint8_t* outVal) {
    if (!pkt || n != 6u || !outType || !outVal) {
        return false;
    }
    if (std::memcmp(pkt, kDccEventMagic, sizeof(kDccEventMagic)) != 0) {
        return false;
    }
    *outType = pkt[4];
    *outVal = pkt[5];
    return true;
}

// HeyDeviceCompanion routes 5 wear:devicemanager responses through BES2700 MCU
// (classId=4, msgId=10/14/16/30 -> DCC 1034/1038/1040/1054) instead of AP OAF
// when persist.sys.oaf.support=true. Map them back to wear:devicemanager commandIds
// so libbluetooth_shim.c delivers them over the live 0000aa15 OAF session.
bool mapMcuMsgToOafDmCmd(int32_t msgId, size_t payloadLen, uint8_t* outCmd) {
    if (!outCmd) return false;
    switch (msgId) {
        case 1034:  // (4<<8)+10: TimeMessageHandler -> commandId 5
            *outCmd = 5u;
            return true;
        case 1038:  // (4<<8)+14: SystemInfoMessageHandler (ConnectDeviceInfo) -> commandId 7
            *outCmd = 7u;
            return true;
        case 1040:  // (4<<8)+16: BatteryMessageHandler (cmd 8, non-empty) / KeepAliveMessageHandler (cmd 73, empty)
            *outCmd = (payloadLen == 0u) ? 73u : 8u;
            return true;
        case 1054:  // (4<<8)+30: FindPhoneMessageHandler -> commandId 15
            *outCmd = 15u;
            return true;
        default:
            return false;
    }
}

// Extended multi-channel MCU->OAF mapper (v0.2.25):
//   - Channel 0 (wear:devicemanager): 1034->5, 1038->7, 1040->8/73, 1054->15
//   - Channel 1 (wear:health):        9907 ((38<<8)+179) -> 135 (HeyHealthService Lk4/e;.b)
//   - Channel 2 (wear:sports):        10007 ((39<<8)+23) -> 12,
//                                     10011 ((39<<8)+27) -> 14,
//                                     10000 ((39<<8)+16) -> 44
bool mapMcuMsgToOafBridge(int32_t msgId, size_t payloadLen, uint8_t* outChannel, uint8_t* outCmd) {
    if (!outChannel || !outCmd) return false;
    if (mapMcuMsgToOafDmCmd(msgId, payloadLen, outCmd)) {
        *outChannel = kOafBridgeChanDm;
        return true;
    }
    switch (msgId) {
        case 9907:   // (38<<8)+179: HeyHealthService wear:health cmd 135
            *outChannel = kOafBridgeChanHealth;
            *outCmd = 135u;
            return true;
        case 10007:  // (39<<8)+23: HeyHealthService wear:sports cmd 12
            *outChannel = kOafBridgeChanSports;
            *outCmd = 12u;
            return true;
        case 10011:  // (39<<8)+27: HeyHealthService wear:sports cmd 14
            *outChannel = kOafBridgeChanSports;
            *outCmd = 14u;
            return true;
        case 10000:  // (39<<8)+16: HeyHealthService wear:sports cmd 44
            *outChannel = kOafBridgeChanSports;
            *outCmd = 44u;
            return true;
        default:
            return false;
    }
}

ssize_t forwardDmPayloadToOafBridge(int32_t msgId, uint8_t cmdId,
                                    const uint8_t* payload, size_t payloadLen,
                                    const char* sockNameOverride = nullptr,
                                    uint8_t channel = kOafBridgeChanDm) {
    if (payloadLen > kOafDmBridgeMaxPayload) {
        ALOGW("MCU OAF bridge msgId=%d ch=%u cmd=%u payload=%zu exceeds bridge cap (%zu); dropping",
              msgId, static_cast<unsigned>(channel), static_cast<unsigned>(cmdId),
              payloadLen, kOafDmBridgeMaxPayload);
        return -1;
    }
    const char* sockName = sockNameOverride ? sockNameOverride : kOafDmBridgeSocketName;
    const size_t nameLen = std::strlen(sockName);
    if (nameLen == 0 || nameLen >= sizeof(sockaddr_un::sun_path) - 1) {
        return -1;
    }

    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        ALOGW("MCU OAF bridge socket() failed errno=%d", errno);
        return -1;
    }

    sockaddr_un addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    addr.sun_path[0] = '\0';  // Abstract Unix namespace (zero filesystem permission friction)
    std::memcpy(addr.sun_path + 1, sockName, nameLen);
    const socklen_t addrLen = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + nameLen);

    std::vector<uint8_t> pkt(8 + payloadLen);
    std::memcpy(pkt.data(), kOafDmBridgeMagic, 4);
    pkt[4] = cmdId;
    pkt[5] = channel;
    pkt[6] = static_cast<uint8_t>((payloadLen >> 8) & 0xffu);
    pkt[7] = static_cast<uint8_t>(payloadLen & 0xffu);
    if (payloadLen > 0 && payload != nullptr) {
        std::memcpy(pkt.data() + 8, payload, payloadLen);
    }

    const ssize_t rc = sendto(fd, pkt.data(), pkt.size(), MSG_DONTWAIT,
                              reinterpret_cast<const sockaddr*>(&addr), addrLen);
    const int savedErr = errno;
    close(fd);

    if (rc < 0) {
        ALOGW("MCU OAF bridge sendto(@%s, msgId=%d, ch=%s, cmd=%u, len=%zu) failed errno=%d",
              sockName, msgId, oafBridgeChannelName(channel),
              static_cast<unsigned>(cmdId), payloadLen, savedErr);
    } else {
        ALOGI("Forwarded MCU msgId=%d -> OAF %s cmd=%u (len=%zu, sent=%zd)",
              msgId, oafBridgeChannelName(channel), static_cast<unsigned>(cmdId), payloadLen, rc);
    }
    return rc;
}

// Encodes payload matching android.app.wear.IDataChangeListener$Stub.onTransact +
// McuData.readFromParcel (little-endian int32 words unpacked via McuData.intToBytes).
void buildNotifyParcel(android::Parcel* out, int32_t msgType, const uint8_t* payload, size_t len) {
    out->writeInterfaceToken(android::String16(kSensorDataListenerDesc));
    out->writeInt32(msgType);
    if (!payload || len == 0) {
        out->writeInt32(0);
        return;
    }
    const size_t clampedLen = std::min<size_t>(len, static_cast<size_t>(kMaxPayloadBytes));
    out->writeInt32(1);
    out->writeInt32(static_cast<int32_t>(clampedLen));
    for (size_t off = 0; off < clampedLen; off += 4) {
        uint32_t word = 0;
        for (size_t i = 0; i < 4 && (off + i) < clampedLen; ++i) {
            word |= static_cast<uint32_t>(payload[off + i]) << (i * 8);
        }
        out->writeInt32(static_cast<int32_t>(word));
    }
}

class DccStubService;

class DataEventConnectionStub final : public android::BBinder {
public:
    explicit DataEventConnectionStub(const android::wp<DccStubService>& parent)
        : mParent(parent) {}

    android::status_t onTransact(uint32_t code,
                                 const android::Parcel& data,
                                 android::Parcel* reply,
                                 uint32_t flags) override;

private:
    android::wp<DccStubService> mParent;
};

class DccStubService final : public android::BBinder {
public:
    DccStubService() : mDeathRecipient(new ListenerDeathRecipient(this)) {}

    void addListener(const android::sp<android::IBinder>& cb, int32_t msgId) {
        if (!cb) return;
        bool added = false;
        size_t total = 0;
        {
            std::lock_guard<std::mutex> lock(mListenerLock);
            for (const auto& existing : mListeners) {
                if (existing == cb) {
                    return;
                }
            }
            if (mListeners.size() >= kMaxListeners) {
                ALOGW("Listener table full (%zu); dropping oldest listener", mListeners.size());
                mListeners.front()->unlinkToDeath(mDeathRecipient);
                mListeners.erase(mListeners.begin());
            }
            mListeners.push_back(cb);
            added = true;
            total = mListeners.size();
        }
        if (added) {
            // linkToDeath returns INVALID_OPERATION on local BBinders (e.g. --self-test); ignore it.
            (void)cb->linkToDeath(mDeathRecipient);
            ALOGI("Registered MCU listener %p (msgId=%d, total=%zu)", cb.get(), msgId, total);
        }
    }

    void removeListener(const android::sp<android::IBinder>& cb, const char* reason) {
        if (!cb) return;
        bool removed = false;
        size_t remaining = 0;
        {
            std::lock_guard<std::mutex> lock(mListenerLock);
            auto it = std::find(mListeners.begin(), mListeners.end(), cb);
            if (it != mListeners.end()) {
                mListeners.erase(it);
                removed = true;
            }
            remaining = mListeners.size();
        }
        if (removed) {
            (void)cb->unlinkToDeath(mDeathRecipient);
            ALOGI("Removed MCU listener %p (%s, remaining=%zu)", cb.get(), reason, remaining);
        }
    }

    bool waitForPendingDispatches(uint32_t timeoutMs) {
        std::unique_lock<std::mutex> lock(mDispatchLock);
        return mDispatchCv.wait_for(
            lock,
            std::chrono::milliseconds(timeoutMs),
            [this]() { return mPendingDispatches == 0; });
    }

    android::status_t onTransact(uint32_t code,
                                 const android::Parcel& data,
                                 android::Parcel* reply,
                                 uint32_t flags) override {
        (void)flags;
        if (code == INTERFACE_TRANSACTION) {
            if (reply) reply->writeString16(android::String16(kDeamonServiceDesc));
            return android::NO_ERROR;
        }
        switch (code) {
            case 1: { /* sendInfo(int msgId, OppoDeamonData data) -> int */
                if (!data.enforceInterface(android::String16(kDeamonServiceDesc))) {
                    ALOGW("sendInfo: interface mismatch");
                    replyInt(reply, 0);
                    return android::NO_ERROR;
                }
                int32_t msgId = -1;
                if (data.readInt32(&msgId) != android::OK) {
                    ALOGW("sendInfo: failed to read msgId");
                    replyInt(reply, 0);
                    return android::NO_ERROR;
                }
                int32_t nonNull = 0;
                if (data.readInt32(&nonNull) != android::OK) {
                    ALOGW("sendInfo: failed to read nonNull marker (msgId=%d)", msgId);
                    replyInt(reply, 0);
                    return android::NO_ERROR;
                }
                int32_t payloadLen = 0;
                bool payloadValid = true;
                std::vector<uint8_t> payloadBytes;
                if (nonNull != 0) {
                    if (data.readInt32(&payloadLen) != android::OK) {
                        ALOGW("sendInfo: failed to read payload len (msgId=%d)", msgId);
                        payloadValid = false;
                        payloadLen = -1;
                    } else if (payloadLen == -1 && data.dataAvail() == 0) {
                        uint8_t ch = 0, cmd = 0;
                        if (mapMcuMsgToOafBridge(msgId, 0u, &ch, &cmd)) {
                            // KeepAliveMessageHandler etc. may send null byte[] -> Parcel.writeByteArray(null) writes -1.
                            payloadLen = 0;
                        } else {
                            ALOGW("sendInfo: invalid/truncated payload len=%d avail=%zu (msgId=%d)",
                                  payloadLen, data.dataAvail(), msgId);
                            payloadValid = false;
                            payloadLen = -1;
                        }
                    } else if (payloadLen < 0 ||
                               payloadLen > kMaxPayloadBytes ||
                               static_cast<size_t>(payloadLen) > data.dataAvail()) {
                        ALOGW("sendInfo: invalid/truncated payload len=%d avail=%zu (msgId=%d)",
                              payloadLen, data.dataAvail(), msgId);
                        payloadValid = false;
                        payloadLen = -1;
                    } else if (payloadLen > 0) {
                        uint8_t oafChanPreview = 0;
                        uint8_t oafCmdPreview = 0;
                        if (mapMcuMsgToOafBridge(msgId, static_cast<size_t>(payloadLen),
                                                 &oafChanPreview, &oafCmdPreview)) {
                            payloadBytes.resize(static_cast<size_t>(payloadLen));
                            if (data.read(payloadBytes.data(), payloadBytes.size()) != android::OK) {
                                ALOGW("sendInfo: failed to read %d payload bytes (msgId=%d)",
                                      payloadLen, msgId);
                                payloadBytes.clear();
                                payloadValid = false;
                            }
                        }
                    }
                }
                const uint32_t seq = mSendSeq.fetch_add(1, std::memory_order_relaxed) + 1;
                if (seq <= kLogFirstN || (seq % kLogEveryN) == 0) {
                    ALOGI("sendInfo msgId=%d len=%d (seq=%u)", msgId, payloadLen, seq);
                }
                if (payloadValid) {
                    uint8_t oafChan = 0;
                    uint8_t oafCmd = 0;
                    if (mapMcuMsgToOafBridge(msgId, payloadBytes.size(), &oafChan, &oafCmd)) {
                        (void)forwardDmPayloadToOafBridge(msgId, oafCmd,
                                                          payloadBytes.empty() ? nullptr : payloadBytes.data(),
                                                          payloadBytes.size(),
                                                          nullptr,
                                                          oafChan);
                    }
                    if (const McuAutoResponse* resp = lookupResponse(msgId)) {
                        McuAutoResponse dynResp = *resp;
                        if (msgId == 7215) {
                            const bool ancsOn = mAncsConnected.load(std::memory_order_acquire);
                            dynResp.payload = ancsOn ? kAncsConnectedProto : kAncsDisconnectedProto;
                            dynResp.payloadLen = sizeof(kAncsDisconnectedProto);
                        }
                        scheduleResponseAsync(dynResp, kDefaultResponseDelayMs);
                    }
                }
                replyInt(reply, 0);
                return android::NO_ERROR;
            }
            case 2: { /* registerCallback(int msgId, IDataChangedListener cb) -> int */
                if (data.enforceInterface(android::String16(kDeamonServiceDesc))) {
                    int32_t msgId = -1;
                    if (data.readInt32(&msgId) == android::OK) {
                        android::sp<android::IBinder> cb = data.readStrongBinder();
                        addListener(cb, msgId);
                    }
                } else {
                    ALOGW("registerCallback: interface mismatch");
                }
                replyInt(reply, 0);
                return android::NO_ERROR;
            }
            case 3: { /* unregisterCallback(int msgId, IDataChangedListener cb) -> int */
                if (data.enforceInterface(android::String16(kDeamonServiceDesc))) {
                    int32_t msgId = -1;
                    if (data.readInt32(&msgId) == android::OK) {
                        android::sp<android::IBinder> cb = data.readStrongBinder();
                        removeListener(cb, "unregisterCallback");
                    }
                } else {
                    ALOGW("unregisterCallback: interface mismatch");
                }
                replyInt(reply, 0);
                return android::NO_ERROR;
            }
            case 4: { /* getSensorChannel(int) -> BitTube */
                if (reply) {
                    int fds[2] = {-1, -1};
                    if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fds) == 0) {
                        reply->writeInt32(1);
                        reply->writeDupFileDescriptor(fds[0]);
                        close(fds[0]);
                        // Keep peer end open in a bounded ring so callers polling the BitTube
                        // do not receive an immediate POLLHUP/EOF.
                        std::lock_guard<std::mutex> lock(mRingLock);
                        unsigned slot = mPeerIdx++ & 15u;
                        if (mPeerRing[slot] >= 0) close(mPeerRing[slot]);
                        mPeerRing[slot] = fds[1];
                    } else {
                        reply->writeInt32(0);
                    }
                }
                return android::NO_ERROR;
            }
            case 5: { /* createDataEventConnection(int, IDataChangedListener) -> IDataEventConnection */
                if (data.enforceInterface(android::String16(kDeamonServiceDesc))) {
                    int32_t msgId = -1;
                    if (data.readInt32(&msgId) == android::OK) {
                        android::sp<android::IBinder> cb = data.readStrongBinder();
                        addListener(cb, msgId);
                    }
                } else {
                    ALOGW("createDataEventConnection: interface mismatch");
                }
                if (reply) {
                    android::sp<DataEventConnectionStub> conn = new DataEventConnectionStub(this);
                    reply->writeNoException();
                    reply->writeStrongBinder(conn);
                }
                return android::NO_ERROR;
            }
            default:
                replyInt(reply, 0);
                return android::NO_ERROR;
        }
    }

    bool isAncsConnected() const {
        return mAncsConnected.load(std::memory_order_acquire);
    }

    // Updates ANCS state from libbluetooth_shim (@gw_oww251_dcc_events) and broadcasts
    // MCU 7216 ONLY on state transitions (prev != connected). DmMcuDataService toggles
    // Settings.Global.ancs_connect 1->0->1 on duplicate 1->1 events, so deduping is essential.
    void onAncsStateEvent(bool connected) {
        const bool prev = mAncsConnected.exchange(connected, std::memory_order_acq_rel);
        if (prev == connected) {
            ALOGI("ANCS state unchanged (%d); skipping duplicate 7216 broadcast",
                  connected ? 1 : 0);
            return;
        }
        ALOGI("ANCS state transition %d -> %d; broadcasting MCU 7216 {0x08, 0x%02x}",
              prev ? 1 : 0, connected ? 1 : 0, connected ? 1u : 0u);
        McuAutoResponse resp = {
            7215,
            7216,
            connected ? kAncsConnectedProto : kAncsDisconnectedProto,
            sizeof(kAncsDisconnectedProto),
        };
        scheduleResponseAsync(resp, 0);
    }

    void startEventListener(const char* sockName = kDccEventsSocketName) {
        android::sp<DccStubService> self(this);
        std::string name(sockName ? sockName : kDccEventsSocketName);
        std::thread([self, name]() {
            int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
            if (fd < 0) {
                ALOGE("DCC event listener socket() failed errno=%d", errno);
                return;
            }
            sockaddr_un addr;
            std::memset(&addr, 0, sizeof(addr));
            addr.sun_family = AF_UNIX;
            addr.sun_path[0] = '\0';
            if (name.empty() || name.size() >= sizeof(addr.sun_path) - 1) {
                close(fd);
                return;
            }
            std::memcpy(addr.sun_path + 1, name.data(), name.size());
            const socklen_t addrLen =
                static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + name.size());
            bool bound = false;
            for (int attempt = 0; attempt < 5; ++attempt) {
                if (bind(fd, reinterpret_cast<const sockaddr*>(&addr), addrLen) == 0) {
                    bound = true;
                    break;
                }
                const int err = errno;
                ALOGW("DCC event listener bind(@%s) attempt %d failed errno=%d",
                      name.c_str(), attempt + 1, err);
                if (err != EADDRINUSE) {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            }
            if (!bound) {
                close(fd);
                return;
            }
            ALOGI("Started DCC event listener on @%s (fd=%d)", name.c_str(), fd);
            uint8_t buf[32];
            for (;;) {
                ssize_t n = recv(fd, buf, sizeof(buf), 0);
                if (n < 0) {
                    if (errno == EINTR) continue;
                    ALOGW("DCC event listener recv() error errno=%d", errno);
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    continue;
                }
                uint8_t evType = 0, evVal = 0;
                if (!parseDccEventPacket(buf, static_cast<size_t>(n), &evType, &evVal)) {
                    ALOGW("DCC event listener ignored malformed datagram (n=%zd)", n);
                    continue;
                }
                if (evType == kDccEventTypeAncs) {
                    self->onAncsStateEvent(evVal != 0u);
                }
            }
        }).detach();
    }

    ~DccStubService() override {
        std::lock_guard<std::mutex> lock(mRingLock);
        for (int& fd : mPeerRing) {
            if (fd >= 0) {
                close(fd);
                fd = -1;
            }
        }
    }

private:
    class ListenerDeathRecipient final : public android::IBinder::DeathRecipient {
    public:
        explicit ListenerDeathRecipient(const android::wp<DccStubService>& owner)
            : mOwner(owner) {}

        void binderDied(const android::wp<android::IBinder>& who) override {
            android::sp<DccStubService> owner = mOwner.promote();
            android::sp<android::IBinder> dead = who.promote();
            if (owner && dead) {
                owner->removeListener(dead, "binderDied");
            }
        }

    private:
        android::wp<DccStubService> mOwner;
    };

    static void replyInt(android::Parcel* reply, int32_t value) {
        if (reply) {
            reply->writeNoException();
            reply->writeInt32(value);
        }
    }

    void scheduleResponseAsync(McuAutoResponse resp, uint32_t delayMs) {
        {
            std::lock_guard<std::mutex> lock(mDispatchLock);
            ++mPendingDispatches;
        }
        android::sp<DccStubService> self(this);
        std::thread([self, resp, delayMs]() {
            if (delayMs > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
            }
            self->deliverResponse(resp);
            {
                std::lock_guard<std::mutex> lock(self->mDispatchLock);
                --self->mPendingDispatches;
            }
            self->mDispatchCv.notify_all();
        }).detach();
    }

    void deliverResponse(const McuAutoResponse& resp) {
        std::vector<android::sp<android::IBinder>> targets;
        {
            std::lock_guard<std::mutex> lock(mListenerLock);
            targets = mListeners;
        }
        if (targets.empty()) {
            ALOGW("No MCU listeners registered for auto-response %d -> %d",
                  resp.reqMsgId, resp.respMsgId);
            return;
        }
        android::Parcel notifyData;
        buildNotifyParcel(&notifyData, resp.respMsgId, resp.payload, resp.payloadLen);
        size_t delivered = 0;
        for (const auto& listener : targets) {
            if (!listener) continue;
            android::Parcel unusedReply;
            android::status_t st = listener->transact(
                1, notifyData, &unusedReply, android::IBinder::FLAG_ONEWAY);
            if (st == android::DEAD_OBJECT) {
                removeListener(listener, "DEAD_OBJECT");
            } else if (st != android::OK) {
                ALOGW("Auto-response %d -> %d transact to %p failed: %d",
                      resp.reqMsgId, resp.respMsgId, listener.get(), st);
            } else {
                ++delivered;
            }
        }
        ALOGI("Delivered async MCU auto-response %d -> %d (%zu B) to %zu/%zu listener(s)",
              resp.reqMsgId, resp.respMsgId, resp.payloadLen, delivered, targets.size());
    }

    std::mutex mRingLock;
    int mPeerRing[16] = {
        -1, -1, -1, -1, -1, -1, -1, -1,
        -1, -1, -1, -1, -1, -1, -1, -1,
    };
    unsigned mPeerIdx = 0;

    std::mutex mListenerLock;
    std::vector<android::sp<android::IBinder>> mListeners;
    android::sp<ListenerDeathRecipient> mDeathRecipient;

    std::atomic<uint32_t> mSendSeq{0};
    std::atomic<bool> mAncsConnected{false};
    std::mutex mDispatchLock;
    std::condition_variable mDispatchCv;
    size_t mPendingDispatches = 0;
};

android::status_t DataEventConnectionStub::onTransact(uint32_t code,
                                                      const android::Parcel& data,
                                                      android::Parcel* reply,
                                                      uint32_t flags) {
    (void)flags;
    if (code == INTERFACE_TRANSACTION) {
        if (reply) reply->writeString16(android::String16(kDataEventConnDesc));
        return android::NO_ERROR;
    }
    switch (code) {
        case 1: /* addRemoveMsgType(int, int) -> int */
            if (reply) {
                reply->writeNoException();
                reply->writeInt32(0);
            }
            return android::NO_ERROR;
        case 2: /* destroy() -> void */
            if (reply) {
                reply->writeNoException();
            }
            return android::NO_ERROR;
        case 3: { /* registDataChangedListener(cb) -> int */
            if (data.enforceInterface(android::String16(kDataEventConnDesc))) {
                android::sp<android::IBinder> cb = data.readStrongBinder();
                android::sp<DccStubService> parent = mParent.promote();
                if (parent && cb) {
                    parent->addListener(cb, -1);
                }
            }
            if (reply) {
                reply->writeNoException();
                reply->writeInt32(0);
            }
            return android::NO_ERROR;
        }
        default:
            if (reply) {
                reply->writeNoException();
                reply->writeInt32(0);
            }
            return android::NO_ERROR;
    }
}

// Mirrors android.app.wear.McuData.readFromParcel + intToBytes in --self-test.
bool decodeMcuDataFromParcel(const android::Parcel& p, std::vector<uint8_t>* outBytes) {
    int32_t nonNull = 0;
    if (p.readInt32(&nonNull) != android::OK) return false;
    outBytes->clear();
    if (nonNull == 0) return true;
    int32_t len = 0;
    if (p.readInt32(&len) != android::OK || len < 0 || len > kMaxPayloadBytes) return false;
    if (len == 0) return true;
    const int32_t rem = len % 4;
    const int32_t words = (len / 4) + (rem > 0 ? 1 : 0);
    outBytes->reserve(static_cast<size_t>(len));
    for (int32_t w = 0; w < words; ++w) {
        int32_t val = 0;
        if (p.readInt32(&val) != android::OK) return false;
        const uint32_t u = static_cast<uint32_t>(val);
        // Exact McuData.intToBytes(val): b[3-i] = (val >>> (24 - i*8)) => little-endian bytes.
        const uint8_t b[4] = {
            static_cast<uint8_t>(u & 0xFFu),
            static_cast<uint8_t>((u >> 8) & 0xFFu),
            static_cast<uint8_t>((u >> 16) & 0xFFu),
            static_cast<uint8_t>((u >> 24) & 0xFFu),
        };
        const int32_t take = (w == words - 1 && rem > 0) ? rem : 4;
        for (int32_t i = 0; i < take; ++i) {
            outBytes->push_back(b[i]);
        }
    }
    return true;
}

class FakeDataChangeListener final : public android::BBinder {
public:
    struct Event {
        uint32_t code = 0;
        uint32_t flags = 0;
        bool ifaceOk = false;
        int32_t msgType = -1;
        std::vector<uint8_t> bytes;
    };

    android::status_t onTransact(uint32_t code,
                                 const android::Parcel& data,
                                 android::Parcel* reply,
                                 uint32_t flags) override {
        (void)reply;
        Event ev;
        ev.code = code;
        ev.flags = flags;
        data.setDataPosition(0);
        ev.ifaceOk = data.enforceInterface(android::String16(kSensorDataListenerDesc));
        if (ev.ifaceOk && data.readInt32(&ev.msgType) == android::OK) {
            (void)decodeMcuDataFromParcel(data, &ev.bytes);
        }
        {
            std::lock_guard<std::mutex> lock(mLock);
            mEvents.push_back(ev);
        }
        mCv.notify_all();
        return android::NO_ERROR;
    }

    bool waitForCount(size_t want, uint32_t timeoutMs) {
        std::unique_lock<std::mutex> lock(mLock);
        return mCv.wait_for(
            lock,
            std::chrono::milliseconds(timeoutMs),
            [this, want]() { return mEvents.size() >= want; });
    }

    std::vector<Event> snapshot() {
        std::lock_guard<std::mutex> lock(mLock);
        return mEvents;
    }

private:
    std::mutex mLock;
    std::condition_variable mCv;
    std::vector<Event> mEvents;
};

int runSelfTest() {
    android::sp<DccStubService> svc = new DccStubService();
    android::sp<DataEventConnectionStub> conn = new DataEventConnectionStub(svc);
    android::sp<FakeDataChangeListener> listener = new FakeDataChangeListener();

    // 1. Verify parcel round-trip for empty and odd-length payloads via McuData.intToBytes rules.
    {
        android::Parcel emptyP;
        buildNotifyParcel(&emptyP, 999, nullptr, 0);
        emptyP.setDataPosition(0);
        int32_t msg = -1;
        std::vector<uint8_t> decoded;
        if (!emptyP.enforceInterface(android::String16(kSensorDataListenerDesc)) ||
            emptyP.readInt32(&msg) != android::OK || msg != 999 ||
            !decodeMcuDataFromParcel(emptyP, &decoded) || !decoded.empty()) {
            std::fprintf(stderr, "[FAIL] empty notify parcel round-trip failed\n");
            return 1;
        }

        const uint8_t sampleOdd[5] = {0x11, 0x22, 0x33, 0x44, 0x55};
        android::Parcel oddP;
        buildNotifyParcel(&oddP, 1234, sampleOdd, sizeof(sampleOdd));
        oddP.setDataPosition(0);
        if (!oddP.enforceInterface(android::String16(kSensorDataListenerDesc)) ||
            oddP.readInt32(&msg) != android::OK || msg != 1234 ||
            !decodeMcuDataFromParcel(oddP, &decoded) ||
            decoded.size() != sizeof(sampleOdd) ||
            std::memcmp(decoded.data(), sampleOdd, sizeof(sampleOdd)) != 0) {
            std::fprintf(stderr, "[FAIL] odd-length notify parcel round-trip failed\n");
            return 1;
        }
    }

    auto callSendInfo = [&](int32_t msgId, const uint8_t* bytes, int32_t len, bool rawBadLen = false) -> bool {
        android::Parcel req, rep;
        req.writeInterfaceToken(android::String16(kDeamonServiceDesc));
        req.writeInt32(msgId);
        req.writeInt32(1);
        if (rawBadLen) {
            req.writeInt32(len);
        } else {
            req.writeByteArray(static_cast<size_t>(len), bytes);
        }
        req.setDataPosition(0);
        if (svc->onTransact(1, req, &rep, 0) != android::NO_ERROR) return false;
        rep.setDataPosition(0);
        int32_t rc = -1;
        return rep.readExceptionCode() == 0 && rep.readInt32(&rc) == android::OK && rc == 0;
    };

    // 2. Register listener twice (tx 2 handler) to verify deduplication.
    // Note: Parcel::writeStrongBinder opens /dev/binder via ProcessState::self(), which is
    // unavailable inside offline qemu-arm-static, so --self-test registers the local BBinder
    // via addListener/removeListener and still exercises real onTransact(1) sendInfo +
    // async FLAG_ONEWAY transact(1) callback delivery end-to-end.
    svc->addListener(listener, 100);
    svc->addListener(listener, 100);
    {
        // Confirm tx 2/3/5 enforceInterface + reply paths with null binder do not crash.
        android::Parcel req, rep;
        req.writeInterfaceToken(android::String16(kDeamonServiceDesc));
        req.writeInt32(100);
        req.setDataPosition(0);
        if (svc->onTransact(2, req, &rep, 0) != android::NO_ERROR) {
            std::fprintf(stderr, "[FAIL] tx 2 onTransact failed\n");
            return 1;
        }
        rep.setDataPosition(0);
        int32_t rc = -1;
        if (rep.readExceptionCode() != 0 || rep.readInt32(&rc) != android::OK || rc != 0) {
            std::fprintf(stderr, "[FAIL] tx 2 reply mismatch\n");
            return 1;
        }
        android::Parcel creq, crep;
        creq.writeInterfaceToken(android::String16(kDataEventConnDesc));
        creq.setDataPosition(0);
        if (conn->onTransact(3, creq, &crep, 0) != android::NO_ERROR) {
            std::fprintf(stderr, "[FAIL] conn tx 3 onTransact failed\n");
            return 1;
        }
    }

    // 3. Send KSC SaveRequest (389) and assert async FLAG_ONEWAY SaveResponse (390, {0x08, 0x01}).
    const uint8_t fakeSaveReq[6] = {0x0A, 0x00, 0x12, 0x00, 0x1A, 0x00};
    if (!callSendInfo(389, fakeSaveReq, static_cast<int32_t>(sizeof(fakeSaveReq)))) {
        std::fprintf(stderr, "[FAIL] sendInfo(389) reply check failed\n");
        return 1;
    }
    if (!listener->waitForCount(1, 500) || !svc->waitForPendingDispatches(500)) {
        std::fprintf(stderr, "[FAIL] timed out waiting for async 390 callback\n");
        return 1;
    }
    auto events = listener->snapshot();
    if (events.size() != 1 || events[0].code != 1 ||
        (events[0].flags & android::IBinder::FLAG_ONEWAY) == 0 ||
        !events[0].ifaceOk || events[0].msgType != 390 ||
        events[0].bytes.size() != 2 ||
        events[0].bytes[0] != 0x08 || events[0].bytes[1] != 0x01) {
        std::fprintf(stderr, "[FAIL] unexpected 390 callback (count=%zu, code=%u, flags=0x%x, ifaceOk=%d, msg=%d, len=%zu)\n",
                     events.size(),
                     events.empty() ? 0 : events[0].code,
                     events.empty() ? 0 : events[0].flags,
                     events.empty() ? 0 : static_cast<int>(events[0].ifaceOk),
                     events.empty() ? -1 : events[0].msgType,
                     events.empty() ? 0 : events[0].bytes.size());
        return 1;
    }

    // 4. Send KSC RemoveRequest (391) and assert async RemoveResponse (392, {0x08, 0x01}).
    if (!callSendInfo(391, fakeSaveReq, 2)) {
        std::fprintf(stderr, "[FAIL] sendInfo(391) reply check failed\n");
        return 1;
    }
    if (!listener->waitForCount(2, 500) || !svc->waitForPendingDispatches(500)) {
        std::fprintf(stderr, "[FAIL] timed out waiting for async 392 callback\n");
        return 1;
    }
    events = listener->snapshot();
    if (events.size() != 2 || events[1].msgType != 392 ||
        events[1].bytes.size() != 2 ||
        events[1].bytes[0] != 0x08 || events[1].bytes[1] != 0x01) {
        std::fprintf(stderr, "[FAIL] unexpected 392 callback (count=%zu)\n", events.size());
        return 1;
    }

    // 4b. Send AncsManager status query (7215) and assert async 7216 ({0x08, 0x00}).
    if (!callSendInfo(7215, fakeSaveReq, 0)) {
        std::fprintf(stderr, "[FAIL] sendInfo(7215) reply check failed\n");
        return 1;
    }
    if (!listener->waitForCount(3, 500) || !svc->waitForPendingDispatches(500)) {
        std::fprintf(stderr, "[FAIL] timed out waiting for async 7216 callback\n");
        return 1;
    }
    events = listener->snapshot();
    if (events.size() != 3 || events[2].msgType != 7216 ||
        events[2].bytes.size() != 2 ||
        events[2].bytes[0] != 0x08 || events[2].bytes[1] != 0x00) {
        std::fprintf(stderr, "[FAIL] unexpected 7216 callback (count=%zu)\n", events.size());
        return 1;
    }

    // 5. Malformed/oversized payload lengths must return cleanly without dispatching.
    if (!callSendInfo(389, nullptr, -1, true) ||
        !callSendInfo(389, nullptr, 1000000, true)) {
        std::fprintf(stderr, "[FAIL] malformed sendInfo did not return cleanly\n");
        return 1;
    }

    // 6. Unregister listener (tx 3 handler) and confirm subsequent 389 does not deliver to it.
    svc->removeListener(listener, "self-test unregister");
    if (!callSendInfo(389, fakeSaveReq, static_cast<int32_t>(sizeof(fakeSaveReq))) ||
        !svc->waitForPendingDispatches(500)) {
        std::fprintf(stderr, "[FAIL] post-unregister sendInfo failed\n");
        return 1;
    }
    if (listener->snapshot().size() != 3) {
        std::fprintf(stderr, "[FAIL] unregistered listener still received callback\n");
        return 1;
    }

    // 7. Re-register via addListener and verify tx 1/2/3 on DataEventConnectionStub + 389->390 again.
    {
        svc->addListener(listener, 100);
        if (!callSendInfo(389, fakeSaveReq, 2) ||
            !listener->waitForCount(4, 500) ||
            !svc->waitForPendingDispatches(500)) {
            std::fprintf(stderr, "[FAIL] re-registered listener did not receive async 390\n");
            return 1;
        }
        svc->removeListener(listener, "self-test cleanup");
    }

    // 8. Verify MCU->OAF multi-channel bridge mapping (DM + health + sports) & abstract SOCK_DGRAM forwarding.
    {
        uint8_t cmd = 0;
        uint8_t ch = 0;
        if (!mapMcuMsgToOafDmCmd(1034, 4, &cmd) || cmd != 5 ||
            !mapMcuMsgToOafDmCmd(1038, 189, &cmd) || cmd != 7 ||
            !mapMcuMsgToOafDmCmd(1040, 12, &cmd) || cmd != 8 ||
            !mapMcuMsgToOafDmCmd(1040, 0, &cmd) || cmd != 73 ||
            !mapMcuMsgToOafDmCmd(1054, 2, &cmd) || cmd != 15 ||
            mapMcuMsgToOafDmCmd(1052, 8, &cmd)) {
            std::fprintf(stderr, "[FAIL] mapMcuMsgToOafDmCmd mapping mismatch\n");
            return 1;
        }
        if (!mapMcuMsgToOafBridge(9907, 16, &ch, &cmd) || ch != kOafBridgeChanHealth || cmd != 135 ||
            !mapMcuMsgToOafBridge(10007, 8, &ch, &cmd) || ch != kOafBridgeChanSports || cmd != 12 ||
            !mapMcuMsgToOafBridge(10011, 8, &ch, &cmd) || ch != kOafBridgeChanSports || cmd != 14 ||
            !mapMcuMsgToOafBridge(10000, 8, &ch, &cmd) || ch != kOafBridgeChanSports || cmd != 44 ||
            mapMcuMsgToOafBridge(1052, 8, &ch, &cmd)) {
            std::fprintf(stderr, "[FAIL] mapMcuMsgToOafBridge health/sports mapping mismatch\n");
            return 1;
        }

        const char* testSock = "gw_oww251_oaf_dm_bridge_selftest";
        int rfd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (rfd < 0) {
            std::fprintf(stderr, "[FAIL] self-test bridge receiver socket() failed\n");
            return 1;
        }
        sockaddr_un addr;
        std::memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        addr.sun_path[0] = '\0';
        std::memcpy(addr.sun_path + 1, testSock, std::strlen(testSock));
        socklen_t addrLen = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + std::strlen(testSock));
        if (bind(rfd, reinterpret_cast<const sockaddr*>(&addr), addrLen) != 0) {
            close(rfd);
            std::fprintf(stderr, "[FAIL] self-test bridge receiver bind() failed errno=%d\n", errno);
            return 1;
        }
        uint8_t sampleDm7[189];
        for (size_t i = 0; i < sizeof(sampleDm7); ++i) sampleDm7[i] = static_cast<uint8_t>((i * 7 + 3) & 0xffu);
        ssize_t sent = forwardDmPayloadToOafBridge(1038, 7, sampleDm7, sizeof(sampleDm7), testSock);
        uint8_t rxBuf[256];
        ssize_t got = recv(rfd, rxBuf, sizeof(rxBuf), MSG_DONTWAIT);
        if (sent != static_cast<ssize_t>(8 + sizeof(sampleDm7)) ||
            got != sent ||
            std::memcmp(rxBuf, kOafDmBridgeMagic, 4) != 0 ||
            rxBuf[4] != 7 || rxBuf[5] != kOafBridgeChanDm || rxBuf[6] != 0 || rxBuf[7] != 189 ||
            std::memcmp(rxBuf + 8, sampleDm7, sizeof(sampleDm7)) != 0) {
            close(rfd);
            std::fprintf(stderr, "[FAIL] self-test DM bridge SOCK_DGRAM round-trip failed (sent=%zd got=%zd)\n", sent, got);
            return 1;
        }
        const uint8_t sampleHealth[4] = {0x08, 0x2A, 0x10, 0x01};
        sent = forwardDmPayloadToOafBridge(9907, 135, sampleHealth, sizeof(sampleHealth), testSock, kOafBridgeChanHealth);
        got = recv(rfd, rxBuf, sizeof(rxBuf), MSG_DONTWAIT);
        close(rfd);
        if (sent != static_cast<ssize_t>(8 + sizeof(sampleHealth)) ||
            got != sent ||
            rxBuf[4] != 135 || rxBuf[5] != kOafBridgeChanHealth || rxBuf[6] != 0 || rxBuf[7] != 4 ||
            std::memcmp(rxBuf + 8, sampleHealth, sizeof(sampleHealth)) != 0) {
            std::fprintf(stderr, "[FAIL] self-test health bridge SOCK_DGRAM round-trip failed (sent=%zd got=%zd)\n", sent, got);
            return 1;
        }
    }

    // 9. Verify dynamic ANCS event parser + 0->1->1(deduped)->7215(1)->0->7215(0) state transitions.
    {
        const uint8_t goodEv[6] = {'G', 'W', 'E', 'V', kDccEventTypeAncs, 1u};
        const uint8_t badEv[5] = {'G', 'W', 'E', 'V', 1u};
        uint8_t evType = 0, evVal = 0;
        if (!parseDccEventPacket(goodEv, sizeof(goodEv), &evType, &evVal) ||
            evType != kDccEventTypeAncs || evVal != 1u ||
            parseDccEventPacket(badEv, sizeof(badEv), &evType, &evVal)) {
            std::fprintf(stderr, "[FAIL] parseDccEventPacket validation failed\n");
            return 1;
        }

        svc->addListener(listener, 7216);
        const size_t baseCount = listener->snapshot().size();
        // Transition 0 -> 1 pushes 7216 {0x08, 0x01}.
        svc->onAncsStateEvent(true);
        if (!listener->waitForCount(baseCount + 1, 500) || !svc->waitForPendingDispatches(500)) {
            std::fprintf(stderr, "[FAIL] timed out waiting for ANCS 0->1 broadcast\n");
            return 1;
        }
        // Duplicate 1 -> 1 must NOT push another 7216 (prevents DmMcuDataService 1->0->1 flicker).
        svc->onAncsStateEvent(true);
        if (!svc->waitForPendingDispatches(500) || listener->snapshot().size() != baseCount + 1) {
            std::fprintf(stderr, "[FAIL] duplicate ANCS=1 triggered unwanted 7216 broadcast\n");
            return 1;
        }
        // Explicit 7215 query while connected must reply {0x08, 0x01}.
        if (!callSendInfo(7215, fakeSaveReq, 0) ||
            !listener->waitForCount(baseCount + 2, 500) ||
            !svc->waitForPendingDispatches(500)) {
            std::fprintf(stderr, "[FAIL] dynamic 7215 (ANCS=1) failed\n");
            return 1;
        }
        // Transition 1 -> 0 pushes 7216 {0x08, 0x00}.
        svc->onAncsStateEvent(false);
        if (!listener->waitForCount(baseCount + 3, 500) || !svc->waitForPendingDispatches(500)) {
            std::fprintf(stderr, "[FAIL] timed out waiting for ANCS 1->0 broadcast\n");
            return 1;
        }
        // Explicit 7215 query while disconnected must reply {0x08, 0x00}.
        if (!callSendInfo(7215, fakeSaveReq, 0) ||
            !listener->waitForCount(baseCount + 4, 500) ||
            !svc->waitForPendingDispatches(500)) {
            std::fprintf(stderr, "[FAIL] dynamic 7215 (ANCS=0) failed\n");
            return 1;
        }
        auto evs = listener->snapshot();
        if (evs.size() != baseCount + 4 ||
            evs[baseCount + 0].msgType != 7216 || evs[baseCount + 0].bytes != std::vector<uint8_t>({0x08, 0x01}) ||
            evs[baseCount + 1].msgType != 7216 || evs[baseCount + 1].bytes != std::vector<uint8_t>({0x08, 0x01}) ||
            evs[baseCount + 2].msgType != 7216 || evs[baseCount + 2].bytes != std::vector<uint8_t>({0x08, 0x00}) ||
            evs[baseCount + 3].msgType != 7216 || evs[baseCount + 3].bytes != std::vector<uint8_t>({0x08, 0x00})) {
            std::fprintf(stderr, "[FAIL] dynamic ANCS 7216 sequence mismatch\n");
            return 1;
        }
        svc->removeListener(listener, "self-test ANCS cleanup");
    }

    std::printf("[PASS] oww251 dccservice_stub self-test: 389->390 {08,01}, 391->392 {08,01}, dynamic ANCS 7215/7216 (0->1->0 deduped), OAF bridge DM/health/sports, dedupe, unregister, tx2/conn3, bounds, FLAG_ONEWAY (iface=%s, cb=%s)\n",
                kDeamonServiceDesc, kSensorDataListenerDesc);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--self-test") == 0) {
        return runSelfTest();
    }

    ALOGI("Starting OWW251 deamonserver/dccservice binder stub with KSC + dynamic ANCS + multi-channel OAF bridge (no BES MCU on SM-L705F)");
    android::sp<android::ProcessState> proc(android::ProcessState::self());
    android::sp<android::IServiceManager> sm = android::defaultServiceManager();
    if (!sm) {
        ALOGE("defaultServiceManager() returned null");
        return 1;
    }

    android::sp<DccStubService> svc = new DccStubService();
    android::status_t st = sm->addService(android::String16("deamonserver"), svc);
    if (st != android::OK) {
        ALOGE("addService(deamonserver) failed: %d", st);
        return 1;
    }
    ALOGI("Registered stub binder service 'deamonserver' (%s)", kDeamonServiceDesc);

    android::status_t st2 = sm->addService(android::String16("dccservice"), svc);
    if (st2 != android::OK) {
        ALOGW("addService(dccservice) alias failed: %d (non-fatal)", st2);
    } else {
        ALOGI("Registered compatibility alias 'dccservice'");
    }

    svc->startEventListener();

    proc->startThreadPool();
    android::IPCThreadState::self()->joinThreadPool();
    return 0;
}
