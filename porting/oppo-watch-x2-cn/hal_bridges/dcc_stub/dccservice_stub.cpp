/*
 * Open-source Binder Service & Hardware SensorHub Bridge for OPPO `deamonserver`
 * / `dccservice` (Dual-Chip BES MCU daemon).
 *
 * OWW251's stock /system/etc/init/dccservice.rc runs `/system/bin/dccservice`
 * (`service deamonserver /system/bin/dccservice`) with `onrestart restart zygote`
 * (opening nonexistent `/dev/dcc_data` and `/dev/dcc_datah`), while `services.jar`
 * (`McuManagerService` -> `SensorHubManager.checkSensorHubServiceReady()`) polls
 * `ServiceManager.getService("deamonserver")` in a blocking main-thread loop
 * ("Checking DccService Ready ..."), causing Android Watchdog to SIGKILL
 * `system_server` + `zygote` after 60 s if `"deamonserver"` is absent.
 *
 * Protocol reverse-engineered from OWW251 `/system/lib/liboppoDeamonData.so`,
 * `wear-services.jar`, `HeyHealthService.apk`, `HeyHeartRate.apk`, `HeyAltitude.apk`,
 * and `HeyTemperature.apk` (verified across both A.125 and A.319):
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
 *   - Listener callback descriptor: `"com.oppo.sensorhub.service.ISensorDataChangedListener"`
 *       tx 1: notify(int msgType, McuData data) -> void (FLAG_ONEWAY async)
 *       McuData wire format (verified against OWW251 framework.jar):
 *         int32 nonNull (0 -> empty data, 1 -> read McuData)
 *         int32 len (clamped to [0, 16364])
 *         ceil(len / 4) little-endian uint32 words unpacked by McuData.intToBytes()
 *
 * On Samsung Galaxy Watch Ultra (SM-L705F, Exynos W1000, no BES2700 MCU), this
 * daemon:
 *   1. Registers `"deamonserver"` (and `"dccservice"` alias) immediately at boot.
 *   2. Handles KSC pairing ACKs (389->390, 391->392), dynamic ANCS state (7215/7216),
 *      and multi-channel MCU->OAF forwarding (wear:devicemanager, wear:health, wear:sports).
 *   3. Runs `SensorHubBridge`, which connects via `libandroid.so` `ASensorManager`
 *      to SM-L705F's real CHUB hardware sensors (through `oww_sensors_bridge` ->
 *      `SensorService`) and translates them into OPPO's native MCU Protobuf messages:
 *        - On/Off-Wrist (`406->405`, `408->407`)  <- Samsung Offbody Detector (type 34)
 *        - Raise-to-Wake / Drop-Wrist (`410`, `411/412`, IPowerManager.wakeUp)
 *                                                 <- wrist_tilt_gesture (26) + Samsung wrist down (69655)
 *        - Heart Rate realtime (`2317->2318`) & daily stats (`2311->2312`)
 *                                                 <- Samsung HR None Wakeup Sensor (type 21)
 *        - Barometer & Altitude (`15105->15106`, live `15109`)
 *                                                 <- LPS28DFW Barometer (type 6)
 *        - Daily Steps / Activity (`1795->1796`)  <- Samsung Step Counter (type 19)
 *        - Skin Temperature (`15877->15878`)      <- Samsung Skin Temp Sensor (type 69686, MLX90632)
 *        - A.319 CombinedStats (`7943->7944`)     <- Combined Daily + HR + Skin Temp snapshot
 */

#define LOG_TAG "oww251-dcc-stub"

#include <android/sensor.h>
#include <binder/Binder.h>
#include <binder/IPCThreadState.h>
#include <binder/IServiceManager.h>
#include <binder/Parcel.h>
#include <binder/ProcessState.h>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <log/log.h>
#include <sys/stat.h>
#include <poll.h>
#include <signal.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <utils/RefBase.h>
#include <utils/String16.h>
#include <utils/String8.h>

// Exact Android 11 (API 30) /system/lib/libsensor.so C++ ABI declarations (verified against
// OWW251 A.125 & A.319 ARM32 libsensor.so; avoids libandroid.so -> libandroid_runtime.so APEX deps).
struct ASensorEventQueue {
    void* looper;
    bool requestAdditionalInfo;
};
namespace android {
class Sensor {
public:
    const String8& getName() const;
    int32_t getType() const;
    bool isWakeUpSensor() const;
};
class SensorEventQueue : public ASensorEventQueue, public RefBase {
public:
    virtual ~SensorEventQueue();
    int getFd() const;
    ssize_t read(ASensorEvent* events, size_t numEvents);
    void sendAck(const ASensorEvent* events, int count);
    status_t enableSensor(Sensor const* sensor) const;
    status_t disableSensor(Sensor const* sensor) const;
    status_t setEventRate(Sensor const* sensor, int64_t ns) const;
};
class SensorManager {
public:
    static SensorManager& getInstanceForPackage(const String16& packageName);
    ssize_t getSensorList(Sensor const* const** list);
    sp<SensorEventQueue> createEventQueue(String8 packageName = String8(""), int mode = 0);
};
}  // namespace android

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

static const char* const kDeamonServiceDesc = "com.oppo.sensorhub.service.IDeamonService";
static const char* const kDataEventConnDesc = "com.oppo.sensorhub.service.IDataEventConnection";
static const char* const kSensorDataListenerDesc = "com.oppo.sensorhub.service.ISensorDataChangedListener";
static const char* const kPowerManagerDesc = "android.os.IPowerManager";
static const char* const kOafDmBridgeSocketName = "gw_oww251_oaf_dm_bridge";
static const char* const kDccEventsSocketName = "gw_oww251_dcc_events";

static constexpr int32_t kMaxPayloadBytes = 16364;  // Matches McuData.readFromParcel cap (0x3fec)
static constexpr size_t kOafDmBridgeMaxPayload = 16364; // Supports full multi-KB HeyHealthService sync payloads over RFCOMM & BLE
static constexpr uint8_t kOafDmBridgeMagic[4] = {'G', 'W', 'D', 'M'};
static constexpr uint8_t kOafInboundReqMagic[4] = {'G', 'W', 'O', 'R'};
static constexpr size_t kOafInboundMaxPayload = 2040u;
static constexpr uint8_t kDccEventMagic[4] = {'G', 'W', 'E', 'V'};
static constexpr uint8_t kDccEventAckMagic[4] = {'G', 'W', 'A', 'K'};
static constexpr uint8_t kDccEventTypeAncs = 1u;
static constexpr uint8_t kDccEventTypeEcgLead = 2u;
static constexpr uint8_t kDccEventTypeAfeEcgActive = 3u;
static constexpr uint8_t kDccEventTypeOafLink = 4u;
static constexpr uint8_t kDccAfeAckOk = 0u;
static constexpr uint8_t kDccAfeAckBusy = 1u;
static constexpr uint8_t kDccAfeAckError = 2u;
static constexpr uint8_t kOafBridgeChanDm = 0u;
static constexpr uint8_t kOafBridgeChanHealth = 1u;
static constexpr uint8_t kOafBridgeChanSports = 2u;
static constexpr uint8_t kOafBridgeChanOobe = 3u;
static constexpr size_t kMaxListeners = 64;
static constexpr uint32_t kDefaultResponseDelayMs = 30;
static constexpr uint32_t kLogFirstN = 200;
static constexpr uint32_t kLogEveryN = 100;
static constexpr const char* kDefaultSysPermPath = "/data/system/oww251_sys_permission.pb";

// Verified A.319/AOSP-11 IPowerManager transaction codes (framework.jar IPowerManager$Stub$Proxy).
static constexpr uint32_t kPowerTxWakeUp = 12u;
static constexpr uint32_t kPowerTxGoToSleep = 13u;
static constexpr uint32_t kPowerTxIsInteractive = 16u;
static constexpr int32_t kWakeReasonGesture = 4;        // PowerManager.WAKE_REASON_GESTURE
static constexpr int32_t kGoToSleepReasonTimeout = 2;   // PowerManager.GO_TO_SLEEP_REASON_TIMEOUT

// Verified OWW251/OWW261 MCU message IDs (raw msgType or (classId << 8) | msgId).
static constexpr int32_t kMcuMsgPreferenceBody = 372;     // PreferenceProvider$PreferenceBody (cmd=7 lift-wrist switch, cmd=8 screen status)
static constexpr int32_t kMcuMsgOwSwitchResp = 405;       // PreferenceProvider$ResponseOWSwitchStatus
static constexpr int32_t kMcuMsgOwSwitchReq = 406;
static constexpr int32_t kMcuMsgOwStatusResp = 407;       // PreferenceProvider$OWStatus (1=on-wrist, 0=off-wrist)
static constexpr int32_t kMcuMsgOwStatusReq = 408;
static constexpr int32_t kMcuMsgLiftWristUpdate = 410;    // WristProto$liftwrist_response_update_status_t (0=drop, 1=lift)
static constexpr int32_t kMcuMsgLiftWristSwitchReq = 411; // Set/query lift-wrist switch
static constexpr int32_t kMcuMsgLiftWristSwitchResp = 412;// WristProto$liftwrist_switch_response_info_t (1=ON, 2=OFF)

static constexpr int32_t kMcuMsgSysPermissionNotify = (4 << 8) | 89;   // 1113: MCU -> AP screenshot/app permission state
static constexpr int32_t kMcuMsgSysPermissionQuery = (4 << 8) | 90;    // 1114: AP -> MCU query cached permission state
static constexpr int32_t kMcuMsgSysPermissionRefresh = (4 << 8) | 91;  // 1115: AP -> MCU refresh phone permissions (DM cmd 142)

static constexpr int32_t kMcuMsgHrvMeasureReq = (5 << 8) | 27;       // 1307: Stress$HrvMeasureRequest {1:mode}
static constexpr int32_t kMcuMsgHrvMeasureStartResp = (5 << 8) | 28; // 1308: Stress$HrvMeasureStartResponse
static constexpr int32_t kMcuMsgHrvMeasureCloseReq = (5 << 8) | 29;  // 1309: Stress$HrvMeasureCloseRequest
static constexpr int32_t kMcuMsgHrvMeasureStopResp = (5 << 8) | 30;  // 1310: Stress$HrvMeasureStopResponse
static constexpr int32_t kMcuMsgHrvMeasureDataResp = (5 << 8) | 38;  // 1318: Stress$HrvMeasureDataResponse

static constexpr int32_t kMcuMsgDailyOxygenStatsReq = (6 << 8) | 7;   // 1543: SpO2$DailyOxygenStatsReq
static constexpr int32_t kMcuMsgDailyOxygenStatsResp = (6 << 8) | 8;  // 1544: SpO2$DailyOxygenStatsData
static constexpr int32_t kMcuMsgSpo2MeasureReq = (6 << 8) | 11;       // 1547: SpO2$SpO2MeasureRequest {1:switch, 2:interval}
static constexpr int32_t kMcuMsgSpo2MeasureResp = (6 << 8) | 12;     // 1548: SpO2$SpO2MeasureResponse
static constexpr int32_t kMcuMsgAssessmentPwvReq = (6 << 8) | 17;    // 1553: Assessment$PwvStatusSetRequest {1:status}

static constexpr int32_t kMcuMsgDailyStatsReq = (7 << 8) | 3;     // 1795: ActivityStatsFetcher
static constexpr int32_t kMcuMsgDailyStatsResp = (7 << 8) | 4;    // 1796: Daily$DailyUiStats

// Verified OWW251 A.319 HeySports & AI SportCoach MCU message IDs (class 8 + 341).
static constexpr int32_t kMcuMsgSportSensorData = 341;            // Sports$SensorData {1:ts, 2:hr, 3:cal}
static constexpr int32_t kMcuMsgSportPreAction = (8 << 8) | 55;   // 2103: Sports pre-start warmup
static constexpr int32_t kMcuMsgSportTypeListReq = (8 << 8) | 57; // 2105 -> 2106
static constexpr int32_t kMcuMsgSportTypeListResp = (8 << 8) | 58;
static constexpr int32_t kMcuMsgSportTargetReq = (8 << 8) | 59;   // 2107 -> 2108
static constexpr int32_t kMcuMsgSportTargetResp = (8 << 8) | 60;
static constexpr int32_t kMcuMsgSportsTypeDataCtrl = (8 << 8) | 105; // 2153: Sports$SportsTypeDataControl
static constexpr int32_t kMcuMsgSportsTypeDataRes = (8 << 8) | 106;  // 2154: Sports$SportsTypeDataRes
static constexpr int32_t kMcuMsgSportSettingsReq = (8 << 8) | 111;   // 2159: Sports$SettingsActionData
static constexpr int32_t kMcuMsgSportSettingsResp = (8 << 8) | 112;  // 2160: Sports$SettingsActionResData
static constexpr int32_t kMcuMsgSportBeginReq = (8 << 8) | 131;      // 2179: Sports$SportBeginRequest
static constexpr int32_t kMcuMsgSportControlReq = (8 << 8) | 133;    // 2181: Sports$SportControl (pause/resume)
static constexpr int32_t kMcuMsgStartSportResp = (8 << 8) | 134;     // 2182: Sports$StartSportResponse (LU1/m0)
static constexpr int32_t kMcuMsgSportStopReq = (8 << 8) | 141;       // 2189: Sports$SportStopRequest
static constexpr int32_t kMcuMsgSportStopResp = (8 << 8) | 142;      // 2190: Sports$SportStopResponse
static constexpr int32_t kMcuMsgSwitchToMcuReq = (8 << 8) | 171;     // 2219: Sports$SwitchToMcu
static constexpr int32_t kMcuMsgSwitchToMcuResp = (8 << 8) | 172;    // 2220: Sports$SwitchToMcuResponse
static constexpr int32_t kMcuMsgSportCoachDataReq = (8 << 8) | 187;  // 2235 -> 2236 SportCoach$CoachData
static constexpr int32_t kMcuMsgSportCoachDataResp = (8 << 8) | 188;
static constexpr int32_t kMcuMsgSportCoachDataSet = (8 << 8) | 189;  // 2237 -> 2236
static constexpr int32_t kMcuMsgSportCoachStatusReq = (8 << 8) | 191;// 2239 -> 2240
static constexpr int32_t kMcuMsgSportCoachStatusResp = (8 << 8) | 192;
static constexpr int32_t kMcuMsgSportCoachPlanReq = (8 << 8) | 197;  // 2245 -> 2246
static constexpr int32_t kMcuMsgSportCoachPlanResp = (8 << 8) | 198;
static constexpr int32_t kMcuMsgSportWeeklyPlanReq = (8 << 8) | 199; // 2247 -> 2248 SportCoach$WeeklyPlan
static constexpr int32_t kMcuMsgSportWeeklyPlanResp = (8 << 8) | 200;
static constexpr int32_t kMcuMsgSportCourseListReq = (8 << 8) | 205; // 2253 -> 2254 Sports$CourseList
static constexpr int32_t kMcuMsgSportCourseListResp = (8 << 8) | 206;
static constexpr int32_t kMcuMsgSportFatMaxReq = (8 << 8) | 213;     // 2261 -> 2262 Sports$FatMaxDataResponse
static constexpr int32_t kMcuMsgSportFatMaxResp = (8 << 8) | 214;

static constexpr int32_t kMcuMsgHrStatsReq = (9 << 8) | 7;        // 2311: HeartRate$HrStatsDataReq
static constexpr int32_t kMcuMsgHrStatsResp = (9 << 8) | 8;       // 2312: HeartRate$HrStatsDataRsp
static constexpr int32_t kMcuMsgHrSwitchReq = (9 << 8) | 13;      // 2317: HeartRate$Switch {1:enable, 2:interval}
static constexpr int32_t kMcuMsgHrRealtimeResp = (9 << 8) | 14;   // 2318: HeartRate$Heart {1:hr, 2:accuracy, 3:state}

static constexpr int32_t kMcuMsgSleepBreathDetailReq = (10 << 8) | 3;  // 2563: SleepBreathDetailFetcher
static constexpr int32_t kMcuMsgSleepBreathDetailResp = (10 << 8) | 4; // 2564: SensorOsa$SensorOsaPacket

static constexpr int32_t kMcuMsgPasswordSyncReq = (13 << 8) | 19;  // 3347: PasswordProto$SyncSettingPasswordStatus
static constexpr int32_t kMcuMsgPasswordSyncResp = (13 << 8) | 20; // 3348: PasswordSet(SyncMcu)Activity ACK
static constexpr int32_t kMcuMsgEcgLeadOnResp = (13 << 8) | 58;    // 3386: Ecg$EcgLeadOnStatus {1:status, 2:ts}

static constexpr int32_t kMcuMsgCombinedStatsReq = (31 << 8) | 7; // 7943: Common$CombinedStatsDataReq (A.319)
static constexpr int32_t kMcuMsgCombinedStatsResp = (31 << 8) | 8;// 7944: Common$CombinedStatsDataRsp (A.319)

static constexpr int32_t kMcuMsgAltitudeReq = (59 << 8) | 1;      // 15105: AltitudePressure$AltitudeBaroReq
static constexpr int32_t kMcuMsgAltitudeResp = (59 << 8) | 2;     // 15106: AltitudePressure$AltitudePressureData
static constexpr int32_t kMcuMsgAltitudePush = (59 << 8) | 5;     // 15109: AltitudePressure$AltitudePressureData (live)

static constexpr int32_t kMcuMsgTempDetailReq = (62 << 8) | 3;    // 15875: TemperatureStatsDetailFetcher
static constexpr int32_t kMcuMsgTempDetailResp = (62 << 8) | 4;   // 15876: Temperature$TemperatureStatsPacket
static constexpr int32_t kMcuMsgTempStatsReq = (62 << 8) | 5;     // 15877: TemperatureMcuDataFetcher
static constexpr int32_t kMcuMsgTempStatsResp = (62 << 8) | 6;    // 15878: Temperature$McuTemperatureStatsRecord
static constexpr int32_t kMcuMsgTempStateSet = (62 << 8) | 9;     // 15881: Temperature$TemperatureState {1:symptoms, 2:behaviors}

static constexpr int32_t kMcuMsgHealthSwitchSet = (63 << 8) | 1;       // 16129: HealthSwitchFetcher Settings$HostSet
static constexpr int32_t kMcuMsgHealthSwitchAck = (63 << 8) | 2;       // 16130: HealthSwitchFetcher ACK
static constexpr int32_t kMcuMsgHealthAllSwReq = (63 << 8) | 5;        // 16133: HealthSwitchFetcher query all switches
static constexpr int32_t kMcuMsgHealthAllSwResp = (63 << 8) | 6;       // 16134: Settings$McuAllSw
static constexpr int32_t kMcuMsgSleepRestSettingsReq = (63 << 8) | 9;  // 16137: SleepRestSettings query
static constexpr int32_t kMcuMsgSleepRestSettingsResp = (63 << 8) | 10;// 16138: Sleep$SleepRestSettings

static constexpr int32_t kMcuMsgSafetyPrepareRsp = (67 << 8) | 13;// 17165: HeySafety Safety$SafetyPrepareRsp

static constexpr int32_t kMcuMsgOsaDataReq = (69 << 8) | 1;       // 17665 -> 17666 Osa$OsaData
static constexpr int32_t kMcuMsgOsaDataResp = (69 << 8) | 2;      // 17666: Osa$OsaData
static constexpr int32_t kMcuMsgOsaStateReq = (69 << 8) | 3;      // 17667 -> 17668 Osa$OsaState
static constexpr int32_t kMcuMsgOsaStateResp = (69 << 8) | 4;     // 17668: Osa$OsaState
static constexpr int32_t kMcuMsgOsaStateSet = (69 << 8) | 5;      // 17669: AP -> MCU Osa$OsaState
static constexpr int32_t kMcuMsgOsaActiveQueryReq = (69 << 8) | 7;// 17671: OsaBinderImpl.queryActive()
static constexpr int32_t kMcuMsgOsaActiveQueryResp = (69 << 8) | 8;// 17672: Osa$OsaActive {1:state, 2:errorCode}

static constexpr int32_t kMcuMsgBmSwitchReq = (110 << 8) | 1;         // 28161: BmSwitchProto$switch_screen_mcu_request_t
static constexpr int32_t kMcuMsgBmSwitchResp = (110 << 8) | 2;        // 28162: BmSwitchProto$switch_screen_mcu_response_t
static constexpr int32_t kMcuMsgBmSwitchSuccessReq = (110 << 8) | 3;  // 28163: BmSwitchProto$switch_screen_mcu_success_request_t
static constexpr int32_t kMcuMsgBmSwitchSuccessResp = (110 << 8) | 4; // 28164: BmSwitchToMcu ACK
static constexpr int32_t kMcuMsgBmScreenshotTransfer = (110 << 8) | 49;  // 28209: BmSwitchProto$host_transfer_screenshot_info_t

// SM-L705F hardware sensor types exposed by oww_sensors_bridge.
static constexpr int32_t kSensorTypeLight = 5;
static constexpr int32_t kSensorTypePressure = 6;
static constexpr int32_t kSensorTypeStepCounter = 19;
static constexpr int32_t kSensorTypeHeartRate = 21;
static constexpr int32_t kSensorTypeWristTiltGesture = 26;
static constexpr int32_t kSensorTypeLowLatencyOffbody = 34;
static constexpr int32_t kSensorTypeSamsungWristDown = 69655;  // com.samsung.sensor.wrist_down
static constexpr int32_t kSensorTypeSamsungSkinTemp = 69686;   // com.samsung.sensor.skin_temp

// SM-L705F vendor.samsung.semsensorservices.ISemSensorServices/default sensor types
// (verified against /vendor/lib/hw/sensors.default.so sendDataCallback callers).
static constexpr int32_t kSemTypeStress = 32;         // StressSensor
static constexpr int32_t kSemTypeSpo2Manual = 35;     // SPO2ManualSensor
static constexpr int32_t kSemTypeHrVariability = 57;  // HRVariabilitySensor (lib_hrvariability)
static constexpr int32_t kSemClientIdDcc = 0x4f57;    // Unique clientId for oww_dcc_stub
static constexpr const char* kDisplayOffGuardPath = "/dev/.oww251_display_off";
static constexpr const char* kDefaultHealthStatePath = "/data/system/oww251_health_state.dat";

// Standard sensor timing/retention policy (strictly on-demand by default; opt-in low-duty background scheduler).
static constexpr int64_t kHrMeasureMaxDurationMs = 60000;   // Non-extendable safety cap if HeyHeartRate exits without enable=0
static constexpr int64_t kHrOpticalWarmupMs = 12000;        // Samsung BioActive PPG optical AGC cold-start lock window
static constexpr int64_t kHrFreshOffbodyGraceMs = 5000;     // Grace window even after fresh post-start Offbody=0
static constexpr int64_t kHrOneShotTimeoutMs = 12000;       // Brief on-demand HR cap (never armed by read-only stats)
static constexpr int64_t kSportPreWarmMaxMs = 20000;        // Non-extendable cap on sport prep screen if user backs out
static constexpr int64_t kSpo2MeasureMaxDurationMs = 45000; // Non-extendable safety cap + honest timeout for SpO2 manual measure
static constexpr int64_t kSpo2CheckupCacheFreshMs = 900000;  // 15-min real SpO2 cache (monotonic or persisted) during active ECG
static constexpr int64_t kSpo2PostEcgRefreshWindowMs = 150000; // Max wait for ECG end to run 1 post-checkup real SpO2 refresh
static constexpr int64_t kSpo2OpticalWarmupMs = 5000;       // Red/IR PPG AGC settle before surfacing LOWSQ/MOTION warning
static constexpr int64_t kSpo2ReminderMinIntervalMs = 2500; // Throttle genuine MOTION/LOWSQ reminders
static constexpr int64_t kHrvMeasureMaxDurationMs = 65000;  // Non-extendable safety cap for HRV/Stress & 60s checkup
static constexpr int64_t kAssessmentLeadWatchMaxMs = 95000; // 60s Checkup ECG+PWV window (finger wait + 60s run; auto-cancels on screen-off/off-wrist)
static constexpr int64_t kBaroSampleDurationMs = 4000;      // Brief on-demand barometer window (auto-stops on first reply)
static constexpr int64_t kBaroCacheFreshMs = 60000;         // Serve cached barometer reading within 60s with zero HW activation
static constexpr int64_t kTempSampleDurationMs = 75000;     // Covers SM-L705F SkinTempHandler FREQUENCY=60s (auto-stops on first sample)
static constexpr int64_t kTempOnDemandDwellMs = 3000;       // Require >=3s confirmed on-wrist (rejects 0ms brief hand touch)
static constexpr int64_t kTempOnDemandMinIntervalMs = 1800000; // Rate-limit MLX90632 probe to once per 30 min AFTER a real sample succeeds
static constexpr int64_t kTempRetryCooldownMs = 60000;      // Retry eligible after 60s if a SkinTemp probe times out without a sample
static constexpr int64_t kOffbodyZeroDebounceMs = 1800;     // Inline zero-thread debounce for transient CHUB Offbody=0 glitches
static constexpr int64_t kGestureDebounceMs = 1200;
static constexpr int64_t kStepPushMinIntervalMs = 3000;
static constexpr int64_t kBaroPushMinIntervalMs = 2000;
static constexpr int64_t kHealthStateSaveMinIntervalMs = 30000;
static constexpr int64_t kAfeEcgCooldownMs = 450;           // AFE4510S settle guard after ECG stops before SemSensor SpO2/HRV
// Opt-in low-duty-cycle background health scheduler (ALL switches default OFF; strictly requires confirmed sustained
// ON-WRIST wear >= 60s so momentary hand placement NEVER activates optical/bio sensors, single probe at a time,
// stops sensor immediately on first valid sample, off-wrist, or hard timeout). Native OPPO Health Settings (MCU 16129)
// toggles work natively; set persist.gw.bg_health_probes=0 to globally suppress even opted-in background probes.
static constexpr const char* kPropBgHealthProbes = "persist.gw.bg_health_probes";
static constexpr int64_t kBgBootWarmupDelayMs = 60000;      // Wait 60s after boot before any opt-in background probes
static constexpr int64_t kBgOnWristDwellMs = 60000;         // Require 60s continuous on-wrist wear before any opt-in bg probe
static constexpr int64_t kBgHrIntervalMs = 1800000;         // 30 min opt-in periodic HR (disables immediately on valid BPM)
static constexpr int64_t kBgHrProbeMaxMs = 15000;
static constexpr int64_t kBgTempIntervalMs = 3600000;       // 60 min opt-in periodic MLX90632 wrist skin temperature
static constexpr int64_t kBgTempProbeMaxMs = 75000;         // Covers SM-L705F SkinTempHandler FREQUENCY=60s (auto-stops on first sample)
static constexpr int64_t kBgStressIntervalMs = 3600000;     // 60 min opt-in periodic HRV/Stress (paused during nighttime screen-off)
static constexpr int64_t kBgStressProbeMaxMs = 30000;
static constexpr int64_t kBgSpo2IntervalMs = 3600000;       // 60 min opt-in periodic SpO2 (30 min during Sleep Mode + OSA)
static constexpr int64_t kBgSpo2SleepOsaIntervalMs = 1800000;
static constexpr int64_t kBgSpo2ProbeMaxMs = 30000;
static constexpr int64_t kBgOpticalStaggerMs = 120000;      // Minimum 2 min gap between optical background probes
static constexpr size_t kMaxAltitudeHistory = 24;
static constexpr size_t kMaxSkinTempRecords = 32;
static constexpr float kSeaLevelHpa = 1013.25f;
static constexpr float kWristSkinBaselineC = 33.5f;

// BEGIN GW_V044_HOST_TESTABLE_DISPLAY_WATCHER
static std::atomic<const char*> gDisplayOffGuardPathOverride{nullptr};

const char* activeDisplayOffGuardPath() {
    const char* ov = gDisplayOffGuardPathOverride.load(std::memory_order_acquire);
    return (ov && ov[0] != '\0') ? ov : kDisplayOffGuardPath;
}

static std::atomic<int> gLastKnownDisplayOff{-1};

bool isDisplayOffGuardActive() {
    int fd = -1;
    do {
        fd = open(activeDisplayOffGuardPath(), O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        if (errno == ENOENT) {
            gLastKnownDisplayOff.store(0, std::memory_order_release);
            return false;
        }
        const int last = gLastKnownDisplayOff.load(std::memory_order_acquire);
        return (last == 1);
    }
    char ch = '\0';
    ssize_t nr = -1;
    do {
        nr = read(fd, &ch, 1);
    } while (nr < 0 && errno == EINTR);
    close(fd);
    if (nr == 1 && (ch == '0' || ch == '1')) {
        const int val = (ch == '1') ? 1 : 0;
        gLastKnownDisplayOff.store(val, std::memory_order_release);
        return (val == 1);
    }
    // Preserve last valid display state across transient empty/short reads.
    const int last = gLastKnownDisplayOff.load(std::memory_order_acquire);
    return (last == 1);
}

// Zero-polling, zero-spurious-wakeup inotify watcher for /dev/.oww251_display_off.
// composer_drm_bridge updates the file in-place via O_TRUNC ("0\n"/"1\n"), which emits
// IN_MODIFY/IN_CLOSE_WRITE rather than IN_CREATE/IN_DELETE. Watch the file directly once
// present and remove the /dev directory watch immediately so unrelated /dev churn never
// wakes the daemon while screen is off.
class DisplayOffWatcher {
public:
    explicit DisplayOffWatcher(const char* path = nullptr)
        : mPath((path && path[0] != '\0') ? path : activeDisplayOffGuardPath()) {
        mIfd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        ensureWatch();
    }

    ~DisplayOffWatcher() {
        if (mIfd >= 0) close(mIfd);
    }

    DisplayOffWatcher(const DisplayOffWatcher&) = delete;
    DisplayOffWatcher& operator=(const DisplayOffWatcher&) = delete;

    int fd() const { return mIfd; }
    bool hasFileWatch() const { return mFileWd >= 0; }
    bool hasDirWatch() const { return mDirWd >= 0; }

    void ensureWatch() {
        if (mIfd < 0) return;
        if (mFileWd < 0) {
            mFileWd = inotify_add_watch(
                mIfd, mPath.c_str(),
                IN_CLOSE_WRITE | IN_MODIFY | IN_ATTRIB | IN_DELETE_SELF | IN_MOVE_SELF);
            if (mFileWd >= 0 && mDirWd >= 0) {
                (void)inotify_rm_watch(mIfd, mDirWd);
                mDirWd = -1;
            }
        }
        if (mFileWd < 0 && mDirWd < 0) {
            const size_t slash = mPath.rfind('/');
            const std::string dir = (slash == std::string::npos || slash == 0u)
                ? std::string("/") : mPath.substr(0, slash);
            mDirWd = inotify_add_watch(mIfd, dir.c_str(), IN_CREATE | IN_MOVED_TO);
            // Close TOCTOU race if file appeared between first add_watch and dir add_watch.
            mFileWd = inotify_add_watch(
                mIfd, mPath.c_str(),
                IN_CLOSE_WRITE | IN_MODIFY | IN_ATTRIB | IN_DELETE_SELF | IN_MOVE_SELF);
            if (mFileWd >= 0 && mDirWd >= 0) {
                (void)inotify_rm_watch(mIfd, mDirWd);
                mDirWd = -1;
            }
        }
    }

    bool drainAndRefresh() {
        if (mIfd < 0) return false;
        bool any = false;
        alignas(struct inotify_event) uint8_t ibuf[512];
        for (;;) {
            ssize_t nr = read(mIfd, ibuf, sizeof(ibuf));
            if (nr <= 0) break;
            any = true;
            size_t off = 0;
            while (off + sizeof(struct inotify_event) <= static_cast<size_t>(nr)) {
                const auto* ie = reinterpret_cast<const struct inotify_event*>(ibuf + off);
                if (mFileWd >= 0 && ie->wd == mFileWd &&
                    (ie->mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_IGNORED))) {
                    mFileWd = -1;
                } else if (mDirWd >= 0 && ie->wd == mDirWd && (ie->mask & IN_IGNORED)) {
                    mDirWd = -1;
                }
                off += sizeof(struct inotify_event) + ie->len;
            }
        }
        ensureWatch();
        return any;
    }

private:
    std::string mPath;
    int mIfd = -1;
    int mFileWd = -1;
    int mDirWd = -1;
};
// END GW_V044_HOST_TESTABLE_DISPLAY_WATCHER

bool readSystemPropBool(const char* key, bool defaultVal) {
    if (!key || key[0] == '\0') return defaultVal;
    if (const char* envVal = std::getenv(key)) {
        if (std::strcmp(envVal, "1") == 0 || std::strcmp(envVal, "true") == 0) return true;
        if (std::strcmp(envVal, "0") == 0 || std::strcmp(envVal, "false") == 0) return false;
    }
    using PropGetFn = int (*)(const char*, char*);
    static PropGetFn sPropGet = reinterpret_cast<PropGetFn>(dlsym(RTLD_DEFAULT, "__system_property_get"));
    if (sPropGet) {
        char buf[96] = {};
        if (sPropGet(key, buf) > 0) {
            if (std::strcmp(buf, "1") == 0 || std::strcmp(buf, "true") == 0) return true;
            if (std::strcmp(buf, "0") == 0 || std::strcmp(buf, "false") == 0) return false;
        }
    }
    return defaultVal;
}

bool isBgHealthProbesAllowed() {
    // All background switches default OFF (and legacy v2 flags reset to OFF on upgrade),
    // while native OPPO Health Settings (MCU 16129) toggles continue to work out-of-the-box.
    // Users can globally opt out even when switches are toggled ON via persist.gw.bg_health_probes=0.
    return readSystemPropBool(kPropBgHealthProbes, true);
}

// BEGIN GW_A319_HOST_TESTABLE_BG_SCHEDULER
enum class BgProbeKind : uint8_t {
    None = 0,
    Temp = 1,
    Hr = 2,
    Stress = 3,
    Spo2 = 4,
};

struct BgSensorScheduleInput {
    int64_t nowMs = 0;
    int64_t bootStartMs = 0;
    int64_t onWristSinceMs = 0;
    bool hasOffbody = false;
    uint32_t onWristState = 0u;
    bool displayOff = false;
    bool nightOrSleep = false;
    bool sleepModeActive = false;
    int64_t msUntilNightBoundary = -1;
    int64_t retryBackoffUntilMs = 0;
    bool hasSkinTempSensor = false;
    bool hasHrSensor = false;
    bool hasSkinTempSample = false;
    bool bgHrEnabled = false;
    bool bgTempEnabled = false;
    bool bgStressEnabled = false;
    bool bgSpo2Enabled = false;
    bool bgOsaEnabled = false;
    bool fgBusy = false;
    bool anyBgProbeActive = false;
    int64_t lastBgHrMs = 0;
    int64_t lastBgTempMs = 0;
    int64_t lastBgStressMs = 0;
    int64_t lastBgSpo2Ms = 0;
    int64_t lastBgOpticalDoneMs = 0;
};

struct BgSensorScheduleOutput {
    BgProbeKind startProbe = BgProbeKind::None;
    int64_t nextWaitMs = -1;
};

static BgSensorScheduleOutput evaluateBgSensorSchedule(const BgSensorScheduleInput& in) {
    BgSensorScheduleOutput out{};
    // Require real Offbody confirmation of ON-WRIST; never fire background probes on boot default or off-wrist.
    if (!in.hasOffbody || in.onWristState != 1u) {
        return out;
    }
    // Prefer real Sleep Mode (even daytime naps); fallback 22:00..08:00 OSA window requires display OFF
    // so actively reading notifications at 22:15 never triggers sleep SpO2 prematurely.
    const bool effectiveSleep = in.sleepModeActive || (in.nightOrSleep && in.displayOff);
    const bool spo2BgWanted = in.bgSpo2Enabled || (in.bgOsaEnabled && effectiveSleep);
    const bool osaWaitingForWindow = in.bgOsaEnabled && !effectiveSleep;
    const bool stressAllowedNow = in.bgStressEnabled && !(in.displayOff && (in.sleepModeActive || in.nightOrSleep));
    const bool anyEnabled = (in.hasSkinTempSensor && in.bgTempEnabled) ||
                            (in.hasHrSensor && in.bgHrEnabled) ||
                            in.bgStressEnabled || spo2BgWanted || osaWaitingForWindow;
    if (!anyEnabled) {
        return out;  // Zero periodic wakeups when all opt-in background switches are OFF (default).
    }

    // Pure event-driven wait while foreground/ECG/workout or another background probe owns the sensors
    // (completion already wakes sensorHubWorkerLoop via wakeSensorLooper -> eliminates 5s busy polling).
    if (in.fgBusy || in.anyBgProbeActive) {
        out.nextWaitMs = -1;
        return out;
    }

    const int64_t bootRem = (in.bootStartMs + kBgBootWarmupDelayMs) - in.nowMs;
    const bool warmedUp = (bootRem <= 0);
    const int64_t dwellRem = (in.onWristSinceMs > 0)
        ? ((in.onWristSinceMs + kBgOnWristDwellMs) - in.nowMs)
        : kBgOnWristDwellMs;
    const bool dwellReady = (in.onWristSinceMs > 0 && dwellRem <= 0);

    const int64_t spo2IntervalMs =
        (in.bgOsaEnabled && effectiveSleep) ? kBgSpo2SleepOsaIntervalMs : kBgSpo2IntervalMs;
    const int64_t optStaggerRem = (in.lastBgOpticalDoneMs > 0)
        ? ((in.lastBgOpticalDoneMs + kBgOpticalStaggerMs) - in.nowMs)
        : 0;
    const bool optStaggerReady = (optStaggerRem <= 0);
    const int64_t backoffRem = (in.retryBackoffUntilMs > in.nowMs)
        ? (in.retryBackoffUntilMs - in.nowMs)
        : 0;

    if (warmedUp && dwellReady && backoffRem <= 0) {
        const bool tempDue = in.hasSkinTempSensor && in.bgTempEnabled &&
                             ((in.lastBgTempMs == 0 && (!in.hasSkinTempSample ||
                                                        (in.nowMs - in.bootStartMs) >= kBgTempIntervalMs)) ||
                              (in.lastBgTempMs > 0 && (in.nowMs - in.lastBgTempMs) >= kBgTempIntervalMs));
        const bool hrDue = in.hasHrSensor && in.bgHrEnabled && optStaggerReady &&
                           (in.lastBgHrMs == 0 || (in.nowMs - in.lastBgHrMs) >= kBgHrIntervalMs);
        const bool stressDue = stressAllowedNow && optStaggerReady &&
                               (in.lastBgStressMs == 0 || (in.nowMs - in.lastBgStressMs) >= kBgStressIntervalMs);
        const bool spo2Due = spo2BgWanted && optStaggerReady &&
                             (in.lastBgSpo2Ms == 0 || (in.nowMs - in.lastBgSpo2Ms) >= spo2IntervalMs);
        if (tempDue) {
            out.startProbe = BgProbeKind::Temp;
        } else if (hrDue) {
            out.startProbe = BgProbeKind::Hr;
        } else if (stressDue) {
            out.startProbe = BgProbeKind::Stress;
        } else if (spo2Due) {
            out.startProbe = BgProbeKind::Spo2;
        }
        if (out.startProbe != BgProbeKind::None) {
            // Probe starts immediately and is governed by its own probe deadline; no 5s retry poll needed.
            out.nextWaitMs = -1;
            return out;
        }
    }

    int64_t earliestDueMs = -1;
    auto considerWait = [&](int64_t rem) {
        if (rem < 0) return;
        const int64_t clamped = std::max<int64_t>(5000LL, rem);
        if (earliestDueMs < 0 || clamped < earliestDueMs) earliestDueMs = clamped;
    };
    if (backoffRem > 0) {
        considerWait(backoffRem);
    } else if (!warmedUp || !dwellReady) {
        const bool anyImmediateCandidate = (in.hasSkinTempSensor && in.bgTempEnabled) ||
                                           (in.hasHrSensor && in.bgHrEnabled) ||
                                           stressAllowedNow || spo2BgWanted;
        if (anyImmediateCandidate) {
            considerWait(std::max<int64_t>(warmedUp ? 0LL : bootRem, dwellReady ? 0LL : dwellRem));
        } else if (osaWaitingForWindow && !in.nightOrSleep && in.msUntilNightBoundary > 0) {
            considerWait(in.msUntilNightBoundary);
        } else if (in.bgStressEnabled && !stressAllowedNow) {
            considerWait((in.msUntilNightBoundary > 0) ? in.msUntilNightBoundary : 1800000LL);
        }
    } else {
        if (in.hasSkinTempSensor && in.bgTempEnabled) {
            const int64_t rem = (in.lastBgTempMs > 0)
                ? (in.lastBgTempMs + kBgTempIntervalMs - in.nowMs)
                : (in.hasSkinTempSample ? (in.bootStartMs + kBgTempIntervalMs - in.nowMs) : 5000LL);
            considerWait(rem);
        }
        if (in.hasHrSensor && in.bgHrEnabled) {
            const int64_t rem = (in.lastBgHrMs > 0) ? (in.lastBgHrMs + kBgHrIntervalMs - in.nowMs) : 5000LL;
            considerWait(std::max<int64_t>(rem, optStaggerRem));
        }
        if (stressAllowedNow) {
            const int64_t rem = (in.lastBgStressMs > 0) ? (in.lastBgStressMs + kBgStressIntervalMs - in.nowMs) : 5000LL;
            considerWait(std::max<int64_t>(rem, optStaggerRem));
        } else if (in.bgStressEnabled) {
            // Stress paused during nighttime/sleep screen-off; wake cleanly at morning boundary if known.
            considerWait((in.msUntilNightBoundary > 0) ? in.msUntilNightBoundary : 1800000LL);
        }
        if (spo2BgWanted) {
            const int64_t rem = (in.lastBgSpo2Ms > 0) ? (in.lastBgSpo2Ms + spo2IntervalMs - in.nowMs) : 5000LL;
            considerWait(std::max<int64_t>(rem, optStaggerRem));
        } else if (osaWaitingForWindow) {
            // Daytime OSA-only: sleep directly to the 22:00 night boundary (plus wall-clock jump timerfd)
            // instead of returning -1 forever; if already past 22:00 with screen ON, wait event-driven for screen-off.
            if (!in.nightOrSleep && in.msUntilNightBoundary > 0) {
                considerWait(in.msUntilNightBoundary);
            }
        }
    }
    if (earliestDueMs > 0) {
        // Allow up to 14h timerfd sleeps (daytime 08:00->22:00 OSA boundary) with zero intermediate wakeups.
        out.nextWaitMs = std::min<int64_t>(earliestDueMs, 50400000LL);
    }
    return out;
}
// END GW_A319_HOST_TESTABLE_BG_SCHEDULER

// BEGIN GW_V045_HOST_TESTABLE_AFE_ARBITER
// Unified BioActive AFE4510S / CHUB Optical Hardware Arbitration:
//   Strict mutual exclusion among optical channels: ECG (exclusive) > SpO2 (35) > HRV/Stress (57+32) > HR (21).
//   - Non-optical channels (SkinTemp IR thermopile, Barometer, Offbody, WristTilt) remain freely concurrent.
//   - Workout HR yields cleanly during ECG/AFE cooldown, manual pause, AND confirmed off-wrist, and resumes
//     automatically once ECG finishes / user returns on-wrist.
struct OpticalAfeInput {
    bool bridgeAfeEcgActive = false;
    bool afeCooldownReady = true;
    bool spo2MeasureActive = false;
    bool spo2DeferredForAfe = false;
    bool bgSpo2ProbeActive = false;
    bool hrvMeasureActive = false;
    bool bgStressProbeActive = false;
    bool hrMeasureActive = false;
    bool hrOneShotPending = false;
    bool sportActive = false;
    bool sportPaused = false;
    bool sportOffWristPaused = false;
    bool sportPreWarmActive = false;
    bool bgHrProbeActive = false;
};

struct OpticalAfeAllocation {
    bool afeFree = false;
    bool wantSpo2 = false;
    bool wantHrv = false;
    bool wantHr = false;
};

static OpticalAfeAllocation evaluateOpticalAfeAllocation(const OpticalAfeInput& in) {
    OpticalAfeAllocation out{};
    out.afeFree = !in.bridgeAfeEcgActive && in.afeCooldownReady;
    if (!out.afeFree) {
        return out;  // ECG owns AFE4510S exclusively (prevents CHUB '[ECG]E Mode:3' Silent Reset).
    }
    out.wantSpo2 = (in.spo2MeasureActive && !in.spo2DeferredForAfe) || in.bgSpo2ProbeActive;
    if (out.wantSpo2) {
        return out;
    }
    // SemSensor HRV(57)+Stress(32) drive PPG natively on CHUB; never run Android HeartRate(21) concurrently.
    out.wantHrv = in.hrvMeasureActive || in.bgStressProbeActive;
    if (out.wantHrv) {
        return out;
    }
    const bool sportHrWanted = in.sportActive && !in.sportPaused && !in.sportOffWristPaused;
    out.wantHr = in.hrMeasureActive || in.hrOneShotPending || sportHrWanted ||
                 in.sportPreWarmActive || in.bgHrProbeActive;
    return out;
}
// END GW_V045_HOST_TESTABLE_AFE_ARBITER

// BEGIN GW_V046_HOST_TESTABLE_HARDWARE_STATE
// Explicit three-state hardware tracking (requested / actual / pending) so a failed
// hardware enable/disable NEVER silently corrupts cached state or leaves optical LEDs stuck ON.
struct HwChannelState {
    bool requested = false;
    bool actual = false;
    uint32_t disableFailStreak = 0u;
    int64_t nextDisableRetryMs = 0;

    bool pending() const { return requested != actual; }
    bool pendingDisable() const { return !requested && actual; }
    bool pendingEnable() const { return requested && !actual; }

    void noteDisableResult(bool ok, int64_t nowMs) {
        if (ok) {
            actual = false;
            disableFailStreak = 0u;
            nextDisableRetryMs = 0;
        } else {
            // Keep actual == true so reconciliation retries and optical mutual exclusion stays enforced!
            if (disableFailStreak < 1000u) ++disableFailStreak;
            const uint32_t shift = (disableFailStreak > 4u) ? 4u : (disableFailStreak - 1u);
            const int64_t delayMs = std::min<int64_t>(5000LL, 500LL << shift);
            nextDisableRetryMs = nowMs + delayMs;
        }
    }

    void noteEnableResult(bool ok) {
        if (ok) {
            actual = true;
            disableFailStreak = 0u;
            nextDisableRetryMs = 0;
        }
    }
};

struct SemOpticalControlSet {
    static constexpr uint32_t kReconnectThreshold = 2u;
    static constexpr uint32_t kMaxDisableRetryWarn = 5u;

    HwChannelState spo2{};
    HwChannelState hrv{};
    HwChannelState stress{};

    bool anyActualOn() const {
        return spo2.actual || hrv.actual || stress.actual;
    }

    bool anyPendingDisable() const {
        return spo2.pendingDisable() || hrv.pendingDisable() || stress.pendingDisable();
    }

    int64_t nextDisableRetryWaitMs(int64_t nowMs) const {
        int64_t earliest = -1;
        auto consider = [&](const HwChannelState& ch) {
            if (!ch.pendingDisable()) return;
            const int64_t rem = (ch.nextDisableRetryMs > nowMs) ? (ch.nextDisableRetryMs - nowMs) : 50LL;
            if (earliest < 0 || rem < earliest) earliest = rem;
        };
        consider(spo2);
        consider(hrv);
        consider(stress);
        return earliest;
    }

    // Attempts disable for every SemSensor channel where (!requested && actual) and retry backoff elapsed.
    // On repeated failures, triggers reconnectFn() and retries immediately once; NEVER clears `actual`
    // unless disableFn returns true! Returns true iff zero SemSensor channels remain pendingDisable().
    template <typename DisableFn, typename ReconnectFn>
    bool reconcilePendingDisables(int64_t nowMs,
                                  int32_t spo2Type, int32_t hrvType, int32_t stressType,
                                  DisableFn&& disableFn, ReconnectFn&& reconnectFn,
                                  bool forceImmediate = false) {
        bool reconnectedThisPass = false;
        auto handleOne = [&](HwChannelState& ch, int32_t semType) {
            if (!ch.pendingDisable()) return;
            if (!forceImmediate && ch.nextDisableRetryMs > 0 && nowMs < ch.nextDisableRetryMs) return;
            bool ok = disableFn(semType);
            if (!ok && !reconnectedThisPass && (ch.disableFailStreak + 1u) >= kReconnectThreshold) {
                reconnectedThisPass = true;
                if (reconnectFn()) {
                    ok = disableFn(semType);
                }
            }
            ch.noteDisableResult(ok, nowMs);
        };
        handleOne(spo2, spo2Type);
        handleOne(hrv, hrvType);
        handleOne(stress, stressType);
        return !anyPendingDisable();
    }
};

struct ActivePollDeadlineInput {
    int64_t nowMs = 0;
    bool hasWakeFd = true;
    bool bgTimerArmed = true;
    int64_t nextBgWaitMs = -1;
    int64_t offbodyDebounceRemMs = -1;
    int64_t afeCooldownRemMs = -1;
    int64_t semDisableRetryWaitMs = -1;
    bool sportActive = false;
    bool sportLivePushActive = false;  // sportActive && !paused && !offWristPaused
    int64_t sportOwnerCheckIntervalMs = 15000LL;
    bool hrRealtimeNeeds1sWatch = false;  // foreground HR measure active (off-wrist warmup + 1s push)
    int64_t earliestActiveDeadlineMs = 0; // earliest of HR/SpO2/HRV/Temp/Baro/Assessment/PreWarm/bgProbe deadlines
};

// Replaces fixed 1000ms active polling with exact earliest deadline calculation so background probes,
// SpO2, HRV, SkinTemp, Barometer, and 60s Assessment sleep cleanly until data arrives or deadline hits.
static int computeNextSensorPollTimeoutMs(const ActivePollDeadlineInput& in) {
    int64_t best = in.hasWakeFd ? -1LL : 5000LL;
    auto consider = [&](int64_t waitMs, int64_t floorMs) {
        if (waitMs < 0) return;
        const int64_t clamped = std::max<int64_t>(floorMs, waitMs);
        if (best < 0 || clamped < best) best = clamped;
    };

    if (in.sportLivePushActive || in.hrRealtimeNeeds1sWatch) {
        consider(1000LL, 100LL);
    } else if (in.sportActive) {
        consider(in.sportOwnerCheckIntervalMs, 1000LL);
    }

    if (in.earliestActiveDeadlineMs > 0) {
        const int64_t rem = (in.earliestActiveDeadlineMs > in.nowMs)
            ? (in.earliestActiveDeadlineMs - in.nowMs)
            : 50LL;
        consider(rem, 50LL);
    }
    if (in.offbodyDebounceRemMs >= 0) {
        consider(in.offbodyDebounceRemMs, 20LL);
    }
    if (in.afeCooldownRemMs >= 0) {
        consider(in.afeCooldownRemMs, 50LL);
    }
    if (in.semDisableRetryWaitMs >= 0) {
        consider(in.semDisableRetryWaitMs, 50LL);
    }
    if (!in.bgTimerArmed && in.nextBgWaitMs > 0) {
        consider(std::min<int64_t>(in.nextBgWaitMs, 3600000LL), 500LL);
    }
    if (best < 0) return -1;
    if (best > 3600000LL) return 3600000;
    return static_cast<int>(best);
}

// Parses Linux /proc/self/status "CapEff:\t<hex>" and checks CAP_WAKE_ALARM (bit 35).
static bool parseCapWakeAlarmFromProcStatus(const std::string& statusText, uint64_t* capEffOut = nullptr) {
    if (capEffOut) *capEffOut = 0ULL;
    const size_t pos = statusText.find("CapEff:");
    if (pos == std::string::npos) return false;
    size_t i = pos + 7u;
    while (i < statusText.size() && (statusText[i] == ' ' || statusText[i] == '\t')) ++i;
    uint64_t val = 0ULL;
    bool any = false;
    while (i < statusText.size()) {
        const char c = statusText[i++];
        if (c >= '0' && c <= '9') {
            val = (val << 4) | static_cast<uint64_t>(c - '0');
            any = true;
        } else if (c >= 'a' && c <= 'f') {
            val = (val << 4) | static_cast<uint64_t>(10 + (c - 'a'));
            any = true;
        } else if (c >= 'A' && c <= 'F') {
            val = (val << 4) | static_cast<uint64_t>(10 + (c - 'A'));
            any = true;
        } else {
            break;
        }
    }
    if (!any) return false;
    if (capEffOut) *capEffOut = val;
    constexpr uint64_t kCapWakeAlarmBit = (1ULL << 35u);
    return (val & kCapWakeAlarmBit) != 0ULL;
}

static bool checkEffectiveCapWakeAlarm(uint64_t* capEffOut = nullptr) {
    std::ifstream ifs("/proc/self/status");
    if (!ifs.is_open()) return false;
    std::string line;
    while (std::getline(ifs, line)) {
        if (line.rfind("CapEff:", 0) == 0) {
            return parseCapWakeAlarmFromProcStatus(line, capEffOut);
        }
    }
    return false;
}
// END GW_V046_HOST_TESTABLE_HARDWARE_STATE

// BEGIN GW_V047_HOST_TESTABLE_MCU_QUEUE
// Distinguishes overwritable high-frequency telemetry pushes from critical control/lifecycle
// responses (start/stop workout, measurement finish/timeout, ECG lead-on, password/switch/ANCS).
// Under queue pressure, matching telemetry is coalesced in place and oldest telemetry is evicted
// before ANY critical control message is ever dropped; incoming telemetry can never evict a
// critical control message.
struct PendingDispatch {
    int64_t dueAtMs = 0;
    uint64_t seq = 0u;
    int32_t reqMsgId = 0;
    int32_t respMsgId = 0;
    std::vector<uint8_t> payload;
};

struct McuDispatchEnqueueResult {
    bool accepted = false;
    bool coalesced = false;
    bool evictedTelemetry = false;
    bool evictedCritical = false;
    int32_t droppedReqMsgId = 0;
    int32_t droppedRespMsgId = 0;
};

static bool isOverwritableTelemetryMsg(int32_t respMsgId) {
    switch (respMsgId) {
        case 341:    // kMcuMsgSportSensorData (1 Hz live workout HR/cal)
        case 407:    // kMcuMsgOwStatusResp (on-wrist telemetry push)
        case 410:    // kMcuMsgLiftWristUpdate (transient gesture update)
        case 1318:   // kMcuMsgHrvMeasureDataResp (periodic HRV/stress progress)
        case 2318:   // kMcuMsgHrRealtimeResp (1 Hz live foreground HR)
        case 15109:  // kMcuMsgAltitudePush (2 Hz live barometer/altitude)
            return true;
        default:
            return false;
    }
}

static McuDispatchEnqueueResult enqueueMcuDispatchWithPriority(
        std::deque<PendingDispatch>* queue,
        size_t maxPending,
        PendingDispatch item) {
    McuDispatchEnqueueResult res{};
    if (!queue || maxPending == 0u) return res;

    const bool incomingTelemetry = isOverwritableTelemetryMsg(item.respMsgId);

    // 1. Coalesce matching telemetry in place when queue is already under pressure (>= half full)
    //    or full, keeping the latest reading fresh without starving control messages.
    if (incomingTelemetry && queue->size() >= (maxPending / 2u)) {
        for (auto it = queue->rbegin(); it != queue->rend(); ++it) {
            if (it->respMsgId == item.respMsgId) {
                it->dueAtMs = std::min<int64_t>(it->dueAtMs, item.dueAtMs);
                it->seq = item.seq;
                it->reqMsgId = item.reqMsgId;
                it->payload = std::move(item.payload);
                res.accepted = true;
                res.coalesced = true;
                return res;
            }
        }
    }

    // 2. Queue full: evict oldest overwritable telemetry BEFORE touching any critical control message.
    if (queue->size() >= maxPending) {
        auto victim = queue->end();
        for (auto it = queue->begin(); it != queue->end(); ++it) {
            if (isOverwritableTelemetryMsg(it->respMsgId)) {
                victim = it;
                break;
            }
        }
        if (victim != queue->end()) {
            res.evictedTelemetry = true;
            res.droppedReqMsgId = victim->reqMsgId;
            res.droppedRespMsgId = victim->respMsgId;
            queue->erase(victim);
        } else {
            // Queue is 100% critical control messages!
            if (incomingTelemetry) {
                // Never allow telemetry to evict a critical control/lifecycle response.
                res.accepted = false;
                res.droppedReqMsgId = item.reqMsgId;
                res.droppedRespMsgId = item.respMsgId;
                return res;
            }
            res.evictedCritical = true;
            res.droppedReqMsgId = queue->front().reqMsgId;
            res.droppedRespMsgId = queue->front().respMsgId;
            queue->pop_front();
        }
    }

    queue->push_back(std::move(item));
    res.accepted = true;
    return res;
}
// END GW_V047_HOST_TESTABLE_MCU_QUEUE

// ============================================================================
// Minimal zero-dependency Proto3 wire encoder / decoder
// ============================================================================

void pbAppendVarint(std::vector<uint8_t>* out, uint64_t v) {
    while (v >= 0x80u) {
        out->push_back(static_cast<uint8_t>((v & 0x7fu) | 0x80u));
        v >>= 7;
    }
    out->push_back(static_cast<uint8_t>(v));
}

void pbAppendTag(std::vector<uint8_t>* out, uint32_t fieldNum, uint32_t wireType) {
    pbAppendVarint(out, (static_cast<uint64_t>(fieldNum) << 3) | (wireType & 0x7u));
}

void pbAppendUInt32(std::vector<uint8_t>* out, uint32_t fieldNum, uint32_t v, bool emitZero = false) {
    if (v == 0u && !emitZero) return;
    pbAppendTag(out, fieldNum, 0u);
    pbAppendVarint(out, v);
}

void pbAppendUInt64(std::vector<uint8_t>* out, uint32_t fieldNum, uint64_t v, bool emitZero = false) {
    if (v == 0u && !emitZero) return;
    pbAppendTag(out, fieldNum, 0u);
    pbAppendVarint(out, v);
}

void pbAppendInt32(std::vector<uint8_t>* out, uint32_t fieldNum, int32_t v, bool emitZero = false) {
    if (v == 0 && !emitZero) return;
    pbAppendTag(out, fieldNum, 0u);
    // Protobuf int32 negative values are encoded as 10-byte two's-complement uint64 varints.
    pbAppendVarint(out, static_cast<uint64_t>(static_cast<int64_t>(v)));
}

void pbAppendBytes(std::vector<uint8_t>* out, uint32_t fieldNum, const std::vector<uint8_t>& msg) {
    if (msg.empty()) return;
    pbAppendTag(out, fieldNum, 2u);
    pbAppendVarint(out, msg.size());
    out->insert(out->end(), msg.begin(), msg.end());
}

void pbAppendPackedInt32(std::vector<uint8_t>* out, uint32_t fieldNum, const std::vector<int32_t>& vals) {
    if (vals.empty()) return;
    std::vector<uint8_t> packed;
    packed.reserve(vals.size() * 3u);
    for (int32_t v : vals) {
        pbAppendVarint(&packed, static_cast<uint64_t>(static_cast<int64_t>(v)));
    }
    pbAppendBytes(out, fieldNum, packed);
}

bool pbReadVarint(const uint8_t* data, size_t len, size_t* pos, uint64_t* outVal) {
    uint64_t result = 0;
    unsigned shift = 0;
    while (*pos < len && shift < 64u) {
        uint8_t b = data[(*pos)++];
        result |= static_cast<uint64_t>(b & 0x7fu) << shift;
        if ((b & 0x80u) == 0u) {
            *outVal = result;
            return true;
        }
        shift += 7u;
    }
    return false;
}

// Extracts the first varint field with number `targetField` from a Protobuf message.
bool pbFindVarintField(const uint8_t* data, size_t len, uint32_t targetField, uint64_t* outVal) {
    size_t pos = 0;
    while (pos < len) {
        uint64_t tag = 0;
        if (!pbReadVarint(data, len, &pos, &tag)) return false;
        const uint32_t fieldNum = static_cast<uint32_t>(tag >> 3);
        const uint32_t wireType = static_cast<uint32_t>(tag & 0x7u);
        if (wireType == 0u) {
            uint64_t v = 0;
            if (!pbReadVarint(data, len, &pos, &v)) return false;
            if (fieldNum == targetField) {
                *outVal = v;
                return true;
            }
        } else if (wireType == 1u) {
            if (pos + 8u > len) return false;
            pos += 8u;
        } else if (wireType == 2u) {
            uint64_t subLen = 0;
            if (!pbReadVarint(data, len, &pos, &subLen) || subLen > (len - pos)) return false;
            pos += static_cast<size_t>(subLen);
        } else if (wireType == 5u) {
            if (pos + 4u > len) return false;
            pos += 4u;
        } else {
            return false;
        }
    }
    return false;
}

// Extracts the first length-delimited (bytes/string/submessage) field with number `targetField`.
bool pbFindBytesField(const uint8_t* data, size_t len, uint32_t targetField, std::vector<uint8_t>* outBytes) {
    size_t pos = 0;
    while (pos < len) {
        uint64_t tag = 0;
        if (!pbReadVarint(data, len, &pos, &tag)) return false;
        const uint32_t fieldNum = static_cast<uint32_t>(tag >> 3);
        const uint32_t wireType = static_cast<uint32_t>(tag & 0x7u);
        if (wireType == 0u) {
            uint64_t dummy = 0;
            if (!pbReadVarint(data, len, &pos, &dummy)) return false;
        } else if (wireType == 1u) {
            if (pos + 8u > len) return false;
            pos += 8u;
        } else if (wireType == 2u) {
            uint64_t subLen = 0;
            if (!pbReadVarint(data, len, &pos, &subLen) || subLen > (len - pos)) return false;
            if (fieldNum == targetField) {
                if (outBytes) {
                    outBytes->assign(data + pos, data + pos + static_cast<size_t>(subLen));
                }
                return true;
            }
            pos += static_cast<size_t>(subLen);
        } else if (wireType == 5u) {
            if (pos + 4u > len) return false;
            pos += 4u;
        } else {
            return false;
        }
    }
    return false;
}

// ============================================================================
// Verified OPPO SensorHub Protobuf Builders
// ============================================================================

struct AltitudeSample {
    int32_t altitudeM = 0;
    int32_t pressureHpa = 1013;
    uint32_t timestampSec = 0;
    uint32_t pointId = 0;
};

// International Standard Atmosphere (ISA): h = 44330 * (1 - (P / P0)^(1/5.255))
int32_t pressureHpaToAltitudeM(float pressureHpa, float seaLevelHpa = kSeaLevelHpa) {
    if (!(pressureHpa >= 300.0f && pressureHpa <= 1100.0f) || seaLevelHpa <= 100.0f) {
        return 0;
    }
    const double ratio = static_cast<double>(pressureHpa) / static_cast<double>(seaLevelHpa);
    const double alt = 44330.0 * (1.0 - std::pow(ratio, 0.19029495718363465));
    const int32_t rounded = static_cast<int32_t>(std::lround(alt));
    return std::max<int32_t>(-800, std::min<int32_t>(8800, rounded));
}

int32_t clampPressureHpa(float pressureHpa) {
    const int32_t rounded = static_cast<int32_t>(std::lround(static_cast<double>(pressureHpa)));
    return std::max<int32_t>(300, std::min<int32_t>(1100, rounded));
}

std::vector<uint8_t> encodeSimpleStatusProto(uint32_t status) {
    std::vector<uint8_t> out;
    pbAppendUInt32(&out, 1u, status, true);
    return out;
}

// BmSwitchProto$host_transfer_screenshot_info_t (msgId 28209 = class 110, msg 49):
//   field 1 = syncStatus (0=SYNC_BEGIN, 1=SYNC_ONGOING, 2=SYNC_END)
//   field 2 = mcuReceiveState (0=RCV_SUCCESS -> sMcuReceiveScreenshotSuccess=true, 1=RCV_ERROR)
std::vector<uint8_t> encodeBmScreenshotAckProto() {
    std::vector<uint8_t> out;
    pbAppendUInt32(&out, 1u, 2u /*SYNC_END*/, true);
    pbAppendUInt32(&out, 2u, 0u /*RCV_SUCCESS*/, true);
    return out;
}

// HeartRate$Heart (msgId 2318): 1=hr, 2=accuracy, 3=state
// Verified in A.319 HeyHeartRate MeasureViewModel:
//   0 = valid HR (40..220), 1 = measuring/retrying, 2 = OFF-WRIST ("请佩戴手表测量"), 3 = measuring/initial
std::vector<uint8_t> encodeHeartRateRealtimeProto(uint32_t bpm, uint32_t accuracy, uint32_t state) {
    std::vector<uint8_t> out;
    pbAppendUInt32(&out, 1u, bpm, true);
    pbAppendUInt32(&out, 2u, accuracy, true);
    pbAppendUInt32(&out, 3u, state, true);
    return out;
}

std::vector<uint8_t> encodeHrItemProto(uint32_t bpm, uint32_t tsSec) {
    std::vector<uint8_t> out;
    pbAppendUInt32(&out, 1u, bpm, true);
    pbAppendUInt32(&out, 2u, tsSec, true);
    return out;
}

// HeartRate$HrStatsDataRsp (msgId 2312)
std::vector<uint8_t> encodeHrStatsProto(uint32_t latestBpm, uint32_t latestTs,
                                        uint32_t minBpm, uint32_t minTs,
                                        uint32_t maxBpm, uint32_t maxTs) {
    std::vector<uint8_t> out;
    pbAppendUInt32(&out, 1u, 0u, true);  // offset = 0 (today)
    if (latestBpm > 0u) {
        const auto latest = encodeHrItemProto(latestBpm, latestTs);
        pbAppendBytes(&out, 2u, latest);   // latest_
        pbAppendBytes(&out, 10u, latest);  // complication_ (WatchFace HR complication)
        pbAppendBytes(&out, 6u, encodeHrItemProto(minBpm > 0u ? minBpm : latestBpm,
                                                  minBpm > 0u ? minTs : latestTs));  // quiet_
    }
    if (minBpm > 0u) {
        pbAppendBytes(&out, 3u, encodeHrItemProto(minBpm, minTs));  // min_
    }
    if (maxBpm > 0u) {
        pbAppendBytes(&out, 4u, encodeHrItemProto(maxBpm, maxTs));  // max_
    }
    return out;
}

// BEGIN GW_V049_HOST_TESTABLE_HEALTH_PROTOS
struct HrHistoryItem {
    uint32_t tsSec = 0u;
    uint32_t bpm = 0u;
    uint32_t conf = 3u;
};
struct Spo2HistoryItem {
    uint32_t tsSec = 0u;
    uint32_t pct = 0u;
};
struct StepHistoryItem {
    uint32_t tsSec = 0u;
    uint32_t steps = 0u;
};
struct HrvHistoryItem {
    uint32_t tsSec = 0u;
    uint32_t hrvMs = 0u;
    uint32_t stress = 0u;
    uint32_t level = 0u;
};

struct FourRingsSummary {
    uint32_t steps = 0u;
    uint32_t activeCalories = 0u;
    uint32_t distanceM = 0u;
    uint32_t exerciseMin = 0u;
    uint32_t activeHours = 0u;
    uint32_t stepGoal = 8000u;
    uint32_t calorieGoal = 300u;
    uint32_t exerciseGoal = 30u;
    uint32_t activeHourGoal = 12u;
};

struct ParsedHealthSwitchUpdate {
    bool hasHr = false;
    bool hrEnable = false;
    bool hasStress = false;
    bool stressEnable = false;
    bool hasOsa = false;
    bool osaEnable = false;
    bool hasRem = false;
    bool remEnable = false;
    bool hasAllSpo2 = false;
    bool allSpo2Enable = false;
    bool hasStepGoal = false;
    uint32_t stepGoal = 0u;
    bool hasCalorieGoal = false;
    uint32_t calorieGoal = 0u;
    bool hasExerciseGoal = false;
    uint32_t exerciseGoal = 0u;
    bool hasActiveGoal = false;
    uint32_t activeGoal = 0u;
};

// Decodes X3 A.318 HeyHealthService HealthSwitchFetcher (msgId 16129, class 63 msg 1, Settings$HostSet):
//   Verified from HeyHealthService f3/b.java:56 + Settings$HostSet.java:
//   f1=STEPGOAL, f2=CALORIEGOAL, f3=EXERCISEGOAL, f4=ACTIVITYGOAL (Settings$ValueData {1:value})
//   f6=OSA, f8=REM, f22=ALLSPO (Settings$EnableData {1:enable})
//   f18=HR (Settings$EnableValueData {1:enable, 2:value})
ParsedHealthSwitchUpdate parseHealthSwitchMcuSet(const uint8_t* data, size_t len) {
    ParsedHealthSwitchUpdate out{};
    if (!data || len == 0u) return out;
    auto readSwitchSub = [&](uint32_t fieldNum, bool* hasFlag, bool* enFlag) {
        std::vector<uint8_t> sub;
        if (pbFindBytesField(data, len, fieldNum, &sub)) {
            *hasFlag = true;
            uint64_t v = 0u;
            if (!sub.empty()) {
                (void)pbFindVarintField(sub.data(), sub.size(), 1u, &v);
            }
            *enFlag = (v != 0u);
        }
    };
    auto readGoalSub = [&](uint32_t fieldNum, bool* hasFlag, uint32_t* valOut) {
        std::vector<uint8_t> sub;
        if (pbFindBytesField(data, len, fieldNum, &sub)) {
            uint64_t v = 0u;
            if (!sub.empty() && pbFindVarintField(sub.data(), sub.size(), 1u, &v)) {
                *hasFlag = true;
                *valOut = static_cast<uint32_t>(v);
            }
        }
    };
    readGoalSub(1u, &out.hasStepGoal, &out.stepGoal);
    readGoalSub(2u, &out.hasCalorieGoal, &out.calorieGoal);
    readGoalSub(3u, &out.hasExerciseGoal, &out.exerciseGoal);
    readGoalSub(4u, &out.hasActiveGoal, &out.activeGoal);
    readSwitchSub(6u, &out.hasOsa, &out.osaEnable);
    readSwitchSub(8u, &out.hasRem, &out.remEnable);
    readSwitchSub(18u, &out.hasHr, &out.hrEnable);
    readSwitchSub(22u, &out.hasAllSpo2, &out.allSpo2Enable);
    return out;
}

// Encodes X3 A.318 Settings$McuAllSw (msgId 16134 = 63:6, HeyHealthService H2/a.java:124-228).
std::vector<uint8_t> encodeMcuAllSwProto(uint32_t stepGoal, uint32_t calGoal,
                                         uint32_t exerciseGoal, uint32_t activeGoal,
                                         bool hrEn, bool stressEn, bool osaEn,
                                         bool remEn, bool allSpoEn) {
    std::vector<uint8_t> out;
    auto appendVal = [&](uint32_t fn, uint32_t v) {
        std::vector<uint8_t> sub;
        pbAppendUInt32(&sub, 1u, v, true);
        pbAppendBytes(&out, fn, sub);
    };
    auto appendEn = [&](uint32_t fn, bool en) {
        std::vector<uint8_t> sub;
        pbAppendUInt32(&sub, 1u, en ? 1u : 0u, true);
        pbAppendBytes(&out, fn, sub);
    };
    auto appendEnVal = [&](uint32_t fn, bool en, uint32_t v) {
        std::vector<uint8_t> sub;
        pbAppendUInt32(&sub, 1u, en ? 1u : 0u, true);
        pbAppendUInt32(&sub, 2u, v, true);
        pbAppendBytes(&out, fn, sub);
    };
    appendVal(1u, stepGoal);          // STEPGOAL_FIELD_NUMBER = 1
    appendVal(2u, calGoal);           // CALORIEGOAL_FIELD_NUMBER = 2
    appendVal(3u, exerciseGoal);      // EXERCISEGOAL_FIELD_NUMBER = 3
    appendVal(4u, activeGoal);        // ACTIVITYGOAL_FIELD_NUMBER = 4
    appendEnVal(5u, hrEn, 0u);        // HR_FIELD_NUMBER = 5
    appendEnVal(7u, stressEn, 0u);    // STRESS_FIELD_NUMBER = 7
    appendEn(8u, osaEn);              // OSA_FIELD_NUMBER = 8
    appendEn(10u, remEn);             // REM_FIELD_NUMBER = 10
    appendEn(25u, allSpoEn);          // ALLSPO_FIELD_NUMBER = 25
    return out;
}

// Daily$DailyData: 1=step, 2=calorie, 3=exercise, 4=active
std::vector<uint8_t> encodeDailyDataProto(uint32_t steps, uint32_t calories,
                                          uint32_t exerciseMin, uint32_t activeHours) {
    std::vector<uint8_t> out;
    pbAppendUInt32(&out, 1u, steps, true);
    pbAppendUInt32(&out, 2u, calories, true);
    pbAppendUInt32(&out, 3u, exerciseMin, true);
    pbAppendUInt32(&out, 4u, activeHours, true);
    return out;
}

// Daily$DailyUiStats (msgId 1796): 1=data, 2=goal, 7=distance(m), 8=baseCalorie, 9=sportMin, 10=activePercent, 14=light
std::vector<uint8_t> encodeDailyUiStatsProto(const FourRingsSummary& fr, uint32_t lightLux) {
    const uint32_t goalDenom = (fr.stepGoal > 0u) ? fr.stepGoal : 8000u;
    const uint32_t activePct = std::min<uint32_t>(100u, (fr.steps * 100u) / goalDenom);

    std::vector<uint8_t> out;
    pbAppendBytes(&out, 1u, encodeDailyDataProto(fr.steps, fr.activeCalories, fr.exerciseMin, fr.activeHours));
    pbAppendBytes(&out, 2u, encodeDailyDataProto(fr.stepGoal, fr.calorieGoal, fr.exerciseGoal, fr.activeHourGoal));
    pbAppendUInt32(&out, 7u, fr.distanceM, true);
    pbAppendUInt32(&out, 8u, 1400u + fr.activeCalories, true);  // baseCalorie
    pbAppendUInt32(&out, 9u, fr.exerciseMin, false);
    pbAppendUInt32(&out, 10u, activePct, false);
    pbAppendUInt32(&out, 14u, lightLux, false);
    return out;
}

// Daily$ActivityPacket (msgId 1794 & OAF wear:health2 cid 10)
std::vector<uint8_t> encodeActivityDetailPacketProto(const std::vector<StepHistoryItem>& items) {
    std::vector<uint8_t> pkt;
    pbAppendUInt32(&pkt, 1u, 0u, true);  // hasMore = false
    if (!items.empty()) {
        const uint32_t baseMin = items.front().tsSec;
        pbAppendUInt32(&pkt, 2u, baseMin, true);
        pbAppendUInt32(&pkt, 3u, items.back().tsSec + 60u, true);
        for (const auto& it : items) {
            std::vector<uint8_t> sub;
            const uint32_t offMin = (it.tsSec >= baseMin) ? ((it.tsSec - baseMin) / 60u) : 0u;
            const uint32_t cal = (it.steps * 40u) / 1000u;     // ~0.04 kcal/step
            const uint32_t dist = (it.steps * 72u) / 100u;     // ~0.72 m/step
            pbAppendUInt32(&sub, 1u, offMin, true);    // offset (minutes)
            pbAppendUInt32(&sub, 2u, cal, true);       // minCalorie
            pbAppendUInt32(&sub, 3u, dist, true);      // minDistance
            pbAppendUInt32(&sub, 7u, it.steps, true);  // minStep
            pbAppendBytes(&pkt, 4u, sub);
        }
    }
    return pkt;
}

// Daily$ActivityStatsPacket (msgId 1836 & OAF wear:health2 cid 218, verified from Daily$ActivityStatsRecord.java)
std::vector<uint8_t> encodeActivityStatsPacketProto(uint32_t dayTsSec, const FourRingsSummary& fr) {
    std::vector<uint8_t> pkt;
    pbAppendUInt32(&pkt, 1u, 0u, true);  // hasMore = false
    pbAppendUInt32(&pkt, 2u, dayTsSec, true);
    pbAppendUInt32(&pkt, 3u, dayTsSec + 86400u, true);
    std::vector<uint8_t> rec;
    pbAppendUInt32(&rec, 1u, dayTsSec, true);                    // dateTime
    pbAppendUInt32(&rec, 2u, fr.activeCalories, true);           // totalCalorie
    pbAppendUInt32(&rec, 3u, fr.steps, true);                    // totalStep
    pbAppendUInt32(&rec, 4u, fr.distanceM, true);                // totalDistance
    pbAppendUInt32(&rec, 5u, 0u, true);                          // totalFloor
    pbAppendUInt32(&rec, 6u, fr.exerciseMin, true);              // totalExercise
    pbAppendUInt32(&rec, 7u, fr.activeHours, true);              // totalActivity
    pbAppendUInt32(&rec, 8u, 1400u + fr.activeCalories, true);   // staticCal
    pbAppendUInt32(&rec, 12u, fr.stepGoal, true);                // stepsGoal
    pbAppendUInt32(&rec, 13u, fr.calorieGoal, true);             // caloriesGoal
    pbAppendUInt32(&rec, 14u, fr.exerciseGoal, true);            // exerciseGoal
    pbAppendUInt32(&rec, 15u, fr.activeHourGoal, true);          // activeGoal
    pbAppendBytes(&pkt, 4u, rec);
    return pkt;
}

// HeartRate$HeartRatePacket (msgId 2306 & OAF wear:health2 cid 12)
// Verified from HeyHealthService M1/a.java:484: item.offset_ is in SECONDS from startTime!
std::vector<uint8_t> encodeHrDetailPacketProto(const std::vector<HrHistoryItem>& items) {
    std::vector<uint8_t> pkt;
    pbAppendUInt32(&pkt, 1u, 0u, true);  // hasMore = false
    if (!items.empty()) {
        const uint32_t baseMin = (items.front().tsSec / 60u) * 60u;
        pbAppendUInt32(&pkt, 2u, baseMin, true);             // startTime
        pbAppendUInt32(&pkt, 3u, items.back().tsSec, true);  // endTime
        for (const auto& it : items) {
            std::vector<uint8_t> sub;
            const uint32_t offSec = (it.tsSec >= baseMin) ? (it.tsSec - baseMin) : 0u;
            pbAppendUInt32(&sub, 1u, offSec, true);   // offset (SECONDS!)
            pbAppendUInt32(&sub, 2u, it.bpm, true);   // value
            pbAppendUInt32(&sub, 3u, it.conf, true);  // confidence
            pbAppendUInt32(&sub, 4u, 0u, true);       // isStaticHr / type
            pbAppendBytes(&pkt, 4u, sub);             // data
        }
    }
    return pkt;
}

// HeartRate$HrStatDetail (msgId 2330 & OAF wear:health2 cid 53, verified from HeartRate$HrStatDetail/HrStatData.java)
std::vector<uint8_t> encodeHrStatDetailProto(uint32_t dayTsSec, uint32_t restHr,
                                             uint32_t walkHr, uint32_t sleepHr) {
    std::vector<uint8_t> pkt;
    pbAppendUInt32(&pkt, 1u, 0u, true);  // hasMore = false
    pbAppendUInt32(&pkt, 2u, dayTsSec, true);
    pbAppendUInt32(&pkt, 3u, dayTsSec, true);
    std::vector<uint8_t> rec;
    pbAppendUInt32(&rec, 1u, dayTsSec, true);  // timestamp
    pbAppendUInt32(&rec, 2u, walkHr, true);    // walk
    pbAppendUInt32(&rec, 3u, restHr, true);    // rest
    pbAppendUInt32(&rec, 4u, sleepHr, true);   // sleep
    pbAppendBytes(&pkt, 4u, rec);
    return pkt;
}

// SpO2$SpO2Packet (msgId 1538 & OAF wear:health2 cid 85/87)
// Verified from X3 HeyHealthService M1/a.java:631-653 + SpO2$SpO2Item.java:
//   f1 = min_offset (uint32 minutes from startTime)
//   f2 = type_offset (ByteString wire type 2): each byte = ((secOff & 0x3f) << 2) | (sampleType & 3)
//   f3 = spo2 (ByteString wire type 2): each byte = (((pct - 69) & 0x1f) << 3) | ((debug & 1) << 2) | (rel & 3)
std::vector<uint8_t> encodeSpo2DetailPacketProto(const std::vector<Spo2HistoryItem>& items,
                                                 uint8_t sampleType = 0u) {
    std::vector<uint8_t> pkt;
    pbAppendUInt32(&pkt, 1u, 0u, true);  // hasMore = false
    std::vector<Spo2HistoryItem> valid;
    valid.reserve(items.size());
    for (const auto& it : items) {
        if (it.pct >= 70u && it.pct <= 100u) {
            valid.push_back(it);
        }
    }
    if (!valid.empty()) {
        const uint32_t baseMin = (valid.front().tsSec / 60u) * 60u;
        pbAppendUInt32(&pkt, 2u, baseMin, true);
        pbAppendUInt32(&pkt, 3u, valid.back().tsSec, true);
        for (const auto& it : valid) {
            const uint32_t deltaSec = (it.tsSec >= baseMin) ? (it.tsSec - baseMin) : 0u;
            const uint32_t minOff = deltaSec / 60u;
            const uint32_t secOff = deltaSec % 60u;
            const uint8_t typeOffByte = static_cast<uint8_t>(((secOff & 0x3fu) << 2) | (sampleType & 3u));
            const uint8_t spo2Byte = static_cast<uint8_t>((((it.pct - 69u) & 0x1fu) << 3) | 2u /*rel=2, debug=0*/);
            std::vector<uint8_t> sub;
            pbAppendUInt32(&sub, 1u, minOff, true);
            pbAppendBytes(&sub, 2u, std::vector<uint8_t>{typeOffByte});
            pbAppendBytes(&sub, 3u, std::vector<uint8_t>{spo2Byte});
            pbAppendBytes(&pkt, 4u, sub);
        }
    }
    return pkt;
}
// END GW_V049_HOST_TESTABLE_HEALTH_PROTOS

// AltitudePressure$AltitudePressureData (msgId 15106 & 15109)
std::vector<uint8_t> encodeAltitudePressureProto(const AltitudeSample& cur,
                                                 const AltitudeSample& maxAlt,
                                                 const AltitudeSample& minAlt,
                                                 const AltitudeSample& maxPres,
                                                 const AltitudeSample& minPres,
                                                 uint32_t startTimeSec,
                                                 const std::deque<AltitudeSample>& history) {
    std::vector<uint8_t> out;
    pbAppendInt32(&out, 1u, 0, true);  // baseBaroErrCode = 0 (OK)
    pbAppendInt32(&out, 2u, maxAlt.altitudeM, true);
    pbAppendUInt32(&out, 3u, maxAlt.timestampSec, true);
    pbAppendUInt32(&out, 4u, static_cast<uint32_t>(maxPres.pressureHpa), true);
    pbAppendUInt32(&out, 5u, maxPres.timestampSec, true);
    pbAppendInt32(&out, 6u, minAlt.altitudeM, true);
    pbAppendUInt32(&out, 7u, minAlt.timestampSec, true);
    pbAppendUInt32(&out, 8u, static_cast<uint32_t>(minPres.pressureHpa), true);
    pbAppendUInt32(&out, 9u, minPres.timestampSec, true);
    pbAppendUInt32(&out, 10u, startTimeSec, true);
    pbAppendUInt32(&out, 11u, cur.timestampSec, true);
    pbAppendInt32(&out, 12u, cur.altitudeM, true);
    pbAppendInt32(&out, 13u, cur.pressureHpa, true);
    for (const auto& pt : history) {
        std::vector<uint8_t> item;
        pbAppendInt32(&item, 1u, pt.altitudeM, true);
        pbAppendUInt32(&item, 2u, static_cast<uint32_t>(pt.pressureHpa), true);
        pbAppendUInt32(&item, 3u, pt.pointId, true);
        pbAppendBytes(&out, 14u, item);
    }
    return out;
}

struct SkinTempRecordItem {
    uint32_t tsSec = 0u;
    int32_t typicalDeltaHundredths = 0;  // signed hundredths C vs rolling wrist baseline
    uint32_t confidence = 100u;
    uint32_t baselineDay = 5u;
    uint32_t symptoms = 0u;
    uint32_t behaviors = 0u;
};

// BEGIN GW_V049_HOST_TESTABLE_SKINTEMP
struct SkinTempParsedBatch {
    float objTempC[3] = {0.0f, 0.0f, 0.0f};
    float ambTempC[3] = {0.0f, 0.0f, 0.0f};
    int32_t accuracy[3] = {0, 0, 0};
    uint8_t count = 0u;
};

// Decodes SM-L705F SkinTempSensor (69686, com.samsung.sensor.skin_temp) HIDL event data[16]:
//   Verified from sensors.default.so SkinTempSensor::parseSensorServiceEvent + SkinTempHandler.java:
//   data[0] == 0.0f -> header (mode, flush, debug, count) -> 0 samples
//   data[0] == 1.0f -> normal batch: up to 3 tuples at k = 1, 5, 9: (idx, amb_temp, obj_temp, accuracy)
//   data[0] == 2.0f -> debug single: data[1]=amb_temp, data[2]=obj_temp, data[3]=accuracy
//   data[0] == 3.0f / 4.0f -> debug ext / flush trailer -> 0 samples
//   data[0] in [20.0f, 45.0f] -> direct scalar Celsius fallback (legacy / unit tests)
SkinTempParsedBatch extractSamsungSkinTempSamples(const float data[16]) {
    SkinTempParsedBatch out{};
    if (!data) return out;
    const float tag = data[0];
    if (std::isfinite(tag) && std::fabs(tag - 1.0f) < 0.01f) {
        for (int slot = 0; slot < 3; ++slot) {
            const int k = 1 + slot * 4;
            const float amb = data[k + 1];
            const float obj = data[k + 2];
            const float acc = data[k + 3];
            if (std::isfinite(obj) && obj >= 20.0f && obj <= 45.0f) {
                out.objTempC[out.count] = obj;
                out.ambTempC[out.count] = std::isfinite(amb) ? amb : 0.0f;
                out.accuracy[out.count] = std::isfinite(acc) ? static_cast<int32_t>(std::lround(acc)) : 0;
                ++out.count;
            }
        }
        return out;
    }
    if (std::isfinite(tag) && std::fabs(tag - 2.0f) < 0.01f) {
        const float amb = data[1];
        const float obj = data[2];
        const float acc = data[3];
        if (std::isfinite(obj) && obj >= 20.0f && obj <= 45.0f) {
            out.objTempC[0] = obj;
            out.ambTempC[0] = std::isfinite(amb) ? amb : 0.0f;
            out.accuracy[0] = std::isfinite(acc) ? static_cast<int32_t>(std::lround(acc)) : 0;
            out.count = 1u;
        }
        return out;
    }
    if (std::isfinite(tag) && tag >= 20.0f && tag <= 45.0f) {
        out.objTempC[0] = tag;
        out.count = 1u;
    }
    return out;
}
// END GW_V049_HOST_TESTABLE_SKINTEMP

// Temperature$McuTemperatureStatsRecord (msgId 15878 & 7944 field 6)
// Verified from X3 A.318 HeyTemperature TemperatureContentView.b() + TemperatureDetailView.java:218:
//   state == 0 -> normal data (view_stub_temperature_result; requires non-empty temperatures + yAxisRange >= 100)
//   state == 1 -> "No data" (view_stub_temperature_abnormal; honest empty when no real MLX90632 readings exist)
//   temperatures (field 5, packed int32) is MOST-RECENT-FIRST (TemperatureDetailView reverses via add(0, ...))!
// 1=remainingDays, 2=state, 3=yAxisRange (hundredths C, e.g. 200 = +-2.0C), 4=timestamp, 5=repeated int32 temps (delta*100)
std::vector<uint8_t> encodeTemperatureStatsProto(uint32_t timestampSec,
                                                 const std::vector<int32_t>& deltaHundredths) {
    std::vector<uint8_t> out;
    const uint32_t state = deltaHundredths.empty() ? 1u : 0u;
    pbAppendUInt32(&out, 1u, 0u, true);      // remainingDays = 0 (baseline ready)
    pbAppendUInt32(&out, 2u, state, true);   // X3 state: 0=normal data, 1=no data
    pbAppendUInt32(&out, 3u, 200u, true);    // yAxisRange = 200 (+-2.00 C, >= 100 avoids NaN/div0)
    pbAppendUInt32(&out, 4u, timestampSec, true);
    if (!deltaHundredths.empty()) {
        std::vector<int32_t> recentFirst(deltaHundredths.rbegin(), deltaHundredths.rend());
        pbAppendPackedInt32(&out, 5u, recentFirst);
    }
    return out;
}

// Temperature$TemperatureStatsPacket (msgId 15876, HeyHealthService Lc2/b;.g):
//   1=hasMore (bool), 2=startTime (int32), 3=endTime (int32), 4=repeated TemperatureStatsRecord
//   Temperature$TemperatureStatsRecord:
//     1=timeStamp, 2=typicalValue, 3=confidence, 4=baselineDay, 5=symptoms, 6=behaviors
std::vector<uint8_t> encodeTemperatureStatsPacketProto(const std::vector<SkinTempRecordItem>& items) {
    std::vector<uint8_t> pkt;
    pbAppendUInt32(&pkt, 1u, 0u, true);  // hasMore = false
    if (!items.empty()) {
        pbAppendUInt32(&pkt, 2u, items.front().tsSec, true);
        pbAppendUInt32(&pkt, 3u, items.back().tsSec, true);
        for (const auto& it : items) {
            std::vector<uint8_t> rec;
            pbAppendUInt32(&rec, 1u, it.tsSec, true);
            pbAppendInt32(&rec, 2u, it.typicalDeltaHundredths, true);
            pbAppendUInt32(&rec, 3u, it.confidence, true);
            pbAppendUInt32(&rec, 4u, it.baselineDay, true);
            pbAppendUInt32(&rec, 5u, it.symptoms, false);
            pbAppendUInt32(&rec, 6u, it.behaviors, false);
            pbAppendBytes(&pkt, 4u, rec);
        }
    }
    return pkt;
}

// Osa$OsaActive (msgId 17672, class 69 msg 8): 1=state_ (1=active), 2=errorCode_ (0=OK)
std::vector<uint8_t> encodeOsaActiveProto(uint32_t state, uint32_t errorCode) {
    std::vector<uint8_t> out;
    pbAppendUInt32(&out, 1u, state, true);
    pbAppendUInt32(&out, 2u, errorCode, true);
    return out;
}

// Osa$OsaState (msgId 17668, class 69 msg 4): 1=statement_, 2=permission_, 3=active_, 4=measure_
std::vector<uint8_t> encodeOsaStateProto(bool statement, bool permission, bool active, bool measure) {
    std::vector<uint8_t> out;
    pbAppendUInt32(&out, 1u, statement ? 1u : 0u, true);
    pbAppendUInt32(&out, 2u, permission ? 1u : 0u, true);
    pbAppendUInt32(&out, 3u, active ? 1u : 0u, true);
    pbAppendUInt32(&out, 4u, measure ? 1u : 0u, true);
    return out;
}

// Osa$OsaData (msgId 17666, class 69 msg 2):
//   1=timestamp_, 2=todayLevel_, 3=totalOsaResult_, 4=repeated OsaDetails {1=timestamp_, 2=level_}
std::vector<uint8_t> encodeOsaDataProto(uint32_t timestampSec,
                                        uint32_t todayLevel,
                                        uint32_t totalOsaResult,
                                        const std::vector<std::pair<uint32_t, uint32_t>>& details) {
    std::vector<uint8_t> out;
    pbAppendUInt32(&out, 1u, timestampSec, true);
    pbAppendUInt32(&out, 2u, todayLevel, true);
    pbAppendUInt32(&out, 3u, totalOsaResult, true);
    for (const auto& d : details) {
        std::vector<uint8_t> item;
        pbAppendUInt32(&item, 1u, d.first, true);
        pbAppendUInt32(&item, 2u, d.second, true);
        pbAppendBytes(&out, 4u, item);
    }
    return out;
}

// BmSwitchProto$switch_screen_mcu_response_t (msgId 28162, class 110 msg 2): 1=ackResult
// Verified in BmSwitchToMcu.waitForMcuResponse: 0=success, 1=fail (immediate return, no 1.5s stall,
// keeps AP screen active instead of handing off to nonexistent BES2700 MCU).
std::vector<uint8_t> encodeBmSwitchResponseProto(uint32_t ackResult) {
    std::vector<uint8_t> out;
    pbAppendUInt32(&out, 1u, ackResult, true);
    return out;
}

// Decodes wear-services WearGestureCtrlUtils.sendMessageToMcu (msgId 372, PreferenceProvider$PreferenceBody):
//   f1=cmd(7), f6=oppo_set_switch_cmd_t { f1=cmd(2), f3=SWITCH_T { f1=sw(0|1) } }.
// Returns true and sets *outEnable when a lift-to-wake switch update is present.
bool parsePreferenceLiftWristSwitch(const uint8_t* data, size_t len, bool* outEnable) {
    if (!data || len == 0u || !outEnable) return false;
    uint64_t topCmd = 0u;
    if (!pbFindVarintField(data, len, 1u, &topCmd) || topCmd != 7u) {
        return false;
    }
    std::vector<uint8_t> swCmdBuf;
    if (!pbFindBytesField(data, len, 6u, &swCmdBuf) || swCmdBuf.empty()) {
        return false;
    }
    uint64_t subCmd = 0u;
    (void)pbFindVarintField(swCmdBuf.data(), swCmdBuf.size(), 1u, &subCmd);
    std::vector<uint8_t> liftBuf;
    if (pbFindBytesField(swCmdBuf.data(), swCmdBuf.size(), 3u, &liftBuf)) {
        uint64_t swVal = 0u;
        if (!liftBuf.empty()) {
            (void)pbFindVarintField(liftBuf.data(), liftBuf.size(), 1u, &swVal);
        }
        *outEnable = (swVal == 1u);
        return true;
    }
    if (subCmd == 2u) {
        // Empty SWITCH_T submessage (sw omitted in proto3 because sw==0 -> OFF).
        *outEnable = false;
        return true;
    }
    return false;
}

// (ParsedHealthSwitchUpdate and parseHealthSwitchMcuSet moved to GW_V049_HOST_TESTABLE_HEALTH_PROTOS above.)

// SpO2$Spo2MeasureResponse (msgId 1548):
//   1=altitude_, 2=spo2_, 3=value_, 4=reliability_, 5=status_, 6=debug_
// HeyOxygen UI: 0=result, 1=motion, 2=wear, 3=signal retry, 4=timeout.
std::vector<uint8_t> encodeSpo2MeasureRespProto(int32_t altitudeM,
                                                uint32_t spo2Pct,
                                                uint32_t reliability,
                                                uint32_t status) {
    std::vector<uint8_t> out;
    pbAppendInt32(&out, 1u, altitudeM, false);
    pbAppendUInt32(&out, 2u, spo2Pct, true);
    pbAppendUInt32(&out, 3u, spo2Pct, true);
    pbAppendUInt32(&out, 4u, reliability, true);
    pbAppendUInt32(&out, 5u, status, true);
    return out;
}

// SpO2$Spo2: 1=value_, 2=timestamp_
std::vector<uint8_t> encodeSpo2PointProto(uint32_t valuePct, uint32_t tsSec) {
    std::vector<uint8_t> out;
    pbAppendUInt32(&out, 1u, valuePct, true);
    pbAppendUInt32(&out, 2u, tsSec, true);
    return out;
}

// SpO2$DailyOxygenStatsData: 1=latestSpo2_, 2=minSpo2_, 3=maxSpo2_
std::vector<uint8_t> encodeDailyOxygenStatsProto(uint32_t latestPct, uint32_t latestTs,
                                                 uint32_t minPct, uint32_t minTs,
                                                 uint32_t maxPct, uint32_t maxTs) {
    std::vector<uint8_t> out;
    if (latestPct == 0u) return out;
    pbAppendBytes(&out, 1u, encodeSpo2PointProto(latestPct, latestTs));
    if (minPct > 0u) pbAppendBytes(&out, 2u, encodeSpo2PointProto(minPct, minTs));
    if (maxPct > 0u) pbAppendBytes(&out, 3u, encodeSpo2PointProto(maxPct, maxTs));
    return out;
}

// Stress level mapping matching OPPO Health (1..29=1 relaxed, 30..59=2 normal, 60..79=3 medium, 80..99=4 high).
uint32_t stressScoreToOppoLevel(uint32_t stress) {
    if (stress == 0u) return 0u;
    if (stress <= 29u) return 1u;
    if (stress <= 59u) return 2u;
    if (stress <= 79u) return 3u;
    return 4u;
}

// Stress$HrvMeasureStartResponse (msgId 1308): 1=status, 2=hrv, 3=hr, 4=stress, 5=acc
std::vector<uint8_t> encodeHrvMeasureStartRespProto(uint32_t status, uint32_t hrvMs,
                                                    uint32_t hrBpm, uint32_t stress, uint32_t acc) {
    std::vector<uint8_t> out;
    pbAppendUInt32(&out, 1u, status, true);
    pbAppendUInt32(&out, 2u, hrvMs, false);
    pbAppendUInt32(&out, 3u, hrBpm, false);
    pbAppendUInt32(&out, 4u, stress, false);
    pbAppendUInt32(&out, 5u, acc, false);
    return out;
}

// Stress$HrvMeasureDataResponse (msgId 1318): 1=stressLevel, 2=avgHrv, 3=hr, 4=avgStress, 5=acc
std::vector<uint8_t> encodeHrvMeasureDataRespProto(uint32_t stressLevel, uint32_t avgHrvMs,
                                                   uint32_t hrBpm, uint32_t avgStress, uint32_t acc) {
    std::vector<uint8_t> out;
    pbAppendUInt32(&out, 1u, stressLevel, true);
    pbAppendUInt32(&out, 2u, avgHrvMs, true);
    pbAppendUInt32(&out, 3u, hrBpm, true);
    pbAppendUInt32(&out, 4u, avgStress, true);
    pbAppendUInt32(&out, 5u, acc, true);
    return out;
}

// Stress$HrvMeasureStopResponse (msgId 1310): 1=mode, 2=closeType, 3=stress, 4=stressLevel, 5=timestamp
std::vector<uint8_t> encodeHrvMeasureStopRespProto(uint32_t mode, uint32_t closeType,
                                                   uint32_t stress, uint32_t stressLevel, uint32_t tsSec) {
    std::vector<uint8_t> out;
    pbAppendUInt32(&out, 1u, mode, true);
    pbAppendUInt32(&out, 2u, closeType, true);
    pbAppendUInt32(&out, 3u, stress, false);
    pbAppendUInt32(&out, 4u, stressLevel, false);
    pbAppendUInt32(&out, 5u, tsSec, true);
    return out;
}

// Stress$HrvStatsData: 1=topicId, 2=lastValue, 3=lastState, 4=lastUiState, 5=lastValueTime,
//                      6=alldayAverageValue, 7=alldayAverageState
std::vector<uint8_t> encodeHrvStatsDataProto(uint32_t stress, uint32_t level, uint32_t tsSec) {
    std::vector<uint8_t> out;
    if (stress == 0u) return out;
    pbAppendUInt32(&out, 1u, 0u, true);
    pbAppendUInt32(&out, 2u, stress, true);
    pbAppendUInt32(&out, 3u, level, true);
    pbAppendUInt32(&out, 4u, level, true);
    pbAppendUInt32(&out, 5u, tsSec, true);
    pbAppendUInt32(&out, 6u, stress, true);
    pbAppendUInt32(&out, 7u, level, true);
    return out;
}

// Stress$HrvDetailPacket (msgId 1282 / wear:health cid 198):
//   1=hasMore(0), 2=startTimestamp(minute-aligned), 3=endTimestamp,
//   4=repeated HrvDetailItem {1:minOffset, 2:type(0), 3:hrvMs, 4:stressValue, 5:stressState}
std::vector<uint8_t> encodeHrvDetailPacketProto(const std::vector<HrvHistoryItem>& items) {
    std::vector<uint8_t> out;
    pbAppendUInt32(&out, 1u, 0u, true);
    if (items.empty()) return out;
    const uint32_t baseMin = (items.front().tsSec / 60u) * 60u;
    pbAppendUInt32(&out, 2u, baseMin, true);
    pbAppendUInt32(&out, 3u, items.back().tsSec, true);
    for (const auto& it : items) {
        std::vector<uint8_t> sub;
        const uint32_t offMin = (it.tsSec >= baseMin) ? ((it.tsSec - baseMin) / 60u) : 0u;
        pbAppendUInt32(&sub, 1u, offMin, true);
        pbAppendUInt32(&sub, 2u, 0u, true);
        pbAppendUInt32(&sub, 3u, it.hrvMs, true);
        pbAppendUInt32(&sub, 4u, it.stress, true);
        pbAppendUInt32(&sub, 5u, it.level, true);
        pbAppendBytes(&out, 4u, sub);
    }
    return out;
}

// wear:health cid 229 sync timestamp summary: repeated field 1 {1:type_id, 2:last_ts}
//   1=daily(cid 10), 2=hr(cid 12), 4=spo2(cid 85), 28=temp(cid 121/123), 32=hrv(cid 198)
std::vector<uint8_t> encodeHealthSyncTimestampsProto(uint32_t dailyTs, uint32_t hrTs,
                                                     uint32_t spo2Ts, uint32_t tempTs,
                                                     uint32_t hrvTs) {
    std::vector<uint8_t> out;
    auto addEntry = [&](uint32_t typeId, uint32_t ts) {
        if (ts == 0u) return;
        std::vector<uint8_t> sub;
        pbAppendUInt32(&sub, 1u, typeId, true);
        pbAppendUInt32(&sub, 2u, ts, true);
        pbAppendBytes(&out, 1u, sub);
    };
    addEntry(1u, dailyTs);
    addEntry(2u, hrTs);
    addEntry(4u, spo2Ts);
    addEntry(28u, tempTs);
    addEntry(32u, hrvTs);
    return out;
}

// Ecg$EcgLeadOnStatus (msgId 3386): 1=status_ (1=lead-on, 0=lead-off), 2=ts_ (int64 ms)
std::vector<uint8_t> encodeEcgLeadOnStatusProto(uint32_t status, uint64_t tsMs) {
    std::vector<uint8_t> out;
    pbAppendUInt32(&out, 1u, status, true);
    pbAppendUInt64(&out, 2u, tsMs, true);
    return out;
}

// Common$CombinedStatsDataRsp (msgId 7944, A.319):
//   1=daily, 2=hr, 3=stress, 5=spo2, 6=temperature
std::vector<uint8_t> encodeCombinedStatsProto(const std::vector<uint8_t>& dailyProto,
                                              const std::vector<uint8_t>& hrProto,
                                              const std::vector<uint8_t>& tempProto,
                                              const std::vector<uint8_t>& stressProto = {},
                                              const std::vector<uint8_t>& spo2Proto = {}) {
    std::vector<uint8_t> out;
    pbAppendBytes(&out, 1u, dailyProto);
    pbAppendBytes(&out, 2u, hrProto);
    pbAppendBytes(&out, 3u, stressProto);
    pbAppendBytes(&out, 5u, spo2Proto);
    pbAppendBytes(&out, 6u, tempProto);
    return out;
}

// ============================================================================
// Samsung SM-L705F SemSensorServices Payload Parsers (Real Hardware Only)
// ============================================================================

struct ParsedSamsungSpo2 {
    bool isComplete = false;
    bool isMeasuring = false;
    bool isMotionWarning = false;
    bool isLowSignal = false;
    bool isTimeout = false;
    uint32_t spo2Pct = 0u;
    uint32_t hrBpm = 0u;
    uint32_t reliability = 0u;
    uint8_t dataType = 0u;
    int8_t flag = 0;
    int8_t accuracy = 0;
};

// Verified byte-for-byte from SM-L705F semsensorservice.jar SPO2ManualHandler.parse / parseSPO2ManualNormalEvent
// (0x0902c0..0x090678) + wear-sem-sensormanager-lib.jar SemSpo2ManualSensorParam$Flag (0x0307c8):
//   28-byte packet from ISemSensorServices semType=35 (SPO2ManualSensor):
//     data[4]:      event_type (0 or 1 = NormalEvent 28B; 2 = MetaInfo JSON version header -> ignore!)
//     data[5]:      int8_t accuracy (0 = Accuracy.NORMAL, !=0 = Accuracy.ERROR)
//     data[6]:      uint8_t count
//     data[8..11]:  int32_t LE ir_raw
//     data[12..15]: int32_t LE red_raw
//     data[16..21]: int16_t LE acc_x, acc_y, acc_z
//     data[22..23]: int16_t LE red_loffset_setting
//     data[24]:     uint8_t external_hr
//     data[25]:     int8_t SemSpo2ManualSensorParam$Flag:
//                     0 = WAIT (AGC settling / measuring)
//                     1 = READY (pulse locked, accumulating SpO2 / measuring)
//                     2 = COMPLETE (final converged SpO2 result!)
//                     3 = COMPLETE_NOTILT (final converged SpO2 result!)
//                    -4 = MOTION (motion artifact warning)
//                    -5 = LOWSQ (low signal quality / loose wear)
//                    -6 = TIMEOUT (measurement timed out)
//     data[26]:     uint8_t spo2 (70..100, valid ONLY when flag == 2 or flag == 3)
//     data[27]:     uint8_t hr (bpm)
ParsedSamsungSpo2 parseSamsungSpo2ManualPacket(const uint8_t* data, size_t len) {
    ParsedSamsungSpo2 r{};
    if (!data || len < 5u) return r;
    r.dataType = data[4];
    // SPO2ManualHandler.parse routes BOTH data[4]==0 and data[4]==1 to parseSPO2ManualNormalEvent;
    // data[4]==2 is MetaInfo JSON version string and must be ignored.
    if ((r.dataType != 0u && r.dataType != 1u) || len < 28u) {
        return r;
    }
    r.accuracy = static_cast<int8_t>(data[5]);
    r.flag = static_cast<int8_t>(data[25]);
    const uint8_t rawSpo2 = data[26];
    const uint8_t rawHr = data[27];
    if (rawHr >= 30u && rawHr <= 240u) {
        r.hrBpm = rawHr;
    }

    if ((r.flag == 2 || r.flag == 3) && r.accuracy == 0 && rawSpo2 >= 70u && rawSpo2 <= 100u) {
        r.isComplete = true;
        r.spo2Pct = rawSpo2;
        r.reliability = (r.flag == 3) ? 3u : 2u;
    } else if (r.flag == 0 || r.flag == 1) {
        r.isMeasuring = true;
    } else if (r.flag == -4) {
        r.isMotionWarning = true;
    } else if (r.flag == -5) {
        r.isLowSignal = true;
    } else if (r.flag == -6) {
        r.isTimeout = true;
    }
    return r;
}

struct ParsedSamsungHrv {
    bool valid = false;
    bool invalidSignal = false;
    uint32_t sdnnMs = 0u;
    uint32_t rmssdMs = 0u;
    uint32_t pnn50Pct = 0u;
};

// Verified byte-for-byte from SM-L705F sensors.default.so HRVariabilitySensor::testCallback():
//   byte[0]: flag (2 = invalid HR / motion artifact from putIBIParams)
//   uint32_t @ +1: count (1..20 entries; total len = 5 + count * 28)
//   each 28-byte entry @ 5 + i*28:
//     +0..+7:   int64 windowStartTime
//     +8..+15:  int64 windowEndTime
//     +16..+19: float SDNN (ms)
//     +20..+23: float RMSSD (ms)
//     +24..+27: float pNN50 (%)
ParsedSamsungHrv parseSamsungHrvPacket(const uint8_t* data, size_t len) {
    ParsedSamsungHrv r{};
    if (!data || len < 1u) return r;
    if (len == 1u && data[0] == 2u) {
        r.invalidSignal = true;
        return r;
    }
    if (len < 33u) return r;  // 5 + 1*28
    uint32_t count = 0;
    std::memcpy(&count, data + 1, 4u);
    if (count == 0u || count > 20u || len < 5u + static_cast<size_t>(count) * 28u) {
        return r;
    }
    // Take the latest entry in the batch.
    const size_t base = 5u + static_cast<size_t>(count - 1u) * 28u;
    float sdnn = 0.0f, rmssd = 0.0f, pnn50 = 0.0f;
    std::memcpy(&sdnn, data + base + 16u, 4u);
    std::memcpy(&rmssd, data + base + 20u, 4u);
    std::memcpy(&pnn50, data + base + 24u, 4u);
    if (std::isfinite(sdnn) && sdnn >= 5.0f && sdnn <= 300.0f) {
        r.sdnnMs = static_cast<uint32_t>(std::lround(sdnn));
        r.valid = true;
    }
    if (std::isfinite(rmssd) && rmssd >= 5.0f && rmssd <= 300.0f) {
        r.rmssdMs = static_cast<uint32_t>(std::lround(rmssd));
        r.valid = true;
    }
    if (std::isfinite(pnn50) && pnn50 >= 0.0f && pnn50 <= 100.0f) {
        r.pnn50Pct = static_cast<uint32_t>(std::lround(pnn50));
    }
    return r;
}

// Verified against SM-L705F sensors.default.so StressSensor::parse:
//   len >= 8, byte[1] == 1 (8 + 4*N bytes, uint16 count @ +3) or byte[1] == 5 (184 bytes).
//   Returns real stress score in [1..99] if present, or 0 if not a scored event.
uint32_t parseSamsungStressPacket(const uint8_t* data, size_t len) {
    if (!data || len < 8u) return 0u;
    const uint8_t subType = data[1];
    if (subType == 1u && len >= 12u) {
        // Standard 8 + 4*N stress entries: each 4-byte record has score byte in [1..99].
        uint16_t cnt = 0;
        std::memcpy(&cnt, data + 3, 2u);
        if (cnt > 0u && len >= 8u + static_cast<size_t>(cnt) * 4u) {
            const size_t lastOff = 8u + static_cast<size_t>(cnt - 1u) * 4u;
            const uint8_t s = data[lastOff];
            if (s >= 1u && s <= 99u) return s;
        }
    } else if (subType == 5u && len >= 12u) {
        const uint8_t s = data[8];
        if (s >= 1u && s <= 99u) return s;
    }
    return 0u;
}

// Computes physiological stress index (1..99) strictly from real measured RMSSD/SDNN (ms)
// when HRVariabilitySensor delivers real IBI metrics without a direct StressSensor score.
// Higher RMSSD/SDNN (parasympathetic tone) -> lower stress; returns 0 if input invalid.
uint32_t deriveStressFromRealHrv(uint32_t rmssdMs, uint32_t sdnnMs) {
    const uint32_t metric = (rmssdMs > 0u) ? rmssdMs : sdnnMs;
    if (metric < 5u || metric > 300u) return 0u;
    // Standard log-RMSSD physiological mapping: ln(10)=2.30 -> ~85, ln(35)=3.56 -> ~50, ln(100)=4.61 -> ~15.
    const double lnVal = std::log(static_cast<double>(metric));
    const double raw = 158.0 - 31.0 * lnVal;
    const int32_t clamped = std::max<int32_t>(1, std::min<int32_t>(99, static_cast<int32_t>(std::lround(raw))));
    return static_cast<uint32_t>(clamped);
}

// Uses CLOCK_BOOTTIME (monotonic + includes AP deep-sleep/suspend time) so background health
// monitoring intervals, dwell timers, and workout safety limits remain accurate across s2idle/suspend.
int64_t monotonicMs() {
    struct timespec ts {};
    if (clock_gettime(CLOCK_BOOTTIME, &ts) != 0) {
        clock_gettime(CLOCK_MONOTONIC, &ts);
    }
    return static_cast<int64_t>(ts.tv_sec) * 1000LL + static_cast<int64_t>(ts.tv_nsec) / 1000000LL;
}

// Uses CLOCK_MONOTONIC (matches Android SystemClock.uptimeMillis()) specifically for
// IPowerManager::wakeUp() / goToSleep() IPC calls.
int64_t uptimeMs() {
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000LL + static_cast<int64_t>(ts.tv_nsec) / 1000000LL;
}

// BEGIN GW_V051_HOST_TESTABLE_WALL_JUMP_FILTER
// Exynos W1000 s2mpw05-rtc injects 1s-quantized sleeptime on every s2idle resume, which cancels
// CLOCK_REALTIME TFD_TIMER_CANCEL_ON_SET timerfds (ECANCELED) every ~1.5-20s even when neither
// wall-clock nor timezone changed. Require either a timezone offset change or >=60s wall-vs-boot
// discontinuity before logging/recalculating sleep window boundaries, and disarm the timerfd while
// screen-off after a spurious cancel (re-arming automatically on screen-on).
struct WallJumpDecision {
    bool genuineJump = false;
    bool keepArmed = true;
};

static inline WallJumpDecision evaluateWallJumpEvent(
    int64_t prevWallSec, int64_t prevBootMs, long prevGmtoffSec,
    int64_t nowWallSec, int64_t nowBootMs, long nowGmtoffSec,
    bool displayOff) {
    WallJumpDecision d{};
    const int64_t wallDeltaSec = nowWallSec - prevWallSec;
    const int64_t bootDeltaSec = (nowBootMs - prevBootMs) / 1000LL;
    const int64_t driftSec = wallDeltaSec - bootDeltaSec;
    const int64_t absDriftSec = (driftSec < 0) ? -driftSec : driftSec;
    d.genuineJump = (nowGmtoffSec != prevGmtoffSec) || (absDriftSec >= 60LL);
    d.keepArmed = !displayOff;
    return d;
}
// END GW_V051_HOST_TESTABLE_WALL_JUMP_FILTER

uint32_t wallClockSec() {
    const time_t now = std::time(nullptr);
    return (now > 0) ? static_cast<uint32_t>(now) : 0u;
}

int32_t localCalendarDay() {
    const time_t now = std::time(nullptr);
    struct tm lt {};
    if (localtime_r(&now, &lt) == nullptr) {
        return static_cast<int32_t>(now / 86400);
    }
    return (lt.tm_year + 1900) * 1000 + lt.tm_yday;
}

uint32_t localHourOfDay() {
    const time_t now = std::time(nullptr);
    struct tm lt {};
    if (localtime_r(&now, &lt) == nullptr) {
        return static_cast<uint32_t>((now / 3600) % 24);
    }
    return static_cast<uint32_t>(std::max(0, std::min(23, lt.tm_hour)));
}

uint32_t localDayStartSec() {
    const time_t now = std::time(nullptr);
    struct tm lt {};
    if (localtime_r(&now, &lt) == nullptr) {
        return static_cast<uint32_t>((now / 86400) * 86400);
    }
    lt.tm_hour = 0;
    lt.tm_min = 0;
    lt.tm_sec = 0;
    const time_t midnight = mktime(&lt);
    return (midnight > 0) ? static_cast<uint32_t>(midnight) : static_cast<uint32_t>((now / 86400) * 86400);
}

bool isNighttimeHourForTime(time_t now) {
    struct tm lt {};
    if (localtime_r(&now, &lt) == nullptr) {
        return false;
    }
    return (lt.tm_hour >= 22 || lt.tm_hour < 8);
}

bool isNighttimeHour() {
    return isNighttimeHourForTime(std::time(nullptr));
}

// Computes exact milliseconds until the next 22:00 (night start) or 08:00 (morning end) wall-clock
// boundary so daytime OSA-only scheduling wakes right at 22:00 and overnight paused Stress wakes at 08:00.
int64_t msUntilNextSleepWindowBoundaryForTime(time_t now) {
    struct tm lt {};
    if (localtime_r(&now, &lt) == nullptr) {
        return -1;
    }
    const int64_t secOfDay = static_cast<int64_t>(lt.tm_hour) * 3600LL +
                             static_cast<int64_t>(lt.tm_min) * 60LL +
                             static_cast<int64_t>(lt.tm_sec);
    int64_t remSec = 0;
    if (lt.tm_hour >= 8 && lt.tm_hour < 22) {
        remSec = (22LL * 3600LL) - secOfDay;
    } else if (lt.tm_hour < 8) {
        remSec = (8LL * 3600LL) - secOfDay;
    } else {
        remSec = (24LL * 3600LL - secOfDay) + (8LL * 3600LL);
    }
    return std::max<int64_t>(1000LL, remSec * 1000LL);
}

int64_t msUntilNextSleepWindowBoundary() {
    return msUntilNextSleepWindowBoundaryForTime(std::time(nullptr));
}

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
// HeyHealthService DetailFetcher packet response (all 17 fetchers share proto3 schema:
// field 1 = hasMore(bool), field 2 = startTime(uint32), field 3 = endTime(uint32), field 4 = data[]).
// Sending hasMore=false immediately completes syncEnd(timeout=false, size=0) and releases WakeLock
// without hanging 10 seconds per fetcher on SM-L705F (no BES2700 MCU history store).
static constexpr uint8_t kHealthEmptyDoneProto[] = {0x08, 0x00};

// Native HeySetupWizard CapabilitySynData$CapabilitySync for wear:oobe cmd=10
// (WHAT_FROM_ACTIVITY_SYNC_END: e(f2)=11, c(f4)=12, b(f5)=9, a(f6)=10, f(f9)=true).
static constexpr uint8_t kOobeFinishCapSyncProto[] = {
    0x10, 0x0b, 0x20, 0x0c, 0x28, 0x09, 0x30, 0x0a, 0x48, 0x01
};

// Add additional static request->response entries here when future logs reveal required MCU ACKs.
static constexpr McuAutoResponse kResponseTable[] = {
    {389, 390, kKscSuccessProto, sizeof(kKscSuccessProto)},               // KscProto SaveRequest -> SaveResponse
    {391, 392, kKscSuccessProto, sizeof(kKscSuccessProto)},               // KscProto RemoveRequest -> RemoveResponse
    {7215, 7216, kAncsDisconnectedProto, sizeof(kAncsDisconnectedProto)}, // AncsManager status query (payload built dynamically)
    // HeyHealthService 17 DetailFetchers (verified against A.319 HeyHealthService classes2.dis La3/a;):
    {1281, 1282, kHealthEmptyDoneProto, sizeof(kHealthEmptyDoneProto)},   // 5:1->2   HrvDetailFetcher
    {1283, 1284, kHealthEmptyDoneProto, sizeof(kHealthEmptyDoneProto)},   // 5:3->4   StressStatsDetailFetcher
    {1293, 1294, kHealthEmptyDoneProto, sizeof(kHealthEmptyDoneProto)},   // 5:13->14 RelaxDetailFetcher
    {1537, 1538, kHealthEmptyDoneProto, sizeof(kHealthEmptyDoneProto)},   // 6:1->2   DailySpO2DetailFetcher
    {1541, 1542, kHealthEmptyDoneProto, sizeof(kHealthEmptyDoneProto)},   // 6:5->6   SpO2WarnDetailFetcher
    {1793, 1794, kHealthEmptyDoneProto, sizeof(kHealthEmptyDoneProto)},   // 7:1->2   ActivityDetailFetcher
    {1835, 1836, kHealthEmptyDoneProto, sizeof(kHealthEmptyDoneProto)},   // 7:43->44 ActivityStatsDetailFetcher
    {2305, 2306, kHealthEmptyDoneProto, sizeof(kHealthEmptyDoneProto)},   // 9:1->2   HeartRateDetailFetcher
    {2307, 2308, kHealthEmptyDoneProto, sizeof(kHealthEmptyDoneProto)},   // 9:3->4   AFibDetailFetcher
    {2309, 2310, kHealthEmptyDoneProto, sizeof(kHealthEmptyDoneProto)},   // 9:5->6   HeartRateWarnDetailFetcher
    {2329, 2330, kHealthEmptyDoneProto, sizeof(kHealthEmptyDoneProto)},   // 9:25->26 HeartRateStatsDetailFetcher
    {2561, 2562, kHealthEmptyDoneProto, sizeof(kHealthEmptyDoneProto)},   // 10:1->2  SleepDetailFetcher
    {2563, 2564, kHealthEmptyDoneProto, sizeof(kHealthEmptyDoneProto)},   // 10:3->4  SleepBreathDetailFetcher
    {2567, 2568, kHealthEmptyDoneProto, sizeof(kHealthEmptyDoneProto)},   // 10:7->8  SleepStatsDetailFetcher
    {15875, 15876, kHealthEmptyDoneProto, sizeof(kHealthEmptyDoneProto)}, // 62:3->4  TemperatureStatsDetailFetcher
    {29697, 29698, kHealthEmptyDoneProto, sizeof(kHealthEmptyDoneProto)}, // 116:1->2 SunlightDetailFetcher
    {29699, 29700, kHealthEmptyDoneProto, sizeof(kHealthEmptyDoneProto)}, // 116:3->4 SunlightStatsDetailFetcher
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
        case kOafBridgeChanOobe: return "wear:oobe";
        default: return "unknown";
    }
}

bool isValidMacString(const std::string& s) {
    if (s.size() != 17u) return false;
    for (size_t i = 0; i < 17u; ++i) {
        if ((i % 3u) == 2u) {
            if (s[i] != ':') return false;
        } else if (!std::isxdigit(static_cast<unsigned char>(s[i]))) {
            return false;
        }
    }
    return s != "00:00:00:00:00:00";
}

std::string normalizeMacUpper(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return isValidMacString(s) ? s : std::string();
}

std::string formatMacBytesUpper(const uint8_t bda[6]) {
    if (!bda) return {};
    bool nonZero = false;
    for (int i = 0; i < 6; ++i) {
        if (bda[i] != 0u) {
            nonZero = true;
            break;
        }
    }
    if (!nonZero) return {};
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X",
                  static_cast<unsigned>(bda[0]), static_cast<unsigned>(bda[1]),
                  static_cast<unsigned>(bda[2]), static_cast<unsigned>(bda[3]),
                  static_cast<unsigned>(bda[4]), static_cast<unsigned>(bda[5]));
    return std::string(buf);
}

// Encodes A.319 HeyDeviceCompanion AncsStatusMessage$AncsStatus (MCU 7216):
//   field 1 (0x08, uint32): status (1=connected, 0=disconnected)
//   field 2 (0x12, string): btAddress  (matched against Settings.Secure primary_device_ios_bt_address)
//   field 3 (0x1a, string): bleAddress (matched against Settings.Secure multiple_link_primary_address)
std::vector<uint8_t> encodeAncsStatusProto(bool connected,
                                           const std::string& btAddr,
                                           const std::string& bleAddr) {
    std::vector<uint8_t> out;
    out.reserve(2u + (btAddr.empty() ? 0u : (2u + btAddr.size())) +
                (bleAddr.empty() ? 0u : (2u + bleAddr.size())));
    out.push_back(0x08u);
    out.push_back(connected ? 0x01u : 0x00u);
    if (!btAddr.empty() && btAddr.size() < 128u) {
        out.push_back(0x12u);
        out.push_back(static_cast<uint8_t>(btAddr.size()));
        out.insert(out.end(), btAddr.begin(), btAddr.end());
    }
    if (!bleAddr.empty() && bleAddr.size() < 128u) {
        out.push_back(0x1au);
        out.push_back(static_cast<uint8_t>(bleAddr.size()));
        out.insert(out.end(), bleAddr.begin(), bleAddr.end());
    }
    return out;
}

bool parseDccEventPacket(const uint8_t* pkt, size_t n, uint8_t* outType, uint8_t* outVal,
                         std::string* outBleMac = nullptr, std::string* outBtMac = nullptr,
                         uint32_t* outSeq = nullptr, bool* outHasSeq = nullptr) {
    if (!pkt || (n != 6u && n != 10u && n != 18u) || !outType || !outVal) {
        return false;
    }
    if (std::memcmp(pkt, kDccEventMagic, sizeof(kDccEventMagic)) != 0) {
        return false;
    }
    *outType = pkt[4];
    *outVal = pkt[5];
    if (outHasSeq) *outHasSeq = (n == 10u);
    if (outSeq) {
        if (n == 10u) {
            *outSeq = static_cast<uint32_t>(pkt[6]) |
                      (static_cast<uint32_t>(pkt[7]) << 8u) |
                      (static_cast<uint32_t>(pkt[8]) << 16u) |
                      (static_cast<uint32_t>(pkt[9]) << 24u);
        } else {
            *outSeq = 0u;
        }
    }
    if (outBleMac) {
        *outBleMac = (n == 18u) ? formatMacBytesUpper(pkt + 6) : std::string();
    }
    if (outBtMac) {
        *outBtMac = (n == 18u) ? formatMacBytesUpper(pkt + 12) : std::string();
    }
    return true;
}

void buildDccEventAckPacket(uint8_t evType, uint8_t ackStatus, uint32_t seq, uint8_t out[10]) {
    out[0] = kDccEventAckMagic[0];
    out[1] = kDccEventAckMagic[1];
    out[2] = kDccEventAckMagic[2];
    out[3] = kDccEventAckMagic[3];
    out[4] = evType;
    out[5] = ackStatus;
    out[6] = static_cast<uint8_t>(seq & 0xffu);
    out[7] = static_cast<uint8_t>((seq >> 8u) & 0xffu);
    out[8] = static_cast<uint8_t>((seq >> 16u) & 0xffu);
    out[9] = static_cast<uint8_t>((seq >> 24u) & 0xffu);
}

// BEGIN GW_V049_HOST_TESTABLE_OAF_SYNC
// Wire format for phone -> libbluetooth_shim -> dccservice_stub inbound OAF requests:
//   [0..3] = "GWOR", [4] = cmdId, [5] = channel (0=DM, 1=HEALTH, 2=SPORTS, 3=OOBE),
//   [6..7] = big-endian uint16 payloadLen (<= kOafInboundMaxPayload), [8..] = payload.
std::vector<uint8_t> buildOafInboundRequestPacket(uint8_t cmdId, uint8_t channel,
                                                  const uint8_t* payload, size_t payloadLen) {
    if (channel > kOafBridgeChanOobe || payloadLen > kOafInboundMaxPayload ||
        (payloadLen > 0u && payload == nullptr)) {
        return {};
    }
    std::vector<uint8_t> pkt(8u + payloadLen);
    std::memcpy(pkt.data(), kOafInboundReqMagic, 4u);
    pkt[4] = cmdId;
    pkt[5] = channel;
    pkt[6] = static_cast<uint8_t>((payloadLen >> 8u) & 0xffu);
    pkt[7] = static_cast<uint8_t>(payloadLen & 0xffu);
    if (payloadLen > 0u) {
        std::memcpy(pkt.data() + 8u, payload, payloadLen);
    }
    return pkt;
}

bool parseOafInboundRequestPacket(const uint8_t* pkt, size_t n,
                                  uint8_t* outCmd, uint8_t* outChannel,
                                  const uint8_t** outPayload, size_t* outLen) {
    if (!pkt || n < 8u || !outCmd || !outChannel || !outPayload || !outLen) {
        return false;
    }
    if (std::memcmp(pkt, kOafInboundReqMagic, 4u) != 0) {
        return false;
    }
    if (pkt[5] > kOafBridgeChanOobe) {
        return false;
    }
    const size_t plen = (static_cast<size_t>(pkt[6]) << 8u) | static_cast<size_t>(pkt[7]);
    if (plen > kOafInboundMaxPayload || n != 8u + plen) {
        return false;
    }
    *outCmd = pkt[4];
    *outChannel = pkt[5];
    *outPayload = (plen > 0u) ? (pkt + 8u) : nullptr;
    *outLen = plen;
    return true;
}
// END GW_V049_HOST_TESTABLE_OAF_SYNC

// Safe argv-only subprocess execution (no shell) with stdout capture for Android settings/pm/am.
int runToolCapture(const std::vector<std::string>& args, std::string* outStdout = nullptr) {
    if (args.empty()) return -1;
    int pipefd[2] = {-1, -1};
    if (outStdout) {
        outStdout->clear();
        if (pipe2(pipefd, O_CLOEXEC) != 0) {
            return -1;
        }
    }
    pid_t pid = fork();
    if (pid < 0) {
        if (pipefd[0] >= 0) close(pipefd[0]);
        if (pipefd[1] >= 0) close(pipefd[1]);
        return -1;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (!outStdout) dup2(devnull, STDOUT_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }
        if (outStdout) {
            dup2(pipefd[1], STDOUT_FILENO);
            close(pipefd[0]);
            close(pipefd[1]);
        }
        std::vector<char*> argv;
        argv.reserve(args.size() + 1u);
        for (const auto& s : args) {
            argv.push_back(const_cast<char*>(s.c_str()));
        }
        argv.push_back(nullptr);
        execv(argv[0], argv.data());
        _exit(127);
    }
    if (outStdout) {
        close(pipefd[1]);
        char buf[256];
        for (;;) {
            ssize_t r = read(pipefd[0], buf, sizeof(buf));
            if (r > 0) {
                if (outStdout->size() < 4096u) {
                    outStdout->append(buf, static_cast<size_t>(r));
                }
            } else if (r < 0 && errno == EINTR) {
                continue;
            } else {
                break;
            }
        }
        close(pipefd[0]);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

std::string trimCopy(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) {
        s.pop_back();
    }
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\n' || s[start] == '\r')) {
        ++start;
    }
    return s.substr(start);
}

std::string readAndroidSetting(const char* ns, const char* key) {
    std::string out;
    int rc = runToolCapture({"/system/bin/cmd", "settings", "get", ns, key}, &out);
    if (rc != 0) return {};
    out = trimCopy(out);
    if (out == "null") return {};
    return out;
}

bool writeAndroidSetting(const char* ns, const char* key, const std::string& val) {
    return runToolCapture({"/system/bin/cmd", "settings", "put", ns, key, val}, nullptr) == 0;
}

// Inspects Fluoride /data/misc/bluedroid/bt_config.conf for a bonded iPhone/dual-mode identity
// BT address (the [xx:xx:xx:xx:xx:xx] section holding LE_KEY_PID / LinkKey) when distinct from
// the current BLE RPA. Returns empty string if unreadable or not present.
std::string lookupBtIdentityFromConfig(const std::string& bleMacUpper,
                                       const char* cfgPath = "/data/misc/bluedroid/bt_config.conf") {
    std::ifstream in(cfgPath);
    if (!in.is_open()) return {};
    std::string curSection;
    bool hasLePid = false;
    bool hasLinkKey = false;
    std::string bestPidMac;
    std::string bestAnyMac;
    auto flushSection = [&]() {
        if (isValidMacString(curSection) && curSection != bleMacUpper) {
            if (hasLePid && bestPidMac.empty()) {
                bestPidMac = curSection;
            }
            if ((hasLePid || hasLinkKey) && bestAnyMac.empty()) {
                bestAnyMac = curSection;
            }
        }
    };
    std::string line;
    while (std::getline(in, line)) {
        line = trimCopy(line);
        if (line.empty()) continue;
        if (line.front() == '[' && line.back() == ']') {
            flushSection();
            curSection = normalizeMacUpper(line.substr(1, line.size() - 2));
            hasLePid = false;
            hasLinkKey = false;
        } else if (!curSection.empty()) {
            if (line.rfind("LE_KEY_PID", 0) == 0) {
                hasLePid = true;
            } else if (line.rfind("LinkKey", 0) == 0) {
                hasLinkKey = true;
            }
        }
    }
    flushSection();
    return !bestPidMac.empty() ? bestPidMac : bestAnyMac;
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
        case 1095:  // (4<<8)+71: A.319 KeepAliveMessageHandler -> commandId 73
            *outCmd = 73u;
            return true;
        case 1105:  // (4<<8)+81: A.319 PeerDeviceInfoHandler -> commandId 35
            *outCmd = 35u;
            return true;
        case kMcuMsgSysPermissionRefresh:  // 1115 ((4<<8)+91): req app permission -> commandId 142
            *outCmd = 142u;
            return true;
        case 1118:  // (4<<8)+94: A.319 TouchTransferWFHandler -> commandId 166 (0xA6)
            *outCmd = 166u;
            return true;
        default:
            return false;
    }
}

// On A.319 (ColorOS 17.0.0), HeyDeviceCompanion's SystemInfo/Battery/KeepAlive/PeerDeviceInfo/TouchTransferWF
// handlers call AbsMessageHandler.e(), prepending a 5-byte Multi-Link mChannel header
// ({0x00, 0x00, 0x00, 0x00, deviceSequence=1|2}) before sending to McuManager. Strip it so the
// phone receives pure protobuf over BLE 0000aa15 / Classic BT RFCOMM OAF while keeping A.125 raw payloads untouched.
void stripA319DmChannelPrefix(int32_t msgId, const uint8_t* payload, size_t payloadLen,
                              const uint8_t** outPayload, size_t* outLen) {
    if (outPayload) *outPayload = payload;
    if (outLen) *outLen = payloadLen;
    if (!payload || payloadLen < 5u) return;
    if (msgId != 1038 && msgId != 1040 && msgId != 1095 && msgId != 1105 && msgId != 1118) return;
    if (payload[0] == 0x00u && payload[1] == 0x00u && payload[2] == 0x00u && payload[3] == 0x00u &&
        (payload[4] == 0x01u || payload[4] == 0x02u)) {
        if (outPayload) *outPayload = payload + 5;
        if (outLen) *outLen = payloadLen - 5;
    }
}

// Extended multi-channel MCU->OAF mapper (v0.2.25 / v0.3.3 / v0.4.1 A.319):
//   - Channel 0 (wear:devicemanager): 1034->5, 1038->7, 1040->8/73, 1054->15, 1095->73, 1105->35, 1118->166
//   - Channel 1 (wear:health):        7941 ((31<<8)+5, A.319 LS2/j;.c) & 9907 ((38<<8)+179, A.125) -> 135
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
        case 7941:   // (31<<8)+5:  A.319 HeyHealthService McuMessageSender (LS2/j;.c) wear:health cmd 135
        case 9907:   // (38<<8)+179: A.125 HeyHealthService wear:health cmd 135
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

// BEGIN GW_A319_HOST_TESTABLE_TRANSPORT
static bool validOafPayload(const uint8_t* payload, size_t payloadLen, size_t cap) {
    // A nonzero length without backing bytes must not be transmitted as
    // zero-filled data; the wire length is an unsigned 16-bit field.
    return payloadLen <= cap && payloadLen <= 0xffffu &&
           (payloadLen == 0u || payload != nullptr);
}
// END GW_A319_HOST_TESTABLE_TRANSPORT

ssize_t forwardDmPayloadToOafBridge(int32_t msgId, uint8_t cmdId,
                                    const uint8_t* payload, size_t payloadLen,
                                    const char* sockNameOverride = nullptr,
                                    uint8_t channel = kOafBridgeChanDm) {
    if (!validOafPayload(payload, payloadLen, kOafDmBridgeMaxPayload)) {
        ALOGW("MCU OAF bridge msgId=%d ch=%u cmd=%u payload=%zu invalid (cap %zu); dropping",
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
    } else if (static_cast<size_t>(rc) != pkt.size()) {
        ALOGW("MCU OAF datagram incomplete; delivery not confirmed");
        return -1;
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

// ============================================================================
// Lazy On-Demand NDK Binder Client for SM-L705F Samsung SemSensorServices
// Service:    "vendor.samsung.semsensorservices.ISemSensorServices/default"
// Descriptor: "vendor.samsung.semsensorservices.ISemSensorServices"
//   tx 1: enable(int32 semType, int32 clientId, nullable SensorConfig)
//   tx 2: disable(int32 semType, int32 clientId)
//   tx 5: setDataListener(ISemSensorServicesCallback cb)
// Callback:   "vendor.samsung.semsensorservices.ISemSensorServicesCallback"
//   tx 1: onDataUpdate(int32 semType, byte[] data, int64 timestamp)
//   tx 2: onMessageUpdate(int32 semType, byte[] data)
// Uses dlopen("libbinder_ndk.so") so dccservice_stub adds zero new link deps
// and touches zero binder resources unless SpO2/HRV/Stress is actively requested.
// ============================================================================

struct AIBinder;
struct AIBinder_Class;
struct AParcel;
struct AStatus;

class SemSensorClient {
public:
    using DataCallback = void (*)(void* ctx, int32_t semType, const uint8_t* data, size_t len, int64_t ts);

    SemSensorClient() = default;
    ~SemSensorClient() { shutdown(); }

    void setCallback(DataCallback cb, void* ctx) {
        std::lock_guard<std::mutex> lk(mLock);
        mCb = cb;
        mCbCtx = ctx;
    }

    bool enable(int32_t semType, int32_t clientId, bool withConfig = false,
                int32_t cfgArg0 = 0, int32_t cfgArg1 = 0,
                const uint8_t* cfgBytes = nullptr, size_t cfgBytesLen = 0) {
        std::lock_guard<std::mutex> lk(mLock);
        if (!ensureConnectedLocked()) return false;
        AParcel* in = nullptr;
        AParcel* out = nullptr;
        if (mFn.prepareTx(mService, &in) != 0) return false;
        // SM-L705F ISemSensorServices::enable(int clientId, int sensorType, optional<SensorConfig>):
        // verified in sensors.default.so ("enable %d from SemSensorServices" logs arg1 = sensorType!).
        mFn.writeInt32(in, clientId);
        mFn.writeInt32(in, semType);
        if (!withConfig) {
            mFn.writeInt32(in, 0);  // std::nullopt SensorConfig
        } else {
            mFn.writeInt32(in, 1);  // present SensorConfig parcelable
            const int32_t startPos = mFn.getDataPos(in);
            mFn.writeInt32(in, 0);
            mFn.writeInt32(in, cfgArg0);
            mFn.writeInt32(in, cfgArg1);
            mFn.writeByteArray(in,
                               (cfgBytes && cfgBytesLen > 0) ? reinterpret_cast<const int8_t*>(cfgBytes) : nullptr,
                               static_cast<int32_t>(cfgBytesLen));
            const int32_t endPos = mFn.getDataPos(in);
            mFn.setDataPos(in, startPos);
            mFn.writeInt32(in, endPos - startPos);
            mFn.setDataPos(in, endPos);
        }
        const int32_t st = mFn.transact(mService, 1u /*enable*/, &in, &out, 0u);
        bool ok = false;
        if (st == 0 && out) {
            AStatus* status = nullptr;
            if (mFn.readStatusHeader(out, &status) == 0 && status && mFn.statusIsOk(status)) {
                ok = true;
            }
            if (status) mFn.statusDelete(status);
        }
        if (out) mFn.parcelDelete(out);
        if (st != 0) {
            invalidateServiceLocked();
        }
        ALOGI("SemSensorClient: enable(client=0x%x type=%d cfg=%d cfgLen=%zu) -> %s (st=%d)",
              clientId, semType, withConfig ? 1 : 0, cfgBytesLen, ok ? "OK" : "FAIL", st);
        return ok;
    }

    bool disable(int32_t semType, int32_t clientId) {
        std::lock_guard<std::mutex> lk(mLock);
        for (int attempt = 0; attempt < 2; ++attempt) {
            if (!mService || !mFn.loaded || !mFn.isAlive(mService)) {
                if (!ensureConnectedLocked()) return false;
            }
            AParcel* in = nullptr;
            AParcel* out = nullptr;
            if (mFn.prepareTx(mService, &in) != 0) {
                invalidateServiceLocked();
                continue;
            }
            // SM-L705F ISemSensorServices::disable(int clientId, int sensorType)
            mFn.writeInt32(in, clientId);
            mFn.writeInt32(in, semType);
            const int32_t st = mFn.transact(mService, 2u /*disable*/, &in, &out, 0u);
            bool ok = false;
            if (st == 0 && out) {
                AStatus* status = nullptr;
                if (mFn.readStatusHeader(out, &status) == 0 && status && mFn.statusIsOk(status)) {
                    ok = true;
                }
                if (status) mFn.statusDelete(status);
            }
            if (out) mFn.parcelDelete(out);
            ALOGI("SemSensorClient: disable(client=0x%x type=%d attempt=%d) -> %s (st=%d)",
                  clientId, semType, attempt + 1, ok ? "OK" : "FAIL", st);
            if (ok) return true;
            if (st != 0) {
                // Dead binder / IPC failure: drop stale service proxy and retry once after reconnect.
                invalidateServiceLocked();
                continue;
            }
            return false;
        }
        return false;
    }

    bool forceReconnect() {
        std::lock_guard<std::mutex> lk(mLock);
        invalidateServiceLocked();
        return ensureConnectedLocked();
    }

    void shutdown() {
        std::lock_guard<std::mutex> lk(mLock);
        invalidateServiceLocked();
        if (mCbBinder && mFn.decStrong) {
            mFn.decStrong(mCbBinder);
            mCbBinder = nullptr;
        }
    }

private:
    void invalidateServiceLocked() {
        if (mService && mFn.decStrong) {
            mFn.decStrong(mService);
            mService = nullptr;
        }
        mListenerRegistered = false;
    }
    using OnCreateFn = void* (*)(void*);
    using OnDestroyFn = void (*)(void*);
    using OnTransactFn = int32_t (*)(AIBinder*, uint32_t, const AParcel*, AParcel*);
    using ByteArrayAllocFn = bool (*)(void*, int32_t, int8_t**);

    struct NdkFns {
        bool loaded = false;
        bool tried = false;
        void* handle = nullptr;
        AIBinder* (*checkService)(const char*) = nullptr;
        AIBinder_Class* (*defineClass)(const char*, OnCreateFn, OnDestroyFn, OnTransactFn) = nullptr;
        bool (*assocClass)(AIBinder*, const AIBinder_Class*) = nullptr;
        AIBinder* (*binderNew)(const AIBinder_Class*, void*) = nullptr;
        void (*markVintf)(AIBinder*) = nullptr;
        void* (*getUserData)(AIBinder*) = nullptr;
        void (*decStrong)(AIBinder*) = nullptr;
        bool (*isAlive)(const AIBinder*) = nullptr;
        int32_t (*prepareTx)(AIBinder*, AParcel**) = nullptr;
        int32_t (*transact)(AIBinder*, uint32_t, AParcel**, AParcel**, uint32_t) = nullptr;
        int32_t (*getDataPos)(const AParcel*) = nullptr;
        int32_t (*setDataPos)(const AParcel*, int32_t) = nullptr;
        int32_t (*writeInt32)(AParcel*, int32_t) = nullptr;
        int32_t (*writeByteArray)(AParcel*, const int8_t*, int32_t) = nullptr;
        int32_t (*writeStrongBinder)(AParcel*, AIBinder*) = nullptr;
        int32_t (*readInt32)(const AParcel*, int32_t*) = nullptr;
        int32_t (*readInt64)(const AParcel*, int64_t*) = nullptr;
        int32_t (*readByteArray)(const AParcel*, void*, ByteArrayAllocFn) = nullptr;
        int32_t (*readStatusHeader)(const AParcel*, AStatus**) = nullptr;
        int32_t (*writeStatusHeader)(AParcel*, const AStatus*) = nullptr;
        void (*parcelDelete)(AParcel*) = nullptr;
        bool (*statusIsOk)(const AStatus*) = nullptr;
        AStatus* (*statusNewOk)() = nullptr;
        void (*statusDelete)(AStatus*) = nullptr;
    };

    static void* stubOnCreate(void* args) { return args; }
    static void stubOnDestroy(void*) {}
    static int32_t proxyOnTransact(AIBinder*, uint32_t, const AParcel*, AParcel*) { return -19; }

    static bool byteVecAllocator(void* vecPtr, int32_t length, int8_t** outBuf) {
        auto* vec = static_cast<std::vector<uint8_t>*>(vecPtr);
        if (length <= 0) {
            vec->clear();
            *outBuf = nullptr;
            return true;
        }
        vec->resize(static_cast<size_t>(length));
        *outBuf = reinterpret_cast<int8_t*>(vec->data());
        return true;
    }

    static int32_t callbackOnTransact(AIBinder* binder, uint32_t code,
                                      const AParcel* in, AParcel* out) {
        auto* self = static_cast<SemSensorClient*>(sActiveClient.load(std::memory_order_acquire));
        if (!self || !self->mFn.loaded) return -22;
        (void)binder;
        if (code == 1u /*onDataUpdate*/) {
            int32_t semType = 0;
            std::vector<uint8_t> bytes;
            int64_t ts = 0;
            if (self->mFn.readInt32(in, &semType) == 0 &&
                self->mFn.readByteArray(in, &bytes, byteVecAllocator) == 0 &&
                self->mFn.readInt64(in, &ts) == 0) {
                DataCallback cb = nullptr;
                void* ctx = nullptr;
                {
                    std::lock_guard<std::mutex> lk(self->mLock);
                    cb = self->mCb;
                    ctx = self->mCbCtx;
                }
                if (cb && !bytes.empty()) {
                    cb(ctx, semType, bytes.data(), bytes.size(), ts);
                }
            }
            if (out) {
                AStatus* ok = self->mFn.statusNewOk();
                self->mFn.writeStatusHeader(out, ok);
                self->mFn.statusDelete(ok);
            }
            return 0;
        }
        if (code == 2u /*onMessageUpdate*/) {
            if (out) {
                AStatus* ok = self->mFn.statusNewOk();
                self->mFn.writeStatusHeader(out, ok);
                self->mFn.statusDelete(ok);
            }
            return 0;
        }
        return -19;
    }

    bool loadNdkLocked() {
        if (mFn.tried) return mFn.loaded;
        mFn.tried = true;
        mFn.handle = dlopen("libbinder_ndk.so", RTLD_LAZY);
        if (!mFn.handle) {
            ALOGW("SemSensorClient: dlopen(libbinder_ndk.so) failed: %s", dlerror());
            return false;
        }
        auto loadSym = [&](auto& dst, const char* sym) -> bool {
            dst = reinterpret_cast<std::remove_reference_t<decltype(dst)>>(dlsym(mFn.handle, sym));
            return dst != nullptr;
        };
        const bool ok =
            loadSym(mFn.checkService, "AServiceManager_checkService") &&
            loadSym(mFn.defineClass, "AIBinder_Class_define") &&
            loadSym(mFn.assocClass, "AIBinder_associateClass") &&
            loadSym(mFn.binderNew, "AIBinder_new") &&
            loadSym(mFn.markVintf, "AIBinder_markVintfStability") &&
            loadSym(mFn.getUserData, "AIBinder_getUserData") &&
            loadSym(mFn.decStrong, "AIBinder_decStrong") &&
            loadSym(mFn.isAlive, "AIBinder_isAlive") &&
            loadSym(mFn.prepareTx, "AIBinder_prepareTransaction") &&
            loadSym(mFn.transact, "AIBinder_transact") &&
            loadSym(mFn.getDataPos, "AParcel_getDataPosition") &&
            loadSym(mFn.setDataPos, "AParcel_setDataPosition") &&
            loadSym(mFn.writeInt32, "AParcel_writeInt32") &&
            loadSym(mFn.writeByteArray, "AParcel_writeByteArray") &&
            loadSym(mFn.writeStrongBinder, "AParcel_writeStrongBinder") &&
            loadSym(mFn.readInt32, "AParcel_readInt32") &&
            loadSym(mFn.readInt64, "AParcel_readInt64") &&
            loadSym(mFn.readByteArray, "AParcel_readByteArray") &&
            loadSym(mFn.readStatusHeader, "AParcel_readStatusHeader") &&
            loadSym(mFn.writeStatusHeader, "AParcel_writeStatusHeader") &&
            loadSym(mFn.parcelDelete, "AParcel_delete") &&
            loadSym(mFn.statusIsOk, "AStatus_isOk") &&
            loadSym(mFn.statusNewOk, "AStatus_newOk") &&
            loadSym(mFn.statusDelete, "AStatus_delete");
        mFn.loaded = ok;
        if (!ok) {
            ALOGW("SemSensorClient: missing required libbinder_ndk.so symbols");
        }
        return ok;
    }

    bool ensureConnectedLocked() {
        if (!loadNdkLocked()) return false;
        if (mService && mFn.isAlive(mService) && mListenerRegistered) {
            return true;
        }
        if (mService) {
            mFn.decStrong(mService);
            mService = nullptr;
            mListenerRegistered = false;
        }
        if (!mProxyClass) {
            mProxyClass = mFn.defineClass(
                "vendor.samsung.semsensorservices.ISemSensorServices",
                stubOnCreate, stubOnDestroy, proxyOnTransact);
        }
        if (!mCbClass) {
            mCbClass = mFn.defineClass(
                "vendor.samsung.semsensorservices.ISemSensorServicesCallback",
                stubOnCreate, stubOnDestroy, callbackOnTransact);
        }
        AIBinder* svc = mFn.checkService("vendor.samsung.semsensorservices.ISemSensorServices/default");
        if (!svc) {
            ALOGW("SemSensorClient: ISemSensorServices/default not found");
            return false;
        }
        (void)mFn.assocClass(svc, mProxyClass);
        mService = svc;

        if (!mCbBinder && mCbClass) {
            sActiveClient.store(this, std::memory_order_release);
            mCbBinder = mFn.binderNew(mCbClass, this);
            if (mCbBinder) {
                mFn.markVintf(mCbBinder);
            }
        }
        if (!mCbBinder) return false;

        AParcel* in = nullptr;
        AParcel* out = nullptr;
        if (mFn.prepareTx(mService, &in) != 0) return false;
        mFn.writeStrongBinder(in, mCbBinder);
        const int32_t st = mFn.transact(mService, 5u /*setDataListener*/, &in, &out, 0u);
        bool ok = false;
        if (st == 0 && out) {
            AStatus* status = nullptr;
            if (mFn.readStatusHeader(out, &status) == 0 && status && mFn.statusIsOk(status)) {
                ok = true;
            }
            if (status) mFn.statusDelete(status);
        }
        if (out) mFn.parcelDelete(out);
        mListenerRegistered = ok;
        ALOGI("SemSensorClient: connected & setDataListener -> %s (st=%d)", ok ? "OK" : "FAIL", st);
        return ok;
    }

    static std::atomic<SemSensorClient*> sActiveClient;
    std::mutex mLock;
    NdkFns mFn;
    AIBinder_Class* mProxyClass = nullptr;
    AIBinder_Class* mCbClass = nullptr;
    AIBinder* mService = nullptr;
    AIBinder* mCbBinder = nullptr;
    bool mListenerRegistered = false;
    DataCallback mCb = nullptr;
    void* mCbCtx = nullptr;
};

std::atomic<SemSensorClient*> SemSensorClient::sActiveClient{nullptr};

class DccStubService final : public android::BBinder {
public:
    DccStubService() : mDeathRecipient(new ListenerDeathRecipient(this)) {}

    void addListener(const android::sp<android::IBinder>& cb, int32_t msgId, pid_t callerPid = 0) {
        if (!cb) return;
        bool added = false;
        size_t total = 0;
        {
            std::lock_guard<std::mutex> lock(mListenerLock);
            for (auto& existing : mListeners) {
                if (existing.binder == cb) {
                    if (callerPid > 0) existing.pid = callerPid;
                    if (msgId >= 0) existing.msgId = msgId;
                    return;
                }
            }
            if (mListeners.size() >= kMaxListeners) {
                ALOGW("Listener table full (%zu); dropping oldest listener", mListeners.size());
                if (mListeners.front().binder) {
                    mListeners.front().binder->unlinkToDeath(mDeathRecipient);
                }
                mListeners.erase(mListeners.begin());
            }
            mListeners.push_back(ListenerEntry{cb, callerPid, msgId});
            added = true;
            total = mListeners.size();
        }
        if (added) {
            // linkToDeath returns INVALID_OPERATION on local BBinders (e.g. --self-test); ignore it.
            (void)cb->linkToDeath(mDeathRecipient);
            ALOGI("Registered MCU listener %p (msgId=%d pid=%d total=%zu)",
                  cb.get(), msgId, static_cast<int>(callerPid), total);
        }
    }

    void removeListener(const android::sp<android::IBinder>& cb, const char* reason) {
        if (!cb) return;
        bool removed = false;
        size_t remaining = 0;
        {
            std::lock_guard<std::mutex> lock(mListenerLock);
            for (auto it = mListeners.begin(); it != mListeners.end(); ++it) {
                if (it->binder == cb) {
                    mListeners.erase(it);
                    removed = true;
                    break;
                }
            }
            remaining = mListeners.size();
        }
        if (removed) {
            (void)cb->unlinkToDeath(mDeathRecipient);
            ALOGI("Removed MCU listener %p (%s, remaining=%zu)", cb.get(), reason, remaining);
            bool stoppedSport = false;
            {
                std::lock_guard<std::mutex> lk(mSensorLock);
                const bool isSportOwner = (mSportOwnerBinder && mSportOwnerBinder == cb);
                if (isSportOwner || remaining == 0u) {
                    const char* why = isSportOwner ? "sport_owner_binder_died"
                                                   : (reason ? reason : "no_listeners");
                    stoppedSport = endSportSessionLocked(why);
                }
            }
            if (stoppedSport) {
                wakeSensorLooper();
            }
            if (remaining == 0u) {
                abortActiveForegroundMeasurements(reason ? reason : "no_listeners", false, false);
            }
        }
    }

    bool waitForPendingDispatches(uint32_t timeoutMs) {
        std::unique_lock<std::mutex> lock(mDispatchLock);
        return mDispatchDoneCv.wait_for(
            lock,
            std::chrono::milliseconds(timeoutMs),
            [this]() { return mDispatchQueue.empty() && !mDispatchInFlight; });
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
                        const bool allowNullBytes =
                            mapMcuMsgToOafBridge(msgId, 0u, &ch, &cmd) ||
                            lookupResponse(msgId) != nullptr ||
                            msgId == kMcuMsgOwSwitchReq ||
                            msgId == kMcuMsgOwStatusReq ||
                            msgId == kMcuMsgSysPermissionQuery ||
                            msgId == kMcuMsgDailyStatsReq ||
                            msgId == kMcuMsgHrStatsReq ||
                            msgId == kMcuMsgCombinedStatsReq ||
                            msgId == kMcuMsgAltitudeReq ||
                            msgId == kMcuMsgTempDetailReq ||
                            msgId == kMcuMsgTempStatsReq ||
                            msgId == kMcuMsgDailyOxygenStatsReq ||
                            msgId == kMcuMsgHealthAllSwReq ||
                            msgId == kMcuMsgSleepRestSettingsReq ||
                            msgId == kMcuMsgSleepBreathDetailReq ||
                            msgId == kMcuMsgOsaDataReq ||
                            msgId == kMcuMsgOsaStateReq ||
                            msgId == kMcuMsgOsaActiveQueryReq ||
                            msgId == kMcuMsgBmSwitchReq ||
                            msgId == kMcuMsgBmSwitchSuccessReq ||
                            msgId == kMcuMsgSportTypeListReq ||
                            msgId == kMcuMsgSportTargetReq ||
                            msgId == kMcuMsgSportCoachDataReq ||
                            msgId == kMcuMsgSportCoachStatusReq ||
                            msgId == kMcuMsgSportCoachPlanReq ||
                            msgId == kMcuMsgSportWeeklyPlanReq ||
                            msgId == kMcuMsgSportCourseListReq ||
                            msgId == kMcuMsgSportFatMaxReq;
                        if (allowNullBytes) {
                            // Java callers may pass null byte[] for zero-arg queries -> Parcel.writeByteArray(null) writes -1.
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
                        payloadBytes.resize(static_cast<size_t>(payloadLen));
                        if (data.read(payloadBytes.data(), payloadBytes.size()) != android::OK) {
                            ALOGW("sendInfo: failed to read %d payload bytes (msgId=%d)",
                                  payloadLen, msgId);
                            payloadBytes.clear();
                            payloadValid = false;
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
                        const uint8_t* fwdPtr = payloadBytes.empty() ? nullptr : payloadBytes.data();
                        size_t fwdLen = payloadBytes.size();
                        stripA319DmChannelPrefix(msgId, fwdPtr, fwdLen, &fwdPtr, &fwdLen);
                        (void)forwardDmPayloadToOafBridgeWithRetry(msgId, oafCmd,
                                                                   fwdPtr,
                                                                   fwdLen,
                                                                   oafChan);
                        // After SystemInfo (1038 -> cmd 7) updates phone_linkage_capacity=2 (iOS),
                        // schedule one delayed 3-field MCU 7216 re-sync so HeyDeviceCompanion,
                        // HeyLauncher (mIsPrimaryLinkIOS=true), and HeySystemUI all converge to connected=1.
                        if (msgId == 1038 && mAncsConnected.load(std::memory_order_acquire) &&
                            mRuntimeHelpersEnabled.load(std::memory_order_acquire)) {
                            scheduleAncsIdentityResyncAsync("SystemInfo(1038)", 1200u);
                        }
                    }
                    if (msgId == 3329 /* classId=13, msgId=1: McuSystemSettingsPb.sync_switch_info_t */) {
                        uint64_t swId = 0;
                        uint64_t swState = 0;
                        if (pbFindVarintField(payloadBytes.data(), payloadBytes.size(), 1u, &swId)) {
                            (void)pbFindVarintField(payloadBytes.data(), payloadBytes.size(), 2u, &swState);
                            const uint32_t stVal = (swState != 0u) ? 1u : 0u;
                            if (swId == 5u || swId == 23u) {
                                bool wakeSensors = false;
                                {
                                    std::lock_guard<std::mutex> lk(mSensorLock);
                                    if (swId == 5u) {
                                        mSleepModeActive = (stVal != 0u);
                                        mSensorConfigDirty = true;
                                        wakeSensors = true;
                                    } else if (swId == 23u) {
                                        mDndModeActive = (stVal != 0u);
                                    }
                                }
                                if (wakeSensors) wakeSensorLooper();
                                const int32_t respId = (swId == 5u) ? 3383 /* 13:55 SleepMode */
                                                                    : 3407 /* 13:79 DisturbMode */;
                                const uint32_t cntVal = mSleepSyncCnt.fetch_add(1u, std::memory_order_relaxed) + 1u;
                                std::vector<uint8_t> respBuf;
                                pbAppendUInt32(&respBuf, 1u, stVal, true);  // sync_sleep_mode_t.state
                                pbAppendUInt32(&respBuf, 2u, cntVal, true); // sync_sleep_mode_t.cnt
                                ALOGI("SystemSettings switch loopback: id=%llu state=%u -> respMsgId=%d (cnt=%u sleepMode=%d)",
                                      static_cast<unsigned long long>(swId), stVal, respId, cntVal,
                                      (swId == 5u) ? static_cast<int>(stVal) : -1);
                                scheduleDynamicResponseAsync(msgId, respId, std::move(respBuf), 10u);
                            }
                        }
                    } else if (!handleSensorHubRequest(msgId, payloadBytes,
                                                       android::IPCThreadState::self()->getCallingPid())) {
                        if (const McuAutoResponse* resp = lookupResponse(msgId)) {
                            if (msgId == 7215) {
                                const bool ancsOn = mAncsConnected.load(std::memory_order_acquire);
                                std::vector<uint8_t> buf = buildCurrentAncsProto(ancsOn);
                                scheduleDynamicResponseAsync(msgId, resp->respMsgId, std::move(buf),
                                                             kDefaultResponseDelayMs);
                            } else {
                                if (resp->payload == kHealthEmptyDoneProto) {
                                    static std::atomic<bool> historyWarned{false};
                                    if (!historyWarned.exchange(true)) {
                                        ALOGW("Health history source unavailable; empty completion is not successful data sync");
                                    }
                                }
                                scheduleResponseAsync(msgId, resp->respMsgId, resp->payload, resp->payloadLen,
                                                      kDefaultResponseDelayMs);
                            }
                        }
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
                        addListener(cb, msgId, android::IPCThreadState::self()->getCallingPid());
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

    bool hasSeenAncsEvent() const {
        return mHasSeenAncsEvent.load(std::memory_order_acquire);
    }

    bool isOafLinkConnected() const {
        return mOafLinkConnected.load(std::memory_order_acquire);
    }

    bool hasSeenOafLinkEvent() const {
        return mHasSeenOafLinkEvent.load(std::memory_order_acquire);
    }

    bool isOafLinkRfcomm() const {
        return mOafLinkIsRfcomm.load(std::memory_order_acquire);
    }

    void enableRuntimeHelpers(bool enabled) {
        mRuntimeHelpersEnabled.store(enabled, std::memory_order_release);
    }

    void setOafBridgeSockOverrideForTest(const std::string& sockName) {
        std::lock_guard<std::mutex> lk(mOafTxRetryLock);
        mOafBridgeSockOverride = sockName;
    }

    void setSysPermissionPathForTest(const std::string& path) {
        std::lock_guard<std::mutex> lk(mSysPermLock);
        mSysPermPath = path;
        mSysPermProto.clear();
        mSysPermLoadedFromDisk = false;
    }

    size_t oafTxRetryQueueSize() const {
        std::lock_guard<std::mutex> lk(mOafTxRetryLock);
        return mOafTxRetryQueue.size();
    }

    ssize_t forwardDmPayloadToOafBridgeWithRetry(int32_t msgId, uint8_t cmdId,
                                                 const uint8_t* payload, size_t payloadLen,
                                                 uint8_t channel = kOafBridgeChanDm) {
        std::string sockOverride;
        {
            std::lock_guard<std::mutex> lk(mOafTxRetryLock);
            sockOverride = mOafBridgeSockOverride;
        }
        const char* sockPtr = sockOverride.empty() ? nullptr : sockOverride.c_str();
        const ssize_t rc = forwardDmPayloadToOafBridge(msgId, cmdId, payload, payloadLen,
                                                       sockPtr, channel);
        if (rc < 0 && validOafPayload(payload, payloadLen, kOafDmBridgeMaxPayload)) {
            const int64_t nowMs = monotonicMs();
            std::lock_guard<std::mutex> lk(mOafTxRetryLock);
            while (!mOafTxRetryQueue.empty() &&
                   nowMs > mOafTxRetryQueue.front().enqueuedMs &&
                   (nowMs - mOafTxRetryQueue.front().enqueuedMs) > kOafTxRetryTtlMs) {
                mOafTxRetryQueue.pop_front();
            }
            if (mOafTxRetryQueue.size() >= kMaxOafTxRetryQueue) {
                mOafTxRetryQueue.pop_front();
            }
            OafTxRetryItem item{};
            item.msgId = msgId;
            item.channel = channel;
            item.cmdId = cmdId;
            if (payloadLen > 0u && payload != nullptr) {
                item.payload.assign(payload, payload + payloadLen);
            }
            item.enqueuedMs = nowMs;
            item.attempts = 1u;
            mOafTxRetryQueue.push_back(std::move(item));
            ALOGI("OAF TX retry queue: enqueued msgId=%d ch=%u cmd=%u len=%zu (depth=%zu)",
                  msgId, static_cast<unsigned>(channel), static_cast<unsigned>(cmdId),
                  payloadLen, mOafTxRetryQueue.size());
        }
        return rc;
    }

    size_t flushOafTxRetryQueue() {
        std::lock_guard<std::mutex> flushLk(mOafTxFlushLock);
        std::deque<OafTxRetryItem> batch;
        std::string sockOverride;
        const int64_t nowMs = monotonicMs();
        {
            std::lock_guard<std::mutex> lk(mOafTxRetryLock);
            sockOverride = mOafBridgeSockOverride;
            while (!mOafTxRetryQueue.empty() &&
                   nowMs > mOafTxRetryQueue.front().enqueuedMs &&
                   (nowMs - mOafTxRetryQueue.front().enqueuedMs) > kOafTxRetryTtlMs) {
                mOafTxRetryQueue.pop_front();
            }
            batch.swap(mOafTxRetryQueue);
        }
        if (batch.empty()) return 0u;
        const char* sockPtr = sockOverride.empty() ? nullptr : sockOverride.c_str();
        size_t delivered = 0u;
        std::deque<OafTxRetryItem> remaining;
        bool failedOnce = false;
        for (auto& item : batch) {
            if (failedOnce) {
                remaining.push_back(std::move(item));
                continue;
            }
            const ssize_t rc = forwardDmPayloadToOafBridge(
                item.msgId, item.cmdId,
                item.payload.empty() ? nullptr : item.payload.data(),
                item.payload.size(), sockPtr, item.channel);
            if (rc >= 0) {
                ++delivered;
            } else {
                failedOnce = true;
                if (item.attempts < 5u) {
                    item.attempts++;
                    remaining.push_back(std::move(item));
                }
            }
        }
        if (!remaining.empty()) {
            size_t dropped = 0u;
            {
                std::lock_guard<std::mutex> lk(mOafTxRetryLock);
                while (!remaining.empty()) {
                    if (mOafTxRetryQueue.size() < kMaxOafTxRetryQueue) {
                        mOafTxRetryQueue.push_front(std::move(remaining.back()));
                    } else {
                        ++dropped;
                    }
                    remaining.pop_back();
                }
            }
            if (dropped > 0u) {
                ALOGW("OAF TX retry queue full (%zu): dropped %zu pending frame(s)",
                      kMaxOafTxRetryQueue, dropped);
            }
        }
        if (delivered > 0u) {
            ALOGI("OAF TX retry queue: flushed %zu pending frame(s)", delivered);
        }
        return delivered;
    }

    void persistSysPermission(const std::vector<uint8_t>& proto) {
        if (proto.empty() || proto.size() > kOafInboundMaxPayload) return;
        std::string pathCopy;
        {
            std::lock_guard<std::mutex> lk(mSysPermLock);
            mSysPermProto = proto;
            mSysPermLoadedFromDisk = true;
            pathCopy = mSysPermPath;
        }
        if (pathCopy.empty()) return;
        const std::string tmpPath = pathCopy + ".tmp";
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            ALOGW("persistSysPermission: failed to open %s", tmpPath.c_str());
            return;
        }
        out.write(reinterpret_cast<const char*>(proto.data()),
                  static_cast<std::streamsize>(proto.size()));
        out.flush();
        const bool ok = out.good();
        out.close();
        if (ok) {
            (void)::chmod(tmpPath.c_str(), 0600);
            if (::rename(tmpPath.c_str(), pathCopy.c_str()) != 0) {
                ALOGW("persistSysPermission: rename(%s -> %s) failed errno=%d",
                      tmpPath.c_str(), pathCopy.c_str(), errno);
                (void)::unlink(tmpPath.c_str());
            } else {
                ALOGI("Persisted sys permission state (%zu B) to %s", proto.size(), pathCopy.c_str());
            }
        } else {
            (void)::unlink(tmpPath.c_str());
        }
    }

    std::vector<uint8_t> loadSysPermissionCopy() {
        std::lock_guard<std::mutex> lk(mSysPermLock);
        if (!mSysPermLoadedFromDisk) {
            mSysPermLoadedFromDisk = true;
            if (!mSysPermPath.empty()) {
                std::ifstream in(mSysPermPath, std::ios::binary);
                if (in.is_open()) {
                    std::vector<uint8_t> buf((std::istreambuf_iterator<char>(in)),
                                             std::istreambuf_iterator<char>());
                    if (!buf.empty() && buf.size() <= kOafInboundMaxPayload) {
                        mSysPermProto = std::move(buf);
                        ALOGI("Loaded persisted sys permission state (%zu B) from %s",
                              mSysPermProto.size(), mSysPermPath.c_str());
                    }
                }
            }
        }
        return mSysPermProto;
    }

    std::vector<uint8_t> buildCurrentAncsProto(bool connected) {
        std::string btAddr, bleAddr;
        {
            std::lock_guard<std::mutex> lk(mAncsAddrLock);
            btAddr = mAncsBtAddr;
            bleAddr = mAncsBleAddr;
        }
        return encodeAncsStatusProto(connected, btAddr, bleAddr);
    }

    struct ResolvedIosAddresses {
        std::string ble;
        std::string bt;
        bool writeSecureBle = false;
        bool writeSecureBt = false;
    };

    static ResolvedIosAddresses resolvePrimaryIosAddresses(const std::string& curSecureBle,
                                                           const std::string& curSecureBt,
                                                           const std::string& hintBle,
                                                           const std::string& hintBt,
                                                           const std::string& fallbackGlobalBle,
                                                           const std::string& btConfigIdentity) {
        ResolvedIosAddresses res;
        const std::string cBle = normalizeMacUpper(curSecureBle);
        const std::string cBt = normalizeMacUpper(curSecureBt);
        const std::string hBle = normalizeMacUpper(hintBle);
        const std::string hBt = normalizeMacUpper(hintBt);
        const std::string fBle = normalizeMacUpper(fallbackGlobalBle);
        const std::string cfgId = normalizeMacUpper(btConfigIdentity);

        // Always prefer existing non-empty Settings.Secure primary addresses over incoming
        // rotating BLE RPAs so A.319 HeyDeviceCompanion.saveAncsStatus() TextUtils.equals()
        // continues to match after iPhone RPA rotation.
        res.ble = !cBle.empty() ? cBle : (!hBle.empty() ? hBle : fBle);
        res.bt = !cBt.empty() ? cBt : (!hBt.empty() ? hBt : (!cfgId.empty() ? cfgId : res.ble));
        res.writeSecureBle = cBle.empty() && !res.ble.empty();
        res.writeSecureBt = cBt.empty() && !res.bt.empty();
        return res;
    }

    static bool isGuideStepBlocking(const std::string& stepVal) {
        return stepVal.empty() || (stepVal != "-1" && stepVal != "9" && stepVal != "10");
    }

    // Directly synchronizes BOTH iOS (Settings.Global.ancs_connect) and pre-OOBE/boot-race
    // (Settings.System.link_service_device_connection_state) connection keys when genuine
    // ANCS state changes.
    void syncConnectionStateSettings(bool connected) {
        if (!mRuntimeHelpersEnabled.load(std::memory_order_acquire)) {
            return;
        }
        const std::string val = connected ? "1" : "0";
        (void)writeAndroidSetting("global", "ancs_connect", val);
        (void)writeAndroidSetting("system", "link_service_device_connection_state", val);
    }

    // Synchronizes only Settings.System.link_service_device_connection_state (for OAF link
    // events without touching iOS-only Settings.Global.ancs_connect).
    void syncOafLinkStateSetting(bool connected) {
        if (!mRuntimeHelpersEnabled.load(std::memory_order_acquire)) {
            return;
        }
        (void)writeAndroidSetting("system", "link_service_device_connection_state",
                                  connected ? "1" : "0");
    }

    // Unlocks post-OOBE watch UX:
    //   1. Sets guide_notify_fw_current_step=10 (finished) if currently unset or stuck in
    //      novice-guide blocking steps (0..8, 11) so NaviKeyCtrl allows single-press upper
    //      button (KEYCODE_F1) inside any app to exit back to the watchface.
    //   2. Restores screen_off_timeout from our 120000ms OOBE keep-awake value back to stock
    //      15000ms (preserving any user-chosen timeout).
    //   3. Ensures Settings.Global.camera_assistant_ability=1 so HeyCameraAssistant PreviewActivity
    //      stays on AP instead of calling BmManager.noteStartMcuApplication("camera_assist_app") & finish().
    void ensurePostOobeUxUnlocked(const char* reason) {
        if (!mRuntimeHelpersEnabled.load(std::memory_order_acquire)) {
            return;
        }
        std::string curGuide = readAndroidSetting("global", "guide_notify_fw_current_step");
        if (isGuideStepBlocking(curGuide)) {
            if (writeAndroidSetting("global", "guide_notify_fw_current_step", "10")) {
                ALOGI("Post-OOBE UX (%s): unlocked upper-key home (guide_notify_fw_current_step %s -> 10)",
                      reason, curGuide.empty() ? "<unset>" : curGuide.c_str());
            }
        }
        std::string curTimeout = readAndroidSetting("system", "screen_off_timeout");
        if (curTimeout == "120000") {
            if (writeAndroidSetting("system", "screen_off_timeout", "15000")) {
                ALOGI("Post-OOBE UX (%s): restored screen_off_timeout 120000 -> 15000", reason);
            }
        }
        std::string curCamAbility = readAndroidSetting("global", "camera_assistant_ability");
        if (curCamAbility.empty() || curCamAbility == "0") {
            if (writeAndroidSetting("global", "camera_assistant_ability", "1")) {
                ALOGI("Post-OOBE UX (%s): set camera_assistant_ability=1 (keep HeyCameraAssistant on AP)",
                      reason);
            }
        }
    }

    // Reads live Android Settings keys observed by X3 McuGestureController & SleepModeController
    // (system:input_wrist, system:sleep_mode, global:theater_mode_on) so lift-to-wake hardware
    // gating stays 100% consistent even across reboots or Settings UI changes.
    // Must only be called on background worker threads while display is ON (zero nighttime wakeups).
    void syncGestureAndModeSettings(const char* reason) {
        if (!mRuntimeHelpersEnabled.load(std::memory_order_acquire)) {
            return;
        }
        const std::string wristStr = readAndroidSetting("system", "input_wrist");
        const std::string sleepStr = readAndroidSetting("system", "sleep_mode");
        const std::string theaterStr = readAndroidSetting("global", "theater_mode_on");
        bool changed = false;
        bool liftNow = true;
        bool sleepNow = false;
        bool theaterNow = false;
        {
            std::lock_guard<std::mutex> lk(mSensorLock);
            if (wristStr == "0" || wristStr == "1") {
                const bool v = (wristStr == "1");
                if (v != mLiftWristEnabled) {
                    mLiftWristEnabled = v;
                    changed = true;
                }
            }
            if (sleepStr == "0" || sleepStr == "1") {
                const bool v = (sleepStr == "1");
                if (v != mSleepModeActive) {
                    mSleepModeActive = v;
                    changed = true;
                }
            }
            if (theaterStr == "0" || theaterStr == "1") {
                const bool v = (theaterStr == "1");
                if (v != mTheaterModeActive) {
                    mTheaterModeActive = v;
                    changed = true;
                }
            }
            if (changed) {
                mSensorConfigDirty = true;
            }
            liftNow = mLiftWristEnabled;
            sleepNow = mSleepModeActive;
            theaterNow = mTheaterModeActive;
        }
        if (changed) {
            ALOGI("SensorHubBridge (%s): synced Settings -> input_wrist=%d sleep_mode=%d theater=%d",
                  reason, liftNow ? 1 : 0, sleepNow ? 1 : 0, theaterNow ? 1 : 0);
            wakeSensorLooper();
        }
    }

    // Populates missing A.319 Settings.Secure primary iOS device address keys
    // (multiple_link_primary_address & primary_device_ios_bt_address) ONLY when paired
    // to iOS (phone_linkage_capacity == "2") and with a verified non-RPA BT identity.
    // Must only be called on background worker threads (never on Binder threads).
    void syncPrimaryIosAddressesFromSettings(const std::string& hintBle, const std::string& hintBt) {
        const std::string cap = readAndroidSetting("secure", "phone_linkage_capacity");
        std::string curBle = readAndroidSetting("secure", "multiple_link_primary_address");
        std::string curBt = readAndroidSetting("secure", "primary_device_ios_bt_address");
        std::string fallbackBle = readAndroidSetting("global", "ios_device_mac");
        if (normalizeMacUpper(fallbackBle).empty()) {
            fallbackBle = readAndroidSetting("global", "oobe_mac");
        }
        std::string probeBle = !normalizeMacUpper(curBle).empty() ? normalizeMacUpper(curBle)
                                                                  : normalizeMacUpper(hintBle);
        if (probeBle.empty()) probeBle = normalizeMacUpper(fallbackBle);
        std::string cfgId = !probeBle.empty() ? lookupBtIdentityFromConfig(probeBle) : std::string();

        ResolvedIosAddresses resolved =
            resolvePrimaryIosAddresses(curBle, curBt, hintBle, hintBt, fallbackBle, cfgId);

        if (resolved.writeSecureBle) {
            if (writeAndroidSetting("secure", "multiple_link_primary_address", resolved.ble)) {
                ALOGI("Populated Settings.Secure multiple_link_primary_address=%s", resolved.ble.c_str());
            }
        }
        // Never write Android MAC or rotating BLE RPA into iOS-only primary_device_ios_bt_address.
        const bool hasRealBtIdentity = !normalizeMacUpper(hintBt).empty() || !cfgId.empty();
        if (resolved.writeSecureBt && cap == "2" && hasRealBtIdentity) {
            if (writeAndroidSetting("secure", "primary_device_ios_bt_address", resolved.bt)) {
                ALOGI("Populated Settings.Secure primary_device_ios_bt_address=%s", resolved.bt.c_str());
            }
        }

        if (!resolved.ble.empty() || !resolved.bt.empty()) {
            std::lock_guard<std::mutex> lk(mAncsAddrLock);
            if (!resolved.ble.empty()) mAncsBleAddr = resolved.ble;
            if (!resolved.bt.empty()) mAncsBtAddr = resolved.bt;
            else if (!resolved.ble.empty() && mAncsBtAddr.empty()) mAncsBtAddr = resolved.ble;
        }
    }

    void scheduleAncsIdentityResyncAsync(const char* reason, uint32_t delayMs) {
        android::sp<DccStubService> self(this);
        std::string why(reason ? reason : "resync");
        std::thread([self, why, delayMs]() {
            if (delayMs > 0u) {
                std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
            }
            if (!self->isAncsConnected()) {
                return;
            }
            std::string bleCopy, btCopy;
            {
                std::lock_guard<std::mutex> lk(self->mAncsAddrLock);
                bleCopy = self->mAncsBleAddr;
                btCopy = self->mAncsBtAddr;
            }
            self->syncPrimaryIosAddressesFromSettings(bleCopy, btCopy);
            if (!self->isAncsConnected()) {
                return;
            }
            self->syncConnectionStateSettings(true);
            std::vector<uint8_t> buf = self->buildCurrentAncsProto(true);
            ALOGI("ANCS 7216 identity re-sync (%s): %zu B", why.c_str(), buf.size());
            self->scheduleDynamicResponseAsync(7215, 7216, std::move(buf), 0);
        }).detach();
    }

    // Updates genuine OAF transport link state (BLE 0000aa15 or Classic BT RFCOMM) from
    // libbluetooth_shim (@gw_oww251_dcc_events type=4) WITHOUT fabricating iOS ancs_connect=1,
    // WITHOUT polluting primary_device_ios_bt_address on Android, and WITHOUT broadcasting fake 7216.
    void onOafLinkStateEvent(bool connected,
                             const std::string& bleMac = std::string(),
                             const std::string& btMac = std::string(),
                             bool isRfcomm = false,
                             bool syncSettings = false) {
        const std::string normBle = normalizeMacUpper(bleMac);
        const std::string normBt = normalizeMacUpper(btMac);
        mHasSeenOafLinkEvent.store(true, std::memory_order_release);
        mOafLinkIsRfcomm.store(connected && isRfcomm, std::memory_order_release);
        const bool prev = mOafLinkConnected.exchange(connected, std::memory_order_acq_rel);

        if (syncSettings && mRuntimeHelpersEnabled.load(std::memory_order_acquire)) {
            syncOafLinkStateSetting(connected);
            if (connected) {
                const std::string primaryMac = isRfcomm ? normBt : normBle;
                const bool allowPopulate = isRfcomm ||
                    (readAndroidSetting("secure", "phone_linkage_capacity") != "2");
                if (allowPopulate && !primaryMac.empty()) {
                    const std::string curPrimary =
                        normalizeMacUpper(readAndroidSetting("secure", "multiple_link_primary_address"));
                    if (curPrimary.empty()) {
                        (void)writeAndroidSetting("secure", "multiple_link_primary_address", primaryMac);
                        ALOGI("OAF link populated empty multiple_link_primary_address=%s (rfcomm=%d)",
                              primaryMac.c_str(), isRfcomm ? 1 : 0);
                    }
                }
            }
        }
        ALOGI("OAF link state transition %d -> %d (rfcomm=%d, ble=%s, bt=%s; ancs=%d untouched)",
              prev ? 1 : 0, connected ? 1 : 0, isRfcomm ? 1 : 0,
              normBle.empty() ? "<empty>" : normBle.c_str(),
              normBt.empty() ? "<empty>" : normBt.c_str(),
              mAncsConnected.load(std::memory_order_acquire) ? 1 : 0);
        if (connected) {
            (void)flushOafTxRetryQueue();
        }
    }

    // Updates ANCS state from libbluetooth_shim (@gw_oww251_dcc_events type=1) and broadcasts
    // full 3-field MCU 7216 {status, btAddress, bleAddress} on transitions (or when peer
    // address newly arrives). Dedupes identical state+address notifications.
    void onAncsStateEvent(bool connected,
                          const std::string& bleMac = std::string(),
                          const std::string& btMac = std::string(),
                          bool syncSettings = false) {
        std::string normBle = normalizeMacUpper(bleMac);
        std::string normBt = normalizeMacUpper(btMac);
        if (normBt.empty() && !normBle.empty()) {
            normBt = normBle;
        }
        bool addrChanged = false;
        {
            std::lock_guard<std::mutex> lk(mAncsAddrLock);
            if (!normBle.empty() && mAncsBleAddr != normBle) {
                mAncsBleAddr = normBle;
                addrChanged = true;
            }
            if (!normBt.empty() && mAncsBtAddr != normBt) {
                mAncsBtAddr = normBt;
                addrChanged = true;
            }
        }
        mHasSeenAncsEvent.store(true, std::memory_order_release);
        const bool prev = mAncsConnected.exchange(connected, std::memory_order_acq_rel);
        if (prev == connected && !addrChanged) {
            ALOGI("ANCS state unchanged (%d); skipping duplicate 7216 broadcast",
                  connected ? 1 : 0);
            return;
        }
        if (syncSettings && mRuntimeHelpersEnabled.load(std::memory_order_acquire)) {
            if (connected) {
                syncPrimaryIosAddressesFromSettings(normBle, normBt);
            }
            syncConnectionStateSettings(connected);
        }
        std::vector<uint8_t> buf = buildCurrentAncsProto(connected);
        std::string logBt, logBle;
        {
            std::lock_guard<std::mutex> lk(mAncsAddrLock);
            logBt = mAncsBtAddr;
            logBle = mAncsBleAddr;
        }
        ALOGI("ANCS state transition %d -> %d; broadcasting MCU 7216 (%zu B, bt=%s, ble=%s)",
              prev ? 1 : 0, connected ? 1 : 0, buf.size(),
              logBt.empty() ? "<empty>" : logBt.c_str(),
              logBle.empty() ? "<empty>" : logBle.c_str());
        scheduleDynamicResponseAsync(7215, 7216, std::move(buf), 0);
    }

    static inline bool dayBucketOverlapsRange(uint32_t dayStartSec, uint64_t reqStart, uint64_t reqEnd) {
        if (static_cast<uint64_t>(dayStartSec) + 86400ULL <= reqStart) return false;
        if (reqEnd > 0u && static_cast<uint64_t>(dayStartSec) > reqEnd) return false;
        return true;
    }

    std::vector<uint8_t> encodeTodayHrStatDetailLocked(uint32_t dayTs) const {
        const uint32_t minHr = (mMinHrBpm > 0u) ? mMinHrBpm : mLatestHrBpm;
        // Report only measured resting/min HR; never fabricate unmeasured walkHr or sleepHr.
        return encodeHrStatDetailProto(dayTs, minHr, 0u, 0u);
    }

    // Handles inbound phone -> libbluetooth_shim -> dccservice_stub GWOR requests:
    //   - Channel 0 (DM) cmd 106/100: persist phone app permissions & notify AP via MCU 1113 (4:89)
    //   - Channel 1 (HEALTH): answer MCU-owned health-sync CIDs (10,12,47,53,61,83,85,87,121,123,
    //     198,199,218,219,229) with real SensorHubBridge data over the OAF bridge.
    void handleInboundOafRequest(uint8_t channel, uint8_t cmdId,
                                 const uint8_t* payload, size_t payloadLen) {
        if (channel == kOafBridgeChanDm) {
            if ((cmdId == 106u || cmdId == 100u) && payload != nullptr && payloadLen > 0u) {
                std::vector<uint8_t> perm(payload, payload + payloadLen);
                persistSysPermission(perm);
                ALOGI("GWOR DM permission cmd=%u (%zu B) -> persisted & notifying AP 1113",
                      static_cast<unsigned>(cmdId), payloadLen);
                scheduleDynamicResponseAsync(kMcuMsgSysPermissionQuery,
                                             kMcuMsgSysPermissionNotify,
                                             std::move(perm), 0u);
            }
            return;
        }
        if (channel != kOafBridgeChanHealth) {
            return;
        }

        uint64_t reqStart = 0u;
        uint64_t reqEnd = 0u;
        if (payload != nullptr && payloadLen > 0u) {
            (void)pbFindVarintField(payload, payloadLen, 1u, &reqStart);
            uint64_t rawF2 = 0u;
            if (pbFindVarintField(payload, payloadLen, 2u, &rawF2) && rawF2 >= 1000000000ULL) {
                // Only treat field 2 as Unix endTime when it is a real epoch timestamp;
                // Common$GetDataRequest uses field 2 as maxCount/pageSize (e.g. 128).
                reqEnd = rawF2;
            }
        }

        auto inRange = [&](uint32_t ts) -> bool {
            if (ts < reqStart) return false;
            if (reqEnd > 0u && ts > reqEnd) return false;
            return true;
        };

        std::vector<uint8_t> resp;
        const int64_t nowMs = monotonicMs();
        {
            std::lock_guard<std::mutex> lk(mSensorLock);
            switch (cmdId) {
                case 10u: {  // Daily$ActivityDetailPacket
                    std::vector<StepHistoryItem> items;
                    for (const auto& s : mStepHistory) {
                        if (inRange(s.tsSec)) items.push_back(s);
                    }
                    resp = encodeActivityDetailPacketProto(items);
                    break;
                }
                case 12u: {  // HeartRate$HeartRateDetailPacket (offset in SECONDS!)
                    std::vector<HrHistoryItem> items;
                    for (const auto& h : mHrHistory) {
                        if (inRange(h.tsSec)) items.push_back(h);
                    }
                    resp = encodeHrDetailPacketProto(items);
                    break;
                }
                case 53u: {  // HeartRate$HrStatDetailPacket
                    const uint32_t dayTs = localDayStartSec();
                    if (mLatestHrBpm > 0u && dayBucketOverlapsRange(dayTs, reqStart, reqEnd)) {
                        resp = encodeTodayHrStatDetailLocked(dayTs);
                    } else {
                        pbAppendUInt32(&resp, 1u, 0u, true);
                    }
                    break;
                }
                case 85u:   // SpO2$SpO2DetailPacket (type 0: manual/all-day)
                case 87u: { // SpO2$SpO2DetailPacket (type 1: sleep/auto)
                    std::vector<Spo2HistoryItem> items;
                    for (const auto& s : mSpo2History) {
                        if (inRange(s.tsSec)) items.push_back(s);
                    }
                    resp = encodeSpo2DetailPacketProto(items, cmdId == 87u ? 1u : 0u);
                    break;
                }
                case 123u: {  // Temperature$TemperatureStatsPacket
                    std::vector<SkinTempRecordItem> items;
                    for (const auto& r : mSkinTempRecords) {
                        if (inRange(r.tsSec)) items.push_back(r);
                    }
                    resp = encodeTemperatureStatsPacketProto(items);
                    break;
                }
                case 198u: {  // Stress$HrvDetailPacket
                    std::vector<HrvHistoryItem> items;
                    for (const auto& h : mHrvHistory) {
                        if (inRange(h.tsSec)) items.push_back(h);
                    }
                    resp = encodeHrvDetailPacketProto(items);
                    break;
                }
                case 199u: {  // Stress$HrvStatsData
                    if (mLatestStressScore > 0u && mLatestStressTs > 0u && inRange(mLatestStressTs)) {
                        resp = encodeHrvStatsDataProto(
                            mLatestStressScore,
                            stressScoreToOppoLevel(mLatestStressScore),
                            mLatestStressTs);
                    } else {
                        pbAppendUInt32(&resp, 1u, 0u, true);
                    }
                    break;
                }
                case 218u: {  // Daily$ActivityStatsPacket (Four Rings)
                    const uint32_t dayTs = localDayStartSec();
                    if ((mDailySteps > 0u || mDailySportCalories > 0u || mDailyWorkoutSec > 0u ||
                         mActiveHoursMask != 0u) && dayBucketOverlapsRange(dayTs, reqStart, reqEnd)) {
                        resp = encodeActivityStatsPacketProto(dayTs, buildFourRingsSummaryLocked(nowMs));
                    } else {
                        pbAppendUInt32(&resp, 1u, 0u, true);
                    }
                    break;
                }
                case 229u: {  // Health sync timestamp summary
                    const uint32_t dailyTs = !mStepHistory.empty()
                        ? mStepHistory.back().tsSec
                        : (mDailySteps > 0u ? wallClockSec() : 0u);
                    const uint32_t hrTs = (mLatestHrTs > 0u)
                        ? mLatestHrTs
                        : (!mHrHistory.empty() ? mHrHistory.back().tsSec : 0u);
                    const uint32_t spo2Ts = (mLatestSpo2Ts > 0u)
                        ? mLatestSpo2Ts
                        : (!mSpo2History.empty() ? mSpo2History.back().tsSec : 0u);
                    uint32_t tempTs = 0u;
                    for (const auto& r : mSkinTempRecords) {
                        if (r.tsSec > tempTs) tempTs = r.tsSec;
                    }
                    const uint32_t hrvTs = (mLatestStressTs > 0u)
                        ? mLatestStressTs
                        : (!mHrvHistory.empty() ? mHrvHistory.back().tsSec : 0u);
                    resp = encodeHealthSyncTimestampsProto(dailyTs, hrTs, spo2Ts, tempTs, hrvTs);
                    break;
                }
                case 47u:
                case 61u:
                case 83u:
                case 121u:
                case 219u:
                default:
                    // Honest empty packet (hasMore=false) so phone sync advances without stalling.
                    pbAppendUInt32(&resp, 1u, 0u, true);
                    break;
            }
        }
        ALOGI("GWOR health sync cid=%u (start=%llu, end=%llu) -> replying %zu B over wear:health",
              static_cast<unsigned>(cmdId),
              static_cast<unsigned long long>(reqStart),
              static_cast<unsigned long long>(reqEnd),
              resp.size());
        (void)forwardDmPayloadToOafBridgeWithRetry(0, cmdId,
                                                   resp.empty() ? nullptr : resp.data(),
                                                   resp.size(),
                                                   kOafBridgeChanHealth);
    }

    // ========================================================================
    // SensorHubBridge: real SM-L705F CHUB hardware sensors -> OPPO MCU protocol
    // ========================================================================

    struct MeasurementTeardownNotifications {
        bool emitHrOffWrist = false;
        bool emitSpo2Failed = false;
        int32_t spo2AltM = 0;
        bool emitHrvStop = false;
        uint32_t hrvMode = 0u;
        bool hrvHadResult = false;
        uint32_t hrvStress = 0u;
        uint32_t hrvLevel = 0u;
        bool anyStopped = false;
    };

    MeasurementTeardownNotifications stopForegroundMeasurementsLocked(
            int64_t nowMs, const char* reason, bool keepActiveSportHr, bool emitUiCloseEvents) {
        MeasurementTeardownNotifications out{};
        if (mHrMeasureActive && !(keepActiveSportHr && mSportActive && !mSportPaused)) {
            mHrMeasureActive = false;
            mHrMeasureDeadlineMs = 0;
            out.emitHrOffWrist = emitUiCloseEvents;
            out.anyStopped = true;
        }
        if (mHrOneShotPending) {
            mHrOneShotPending = false;
            mHrOneShotDeadlineMs = 0;
            out.anyStopped = true;
        }
        if (mSpo2MeasureActive) {
            mSpo2MeasureActive = false;
            mSpo2DeferredForAfe = false;
            mSpo2MeasureDeadlineMs = 0;
            if (emitUiCloseEvents && !mSpo2GotResult) {
                out.emitSpo2Failed = true;
                out.spo2AltM = mHasBaro ? mCurAlt.altitudeM : 0;
            }
            out.anyStopped = true;
        }
        if (mSpo2PostEcgRefreshPending || mSpo2PostEcgRefreshActive) {
            mSpo2PostEcgRefreshPending = false;
            mSpo2PostEcgRefreshDeadlineMs = 0;
            mSpo2PostEcgRefreshActive = false;
            mSpo2PostEcgRefreshActiveDeadlineMs = 0;
            out.anyStopped = true;
        }
        if (mHrvMeasureActive) {
            mHrvMeasureActive = false;
            mHrvMeasureDeadlineMs = 0;
            if (emitUiCloseEvents) {
                out.emitHrvStop = true;
                out.hrvMode = mHrvMeasureMode;
                out.hrvHadResult = mHrvGotResult;
                out.hrvStress = mLatestStressScore;
                out.hrvLevel = stressScoreToOppoLevel(out.hrvStress);
            }
            out.anyStopped = true;
        }
        if (mAssessmentLeadWatchActive) {
            mAssessmentLeadWatchActive = false;
            mAssessmentLeadWatchDeadlineMs = 0;
            out.anyStopped = true;
        }
        if (mTempOneShotPending) {
            mTempOneShotPending = false;
            mTempDeadlineMs = 0;
            out.anyStopped = true;
        }
        if (mBaroDeadlineMs > 0 || mBaroBootProbePending) {
            mBaroBootProbePending = false;
            mBaroReplyPending = false;
            mBaroDeadlineMs = 0;
            out.anyStopped = true;
        }
        if (mSportPreWarmDeadlineMs > 0) {
            mSportPreWarmDeadlineMs = 0;
            out.anyStopped = true;
        }
        if (out.anyStopped) {
            mSensorConfigDirty = true;
            ALOGI("SensorHubBridge: stopped active foreground sensor probes (reason=%s, keepSportHr=%d)",
                  reason ? reason : "unknown", keepActiveSportHr ? 1 : 0);
        }
        (void)nowMs;
        return out;
    }

    void dispatchMeasurementTeardown(const MeasurementTeardownNotifications& td, uint32_t nowSec) {
        if (td.emitHrOffWrist) {
            scheduleDynamicResponseAsync(kMcuMsgHrSwitchReq, kMcuMsgHrRealtimeResp,
                                         encodeHeartRateRealtimeProto(0u, 0u, 2u /*OFF-WRIST*/), 0);
        }
        if (td.emitSpo2Failed) {
            scheduleDynamicResponseAsync(kMcuMsgSpo2MeasureReq, kMcuMsgSpo2MeasureResp,
                                         encodeSpo2MeasureRespProto(td.spo2AltM, 0u, 0u, 4u /*STOP/FAILED*/), 0);
        }
        if (td.emitHrvStop) {
            scheduleDynamicResponseAsync(
                kMcuMsgHrvMeasureCloseReq, kMcuMsgHrvMeasureStopResp,
                encodeHrvMeasureStopRespProto(td.hrvMode, td.hrvHadResult ? 0u : 1u,
                                              td.hrvHadResult ? td.hrvStress : 0u,
                                              td.hrvHadResult ? td.hrvLevel : 0u,
                                              nowSec),
                0);
        }
    }

    void abortActiveForegroundMeasurements(const char* reason, bool keepActiveSportHr, bool emitUiCloseEvents) {
        const int64_t nowMs = monotonicMs();
        const uint32_t nowSec = wallClockSec();
        MeasurementTeardownNotifications td;
        {
            std::lock_guard<std::mutex> lk(mSensorLock);
            td = stopForegroundMeasurementsLocked(nowMs, reason, keepActiveSportHr, emitUiCloseEvents);
        }
        if (td.anyStopped) {
            wakeSensorLooper();
            dispatchMeasurementTeardown(td, nowSec);
        }
    }

    static constexpr int64_t kSportMaxTotalDurationMs = 12LL * 3600LL * 1000LL;   // 12h safety cap
    static constexpr int64_t kSportMaxPausedDurationMs = 2LL * 3600LL * 1000LL;   // 2h abandoned pause cap
    static constexpr int64_t kSportMaxOffWristDurationMs = 30LL * 60LL * 1000LL;  // 30m abandoned off-wrist cap
    static constexpr int64_t kSportOwnerCheckIntervalMs = 10000LL;                // 10s owner PID check while active

    void pauseSportActiveClockLocked(int64_t nowMs) {
        if (mSportStartMs > 0 && nowMs > mSportStartMs) {
            mSportAccumActiveMs = std::min<int64_t>(
                86400000LL, mSportAccumActiveMs + (nowMs - mSportStartMs));
        }
        mSportStartMs = 0;
    }

    android::sp<android::IBinder> lookupSportOwnerBinder(pid_t callerPid) {
        std::lock_guard<std::mutex> lock(mListenerLock);
        android::sp<android::IBinder> bySportMsg;
        for (auto it = mListeners.rbegin(); it != mListeners.rend(); ++it) {
            if (!it->binder) continue;
            if (callerPid > 0 && it->pid == callerPid) {
                return it->binder;
            }
            if (!bySportMsg && (it->msgId == kMcuMsgSportBeginReq ||
                                it->msgId == kMcuMsgStartSportResp ||
                                it->msgId == kMcuMsgSportStopResp ||
                                it->msgId == kMcuMsgSportSensorData)) {
                bySportMsg = it->binder;
            }
        }
        return bySportMsg;
    }

    bool endSportSessionLocked(const char* reason) {
        if (!mSportActive && mSportPreWarmDeadlineMs == 0) {
            return false;
        }
        const uint32_t oldType = mSportCurrentType;
        const pid_t oldPid = mSportOwnerPid;
        const uint64_t oldSid = mSportSessionId;
        mSportActive = false;
        mSportPaused = false;
        mSportOffWristPaused = false;
        mSportPausedSinceMs = 0;
        mSportOffWristSinceMs = 0;
        mSportStartMs = 0;
        mSportAccumActiveMs = 0;
        mSportPreWarmDeadlineMs = 0;
        mSportOwnerPid = 0;
        mSportOwnerBinder.clear();
        mSportSessionId = 0u;
        mLastSportOwnerCheckMs = 0;
        mSensorConfigDirty = true;
        ALOGW("SensorHubBridge: ended workout session (type=%u sid=%llu ownerPid=%d reason=%s)",
              oldType, static_cast<unsigned long long>(oldSid),
              static_cast<int>(oldPid), reason ? reason : "unknown");
        return true;
    }

    // Validates an active workout session against client crash (PID exit) and abandoned-session caps.
    // ownerAliveOverride: -1 = query OS via kill(pid, 0), 0 = dead (unit test), 1 = alive (unit test).
    bool validateSportSessionLocked(int64_t nowMs, int ownerAliveOverride = -1) {
        if (!mSportActive) return false;
        if (mSportOwnerPid > 0) {
            bool needCheck = (ownerAliveOverride >= 0) ||
                             (mLastSportOwnerCheckMs == 0) ||
                             ((nowMs - mLastSportOwnerCheckMs) >= kSportOwnerCheckIntervalMs);
            if (needCheck) {
                mLastSportOwnerCheckMs = nowMs;
                bool alive = true;
                if (ownerAliveOverride >= 0) {
                    alive = (ownerAliveOverride != 0);
                } else {
                    alive = (kill(mSportOwnerPid, 0) == 0 || errno == EPERM);
                }
                if (!alive) {
                    return endSportSessionLocked("owner_pid_exited");
                }
            }
        }
        if (mSportOffWristPaused && mSportOffWristSinceMs > 0 &&
            (nowMs - mSportOffWristSinceMs) >= kSportMaxOffWristDurationMs) {
            return endSportSessionLocked("off_wrist_timeout");
        }
        if (mSportPaused && mSportPausedSinceMs > 0 &&
            (nowMs - mSportPausedSinceMs) >= kSportMaxPausedDurationMs) {
            return endSportSessionLocked("paused_timeout");
        }
        const int64_t curActiveMs = mSportAccumActiveMs +
            ((!mSportPaused && !mSportOffWristPaused && mSportStartMs > 0 && nowMs > mSportStartMs)
                 ? (nowMs - mSportStartMs) : 0LL);
        if (curActiveMs >= kSportMaxTotalDurationMs) {
            return endSportSessionLocked("max_duration_cap");
        }
        return false;
    }

    void applyConfirmedOffbodyState(uint32_t newState, int64_t nowMs, uint32_t nowSec, const char* tag) {
        bool changed = false;
        bool sportHrToggled = false;
        MeasurementTeardownNotifications td;
        {
            std::lock_guard<std::mutex> lk(mSensorLock);
            mOffbodyPendingZeroDeadlineMs = 0;
            if (newState == 0u) {
                // The cached state may already be OFF while a fresh READY
                // packet has refreshed the foreground UI. Revoke that hint too.
                if (mSpo2MeasureActive && mSpo2UiRefreshed) changed = true;
                mLastOffbodyOffMs = nowMs;
                mOnWristSinceMs = 0;
                // Cancel any background probes AND advance their last-run timestamps so re-placing
                // a hand/wrist never fires a multi-sensor optical cascade.
                mBgHrProbeActive = false;
                mBgTempProbeActive = false;
                mBgStressProbeActive = false;
                mBgSpo2ProbeActive = false;
                mBgHrProbeDeadlineMs = 0;
                mBgTempProbeDeadlineMs = 0;
                mBgStressProbeDeadlineMs = 0;
                mBgSpo2ProbeDeadlineMs = 0;
                mLastBgHrMs = nowMs;
                mLastBgTempMs = nowMs;
                mLastBgStressMs = nowMs;
                mLastBgSpo2Ms = nowMs;
                mLastBgOpticalDoneMs = nowMs;
                // Immediately power down any active foreground optical/temp/ECG-lead measurements on confirmed OFF-WRIST.
                td = stopForegroundMeasurementsLocked(nowMs, "confirmed_off_wrist",
                                                      /*keepActiveSportHr=*/false,
                                                      /*emitUiCloseEvents=*/true);
                // Pause workout HR hardware on confirmed OFF-WRIST while keeping the workout session
                // recoverable as soon as the user wears the watch again.
                if (mSportActive && !mSportOffWristPaused) {
                    pauseSportActiveClockLocked(nowMs);
                    mSportOffWristPaused = true;
                    mSportOffWristSinceMs = nowMs;
                    mSensorConfigDirty = true;
                    sportHrToggled = true;
                    ALOGI("SensorHubBridge: Workout HR paused (confirmed OFF-WRIST); will auto-resume ON-WRIST");
                }
            } else if (newState == 1u) {
                if (mSportActive && mSportOffWristPaused) {
                    mSportOffWristPaused = false;
                    mSportOffWristSinceMs = 0;
                    if (!mSportPaused && mSportStartMs == 0) {
                        mSportStartMs = nowMs;
                    }
                    mLastSportSensorPushMs = nowMs;
                    mSensorConfigDirty = true;
                    sportHrToggled = true;
                    ALOGI("SensorHubBridge: Workout HR auto-resumed (confirmed ON-WRIST)");
                }
            }
            if (!mHasOffbody || mOnWristState != newState) {
                mHasOffbody = true;
                mOnWristState = newState;
                if (newState == 1u) {
                    mOnWristSinceMs = nowMs;
                }
                mSensorConfigDirty = true;
                changed = true;
            }
        }
        if (changed || sportHrToggled || td.anyStopped) {
            wakeSensorLooper();
        }
        if (changed) {
            ALOGI("SensorHubBridge: Offbody -> %s (%s, status=%u); pushing MCU %d",
                  newState ? "ON-WRIST" : "OFF-WRIST", tag ? tag : "direct", newState, kMcuMsgOwStatusResp);
            scheduleDynamicResponseAsync(kMcuMsgOwStatusReq, kMcuMsgOwStatusResp,
                                         encodeSimpleStatusProto(newState), 0);
        }
        dispatchMeasurementTeardown(td, nowSec);
    }

    // Processes an incoming hardware sensor reading (also callable directly by --self-test).
    void onHardwareSensorSample(int32_t sensorType, float v0, int32_t accuracy,
                                uint64_t stepCounterVal = 0u, bool allowPowerWake = true) {
        const int64_t nowMs = monotonicMs();
        const uint32_t nowSec = wallClockSec();

        switch (sensorType) {
            case kSensorTypeLowLatencyOffbody: {
                const uint32_t newState = (v0 >= 0.5f) ? 1u : 0u;  // 1=ON-WRIST, 0=OFF-WRIST
                if (newState == 0u && mRuntimeHelpersEnabled.load(std::memory_order_acquire)) {
                    // Samsung CHUB Offbody sensor emits a <1ms transient 0->1 glitch on activation.
                    // Debounce OFF-WRIST inline via sensorHubWorkerLoop poll() deadline (zero thread spawns!).
                    bool armTimer = false;
                    {
                        std::lock_guard<std::mutex> lk(mSensorLock);
                        if (!mHasOffbody || mOnWristState != 0u || mSpo2MeasureActive) {
                            if (mOffbodyPendingZeroDeadlineMs == 0) {
                                mOffbodyPendingZeroDeadlineMs = nowMs + kOffbodyZeroDebounceMs;
                                armTimer = true;
                            }
                        }
                    }
                    if (armTimer) {
                        wakeSensorLooper();
                    }
                    break;
                }
                applyConfirmedOffbodyState(newState, nowMs, nowSec, "direct");
                break;
            }
            case kSensorTypeWristTiltGesture: {
                bool shouldWake = false;
                bool blockedByMode = false;
                bool liftOn = false, sleepOn = false, theaterOn = false;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    liftOn = mLiftWristEnabled;
                    sleepOn = mSleepModeActive;
                    theaterOn = mTheaterModeActive;
                    if (isLiftWristAllowedLocked()) {
                        if (nowMs - mLastLiftWakeMs >= kGestureDebounceMs) {
                            mLastLiftWakeMs = nowMs;
                            shouldWake = true;
                        }
                    } else if (nowMs - mLastLiftBlockedLogMs >= 5000LL) {
                        mLastLiftBlockedLogMs = nowMs;
                        blockedByMode = true;
                    }
                }
                if (blockedByMode) {
                    ALOGI("SensorHubBridge: suppressed wrist_tilt_gesture (lift=%d sleepMode=%d theater=%d)",
                          liftOn ? 1 : 0, sleepOn ? 1 : 0, theaterOn ? 1 : 0);
                }
                if (shouldWake) {
                    ALOGI("SensorHubBridge: wrist_tilt_gesture -> LIFT_WRIST");
                    if (allowPowerWake) {
                        wakeDisplayIfSleeping();
                    }
                    scheduleDynamicResponseAsync(kMcuMsgLiftWristUpdate, kMcuMsgLiftWristUpdate,
                                                 encodeSimpleStatusProto(1u), 0);
                }
                break;
            }
            case kSensorTypeSamsungWristDown: {
                bool shouldDrop = false;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    if (isLiftWristAllowedLocked() && (nowMs - mLastDropWristMs >= kGestureDebounceMs)) {
                        mLastDropWristMs = nowMs;
                        shouldDrop = true;
                    }
                }
                if (shouldDrop) {
                    ALOGI("SensorHubBridge: wrist_down -> HANG_WRIST (MCU %d status=0)",
                          kMcuMsgLiftWristUpdate);
                    scheduleDynamicResponseAsync(kMcuMsgLiftWristUpdate, kMcuMsgLiftWristUpdate,
                                                 encodeSimpleStatusProto(0u), 0);
                }
                break;
            }
            case kSensorTypeHeartRate: {
                const int32_t bpmInt = static_cast<int32_t>(std::lround(static_cast<double>(v0)));
                const bool noContact = (accuracy == ASENSOR_STATUS_NO_CONTACT);
                const bool validBpm = (!noContact && bpmInt >= 30 && bpmInt <= 240);
                bool pushRealtime = false;
                bool pushStats = false;
                bool pushOnWristRecovery = false;
                bool pushSportSensor = false;
                bool shouldSave = false;
                bool stopBgHr = false;
                uint32_t rtHr = 0u, rtAcc = 0u, rtState = 3u;
                uint32_t sportHr = 0u, sportCal = 0u;
                std::vector<uint8_t> statsProto;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    if (validBpm) {
                        const uint32_t ubpm = static_cast<uint32_t>(bpmInt);
                        // Only recover on-wrist state from HR lock during an explicit foreground user
                        // HR/Sport session (and never override confirmed off-wrist sport pause).
                        if ((mHrMeasureActive || (mSportActive && !mSportPaused && !mSportOffWristPaused)) &&
                            (!mHasOffbody || mOnWristState != 1u)) {
                            mHasOffbody = true;
                            mOnWristState = 1u;
                            mOnWristSinceMs = nowMs;
                            pushOnWristRecovery = true;
                        }
                        mLatestHrBpm = ubpm;
                        mLatestHrTs = nowSec;
                        mLatestHrMonoMs = nowMs;
                        if (mMinHrBpm == 0u || ubpm < mMinHrBpm) {
                            mMinHrBpm = ubpm;
                            mMinHrTs = nowSec;
                        }
                        if (ubpm > mMaxHrBpm) {
                            mMaxHrBpm = ubpm;
                            mMaxHrTs = nowSec;
                        }
                        rtHr = ubpm;
                        rtAcc = (accuracy > 0) ? static_cast<uint32_t>(accuracy) : 3u;
                        rtState = 0u;  // 0 = normal valid HR (MeasureViewModel checks 40..220)
                        if (nowSec > 1000000000u &&
                            (mHrHistory.empty() || nowSec >= mHrHistory.back().tsSec + 60u)) {
                            if (mHrHistory.size() >= kMaxHealthHistory) mHrHistory.pop_front();
                            mHrHistory.push_back(HrHistoryItem{nowSec, ubpm, rtAcc});
                            shouldSave = true;
                        }
                        if (mBgHrProbeActive) {
                            mBgHrProbeActive = false;
                            mBgHrProbeDeadlineMs = 0;
                            mLastBgHrMs = nowMs;
                            mLastBgOpticalDoneMs = nowMs;
                            mSensorConfigDirty = true;
                            stopBgHr = true;
                            pushStats = true;
                            shouldSave = true;
                            statsProto = encodeHrStatsProto(mLatestHrBpm, mLatestHrTs,
                                                            mMinHrBpm, mMinHrTs,
                                                            mMaxHrBpm, mMaxHrTs);
                        }
                        if (mHrOneShotPending) {
                            mHrOneShotPending = false;
                            mHrOneShotDeadlineMs = 0;
                            mSensorConfigDirty = true;
                            pushStats = true;
                            shouldSave = true;
                            statsProto = encodeHrStatsProto(mLatestHrBpm, mLatestHrTs,
                                                            mMinHrBpm, mMinHrTs,
                                                            mMaxHrBpm, mMaxHrTs);
                        }
                        if (mSportActive && !mSportPaused && !mSportOffWristPaused &&
                            (nowMs - mLastSportSensorPushMs >= 1000LL)) {
                            const int64_t dtMs = (mLastSportSensorPushMs > 0)
                                ? std::min<int64_t>(nowMs - mLastSportSensorPushMs, 10000LL)
                                : 1000LL;
                            mLastSportSensorPushMs = nowMs;
                            // Estimate incremental active kcal from real HR above resting baseline (65 bpm)
                            const double kcalPerMin = std::max(1.5, (static_cast<double>(ubpm) - 55.0) * 0.11);
                            mSportCaloriesAccum += kcalPerMin * (static_cast<double>(dtMs) / 60000.0);
                            sportHr = ubpm;
                            sportCal = static_cast<uint32_t>(std::lround(mSportCaloriesAccum));
                            pushSportSensor = true;
                        }
                    } else if (noContact) {
                        rtHr = 0u;
                        rtAcc = 0u;
                        // Verified in A.319 HeyHeartRate MeasureViewModel:
                        //   3 = measuring/acquiring (keepScreen=true), 2 = OFF-WRIST ("请佩戴手表测量")!
                        // Samsung's PPG green-LED sensor emits transient NO_CONTACT for 6..10s during cold-start
                        // optical AGC lock (and mOnWristState may be stale-0 before re-priming sOffbody completes).
                        // Use 12s optical warmup unless sOffbody freshly confirmed OFF-WRIST after measurement start.
                        const bool freshOffWrist =
                            (mOnWristState == 0u && mHrMeasureStartMs > 0 && mLastOffbodyOffMs >= mHrMeasureStartMs);
                        const int64_t warmupWindowMs = freshOffWrist ? kHrFreshOffbodyGraceMs : kHrOpticalWarmupMs;
                        const bool inWarmup =
                            (mHrMeasureStartMs > 0 && (nowMs - mHrMeasureStartMs) < warmupWindowMs);
                        rtState = inWarmup ? 3u : 2u;
                    } else {
                        rtHr = 0u;
                        rtAcc = 0u;
                        rtState = 3u;  // 3 = measuring / acquiring
                    }
                    if (mHrMeasureActive) {
                        pushRealtime = true;
                    }
                    if (shouldSave && mHealthPersistenceEnabled &&
                        (mLastHealthSaveMs == 0 || (nowMs - mLastHealthSaveMs) >= kHealthStateSaveMinIntervalMs)) {
                        saveHealthStateLocked(nowMs);
                    }
                }
                if (stopBgHr) {
                    ALOGI("SensorHubBridge: background HR sample=%u bpm recorded; disabling HR sensor", rtHr);
                    wakeSensorLooper();
                }
                if (pushOnWristRecovery) {
                    scheduleDynamicResponseAsync(kMcuMsgOwStatusReq, kMcuMsgOwStatusResp,
                                                 encodeSimpleStatusProto(1u), 0);
                }
                if (pushRealtime) {
                    scheduleDynamicResponseAsync(kMcuMsgHrSwitchReq, kMcuMsgHrRealtimeResp,
                                                 encodeHeartRateRealtimeProto(rtHr, rtAcc, rtState), 0);
                }
                if (pushSportSensor) {
                    std::vector<uint8_t> sp;
                    pbAppendUInt64(&sp, 1u, static_cast<uint64_t>(nowSec) * 1000ULL, true); // timestamp_
                    pbAppendUInt32(&sp, 2u, sportHr, true);                                 // heartRate_
                    pbAppendUInt32(&sp, 3u, sportCal, true);                                // calories_
                    scheduleDynamicResponseAsync(kMcuMsgSportBeginReq, kMcuMsgSportSensorData,
                                                 std::move(sp), 0);
                }
                if (pushStats) {
                    wakeSensorLooper();
                    scheduleDynamicResponseAsync(kMcuMsgHrStatsReq, kMcuMsgHrStatsResp,
                                                 std::move(statsProto), 0);
                }
                break;
            }
            case kSensorTypePressure: {
                if (!(v0 >= 300.0f && v0 <= 1100.0f)) {
                    break;
                }
                const int32_t pHpa = clampPressureHpa(v0);
                const int32_t altM = pressureHpaToAltitudeM(v0);
                bool shouldPush = false;
                bool sendQueryReply = false;
                std::vector<uint8_t> altProto;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    AltitudeSample s{altM, pHpa, nowSec, static_cast<uint32_t>(mAltitudeHistory.size())};
                    if (!mHasBaro) {
                        mHasBaro = true;
                        mBaroStartTimeSec = nowSec;
                        mCurAlt = mMaxAlt = mMinAlt = mMaxPres = mMinPres = s;
                        mAltitudeHistory.push_back(s);
                        shouldPush = true;
                        sendQueryReply = mBaroReplyPending;
                        if (mBaroBootProbePending) {
                            mBaroBootProbePending = false;
                            if (!mBaroReplyPending) {
                                mBaroDeadlineMs = 0;
                            }
                            mSensorConfigDirty = true;
                        }
                    } else {
                        const bool changed = (pHpa != mCurAlt.pressureHpa || altM != mCurAlt.altitudeM);
                        mCurAlt = s;
                        if (altM >= mMaxAlt.altitudeM) mMaxAlt = s;
                        if (altM <= mMinAlt.altitudeM) mMinAlt = s;
                        if (pHpa >= mMaxPres.pressureHpa) mMaxPres = s;
                        if (pHpa <= mMinPres.pressureHpa) mMinPres = s;
                        if (mAltitudeHistory.empty() ||
                            (nowSec >= mAltitudeHistory.back().timestampSec + 300u) ||
                            (mAltitudeHistory.size() < 4u && changed)) {
                            s.pointId = static_cast<uint32_t>(mAltitudeHistory.size());
                            mAltitudeHistory.push_back(s);
                            if (mAltitudeHistory.size() > kMaxAltitudeHistory) {
                                mAltitudeHistory.pop_front();
                            }
                        }
                        if ((changed || mBaroReplyPending) &&
                            (nowMs - mLastBaroPushMs >= kBaroPushMinIntervalMs || mBaroReplyPending)) {
                            shouldPush = true;
                            sendQueryReply = mBaroReplyPending;
                        }
                    }
                    mLastBaroSampleMonoMs = nowMs;
                    if (shouldPush) {
                        mLastBaroPushMs = nowMs;
                        if (mBaroReplyPending || mBaroBootProbePending) {
                            mBaroReplyPending = false;
                            mBaroBootProbePending = false;
                            mBaroDeadlineMs = 0;
                            mSensorConfigDirty = true;
                        }
                        altProto = encodeAltitudePressureProto(mCurAlt, mMaxAlt, mMinAlt,
                                                               mMaxPres, mMinPres,
                                                               mBaroStartTimeSec, mAltitudeHistory);
                    }
                }
                if (shouldPush) {
                    wakeSensorLooper();
                    if (sendQueryReply) {
                        scheduleDynamicResponseAsync(kMcuMsgAltitudeReq, kMcuMsgAltitudeResp,
                                                     altProto, 0);
                    }
                    scheduleDynamicResponseAsync(kMcuMsgAltitudeReq, kMcuMsgAltitudePush,
                                                 std::move(altProto), 0);
                }
                break;
            }
            case kSensorTypeStepCounter: {
                const uint64_t totalSteps = (stepCounterVal > 0u)
                    ? stepCounterVal
                    : ((v0 >= 0.0f) ? static_cast<uint64_t>(v0) : 0u);
                const int32_t today = localCalendarDay();
                bool shouldPush = false;
                std::vector<uint8_t> dailyProto;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    bool dayRolledOver = false;
                    const bool validRollover = (mStepBaseDay != 0 && mStepBaseDay != today &&
                                                (today >= 2024000 || mStepBaseDay < 2024000));
                    if (validRollover) {
                        // Local midnight rollover: reset daily counters cleanly while preserving history rings.
                        mStepBaseDay = today;
                        mStepDayOffset = 0u;
                        mStepBaseCount = totalSteps;
                        mHasStepBase = true;
                        mDailySteps = 0u;
                        mActiveHoursMask = 0u;
                        mDailyWorkoutSec = 0u;
                        mDailySportCalories = 0u;
                        mMinHrBpm = 0u;
                        mMaxHrBpm = 0u;
                        mMinSpo2Pct = 0u;
                        mMaxSpo2Pct = 0u;
                        dayRolledOver = true;
                    } else if (!mHasStepBase) {
                        // First CHUB sample after boot: preserve restored mStepDayOffset for the same day.
                        if (today >= 2024000 || mStepBaseDay == 0) {
                            mStepBaseDay = today;
                        }
                        mStepBaseCount = totalSteps;
                        mHasStepBase = true;
                    } else if (totalSteps < mStepBaseCount) {
                        // CHUB counter reset mid-day without AP reboot: carry forward accumulated mDailySteps!
                        mStepDayOffset = mDailySteps;
                        mStepBaseCount = totalSteps;
                    }
                    const uint64_t sinceBase = (totalSteps >= mStepBaseCount) ? (totalSteps - mStepBaseCount) : 0u;
                    const uint32_t dailySteps = static_cast<uint32_t>(
                        std::min<uint64_t>(static_cast<uint64_t>(mStepDayOffset) + sinceBase, 999999ULL));
                    if (dailySteps != mDailySteps || dayRolledOver) {
                        const uint32_t deltaSteps = (dailySteps > mDailySteps) ? (dailySteps - mDailySteps) : 0u;
                        mDailySteps = dailySteps;
                        if (deltaSteps > 0u) {
                            uint32_t bucketSteps = deltaSteps;
                            if (nowSec > 1000000000u) {
                                const uint32_t minBucket = (nowSec / 60u) * 60u;
                                if (!mStepHistory.empty() && mStepHistory.back().tsSec == minBucket) {
                                    mStepHistory.back().steps += deltaSteps;
                                    bucketSteps = mStepHistory.back().steps;
                                } else {
                                    if (mStepHistory.size() >= kMaxStepHistory) mStepHistory.pop_front();
                                    mStepHistory.push_back(StepHistoryItem{minBucket, deltaSteps});
                                    bucketSteps = deltaSteps;
                                }
                            }
                            if (bucketSteps >= 10u) {
                                mActiveHoursMask |= (1u << localHourOfDay());
                            }
                        }
                        if (mHealthPersistenceEnabled &&
                            (dayRolledOver ||
                             (mDailySteps >= mLastSavedSteps + 10u &&
                              (mLastHealthSaveMs == 0 || (nowMs - mLastHealthSaveMs) >= kHealthStateSaveMinIntervalMs)))) {
                            saveHealthStateLocked(nowMs);
                        }
                        if (dayRolledOver || nowMs - mLastStepPushMs >= kStepPushMinIntervalMs) {
                            mLastStepPushMs = nowMs;
                            shouldPush = true;
                            dailyProto = encodeDailyUiStatsProto(buildFourRingsSummaryLocked(nowMs), mLatestLightLux);
                        }
                    }
                }
                if (shouldPush) {
                    scheduleDynamicResponseAsync(kMcuMsgDailyStatsReq, kMcuMsgDailyStatsResp,
                                                 std::move(dailyProto), 0);
                }
                break;
            }
            case kSensorTypeSamsungSkinTemp: {
                ingestSkinTempCelsius(v0, /*allowSave=*/true, /*deferPush=*/false);
                break;
            }
            case kSensorTypeLight: {
                if (std::isfinite(v0) && v0 >= 0.0f) {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    mLatestLightLux = static_cast<uint32_t>(std::min<float>(v0, 100000.0f));
                }
                break;
            }
            default:
                break;
        }
    }

    void ingestSkinTempCelsius(float tempC, bool allowSave = true, bool deferPush = false,
                               uint32_t sampleTsOverride = 0u) {
        if (!(std::isfinite(tempC) && tempC >= 20.0f && tempC <= 45.0f)) {
            return;
        }
        const int64_t nowMs = monotonicMs();
        const uint32_t nowSec = (sampleTsOverride > 0u) ? sampleTsOverride : wallClockSec();
        bool pushTemp = false;
        bool logSample = false;
        float baselineUsed = kWristSkinBaselineC;
        int32_t deltaH = 0;
        std::vector<uint8_t> tempProto;
        {
            std::lock_guard<std::mutex> lk(mSensorLock);
            if (!mHasSkinTempBaseline) {
                // Anchor rolling wrist baseline strictly to first real measured skin temp (clamped physiological range)
                // or kWristSkinBaselineC if ambient/cold outlier; smoothly EMA-adapt on subsequent real samples.
                mSkinTempBaselineC = std::max(30.0f, std::min(37.5f, tempC));
                mHasSkinTempBaseline = true;
            } else if (tempC >= 28.0f && tempC <= 41.0f) {
                mSkinTempBaselineC = mSkinTempBaselineC * 0.95f + tempC * 0.05f;
            }
            baselineUsed = mSkinTempBaselineC;
            deltaH = std::max<int32_t>(
                -150, std::min<int32_t>(150, static_cast<int32_t>(std::lround((tempC - baselineUsed) * 100.0))));
            mHasSkinTemp = true;
            mLatestSkinTempC = tempC;
            mLatestSkinTempTs = nowSec;
            mLastTempProbeSuccessMs = nowMs;
            mLastTempProbeFailMs = 0;
            if (mSkinTempHistory.size() >= 14u) {
                mSkinTempHistory.erase(mSkinTempHistory.begin());
            }
            mSkinTempHistory.push_back(deltaH);
            // Record daily/periodic TemperatureStatsRecord for 15875->15876 (TemperatureStatsDetailFetcher).
            if (nowSec > 1000000000u) {
                if (!mSkinTempRecords.empty() &&
                    nowSec < mSkinTempRecords.back().tsSec + 1800u) {
                    mSkinTempRecords.back().typicalDeltaHundredths = deltaH;
                    mSkinTempRecords.back().tsSec = nowSec;
                } else {
                    if (mSkinTempRecords.size() >= kMaxSkinTempRecords) {
                        mSkinTempRecords.pop_front();
                    }
                    mSkinTempRecords.push_back(SkinTempRecordItem{
                        nowSec, deltaH, 100u, 5u, mCurTempSymptoms, mCurTempBehaviors});
                }
            }
            if (mSkinTempLogged < 5u) {
                ++mSkinTempLogged;
                logSample = true;
            }
            if (!deferPush && (mTempOneShotPending || mBgTempProbeActive)) {
                mTempOneShotPending = false;
                mTempDeadlineMs = 0;
                mBgTempProbeActive = false;
                mBgTempProbeDeadlineMs = 0;
                mLastBgTempMs = nowMs;
                mSensorConfigDirty = true;
                pushTemp = true;
                tempProto = encodeTemperatureStatsProto(mLatestSkinTempTs, mSkinTempHistory);
            }
            if (allowSave && !deferPush && mHealthPersistenceEnabled) {
                saveHealthStateLocked(nowMs);
            }
        }
        if (logSample) {
            ALOGI("SensorHubBridge: real MLX90632 SkinTemp=%.2f C (baseline=%.2f C delta=%+.2f C)",
                  tempC, baselineUsed, static_cast<double>(deltaH) / 100.0);
        }
        if (pushTemp) {
            wakeSensorLooper();
            scheduleDynamicResponseAsync(kMcuMsgTempStatsReq, kMcuMsgTempStatsResp,
                                         std::move(tempProto), 0);
        }
    }

    // Decodes Samsung SkinTempSensor (69686) packed HIDL events (data[0]==1.0f/2.0f) and ingests valid obj temps.
    void onHardwareSkinTempEvent(const float data[16], bool allowSave = true) {
        const SkinTempParsedBatch batch = extractSamsungSkinTempSamples(data);
        const uint32_t baseSec = wallClockSec();
        for (uint8_t i = 0; i < batch.count; ++i) {
            const bool isLast = (i + 1u == batch.count);
            const uint32_t backSec = static_cast<uint32_t>(batch.count - 1u - i) * 60u;
            const uint32_t sampleSec = (baseSec > backSec) ? (baseSec - backSec) : baseSec;
            ingestSkinTempCelsius(batch.objTempC[i], allowSave, /*deferPush=*/!isLast, sampleSec);
        }
    }

    // Receives real Samsung CHUB sensor packets from ISemSensorServicesCallback (types 32, 35, 57)
    // and translates them into native OPPO MCU Protobuf responses (strictly zero fake vitals).
    void onSemSensorData(int32_t semType, const uint8_t* data, size_t len, int64_t /*ts*/) {
        if (!data || len == 0u) return;
        const uint32_t nowSec = wallClockSec();
        const int64_t nowMs = monotonicMs();

        // Log first 5 raw packets per SemSensorType for live field calibration verification.
        {
            uint32_t logSlot = 0;
            bool shouldLog = false;
            {
                std::lock_guard<std::mutex> lk(mSensorLock);
                uint32_t* cnt = nullptr;
                if (semType == kSemTypeSpo2Manual) cnt = &mSemSpo2Logged;
                else if (semType == kSemTypeHrVariability) cnt = &mSemHrvLogged;
                else if (semType == kSemTypeStress) cnt = &mSemStressLogged;
                if (cnt && *cnt < 5u) {
                    logSlot = (*cnt)++;
                    shouldLog = true;
                }
            }
            if (shouldLog) {
                char hex[160];
                size_t pos = 0;
                const size_t show = std::min<size_t>(len, 36u);
                for (size_t i = 0; i < show && pos + 3 < sizeof(hex); ++i) {
                    pos += static_cast<size_t>(std::snprintf(hex + pos, sizeof(hex) - pos, "%02X ", data[i]));
                }
                ALOGI("SemSensorData type=%d pkt#%u len=%zu raw=[%s]", semType, logSlot, len, hex);
            }
        }

        if (semType == kSemTypeSpo2Manual) {
            const ParsedSamsungSpo2 p = parseSamsungSpo2ManualPacket(data, len);
            int32_t altM = 0;
            bool fgActive = false;
            bool bgActive = false;
            bool postEcgRefreshActive = false;
            bool emitResp = false;
            bool stopHardware = false;
            bool refreshWear = false;
            bool pushOsaData = false;
            std::vector<uint8_t> osaProto;
            uint32_t emitSpo2 = 0u;
            uint32_t emitRel = 0u;
            uint32_t emitStatus = 0u;
            {
                std::lock_guard<std::mutex> lk(mSensorLock);
                fgActive = mSpo2MeasureActive && !mSpo2DeferredForAfe;
                // Refresh once when the fragment is listening. An old OFF sample
                // can be superseded only by READY after START, never by WAIT.
                refreshWear = refreshSpo2UiLocked(p);
                bgActive = mBgSpo2ProbeActive;
                postEcgRefreshActive = mSpo2PostEcgRefreshActive;
                if (mHasBaro) altM = mCurAlt.altitudeM;
                if (!fgActive && !bgActive && !postEcgRefreshActive) return;

                // Exact A.319 HeyOxygen SpO2MeasureFragment.handleMeasureStatusChange + Lo0/b$a;.a codes:
                //   0 = COMPLETE (stops sensor + displays OxygenBean.spo2)
                //   1 = MOTION REMINDER (shows tvMeasuringTip random motion text WITHOUT hiding tvMeasureNoWearTip!)
                //   2 = OFF-WRIST / WEAR LOOSE warning
                //   3 = LOW SIGNAL / MOTION RETRY (u())
                //   4 = TIMEOUT / FAILED (stops sensor + shows retry UI)
                // Therefore during normal optical WAIT(0)/READY(1) acquisition, stay QUIET on 1548 so
                // HeyOxygen never overlays motion-reminder text on top of its measuring UI!
                if (p.isComplete && p.spo2Pct >= 70u && p.spo2Pct <= 100u) {
                    mLatestSpo2Pct = p.spo2Pct;
                    mLatestSpo2Ts = nowSec;
                    mLatestSpo2MonoMs = nowMs;
                    if (mMinSpo2Pct == 0u || p.spo2Pct < mMinSpo2Pct) {
                        mMinSpo2Pct = p.spo2Pct;
                        mMinSpo2Ts = nowSec;
                    }
                    if (p.spo2Pct > mMaxSpo2Pct) {
                        mMaxSpo2Pct = p.spo2Pct;
                        mMaxSpo2Ts = nowSec;
                    }
                    if (nowSec > 1000000000u &&
                        (mSpo2History.empty() || nowSec >= mSpo2History.back().tsSec + 60u)) {
                        if (mSpo2History.size() >= kMaxHealthHistory) mSpo2History.pop_front();
                        mSpo2History.push_back(Spo2HistoryItem{nowSec, p.spo2Pct});
                    }
                    if (p.hrBpm >= 40u && p.hrBpm <= 220u) {
                        mLatestHrBpm = p.hrBpm;
                        mLatestHrTs = nowSec;
                        mLatestHrMonoMs = nowMs;
                    }
                    // Record real overnight SpO2 samples for Sleep Apnea (HeyOsa) when Sleep Mode or nighttime.
                    if ((mSleepModeActive || isNighttimeHour()) && nowSec > 1000000000u) {
                        ++mOsaOvernightSamples;
                        const bool desat = (p.spo2Pct < 90u);
                        if (desat) ++mOsaDesatEvents;
                        const uint32_t level = (mOsaDesatEvents == 0u) ? 0u
                                             : (mOsaDesatEvents <= 2u) ? 1u
                                             : (mOsaDesatEvents <= 5u) ? 2u : 3u;
                        const uint32_t dayBucket = (nowSec / 86400u) * 86400u;
                        if (!mOsaDetails.empty() && mOsaDetails.back().first == dayBucket) {
                            mOsaDetails.back().second = level;
                        } else {
                            if (mOsaDetails.size() >= 14u) mOsaDetails.erase(mOsaDetails.begin());
                            mOsaDetails.emplace_back(dayBucket, level);
                        }
                        if (mOsaBreathItems.size() >= kMaxHealthHistory) mOsaBreathItems.pop_front();
                        mOsaBreathItems.emplace_back(nowSec, desat ? 1u : 0u);
                        if (mOsaActive && mOsaMeasure) {
                            pushOsaData = true;
                            osaProto = encodeOsaDataProto(nowSec, level, level, mOsaDetails);
                        }
                    }
                    if (fgActive) {
                        mSpo2GotResult = true;
                        mSpo2MeasureActive = false;
                        mSpo2MeasureDeadlineMs = 0;
                        mSpo2DeferredForAfe = false;
                        emitResp = true;
                        emitSpo2 = p.spo2Pct;
                        emitRel = p.reliability;
                        emitStatus = 0u;
                    }
                    if (bgActive) {
                        mBgSpo2ProbeActive = false;
                        mBgSpo2ProbeDeadlineMs = 0;
                        mLastBgSpo2Ms = nowMs;
                        mLastBgOpticalDoneMs = nowMs;
                    }
                    if (postEcgRefreshActive) {
                        mSpo2PostEcgRefreshActive = false;
                        mSpo2PostEcgRefreshActiveDeadlineMs = 0;
                    }
                    mSensorConfigDirty = true;
                    stopHardware = true;
                    if (mHealthPersistenceEnabled) {
                        saveHealthStateLocked(nowMs);
                    }
                } else if (p.isTimeout) {
                    if (fgActive) {
                        mSpo2MeasureActive = false;
                        mSpo2MeasureDeadlineMs = 0;
                        mSpo2DeferredForAfe = false;
                        emitResp = true;
                        emitStatus = 4u;
                    }
                    if (bgActive) {
                        mBgSpo2ProbeActive = false;
                        mBgSpo2ProbeDeadlineMs = 0;
                        mLastBgSpo2Ms = nowMs;
                        mLastBgOpticalDoneMs = nowMs;
                    }
                    if (postEcgRefreshActive) {
                        mSpo2PostEcgRefreshActive = false;
                        mSpo2PostEcgRefreshActiveDeadlineMs = 0;
                    }
                    mSensorConfigDirty = true;
                    stopHardware = true;
                } else if (fgActive && p.isMotionWarning) {
                    const bool inWarmup =
                        (mSpo2MeasureStartMs > 0 && (nowMs - mSpo2MeasureStartMs) < kSpo2OpticalWarmupMs);
                    if (!inWarmup && (nowMs - mLastSpo2ProgressMs) >= kSpo2ReminderMinIntervalMs) {
                        mLastSpo2ProgressMs = nowMs;
                        emitResp = true;
                        emitStatus = 1u;  // True motion reminder ONLY when Samsung reports MOTION (-4)
                    }
                } else if (fgActive && p.isLowSignal) {
                    const bool inWarmup =
                        (mSpo2MeasureStartMs > 0 && (nowMs - mSpo2MeasureStartMs) < kSpo2OpticalWarmupMs);
                    if (!inWarmup && (nowMs - mLastSpo2ProgressMs) >= kSpo2ReminderMinIntervalMs) {
                        mLastSpo2ProgressMs = nowMs;
                        emitResp = true;
                        emitStatus = uiWristStatusLocked() == 1u ? 3u : 2u;
                    }
                }
                // p.isMeasuring (flag 0 WAIT / flag 1 READY): stay quiet on 1548 while LED acquires!
            }
            if (refreshWear) {
                scheduleDynamicResponseAsync(kMcuMsgOwStatusReq, kMcuMsgOwStatusResp,
                                             encodeSimpleStatusProto(1u), 0);
            }
            if (stopHardware) {
                wakeSensorLooper();
            }
            if (emitResp) {
                if (emitStatus == 0u) {
                    ALOGI("SensorHubBridge: real SpO2 COMPLETE=%u%% (dataType=%u hr=%u rel=%u alt=%dm)",
                          emitSpo2, p.dataType, p.hrBpm, emitRel, altM);
                }
                scheduleDynamicResponseAsync(kMcuMsgSpo2MeasureReq, kMcuMsgSpo2MeasureResp,
                                             encodeSpo2MeasureRespProto(altM, emitSpo2, emitRel, emitStatus), 0);
            } else if (bgActive && stopHardware && p.isComplete && p.spo2Pct >= 70u && p.spo2Pct <= 100u) {
                ALOGI("SensorHubBridge: background SpO2=%u%% recorded; disabling SPO2ManualSensor",
                      p.spo2Pct);
            }
            if (pushOsaData) {
                scheduleDynamicResponseAsync(kMcuMsgOsaDataReq, kMcuMsgOsaDataResp,
                                             std::move(osaProto), 0);
            }
            return;
        }

        if (semType == kSemTypeHrVariability) {
            const ParsedSamsungHrv p = parseSamsungHrvPacket(data, len);
            if (!p.valid) return;
            const uint32_t hrvMs = (p.sdnnMs > 0u) ? p.sdnnMs : p.rmssdMs;
            uint32_t hrBpm = 0u;
            uint32_t stress = 0u;
            uint32_t level = 0u;
            bool active = false;
            bool stopBgStress = false;
            {
                std::lock_guard<std::mutex> lk(mSensorLock);
                active = mHrvMeasureActive;
                mLatestHrvMs = hrvMs;
                mLatestHrvTs = nowSec;
                hrBpm = mLatestHrBpm;
                if (mLatestStressScore == 0u || (nowMs - mLatestStressMonoMs) > 30000LL) {
                    const uint32_t derived = deriveStressFromRealHrv(p.rmssdMs, p.sdnnMs);
                    if (derived > 0u) {
                        mLatestStressScore = derived;
                        mLatestStressTs = nowSec;
                        mLatestStressMonoMs = nowMs;
                    }
                }
                stress = mLatestStressScore;
                level = stressScoreToOppoLevel(stress);
                if (nowSec > 1000000000u && hrvMs > 0u &&
                    (mHrvHistory.empty() || nowSec >= mHrvHistory.back().tsSec + 60u)) {
                    if (mHrvHistory.size() >= kMaxHealthHistory) mHrvHistory.pop_front();
                    mHrvHistory.push_back(HrvHistoryItem{nowSec, hrvMs, stress, level});
                }
                mHrvGotResult = true;
                if (mBgStressProbeActive) {
                    mBgStressProbeActive = false;
                    mBgStressProbeDeadlineMs = 0;
                    mLastBgStressMs = nowMs;
                    mLastBgOpticalDoneMs = nowMs;
                    mSensorConfigDirty = true;
                    stopBgStress = true;
                }
                if (mHealthPersistenceEnabled) {
                    saveHealthStateLocked(nowMs);
                }
            }
            if (stopBgStress) {
                ALOGI("SensorHubBridge: background HRV=%ums stress=%u recorded; disabling HRV/Stress SemSensors",
                      hrvMs, stress);
                wakeSensorLooper();
            } else {
                ALOGI("SensorHubBridge: real HRV sdnn=%u rmssd=%u pnn50=%u -> hrv=%ums stress=%u lvl=%u hr=%u",
                      p.sdnnMs, p.rmssdMs, p.pnn50Pct, hrvMs, stress, level, hrBpm);
            }
            if (active) {
                scheduleDynamicResponseAsync(kMcuMsgHrvMeasureReq, kMcuMsgHrvMeasureDataResp,
                                             encodeHrvMeasureDataRespProto(level, hrvMs, hrBpm, stress, 3u), 0);
            }
            return;
        }

        if (semType == kSemTypeStress) {
            const uint32_t score = parseSamsungStressPacket(data, len);
            if (score == 0u) return;
            uint32_t hrvMs = 0u;
            uint32_t hrBpm = 0u;
            const uint32_t level = stressScoreToOppoLevel(score);
            bool active = false;
            bool stopBgStress = false;
            {
                std::lock_guard<std::mutex> lk(mSensorLock);
                active = mHrvMeasureActive;
                mLatestStressScore = score;
                mLatestStressTs = nowSec;
                mLatestStressMonoMs = nowMs;
                hrvMs = mLatestHrvMs;
                hrBpm = mLatestHrBpm;
                if (nowSec > 1000000000u &&
                    (mHrvHistory.empty() || nowSec >= mHrvHistory.back().tsSec + 60u)) {
                    if (mHrvHistory.size() >= kMaxHealthHistory) mHrvHistory.pop_front();
                    mHrvHistory.push_back(HrvHistoryItem{nowSec, hrvMs, score, level});
                }
                mHrvGotResult = true;
                if (mBgStressProbeActive) {
                    mBgStressProbeActive = false;
                    mBgStressProbeDeadlineMs = 0;
                    mLastBgStressMs = nowMs;
                    mLastBgOpticalDoneMs = nowMs;
                    mSensorConfigDirty = true;
                    stopBgStress = true;
                }
                if (mHealthPersistenceEnabled) {
                    saveHealthStateLocked(nowMs);
                }
            }
            if (stopBgStress) {
                ALOGI("SensorHubBridge: background StressSensor score=%u recorded; disabling HRV/Stress SemSensors",
                      score);
                wakeSensorLooper();
            } else {
                ALOGI("SensorHubBridge: real StressSensor score=%u lvl=%u (hrv=%ums hr=%u)",
                      score, level, hrvMs, hrBpm);
            }
            if (active) {
                scheduleDynamicResponseAsync(kMcuMsgHrvMeasureReq, kMcuMsgHrvMeasureDataResp,
                                             encodeHrvMeasureDataRespProto(level, hrvMs, hrBpm, score, 3u), 0);
            }
        }
    }

    // Handles SensorHub/Health/Gesture MCU requests sent via IDeamonService::sendInfo().
    // Returns true if the message was handled by SensorHubBridge.
    bool handleSensorHubRequest(int32_t msgId, const std::vector<uint8_t>& payload, pid_t callerPid = 0) {
        const int64_t nowMs = monotonicMs();
        const uint32_t nowSec = wallClockSec();

        switch (msgId) {
            case 2305: {  // 9:1->2 HeartRateDetailFetcher -> HeartRate$HeartRatePacket (offset in SECONDS!)
                uint64_t reqStart = 0u;
                (void)pbFindVarintField(payload.data(), payload.size(), 1u, &reqStart);
                std::vector<HrHistoryItem> items;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    for (const auto& h : mHrHistory) {
                        if (h.tsSec >= reqStart) items.push_back(h);
                    }
                }
                scheduleDynamicResponseAsync(msgId, 2306, encodeHrDetailPacketProto(items), kDefaultResponseDelayMs);
                return true;
            }
            case 2329: {  // 9:25->26 HeartRateStatsDetailFetcher -> HeartRate$HrStatDetail
                uint64_t reqStart = 0u;
                uint64_t reqEnd = 0u;
                uint64_t rawF2 = 0u;
                (void)pbFindVarintField(payload.data(), payload.size(), 1u, &reqStart);
                if (pbFindVarintField(payload.data(), payload.size(), 2u, &rawF2) && rawF2 >= 1000000000ULL) {
                    reqEnd = rawF2;
                }
                std::vector<uint8_t> pkt;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    const uint32_t dayTs = localDayStartSec();
                    if (mLatestHrBpm > 0u && dayBucketOverlapsRange(dayTs, reqStart, reqEnd)) {
                        pkt = encodeTodayHrStatDetailLocked(dayTs);
                    } else {
                        pbAppendUInt32(&pkt, 1u, 0u, true);
                    }
                }
                scheduleDynamicResponseAsync(msgId, 2330, std::move(pkt), kDefaultResponseDelayMs);
                return true;
            }
            case 1537: {  // 6:1->2 DailySpO2DetailFetcher -> SpO2$SpO2Packet (f2/f3 bit-packed ByteString!)
                uint64_t reqStart = 0u;
                (void)pbFindVarintField(payload.data(), payload.size(), 1u, &reqStart);
                std::vector<Spo2HistoryItem> items;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    for (const auto& s : mSpo2History) {
                        if (s.tsSec >= reqStart) items.push_back(s);
                    }
                }
                scheduleDynamicResponseAsync(msgId, 1538, encodeSpo2DetailPacketProto(items, 0u), kDefaultResponseDelayMs);
                return true;
            }
            case kMcuMsgDailyOxygenStatsReq: {  // 1543 -> 1544: SpO2$DailyOxygenStatsData
                std::vector<uint8_t> proto;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    proto = encodeDailyOxygenStatsProto(mLatestSpo2Pct, mLatestSpo2Ts,
                                                        mMinSpo2Pct, mMinSpo2Ts,
                                                        mMaxSpo2Pct, mMaxSpo2Ts);
                }
                scheduleDynamicResponseAsync(msgId, kMcuMsgDailyOxygenStatsResp,
                                             std::move(proto), kDefaultResponseDelayMs);
                return true;
            }
            case 1793: {  // 7:1->2 ActivityDetailFetcher -> Daily$ActivityPacket
                uint64_t reqStart = 0u;
                (void)pbFindVarintField(payload.data(), payload.size(), 1u, &reqStart);
                std::vector<StepHistoryItem> items;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    for (const auto& s : mStepHistory) {
                        if (s.tsSec >= reqStart) items.push_back(s);
                    }
                }
                scheduleDynamicResponseAsync(msgId, 1794, encodeActivityDetailPacketProto(items), kDefaultResponseDelayMs);
                return true;
            }
            case 1835: {  // 7:43->44 ActivityStatsDetailFetcher -> Daily$ActivityStatsPacket
                uint64_t reqStart = 0u;
                uint64_t reqEnd = 0u;
                uint64_t rawF2 = 0u;
                (void)pbFindVarintField(payload.data(), payload.size(), 1u, &reqStart);
                if (pbFindVarintField(payload.data(), payload.size(), 2u, &rawF2) && rawF2 >= 1000000000ULL) {
                    reqEnd = rawF2;
                }
                std::vector<uint8_t> pkt;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    const uint32_t dayTs = localDayStartSec();
                    if ((mDailySteps > 0u || mDailySportCalories > 0u || mDailyWorkoutSec > 0u ||
                         mActiveHoursMask != 0u) && dayBucketOverlapsRange(dayTs, reqStart, reqEnd)) {
                        pkt = encodeActivityStatsPacketProto(dayTs, buildFourRingsSummaryLocked(nowMs));
                    } else {
                        pbAppendUInt32(&pkt, 1u, 0u, true);
                    }
                }
                scheduleDynamicResponseAsync(msgId, 1836, std::move(pkt), kDefaultResponseDelayMs);
                return true;
            }
            case 1281: {  // 5:1->2 HrvDetailFetcher -> Stress$HrvDetailPacket
                uint64_t reqStart = 0u;
                (void)pbFindVarintField(payload.data(), payload.size(), 1u, &reqStart);
                std::vector<uint8_t> pkt;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    std::vector<HrvHistoryItem> items;
                    for (const auto& h : mHrvHistory) {
                        if (h.tsSec >= reqStart) items.push_back(h);
                    }
                    pkt = encodeHrvDetailPacketProto(items);
                }
                scheduleDynamicResponseAsync(msgId, 1282, std::move(pkt), kDefaultResponseDelayMs);
                return true;
            }
            case kMcuMsgSysPermissionQuery: {  // 1114 (4:90): replay persisted permission via 1113 or query phone (cmd 142)
                std::vector<uint8_t> cached = loadSysPermissionCopy();
                if (!cached.empty()) {
                    scheduleDynamicResponseAsync(msgId, kMcuMsgSysPermissionNotify,
                                                 std::move(cached), kDefaultResponseDelayMs);
                }
                if (cached.empty() || isOafLinkConnected()) {
                    (void)forwardDmPayloadToOafBridgeWithRetry(
                        kMcuMsgSysPermissionRefresh, 142u, nullptr, 0u, kOafBridgeChanDm);
                }
                return true;
            }
            case kMcuMsgPreferenceBody: {  // 372: PreferenceProvider$PreferenceBody (McuGestureController lift-wrist switch)
                bool enable = true;
                if (parsePreferenceLiftWristSwitch(payload.data(), payload.size(), &enable)) {
                    {
                        std::lock_guard<std::mutex> lk(mSensorLock);
                        mLiftWristEnabled = enable;
                        mSensorConfigDirty = true;
                    }
                    ALOGI("SensorHubBridge: MCU 372 lift-wrist switch -> %s", enable ? "ON" : "OFF");
                    wakeSensorLooper();
                }
                return true;
            }
            case kMcuMsgOwSwitchReq: {  // 406 -> 405
                scheduleDynamicResponseAsync(msgId, kMcuMsgOwSwitchResp,
                                             encodeSimpleStatusProto(1u), kDefaultResponseDelayMs);
                return true;
            }
            case kMcuMsgOwStatusReq: {  // 408 -> 407
                uint32_t st = 1u;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    st = uiWristStatusLocked();
                }
                scheduleDynamicResponseAsync(msgId, kMcuMsgOwStatusResp,
                                             encodeSimpleStatusProto(st), 0);
                return true;
            }
            case kMcuMsgLiftWristSwitchReq: {  // 411 -> 412
                uint64_t reqVal = 0;
                if (!payload.empty() && pbFindVarintField(payload.data(), payload.size(), 1u, &reqVal)) {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    if (reqVal == 1u) {
                        mLiftWristEnabled = true;
                    } else if (reqVal == 2u || reqVal == 0u) {
                        mLiftWristEnabled = false;
                    }
                    mSensorConfigDirty = true;
                    ALOGI("SensorHubBridge: lift-wrist switch set -> %s (raw=%llu)",
                          mLiftWristEnabled ? "ON" : "OFF",
                          static_cast<unsigned long long>(reqVal));
                }
                uint32_t respCode = 1u;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    respCode = mLiftWristEnabled ? 1u : 2u;  // McuGestureController: 1=ON, 2=OFF
                }
                wakeSensorLooper();
                scheduleDynamicResponseAsync(msgId, kMcuMsgLiftWristSwitchResp,
                                             encodeSimpleStatusProto(respCode), kDefaultResponseDelayMs);
                return true;
            }
            case kMcuMsgSpo2MeasureReq: {  // 1547 (class 6, msg 11): SpO2$SpO2MeasureRequest {1:switch, 2:interval}
                uint64_t sw = 0;
                uint64_t intervalVal = 0;
                (void)pbFindVarintField(payload.data(), payload.size(), 1u, &sw);
                (void)pbFindVarintField(payload.data(), payload.size(), 2u, &intervalVal);
                const bool displayOff = isDisplayOffGuardActive();
                // Reject periodic background requests (interval >= 30s) on the foreground realtime channel;
                // opt-in background SpO2 runs exclusively through the staggered low-duty scheduler.
                const bool bgPeriodicReq = (intervalVal >= 30u);
                const bool start = (sw != 0u) && !displayOff && !bgPeriodicReq;
                bool wake = false;
                uint32_t onWrist = 1u;
                bool deferredForAfe = false;
                bool emitFreshRealSpo2 = false;
                uint32_t freshSpo2Pct = 0u;
                int32_t freshAltM = 0;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    if (sw != 0u && (displayOff || bgPeriodicReq)) {
                        ALOGI("SensorHubBridge: ignored background/screen-off SpO2 request (displayOff=%d interval=%llu)",
                              displayOff ? 1 : 0, static_cast<unsigned long long>(intervalVal));
                    } else if (start) {
                        // Cancel any background/one-shot probes so foreground SpO2 has exclusive AFE4510S access.
                        mBgHrProbeActive = false;
                        mBgHrProbeDeadlineMs = 0;
                        mBgTempProbeActive = false;
                        mBgTempProbeDeadlineMs = 0;
                        mBgStressProbeActive = false;
                        mBgStressProbeDeadlineMs = 0;
                        mBgSpo2ProbeActive = false;
                        mBgSpo2ProbeDeadlineMs = 0;
                        mHrOneShotPending = false;
                        mHrOneShotDeadlineMs = 0;
                        mTempOneShotPending = false;
                        mTempDeadlineMs = 0;
                        mSpo2PostEcgRefreshPending = false;
                        mSpo2PostEcgRefreshDeadlineMs = 0;
                        mSpo2PostEcgRefreshActive = false;
                        mSpo2PostEcgRefreshActiveDeadlineMs = 0;
                        const bool afeBusy = mBridgeAfeEcgActive;
                        if (afeBusy) {
                            // Never enable Samsung SPO2ManualSensor(35) concurrently with AFE4510S ECG/PWV!
                            // Doing so triggers CHUB '[ECG]E Mode:3' register storm -> Nanohub Silent Reset (RC:4).
                            if (isRecentRealSpo2AvailableLocked(nowMs, nowSec)) {
                                // Return recent real Samsung SpO2 (<=15 min old, monotonic or persisted) without contending with ECG.
                                emitFreshRealSpo2 = true;
                                freshSpo2Pct = mLatestSpo2Pct;
                                freshAltM = mHasBaro ? mCurAlt.altitudeM : 0;
                                mSpo2MeasureActive = false;
                                mSpo2DeferredForAfe = false;
                                mSpo2MeasureDeadlineMs = 0;
                            } else {
                                // Serialize cleanly: hold SpO2 until 60s Checkup ECG finishes + kAfeEcgCooldownMs settle.
                                deferredForAfe = true;
                                if (!mSpo2MeasureActive) {
                                    mSpo2UiRefreshed = false;
                                    mSpo2MeasureStartMs = nowMs;
                                    mSpo2MeasureDeadlineMs = nowMs + kSpo2MeasureMaxDurationMs + 75000LL;
                                }
                                mSpo2MeasureActive = true;
                                mSpo2DeferredForAfe = true;
                                mLastSpo2ProgressMs = 0;
                                mSpo2GotResult = false;
                            }
                        } else {
                            if (!mSpo2MeasureActive) {
                                mSpo2UiRefreshed = false;
                                mSpo2MeasureStartMs = nowMs;
                                mSpo2MeasureDeadlineMs = nowMs + kSpo2MeasureMaxDurationMs;
                            }
                            mSpo2MeasureActive = true;
                            mSpo2DeferredForAfe = false;
                            mLastSpo2ProgressMs = 0;
                            mSpo2GotResult = false;
                            mReprimeOffbodyPending = true;
                        }
                        mSensorConfigDirty = true;
                        wake = true;
                    } else {
                        if (mSpo2MeasureActive && mSpo2DeferredForAfe && !mSpo2GotResult &&
                            !displayOff && mHasOffbody && mOnWristState == 1u) {
                            mSpo2PostEcgRefreshPending = true;
                            mSpo2PostEcgRefreshDeadlineMs = nowMs + kSpo2PostEcgRefreshWindowMs;
                        }
                        mSpo2MeasureActive = false;
                        mSpo2DeferredForAfe = false;
                        mSpo2MeasureDeadlineMs = 0;
                        mSpo2MeasureStartMs = 0;
                        mSensorConfigDirty = true;
                        wake = true;
                    }
                    onWrist = uiWristStatusLocked();
                }
                if (wake) {
                    ALOGI("SensorHubBridge: SpO2 manual measure -> %s (onWrist=%u interval=%llu afeDeferred=%d freshCache=%d)",
                          start ? "START" : "STOP", onWrist, static_cast<unsigned long long>(intervalVal),
                          deferredForAfe ? 1 : 0, emitFreshRealSpo2 ? 1 : 0);
                    wakeSensorLooper();
                }
                if (emitFreshRealSpo2) {
                    scheduleDynamicResponseAsync(kMcuMsgSpo2MeasureReq, kMcuMsgSpo2MeasureResp,
                                                 encodeSpo2MeasureRespProto(freshAltM, freshSpo2Pct, 2u, 0u),
                                                 kDefaultResponseDelayMs);
                } else if (start && !deferredForAfe && onWrist == 1u) {
                    // Refresh on-wrist state (407=1) so HeyOxygen hides tvMeasureNoWearTip ("请佩戴手表").
                    // NEVER emit 1548 status=1 here: in A.319 HeyOxygen SpO2MeasureFragment, status=1 is
                    // MOTION REMINDER ("请保持静止") which overlays tvMeasuringTip on top of tvMeasureNoWearTip!
                    scheduleDynamicResponseAsync(kMcuMsgOwStatusReq, kMcuMsgOwStatusResp,
                                                 encodeSimpleStatusProto(1u), 0);
                }
                return true;
            }
            case kMcuMsgHrvMeasureReq: {  // 1307 (class 5, msg 27): Stress$HrvMeasureRequest {1:mode}
                uint64_t mode = 0;
                (void)pbFindVarintField(payload.data(), payload.size(), 1u, &mode);
                if (isDisplayOffGuardActive()) {
                    ALOGI("SensorHubBridge: ignored HRV/Stress START while display is OFF");
                    return true;
                }
                uint32_t cachedHrv = 0u, cachedHr = 0u, cachedStress = 0u;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    mBgHrProbeActive = false;
                    mBgHrProbeDeadlineMs = 0;
                    mBgTempProbeActive = false;
                    mBgTempProbeDeadlineMs = 0;
                    mBgSpo2ProbeActive = false;
                    mBgSpo2ProbeDeadlineMs = 0;
                    mSpo2PostEcgRefreshActive = false;
                    mSpo2PostEcgRefreshActiveDeadlineMs = 0;
                    mBgStressProbeActive = false;
                    mBgStressProbeDeadlineMs = 0;
                    mHrOneShotPending = false;
                    mHrOneShotDeadlineMs = 0;
                    mTempOneShotPending = false;
                    mTempDeadlineMs = 0;
                    if (!mHrvMeasureActive) {
                        mHrvMeasureDeadlineMs = nowMs + kHrvMeasureMaxDurationMs;
                    }
                    mHrvMeasureActive = true;
                    mHrvMeasureMode = static_cast<uint32_t>(mode);
                    mHrvGotResult = false;
                    mSensorConfigDirty = true;
                    cachedHr = mLatestHrBpm;
                    if (mLatestHrvMs > 0u && (nowSec >= mLatestHrvTs) && (nowSec - mLatestHrvTs) < 60u) {
                        cachedHrv = mLatestHrvMs;
                    }
                    if (mLatestStressScore > 0u && (nowMs - mLatestStressMonoMs) < 60000LL) {
                        cachedStress = mLatestStressScore;
                    }
                }
                ALOGI("SensorHubBridge: HRV/Stress measure START (mode=%llu)",
                      static_cast<unsigned long long>(mode));
                wakeSensorLooper();
                scheduleDynamicResponseAsync(
                    msgId, kMcuMsgHrvMeasureStartResp,
                    encodeHrvMeasureStartRespProto(1u /*started/measuring*/, cachedHrv, cachedHr, cachedStress,
                                                   cachedStress > 0u ? 3u : 0u),
                    kDefaultResponseDelayMs);
                return true;
            }
            case kMcuMsgHrvMeasureCloseReq: {  // 1309 (class 5, msg 29): Stress$HrvMeasureCloseRequest
                uint32_t mode = 0u, stress = 0u, level = 0u;
                bool hadResult = false;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    mode = mHrvMeasureMode;
                    mHrvMeasureActive = false;
                    mHrvMeasureDeadlineMs = 0;
                    hadResult = mHrvGotResult;
                    stress = mLatestStressScore;
                    level = stressScoreToOppoLevel(stress);
                    mSensorConfigDirty = true;
                }
                ALOGI("SensorHubBridge: HRV/Stress measure STOP (hadResult=%d stress=%u)",
                      hadResult ? 1 : 0, stress);
                wakeSensorLooper();
                scheduleDynamicResponseAsync(
                    msgId, kMcuMsgHrvMeasureStopResp,
                    encodeHrvMeasureStopRespProto(mode, 0u /*normal close*/, hadResult ? stress : 0u,
                                                  hadResult ? level : 0u, nowSec),
                    kDefaultResponseDelayMs);
                return true;
            }
            case kMcuMsgAssessmentPwvReq: {  // 1553 (class 6, msg 17): Assessment$PwvStatusSetRequest {1:status}
                uint64_t status = 0;
                (void)pbFindVarintField(payload.data(), payload.size(), 1u, &status);
                const bool active = (status != 0u) && !isDisplayOffGuardActive();
                int liveLead = -1;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    if (active && !mAssessmentLeadWatchActive) {
                        mAssessmentLeadWatchDeadlineMs = nowMs + kAssessmentLeadWatchMaxMs;
                    } else if (!active) {
                        mAssessmentLeadWatchDeadlineMs = 0;
                    }
                    mAssessmentLeadWatchActive = active;
                    mLastReportedEcgLeadOn = -1;
                    if (active && mLiveEcgLeadOn >= 0) {
                        liveLead = mLiveEcgLeadOn;
                        mLastReportedEcgLeadOn = liveLead;
                    }
                    mSensorConfigDirty = true;
                }
                ALOGI("SensorHubBridge: 60s Assessment status=%llu -> live ECG lead-on watch=%s (via oww_sensors_bridge GWEV, zero factory sysfs reset)",
                      static_cast<unsigned long long>(status), active ? "ON" : "OFF");
                wakeSensorLooper();
                if (active && liveLead >= 0) {
                    const uint64_t nowWallMs = static_cast<uint64_t>(nowSec) * 1000ULL;
                    scheduleDynamicResponseAsync(msgId, kMcuMsgEcgLeadOnResp,
                                                 encodeEcgLeadOnStatusProto(static_cast<uint32_t>(liveLead), nowWallMs),
                                                 kDefaultResponseDelayMs);
                }
                return true;
            }
            case kMcuMsgHrSwitchReq: {  // 2317 (class 9, msg 13): HeartRate$Switch {1:enable, 2:interval}
                uint64_t enableVal = 0;
                uint64_t intervalVal = 0;
                (void)pbFindVarintField(payload.data(), payload.size(), 1u, &enableVal);
                (void)pbFindVarintField(payload.data(), payload.size(), 2u, &intervalVal);
                const bool rawEnable = (enableVal != 0u);
                const bool displayOff = isDisplayOffGuardActive();
                const bool bgPeriodicReq = (intervalVal >= 30u);
                bool acceptedEnable = false;
                uint32_t cachedBpm = 0u;
                bool hasFreshBpm = false;
                bool pushOnWrist = false;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    const bool allowWhileOff = (mSportActive && !mSportPaused);
                    if (rawEnable && ((displayOff && !allowWhileOff) || bgPeriodicReq)) {
                        ALOGI("SensorHubBridge: ignored background/screen-off HeartRate$Switch(2317) (displayOff=%d interval=%llu)",
                              displayOff ? 1 : 0, static_cast<unsigned long long>(intervalVal));
                    } else if (rawEnable) {
                        acceptedEnable = true;
                        mBgHrProbeActive = false;
                        mBgHrProbeDeadlineMs = 0;
                        mBgStressProbeActive = false;
                        mBgStressProbeDeadlineMs = 0;
                        mBgSpo2ProbeActive = false;
                        mBgSpo2ProbeDeadlineMs = 0;
                        mSpo2PostEcgRefreshActive = false;
                        mSpo2PostEcgRefreshActiveDeadlineMs = 0;
                        mHrOneShotPending = false;
                        mHrOneShotDeadlineMs = 0;
                        if (!mHrMeasureActive) {
                            // Anchor non-extendable safety deadline strictly to initial false->true transition
                            // so repeated 2317 {enable=1} packets from background services NEVER spin HR forever.
                            mHrMeasureStartMs = nowMs;
                            mHrMeasureDeadlineMs = nowMs + kHrMeasureMaxDurationMs;
                            mReprimeOffbodyPending = true;
                        }
                        mHrMeasureActive = true;
                        pushOnWrist = (!mHasOffbody || mOnWristState == 1u);
                        mSensorConfigDirty = true;
                        if (mLatestHrBpm >= 40u && mLatestHrBpm <= 220u &&
                            (nowMs - mLatestHrMonoMs) < 10000LL) {
                            cachedBpm = mLatestHrBpm;
                            hasFreshBpm = true;
                        }
                    } else {
                        mHrMeasureActive = false;
                        mHrMeasureDeadlineMs = 0;
                        mSensorConfigDirty = true;
                    }
                }
                if (acceptedEnable || !rawEnable) {
                    ALOGI("SensorHubBridge: HeartRate realtime measure -> %s (interval=%llu)",
                          acceptedEnable ? "START" : "STOP", static_cast<unsigned long long>(intervalVal));
                    wakeSensorLooper();
                }
                if (acceptedEnable) {
                    if (pushOnWrist) {
                        scheduleDynamicResponseAsync(kMcuMsgOwStatusReq, kMcuMsgOwStatusResp,
                                                     encodeSimpleStatusProto(1u), 0);
                    }
                    // Emit immediate state=3 ("measuring") or fresh BPM so HeyHeartRate never flashes "请佩戴手表测量" (state=2).
                    auto resp = hasFreshBpm
                        ? encodeHeartRateRealtimeProto(cachedBpm, 3u, 0u)
                        : encodeHeartRateRealtimeProto(0u, 0u, 3u);
                    scheduleDynamicResponseAsync(msgId, kMcuMsgHrRealtimeResp,
                                                 std::move(resp), kDefaultResponseDelayMs);
                }
                return true;
            }
            case kMcuMsgBmScreenshotTransfer: {  // 28209 (class 110, msg 49): BmSwitchProto$host_transfer_screenshot_info_t
                // HeyLauncher waits 200ms on BmSwitchToAndroidPassive.sScreenshotAckLock; without an immediate
                // ACK carrying mcuReceiveState=0 (RCV_SUCCESS), AbsAllAppsBoardUnity force-stops the launched app
                // (broke HeartRateBroadcast, Safety, Wallet, etc.). Reply synchronously (0ms delay).
                scheduleDynamicResponseAsync(msgId, kMcuMsgBmScreenshotTransfer,
                                             encodeBmScreenshotAckProto(), 0);
                return true;
            }
            case kMcuMsgHrStatsReq: {  // 2311 -> 2312 (pure passive stats read; NEVER turns on PPG LEDs!)
                std::vector<uint8_t> proto;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    proto = encodeHrStatsProto(mLatestHrBpm, mLatestHrTs,
                                               mMinHrBpm, mMinHrTs,
                                               mMaxHrBpm, mMaxHrTs);
                }
                scheduleDynamicResponseAsync(msgId, kMcuMsgHrStatsResp,
                                             std::move(proto), kDefaultResponseDelayMs);
                return true;
            }
            case kMcuMsgDailyStatsReq: {  // 1795 -> 1796
                std::vector<uint8_t> proto;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    proto = encodeDailyUiStatsProto(buildFourRingsSummaryLocked(nowMs), mLatestLightLux);
                }
                scheduleDynamicResponseAsync(msgId, kMcuMsgDailyStatsResp,
                                             std::move(proto), kDefaultResponseDelayMs);
                return true;
            }
            case kMcuMsgAltitudeReq: {  // 15105 -> 15106 (sample barometer briefly ONLY when screen ON & cache stale)
                bool hasBaro = false;
                bool armHw = false;
                const bool displayOff = isDisplayOffGuardActive();
                std::vector<uint8_t> proto;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    hasBaro = mHasBaro;
                    if (hasBaro) {
                        proto = encodeAltitudePressureProto(mCurAlt, mMaxAlt, mMinAlt,
                                                            mMaxPres, mMinPres,
                                                            mBaroStartTimeSec, mAltitudeHistory);
                    }
                    const bool stale = !hasBaro || mLastBaroSampleMonoMs == 0 ||
                                       (nowMs - mLastBaroSampleMonoMs) >= kBaroCacheFreshMs;
                    if (!displayOff && stale) {
                        if (mBaroDeadlineMs <= nowMs) {
                            mBaroDeadlineMs = nowMs + kBaroSampleDurationMs;
                        }
                        mBaroReplyPending = true;
                        mSensorConfigDirty = true;
                        armHw = true;
                    }
                }
                if (armHw) wakeSensorLooper();
                if (hasBaro) {
                    scheduleDynamicResponseAsync(msgId, kMcuMsgAltitudeResp,
                                                 std::move(proto), kDefaultResponseDelayMs);
                }
                return true;
            }
            case kMcuMsgTempStatsReq: {  // 15877 -> 15878
                // Trigger a passive MLX90632 I2C one-shot read when display is ON, confirmed worn
                // for >= kTempOnDemandDwellMs, ECG is idle, and both success (30m) and failure-retry (60s)
                // cooldowns allow it. Success timestamp is stamped ONLY when a real sample arrives.
                std::vector<uint8_t> proto;
                bool triggerProbe = false;
                const bool displayOff = isDisplayOffGuardActive();
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    const bool sustainedWrist = mHasOffbody && (mOnWristState == 1u) &&
                                                (mOnWristSinceMs > 0) &&
                                                ((nowMs - mOnWristSinceMs) >= kTempOnDemandDwellMs);
                    const bool successCooldownOk = (mLastTempProbeSuccessMs == 0) ||
                                                   ((nowMs - mLastTempProbeSuccessMs) >= kTempOnDemandMinIntervalMs);
                    const bool failRetryOk = (mLastTempProbeFailMs == 0) ||
                                             ((nowMs - mLastTempProbeFailMs) >= kTempRetryCooldownMs);
                    if (mHasSkinTempSensor && !displayOff && sustainedWrist && !mBridgeAfeEcgActive &&
                        successCooldownOk && failRetryOk &&
                        !mTempOneShotPending && !mBgTempProbeActive) {
                        mTempDeadlineMs = nowMs + kTempSampleDurationMs;
                        mTempOneShotPending = true;
                        mSensorConfigDirty = true;
                        triggerProbe = true;
                    }
                    if (mHasSkinTemp) {
                        proto = encodeTemperatureStatsProto(mLatestSkinTempTs, mSkinTempHistory);
                    } else {
                        proto = encodeTemperatureStatsProto(nowSec, {});
                    }
                }
                if (triggerProbe) wakeSensorLooper();
                scheduleDynamicResponseAsync(msgId, kMcuMsgTempStatsResp,
                                             std::move(proto), kDefaultResponseDelayMs);
                return true;
            }
            case kMcuMsgCombinedStatsReq: {  // 7943 -> 7944 (X3 CombinedStatsFetcher)
                // Field 6 of Common$CombinedStatsDataReq (temperature_=1) is how HeyHealthService /
                // HeyTemperature fetches wrist temperature stats. ALWAYS populate field 6 in 7944
                // (state=1 'No data' if unmeasured, state=0 if measured) so DailyTemperatureBean
                // never stays stuck at (-1, -1) causing a blank HeyTemperature screen!
                uint64_t reqTemp = 0u;
                (void)pbFindVarintField(payload.data(), payload.size(), 6u, &reqTemp);
                const bool displayOff = isDisplayOffGuardActive();
                bool triggerTempProbe = false;
                std::vector<uint8_t> dailyProto, hrProto, tempProto, stressProto, spo2Proto;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    dailyProto = encodeDailyUiStatsProto(buildFourRingsSummaryLocked(nowMs), mLatestLightLux);
                    if (mLatestHrBpm > 0u) {
                        hrProto = encodeHrStatsProto(mLatestHrBpm, mLatestHrTs,
                                                     mMinHrBpm, mMinHrTs,
                                                     mMaxHrBpm, mMaxHrTs);
                    }
                    if (mLatestStressScore > 0u) {
                        stressProto = encodeHrvStatsDataProto(mLatestStressScore,
                                                              stressScoreToOppoLevel(mLatestStressScore),
                                                              mLatestStressTs);
                    }
                    if (mLatestSpo2Pct > 0u) {
                        spo2Proto = encodeDailyOxygenStatsProto(mLatestSpo2Pct, mLatestSpo2Ts,
                                                                mMinSpo2Pct, mMinSpo2Ts,
                                                                mMaxSpo2Pct, mMaxSpo2Ts);
                    }
                    if (mHasSkinTemp) {
                        tempProto = encodeTemperatureStatsProto(mLatestSkinTempTs, mSkinTempHistory);
                    } else {
                        tempProto = encodeTemperatureStatsProto(nowSec, {});
                    }
                    const bool sustainedWrist = mHasOffbody && (mOnWristState == 1u) &&
                                                (mOnWristSinceMs > 0) &&
                                                ((nowMs - mOnWristSinceMs) >= kTempOnDemandDwellMs);
                    const bool successCooldownOk = (mLastTempProbeSuccessMs == 0) ||
                                                   ((nowMs - mLastTempProbeSuccessMs) >= kTempOnDemandMinIntervalMs);
                    const bool failRetryOk = (mLastTempProbeFailMs == 0) ||
                                             ((nowMs - mLastTempProbeFailMs) >= kTempRetryCooldownMs);
                    if (reqTemp != 0u && mHasSkinTempSensor && !displayOff && sustainedWrist &&
                        !mBridgeAfeEcgActive && successCooldownOk && failRetryOk &&
                        !mTempOneShotPending && !mBgTempProbeActive) {
                        mTempDeadlineMs = nowMs + kTempSampleDurationMs;
                        mTempOneShotPending = true;
                        mSensorConfigDirty = true;
                        triggerTempProbe = true;
                    }
                }
                if (triggerTempProbe) wakeSensorLooper();
                scheduleDynamicResponseAsync(
                    msgId, kMcuMsgCombinedStatsResp,
                    encodeCombinedStatsProto(dailyProto, hrProto, tempProto, stressProto, spo2Proto),
                    kDefaultResponseDelayMs);
                return true;
            }
            // =========================================================================
            // OWW251 A.319 HeySports & AI SportCoach MCU protocol handlers (class 8)
            // =========================================================================
            case kMcuMsgSportPreAction: {  // 2103: pre-warm real HR while user is on workout prep screen
                uint64_t act = 0;
                (void)pbFindVarintField(payload.data(), payload.size(), 1u, &act);
                const bool displayOff = isDisplayOffGuardActive();
                bool wake = false;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    if (act != 0u && mOnWristState == 1u && !displayOff) {
                        if (mSportPreWarmDeadlineMs <= nowMs) {
                            mSportPreWarmDeadlineMs = nowMs + kSportPreWarmMaxMs;
                            mSensorConfigDirty = true;
                            wake = true;
                        }
                    } else if (act == 0u || displayOff) {
                        mSportPreWarmDeadlineMs = 0;
                        mSensorConfigDirty = true;
                        wake = true;
                    }
                }
                if (wake) wakeSensorLooper();
                return true;
            }
            case kMcuMsgSportTypeListReq: {  // 2105 -> 2106
                scheduleDynamicResponseAsync(msgId, kMcuMsgSportTypeListResp, {}, kDefaultResponseDelayMs);
                return true;
            }
            case kMcuMsgSportTargetReq: {  // 2107 -> 2108
                scheduleDynamicResponseAsync(msgId, kMcuMsgSportTargetResp, {}, kDefaultResponseDelayMs);
                return true;
            }
            case kMcuMsgSportsTypeDataCtrl: {  // 2153 -> 2154: Sports$SportsTypeDataControl -> Sports$SportsTypeDataRes
                std::vector<uint8_t> reqData;
                (void)pbFindBytesField(payload.data(), payload.size(), 2u, &reqData);
                std::vector<uint8_t> resp;
                pbAppendUInt32(&resp, 1u, 1u /*PAGE_REQ_SUCCESS*/, true);
                pbAppendBytes(&resp, 2u, reqData);
                scheduleDynamicResponseAsync(msgId, kMcuMsgSportsTypeDataRes, std::move(resp), 10u);
                return true;
            }
            case kMcuMsgSportSettingsReq: {  // 2159 -> 2160: Sports$SettingsActionData -> Sports$SettingsActionResData
                uint64_t action = 0;
                (void)pbFindVarintField(payload.data(), payload.size(), 1u, &action);
                std::vector<uint8_t> settingsData;
                (void)pbFindBytesField(payload.data(), payload.size(), 2u, &settingsData);
                uint64_t sportType = 0;
                if (!settingsData.empty()) {
                    (void)pbFindVarintField(settingsData.data(), settingsData.size(), 2u, &sportType);
                }
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    const uint32_t key = static_cast<uint32_t>(sportType);
                    if (action == 2u /*MODIFY_SETTINGS*/ && !settingsData.empty()) {
                        mSportSettingsCache[key] = settingsData;
                    } else if (action == 1u /*GET_SETTINGS*/) {
                        auto it = mSportSettingsCache.find(key);
                        if (it != mSportSettingsCache.end() && !it->second.empty()) {
                            settingsData = it->second;
                        }
                    }
                }
                std::vector<uint8_t> resp;
                pbAppendUInt32(&resp, 1u, 1u /*SETTINGS_ACTION_SUCCESS*/, true);
                pbAppendBytes(&resp, 2u, settingsData);
                scheduleDynamicResponseAsync(msgId, kMcuMsgSportSettingsResp, std::move(resp), 10u);
                return true;
            }
            case kMcuMsgSwitchToMcuReq: {  // 2219 -> 2220: Sports$SwitchToMcu -> Sports$SwitchToMcuResponse
                uint64_t sessionId = 0;
                (void)pbFindVarintField(payload.data(), payload.size(), 9u, &sessionId);
                uint64_t sportType = 0;
                (void)pbFindVarintField(payload.data(), payload.size(), 2u, &sportType);
                if (sessionId == 0u) {
                    sessionId = static_cast<uint64_t>(nowSec) * 1000ULL +
                                static_cast<uint64_t>(mSportSessionSeq.fetch_add(1u, std::memory_order_relaxed) + 1u);
                }
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    mSportSessionId = sessionId;
                    mSportCurrentType = static_cast<uint32_t>(sportType);
                }
                ALOGI("SensorHubBridge: SwitchToMcu(2219) sportType=%llu sessionId=%llu -> START_SUCCESS(2220)",
                      static_cast<unsigned long long>(sportType),
                      static_cast<unsigned long long>(sessionId));
                std::vector<uint8_t> resp;
                pbAppendUInt32(&resp, 1u, 1u /*START_SUCCESS*/, true);
                pbAppendUInt64(&resp, 2u, sessionId, true);
                scheduleDynamicResponseAsync(msgId, kMcuMsgSwitchToMcuResp, std::move(resp), 10u);
                return true;
            }
            case kMcuMsgSportBeginReq: {  // 2179 -> 2182: Sports$SportBeginRequest -> Sports$StartSportResponse
                uint64_t sportType = 0;
                uint64_t sessionId = 0;
                (void)pbFindVarintField(payload.data(), payload.size(), 2u, &sportType);
                (void)pbFindVarintField(payload.data(), payload.size(), 7u, &sessionId);
                const pid_t selfPid = getpid();
                const pid_t ownerPid = (callerPid > 0 && callerPid != selfPid) ? callerPid : 0;
                android::sp<android::IBinder> ownerBinder = lookupSportOwnerBinder(ownerPid);
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    mSportActive = true;
                    mSportPaused = false;
                    mSportPausedSinceMs = 0;
                    mSportOffWristPaused = (mHasOffbody && mOnWristState == 0u);
                    mSportOffWristSinceMs = mSportOffWristPaused ? nowMs : 0;
                    mSportOwnerPid = ownerPid;
                    mSportOwnerBinder = ownerBinder;
                    mLastSportOwnerCheckMs = nowMs;
                    mSportCurrentType = static_cast<uint32_t>(sportType);
                    if (sessionId != 0u) {
                        mSportSessionId = sessionId;
                    } else if (mSportSessionId == 0u) {
                        mSportSessionId = static_cast<uint64_t>(nowSec) * 1000ULL +
                                          static_cast<uint64_t>(mSportSessionSeq.fetch_add(1u, std::memory_order_relaxed) + 1u);
                    }
                    mSportAccumActiveMs = 0;
                    mSportStartMs = mSportOffWristPaused ? 0 : nowMs;
                    mSportCaloriesAccum = 0.0;
                    mLastSportSensorPushMs = 0;
                    mSportPreWarmDeadlineMs = 0;
                    mSensorConfigDirty = true;
                }
                ALOGI("SensorHubBridge: SportBeginRequest(2179) sportType=%llu sid=%llu ownerPid=%d binder=%p -> StartSportResponse(2182, SUCCESS)",
                      static_cast<unsigned long long>(sportType),
                      static_cast<unsigned long long>(sessionId),
                      static_cast<int>(ownerPid), ownerBinder.get());
                wakeSensorLooper();
                std::vector<uint8_t> resp;
                pbAppendUInt32(&resp, 1u, 0u /*START_SPORT_SUCCESS*/, true);
                pbAppendUInt32(&resp, 2u, static_cast<uint32_t>(sportType), true);
                scheduleDynamicResponseAsync(msgId, kMcuMsgStartSportResp, std::move(resp), 10u);
                return true;
            }
            case kMcuMsgSportControlReq: {  // 2181: Sports$SportControl (1=PAUSE, 2=RESUME, 3=SEG)
                uint64_t actionType = 0;
                uint64_t reqSessionId = 0;
                (void)pbFindVarintField(payload.data(), payload.size(), 1u, &actionType);
                (void)pbFindVarintField(payload.data(), payload.size(), 7u, &reqSessionId);
                const pid_t selfPid = getpid();
                android::sp<android::IBinder> ownerBinder =
                    lookupSportOwnerBinder((callerPid > 0 && callerPid != selfPid) ? callerPid : 0);
                bool staleSession = false;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    if (reqSessionId != 0u && mSportSessionId != 0u && reqSessionId != mSportSessionId) {
                        staleSession = true;
                    } else {
                        if (callerPid > 0 && callerPid != selfPid) {
                            mSportOwnerPid = callerPid;
                            mLastSportOwnerCheckMs = nowMs;
                        }
                        if (ownerBinder && !mSportOwnerBinder) {
                            mSportOwnerBinder = ownerBinder;
                        }
                        if (actionType == 1u /*SPORT_PAUSE*/) {
                            if (!mSportPaused) {
                                pauseSportActiveClockLocked(nowMs);
                            }
                            mSportPaused = true;
                            mSportPausedSinceMs = nowMs;
                            mSensorConfigDirty = true;
                        } else if (actionType == 2u /*SPORT_RESUME*/) {
                            mSportPaused = false;
                            mSportPausedSinceMs = 0;
                            mSportOffWristPaused = (mHasOffbody && mOnWristState == 0u);
                            mSportOffWristSinceMs = mSportOffWristPaused ? nowMs : 0;
                            if (!mSportOffWristPaused && mSportStartMs == 0) {
                                mSportStartMs = nowMs;
                            }
                            mLastSportSensorPushMs = nowMs;
                            mSensorConfigDirty = true;
                        }
                    }
                }
                if (staleSession) {
                    ALOGW("SensorHubBridge: ignoring stale SportControl(2181) action=%llu reqSid=%llu",
                          static_cast<unsigned long long>(actionType),
                          static_cast<unsigned long long>(reqSessionId));
                    return true;
                }
                ALOGI("SensorHubBridge: SportControl(2181) action=%llu -> paused=%d",
                      static_cast<unsigned long long>(actionType), (actionType == 1u) ? 1 : 0);
                wakeSensorLooper();
                return true;
            }
            case kMcuMsgSportStopReq: {  // 2189 -> 2190: Sports$SportStopRequest -> Sports$SportStopResponse
                uint64_t stopReason = 0;
                uint64_t reqSessionId = 0;
                (void)pbFindVarintField(payload.data(), payload.size(), 5u, &stopReason);
                (void)pbFindVarintField(payload.data(), payload.size(), 7u, &reqSessionId);
                uint32_t dynCal = 0u;
                bool staleSession = false;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    if (reqSessionId != 0u && mSportSessionId != 0u && reqSessionId != mSportSessionId) {
                        staleSession = true;
                    } else {
                        if (!mSportPaused && !mSportOffWristPaused) {
                            pauseSportActiveClockLocked(nowMs);
                        }
                        mSportActive = false;
                        mSportPaused = false;
                        mSportOffWristPaused = false;
                        mSportPausedSinceMs = 0;
                        mSportOffWristSinceMs = 0;
                        mSportOwnerPid = 0;
                        mSportOwnerBinder.clear();
                        mSportSessionId = 0u;
                        mLastSportOwnerCheckMs = 0;
                        mSportPreWarmDeadlineMs = 0;
                        const uint32_t workoutSec =
                            static_cast<uint32_t>(std::min<int64_t>(86400LL, mSportAccumActiveMs / 1000LL));
                        dynCal = static_cast<uint32_t>(std::lround(mSportCaloriesAccum));
                        mSportCaloriesAccum = 0.0;
                        mSportStartMs = 0;
                        mSportAccumActiveMs = 0;
                        if (workoutSec > 0u || dynCal > 0u) {
                            mDailyWorkoutSec = std::min<uint32_t>(86400u, mDailyWorkoutSec + workoutSec);
                            mDailySportCalories = std::min<uint32_t>(20000u, mDailySportCalories + dynCal);
                            mActiveHoursMask |= (1u << localHourOfDay());
                            if (mHealthPersistenceEnabled) {
                                saveHealthStateLocked(nowMs);
                            }
                        }
                        mSensorConfigDirty = true;
                    }
                }
                if (staleSession) {
                    ALOGW("SensorHubBridge: ignoring stale SportStopRequest(2189) reqSid=%llu",
                          static_cast<unsigned long long>(reqSessionId));
                    return true;
                }
                ALOGI("SensorHubBridge: SportStopRequest(2189) reason=%llu cal=%u -> SportStopResponse(2190)",
                      static_cast<unsigned long long>(stopReason), dynCal);
                wakeSensorLooper();
                std::vector<uint8_t> resp;
                pbAppendUInt32(&resp, 1u, static_cast<uint32_t>(stopReason), true);  // stopReason_
                pbAppendUInt32(&resp, 2u, dynCal, true);                           // dynamicCal_
                scheduleDynamicResponseAsync(msgId, kMcuMsgSportStopResp, std::move(resp), 10u);
                return true;
            }
            case kMcuMsgSportCoachDataReq: {  // 2235 -> 2236: SportCoach$CoachData {5: isSupport=true}
                std::vector<uint8_t> coachResp;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    coachResp = mSportCoachData;
                }
                uint64_t sup = 0;
                if (!pbFindVarintField(coachResp.data(), coachResp.size(), 5u, &sup) || sup == 0u) {
                    pbAppendUInt32(&coachResp, 5u, 1u /*isSupport_=true*/, true);
                }
                scheduleDynamicResponseAsync(msgId, kMcuMsgSportCoachDataResp, std::move(coachResp), 10u);
                return true;
            }
            case kMcuMsgSportCoachDataSet: {  // 2237 -> save & echo 2236 SportCoach$CoachData
                std::vector<uint8_t> coachResp = payload;
                uint64_t sup = 0;
                if (!pbFindVarintField(coachResp.data(), coachResp.size(), 5u, &sup) || sup == 0u) {
                    pbAppendUInt32(&coachResp, 5u, 1u /*isSupport_=true*/, true);
                }
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    mSportCoachData = coachResp;
                }
                scheduleDynamicResponseAsync(msgId, kMcuMsgSportCoachDataResp, std::move(coachResp), 10u);
                return true;
            }
            case kMcuMsgSportCoachStatusReq: {  // 2239 -> 2240
                scheduleDynamicResponseAsync(msgId, kMcuMsgSportCoachStatusResp, {}, 10u);
                return true;
            }
            case kMcuMsgSportCoachPlanReq: {  // 2245 -> 2246
                scheduleDynamicResponseAsync(msgId, kMcuMsgSportCoachPlanResp, {}, 10u);
                return true;
            }
            case kMcuMsgSportWeeklyPlanReq: {  // 2247 -> 2248: SportCoach$WeeklyPlan
                std::vector<uint8_t> planResp;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    planResp = mSportWeeklyPlan;
                }
                scheduleDynamicResponseAsync(msgId, kMcuMsgSportWeeklyPlanResp, std::move(planResp), 10u);
                return true;
            }
            case kMcuMsgSportCourseListReq: {  // 2253 -> 2254: Sports$CourseList {3: isComplete=true}
                std::vector<uint8_t> resp;
                pbAppendUInt32(&resp, 3u, 1u /*isComplete_=true*/, true);
                scheduleDynamicResponseAsync(msgId, kMcuMsgSportCourseListResp, std::move(resp), 10u);
                return true;
            }
            case kMcuMsgSportFatMaxReq: {  // 2261 -> 2262: Sports$FatMaxDataResponse (aerobic HR zone target)
                std::vector<uint8_t> resp;
                pbAppendUInt32(&resp, 1u, 115u /*bestFatBurnHrMin_*/, true);
                pbAppendUInt32(&resp, 2u, 145u /*bestFatBurnHrMax_*/, true);
                pbAppendUInt32(&resp, 3u, 130u /*fatMaxBpm_*/, true);
                scheduleDynamicResponseAsync(msgId, kMcuMsgSportFatMaxResp, std::move(resp), 10u);
                return true;
            }
            // =========================================================================
            // X3 (OWW261) Wrist Temperature detail/state, Background Health Switches,
            // Sleep Apnea (HeyOsa), Password Sync, BmSwitchToMcu, and HeySafety
            // =========================================================================
            case kMcuMsgTempDetailReq: {  // 15875 -> 15876: TemperatureStatsDetailFetcher (pure passive detail read)
                uint64_t reqStart = 0u;
                (void)pbFindVarintField(payload.data(), payload.size(), 1u, &reqStart);
                std::vector<SkinTempRecordItem> items;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    for (const auto& rec : mSkinTempRecords) {
                        if (rec.tsSec >= reqStart) items.push_back(rec);
                    }
                }
                scheduleDynamicResponseAsync(msgId, kMcuMsgTempDetailResp,
                                             encodeTemperatureStatsPacketProto(items),
                                             kDefaultResponseDelayMs);
                return true;
            }
            case kMcuMsgTempStateSet: {  // 15881: Temperature$TemperatureState {1:symptoms, 2:behaviors}
                uint64_t symptoms = 0u, behaviors = 0u;
                (void)pbFindVarintField(payload.data(), payload.size(), 1u, &symptoms);
                (void)pbFindVarintField(payload.data(), payload.size(), 2u, &behaviors);
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    mCurTempSymptoms = static_cast<uint32_t>(symptoms);
                    mCurTempBehaviors = static_cast<uint32_t>(behaviors);
                    if (!mSkinTempRecords.empty()) {
                        mSkinTempRecords.back().symptoms = mCurTempSymptoms;
                        mSkinTempRecords.back().behaviors = mCurTempBehaviors;
                    }
                    if (mHealthPersistenceEnabled) {
                        saveHealthStateLocked(nowMs);
                    }
                }
                ALOGI("SensorHubBridge: TemperatureState updated (symptoms=%llu behaviors=%llu)",
                      static_cast<unsigned long long>(symptoms),
                      static_cast<unsigned long long>(behaviors));
                return true;
            }
            case kMcuMsgHealthSwitchSet: {  // 16129 -> 16130: HealthSwitchFetcher Settings$HostSet
                const ParsedHealthSwitchUpdate sw =
                    parseHealthSwitchMcuSet(payload.data(), payload.size());
                bool wake = false;
                bool persist = false;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    if (sw.hasStepGoal && sw.stepGoal >= 1000u && sw.stepGoal <= 100000u) {
                        mStepGoal = sw.stepGoal;
                        persist = true;
                    }
                    if (sw.hasCalorieGoal && sw.calorieGoal >= 50u && sw.calorieGoal <= 10000u) {
                        mCalorieGoal = sw.calorieGoal;
                        persist = true;
                    }
                    if (sw.hasExerciseGoal && sw.exerciseGoal >= 5u && sw.exerciseGoal <= 600u) {
                        mExerciseGoal = sw.exerciseGoal;
                        persist = true;
                    }
                    if (sw.hasActiveGoal && sw.activeGoal >= 1u && sw.activeGoal <= 24u) {
                        mActiveHourGoal = sw.activeGoal;
                        persist = true;
                    }
                    if (sw.hasHr) {
                        mBgHrEnabled = sw.hrEnable;
                        if (!mBgHrEnabled) {
                            mBgHrProbeActive = false;
                            mBgHrProbeDeadlineMs = 0;
                        }
                        wake = true;
                    }
                    if (sw.hasStress) {
                        mBgStressEnabled = sw.stressEnable;
                        if (!mBgStressEnabled) {
                            mBgStressProbeActive = false;
                            mBgStressProbeDeadlineMs = 0;
                        }
                        wake = true;
                    }
                    if (sw.hasRem) {
                        mBgTempEnabled = sw.remEnable;
                        if (!mBgTempEnabled) {
                            mBgTempProbeActive = false;
                            mBgTempProbeDeadlineMs = 0;
                        }
                        wake = true;
                    }
                    if (sw.hasOsa) {
                        mBgOsaEnabled = sw.osaEnable;
                        mOsaMeasure = sw.osaEnable;
                        if (!mBgOsaEnabled && !mBgSpo2Enabled) {
                            mBgSpo2ProbeActive = false;
                            mBgSpo2ProbeDeadlineMs = 0;
                        }
                        wake = true;
                    }
                    if (sw.hasAllSpo2) {
                        mBgSpo2Enabled = sw.allSpo2Enable;
                        if (!mBgSpo2Enabled && !mBgOsaEnabled) {
                            mBgSpo2ProbeActive = false;
                            mBgSpo2ProbeDeadlineMs = 0;
                        }
                        wake = true;
                    }
                    if (wake) {
                        mSensorConfigDirty = true;
                        persist = true;
                    }
                    if (persist && mHealthPersistenceEnabled) {
                        saveHealthStateLocked(nowMs);
                    }
                }
                ALOGI("SensorHubBridge: HealthSwitch(16129 HostSet) hr=%d(%d) rem=%d(%d) osa=%d(%d) spo2=%d(%d) goals=[%u,%u,%u,%u]",
                      sw.hasHr ? 1 : 0, sw.hrEnable ? 1 : 0,
                      sw.hasRem ? 1 : 0, sw.remEnable ? 1 : 0,
                      sw.hasOsa ? 1 : 0, sw.osaEnable ? 1 : 0,
                      sw.hasAllSpo2 ? 1 : 0, sw.allSpo2Enable ? 1 : 0,
                      sw.hasStepGoal ? sw.stepGoal : 0u,
                      sw.hasCalorieGoal ? sw.calorieGoal : 0u,
                      sw.hasExerciseGoal ? sw.exerciseGoal : 0u,
                      sw.hasActiveGoal ? sw.activeGoal : 0u);
                if (wake) wakeSensorLooper();
                scheduleDynamicResponseAsync(msgId, kMcuMsgHealthSwitchAck,
                                             std::vector<uint8_t>({0x08u, 0x00u}), 10u);
                return true;
            }
            case kMcuMsgHealthAllSwReq: {  // 16133 -> 16134: Settings$McuAllSw boot sync
                std::vector<uint8_t> proto;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    proto = encodeMcuAllSwProto(
                        mStepGoal, mCalorieGoal, mExerciseGoal, mActiveHourGoal,
                        mBgHrEnabled, mBgStressEnabled, mBgOsaEnabled,
                        mBgTempEnabled, mBgSpo2Enabled);
                }
                scheduleDynamicResponseAsync(msgId, kMcuMsgHealthAllSwResp, std::move(proto), 10u);
                return true;
            }
            case kMcuMsgSleepRestSettingsReq: {  // 16137 -> 16138: Sleep$SleepRestSettings
                scheduleDynamicResponseAsync(msgId, kMcuMsgSleepRestSettingsResp, {}, 10u);
                return true;
            }
            case kMcuMsgOsaActiveQueryReq: {  // 17671 -> 17672: HeyOsa OsaBinderImpl.queryActive()
                std::vector<uint8_t> stateProto;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    mOsaActive = true;
                    mOsaStatement = true;
                    mOsaPermission = true;
                    stateProto = encodeOsaStateProto(mOsaStatement, mOsaPermission, mOsaActive, mOsaMeasure);
                    if (mHealthPersistenceEnabled) {
                        saveHealthStateLocked(nowMs);
                    }
                }
                ALOGI("SensorHubBridge: HeyOsa queryActive(17671) -> OsaActive(17672 state=1 err=0)");
                scheduleDynamicResponseAsync(msgId, kMcuMsgOsaActiveQueryResp,
                                             encodeOsaActiveProto(1u /*active*/, 0u /*OK*/), 0);
                scheduleDynamicResponseAsync(kMcuMsgOsaStateReq, kMcuMsgOsaStateResp,
                                             std::move(stateProto), 10u);
                return true;
            }
            case kMcuMsgOsaStateSet: {  // 17669 -> 17668: HeyOsa OsaBinderImpl.setUiState()
                uint64_t f1 = 0u, f2 = 0u, f3 = 0u, f4 = 0u;
                (void)pbFindVarintField(payload.data(), payload.size(), 1u, &f1);
                (void)pbFindVarintField(payload.data(), payload.size(), 2u, &f2);
                (void)pbFindVarintField(payload.data(), payload.size(), 3u, &f3);
                (void)pbFindVarintField(payload.data(), payload.size(), 4u, &f4);
                std::vector<uint8_t> stateProto;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    mOsaStatement = (f1 != 0u);
                    mOsaPermission = (f2 != 0u);
                    mOsaActive = (f3 != 0u);
                    mOsaMeasure = (f4 != 0u);
                    mBgOsaEnabled = mOsaMeasure;
                    if (!mBgOsaEnabled && !mBgSpo2Enabled) {
                        mBgSpo2ProbeActive = false;
                        mBgSpo2ProbeDeadlineMs = 0;
                    }
                    mSensorConfigDirty = true;
                    stateProto = encodeOsaStateProto(mOsaStatement, mOsaPermission, mOsaActive, mOsaMeasure);
                    if (mHealthPersistenceEnabled) {
                        saveHealthStateLocked(nowMs);
                    }
                }
                ALOGI("SensorHubBridge: HeyOsa setUiState(17669) stmt=%llu perm=%llu act=%llu meas=%llu",
                      static_cast<unsigned long long>(f1), static_cast<unsigned long long>(f2),
                      static_cast<unsigned long long>(f3), static_cast<unsigned long long>(f4));
                wakeSensorLooper();
                scheduleDynamicResponseAsync(msgId, kMcuMsgOsaStateResp, std::move(stateProto), 10u);
                return true;
            }
            case kMcuMsgOsaStateReq: {  // 17667 -> 17668: Osa$OsaState
                std::vector<uint8_t> stateProto;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    stateProto = encodeOsaStateProto(mOsaStatement, mOsaPermission, mOsaActive, mOsaMeasure);
                }
                scheduleDynamicResponseAsync(msgId, kMcuMsgOsaStateResp, std::move(stateProto), 10u);
                return true;
            }
            case kMcuMsgOsaDataReq: {  // 17665 -> 17666: Osa$OsaData (real overnight SpO2-derived only)
                std::vector<uint8_t> dataProto;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    const uint32_t level = (mOsaDesatEvents == 0u) ? 0u
                                         : (mOsaDesatEvents <= 2u) ? 1u
                                         : (mOsaDesatEvents <= 5u) ? 2u : 3u;
                    const uint32_t ts = mOsaDetails.empty() ? nowSec : mOsaDetails.back().first;
                    dataProto = encodeOsaDataProto(ts, level, level, mOsaDetails);
                }
                scheduleDynamicResponseAsync(msgId, kMcuMsgOsaDataResp, std::move(dataProto), 10u);
                return true;
            }
            case kMcuMsgSleepBreathDetailReq: {  // 2563 -> 2564: SleepBreathDetailFetcher SensorOsa$SensorOsaPacket
                uint64_t reqStart = 0u;
                (void)pbFindVarintField(payload.data(), payload.size(), 1u, &reqStart);
                std::vector<uint8_t> pkt;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    std::vector<std::pair<uint32_t, uint32_t>> items;
                    for (const auto& it : mOsaBreathItems) {
                        if (it.first >= reqStart) items.push_back(it);
                    }
                    pbAppendUInt32(&pkt, 1u, 0u, true);  // hasMore = false
                    if (!items.empty()) {
                        const uint32_t baseMin = (items.front().first / 60u) * 60u;
                        pbAppendUInt32(&pkt, 2u, baseMin, true);              // startTime_
                        pbAppendUInt32(&pkt, 3u, items.back().first, true);   // endTime_
                        for (const auto& it : items) {
                            std::vector<uint8_t> sub;
                            const uint32_t offMin = (it.first >= baseMin) ? ((it.first - baseMin) / 60u) : 0u;
                            pbAppendUInt32(&sub, 1u, offMin, true);     // minOffset_
                            pbAppendUInt32(&sub, 2u, it.second, true);  // state_
                            pbAppendBytes(&pkt, 4u, sub);               // data_
                        }
                    }
                }
                scheduleDynamicResponseAsync(msgId, kMcuMsgSleepBreathDetailResp,
                                             std::move(pkt), kDefaultResponseDelayMs);
                return true;
            }
            case kMcuMsgPasswordSyncReq: {  // 3347 -> 3348: PasswordSetActivity / PasswordSetSyncMcuActivity ACK
                ALOGI("SensorHubBridge: PasswordSync(3347, %zu B) -> immediate ACK(3348, status=0)",
                      payload.size());
                scheduleDynamicResponseAsync(msgId, kMcuMsgPasswordSyncResp,
                                             std::vector<uint8_t>({0x08u, 0x00u}), 0);
                return true;
            }
            case kMcuMsgBmSwitchReq: {  // 28161 -> 28162: BmSwitchToMcu (no BES2700 MCU on SM-L705F)
                // Reply immediately (0ms) with ackResult=1 (fail) so BmSwitchToMcu exits cleanly
                // without stalling 3x1.5s or shutting down the AP display.
                ALOGI("SensorHubBridge: BmSwitchToMcu(28161) -> immediate ackResult=1(28162) keeping AP active");
                scheduleDynamicResponseAsync(msgId, kMcuMsgBmSwitchResp,
                                             encodeBmSwitchResponseProto(1u), 0);
                return true;
            }
            case kMcuMsgBmSwitchSuccessReq: {  // 28163 -> 28164: BmSwitchToMcu completion ACK
                scheduleDynamicResponseAsync(msgId, kMcuMsgBmSwitchSuccessResp, {}, 0);
                return true;
            }
            case kMcuMsgSafetyPrepareRsp: {  // 17165 (67:13): HeySafety SafetyMcuService prepare ACK
                uint64_t res = 0u;
                (void)pbFindVarintField(payload.data(), payload.size(), 1u, &res);
                ALOGI("SensorHubBridge: HeySafety SafetyPrepareRsp(17165) result=%llu",
                      static_cast<unsigned long long>(res));
                return true;
            }
            default:
                return false;
        }
    }

    void onEcgLeadEvent(bool leadOn) {
        const int curLead = leadOn ? 1 : 0;
        bool shouldPush = false;
        {
            std::lock_guard<std::mutex> lk(mSensorLock);
            mLiveEcgLeadOn = curLead;
            if (mAssessmentLeadWatchActive && curLead != mLastReportedEcgLeadOn) {
                mLastReportedEcgLeadOn = curLead;
                shouldPush = true;
            }
        }
        if (shouldPush) {
            const uint64_t nowWallMs = static_cast<uint64_t>(wallClockSec()) * 1000ULL;
            ALOGI("SensorHubBridge: live ECG lead-on event from oww_sensors_bridge -> %d (MCU %d)",
                  curLead, kMcuMsgEcgLeadOnResp);
            scheduleDynamicResponseAsync(kMcuMsgAssessmentPwvReq, kMcuMsgEcgLeadOnResp,
                                         encodeEcgLeadOnStatusProto(static_cast<uint32_t>(curLead), nowWallMs), 0);
        }
    }

    void setOpticalHwStateForTest(bool loopRunning, bool opticalActualOn) {
        {
            std::lock_guard<std::mutex> lk(mSensorLock);
            mSensorLoopRunning = loopRunning;
            mOpticalHwActualOn = opticalActualOn;
            if (loopRunning) mAfeReconciledGen = mAfeRequestGen;
        }
    }

    uint8_t onAfeEcgActiveEvent(bool active) {
        const int64_t nowMs = monotonicMs();
        bool changed = false;
        uint64_t reqGen = 0u;
        bool loopRunning = false;
        {
            std::lock_guard<std::mutex> lk(mSensorLock);
            // Retries of ON refer to the same ownership transition. Only a new
            // transition invalidates an already completed sensor-loop pass.
            if (mBridgeAfeEcgActive != active) ++mAfeRequestGen;
            reqGen = mAfeRequestGen;
            loopRunning = mSensorLoopRunning;
            if (mBridgeAfeEcgActive != active) {
                mBridgeAfeEcgActive = active;
                changed = true;
                if (active) {
                    // Immediately suspend any background optical probes and defer any active SpO2
                    // so AFE4510S never experiences concurrent ECG + SpO2/HRV contention (Nanohub Silent Reset).
                    mBgHrProbeActive = false;
                    mBgStressProbeActive = false;
                    mBgSpo2ProbeActive = false;
                    mSpo2PostEcgRefreshActive = false;
                    mSpo2PostEcgRefreshActiveDeadlineMs = 0;
                    if (mSpo2MeasureActive) {
                        mSpo2DeferredForAfe = true;
                        const int64_t minDefDeadline = nowMs + kSpo2MeasureMaxDurationMs + 75000LL;
                        if (mSpo2MeasureDeadlineMs < minDefDeadline) {
                            mSpo2MeasureDeadlineMs = minDefDeadline;
                        }
                    }
                } else {
                    mLastAfeEcgOffMs = nowMs;
                }
                mSensorConfigDirty = true;
            }
            // Fast-path cold-start grant: if the worker loop is live, zero optical sensors are
            // actually ON, and no optical transition is in flight, AFE4510S is already guaranteed idle.
            if (active && mSensorLoopRunning && mBridgeAfeEcgActive && mAfeRequestGen == reqGen &&
                !mOpticalHwActualOn && !mOpticalTransitionInFlight) {
                mAfeReconciledGen = reqGen;
            }
        }
        if (changed || (active && loopRunning)) {
            if (changed) {
                ALOGI("SensorHubBridge: AFE4510S ECG active event -> %s (reqGen=%llu, mutually excluding SemSensor SpO2/HRV)",
                      active ? "ON" : "OFF", static_cast<unsigned long long>(reqGen));
            }
            wakeSensorLooper();
        }
        if (!active) {
            return kDccAfeAckOk;
        }
        // Never wait in the socket listener for SensorService to call back into
        // the HAL. BUSY keeps ECG off until the sensor loop confirms this generation.
        std::lock_guard<std::mutex> lk(mSensorLock);
        if (!mSensorLoopRunning || !mBridgeAfeEcgActive || mAfeRequestGen != reqGen ||
            mAfeReconciledGen != reqGen || mOpticalHwActualOn) {
            return kDccAfeAckBusy;
        }
        return kDccAfeAckOk;
    }

    // Detects when HeyLauncher's Watchface is the focused top window with QuickCenter closed
    // so leaked FLAG_KEEP_SCREEN_ON from QuickCenterContentView (La8/l;.b -> La8/c0;.p(true))
    // or VideoViewWatchFaceEngine (TextureVideoView.setScreenOnWhilePlaying(true)) can be timed out
    // cleanly without touching any other app (Workouts, HR, SpO2, ECG, Settings, etc.).
    static bool isWatchfaceHoldingScreenIdle(const std::string& winDump,
                                             const std::string& quickCenterShow) {
        if (quickCenterShow == "1") {
            return false;
        }
        size_t pos = 0;
        bool sawCurrentFocus = false;
        while ((pos = winDump.find("mCurrentFocus=", pos)) != std::string::npos) {
            sawCurrentFocus = true;
            const size_t eol = winDump.find('\n', pos);
            const std::string line = (eol == std::string::npos)
                ? winDump.substr(pos)
                : winDump.substr(pos, eol - pos);
            if (line.find("com.heytap.wearable.launcher/com.heytap.wearable.launcher.Launcher") !=
                std::string::npos) {
                return true;
            }
            pos = (eol == std::string::npos) ? winDump.size() : (eol + 1u);
        }
        (void)sawCurrentFocus;
        return false;
    }

    void startWatchfaceIdleMonitor() {
        android::sp<DccStubService> self(this);
        std::thread([self]() {
            ALOGI("Started zero-idle-wakeup Watchface screen-off timeout monitor");
            DisplayOffWatcher dispWatch;

            auto notifyBtShimDisplayState = [](bool displayOff) -> bool {
                int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
                if (fd < 0) return false;
                struct sockaddr_un addr{};
                addr.sun_family = AF_UNIX;
                const size_t nlen = std::strlen(kOafDmBridgeSocketName);
                addr.sun_path[0] = '\0';
                std::memcpy(addr.sun_path + 1, kOafDmBridgeSocketName, nlen);
                const socklen_t alen = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + 1u + nlen);
                const uint8_t pkt[5] = {'G', 'W', 'D', 'P', static_cast<uint8_t>(displayOff ? 1u : 0u)};
                ssize_t sent = -1;
                do {
                    sent = sendto(fd, pkt, sizeof(pkt), MSG_NOSIGNAL,
                                  reinterpret_cast<const struct sockaddr*>(&addr), alen);
                } while (sent < 0 && errno == EINTR);
                close(fd);
                return (sent == static_cast<ssize_t>(sizeof(pkt)));
            };

            std::vector<int> inputFds;
            auto closeInputs = [&]() {
                for (int fd : inputFds) {
                    if (fd >= 0) close(fd);
                }
                inputFds.clear();
            };
            auto openInputs = [&]() {
                closeInputs();
                DIR* dir = opendir("/dev/input");
                if (!dir) return;
                while (struct dirent* ent = readdir(dir)) {
                    if (std::strncmp(ent->d_name, "event", 5) != 0) continue;
                    std::string path = std::string("/dev/input/") + ent->d_name;
                    int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
                    if (fd >= 0) {
                        inputFds.push_back(fd);
                        if (inputFds.size() >= 16u) break;
                    }
                }
                closedir(dir);
            };

            int64_t lastInputMs = monotonicMs();
            int64_t lastTimeoutReadMs = 0;
            int64_t cachedTimeoutMs = 15000LL;
            int64_t idleCheckIntervalMs = cachedTimeoutMs;
            bool wasDisplayOff = isDisplayOffGuardActive();
            int btDeliveredState = -1;
            int btPendingState = -1;
            int btRetryLeft = 0;
            auto syncBtShimDisplayState = [&](bool displayOff, bool forceTransition) {
                const int want = displayOff ? 1 : 0;
                if (forceTransition) {
                    /* Invalidate prior acknowledgement so a failed forced transition is always
                     * retried even if btDeliveredState previously matched want. */
                    btDeliveredState = -1;
                }
                if (forceTransition || btDeliveredState != want || btPendingState == want) {
                    if (notifyBtShimDisplayState(displayOff)) {
                        btDeliveredState = want;
                        btPendingState = -1;
                        btRetryLeft = 0;
                    } else {
                        btPendingState = want;
                        if (forceTransition) {
                            btRetryLeft = 4;
                        }
                    }
                }
            };
            // Publish initial display state exactly once from the same authoritative sample.
            syncBtShimDisplayState(wasDisplayOff, true);
            if (!wasDisplayOff) {
                openInputs();
                lastInputMs = monotonicMs();
            }

            for (;;) {
                dispWatch.ensureWatch();
                if (isDisplayOffGuardActive()) {
                    if (!wasDisplayOff) {
                        closeInputs();
                        wasDisplayOff = true;
                        // Immediately downshift any in-flight FAST_60S BLE adv burst to LOW_POWER.
                        syncBtShimDisplayState(true, true);
                        // Immediately notify SensorHubBridge so any lingering foreground UI
                        // optical/temp/baro sensor disables right away on screen-off.
                        self->wakeSensorLooper();
                    } else if (btPendingState == 1 && btRetryLeft > 0) {
                        --btRetryLeft;
                        syncBtShimDisplayState(true, false);
                    }
                    // Block with ZERO CPU wakeups (-1 infinite poll) once GWDP is delivered;
                    // bounded 1500 ms retry window only when BT listener was restarting.
                    const int ifd = dispWatch.fd();
                    if (ifd >= 0) {
                        dispWatch.ensureWatch();
                        if (!isDisplayOffGuardActive()) continue;
                        struct pollfd pfd{ifd, POLLIN, 0};
                        const int waitMs = (btPendingState == 1 && btRetryLeft > 0) ? 1500 : -1;
                        int rc = poll(&pfd, 1, waitMs);
                        if (rc > 0 && (pfd.revents & POLLIN)) {
                            (void)dispWatch.drainAndRefresh();
                        }
                    } else {
                        std::this_thread::sleep_for(std::chrono::seconds(5));
                    }
                    continue;
                }

                if (wasDisplayOff) {
                    wasDisplayOff = false;
                    // Upshift LOW_POWER BLE adv -> FAST_60S (or recover dead adv) when screen wakes.
                    syncBtShimDisplayState(false, true);
                    openInputs();
                    lastInputMs = monotonicMs();
                    lastTimeoutReadMs = 0;
                    idleCheckIntervalMs = cachedTimeoutMs;
                } else {
                    if (btPendingState == 0 && btRetryLeft > 0) {
                        --btRetryLeft;
                        syncBtShimDisplayState(false, false);
                    }
                    if (inputFds.empty()) {
                        openInputs();
                    }
                }

                const int64_t nowMs = monotonicMs();
                if (lastTimeoutReadMs == 0 || (nowMs - lastTimeoutReadMs) >= 120000LL) {
                    lastTimeoutReadMs = nowMs;
                    const std::string rawTo = readAndroidSetting("system", "screen_off_timeout");
                    if (!rawTo.empty()) {
                        char* endp = nullptr;
                        const long long parsed = std::strtoll(rawTo.c_str(), &endp, 10);
                        if (endp != rawTo.c_str() && parsed > 0) {
                            cachedTimeoutMs = std::max<int64_t>(5000LL, std::min<int64_t>(120000LL, parsed));
                            if (idleCheckIntervalMs < cachedTimeoutMs) {
                                idleCheckIntervalMs = cachedTimeoutMs;
                            }
                        }
                    }
                }

                const int64_t elapsedMs = nowMs - lastInputMs;
                if (elapsedMs < idleCheckIntervalMs) {
                    const int ifd = dispWatch.fd();
                    std::vector<struct pollfd> pfds;
                    pfds.reserve(inputFds.size() + 1u);
                    for (int fd : inputFds) {
                        pfds.push_back(pollfd{fd, POLLIN, 0});
                    }
                    if (ifd >= 0) {
                        pfds.push_back(pollfd{ifd, POLLIN, 0});
                    }
                    int waitMs = static_cast<int>(std::min<int64_t>(idleCheckIntervalMs - elapsedMs, 60000LL));
                    if (btPendingState == 0 && btRetryLeft > 0 && waitMs > 1500) {
                        waitMs = 1500;
                    }
                    const int prc = pfds.empty()
                        ? 0
                        : poll(pfds.data(), static_cast<nfds_t>(pfds.size()), waitMs);
                    if (pfds.empty()) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(waitMs));
                    } else if (prc > 0) {
                        bool sawInput = false;
                        uint8_t drain[512];
                        for (size_t i = 0; i < inputFds.size(); ++i) {
                            if (pfds[i].revents & POLLIN) {
                                while (read(inputFds[i], drain, sizeof(drain)) > 0) {}
                                sawInput = true;
                            }
                        }
                        if (ifd >= 0 && (pfds.back().revents & POLLIN)) {
                            dispWatch.drainAndRefresh();
                        }
                        if (sawInput) {
                            lastInputMs = monotonicMs();
                            idleCheckIntervalMs = cachedTimeoutMs;
                            // Coalesce high-rate (120Hz) touch swipe bursts with zero busy wakeups.
                            std::this_thread::sleep_for(std::chrono::milliseconds(250));
                            for (int fd : inputFds) {
                                while (read(fd, drain, sizeof(drain)) > 0) {}
                            }
                            lastInputMs = monotonicMs();
                        }
                    }
                    continue;
                }

                // Full idle timeout elapsed with zero input while display is still ON.
                const std::string qcShow = readAndroidSetting("global", "quick_center_show");
                std::string winDump;
                (void)runToolCapture({"/system/bin/dumpsys", "window", "displays"}, &winDump);
                if (winDump.find("mCurrentFocus=") == std::string::npos) {
                    winDump.clear();
                    (void)runToolCapture({"/system/bin/dumpsys", "window", "windows"}, &winDump);
                }
                if (isWatchfaceHoldingScreenIdle(winDump, qcShow)) {
                    ALOGI("WatchfaceIdleMonitor: Watchface idle %lld ms (timeout=%lld ms, qc=%s); calling IPowerManager.goToSleep(TIMEOUT)",
                          static_cast<long long>(elapsedMs),
                          static_cast<long long>(cachedTimeoutMs),
                          qcShow.empty() ? "0" : qcShow.c_str());
                    self->sleepDisplayForWatchfaceTimeout();
                    idleCheckIntervalMs = cachedTimeoutMs;
                } else {
                    // Non-watchface app (e.g. workout/video/charging) intentionally holds screen ON:
                    // back off dumpsys polling to 60s until next input or display toggle.
                    idleCheckIntervalMs = std::max<int64_t>(cachedTimeoutMs, 60000LL);
                }
                lastInputMs = monotonicMs();
            }
        }).detach();
    }

    void startSensorHubBridge() {
        android::sp<DccStubService> self(this);
        std::thread([self]() { self->sensorHubWorkerLoop(); }).detach();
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
            uint8_t buf[2048];
            for (;;) {
                sockaddr_un peer{};
                socklen_t peerLen = sizeof(peer);
                ssize_t n = recvfrom(fd, buf, sizeof(buf), 0,
                                     reinterpret_cast<sockaddr*>(&peer), &peerLen);
                if (n < 0) {
                    if (errno == EINTR) continue;
                    ALOGW("DCC event listener recvfrom() error errno=%d", errno);
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    continue;
                }
                uint8_t inCmd = 0u, inChan = 0u;
                const uint8_t* inPtr = nullptr;
                size_t inLen = 0u;
                if (parseOafInboundRequestPacket(buf, static_cast<size_t>(n),
                                                 &inCmd, &inChan, &inPtr, &inLen)) {
                    self->handleInboundOafRequest(inChan, inCmd, inPtr, inLen);
                    continue;
                }
                uint8_t evType = 0, evVal = 0;
                uint32_t evSeq = 0u;
                bool hasSeq = false;
                std::string bleMac, btMac;
                if (!parseDccEventPacket(buf, static_cast<size_t>(n), &evType, &evVal,
                                         &bleMac, &btMac, &evSeq, &hasSeq)) {
                    ALOGW("DCC event listener ignored malformed datagram (n=%zd)", n);
                    continue;
                }
                if (evType == kDccEventTypeAncs) {
                    self->onAncsStateEvent(evVal != 0u, bleMac, btMac, true);
                } else if (evType == kDccEventTypeOafLink) {
                    const bool conn = (evVal & 0x01u) != 0u;
                    const bool isRfcomm = (evVal & 0x02u) != 0u;
                    self->onOafLinkStateEvent(conn, bleMac, btMac, isRfcomm, true);
                } else if (evType == kDccEventTypeEcgLead) {
                    self->onEcgLeadEvent(evVal != 0u);
                } else if (evType == kDccEventTypeAfeEcgActive) {
                    const uint8_t ackStatus = self->onAfeEcgActiveEvent(evVal != 0u);
                    if (hasSeq && peerLen > static_cast<socklen_t>(offsetof(sockaddr_un, sun_path))) {
                        uint8_t ackPkt[10];
                        buildDccEventAckPacket(evType, ackStatus, evSeq, ackPkt);
                        ssize_t snt = sendto(fd, ackPkt, sizeof(ackPkt), MSG_NOSIGNAL | MSG_DONTWAIT,
                                             reinterpret_cast<const sockaddr*>(&peer), peerLen);
                        if (snt != static_cast<ssize_t>(sizeof(ackPkt))) {
                            ALOGW("DCC event listener AFE ACK sendto() failed (seq=%u status=%u snt=%zd errno=%d)",
                                  evSeq, static_cast<unsigned>(ackStatus), snt, errno);
                        }
                    }
                }
            }
        }).detach();
    }

    // Native A.319 OOBE completion watchdog (preserves stock platform-signed HeySetupWizard.apk!).
    // On A.319, ContinueAndSetSyncActivity.j() writes Settings.Global.device_provisioned=1 after
    // real pairing + sync succeeds (action25), then waits for settings_success.mp4 onCompletion()
    // before invoking d() -> k() + h() + La1/n.e(cr, false). When c2.android.avc.decoder stalls
    // on SM-L705F, onCompletion() never fires and OOBE stays stuck forever (device_provisioned=1,
    // user_setup_complete=0). If that exact post-sync state persists for >= 3s, emit native
    // wear:oobe cmd=10 CapabilitySync and execute the exact native k()+h()+La1/n.e(cr, false)
    // transition (setup_wizard_skip_state=0), then launch HeyLauncher and re-sync link state.
    void startOobeCompletionWatchdog() {
        android::sp<DccStubService> self(this);
        std::thread([self]() {
            ALOGI("Started A.319 OOBE completion & continuous post-OOBE UX/connection monitor");
            bool nudgedLauncherIosMode = false;
            int lastSyncedAncs = -1;
            int lastSyncedOaf = -1;

            auto syncLiveOafState = [&](const char* reason, bool forceBroadcast) {
                const bool shimOaf = self->isOafLinkConnected();
                const bool shimAncs = self->isAncsConnected();
                const std::string linkStatus = readAndroidSetting("secure", "device_accessory_link_status");
                const bool hasLinkStatusUp = (linkStatus.find("_1") != std::string::npos);
                const bool liveOaf = shimOaf || shimAncs ||
                    (!self->hasSeenOafLinkEvent() && !self->hasSeenAncsEvent() && hasLinkStatusUp);

                const std::string curLink = readAndroidSetting("system", "link_service_device_connection_state");
                const std::string wantLink = liveOaf ? "1" : "0";
                const int oafInt = liveOaf ? 1 : 0;
                if (curLink != wantLink || oafInt != lastSyncedOaf) {
                    self->syncOafLinkStateSetting(liveOaf);
                    lastSyncedOaf = oafInt;
                    ALOGI("Post-OOBE monitor (%s): synced OAF link_state=%d (shimOaf=%d, linkStatus=%s)",
                          reason, oafInt, shimOaf ? 1 : 0,
                          linkStatus.empty() ? "<empty>" : linkStatus.c_str());
                }
                if (liveOaf) {
                    (void)self->flushOafTxRetryQueue();
                    if (!nudgedLauncherIosMode) {
                        const std::string cap = readAndroidSetting("secure", "phone_linkage_capacity");
                        if (cap == "2") {
                            (void)writeAndroidSetting("global", "device_provisioned", "1");
                            nudgedLauncherIosMode = true;
                            ALOGI("Post-OOBE monitor (%s): nudged device_provisioned=1 for HeyLauncher iOS link observer",
                                  reason);
                        }
                    }
                }

                // Never fabricate iOS ancs_connect=1 or broadcast 7216 when no genuine ANCS
                // session has ever been reported.
                if (!self->hasSeenAncsEvent()) {
                    return;
                }
                const std::string curAncs = readAndroidSetting("global", "ancs_connect");
                const std::string wantAncs = shimAncs ? "1" : "0";
                const bool ancsDrift = (curAncs != wantAncs);
                const int ancsInt = shimAncs ? 1 : 0;
                if (forceBroadcast || ancsDrift || ancsInt != lastSyncedAncs) {
                    if (shimAncs) {
                        std::string bleHint;
                        const size_t underPos = linkStatus.find('_');
                        if (underPos == 17u) {
                            bleHint = linkStatus.substr(0, 17u);
                        }
                        self->syncPrimaryIosAddressesFromSettings(bleHint, std::string());
                    }
                    self->syncConnectionStateSettings(shimAncs);
                    std::vector<uint8_t> buf = self->buildCurrentAncsProto(shimAncs);
                    ALOGI("Post-OOBE monitor (%s): synced ANCS=%d (drift=%d) -> MCU 7216 (%zu B)",
                          reason, ancsInt, ancsDrift ? 1 : 0, buf.size());
                    self->scheduleDynamicResponseAsync(7215, 7216, std::move(buf), 0);
                    lastSyncedAncs = ancsInt;
                }
            };

            auto runContinuousPostOobeLoop = [&]() {
                self->ensurePostOobeUxUnlocked("boot");
                self->syncGestureAndModeSettings("boot");
                syncLiveOafState("boot", true);
                // Fast cold-start guard (9 x 5s = 45s) catches HeyLauncher's guide reset,
                // then drop to display-gated 120s cadence with ZERO CPU/subprocess wakeups while screen is off.
                for (int fast = 0; fast < 9; ++fast) {
                    std::this_thread::sleep_for(std::chrono::seconds(5));
                    if (!isDisplayOffGuardActive()) {
                        self->ensurePostOobeUxUnlocked("post-boot");
                        self->syncGestureAndModeSettings("post-boot");
                        syncLiveOafState("post-boot", false);
                    }
                }
                DisplayOffWatcher dispWatch;
                bool wasDisplayOff = false;
                int64_t lastMonitorMs = monotonicMs();
                for (;;) {
                    dispWatch.ensureWatch();
                    const int ifd = dispWatch.fd();
                    if (isDisplayOffGuardActive()) {
                        if (!wasDisplayOff) {
                            wasDisplayOff = true;
                            // Sync Sleep Mode / Lift-to-Wake ONE final time right as screen turns off so
                            // toggling Sleep Mode in QuickCenter before sleeping always takes effect immediately.
                            self->syncGestureAndModeSettings("display-off");
                        }
                        // Sleep with zero cmd-settings wakeups while screen is off (especially overnight).
                        if (ifd >= 0) {
                            dispWatch.ensureWatch();
                            if (!isDisplayOffGuardActive()) continue;
                            struct pollfd pfd{ifd, POLLIN, 0};
                            int rc = poll(&pfd, 1, -1);
                            if (rc > 0 && (pfd.revents & POLLIN)) {
                                (void)dispWatch.drainAndRefresh();
                            }
                        } else {
                            std::this_thread::sleep_for(std::chrono::seconds(60));
                        }
                        continue;
                    }
                    if (wasDisplayOff) {
                        wasDisplayOff = false;
                        self->ensurePostOobeUxUnlocked("display-on");
                        self->syncGestureAndModeSettings("display-on");
                        syncLiveOafState("display-on", false);
                        lastMonitorMs = monotonicMs();
                    }
                    const int64_t nowMs = monotonicMs();
                    const int64_t elapsedMs = nowMs - lastMonitorMs;
                    const int waitMs = (elapsedMs >= 120000LL)
                        ? 120000
                        : static_cast<int>(std::max<int64_t>(1000LL, 120000LL - elapsedMs));
                    if (ifd >= 0) {
                        struct pollfd pfd{ifd, POLLIN, 0};
                        int rc = poll(&pfd, 1, waitMs);
                        if (rc > 0 && (pfd.revents & POLLIN)) {
                            dispWatch.drainAndRefresh();
                        }
                    } else {
                        std::this_thread::sleep_for(std::chrono::milliseconds(waitMs));
                    }
                    const int64_t afterMs = monotonicMs();
                    if (!isDisplayOffGuardActive() && (afterMs - lastMonitorMs) >= 120000LL) {
                        lastMonitorMs = afterMs;
                        self->ensurePostOobeUxUnlocked("monitor");
                        self->syncGestureAndModeSettings("monitor");
                        syncLiveOafState("monitor", false);
                    }
                }
            };

            DisplayOffWatcher preOobeDispWatch;
            int stuckSeconds = 0;
            for (;;) {
                if (stuckSeconds == 0 && isDisplayOffGuardActive()) {
                    preOobeDispWatch.ensureWatch();
                    // Re-check after attaching inotify watch to eliminate display-ON TOCTOU hang.
                    if (!isDisplayOffGuardActive()) continue;
                    const int pfdFd = preOobeDispWatch.fd();
                    if (pfdFd >= 0) {
                        struct pollfd pfd{pfdFd, POLLIN, 0};
                        int rc = poll(&pfd, 1, -1);
                        if (rc > 0 && (pfd.revents & POLLIN)) {
                            (void)preOobeDispWatch.drainAndRefresh();
                        }
                    } else {
                        std::this_thread::sleep_for(std::chrono::seconds(10));
                    }
                    continue;
                }
                std::this_thread::sleep_for(std::chrono::seconds(1));
                std::string setupComplete = readAndroidSetting("secure", "user_setup_complete");
                if (setupComplete == "1") {
                    ALOGI("OOBE watchdog: user_setup_complete=1; entering continuous post-OOBE monitor");
                    runContinuousPostOobeLoop();
                    return;
                }
                std::string devProv = readAndroidSetting("global", "device_provisioned");
                if (devProv == "1") {
                    stuckSeconds++;
                    if (stuckSeconds == 1) {
                        ALOGI("OOBE watchdog: device_provisioned=1 while user_setup_complete=%s; awaiting native onCompletion",
                              setupComplete.empty() ? "0" : setupComplete.c_str());
                    }
                    if (stuckSeconds >= 3) {
                        ALOGI("OOBE watchdog: ContinueAndSetSyncActivity stalled %ds after device_provisioned=1; executing native k()+h() completion",
                              stuckSeconds);
                        (void)forwardDmPayloadToOafBridge(0, 10u,
                                                          kOobeFinishCapSyncProto,
                                                          sizeof(kOobeFinishCapSyncProto),
                                                          nullptr,
                                                          kOafBridgeChanOobe);

                        const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch()).count();
                        (void)writeAndroidSetting("global", "user_setup_click", "1");
                        (void)writeAndroidSetting("global", "oobe_complete_time", std::to_string(nowMs));
                        (void)writeAndroidSetting("secure", "user_setup_complete", "1");
                        (void)writeAndroidSetting("secure", "tv_user_setup_complete", "1");
                        (void)writeAndroidSetting("secure", "setup_wizard_skip_state", "0");
                        self->ensurePostOobeUxUnlocked("oobe-exit");

                        (void)runToolCapture({"/system/bin/cmd", "package", "disable",
                                              "com.heytap.wearable.oobe/com.heytap.wearable.oobe.activity.SplashActivity"});
                        (void)runToolCapture({"/system/bin/cmd", "package", "disable", "com.heytap.wearable.oobe"});
                        (void)runToolCapture({"/system/bin/cmd", "activity", "start-activity",
                                              "-n", "com.heytap.wearable.launcher/com.heytap.wearable.launcher.Launcher",
                                              "-f", "0x10000000",
                                              "--ez", "extra_show_watch", "true"});
                        ALOGI("OOBE watchdog: completed native exit to HeyLauncher (oobe_complete_time=%lld)",
                              static_cast<long long>(nowMs));

                        runContinuousPostOobeLoop();
                        return;
                    }
                } else {
                    stuckSeconds = 0;
                }
            }
        }).detach();
    }

    ~DccStubService() override {
        stopDispatchWorker();
        {
            std::lock_guard<std::mutex> lock(mRingLock);
            for (int& fd : mPeerRing) {
                if (fd >= 0) {
                    close(fd);
                    fd = -1;
                }
            }
        }
        int wfd = mWakeEventFd.exchange(-1, std::memory_order_acq_rel);
        if (wfd >= 0) {
            close(wfd);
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

    void wakeSensorLooper() {
        const int fd = mWakeEventFd.load(std::memory_order_acquire);
        if (fd >= 0) {
            const uint64_t one = 1u;
            (void)write(fd, &one, sizeof(one));
        }
    }

    void wakeDisplayIfSleeping() {
        android::sp<android::IServiceManager> sm = android::defaultServiceManager();
        if (!sm) return;
        android::sp<android::IBinder> pwr = sm->checkService(android::String16("power"));
        if (!pwr) return;

        // Check IPowerManager::isInteractive() (tx 16) first so we never spam wakeUp when awake.
        {
            android::Parcel req, rep;
            req.writeInterfaceToken(android::String16(kPowerManagerDesc));
            if (pwr->transact(kPowerTxIsInteractive, req, &rep, 0) == android::OK) {
                if (rep.readExceptionCode() == 0) {
                    int32_t interactive = 0;
                    if (rep.readInt32(&interactive) == android::OK && interactive != 0) {
                        return;
                    }
                }
            }
        }
        // Call IPowerManager::wakeUp(uptimeMillis, WAKE_REASON_GESTURE, "oww251:wrist_tilt", "android") (tx 12).
        android::Parcel req, rep;
        req.writeInterfaceToken(android::String16(kPowerManagerDesc));
        req.writeInt64(uptimeMs());
        req.writeInt32(kWakeReasonGesture);
        req.writeString16(android::String16("oww251:wrist_tilt"));
        req.writeString16(android::String16("android"));
        android::status_t st = pwr->transact(kPowerTxWakeUp, req, &rep, 0);
        if (st != android::OK) {
            ALOGW("SensorHubBridge: IPowerManager.wakeUp failed: %d", st);
        } else {
            ALOGI("SensorHubBridge: woke display via IPowerManager.wakeUp (wrist_tilt_gesture)");
        }
    }

    void sleepDisplayForWatchfaceTimeout() {
        android::sp<android::IServiceManager> sm = android::defaultServiceManager();
        if (!sm) return;
        android::sp<android::IBinder> pwr = sm->checkService(android::String16("power"));
        if (!pwr) return;

        // Verify IPowerManager::isInteractive() (tx 16) is still true before calling goToSleep.
        {
            android::Parcel req, rep;
            req.writeInterfaceToken(android::String16(kPowerManagerDesc));
            if (pwr->transact(kPowerTxIsInteractive, req, &rep, 0) == android::OK &&
                rep.readExceptionCode() == 0) {
                int32_t interactive = 0;
                if (rep.readInt32(&interactive) == android::OK && interactive == 0) {
                    return;
                }
            }
        }
        // Call IPowerManager::goToSleep(uptimeMillis, GO_TO_SLEEP_REASON_TIMEOUT, 0) (tx 13).
        android::Parcel req, rep;
        req.writeInterfaceToken(android::String16(kPowerManagerDesc));
        req.writeInt64(uptimeMs());
        req.writeInt32(kGoToSleepReasonTimeout);
        req.writeInt32(0);
        android::status_t st = pwr->transact(kPowerTxGoToSleep, req, &rep, 0);
        if (st != android::OK) {
            ALOGW("WatchfaceIdleMonitor: IPowerManager.goToSleep failed: %d", st);
        } else {
            ALOGI("WatchfaceIdleMonitor: put display to sleep via IPowerManager.goToSleep(TIMEOUT)");
        }
    }

    void sensorHubWorkerLoop() {
        const int wakeFd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        if (wakeFd < 0) {
            ALOGW("SensorHubBridge: eventfd() failed errno=%d (falling back to 1s poll cadence)", errno);
        } else {
            mWakeEventFd.store(wakeFd, std::memory_order_release);
        }

#ifndef CLOCK_BOOTTIME_ALARM
        constexpr clockid_t kClockBoottimeAlarm = static_cast<clockid_t>(9);
#else
        constexpr clockid_t kClockBoottimeAlarm = CLOCK_BOOTTIME_ALARM;
#endif
#ifndef TFD_TIMER_CANCEL_ON_SET
        constexpr int kTfdCancelOnSet = (1 << 1);
#else
        constexpr int kTfdCancelOnSet = TFD_TIMER_CANCEL_ON_SET;
#endif
        uint64_t capEffMask = 0ULL;
        const bool hasCapWakeAlarm = checkEffectiveCapWakeAlarm(&capEffMask);
        int bgTimerFd = timerfd_create(kClockBoottimeAlarm, TFD_NONBLOCK | TFD_CLOEXEC);
        const int alarmCreateErr = (bgTimerFd < 0) ? errno : 0;
        if (bgTimerFd < 0) {
            bgTimerFd = timerfd_create(CLOCK_BOOTTIME, TFD_NONBLOCK | TFD_CLOEXEC);
            ALOGW("SensorHubBridge: CLOCK_BOOTTIME_ALARM unavailable (errno=%d capWakeAlarm=%d capEff=0x%llx); degraded to %s (bgTimerFd=%d)",
                  alarmCreateErr, hasCapWakeAlarm ? 1 : 0,
                  static_cast<unsigned long long>(capEffMask),
                  (bgTimerFd >= 0) ? "CLOCK_BOOTTIME" : "poll-fallback", bgTimerFd);
        } else {
            ALOGI("SensorHubBridge: bg timerfd=%d (clock=CLOCK_BOOTTIME_ALARM capWakeAlarm=%d capEff=0x%llx)",
                  bgTimerFd, hasCapWakeAlarm ? 1 : 0, static_cast<unsigned long long>(capEffMask));
        }

        const int wallJumpFd = timerfd_create(CLOCK_REALTIME, TFD_NONBLOCK | TFD_CLOEXEC);
        bool wallJumpArmed = false;
        auto currentLocalGmtoffSec = []() -> long {
            const time_t now = std::time(nullptr);
            struct tm lt {};
            if (localtime_r(&now, &lt) == nullptr) return 0L;
            return lt.tm_gmtoff;
        };
        auto armWallJumpWatcher = [&]() {
            if (wallJumpFd < 0) return;
            struct itimerspec its {};
            its.it_value.tv_sec = static_cast<time_t>(0x7fffffff);  // safe on 32-bit ARM32 time_t
            if (timerfd_settime(wallJumpFd, TFD_TIMER_ABSTIME | kTfdCancelOnSet, &its, nullptr) != 0) {
                ALOGW("SensorHubBridge: wallJumpFd timerfd_settime failed errno=%d", errno);
                wallJumpArmed = false;
            } else {
                wallJumpArmed = true;
            }
        };
        auto disarmWallJumpWatcher = [&]() {
            if (wallJumpFd < 0 || !wallJumpArmed) return;
            struct itimerspec its {};
            if (timerfd_settime(wallJumpFd, 0, &its, nullptr) != 0) {
                ALOGW("SensorHubBridge: wallJumpFd disarm failed errno=%d", errno);
                return;
            }
            wallJumpArmed = false;
        };
        int64_t lastWallJumpWallSec = static_cast<int64_t>(wallClockSec());
        int64_t lastWallJumpBootMs = monotonicMs();
        long lastWallJumpGmtoffSec = currentLocalGmtoffSec();
        armWallJumpWatcher();

        // Keep SemSensor optical hardware state OUTSIDE the SensorEventQueue reconnect loop so
        // any pending SemSensor disable survives queue teardown and is guaranteed to retry until OFF.
        SemOpticalControlSet semCtrl{};
        auto semDisableFn = [&](int32_t semType) -> bool {
            return mSemClient.disable(semType, kSemClientIdDcc);
        };
        auto semReconnectFn = [&]() -> bool {
            ALOGW("SensorHubBridge: SemSensor disable failed repeatedly; forcing ISemSensorServices reconnect");
            return mSemClient.forceReconnect();
        };

        for (;;) {
            // Wait until system_server's SensorService has initialized SM-L705F sensors.
            android::SensorManager& mgr =
                android::SensorManager::getInstanceForPackage(android::String16("android"));
            android::Sensor const* const* list = nullptr;
            ssize_t count = 0;
            while (count <= 0) {
                count = mgr.getSensorList(&list);
                if (count <= 0) {
                    std::this_thread::sleep_for(std::chrono::seconds(1));
                }
            }

            const android::Sensor* sOffbody = nullptr;
            const android::Sensor* sWristTilt = nullptr;
            const android::Sensor* sWristDown = nullptr;
            const android::Sensor* sStepCounter = nullptr;
            const android::Sensor* sHeartRate = nullptr;
            const android::Sensor* sBaro = nullptr;
            const android::Sensor* sSkinTemp = nullptr;

            for (ssize_t i = 0; i < count; ++i) {
                const android::Sensor* s = list[i];
                if (!s) continue;
                const int32_t t = s->getType();
                const bool wake = s->isWakeUpSensor();
                switch (t) {
                    case kSensorTypeLowLatencyOffbody:
                        // Prefer non-wakeup Offbody sensor so CHUB optical proximity polling never wakes AP from Deep Sleep.
                        if (!sOffbody || !wake) sOffbody = s;
                        break;
                    case kSensorTypeWristTiltGesture:
                        if (!sWristTilt || wake) sWristTilt = s;
                        break;
                    case kSensorTypeSamsungWristDown:
                        if (!sWristDown) sWristDown = s;
                        break;
                    case kSensorTypeStepCounter:
                        if (!sStepCounter || !wake) sStepCounter = s;
                        break;
                    case kSensorTypeHeartRate:
                        // Prefer non-wakeup Samsung HR None Wakeup Sensor (0x50) for realtime streaming.
                        if (!sHeartRate || !wake) sHeartRate = s;
                        break;
                    case kSensorTypePressure:
                        if (!sBaro || !wake) sBaro = s;
                        break;
                    case kSensorTypeSamsungSkinTemp:
                        if (!sSkinTemp) sSkinTemp = s;
                        break;
                    default:
                        break;
                }
            }
            // Fallback discovery for MLX90632 / Samsung skin temperature sensor if vendor type differs across firmware revisions.
            if (!sSkinTemp) {
                for (ssize_t i = 0; i < count; ++i) {
                    const android::Sensor* s = list[i];
                    if (!s) continue;
                    std::string lname(s->getName().c_str());
                    for (char& c : lname) {
                        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    }
                    if (lname.find("skin_temp") != std::string::npos ||
                        lname.find("skin temp") != std::string::npos ||
                        lname.find("mlx90632") != std::string::npos) {
                        sSkinTemp = s;
                        break;
                    }
                }
            }

            const int32_t skinTempType = sSkinTemp ? sSkinTemp->getType() : kSensorTypeSamsungSkinTemp;
            {
                std::lock_guard<std::mutex> lk(mSensorLock);
                mHasSkinTempSensor = (sSkinTemp != nullptr);
                mSkinTempSensorType = skinTempType;
            }

            ALOGI("SensorHubBridge: bound SM-L705F sensors (total=%zd): offbody=%s(wake=%d) tilt=%s down=%s step=%s hr=%s baro=%s temp=%s(type=%d)",
                  count,
                  sOffbody ? sOffbody->getName().c_str() : "NONE",
                  (sOffbody && sOffbody->isWakeUpSensor()) ? 1 : 0,
                  sWristTilt ? sWristTilt->getName().c_str() : "NONE",
                  sWristDown ? sWristDown->getName().c_str() : "NONE",
                  sStepCounter ? sStepCounter->getName().c_str() : "NONE",
                  sHeartRate ? sHeartRate->getName().c_str() : "NONE",
                  sBaro ? sBaro->getName().c_str() : "NONE",
                  sSkinTemp ? sSkinTemp->getName().c_str() : "NONE",
                  sSkinTemp ? sSkinTemp->getType() : -1);

            android::sp<android::SensorEventQueue> queue = mgr.createEventQueue(android::String8("android"), 0);
            if (!queue) {
                ALOGW("SensorHubBridge: createEventQueue failed; retrying in 2s");
                std::this_thread::sleep_for(std::chrono::seconds(2));
                continue;
            }
            const int qfd = queue->getFd();
            if (qfd < 0) {
                ALOGW("SensorHubBridge: invalid SensorEventQueue fd=%d; retrying in 2s", qfd);
                std::this_thread::sleep_for(std::chrono::seconds(2));
                continue;
            }

            // Explicit three-state hardware tracking (requested / actual / pending) for SensorEventQueue channels.
            HwChannelState stOffbody{};
            HwChannelState stWristTilt{};
            HwChannelState stWristDown{};
            HwChannelState stHr{};
            HwChannelState stBaro{};
            HwChannelState stTemp{};
            HwChannelState stStep{};
            if (sOffbody) {
                stOffbody.requested = true;
                android::status_t rc = queue->enableSensor(sOffbody);
                stOffbody.noteEnableResult(rc == android::OK);
                ALOGI("SensorHubBridge: enable(Offbody, wake=%d) rc=%d",
                      sOffbody->isWakeUpSensor() ? 1 : 0, rc);
            }
            if (sStepCounter) {
                stStep.requested = true;
                android::status_t rc = queue->enableSensor(sStepCounter);
                stStep.noteEnableResult(rc == android::OK);
                ALOGI("SensorHubBridge: enable(StepCounter) rc=%d", rc);
            }
            bool enAssessmentLead = false;

            mSemClient.setCallback(&DccStubService::semSensorDataTrampoline, this);
            const int64_t bootStartMs = monotonicMs();
            DisplayOffWatcher dispWatch;

            {
                std::lock_guard<std::mutex> lk(mSensorLock);
                mSensorLoopRunning = true;
                mOpticalHwActualOn = semCtrl.anyActualOn() || stHr.actual;
            }
            auto readActivelyChargingSysfs = []() -> bool {
                int fd = open("/sys/class/power_supply/battery/status", O_RDONLY | O_CLOEXEC);
                if (fd < 0) return false;
                char buf[32] = {};
                const ssize_t n = read(fd, buf, sizeof(buf) - 1);
                close(fd);
                if (n <= 0) return false;
                buf[n] = '\0';
                return std::strncmp(buf, "Charging", 8) == 0 ||
                       std::strncmp(buf, "Full", 4) == 0;
            };
            bool prevDisplayOff = false;
            bool cachedChargingOnPuck = false;
            bool prevPauseForChargingPuck = false;
            int64_t lastChargingCheckMs = 0;
            ASensorEvent evBuf[32];
            for (;;) {
                dispWatch.ensureWatch();
                const int dispIfd = dispWatch.fd();
                const int64_t nowMs = monotonicMs();
                const uint32_t nowSec = wallClockSec();
                const bool displayOff = isDisplayOffGuardActive();
                const bool bgAllowed = isBgHealthProbesAllowed();
                if (!displayOff) {
                    cachedChargingOnPuck = false;
                    lastChargingCheckMs = 0;
                    if (!wallJumpArmed) {
                        const int64_t curWallSec = static_cast<int64_t>(nowSec);
                        const long curGmtoffSec = currentLocalGmtoffSec();
                        const WallJumpDecision resumeWjd = evaluateWallJumpEvent(
                            lastWallJumpWallSec, lastWallJumpBootMs, lastWallJumpGmtoffSec,
                            curWallSec, nowMs, curGmtoffSec, /*displayOff=*/false);
                        lastWallJumpWallSec = curWallSec;
                        lastWallJumpBootMs = nowMs;
                        lastWallJumpGmtoffSec = curGmtoffSec;
                        armWallJumpWatcher();
                        if (resumeWjd.genuineJump) {
                            ALOGI("SensorHubBridge: detected wall-clock/timezone change during screen-off; recalculating sleep window boundaries");
                        }
                    }
                } else {
                    if (wallJumpArmed) {
                        disarmWallJumpWatcher();
                    }
                    if (!prevDisplayOff || (nowMs - lastChargingCheckMs) >= 30000LL) {
                        cachedChargingOnPuck = readActivelyChargingSysfs();
                        lastChargingCheckMs = nowMs;
                    }
                }
                prevDisplayOff = displayOff;
                const bool chargingOnPuck = displayOff && cachedChargingOnPuck;

                bool confirmDebouncedOffWrist = false;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    if (mOffbodyPendingZeroDeadlineMs > 0 && nowMs >= mOffbodyPendingZeroDeadlineMs) {
                        mOffbodyPendingZeroDeadlineMs = 0;
                        confirmDebouncedOffWrist = true;
                    }
                }
                if (confirmDebouncedOffWrist) {
                    applyConfirmedOffbodyState(0u, nowMs, nowSec, "1800ms_debounce");
                }

                bool wantOffbody = true;
                bool wantStepCounter = true;
                bool wantWristTilt = false;
                bool wantWristDown = false;
                bool wantHr = false;
                bool wantBaro = false;
                bool wantTemp = false;
                bool wantSpo2 = false;
                bool wantHrv = false;
                bool wantAssessmentLead = false;
                bool reprimeOffbody = false;
                bool emitDeferredSpo2OnWrist = false;
                bool emitSpo2Timeout = false;
                int32_t spo2TimeoutAlt = 0;
                bool emitHrvTimeout = false;
                uint32_t hrvTimeoutMode = 0u, hrvTimeoutStress = 0u, hrvTimeoutLevel = 0u;
                bool hrvTimeoutHadResult = false;
                int64_t nextBgWaitMs = -1;
                int64_t offbodyDebounceRemMs = -1;
                bool waitAfeCooldown = false;
                int64_t afeCooldownRemMs = -1;
                int64_t earliestActiveDeadlineMs = 0;
                bool sportActiveSnap = false;
                bool sportLivePushSnap = false;
                bool hrRealtimeSnap = false;
                uint64_t afeReqGenSnap = 0u;
                MeasurementTeardownNotifications screenOffTd;
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    afeReqGenSnap = mAfeRequestGen;
                    // On display-off, deterministically tear down all foreground UI measurements
                    // (except active non-paused workout HR) while keeping user opt-in background scheduler intact.
                    if (displayOff) {
                        screenOffTd = stopForegroundMeasurementsLocked(
                            nowMs, "display_off", /*keepActiveSportHr=*/true, /*emitUiCloseEvents=*/true);
                    }
                    if (mOffbodyPendingZeroDeadlineMs > nowMs) {
                        offbodyDebounceRemMs = mOffbodyPendingZeroDeadlineMs - nowMs;
                    }

                    if (mHrMeasureActive && mHrMeasureDeadlineMs > 0 && nowMs >= mHrMeasureDeadlineMs) {
                        mHrMeasureActive = false;
                        mHrMeasureDeadlineMs = 0;
                        ALOGI("SensorHubBridge: HR realtime safety timeout expired; disabling HR sensor");
                    }
                    // Stop HR if Offbody remains confirmed OFF-WRIST past optical cold-start warmup window.
                    if (mHrMeasureActive && mHasOffbody && mOnWristState == 0u &&
                        mHrMeasureStartMs > 0 && (nowMs - mHrMeasureStartMs) >= kHrOpticalWarmupMs) {
                        mHrMeasureActive = false;
                        mHrMeasureDeadlineMs = 0;
                        screenOffTd.emitHrOffWrist = true;
                        ALOGI("SensorHubBridge: HR stopped after persistent OFF-WRIST past warmup");
                    }
                    if (mHrOneShotPending && nowMs >= mHrOneShotDeadlineMs) {
                        mHrOneShotPending = false;
                        mHrOneShotDeadlineMs = 0;
                    }
                    if (mBaroBootProbePending && nowMs >= mBaroDeadlineMs) {
                        mBaroBootProbePending = false;
                    }
                    if (mTempOneShotPending && nowMs >= mTempDeadlineMs) {
                        mTempOneShotPending = false;
                        mTempDeadlineMs = 0;
                        mLastTempProbeFailMs = nowMs;
                        ALOGI("SensorHubBridge: SkinTemp one-shot window expired without sample; retry eligible in %llds",
                              static_cast<long long>(kTempRetryCooldownMs / 1000LL));
                    }

                    // Strict AFE4510S mutual exclusion: never run SemSensor SpO2/HRV/HR while hardware ECG is active or settling.
                    // Check deferred SpO2 release BEFORE expiry so a deferred request whose ECG just ended resumes cleanly!
                    const bool afeCooldownReady =
                        (mLastAfeEcgOffMs == 0 || (nowMs - mLastAfeEcgOffMs) >= kAfeEcgCooldownMs);
                    const bool afeFree = !mBridgeAfeEcgActive && afeCooldownReady;
                    if (mSpo2MeasureActive && mSpo2DeferredForAfe) {
                        if (afeFree) {
                            mSpo2DeferredForAfe = false;
                            mReprimeOffbodyPending = true;
                            mSpo2UiRefreshed = false;
                            mSpo2MeasureStartMs = nowMs;
                            mSpo2MeasureDeadlineMs = nowMs + kSpo2MeasureMaxDurationMs;
                            emitDeferredSpo2OnWrist = (uiWristStatusLocked() == 1u);
                            ALOGI("SensorHubBridge: AFE4510S ECG idle; releasing deferred SpO2 measure");
                        } else if (!mBridgeAfeEcgActive) {
                            waitAfeCooldown = true;
                        }
                    }

                    if (mSpo2MeasureActive && mSpo2MeasureDeadlineMs > 0 && nowMs >= mSpo2MeasureDeadlineMs) {
                        mSpo2MeasureActive = false;
                        mSpo2DeferredForAfe = false;
                        mSpo2MeasureDeadlineMs = 0;
                        if (!mSpo2GotResult) {
                            emitSpo2Timeout = true;
                            spo2TimeoutAlt = mHasBaro ? mCurAlt.altitudeM : 0;
                        }
                        ALOGI("SensorHubBridge: SpO2 safety timeout expired (gotResult=%d); disabling SPO2ManualSensor",
                              mSpo2GotResult ? 1 : 0);
                    }
                    if (mHrvMeasureActive && mHrvMeasureDeadlineMs > 0 && nowMs >= mHrvMeasureDeadlineMs) {
                        mHrvMeasureActive = false;
                        mHrvMeasureDeadlineMs = 0;
                        emitHrvTimeout = true;
                        hrvTimeoutMode = mHrvMeasureMode;
                        hrvTimeoutHadResult = mHrvGotResult;
                        hrvTimeoutStress = mLatestStressScore;
                        hrvTimeoutLevel = stressScoreToOppoLevel(hrvTimeoutStress);
                        ALOGI("SensorHubBridge: HRV/Stress safety timeout expired (gotResult=%d); disabling SemSensors",
                              hrvTimeoutHadResult ? 1 : 0);
                    }
                    if (mAssessmentLeadWatchActive &&
                        (mAssessmentLeadWatchDeadlineMs > 0 && nowMs >= mAssessmentLeadWatchDeadlineMs)) {
                        mAssessmentLeadWatchActive = false;
                        mAssessmentLeadWatchDeadlineMs = 0;
                        ALOGI("SensorHubBridge: 60s Assessment ECG lead-on watch timeout; stopped");
                    }
                    if (mSpo2PostEcgRefreshPending && mSpo2PostEcgRefreshDeadlineMs > 0 &&
                        nowMs >= mSpo2PostEcgRefreshDeadlineMs) {
                        mSpo2PostEcgRefreshPending = false;
                        mSpo2PostEcgRefreshDeadlineMs = 0;
                    }
                    if (mSpo2PostEcgRefreshActive &&
                        ((mSpo2PostEcgRefreshActiveDeadlineMs > 0 && nowMs >= mSpo2PostEcgRefreshActiveDeadlineMs) ||
                         displayOff || !mHasOffbody || mOnWristState != 1u || mBridgeAfeEcgActive)) {
                        mSpo2PostEcgRefreshActive = false;
                        mSpo2PostEcgRefreshActiveDeadlineMs = 0;
                    }
                    if (mSportPreWarmDeadlineMs > 0 && nowMs >= mSportPreWarmDeadlineMs) {
                        mSportPreWarmDeadlineMs = 0;
                    }
                    // Expire any timed-out low-duty background probes immediately so sensors never spin.
                    if (mBgHrProbeActive && mBgHrProbeDeadlineMs > 0 && nowMs >= mBgHrProbeDeadlineMs) {
                        mBgHrProbeActive = false;
                        mBgHrProbeDeadlineMs = 0;
                        mLastBgHrMs = nowMs;
                        mLastBgOpticalDoneMs = nowMs;
                    }
                    if (mBgTempProbeActive && mBgTempProbeDeadlineMs > 0 && nowMs >= mBgTempProbeDeadlineMs) {
                        mBgTempProbeActive = false;
                        mBgTempProbeDeadlineMs = 0;
                        mLastBgTempMs = nowMs;
                    }
                    if (mBgStressProbeActive && mBgStressProbeDeadlineMs > 0 && nowMs >= mBgStressProbeDeadlineMs) {
                        mBgStressProbeActive = false;
                        mBgStressProbeDeadlineMs = 0;
                        mLastBgStressMs = nowMs;
                        mLastBgOpticalDoneMs = nowMs;
                    }
                    if (mBgSpo2ProbeActive && mBgSpo2ProbeDeadlineMs > 0 && nowMs >= mBgSpo2ProbeDeadlineMs) {
                        mBgSpo2ProbeActive = false;
                        mBgSpo2ProbeDeadlineMs = 0;
                        mLastBgSpo2Ms = nowMs;
                        mLastBgOpticalDoneMs = nowMs;
                    }

                    // Validate active workout against dead owner PID and abandoned pause/off-wrist caps.
                    (void)validateSportSessionLocked(nowMs);

                    // If a 60s Checkup SpO2 request was deferred by hardware ECG and cancelled before
                    // completing, run one screen-on/on-wrist real SPO2ManualSensor capture as soon as
                    // ECG finishes + AFE4510S cools down (foreground-initiated; works even when bgAllowed=false).
                    if (mSpo2PostEcgRefreshPending) {
                        if (!displayOff && mHasOffbody && mOnWristState == 1u) {
                            const bool otherFgOptical =
                                mSpo2MeasureActive || mHrMeasureActive || mHrvMeasureActive ||
                                (mSportActive && !mSportPaused && !mSportOffWristPaused) ||
                                (nowMs < mSportPreWarmDeadlineMs) ||
                                mHrOneShotPending || mTempOneShotPending ||
                                mSpo2PostEcgRefreshActive ||
                                mBgSpo2ProbeActive || mBgHrProbeActive || mBgStressProbeActive;
                            if (afeFree && !otherFgOptical) {
                                mSpo2PostEcgRefreshPending = false;
                                mSpo2PostEcgRefreshDeadlineMs = 0;
                                mSpo2PostEcgRefreshActive = true;
                                mSpo2PostEcgRefreshActiveDeadlineMs = nowMs + kBgSpo2ProbeMaxMs;
                                ALOGI("SensorHubBridge: AFE4510S ECG idle; starting post-checkup one-shot real SpO2 refresh");
                            } else if (!mBridgeAfeEcgActive && !afeCooldownReady) {
                                waitAfeCooldown = true;
                            }
                        } else {
                            mSpo2PostEcgRefreshPending = false;
                            mSpo2PostEcgRefreshDeadlineMs = 0;
                        }
                    }

                    const bool pauseForChargingPuck = chargingOnPuck && !mSportActive;
                    if (prevPauseForChargingPuck && !pauseForChargingPuck) {
                        // Resuming from charging-puck pause: invalidate pre-dock wear state BEFORE
                        // evaluating background probes so the first unplug iteration cannot fire
                        // a probe against stale pre-dock on-wrist state.
                        mHasOffbody = false;
                        mOnWristState = 0u;
                        mOnWristSinceMs = 0;
                        mOffbodyPendingZeroDeadlineMs = 0;
                    }
                    prevPauseForChargingPuck = pauseForChargingPuck;

                    // Opt-in low-duty-cycle background health scheduler (ALL switches default OFF;
                    // requires confirmed sustained ON-WRIST wear >= 60s, single probe at a time,
                    // suppressed while docked on wireless charging puck to prevent stale pre-dock probes).
                    if (bgAllowed && !chargingOnPuck && mHasOffbody && mOnWristState == 1u) {
                        const bool nightHour = isNighttimeHour();
                        const int64_t boundaryMs = msUntilNextSleepWindowBoundary();
                        BgSensorScheduleInput schedIn{};
                        schedIn.nowMs = nowMs;
                        schedIn.bootStartMs = bootStartMs;
                        schedIn.onWristSinceMs = mOnWristSinceMs;
                        schedIn.hasOffbody = mHasOffbody;
                        schedIn.onWristState = mOnWristState;
                        schedIn.displayOff = displayOff;
                        schedIn.nightOrSleep = mSleepModeActive || nightHour;
                        schedIn.sleepModeActive = mSleepModeActive;
                        schedIn.msUntilNightBoundary = boundaryMs;
                        schedIn.retryBackoffUntilMs = mBgRetryBackoffUntilMs;
                        schedIn.hasSkinTempSensor = (sSkinTemp != nullptr);
                        schedIn.hasHrSensor = (sHeartRate != nullptr);
                        schedIn.hasSkinTempSample = mHasSkinTemp;
                        schedIn.bgHrEnabled = mBgHrEnabled;
                        schedIn.bgTempEnabled = mBgTempEnabled;
                        schedIn.bgStressEnabled = mBgStressEnabled;
                        schedIn.bgSpo2Enabled = mBgSpo2Enabled;
                        schedIn.bgOsaEnabled = mBgOsaEnabled;
                        // Distinguish running vs paused/off-wrist workout: paused workouts do NOT block background health.
                        schedIn.fgBusy = mHrMeasureActive || mSpo2MeasureActive || mHrvMeasureActive ||
                                         (mSportActive && !mSportPaused && !mSportOffWristPaused) ||
                                         (nowMs < mSportPreWarmDeadlineMs) ||
                                         mHrOneShotPending || mTempOneShotPending ||
                                         mSpo2PostEcgRefreshPending || mSpo2PostEcgRefreshActive || !afeFree;
                        schedIn.anyBgProbeActive = mBgHrProbeActive || mBgTempProbeActive ||
                                                   mBgStressProbeActive || mBgSpo2ProbeActive;
                        schedIn.lastBgHrMs = mLastBgHrMs;
                        schedIn.lastBgTempMs = mLastBgTempMs;
                        schedIn.lastBgStressMs = mLastBgStressMs;
                        schedIn.lastBgSpo2Ms = mLastBgSpo2Ms;
                        schedIn.lastBgOpticalDoneMs = mLastBgOpticalDoneMs;

                        const BgSensorScheduleOutput schedOut = evaluateBgSensorSchedule(schedIn);
                        switch (schedOut.startProbe) {
                            case BgProbeKind::Temp:
                                mBgTempProbeActive = true;
                                mBgTempProbeDeadlineMs = nowMs + kBgTempProbeMaxMs;
                                ALOGI("SensorHubBridge: starting opt-in background SkinTemp probe");
                                break;
                            case BgProbeKind::Hr:
                                mBgHrProbeActive = true;
                                mBgHrProbeDeadlineMs = nowMs + kBgHrProbeMaxMs;
                                ALOGI("SensorHubBridge: starting opt-in background HR probe");
                                break;
                            case BgProbeKind::Stress:
                                mBgStressProbeActive = true;
                                mBgStressProbeDeadlineMs = nowMs + kBgStressProbeMaxMs;
                                ALOGI("SensorHubBridge: starting opt-in background HRV/Stress probe");
                                break;
                            case BgProbeKind::Spo2:
                                mBgSpo2ProbeActive = true;
                                mBgSpo2ProbeDeadlineMs = nowMs + kBgSpo2ProbeMaxMs;
                                ALOGI("SensorHubBridge: starting opt-in background SpO2 probe (osa=%d sleep=%d night=%d)",
                                      mBgOsaEnabled ? 1 : 0, mSleepModeActive ? 1 : 0, nightHour ? 1 : 0);
                                break;
                            case BgProbeKind::None:
                            default:
                                break;
                        }
                        nextBgWaitMs = schedOut.nextWaitMs;
                    } else {
                        // Strictly OFF-WRIST, unconfirmed, or globally opted out: guarantee zero background probes run.
                        mBgHrProbeActive = false;
                        mBgHrProbeDeadlineMs = 0;
                        mBgTempProbeActive = false;
                        mBgTempProbeDeadlineMs = 0;
                        mBgStressProbeActive = false;
                        mBgStressProbeDeadlineMs = 0;
                        mBgSpo2ProbeActive = false;
                        mBgSpo2ProbeDeadlineMs = 0;
                    }

                    // Pause CHUB WOM (3-second optical proximity bursts) during Sleep/Theater screen-off
                    // (when no workout or user-opted-in overnight monitor needs wear-state tracking),
                    // AND while actively charging on the wireless puck with display off (watch is
                    // physically off-wrist; unplugging wakes the screen and restores Offbody in 0ms).
                    const bool anyBgOvernightEnabled =
                        bgAllowed && (mBgHrEnabled || mBgTempEnabled || mBgSpo2Enabled || mBgOsaEnabled);
                    wantOffbody = !pauseForChargingPuck &&
                                  !(displayOff && (mSleepModeActive || mTheaterModeActive) &&
                                    !mSportActive && !anyBgOvernightEnabled);
                    // Pause CHUB StepCounter while confirmed off-wrist or actively charging on puck
                    // with display off so idle/charging watch takes zero step wakeups, while keeping
                    // on-wrist step counting intact even in Theater/Sleep mode.
                    const bool confirmedOffWrist =
                        mHasOffbody && (mOnWristState == 0u) && (mOffbodyPendingZeroDeadlineMs == 0);
                    wantStepCounter = !pauseForChargingPuck &&
                                      !(displayOff && confirmedOffWrist && !mSportActive);
                    wantWristTilt = !pauseForChargingPuck && isLiftWristAllowedLocked();
                    // Never keep wrist_down (69655, LibType 58) active while display is already OFF.
                    wantWristDown = wantWristTilt && !displayOff;
                    // Unified single-optical-sensor arbitration: ECG > SpO2 > HRV/Stress > HR (off-wrist workout HR paused).
                    OpticalAfeInput afeIn{};
                    afeIn.bridgeAfeEcgActive = mBridgeAfeEcgActive;
                    afeIn.afeCooldownReady = afeCooldownReady;
                    afeIn.spo2MeasureActive = mSpo2MeasureActive;
                    afeIn.spo2DeferredForAfe = mSpo2DeferredForAfe;
                    afeIn.bgSpo2ProbeActive = mBgSpo2ProbeActive || mSpo2PostEcgRefreshActive;
                    afeIn.hrvMeasureActive = mHrvMeasureActive;
                    afeIn.bgStressProbeActive = mBgStressProbeActive;
                    afeIn.hrMeasureActive = mHrMeasureActive;
                    afeIn.hrOneShotPending = mHrOneShotPending;
                    afeIn.sportActive = mSportActive;
                    afeIn.sportPaused = mSportPaused;
                    afeIn.sportOffWristPaused = mSportOffWristPaused;
                    afeIn.sportPreWarmActive = (nowMs < mSportPreWarmDeadlineMs);
                    afeIn.bgHrProbeActive = mBgHrProbeActive;
                    const OpticalAfeAllocation afeAlloc = evaluateOpticalAfeAllocation(afeIn);
                    wantSpo2 = afeAlloc.wantSpo2;
                    wantHrv = afeAlloc.wantHrv;
                    wantHr = afeAlloc.wantHr;
                    wantBaro = (nowMs < mBaroDeadlineMs);
                    wantTemp = ((nowMs < mTempDeadlineMs) && mTempOneShotPending) || mBgTempProbeActive;
                    wantAssessmentLead = mAssessmentLeadWatchActive;
                    reprimeOffbody = mReprimeOffbodyPending && wantOffbody;
                    mReprimeOffbodyPending = false;
                    mSensorConfigDirty = false;

                    sportActiveSnap = mSportActive;
                    sportLivePushSnap = mSportActive && !mSportPaused && !mSportOffWristPaused;
                    hrRealtimeSnap = mHrMeasureActive;
                    if (waitAfeCooldown && mLastAfeEcgOffMs > 0) {
                        const int64_t readyAt = mLastAfeEcgOffMs + kAfeEcgCooldownMs;
                        afeCooldownRemMs = (readyAt > nowMs) ? (readyAt - nowMs) : 50LL;
                    }
                    auto considerDeadline = [&](bool active, int64_t dl) {
                        if (!active || dl <= 0) return;
                        if (earliestActiveDeadlineMs == 0 || dl < earliestActiveDeadlineMs) {
                            earliestActiveDeadlineMs = dl;
                        }
                    };
                    considerDeadline(mHrMeasureActive, mHrMeasureDeadlineMs);
                    considerDeadline(mHrOneShotPending, mHrOneShotDeadlineMs);
                    considerDeadline(wantBaro, mBaroDeadlineMs);
                    considerDeadline(mTempOneShotPending, mTempDeadlineMs);
                    considerDeadline(mSpo2MeasureActive, mSpo2MeasureDeadlineMs);
                    considerDeadline(mSpo2PostEcgRefreshPending, mSpo2PostEcgRefreshDeadlineMs);
                    considerDeadline(mSpo2PostEcgRefreshActive, mSpo2PostEcgRefreshActiveDeadlineMs);
                    considerDeadline(mHrvMeasureActive, mHrvMeasureDeadlineMs);
                    considerDeadline(mAssessmentLeadWatchActive, mAssessmentLeadWatchDeadlineMs);
                    considerDeadline(nowMs < mSportPreWarmDeadlineMs, mSportPreWarmDeadlineMs);
                    considerDeadline(mBgHrProbeActive, mBgHrProbeDeadlineMs);
                    considerDeadline(mBgTempProbeActive, mBgTempProbeDeadlineMs);
                    considerDeadline(mBgStressProbeActive, mBgStressProbeDeadlineMs);
                    considerDeadline(mBgSpo2ProbeActive, mBgSpo2ProbeDeadlineMs);
                    mOpticalTransitionInFlight = wantSpo2 || wantHrv || wantHr || mOpticalHwActualOn;
                }

                dispatchMeasurementTeardown(screenOffTd, nowSec);

                if (emitDeferredSpo2OnWrist) {
                    scheduleDynamicResponseAsync(kMcuMsgOwStatusReq, kMcuMsgOwStatusResp,
                                                 encodeSimpleStatusProto(1u), 0);
                }
                if (emitSpo2Timeout) {
                    scheduleDynamicResponseAsync(
                        kMcuMsgSpo2MeasureReq, kMcuMsgSpo2MeasureResp,
                        encodeSpo2MeasureRespProto(spo2TimeoutAlt, 0u, 0u, 4u /*HeyOxygen Lo0/b$a;.c() TIMEOUT*/), 0);
                }
                if (emitHrvTimeout) {
                    scheduleDynamicResponseAsync(
                        kMcuMsgHrvMeasureCloseReq, kMcuMsgHrvMeasureStopResp,
                        encodeHrvMeasureStopRespProto(hrvTimeoutMode, hrvTimeoutHadResult ? 0u : 1u,
                                                      hrvTimeoutHadResult ? hrvTimeoutStress : 0u,
                                                      hrvTimeoutHadResult ? hrvTimeoutLevel : 0u,
                                                      nowSec),
                        0);
                }

                // Update requested state for every channel before executing hardware transitions.
                stOffbody.requested = wantOffbody;
                stStep.requested = wantStepCounter;
                stWristTilt.requested = wantWristTilt;
                stWristDown.requested = wantWristDown;
                stHr.requested = wantHr;
                stBaro.requested = wantBaro;
                stTemp.requested = wantTemp;
                semCtrl.spo2.requested = wantSpo2;
                semCtrl.hrv.requested = wantHrv;
                semCtrl.stress.requested = wantHrv;

                // Phase 1: Disable all unneeded sensors FIRST with verified return codes.
                // NEVER mark actual=false on disable failure!
                bool queueDisableError = false;
                auto disableQueueSensor = [&](const android::Sensor* s, HwChannelState& st, const char* name) {
                    if (!s || !st.pendingDisable()) return;
                    const android::status_t rc = queue->disableSensor(s);
                    st.noteDisableResult(rc == android::OK, nowMs);
                    if (rc != android::OK) {
                        queueDisableError = true;
                        ALOGW("SensorHubBridge: %s hardware -> OFF FAILED (rc=%d, actual remains ON)", name, rc);
                    } else {
                        ALOGI("SensorHubBridge: %s hardware -> OFF (rc=%d)", name, rc);
                    }
                };
                disableQueueSensor(sOffbody, stOffbody, "Offbody");
                disableQueueSensor(sStepCounter, stStep, "StepCounter");
                disableQueueSensor(sWristTilt, stWristTilt, "wrist_tilt_gesture");
                disableQueueSensor(sWristDown, stWristDown, "wrist_down");
                disableQueueSensor(sHeartRate, stHr, "HeartRate");
                disableQueueSensor(sBaro, stBaro, "Barometer");
                disableQueueSensor(sSkinTemp, stTemp, "SkinTemp");

                const bool hadPendingSemDisable = semCtrl.anyPendingDisable();
                if (hadPendingSemDisable) {
                    const bool allSemDisabled = semCtrl.reconcilePendingDisables(
                        nowMs, kSemTypeSpo2Manual, kSemTypeHrVariability, kSemTypeStress,
                        semDisableFn, semReconnectFn);
                    if (allSemDisabled) {
                        ALOGI("SensorHubBridge: SemSensor optical disable(s) confirmed OFF");
                    } else {
                        ALOGW("SensorHubBridge: SemSensor optical disable FAILED (spo2=%d[fail=%u] hrv=%d[fail=%u] stress=%d[fail=%u]); keeping actual=ON & blocking conflicting optical enables",
                              semCtrl.spo2.actual ? 1 : 0, semCtrl.spo2.disableFailStreak,
                              semCtrl.hrv.actual ? 1 : 0, semCtrl.hrv.disableFailStreak,
                              semCtrl.stress.actual ? 1 : 0, semCtrl.stress.disableFailStreak);
                    }
                }
                // Publish post-Phase-1 optical hardware state immediately so cross-process AFE ECG
                // handshakes receive deterministic ACK OK (all optical confirmed OFF) or ACK BUSY.
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    mOpticalHwActualOn = semCtrl.anyActualOn() || stHr.actual;
                    if (afeReqGenSnap > mAfeReconciledGen) {
                        mAfeReconciledGen = afeReqGenSnap;
                    }
                }
                if (queueDisableError) {
                    ALOGW("SensorHubBridge: SensorEventQueue disable failed; tearing down queue to guarantee hardware OFF");
                    break;
                }

                // Phase 2: Enable requested sensors (mutually exclusive optical paths).
                // Strict AFE guard: if ANY optical sensor still has pendingDisable() (actual==ON),
                // block enabling ANY other optical sensor until disable is confirmed!
                const bool opticalBlockedByPendingDisable =
                    semCtrl.anyPendingDisable() || stHr.pendingDisable();
                bool bgEnableFailed = false;
                bool bgEnableSucceeded = false;
                if (sOffbody && stOffbody.pendingEnable()) {
                    const android::status_t rc = queue->enableSensor(sOffbody);
                    stOffbody.noteEnableResult(rc == android::OK);
                    ALOGI("SensorHubBridge: Offbody hardware -> %s (rc=%d)", stOffbody.actual ? "ON" : "OFF", rc);
                } else if (sOffbody && stOffbody.actual && reprimeOffbody) {
                    const android::status_t drc = queue->disableSensor(sOffbody);
                    if (drc != android::OK) {
                        ALOGW("SensorHubBridge: Offbody reprime disable failed rc=%d; keeping actual=ON", drc);
                    } else {
                        stOffbody.noteDisableResult(true, nowMs);
                        const android::status_t erc = queue->enableSensor(sOffbody);
                        stOffbody.noteEnableResult(erc == android::OK);
                        if (erc != android::OK) {
                            ALOGW("SensorHubBridge: Offbody reprime re-enable failed rc=%d (actual=OFF, pending=1)", erc);
                        }
                    }
                }
                if (sStepCounter && stStep.pendingEnable()) {
                    const android::status_t rc = queue->enableSensor(sStepCounter);
                    stStep.noteEnableResult(rc == android::OK);
                    ALOGI("SensorHubBridge: StepCounter hardware -> %s (rc=%d)", stStep.actual ? "ON" : "OFF", rc);
                }
                if (sWristTilt && stWristTilt.pendingEnable()) {
                    const android::status_t rc = queue->enableSensor(sWristTilt);
                    stWristTilt.noteEnableResult(rc == android::OK);
                    ALOGI("SensorHubBridge: wrist_tilt_gesture -> %s (rc=%d)", stWristTilt.actual ? "ON" : "OFF", rc);
                }
                if (sWristDown && stWristDown.pendingEnable()) {
                    const android::status_t rc = queue->enableSensor(sWristDown);
                    stWristDown.noteEnableResult(rc == android::OK);
                    ALOGI("SensorHubBridge: wrist_down (screen-on only) -> %s (rc=%d)", stWristDown.actual ? "ON" : "OFF", rc);
                }
                if (sHeartRate && stHr.pendingEnable() && !opticalBlockedByPendingDisable && !semCtrl.anyActualOn()) {
                    const android::status_t rc = queue->enableSensor(sHeartRate);
                    stHr.noteEnableResult(rc == android::OK);
                    ALOGI("SensorHubBridge: HeartRate hardware -> %s (rc=%d)", stHr.actual ? "ON" : "OFF", rc);
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    if (mBgHrProbeActive) {
                        if (stHr.actual) {
                            bgEnableSucceeded = true;
                        } else {
                            mBgHrProbeActive = false;
                            mBgHrProbeDeadlineMs = 0;
                            bgEnableFailed = true;
                        }
                    }
                }
                if (sBaro && stBaro.pendingEnable()) {
                    const android::status_t rc = queue->enableSensor(sBaro);
                    stBaro.noteEnableResult(rc == android::OK);
                    if (stBaro.actual) {
                        const android::status_t rrc = queue->setEventRate(sBaro, 500000000LL /* 500ms = 2 Hz in ns */);
                        if (rrc != android::OK) {
                            ALOGW("SensorHubBridge: Barometer setEventRate(500ms) failed rc=%d", rrc);
                        }
                    }
                    ALOGI("SensorHubBridge: Barometer hardware -> %s (rc=%d)", stBaro.actual ? "ON" : "OFF", rc);
                }
                if (sSkinTemp && stTemp.pendingEnable()) {
                    const android::status_t rc = queue->enableSensor(sSkinTemp);
                    stTemp.noteEnableResult(rc == android::OK);
                    if (stTemp.actual) {
                        const android::status_t rrc = queue->setEventRate(sSkinTemp, 1000000000LL /* 1s in ns */);
                        if (rrc != android::OK) {
                            ALOGW("SensorHubBridge: SkinTemp setEventRate(1s) failed rc=%d", rrc);
                        }
                    }
                    ALOGI("SensorHubBridge: SkinTemp hardware -> %s (rc=%d)", stTemp.actual ? "ON" : "OFF", rc);
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    if (mBgTempProbeActive) {
                        if (stTemp.actual) {
                            bgEnableSucceeded = true;
                        } else {
                            mBgTempProbeActive = false;
                            mBgTempProbeDeadlineMs = 0;
                            bgEnableFailed = true;
                        }
                    }
                }
                if (semCtrl.spo2.pendingEnable() && !opticalBlockedByPendingDisable &&
                    !stHr.actual && !semCtrl.hrv.actual && !semCtrl.stress.actual) {
                    const bool ok = mSemClient.enable(kSemTypeSpo2Manual, kSemClientIdDcc, false);
                    semCtrl.spo2.noteEnableResult(ok);
                    ALOGI("SensorHubBridge: Samsung SPO2ManualSensor(35) -> %s", semCtrl.spo2.actual ? "ON" : "OFF");
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    if (mBgSpo2ProbeActive) {
                        if (semCtrl.spo2.actual) {
                            bgEnableSucceeded = true;
                        } else {
                            mBgSpo2ProbeActive = false;
                            mBgSpo2ProbeDeadlineMs = 0;
                            bgEnableFailed = true;
                        }
                    }
                    if (mSpo2PostEcgRefreshActive && !semCtrl.spo2.actual) {
                        mSpo2PostEcgRefreshActive = false;
                        mSpo2PostEcgRefreshActiveDeadlineMs = 0;
                    }
                }
                if (wantHrv && !opticalBlockedByPendingDisable && !stHr.actual && !semCtrl.spo2.actual &&
                    (semCtrl.hrv.pendingEnable() || semCtrl.stress.pendingEnable())) {
                    if (semCtrl.hrv.pendingEnable()) {
                        semCtrl.hrv.noteEnableResult(
                            mSemClient.enable(kSemTypeHrVariability, kSemClientIdDcc, false));
                    }
                    // Verified from SM-L705F sensors.default.so StressSensor::startStress + StressHandler:
                    // SensorConfig.value = [0x00 /*SET_OPERATION_MODE*/, 0x00 /*MANUAL*/] (2 bytes).
                    if (semCtrl.stress.pendingEnable()) {
                        static constexpr uint8_t kStressManualCfg[2] = {0x00u, 0x00u};
                        semCtrl.stress.noteEnableResult(
                            mSemClient.enable(kSemTypeStress, kSemClientIdDcc, true, 0, 0,
                                              kStressManualCfg, sizeof(kStressManualCfg)));
                    }
                    ALOGI("SensorHubBridge: Samsung HRV(57)=%d Stress(32)=%d -> ON",
                          semCtrl.hrv.actual ? 1 : 0, semCtrl.stress.actual ? 1 : 0);
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    if (mBgStressProbeActive) {
                        if (semCtrl.hrv.actual || semCtrl.stress.actual) {
                            bgEnableSucceeded = true;
                        } else {
                            mBgStressProbeActive = false;
                            mBgStressProbeDeadlineMs = 0;
                            bgEnableFailed = true;
                        }
                    }
                }
                if (bgEnableFailed || bgEnableSucceeded) {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    if (bgEnableSucceeded) {
                        mBgEnableFailStreak = 0u;
                        mBgRetryBackoffUntilMs = 0;
                    } else if (bgEnableFailed) {
                        mBgEnableFailStreak = std::min<uint32_t>(mBgEnableFailStreak + 1u, 4u);
                        const int64_t backoffMs = std::min<int64_t>(
                            300000LL, 30000LL << (mBgEnableFailStreak - 1u));
                        mBgRetryBackoffUntilMs = monotonicMs() + backoffMs;
                        nextBgWaitMs = backoffMs;
                        ALOGW("SensorHubBridge: bg probe enable failed (streak=%u); backing off %lld ms",
                              mBgEnableFailStreak, static_cast<long long>(backoffMs));
                    }
                }
                {
                    std::lock_guard<std::mutex> lk(mSensorLock);
                    mOpticalHwActualOn = semCtrl.anyActualOn() || stHr.actual;
                    mOpticalTransitionInFlight = false;
                }
                enAssessmentLead = wantAssessmentLead;
                (void)enAssessmentLead;

                // Arm CLOCK_BOOTTIME_ALARM/CLOCK_BOOTTIME timerfd and check return value;
                // on timerfd_settime() failure, fall back immediately to poll() timeout so bg health never stalls!
                bool bgTimerArmed = false;
                if (bgTimerFd >= 0) {
                    struct itimerspec its {};
                    if (nextBgWaitMs > 0) {
                        its.it_value.tv_sec = static_cast<time_t>(nextBgWaitMs / 1000LL);
                        its.it_value.tv_nsec = static_cast<long>((nextBgWaitMs % 1000LL) * 1000000LL);
                    }
                    if (timerfd_settime(bgTimerFd, 0, &its, nullptr) == 0) {
                        bgTimerArmed = true;
                    } else {
                        ALOGW("SensorHubBridge: bgTimerFd timerfd_settime(wait=%lldms) failed errno=%d; falling back to poll()",
                              static_cast<long long>(nextBgWaitMs), errno);
                    }
                }

                // Exact deadline-driven poll timeout: zero idle wakeups overnight and zero 1s polling spin
                // during SpO2/HRV/SkinTemp/Baro/Assessment/bg probes (woken immediately by qfd/wakeFd/dispIfd).
                ActivePollDeadlineInput pollIn{};
                pollIn.nowMs = nowMs;
                pollIn.hasWakeFd = (wakeFd >= 0);
                pollIn.bgTimerArmed = bgTimerArmed;
                pollIn.nextBgWaitMs = nextBgWaitMs;
                pollIn.offbodyDebounceRemMs = offbodyDebounceRemMs;
                pollIn.afeCooldownRemMs = afeCooldownRemMs;
                pollIn.semDisableRetryWaitMs = semCtrl.nextDisableRetryWaitMs(nowMs);
                pollIn.sportActive = sportActiveSnap;
                pollIn.sportLivePushActive = sportLivePushSnap;
                pollIn.sportOwnerCheckIntervalMs = kSportOwnerCheckIntervalMs;
                pollIn.hrRealtimeNeeds1sWatch = hrRealtimeSnap;
                pollIn.earliestActiveDeadlineMs = earliestActiveDeadlineMs;
                int pollTimeoutMs = computeNextSensorPollTimeoutMs(pollIn);
                if (prevPauseForChargingPuck) {
                    // Use remaining deadline until next 30s charging-status recheck so intervening
                    // wakeups never push unplug detection past 30s in Theater/Sleep mode.
                    int64_t remMs = (lastChargingCheckMs + 30000LL) - nowMs;
                    if (remMs < 1000LL) remMs = 1000LL;
                    if (remMs > 30000LL) remMs = 30000LL;
                    if (pollTimeoutMs < 0 || pollTimeoutMs > static_cast<int>(remMs)) {
                        pollTimeoutMs = static_cast<int>(remMs);
                    }
                }

                struct pollfd pfds[5];
                nfds_t nfds = 0;
                pfds[nfds++] = pollfd{qfd, POLLIN, 0};
                const int wakeSlot = (wakeFd >= 0) ? static_cast<int>(nfds++) : -1;
                if (wakeSlot >= 0) pfds[wakeSlot] = pollfd{wakeFd, POLLIN, 0};
                const int dispSlot = (dispIfd >= 0) ? static_cast<int>(nfds++) : -1;
                if (dispSlot >= 0) pfds[dispSlot] = pollfd{dispIfd, POLLIN, 0};
                const int bgTimerSlot = (bgTimerFd >= 0) ? static_cast<int>(nfds++) : -1;
                if (bgTimerSlot >= 0) pfds[bgTimerSlot] = pollfd{bgTimerFd, POLLIN, 0};
                const int wallJumpSlot = (wallJumpFd >= 0) ? static_cast<int>(nfds++) : -1;
                if (wallJumpSlot >= 0) pfds[wallJumpSlot] = pollfd{wallJumpFd, POLLIN, 0};

                int prc = poll(pfds, nfds, pollTimeoutMs);
                if (prc < 0) {
                    if (errno == EINTR) continue;
                    ALOGW("SensorHubBridge: poll() error errno=%d; reconnecting", errno);
                    break;
                }
                if (wakeSlot >= 0 && (pfds[wakeSlot].revents & POLLIN)) {
                    uint64_t drain = 0;
                    while (read(wakeFd, &drain, sizeof(drain)) > 0) {}
                }
                if (dispSlot >= 0 && (pfds[dispSlot].revents & POLLIN)) {
                    (void)dispWatch.drainAndRefresh();
                }
                if (bgTimerSlot >= 0 && (pfds[bgTimerSlot].revents & POLLIN)) {
                    uint64_t expirations = 0;
                    while (read(bgTimerFd, &expirations, sizeof(expirations)) > 0) {}
                }
                if (wallJumpSlot >= 0 && (pfds[wallJumpSlot].revents & (POLLIN | POLLERR))) {
                    uint64_t dummy = 0;
                    (void)read(wallJumpFd, &dummy, sizeof(dummy));
                    const int64_t curWallSec = static_cast<int64_t>(wallClockSec());
                    const int64_t curBootMs = monotonicMs();
                    const long curGmtoffSec = currentLocalGmtoffSec();
                    const WallJumpDecision wjd = evaluateWallJumpEvent(
                        lastWallJumpWallSec, lastWallJumpBootMs, lastWallJumpGmtoffSec,
                        curWallSec, curBootMs, curGmtoffSec, displayOff);
                    lastWallJumpWallSec = curWallSec;
                    lastWallJumpBootMs = curBootMs;
                    lastWallJumpGmtoffSec = curGmtoffSec;
                    if (wjd.keepArmed) {
                        armWallJumpWatcher();
                    } else {
                        disarmWallJumpWatcher();
                    }
                    if (wjd.genuineJump) {
                        ALOGI("SensorHubBridge: detected wall-clock/timezone change; recalculating sleep window boundaries");
                    }
                }
                if (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                    ALOGW("SensorHubBridge: SensorEventQueue fd hangup/err (0x%x); reconnecting",
                          static_cast<unsigned>(pfds[0].revents));
                    break;
                }
                if (pfds[0].revents & POLLIN) {
                    bool needReconnect = false;
                    for (;;) {
                        ssize_t n = queue->read(evBuf, sizeof(evBuf) / sizeof(evBuf[0]));
                        if (n <= 0) {
                            if (n == -EAGAIN || n == -EINTR || n == 0) break;
                            ALOGW("SensorHubBridge: queue->read error=%zd; reconnecting", n);
                            needReconnect = true;
                            break;
                        }
                        // Acknowledge any wake-up sensor events (Offbody / wrist_tilt_gesture)
                        // so SensorService releases SensorService_wakelock immediately.
                        queue->sendAck(evBuf, static_cast<int>(n));
                        for (ssize_t i = 0; i < n; ++i) {
                            const ASensorEvent& ev = evBuf[i];
                            if (ev.type == kSensorTypeStepCounter) {
                                onHardwareSensorSample(ev.type, static_cast<float>(ev.u64.step_counter),
                                                       0, ev.u64.step_counter);
                            } else if (ev.type == kSensorTypeHeartRate) {
                                onHardwareSensorSample(ev.type, ev.heart_rate.bpm,
                                                       static_cast<int32_t>(ev.heart_rate.status));
                            } else if (ev.type == kSensorTypePressure) {
                                onHardwareSensorSample(ev.type, ev.pressure, 3);
                            } else if (sSkinTemp && ev.type == skinTempType) {
                                onHardwareSkinTempEvent(ev.data);
                            } else {
                                onHardwareSensorSample(ev.type, ev.data[0], 3);
                            }
                        }
                    }
                    if (needReconnect) break;
                }
            }

            // Tear down all active SemSensor subscriptions with verified return codes & reconnect retry;
            // any channel whose disable still fails stays actual=true in `semCtrl` across queue reconnect!
            semCtrl.spo2.requested = false;
            semCtrl.hrv.requested = false;
            semCtrl.stress.requested = false;
            for (int tdAttempt = 0; tdAttempt < 3 && semCtrl.anyPendingDisable(); ++tdAttempt) {
                semCtrl.spo2.nextDisableRetryMs = 0;
                semCtrl.hrv.nextDisableRetryMs = 0;
                semCtrl.stress.nextDisableRetryMs = 0;
                if (semCtrl.reconcilePendingDisables(
                        monotonicMs(), kSemTypeSpo2Manual, kSemTypeHrVariability, kSemTypeStress,
                        semDisableFn, semReconnectFn)) {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
            }
            if (semCtrl.anyPendingDisable()) {
                ALOGW("SensorHubBridge: SemSensor disable still pending after queue teardown; will keep retrying after reconnect");
            }
            queue.clear();
            {
                std::lock_guard<std::mutex> lk(mSensorLock);
                mSensorLoopRunning = false;
                mOpticalHwActualOn = semCtrl.anyActualOn();
                mOpticalTransitionInFlight = false;
            }
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
    }

    static void semSensorDataTrampoline(void* ctx, int32_t semType,
                                        const uint8_t* data, size_t len, int64_t ts) {
        if (ctx) {
            static_cast<DccStubService*>(ctx)->onSemSensorData(semType, data, len, ts);
        }
    }

    void scheduleResponseAsync(int32_t reqMsgId, int32_t respMsgId,
                               const uint8_t* payload, size_t payloadLen, uint32_t delayMs) {
        std::vector<uint8_t> buf;
        if (payload && payloadLen > 0u) {
            buf.assign(payload, payload + payloadLen);
        }
        scheduleDynamicResponseAsync(reqMsgId, respMsgId, std::move(buf), delayMs);
    }

    void ensureDispatchWorkerStartedLocked() {
        if (mDispatchThread.joinable() || mDispatchStopping) return;
        mDispatchThread = std::thread([this]() { dispatchWorkerLoop(); });
    }

    void stopDispatchWorker() {
        std::thread t;
        {
            std::lock_guard<std::mutex> lock(mDispatchLock);
            if (mDispatchStopping) return;
            mDispatchStopping = true;
            mDispatchQueue.clear();
            t = std::move(mDispatchThread);
        }
        mDispatchCv.notify_all();
        mDispatchDoneCv.notify_all();
        if (t.joinable()) {
            t.join();
        }
    }

    void dispatchWorkerLoop() {
        std::unique_lock<std::mutex> lock(mDispatchLock);
        while (!mDispatchStopping) {
            if (mDispatchQueue.empty()) {
                mDispatchCv.wait(lock, [this]() {
                    return mDispatchStopping || !mDispatchQueue.empty();
                });
                continue;
            }
            const int64_t nowMs = monotonicMs();
            auto earliestIt = mDispatchQueue.begin();
            for (auto it = mDispatchQueue.begin(); it != mDispatchQueue.end(); ++it) {
                if (it->dueAtMs < earliestIt->dueAtMs ||
                    (it->dueAtMs == earliestIt->dueAtMs && it->seq < earliestIt->seq)) {
                    earliestIt = it;
                }
            }
            if (earliestIt->dueAtMs > nowMs) {
                const int64_t waitMs = earliestIt->dueAtMs - nowMs;
                mDispatchCv.wait_for(lock, std::chrono::milliseconds(waitMs));
                continue;
            }
            PendingDispatch item = std::move(*earliestIt);
            mDispatchQueue.erase(earliestIt);
            mDispatchInFlight = true;
            lock.unlock();

            deliverDynamicResponse(item.reqMsgId, item.respMsgId, item.payload);

            lock.lock();
            mDispatchInFlight = false;
            if (mDispatchQueue.empty()) {
                mDispatchDoneCv.notify_all();
            }
        }
    }

    void scheduleDynamicResponseAsync(int32_t reqMsgId, int32_t respMsgId,
                                      std::vector<uint8_t> payload, uint32_t delayMs) {
        static constexpr size_t kMaxPendingDispatches = 256u;
        bool shouldNotify = false;
        {
            std::lock_guard<std::mutex> lock(mDispatchLock);
            if (mDispatchStopping) return;
            PendingDispatch item{};
            item.dueAtMs = monotonicMs() + static_cast<int64_t>(delayMs);
            item.seq = ++mDispatchSeq;
            item.reqMsgId = reqMsgId;
            item.respMsgId = respMsgId;
            item.payload = std::move(payload);
            const McuDispatchEnqueueResult enq =
                enqueueMcuDispatchWithPriority(&mDispatchQueue, kMaxPendingDispatches, std::move(item));
            if (enq.evictedTelemetry) {
                ALOGW("Async MCU dispatch queue full (%zu); evicted telemetry %d -> %d to preserve %d -> %d",
                      mDispatchQueue.size(), enq.droppedReqMsgId, enq.droppedRespMsgId, reqMsgId, respMsgId);
            } else if (enq.evictedCritical) {
                ALOGW("Async MCU dispatch queue 100%% critical (%zu); evicted oldest critical %d -> %d for %d -> %d",
                      mDispatchQueue.size(), enq.droppedReqMsgId, enq.droppedRespMsgId, reqMsgId, respMsgId);
            } else if (!enq.accepted) {
                ALOGW("Async MCU dispatch queue 100%% critical (%zu); dropped incoming telemetry %d -> %d",
                      mDispatchQueue.size(), reqMsgId, respMsgId);
            }
            if (enq.accepted) {
                ensureDispatchWorkerStartedLocked();
                shouldNotify = true;
            }
        }
        if (shouldNotify) {
            mDispatchCv.notify_one();
        }
    }

    void deliverDynamicResponse(int32_t reqMsgId, int32_t respMsgId,
                                const std::vector<uint8_t>& payload) {
        std::vector<android::sp<android::IBinder>> targets;
        {
            std::lock_guard<std::mutex> lock(mListenerLock);
            targets.reserve(mListeners.size());
            for (const auto& entry : mListeners) {
                if (entry.binder) targets.push_back(entry.binder);
            }
        }
        if (targets.empty()) {
            ALOGW("No MCU listeners registered for response %d -> %d", reqMsgId, respMsgId);
            return;
        }
        android::Parcel notifyData;
        buildNotifyParcel(&notifyData, respMsgId,
                          payload.empty() ? nullptr : payload.data(), payload.size());
        size_t delivered = 0;
        for (const auto& listener : targets) {
            if (!listener) continue;
            android::Parcel unusedReply;
            android::status_t st = listener->transact(
                1, notifyData, &unusedReply, android::IBinder::FLAG_ONEWAY);
            if (st == android::DEAD_OBJECT) {
                removeListener(listener, "DEAD_OBJECT");
            } else if (st != android::OK) {
                ALOGW("MCU response %d -> %d transact to %p failed: %d",
                      reqMsgId, respMsgId, listener.get(), st);
            } else {
                ++delivered;
            }
        }
        ALOGI("Delivered async MCU response %d -> %d (%zu B) to %zu/%zu listener(s)",
              reqMsgId, respMsgId, payload.size(), delivered, targets.size());
    }

    std::mutex mRingLock;
    int mPeerRing[16] = {
        -1, -1, -1, -1, -1, -1, -1, -1,
        -1, -1, -1, -1, -1, -1, -1, -1,
    };
    unsigned mPeerIdx = 0;

    struct ListenerEntry {
        android::sp<android::IBinder> binder;
        pid_t pid = 0;
        int32_t msgId = -1;
    };

    std::mutex mListenerLock;
    std::vector<ListenerEntry> mListeners;
    android::sp<ListenerDeathRecipient> mDeathRecipient;

    std::atomic<uint32_t> mSendSeq{0};
    std::atomic<bool> mAncsConnected{false};
    std::atomic<bool> mHasSeenAncsEvent{false};
    std::atomic<bool> mOafLinkConnected{false};
    std::atomic<bool> mHasSeenOafLinkEvent{false};
    std::atomic<bool> mOafLinkIsRfcomm{false};
    std::atomic<bool> mRuntimeHelpersEnabled{false};
    std::mutex mAncsAddrLock;
    std::string mAncsBleAddr;
    std::string mAncsBtAddr;
    std::mutex mSysPermLock;
    std::vector<uint8_t> mSysPermProto;
    std::string mSysPermPath = kDefaultSysPermPath;
    bool mSysPermLoadedFromDisk = false;
    struct OafTxRetryItem {
        int32_t msgId = 0;
        uint8_t channel = kOafBridgeChanDm;
        uint8_t cmdId = 0u;
        std::vector<uint8_t> payload;
        int64_t enqueuedMs = 0;
        uint8_t attempts = 0u;
    };
    static constexpr size_t kMaxOafTxRetryQueue = 32u;
    static constexpr int64_t kOafTxRetryTtlMs = 300000LL;
    mutable std::mutex mOafTxFlushLock;
    mutable std::mutex mOafTxRetryLock;
    std::deque<OafTxRetryItem> mOafTxRetryQueue;
    std::string mOafBridgeSockOverride;
    std::mutex mDispatchLock;
    std::condition_variable mDispatchCv;
    std::condition_variable mDispatchDoneCv;
    std::deque<PendingDispatch> mDispatchQueue;
    uint64_t mDispatchSeq = 0u;
    bool mDispatchInFlight = false;
    bool mDispatchStopping = false;
    std::thread mDispatchThread;

    // SensorHubBridge state
    std::atomic<int> mWakeEventFd{-1};
    std::atomic<uint32_t> mSleepSyncCnt{0};
    SemSensorClient mSemClient;

    std::mutex mSensorLock;
    bool mSensorConfigDirty = false;
    bool mHasOffbody = false;
    bool mReprimeOffbodyPending = false;
    uint32_t mOnWristState = 0u;  // Default OFF-WRIST until Offbody sensor confirms watch is actually worn
    int64_t mOnWristSinceMs = 0;
    int64_t mLastOffbodyOffMs = 0;
    int64_t mOffbodyPendingZeroDeadlineMs = 0;
    bool mLiftWristEnabled = true;
    bool mSleepModeActive = false;
    bool mDndModeActive = false;
    bool mTheaterModeActive = false;
    int64_t mLastLiftWakeMs = 0;
    int64_t mLastLiftBlockedLogMs = 0;
    int64_t mLastDropWristMs = 0;

    bool isLiftWristAllowedLocked() const {
        const bool confirmedOffWrist = (mHasOffbody && mOnWristState == 0u);
        return mLiftWristEnabled && !mSleepModeActive && !mTheaterModeActive && !confirmedOffWrist;
    }

    static constexpr size_t kMaxHealthHistory = 128u;
    static constexpr size_t kMaxStepHistory = 512u;

    bool mHrMeasureActive = false;
    int64_t mHrMeasureStartMs = 0;
    int64_t mHrMeasureDeadlineMs = 0;
    bool mHrOneShotPending = false;
    int64_t mHrOneShotDeadlineMs = 0;
    uint32_t mLatestHrBpm = 0u;
    uint32_t mLatestHrTs = 0u;
    int64_t mLatestHrMonoMs = 0;
    uint32_t mMinHrBpm = 0u;
    uint32_t mMinHrTs = 0u;
    uint32_t mMaxHrBpm = 0u;
    uint32_t mMaxHrTs = 0u;
    std::deque<HrHistoryItem> mHrHistory;
    std::deque<Spo2HistoryItem> mSpo2History;
    std::deque<StepHistoryItem> mStepHistory;
    std::deque<HrvHistoryItem> mHrvHistory;

    // On-demand SpO2 / HRV / Stress / 60s Assessment state + AFE4510S ECG mutual exclusion
    bool mSpo2MeasureActive = false;
    bool mSpo2DeferredForAfe = false;
    bool mSpo2GotResult = false;
    bool mSpo2UiRefreshed = false;

    // Match the START hint during acquisition only. A confirmed removal tears
    // down the session under this same lock. Never change background wear state.
    bool refreshSpo2UiLocked(const ParsedSamsungSpo2& p) {
        if (!mSpo2MeasureActive || mSpo2DeferredForAfe || mSpo2UiRefreshed ||
            !p.isMeasuring || p.accuracy != 0) return false;
        if (uiWristStatusLocked() == 0u &&
            (p.flag != 1 || mSpo2MeasureStartMs <= mLastOffbodyOffMs)) return false;
        mSpo2UiRefreshed = true;
        return true;
    }

    uint32_t uiWristStatusLocked() const {
        if (mSpo2MeasureActive && !mSpo2DeferredForAfe &&
            (!mHasOffbody || mSpo2UiRefreshed)) return 1u;
        return mOnWristState;
    }
    bool isRecentRealSpo2AvailableLocked(int64_t nowMs, uint32_t nowSec) const {
        if (mLatestSpo2Pct < 70u || mLatestSpo2Pct > 100u) return false;
        if (mLatestSpo2MonoMs > 0 && nowMs >= mLatestSpo2MonoMs &&
            (nowMs - mLatestSpo2MonoMs) < kSpo2CheckupCacheFreshMs) {
            return true;
        }
        const uint32_t maxAgeSec = static_cast<uint32_t>(kSpo2CheckupCacheFreshMs / 1000LL);
        if (mLatestSpo2Ts > 1000000000u && nowSec >= mLatestSpo2Ts &&
            (nowSec - mLatestSpo2Ts) < maxAgeSec) {
            return true;
        }
        return false;
    }

    int64_t mSpo2MeasureStartMs = 0;
    int64_t mSpo2MeasureDeadlineMs = 0;
    int64_t mLastSpo2ProgressMs = 0;
    bool mSpo2PostEcgRefreshPending = false;
    int64_t mSpo2PostEcgRefreshDeadlineMs = 0;
    bool mSpo2PostEcgRefreshActive = false;
    int64_t mSpo2PostEcgRefreshActiveDeadlineMs = 0;
    uint32_t mLatestSpo2Pct = 0u;
    uint32_t mLatestSpo2Ts = 0u;
    int64_t mLatestSpo2MonoMs = 0;
    uint32_t mMinSpo2Pct = 0u;
    uint32_t mMinSpo2Ts = 0u;
    uint32_t mMaxSpo2Pct = 0u;
    uint32_t mMaxSpo2Ts = 0u;

    bool mHrvMeasureActive = false;
    bool mHrvGotResult = false;
    uint32_t mHrvMeasureMode = 0u;
    int64_t mHrvMeasureDeadlineMs = 0;
    uint32_t mLatestHrvMs = 0u;
    uint32_t mLatestHrvTs = 0u;
    uint32_t mLatestStressScore = 0u;
    uint32_t mLatestStressTs = 0u;
    int64_t mLatestStressMonoMs = 0;

    bool mAssessmentLeadWatchActive = false;
    int64_t mAssessmentLeadWatchDeadlineMs = 0;
    int mLastReportedEcgLeadOn = -1;
    int mLiveEcgLeadOn = -1;
    bool mBridgeAfeEcgActive = false;
    int64_t mLastAfeEcgOffMs = 0;
    uint64_t mAfeRequestGen = 0u;
    uint64_t mAfeReconciledGen = 0u;
    bool mOpticalHwActualOn = false;
    bool mOpticalTransitionInFlight = false;
    bool mSensorLoopRunning = false;

    // Low-duty-cycle 24h background health monitoring switches & active probe state.
    // All background probes default OFF (strict opt-in via MCU 16129 HealthSwitchSet / 17669 OsaStateSet)
    // so resting a hand or wearing the watch never turns optical/skin-temp sensors on unexpectedly.
    bool mBgHrEnabled = false;
    bool mBgTempEnabled = false;
    bool mBgStressEnabled = false;
    bool mBgSpo2Enabled = false;
    bool mBgOsaEnabled = false;
    bool mBgHrProbeActive = false;
    int64_t mBgHrProbeDeadlineMs = 0;
    int64_t mLastBgHrMs = 0;
    bool mBgTempProbeActive = false;
    int64_t mBgTempProbeDeadlineMs = 0;
    int64_t mLastBgTempMs = 0;
    bool mBgStressProbeActive = false;
    int64_t mBgStressProbeDeadlineMs = 0;
    int64_t mLastBgStressMs = 0;
    bool mBgSpo2ProbeActive = false;
    int64_t mBgSpo2ProbeDeadlineMs = 0;
    int64_t mLastBgSpo2Ms = 0;
    int64_t mLastBgOpticalDoneMs = 0;
    uint32_t mBgEnableFailStreak = 0u;
    int64_t mBgRetryBackoffUntilMs = 0;

    uint32_t mSemSpo2Logged = 0u;
    uint32_t mSemHrvLogged = 0u;
    uint32_t mSemStressLogged = 0u;

    bool mHasBaro = false;
    bool mBaroBootProbePending = false;
    bool mBaroReplyPending = false;
    int64_t mBaroDeadlineMs = 0;
    int64_t mLastBaroPushMs = 0;
    int64_t mLastBaroSampleMonoMs = 0;
    uint32_t mBaroStartTimeSec = 0u;
    AltitudeSample mCurAlt{};
    AltitudeSample mMaxAlt{};
    AltitudeSample mMinAlt{};
    AltitudeSample mMaxPres{};
    AltitudeSample mMinPres{};
    std::deque<AltitudeSample> mAltitudeHistory;

    bool mHasStepBase = false;
    int32_t mStepBaseDay = 0;
    uint32_t mStepDayOffset = 0u;
    uint64_t mStepBaseCount = 0u;
    uint32_t mDailySteps = 0u;
    uint32_t mActiveHoursMask = 0u;
    uint32_t mDailyWorkoutSec = 0u;
    uint32_t mDailySportCalories = 0u;
    uint32_t mStepGoal = 8000u;
    uint32_t mCalorieGoal = 300u;
    uint32_t mExerciseGoal = 30u;
    uint32_t mActiveHourGoal = 12u;
    int64_t mLastStepPushMs = 0;
    uint32_t mLatestLightLux = 0u;

    FourRingsSummary buildFourRingsSummaryLocked(int64_t nowMs) const {
        FourRingsSummary fr{};
        fr.steps = mDailySteps;
        fr.distanceM = (mDailySteps * 72u) / 100u;
        uint32_t liveSportSec = 0u;
        uint32_t liveSportCal = 0u;
        if (mSportActive) {
            int64_t activeMs = mSportAccumActiveMs;
            if (!mSportPaused && !mSportOffWristPaused && mSportStartMs > 0 && nowMs > mSportStartMs) {
                activeMs += (nowMs - mSportStartMs);
            }
            liveSportSec = static_cast<uint32_t>(std::min<int64_t>(86400LL, activeMs / 1000LL));
            liveSportCal = static_cast<uint32_t>(std::lround(mSportCaloriesAccum));
        }
        fr.activeCalories = (mDailySteps * 4u) / 100u + mDailySportCalories + liveSportCal;
        uint32_t briskMin = 0u;
        const uint32_t dayStart = localDayStartSec();
        for (const auto& b : mStepHistory) {
            if (b.tsSec >= dayStart && b.steps >= 80u) {
                ++briskMin;
            }
        }
        fr.exerciseMin = (mDailyWorkoutSec + liveSportSec) / 60u + briskMin;
        uint32_t mask = mActiveHoursMask & 0x00FFFFFFu;
        uint32_t activeHrs = 0u;
        while (mask != 0u) {
            activeHrs += (mask & 1u);
            mask >>= 1u;
        }
        fr.activeHours = activeHrs;
        fr.stepGoal = mStepGoal;
        fr.calorieGoal = mCalorieGoal;
        fr.exerciseGoal = mExerciseGoal;
        fr.activeHourGoal = mActiveHourGoal;
        return fr;
    }

    bool mHasSkinTemp = false;
    bool mHasSkinTempSensor = false;
    int32_t mSkinTempSensorType = kSensorTypeSamsungSkinTemp;
    bool mHasSkinTempBaseline = false;
    float mSkinTempBaselineC = 34.0f;
    float mLatestSkinTempC = 0.0f;
    uint32_t mSkinTempLogged = 0u;
    bool mTempOneShotPending = false;
    int64_t mTempDeadlineMs = 0;
    int64_t mLastTempProbeSuccessMs = 0;
    int64_t mLastTempProbeFailMs = 0;
    uint32_t mLatestSkinTempTs = 0u;
    uint32_t mCurTempSymptoms = 0u;
    uint32_t mCurTempBehaviors = 0u;
    std::vector<int32_t> mSkinTempHistory;
    std::deque<SkinTempRecordItem> mSkinTempRecords;

    // Sleep Apnea / Sleep Breathing Detection (HeyOsa, class 69 + class 10)
    bool mOsaStatement = false;
    bool mOsaPermission = false;
    bool mOsaActive = false;
    bool mOsaMeasure = false;
    uint32_t mOsaOvernightSamples = 0u;
    uint32_t mOsaDesatEvents = 0u;
    std::vector<std::pair<uint32_t, uint32_t>> mOsaDetails;
    std::deque<std::pair<uint32_t, uint32_t>> mOsaBreathItems;

    // Active Sports & AI SportCoach state
    bool mSportActive = false;
    bool mSportPaused = false;
    bool mSportOffWristPaused = false;
    int64_t mSportPausedSinceMs = 0;
    int64_t mSportOffWristSinceMs = 0;
    pid_t mSportOwnerPid = 0;
    android::sp<android::IBinder> mSportOwnerBinder;
    int64_t mLastSportOwnerCheckMs = 0;
    uint32_t mSportCurrentType = 0u;
    uint64_t mSportSessionId = 0u;
    int64_t mSportStartMs = 0;
    int64_t mSportAccumActiveMs = 0;
    int64_t mSportPreWarmDeadlineMs = 0;
    int64_t mLastSportSensorPushMs = 0;
    double mSportCaloriesAccum = 0.0;
    std::atomic<uint32_t> mSportSessionSeq{0u};
    std::map<uint32_t, std::vector<uint8_t>> mSportSettingsCache;
    std::vector<uint8_t> mSportCoachData;
    std::vector<uint8_t> mSportWeeklyPlan;

    // Reboot-persistent health state (/data/system/oww251_health_state.dat)
    bool mHealthPersistenceEnabled = false;
    std::string mHealthStatePath = kDefaultHealthStatePath;
    int64_t mLastHealthSaveMs = 0;
    uint32_t mLastSavedSteps = 0u;

    struct HealthStateHeader {
        uint8_t magic[4];
        uint32_t version;
        int32_t stepBaseDay;
        uint32_t dailySteps;
        uint32_t latestHrBpm;
        uint32_t latestHrTs;
        uint32_t minHrBpm;
        uint32_t minHrTs;
        uint32_t maxHrBpm;
        uint32_t maxHrTs;
        uint32_t latestSpo2Pct;
        uint32_t latestSpo2Ts;
        uint32_t minSpo2Pct;
        uint32_t minSpo2Ts;
        uint32_t maxSpo2Pct;
        uint32_t maxSpo2Ts;
        uint32_t latestHrvMs;
        uint32_t latestHrvTs;
        uint32_t latestStressScore;
        uint32_t latestStressTs;
        uint32_t hasSkinTemp;
        uint32_t latestSkinTempTs;
        uint32_t hasBaro;
        uint32_t baroStartTimeSec;
        AltitudeSample curAlt;
        AltitudeSample maxAlt;
        AltitudeSample minAlt;
        AltitudeSample maxPres;
        AltitudeSample minPres;
        uint32_t nHr;
        uint32_t nSpo2;
        uint32_t nStep;
        uint32_t nHrv;
        uint32_t nTemp;
        uint32_t nAlt;
    };

    // Appended right after v1 slices when hdr.version >= 2u (keeps v1/v2 files 100% readable!).
    // v3 uses the exact same wire layout as v2, but distinguishes explicit opt-in bgSwitchFlags
    // from legacy v0.4.3 v2 files that persisted forced-on defaults (0x0F).
    struct HealthStateV2Ext {
        uint32_t hasSkinTempBaseline;
        float skinTempBaselineC;
        float latestSkinTempC;
        uint32_t curTempSymptoms;
        uint32_t curTempBehaviors;
        uint32_t osaFlags;        // bit0=stmt, bit1=perm, bit2=active, bit3=measure
        uint32_t bgSwitchFlags;   // bit0=hr, bit1=temp, bit2=stress, bit3=spo2, bit4=osa
        uint32_t osaOvernightSamples;
        uint32_t osaDesatEvents;
        uint32_t nSkinTempRecords;
        uint32_t nOsaDetails;
    };

    // Appended right after v2/v3 slices when hdr.version >= 4u (keeps v1/v2/v3 files 100% readable!).
    struct HealthStateV4Ext {
        uint32_t activeHoursMask;
        uint32_t dailyWorkoutSec;
        uint32_t dailySportCalories;
        uint32_t stepGoal;
        uint32_t calorieGoal;
        uint32_t exerciseGoal;
        uint32_t activeHourGoal;
    };

    struct OsaDetailPod {
        uint32_t tsSec;
        uint32_t level;
    };

    static uint32_t fnv1a32(const uint8_t* data, size_t len) {
        uint32_t h = 2166136261u;
        for (size_t i = 0; i < len; ++i) {
            h ^= static_cast<uint32_t>(data[i]);
            h *= 16777619u;
        }
        return h;
    }

    static bool writeAllFd(int fd, const uint8_t* buf, size_t len) {
        size_t off = 0;
        while (off < len) {
            ssize_t nw = write(fd, buf + off, len - off);
            if (nw < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (nw == 0) return false;
            off += static_cast<size_t>(nw);
        }
        return true;
    }

    bool saveHealthStateLocked(int64_t nowMs, uint32_t versionOverride = 4u) {
        if (mHealthStatePath.empty()) return false;
        HealthStateHeader hdr{};
        hdr.magic[0] = 'G';
        hdr.magic[1] = 'W';
        hdr.magic[2] = 'H';
        hdr.magic[3] = 'S';
        hdr.version = versionOverride;
        hdr.stepBaseDay = (mStepBaseDay != 0) ? mStepBaseDay : localCalendarDay();
        hdr.dailySteps = mDailySteps;
        hdr.latestHrBpm = mLatestHrBpm;
        hdr.latestHrTs = mLatestHrTs;
        hdr.minHrBpm = mMinHrBpm;
        hdr.minHrTs = mMinHrTs;
        hdr.maxHrBpm = mMaxHrBpm;
        hdr.maxHrTs = mMaxHrTs;
        hdr.latestSpo2Pct = mLatestSpo2Pct;
        hdr.latestSpo2Ts = mLatestSpo2Ts;
        hdr.minSpo2Pct = mMinSpo2Pct;
        hdr.minSpo2Ts = mMinSpo2Ts;
        hdr.maxSpo2Pct = mMaxSpo2Pct;
        hdr.maxSpo2Ts = mMaxSpo2Ts;
        hdr.latestHrvMs = mLatestHrvMs;
        hdr.latestHrvTs = mLatestHrvTs;
        hdr.latestStressScore = mLatestStressScore;
        hdr.latestStressTs = mLatestStressTs;
        hdr.hasSkinTemp = mHasSkinTemp ? 1u : 0u;
        hdr.latestSkinTempTs = mLatestSkinTempTs;
        hdr.hasBaro = mHasBaro ? 1u : 0u;
        hdr.baroStartTimeSec = mBaroStartTimeSec;
        hdr.curAlt = mCurAlt;
        hdr.maxAlt = mMaxAlt;
        hdr.minAlt = mMinAlt;
        hdr.maxPres = mMaxPres;
        hdr.minPres = mMinPres;
        hdr.nHr = static_cast<uint32_t>(std::min<size_t>(mHrHistory.size(), kMaxHealthHistory));
        hdr.nSpo2 = static_cast<uint32_t>(std::min<size_t>(mSpo2History.size(), kMaxHealthHistory));
        hdr.nStep = static_cast<uint32_t>(std::min<size_t>(mStepHistory.size(), kMaxStepHistory));
        hdr.nHrv = static_cast<uint32_t>(std::min<size_t>(mHrvHistory.size(), kMaxHealthHistory));
        hdr.nTemp = static_cast<uint32_t>(std::min<size_t>(mSkinTempHistory.size(), 16u));
        hdr.nAlt = static_cast<uint32_t>(std::min<size_t>(mAltitudeHistory.size(), kMaxAltitudeHistory));

        HealthStateV2Ext ext{};
        ext.hasSkinTempBaseline = mHasSkinTempBaseline ? 1u : 0u;
        ext.skinTempBaselineC = mSkinTempBaselineC;
        ext.latestSkinTempC = mLatestSkinTempC;
        ext.curTempSymptoms = mCurTempSymptoms;
        ext.curTempBehaviors = mCurTempBehaviors;
        ext.osaFlags = (mOsaStatement ? 1u : 0u) |
                       (mOsaPermission ? 2u : 0u) |
                       (mOsaActive ? 4u : 0u) |
                       (mOsaMeasure ? 8u : 0u);
        ext.bgSwitchFlags = (mBgHrEnabled ? 1u : 0u) |
                            (mBgTempEnabled ? 2u : 0u) |
                            (mBgStressEnabled ? 4u : 0u) |
                            (mBgSpo2Enabled ? 8u : 0u) |
                            (mBgOsaEnabled ? 16u : 0u);
        ext.osaOvernightSamples = mOsaOvernightSamples;
        ext.osaDesatEvents = mOsaDesatEvents;
        ext.nSkinTempRecords = static_cast<uint32_t>(std::min<size_t>(mSkinTempRecords.size(), kMaxSkinTempRecords));
        ext.nOsaDetails = static_cast<uint32_t>(std::min<size_t>(mOsaDetails.size(), 14u));

        HealthStateV4Ext ext4{};
        ext4.activeHoursMask = mActiveHoursMask;
        ext4.dailyWorkoutSec = mDailyWorkoutSec;
        ext4.dailySportCalories = mDailySportCalories;
        ext4.stepGoal = mStepGoal;
        ext4.calorieGoal = mCalorieGoal;
        ext4.exerciseGoal = mExerciseGoal;
        ext4.activeHourGoal = mActiveHourGoal;

        std::vector<uint8_t> blob;
        blob.reserve(sizeof(hdr) +
                     hdr.nHr * sizeof(HrHistoryItem) +
                     hdr.nSpo2 * sizeof(Spo2HistoryItem) +
                     hdr.nStep * sizeof(StepHistoryItem) +
                     hdr.nHrv * sizeof(HrvHistoryItem) +
                     hdr.nTemp * sizeof(int32_t) +
                     hdr.nAlt * sizeof(AltitudeSample) +
                     sizeof(ext) +
                     ext.nSkinTempRecords * sizeof(SkinTempRecordItem) +
                     ext.nOsaDetails * sizeof(OsaDetailPod) +
                     ((hdr.version >= 4u) ? sizeof(ext4) : 0u) +
                     sizeof(uint32_t));
        auto appendRaw = [&blob](const void* ptr, size_t n) {
            const auto* p = static_cast<const uint8_t*>(ptr);
            blob.insert(blob.end(), p, p + n);
        };
        appendRaw(&hdr, sizeof(hdr));
        for (uint32_t i = 0; i < hdr.nHr; ++i) appendRaw(&mHrHistory[i], sizeof(HrHistoryItem));
        for (uint32_t i = 0; i < hdr.nSpo2; ++i) appendRaw(&mSpo2History[i], sizeof(Spo2HistoryItem));
        for (uint32_t i = 0; i < hdr.nStep; ++i) appendRaw(&mStepHistory[i], sizeof(StepHistoryItem));
        for (uint32_t i = 0; i < hdr.nHrv; ++i) appendRaw(&mHrvHistory[i], sizeof(HrvHistoryItem));
        for (uint32_t i = 0; i < hdr.nTemp; ++i) appendRaw(&mSkinTempHistory[i], sizeof(int32_t));
        for (uint32_t i = 0; i < hdr.nAlt; ++i) appendRaw(&mAltitudeHistory[i], sizeof(AltitudeSample));
        appendRaw(&ext, sizeof(ext));
        for (uint32_t i = 0; i < ext.nSkinTempRecords; ++i) {
            appendRaw(&mSkinTempRecords[i], sizeof(SkinTempRecordItem));
        }
        for (uint32_t i = 0; i < ext.nOsaDetails; ++i) {
            OsaDetailPod pod{mOsaDetails[i].first, mOsaDetails[i].second};
            appendRaw(&pod, sizeof(pod));
        }
        if (hdr.version >= 4u) {
            appendRaw(&ext4, sizeof(ext4));
        }
        const uint32_t crc = fnv1a32(blob.data(), blob.size());
        appendRaw(&crc, sizeof(crc));

        const std::string tmpPath = mHealthStatePath + ".tmp";
        int fd = open(tmpPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd < 0) return false;
        const bool wrote = writeAllFd(fd, blob.data(), blob.size()) && (fsync(fd) == 0);
        close(fd);
        if (!wrote) {
            unlink(tmpPath.c_str());
            return false;
        }
        if (rename(tmpPath.c_str(), mHealthStatePath.c_str()) != 0) {
            unlink(tmpPath.c_str());
            return false;
        }
        mLastHealthSaveMs = nowMs;
        mLastSavedSteps = mDailySteps;
        return true;
    }

public:
    bool enableHealthPersistence(const std::string& path = kDefaultHealthStatePath,
                                 int32_t todayOverride = 0) {
        std::lock_guard<std::mutex> lk(mSensorLock);
        mHealthStatePath = path;
        mHealthPersistenceEnabled = true;
        return loadHealthStateLocked(todayOverride);
    }

    bool saveHealthStateNow(uint32_t versionOverride = 4u) {
        std::lock_guard<std::mutex> lk(mSensorLock);
        return saveHealthStateLocked(monotonicMs(), versionOverride);
    }

    uint32_t getDailyStepsSnapshot() {
        std::lock_guard<std::mutex> lk(mSensorLock);
        return mDailySteps;
    }

    uint32_t getLatestHrSnapshot() {
        std::lock_guard<std::mutex> lk(mSensorLock);
        return mLatestHrBpm;
    }

    uint32_t getLatestSpo2Snapshot() {
        std::lock_guard<std::mutex> lk(mSensorLock);
        return mLatestSpo2Pct;
    }

    bool isLiftWristAllowedSnapshot() {
        std::lock_guard<std::mutex> lk(mSensorLock);
        return isLiftWristAllowedLocked();
    }

    bool isSpo2DeferredForAfeSnapshot() {
        std::lock_guard<std::mutex> lk(mSensorLock);
        return mSpo2DeferredForAfe;
    }

    bool isSpo2PostEcgRefreshPendingSnapshot() {
        std::lock_guard<std::mutex> lk(mSensorLock);
        return mSpo2PostEcgRefreshPending;
    }

    bool isSpo2PostEcgRefreshActiveSnapshot() {
        std::lock_guard<std::mutex> lk(mSensorLock);
        return mSpo2PostEcgRefreshActive;
    }

    void shiftSportStartForTest(int64_t backMs, double addCal = 0.0) {
        std::lock_guard<std::mutex> lk(mSensorLock);
        if (mSportStartMs > 0) mSportStartMs -= backMs;
        mSportCaloriesAccum += addCal;
    }

    FourRingsSummary getFourRingsSummaryForTest() {
        std::lock_guard<std::mutex> lk(mSensorLock);
        return buildFourRingsSummaryLocked(monotonicMs());
    }

    uint32_t getDailyWorkoutSecSnapshot() {
        std::lock_guard<std::mutex> lk(mSensorLock);
        return mDailyWorkoutSec;
    }

    int64_t getSpo2MeasureDeadlineMsSnapshot() {
        std::lock_guard<std::mutex> lk(mSensorLock);
        return mSpo2MeasureDeadlineMs;
    }

    bool isOsaActiveSnapshot() {
        std::lock_guard<std::mutex> lk(mSensorLock);
        return mOsaActive;
    }

    size_t getSkinTempRecordCountSnapshot() {
        std::lock_guard<std::mutex> lk(mSensorLock);
        return mSkinTempRecords.size();
    }

    float getSkinTempBaselineSnapshot() {
        std::lock_guard<std::mutex> lk(mSensorLock);
        return mSkinTempBaselineC;
    }

    uint32_t getOnWristStateSnapshot() {
        std::lock_guard<std::mutex> lk(mSensorLock);
        return mOnWristState;
    }

    uint32_t getBgSwitchFlagsSnapshot() {
        std::lock_guard<std::mutex> lk(mSensorLock);
        return (mBgHrEnabled ? 1u : 0u) |
               (mBgTempEnabled ? 2u : 0u) |
               (mBgStressEnabled ? 4u : 0u) |
               (mBgSpo2Enabled ? 8u : 0u) |
               (mBgOsaEnabled ? 16u : 0u);
    }

    bool hasAnyPendingProbeSnapshot() {
        std::lock_guard<std::mutex> lk(mSensorLock);
        return mBgHrProbeActive || mBgTempProbeActive ||
               mBgStressProbeActive || mBgSpo2ProbeActive ||
               mHrOneShotPending || mTempOneShotPending;
    }

    bool hasAnyActiveHardwareSensorWantedSnapshot() {
        const int64_t nowMs = monotonicMs();
        std::lock_guard<std::mutex> lk(mSensorLock);
        return mHrMeasureActive || mHrOneShotPending || mSpo2MeasureActive || mHrvMeasureActive ||
               mAssessmentLeadWatchActive || mTempOneShotPending ||
               mSpo2PostEcgRefreshPending || mSpo2PostEcgRefreshActive ||
               (nowMs < mBaroDeadlineMs) || (nowMs < mSportPreWarmDeadlineMs) ||
               (mSportActive && !mSportPaused && !mSportOffWristPaused) ||
               mBgHrProbeActive || mBgTempProbeActive || mBgStressProbeActive || mBgSpo2ProbeActive;
    }

    bool isSportActiveSnapshot() {
        std::lock_guard<std::mutex> lk(mSensorLock);
        return mSportActive;
    }

    bool isSportOffWristPausedSnapshot() {
        std::lock_guard<std::mutex> lk(mSensorLock);
        return mSportOffWristPaused;
    }

    void setSportOwnerPidForTest(pid_t pid) {
        std::lock_guard<std::mutex> lk(mSensorLock);
        mSportOwnerPid = pid;
        mLastSportOwnerCheckMs = 0;
    }

    bool reconcileSportLivenessForTest(int64_t nowMs, int ownerAliveOverride) {
        std::lock_guard<std::mutex> lk(mSensorLock);
        return validateSportSessionLocked(nowMs, ownerAliveOverride);
    }

    int64_t getHrMeasureDeadlineSnapshot() {
        std::lock_guard<std::mutex> lk(mSensorLock);
        return mHrMeasureDeadlineMs;
    }

    int64_t getAssessmentDeadlineSnapshot() {
        std::lock_guard<std::mutex> lk(mSensorLock);
        return mAssessmentLeadWatchDeadlineMs;
    }

private:
    bool loadHealthStateLocked(int32_t todayOverride = 0) {
        if (mHealthStatePath.empty()) return false;
        std::ifstream ifs(mHealthStatePath, std::ios::binary | std::ios::ate);
        if (!ifs.is_open()) return false;
        const std::streamoff sz = ifs.tellg();
        if (sz < static_cast<std::streamoff>(sizeof(HealthStateHeader) + sizeof(uint32_t)) ||
            sz > 262144) {
            return false;
        }
        ifs.seekg(0, std::ios::beg);
        std::vector<uint8_t> blob(static_cast<size_t>(sz));
        if (!ifs.read(reinterpret_cast<char*>(blob.data()), sz)) return false;

        uint32_t storedCrc = 0u;
        std::memcpy(&storedCrc, blob.data() + blob.size() - sizeof(uint32_t), sizeof(uint32_t));
        const uint32_t calcCrc = fnv1a32(blob.data(), blob.size() - sizeof(uint32_t));
        if (storedCrc != calcCrc) {
            ALOGW("HealthState: checksum mismatch in %s (ignoring corrupt file)", mHealthStatePath.c_str());
            return false;
        }

        HealthStateHeader hdr{};
        std::memcpy(&hdr, blob.data(), sizeof(hdr));
        if (hdr.magic[0] != 'G' || hdr.magic[1] != 'W' || hdr.magic[2] != 'H' || hdr.magic[3] != 'S' ||
            (hdr.version < 1u || hdr.version > 4u) ||
            hdr.nHr > kMaxHealthHistory || hdr.nSpo2 > kMaxHealthHistory ||
            hdr.nStep > kMaxStepHistory || hdr.nHrv > kMaxHealthHistory ||
            hdr.nTemp > 16u || hdr.nAlt > kMaxAltitudeHistory) {
            return false;
        }
        const size_t baseV1Size = sizeof(hdr) +
                                  hdr.nHr * sizeof(HrHistoryItem) +
                                  hdr.nSpo2 * sizeof(Spo2HistoryItem) +
                                  hdr.nStep * sizeof(StepHistoryItem) +
                                  hdr.nHrv * sizeof(HrvHistoryItem) +
                                  hdr.nTemp * sizeof(int32_t) +
                                  hdr.nAlt * sizeof(AltitudeSample);
        HealthStateV2Ext ext{};
        HealthStateV4Ext ext4{};
        if (hdr.version == 1u) {
            if (blob.size() != baseV1Size + sizeof(uint32_t)) return false;
        } else {
            if (blob.size() < baseV1Size + sizeof(ext) + sizeof(uint32_t)) return false;
            std::memcpy(&ext, blob.data() + baseV1Size, sizeof(ext));
            if (ext.nSkinTempRecords > kMaxSkinTempRecords || ext.nOsaDetails > 14u) return false;
            const size_t expectedV2Size = baseV1Size + sizeof(ext) +
                                          ext.nSkinTempRecords * sizeof(SkinTempRecordItem) +
                                          ext.nOsaDetails * sizeof(OsaDetailPod) +
                                          sizeof(uint32_t);
            const size_t expectedSize = expectedV2Size + ((hdr.version >= 4u) ? sizeof(ext4) : 0u);
            if (blob.size() != expectedSize) return false;
        }

        size_t off = sizeof(hdr);
        auto readSlice = [&](void* dst, size_t bytes) {
            if (bytes > 0u) std::memcpy(dst, blob.data() + off, bytes);
            off += bytes;
        };
        mHrHistory.resize(hdr.nHr);
        for (uint32_t i = 0; i < hdr.nHr; ++i) readSlice(&mHrHistory[i], sizeof(HrHistoryItem));
        mSpo2History.resize(hdr.nSpo2);
        for (uint32_t i = 0; i < hdr.nSpo2; ++i) readSlice(&mSpo2History[i], sizeof(Spo2HistoryItem));
        mStepHistory.resize(hdr.nStep);
        for (uint32_t i = 0; i < hdr.nStep; ++i) readSlice(&mStepHistory[i], sizeof(StepHistoryItem));
        mHrvHistory.resize(hdr.nHrv);
        for (uint32_t i = 0; i < hdr.nHrv; ++i) readSlice(&mHrvHistory[i], sizeof(HrvHistoryItem));
        mSkinTempHistory.resize(hdr.nTemp);
        for (uint32_t i = 0; i < hdr.nTemp; ++i) readSlice(&mSkinTempHistory[i], sizeof(int32_t));
        mAltitudeHistory.resize(hdr.nAlt);
        for (uint32_t i = 0; i < hdr.nAlt; ++i) readSlice(&mAltitudeHistory[i], sizeof(AltitudeSample));
        if (hdr.version >= 2u) {
            off += sizeof(ext);
            mSkinTempRecords.resize(ext.nSkinTempRecords);
            for (uint32_t i = 0; i < ext.nSkinTempRecords; ++i) {
                readSlice(&mSkinTempRecords[i], sizeof(SkinTempRecordItem));
            }
            mOsaDetails.clear();
            mOsaDetails.reserve(ext.nOsaDetails);
            for (uint32_t i = 0; i < ext.nOsaDetails; ++i) {
                OsaDetailPod pod{};
                readSlice(&pod, sizeof(pod));
                mOsaDetails.emplace_back(pod.tsSec, pod.level);
            }
            if (hdr.version >= 4u) {
                readSlice(&ext4, sizeof(ext4));
            }
        }

        const int32_t today = (todayOverride > 0) ? todayOverride : localCalendarDay();
        const bool clockUnsynced = (hdr.stepBaseDay >= 2024000 && today < 2024000);
        const bool sameDay = clockUnsynced || (hdr.stepBaseDay > 0 && hdr.stepBaseDay == today);
        mHasStepBase = false;  // Re-latch hardware CHUB counter on first post-boot STEP_COUNTER event
        mStepBaseCount = 0u;
        mStepBaseDay = clockUnsynced ? hdr.stepBaseDay : today;
        if (sameDay) {
            mDailySteps = std::min<uint32_t>(hdr.dailySteps, 999999u);
            mStepDayOffset = mDailySteps;
            mMinHrBpm = hdr.minHrBpm;
            mMinHrTs = hdr.minHrTs;
            mMaxHrBpm = hdr.maxHrBpm;
            mMaxHrTs = hdr.maxHrTs;
            mMinSpo2Pct = hdr.minSpo2Pct;
            mMinSpo2Ts = hdr.minSpo2Ts;
            mMaxSpo2Pct = hdr.maxSpo2Pct;
            mMaxSpo2Ts = hdr.maxSpo2Ts;
        } else {
            mDailySteps = 0u;
            mStepDayOffset = 0u;
            mMinHrBpm = 0u;
            mMinHrTs = 0u;
            mMaxHrBpm = 0u;
            mMaxHrTs = 0u;
            mMinSpo2Pct = 0u;
            mMinSpo2Ts = 0u;
            mMaxSpo2Pct = 0u;
            mMaxSpo2Ts = 0u;
        }
        mLatestHrBpm = hdr.latestHrBpm;
        mLatestHrTs = hdr.latestHrTs;
        mLatestSpo2Pct = hdr.latestSpo2Pct;
        mLatestSpo2Ts = hdr.latestSpo2Ts;
        mLatestHrvMs = hdr.latestHrvMs;
        mLatestHrvTs = hdr.latestHrvTs;
        mLatestStressScore = hdr.latestStressScore;
        mLatestStressTs = hdr.latestStressTs;
        mHasSkinTemp = (hdr.hasSkinTemp != 0u);
        mLatestSkinTempTs = hdr.latestSkinTempTs;
        mHasBaro = (hdr.hasBaro != 0u);
        mBaroStartTimeSec = hdr.baroStartTimeSec;
        mCurAlt = hdr.curAlt;
        mMaxAlt = hdr.maxAlt;
        mMinAlt = hdr.minAlt;
        mMaxPres = hdr.maxPres;
        mMinPres = hdr.minPres;
        if (hdr.version >= 2u) {
            mHasSkinTempBaseline = (ext.hasSkinTempBaseline != 0u);
            if (mHasSkinTempBaseline && ext.skinTempBaselineC >= 28.0f && ext.skinTempBaselineC <= 41.0f) {
                mSkinTempBaselineC = ext.skinTempBaselineC;
            }
            mLatestSkinTempC = ext.latestSkinTempC;
            mCurTempSymptoms = ext.curTempSymptoms;
            mCurTempBehaviors = ext.curTempBehaviors;
            mOsaStatement = (ext.osaFlags & 1u) != 0u;
            mOsaPermission = (ext.osaFlags & 2u) != 0u;
            mOsaActive = (ext.osaFlags & 4u) != 0u;
            mOsaMeasure = (ext.osaFlags & 8u) != 0u;
            if (hdr.version >= 3u) {
                mBgHrEnabled = (ext.bgSwitchFlags & 1u) != 0u;
                mBgTempEnabled = (ext.bgSwitchFlags & 2u) != 0u;
                mBgStressEnabled = (ext.bgSwitchFlags & 4u) != 0u;
                mBgSpo2Enabled = (ext.bgSwitchFlags & 8u) != 0u;
                mBgOsaEnabled = (ext.bgSwitchFlags & 16u) != 0u;
            } else {
                // Legacy v2 files from v0.4.3 persisted forced-on bgSwitchFlags=0x0F.
                // Reset to opt-in OFF on migration while preserving all real health history and OSA toggle.
                mBgHrEnabled = false;
                mBgTempEnabled = false;
                mBgStressEnabled = false;
                mBgSpo2Enabled = false;
                mBgOsaEnabled = mOsaMeasure;
                ALOGI("HealthState: migrated legacy v2 bgSwitchFlags=0x%x -> opt-in OFF (osa=%d)",
                      ext.bgSwitchFlags, mBgOsaEnabled ? 1 : 0);
            }
            mOsaOvernightSamples = sameDay ? ext.osaOvernightSamples : 0u;
            mOsaDesatEvents = sameDay ? ext.osaDesatEvents : 0u;
        }
        if (hdr.version >= 4u) {
            mActiveHoursMask = sameDay ? (ext4.activeHoursMask & 0x00FFFFFFu) : 0u;
            mDailyWorkoutSec = sameDay ? std::min<uint32_t>(ext4.dailyWorkoutSec, 86400u) : 0u;
            mDailySportCalories = sameDay ? std::min<uint32_t>(ext4.dailySportCalories, 20000u) : 0u;
            if (ext4.stepGoal >= 1000u && ext4.stepGoal <= 100000u) mStepGoal = ext4.stepGoal;
            if (ext4.calorieGoal >= 50u && ext4.calorieGoal <= 10000u) mCalorieGoal = ext4.calorieGoal;
            if (ext4.exerciseGoal >= 5u && ext4.exerciseGoal <= 600u) mExerciseGoal = ext4.exerciseGoal;
            if (ext4.activeHourGoal >= 1u && ext4.activeHourGoal <= 24u) mActiveHourGoal = ext4.activeHourGoal;
        } else if (!sameDay) {
            mActiveHoursMask = 0u;
            mDailyWorkoutSec = 0u;
            mDailySportCalories = 0u;
        }
        mLastSavedSteps = mDailySteps;

        ALOGI("HealthState: restored v%u from %s (day=%d sameDay=%d steps=%u hr=%u spo2=%u hrv=%u stress=%u tempRec=%zu osaAct=%d bgFlags=0x%x hist=[hr:%u spo2:%u step:%u])",
              hdr.version, mHealthStatePath.c_str(), hdr.stepBaseDay, sameDay ? 1 : 0,
              mDailySteps, mLatestHrBpm, mLatestSpo2Pct, mLatestHrvMs, mLatestStressScore,
              mSkinTempRecords.size(), mOsaActive ? 1 : 0,
              (mBgHrEnabled ? 1u : 0u) | (mBgTempEnabled ? 2u : 0u) |
              (mBgStressEnabled ? 4u : 0u) | (mBgSpo2Enabled ? 8u : 0u) | (mBgOsaEnabled ? 16u : 0u),
              hdr.nHr, hdr.nSpo2, hdr.nStep);
        return true;
    }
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
            static const uint8_t kEmptyByte = 0;
            req.writeByteArray(static_cast<size_t>(len), bytes ? bytes : &kEmptyByte);
        }
        req.setDataPosition(0);
        if (svc->onTransact(1, req, &rep, 0) != android::NO_ERROR) return false;
        rep.setDataPosition(0);
        int32_t rc = -1;
        return rep.readExceptionCode() == 0 && rep.readInt32(&rc) == android::OK && rc == 0;
    };

    // 2. Register listener twice (tx 2 handler) to verify deduplication.
    svc->addListener(listener, 100);
    svc->addListener(listener, 100);
    {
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
        events[0].bytes != std::vector<uint8_t>({0x08, 0x01})) {
        std::fprintf(stderr, "[FAIL] unexpected 390 callback (count=%zu)\n", events.size());
        return 1;
    }

    // 4. Send KSC RemoveRequest (391) -> 392 and AncsManager query (7215) -> 7216.
    if (!callSendInfo(391, fakeSaveReq, 2) ||
        !listener->waitForCount(2, 500) || !svc->waitForPendingDispatches(500) ||
        !callSendInfo(7215, fakeSaveReq, 0) ||
        !listener->waitForCount(3, 500) || !svc->waitForPendingDispatches(500)) {
        std::fprintf(stderr, "[FAIL] 391/7215 callbacks failed\n");
        return 1;
    }
    events = listener->snapshot();
    if (events[1].msgType != 392 || events[1].bytes != std::vector<uint8_t>({0x08, 0x01}) ||
        events[2].msgType != 7216 || events[2].bytes != std::vector<uint8_t>({0x08, 0x00})) {
        std::fprintf(stderr, "[FAIL] unexpected 392/7216 payloads\n");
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

    // 7. Verify MCU->OAF multi-channel bridge mapping (DM + health + sports) & abstract SOCK_DGRAM forwarding.
    {
        uint8_t cmd = 0;
        uint8_t ch = 0;
        if (!mapMcuMsgToOafDmCmd(1034, 4, &cmd) || cmd != 5 ||
            !mapMcuMsgToOafDmCmd(1038, 189, &cmd) || cmd != 7 ||
            !mapMcuMsgToOafDmCmd(1040, 12, &cmd) || cmd != 8 ||
            !mapMcuMsgToOafDmCmd(1040, 0, &cmd) || cmd != 73 ||
            !mapMcuMsgToOafDmCmd(1054, 2, &cmd) || cmd != 15 ||
            !mapMcuMsgToOafDmCmd(1095, 5, &cmd) || cmd != 73 ||
            !mapMcuMsgToOafDmCmd(1105, 7, &cmd) || cmd != 35 ||
            !mapMcuMsgToOafDmCmd(1118, 9, &cmd) || cmd != 166 ||
            mapMcuMsgToOafDmCmd(1052, 8, &cmd)) {
            std::fprintf(stderr, "[FAIL] mapMcuMsgToOafDmCmd mapping mismatch\n");
            return 1;
        }
        // Verify A.319 5-byte Multi-Link mChannel prefix strip (and no-op on A.125 raw payloads).
        {
            const uint8_t a319Prefixed[] = {0x00, 0x00, 0x00, 0x00, 0x01, 0x0a, 0x06, 'b', 't'};
            const uint8_t a319KeepAlive5[] = {0x00, 0x00, 0x00, 0x00, 0x01};
            const uint8_t a125Raw[] = {0x0a, 0x06, 'b', 't', '_', '1'};
            const uint8_t* outP = nullptr;
            size_t outL = 0;
            stripA319DmChannelPrefix(1038, a319Prefixed, sizeof(a319Prefixed), &outP, &outL);
            if (outP != a319Prefixed + 5 || outL != 4) {
                std::fprintf(stderr, "[FAIL] stripA319DmChannelPrefix failed on A.319 prefixed 1038\n");
                return 1;
            }
            stripA319DmChannelPrefix(1095, a319KeepAlive5, sizeof(a319KeepAlive5), &outP, &outL);
            if (outP != a319KeepAlive5 + 5 || outL != 0) {
                std::fprintf(stderr, "[FAIL] stripA319DmChannelPrefix failed on A.319 prefixed 1095\n");
                return 1;
            }
            stripA319DmChannelPrefix(1105, a319Prefixed, sizeof(a319Prefixed), &outP, &outL);
            if (outP != a319Prefixed + 5 || outL != 4) {
                std::fprintf(stderr, "[FAIL] stripA319DmChannelPrefix failed on A.319 prefixed 1105\n");
                return 1;
            }
            stripA319DmChannelPrefix(1038, a125Raw, sizeof(a125Raw), &outP, &outL);
            if (outP != a125Raw || outL != sizeof(a125Raw)) {
                std::fprintf(stderr, "[FAIL] stripA319DmChannelPrefix erroneously altered A.125 raw payload\n");
                return 1;
            }
            stripA319DmChannelPrefix(1034, a319Prefixed, sizeof(a319Prefixed), &outP, &outL);
            if (outP != a319Prefixed || outL != sizeof(a319Prefixed)) {
                std::fprintf(stderr, "[FAIL] stripA319DmChannelPrefix erroneously altered msgId 1034\n");
                return 1;
            }
        }
        if (!mapMcuMsgToOafBridge(7941, 2048, &ch, &cmd) || ch != kOafBridgeChanHealth || cmd != 135 ||
            !mapMcuMsgToOafBridge(9907, 16, &ch, &cmd) || ch != kOafBridgeChanHealth || cmd != 135 ||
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
        std::vector<uint8_t> sampleHealth2K(2048);
        for (size_t i = 0; i < sampleHealth2K.size(); ++i) {
            sampleHealth2K[i] = static_cast<uint8_t>((i * 7 + 3) & 0xffu);
        }
        ssize_t sent = forwardDmPayloadToOafBridge(7941, 135, sampleHealth2K.data(),
                                                   sampleHealth2K.size(), testSock,
                                                   kOafBridgeChanHealth);
        std::vector<uint8_t> rxBuf(2064);
        ssize_t got = recv(rfd, rxBuf.data(), rxBuf.size(), MSG_DONTWAIT);
        close(rfd);
        if (sent != static_cast<ssize_t>(8 + sampleHealth2K.size()) || got != sent ||
            std::memcmp(rxBuf.data(), kOafDmBridgeMagic, 4) != 0 ||
            rxBuf[4] != 135 || rxBuf[5] != kOafBridgeChanHealth ||
            rxBuf[6] != 0x08 || rxBuf[7] != 0x00) {
            std::fprintf(stderr, "[FAIL] self-test multi-KB health bridge SOCK_DGRAM round-trip failed\n");
            return 1;
        }
    }

    // 8. Verify dynamic ANCS event parser (6B legacy + 18B v2 with peer BLE/BT MACs)
    //    and 3-field AncsStatusMessage$AncsStatus (7216) transitions.
    {
        const uint8_t goodEv[6] = {'G', 'W', 'E', 'V', kDccEventTypeAncs, 1u};
        const uint8_t goodEvV2[18] = {
            'G', 'W', 'E', 'V', kDccEventTypeAncs, 1u,
            0x6Eu, 0xC4u, 0x12u, 0x87u, 0xF5u, 0x5Fu,
            0xD4u, 0x68u, 0xAAu, 0x14u, 0xEDu, 0x11u,
        };
        const uint8_t badEv[5] = {'G', 'W', 'E', 'V', 1u};
        uint8_t evType = 0, evVal = 0;
        std::string bleMac, btMac;
        if (!parseDccEventPacket(goodEv, sizeof(goodEv), &evType, &evVal, &bleMac, &btMac) ||
            evType != kDccEventTypeAncs || evVal != 1u || !bleMac.empty() || !btMac.empty() ||
            !parseDccEventPacket(goodEvV2, sizeof(goodEvV2), &evType, &evVal, &bleMac, &btMac) ||
            bleMac != "6E:C4:12:87:F5:5F" || btMac != "D4:68:AA:14:ED:11" ||
            parseDccEventPacket(badEv, sizeof(badEv), &evType, &evVal)) {
            std::fprintf(stderr, "[FAIL] parseDccEventPacket validation failed\n");
            return 1;
        }

        svc->addListener(listener, 7216);
        const size_t baseCount = listener->snapshot().size();
        svc->onAncsStateEvent(true);
        if (!listener->waitForCount(baseCount + 1, 500) || !svc->waitForPendingDispatches(500)) return 1;
        svc->onAncsStateEvent(true);  // deduped (same state + same empty addr)
        if (!svc->waitForPendingDispatches(500) || listener->snapshot().size() != baseCount + 1) return 1;
        if (!callSendInfo(7215, fakeSaveReq, 0) ||
            !listener->waitForCount(baseCount + 2, 500) || !svc->waitForPendingDispatches(500)) return 1;
        // Now supply v2 peer BLE/BT MACs -> triggers updated 3-field 7216 (40 B: 2 + 19 + 19).
        svc->onAncsStateEvent(true, bleMac, btMac, false);
        if (!listener->waitForCount(baseCount + 3, 500) || !svc->waitForPendingDispatches(500)) return 1;
        svc->onAncsStateEvent(false);
        if (!listener->waitForCount(baseCount + 4, 500) || !svc->waitForPendingDispatches(500)) return 1;
        if (!callSendInfo(7215, fakeSaveReq, 0) ||
            !listener->waitForCount(baseCount + 5, 500) || !svc->waitForPendingDispatches(500)) return 1;
        const std::vector<uint8_t> wantOn3 = encodeAncsStatusProto(true, btMac, bleMac);
        const std::vector<uint8_t> wantOff3 = encodeAncsStatusProto(false, btMac, bleMac);
        auto evs = listener->snapshot();
        if (wantOn3.size() != 40u || wantOff3.size() != 40u ||
            evs[baseCount + 0].msgType != 7216 || evs[baseCount + 0].bytes != std::vector<uint8_t>({0x08, 0x01}) ||
            evs[baseCount + 1].msgType != 7216 || evs[baseCount + 1].bytes != std::vector<uint8_t>({0x08, 0x01}) ||
            evs[baseCount + 2].msgType != 7216 || evs[baseCount + 2].bytes != wantOn3 ||
            evs[baseCount + 3].msgType != 7216 || evs[baseCount + 3].bytes != wantOff3 ||
            evs[baseCount + 4].msgType != 7216 || evs[baseCount + 4].bytes != wantOff3) {
            std::fprintf(stderr, "[FAIL] dynamic ANCS 7216 3-field sequence mismatch\n");
            return 1;
        }
    }

    // 9. Verify SensorHubBridge: ISA altitude math, Offbody (406/408->405/407), Lift/Drop wrist (410/411/412),
    //    HeartRate realtime (2317->2318) & stats (2311->2312), Barometer/Altitude (15105->15106/15109),
    //    Daily Steps (1795->1796), SkinTemp (15877->15878), and A.319 CombinedStats (7943->7944).
    {
        if (pressureHpaToAltitudeM(1013.25f) != 0 ||
            std::abs(pressureHpaToAltitudeM(967.01f) - 392) > 5 ||
            pressureHpaToAltitudeM(1050.0f) >= 0) {
            std::fprintf(stderr, "[FAIL] ISA pressureHpaToAltitudeM math mismatch (967.01 -> %d)\n",
                         pressureHpaToAltitudeM(967.01f));
            return 1;
        }

        const size_t base = listener->snapshot().size();
        // 9a. Offbody OFF->ON transitions & queries (406->405, 408->407)
        svc->onHardwareSensorSample(kSensorTypeLowLatencyOffbody, 0.0f, 3, 0, false);  // OFF-WRIST -> 407 {08 00}
        svc->onHardwareSensorSample(kSensorTypeLowLatencyOffbody, 1.0f, 3, 0, false);  // ON-WRIST  -> 407 {08 01}
        if (!callSendInfo(kMcuMsgOwSwitchReq, nullptr, 0) ||
            !callSendInfo(kMcuMsgOwStatusReq, nullptr, 0)) return 1;

        // 9b. Wrist-down -> 410 {08 00} & Lift-wrist switch 411 -> 412 {08 01}
        svc->onHardwareSensorSample(kSensorTypeSamsungWristDown, 1.0f, 3, 0, false);
        const uint8_t liftOn[2] = {0x08, 0x01};
        if (!callSendInfo(kMcuMsgLiftWristSwitchReq, liftOn, 2)) return 1;

        // 9c. HeartRate realtime measure: even if stale Offbody was 0 BEFORE start, cold-start NO_CONTACT must emit
        //     state=3 ("measuring", NEVER state=2 "请佩戴手表测量"), then HW 76 BPM recovers onWrist=1 & emits state=0!
        svc->onHardwareSensorSample(kSensorTypeLowLatencyOffbody, 0.0f, 3, 0, false);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const uint8_t hrStart[4] = {0x08, 0x01, 0x10, 0x01};
        if (!callSendInfo(kMcuMsgHrSwitchReq, hrStart, sizeof(hrStart))) return 1;
        svc->onHardwareSensorSample(kSensorTypeHeartRate, 0.0f, ASENSOR_STATUS_NO_CONTACT, 0, false);
        svc->onHardwareSensorSample(kSensorTypeHeartRate, 76.0f, 3, 0, false);
        const uint8_t hrStop[2] = {0x08, 0x00};
        if (!callSendInfo(kMcuMsgHrSwitchReq, hrStop, sizeof(hrStop))) return 1;
        if (!callSendInfo(kMcuMsgHrStatsReq, nullptr, 0)) return 1;

        // 9c2. BmSwitch screenshot transfer (28209) -> instant ACK with syncStatus=2, mcuReceiveState=0 (RCV_SUCCESS)
        const uint8_t ssReq[2] = {0x08, 0x02};
        if (!callSendInfo(kMcuMsgBmScreenshotTransfer, ssReq, sizeof(ssReq))) return 1;

        // 9d. Barometer 967.01 hPa -> live 15109 + request 15105 -> 15106 (pressure=967, altitude~392)
        svc->onHardwareSensorSample(kSensorTypePressure, 967.01f, 3, 0, false);
        const uint8_t altReq[2] = {0x08, 0x01};
        if (!callSendInfo(kMcuMsgAltitudeReq, altReq, 2)) return 1;

        // 9e. StepCounter 1000 (baseline) -> 1350 (+350 daily steps) & request 1795 -> 1796
        svc->onHardwareSensorSample(kSensorTypeStepCounter, 0.0f, 3, 1000u, false);
        svc->onHardwareSensorSample(kSensorTypeStepCounter, 0.0f, 3, 1350u, false);
        if (!callSendInfo(kMcuMsgDailyStatsReq, nullptr, 0)) return 1;

        // 9f. SkinTemp 34.20 C (+70 hundredths vs 33.50 C) & request 15877 -> 15878
        svc->onHardwareSensorSample(kSensorTypeSamsungSkinTemp, 34.20f, 3, 0, false);
        if (!callSendInfo(kMcuMsgTempStatsReq, nullptr, 0)) return 1;

        // 9g. A.319 CombinedStats 7943 -> 7944
        if (!callSendInfo(kMcuMsgCombinedStatsReq, nullptr, 0)) return 1;

        if (!svc->waitForPendingDispatches(1000)) {
            std::fprintf(stderr, "[FAIL] timed out waiting for SensorHubBridge dispatches\n");
            return 1;
        }
        auto evs = listener->snapshot();
        bool saw405 = false, saw407Off = false, saw407On = false, saw410Drop = false, saw412On = false;
        bool saw2318Meas = false, saw2318FalseOffWrist = false, saw2318Valid = false;
        bool saw2312 = false, saw15106 = false, saw15109 = false;
        bool saw1796 = false, saw15878 = false, saw7944 = false, saw28209Ack = false;
        for (size_t i = base; i < evs.size(); ++i) {
            const auto& e = evs[i];
            uint64_t f1 = 0, f2 = 0, f3 = 0, f13 = 0;
            if (e.msgType == kMcuMsgOwSwitchResp && e.bytes == std::vector<uint8_t>({0x08, 0x01})) saw405 = true;
            if (e.msgType == kMcuMsgOwStatusResp && e.bytes == std::vector<uint8_t>({0x08, 0x00})) saw407Off = true;
            if (e.msgType == kMcuMsgOwStatusResp && e.bytes == std::vector<uint8_t>({0x08, 0x01})) saw407On = true;
            if (e.msgType == kMcuMsgLiftWristUpdate && e.bytes == std::vector<uint8_t>({0x08, 0x00})) saw410Drop = true;
            if (e.msgType == kMcuMsgLiftWristSwitchResp && e.bytes == std::vector<uint8_t>({0x08, 0x01})) saw412On = true;
            if (e.msgType == kMcuMsgHrRealtimeResp &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 3u, &f3)) {
                if (f3 == 3u) saw2318Meas = true;
                if (f3 == 2u) saw2318FalseOffWrist = true;
            }
            if (e.msgType == kMcuMsgHrRealtimeResp &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 1u, &f1) && f1 == 76u &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 3u, &f3) && f3 == 0u) {
                saw2318Valid = true;
            }
            if (e.msgType == kMcuMsgBmScreenshotTransfer &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 1u, &f1) && f1 == 2u &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 2u, &f2) && f2 == 0u) {
                saw28209Ack = true;
            }
            if (e.msgType == kMcuMsgHrStatsResp && !e.bytes.empty()) saw2312 = true;
            if (e.msgType == kMcuMsgAltitudeResp &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 13u, &f13) && f13 == 967u) {
                saw15106 = true;
            }
            if (e.msgType == kMcuMsgAltitudePush &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 13u, &f13) && f13 == 967u) {
                saw15109 = true;
            }
            if (e.msgType == kMcuMsgDailyStatsResp && !e.bytes.empty()) saw1796 = true;
            if (e.msgType == kMcuMsgTempStatsResp && !e.bytes.empty()) saw15878 = true;
            if (e.msgType == kMcuMsgCombinedStatsResp && !e.bytes.empty()) saw7944 = true;
        }
        if (saw2318FalseOffWrist ||
            !(saw405 && saw407Off && saw407On && saw410Drop && saw412On &&
              saw2318Meas && saw2318Valid && saw28209Ack && saw2312 && saw15106 && saw15109 &&
              saw1796 && saw15878 && saw7944)) {
            std::fprintf(stderr,
                         "[FAIL] SensorHubBridge self-test mismatch: falseOff=%d "
                         "405=%d 407off=%d 407on=%d 410=%d 412=%d 2318m=%d 2318v=%d 28209=%d 2312=%d 15106=%d 15109=%d 1796=%d 15878=%d 7944=%d\n",
                         saw2318FalseOffWrist ? 1 : 0,
                         saw405, saw407Off, saw407On, saw410Drop, saw412On,
                         saw2318Meas, saw2318Valid, saw28209Ack, saw2312, saw15106, saw15109,
                         saw1796, saw15878, saw7944);
            return 1;
        }
        svc->removeListener(listener, "self-test final cleanup");
    }

    // 10. Verify all 17 HeyHealthService DetailFetcher responses (hasMore=false {0x08, 0x00})
    //     and wear:oobe channel 3 name + CapabilitySync cmd=10 payload.
    {
        if (std::strcmp(oafBridgeChannelName(kOafBridgeChanOobe), "wear:oobe") != 0 ||
            sizeof(kOobeFinishCapSyncProto) != 10u) {
            std::fprintf(stderr, "[FAIL] wear:oobe bridge channel or CapabilitySync proto mismatch\n");
            return 1;
        }
        static constexpr int32_t kDetailReqs[] = {
            1281, 1283, 1293, 1537, 1541, 1793, 1835,
            2305, 2307, 2309, 2329, 2561, 2563, 2567,
            15875, 29697, 29699,
        };
        svc->addListener(listener, -1);
        const size_t baseCount = listener->snapshot().size();
        const uint8_t req6[6] = {0x08, 0x00, 0x10, 0x80, 0x01, 0x00};
        for (int32_t reqId : kDetailReqs) {
            if (!callSendInfo(reqId, req6, sizeof(req6))) {
                std::fprintf(stderr, "[FAIL] DetailFetcher sendInfo(%d) failed\n", reqId);
                return 1;
            }
        }
        const size_t nFetch = sizeof(kDetailReqs) / sizeof(kDetailReqs[0]);
        if (!listener->waitForCount(baseCount + nFetch, 1500) || !svc->waitForPendingDispatches(1500)) {
            std::fprintf(stderr, "[FAIL] DetailFetcher responses timed out\n");
            return 1;
        }
        auto evs = listener->snapshot();
        for (int32_t reqId : kDetailReqs) {
            bool found = false;
            const bool expectPopulated = (reqId == 1793 || reqId == 1835 || reqId == 2305 ||
                                          reqId == 2329 || reqId == 15875);
            for (size_t i = baseCount; i < evs.size(); ++i) {
                if (evs[i].msgType == reqId + 1 && evs[i].bytes.size() >= 2u &&
                    evs[i].bytes[0] == 0x08 && evs[i].bytes[1] == 0x00 &&
                    (expectPopulated ? (evs[i].bytes.size() > 2u) : (evs[i].bytes.size() == 2u))) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                std::fprintf(stderr, "[FAIL] missing DetailFetcher response %d -> %d\n",
                             reqId, reqId + 1);
                return 1;
            }
        }
        svc->removeListener(listener, "self-test detail fetcher cleanup");
    }

    // 11. Verify primary iOS address preservation (existing Settings.Secure MACs must beat
    //     rotating BLE RPAs) and novice guide step blocking predicate.
    {
        auto r1 = DccStubService::resolvePrimaryIosAddresses(
            "6E:C4:12:87:F5:5F", "D4:68:AA:14:ED:11",
            "5A:11:22:33:44:55", "", "", "");
        if (r1.ble != "6E:C4:12:87:F5:5F" || r1.bt != "D4:68:AA:14:ED:11" ||
            r1.writeSecureBle || r1.writeSecureBt) {
            std::fprintf(stderr, "[FAIL] resolvePrimaryIosAddresses overwrote existing Settings.Secure MACs\n");
            return 1;
        }
        auto r2 = DccStubService::resolvePrimaryIosAddresses(
            "", "", "6e:c4:12:87:f5:5f", "", "", "d4:68:aa:14:ed:11");
        if (r2.ble != "6E:C4:12:87:F5:5F" || r2.bt != "D4:68:AA:14:ED:11" ||
            !r2.writeSecureBle || !r2.writeSecureBt) {
            std::fprintf(stderr, "[FAIL] resolvePrimaryIosAddresses failed initial population\n");
            return 1;
        }
        if (!DccStubService::isGuideStepBlocking("") ||
            !DccStubService::isGuideStepBlocking("0") ||
            !DccStubService::isGuideStepBlocking("6") ||
            !DccStubService::isGuideStepBlocking("7") ||
            !DccStubService::isGuideStepBlocking("11") ||
            DccStubService::isGuideStepBlocking("-1") ||
            DccStubService::isGuideStepBlocking("9") ||
            DccStubService::isGuideStepBlocking("10")) {
            std::fprintf(stderr, "[FAIL] isGuideStepBlocking predicate mismatch\n");
            return 1;
        }
    }

    // 12. Verify Sleep Mode (3329 id=5 -> 3383) and Do-Not-Disturb (3329 id=23 -> 3407) MCU loopback.
    {
        svc->addListener(listener, 3383);
        svc->addListener(listener, 3407);
        const size_t before = listener->snapshot().size();
        const uint8_t sleepOn[]  = {0x08, 0x05, 0x10, 0x01};  // id=5, state=1
        const uint8_t sleepOff[] = {0x08, 0x05};              // id=5, state=0 (proto3 default omitted)
        const uint8_t dndOn[]    = {0x08, 0x17, 0x10, 0x01};  // id=23, state=1
        if (!callSendInfo(3329, sleepOn, sizeof(sleepOn)) ||
            !callSendInfo(3329, sleepOff, sizeof(sleepOff)) ||
            !callSendInfo(3329, dndOn, sizeof(dndOn)) ||
            !listener->waitForCount(before + 3, 1500)) {
            std::fprintf(stderr, "[FAIL] SleepMode/DND loopback did not emit 3 responses\n");
            return 1;
        }
        auto evs = listener->snapshot();
        bool sawSleepOn = false, sawSleepOff = false, sawDndOn = false;
        for (size_t i = before; i < evs.size(); ++i) {
            uint64_t st = 99;
            if (pbFindVarintField(evs[i].bytes.data(), evs[i].bytes.size(), 1u, &st)) {
                if (evs[i].msgType == 3383 && st == 1u) sawSleepOn = true;
                if (evs[i].msgType == 3383 && st == 0u) sawSleepOff = true;
                if (evs[i].msgType == 3407 && st == 1u) sawDndOn = true;
            }
        }
        if (!sawSleepOn || !sawSleepOff || !sawDndOn) {
            std::fprintf(stderr, "[FAIL] SleepMode/DND loopback mismatch (on=%d off=%d dnd=%d)\n",
                         sawSleepOn ? 1 : 0, sawSleepOff ? 1 : 0, sawDndOn ? 1 : 0);
            return 1;
        }
        svc->removeListener(listener, "self-test sleep/dnd cleanup");
    }

    // 13. Verify SpO2 (1547->1548 Samsung 28B SPO2Manual lifecycle: data_type=0/1, accuracy=0, NO premature status=1),
    //     HRV/Stress (1307/1309->1308/1318/1310), 60s Assessment (1553), live ECG LeadOn (3386), and CombinedStats (7944).
    {
        svc->addListener(listener, -1);
        const size_t before = listener->snapshot().size();

        // 13a. SpO2 start (1547 switch=1):
        //      - Must NOT emit premature 1548 status=1 (motion reminder causes HeyOxygen text overlap!).
        //      - data_type=2 JSON MetaInfo containing ASCII 'c' (99) MUST NOT emit false 99%!
        //      - data_type=0 flag=0 (WAIT) with data[26]=95 MUST stay quiet (no status=1 overlap, no premature complete)!
        //      - data_type=1 accuracy=1 (ERROR) flag=2 MUST be rejected!
        //      - data_type=0 accuracy=0 (NORMAL) flag=2 (COMPLETE) with data[26]=98 MUST emit status=0 (COMPLETE, spo2=98)!
        const uint8_t spo2Start[] = {0x08, 0x01, 0x10, 0x01};
        if (!callSendInfo(kMcuMsgSpo2MeasureReq, spo2Start, sizeof(spo2Start))) return 1;
        uint8_t samMeta[28] = {0};
        samMeta[4] = 2u;  // MetaInfo JSON packet
        std::memcpy(samMeta + 5, "{\"alg_ver\":\"c1\"}", 16u);  // 'c' == 99!
        svc->onSemSensorData(kSemTypeSpo2Manual, samMeta, sizeof(samMeta), 500LL);

        uint8_t samWait[28] = {0};
        samWait[4] = 0u;   // NormalEvent (SM-L705F data_type=0)
        samWait[5] = 0u;   // Accuracy.NORMAL (0=NORMAL, !=0=ERROR)
        samWait[25] = 0u;  // flag=0 (WAIT / still acquiring)
        samWait[26] = 95u; // preliminary internal byte must NOT trigger premature completion!
        svc->onSemSensorData(kSemTypeSpo2Manual, samWait, sizeof(samWait), 1000LL);

        uint8_t samErrAcc[28] = {0};
        samErrAcc[4] = 1u;  // NormalEvent (data_type=1)
        samErrAcc[5] = 1u;  // Accuracy.ERROR -> must be rejected!
        samErrAcc[25] = 2u;
        samErrAcc[26] = 91u;
        svc->onSemSensorData(kSemTypeSpo2Manual, samErrAcc, sizeof(samErrAcc), 1500LL);

        uint8_t samSpo2[28] = {0};
        samSpo2[4] = 0u;   // NormalEvent (SM-L705F data_type=0!)
        samSpo2[5] = 0u;   // Accuracy.NORMAL (verified from SPO2ManualHandler.parseSPO2ManualNormalEvent)
        samSpo2[25] = 2u;  // flag=2 (COMPLETE)
        samSpo2[26] = 98u; // final SpO2 = 98%
        samSpo2[27] = 74u; // HR = 74 BPM
        svc->onSemSensorData(kSemTypeSpo2Manual, samSpo2, sizeof(samSpo2), 25000LL);

        // 13b. HRV/Stress start (1307 mode=1) -> 1308, then real Samsung 61B HRV packet (SDNN=52, RMSSD=42) -> 1318, then stop 1309 -> 1310
        const uint8_t hrvStart[] = {0x08, 0x01};
        if (!callSendInfo(kMcuMsgHrvMeasureReq, hrvStart, sizeof(hrvStart))) return 1;
        uint8_t samHrv[61] = {0};  // 5 + 2*28
        uint32_t hrvCnt = 2u;
        float sdnn = 52.0f, rmssd = 42.0f, pnn50 = 24.0f;
        std::memcpy(samHrv + 1, &hrvCnt, 4u);
        std::memcpy(samHrv + 5 + 28 + 16, &sdnn, 4u);
        std::memcpy(samHrv + 5 + 28 + 20, &rmssd, 4u);
        std::memcpy(samHrv + 5 + 28 + 24, &pnn50, 4u);
        svc->onSemSensorData(kSemTypeHrVariability, samHrv, sizeof(samHrv), 2000LL);
        if (!callSendInfo(kMcuMsgHrvMeasureCloseReq, nullptr, 0)) return 1;

        // 13c. 60s Assessment PwvStatusSetRequest (1553) & live GWEV ECG LeadOn event -> 3386
        const uint8_t pwvStart[] = {0x08, 0x01};
        const uint8_t pwvStop[] = {0x08, 0x00};
        if (!callSendInfo(kMcuMsgAssessmentPwvReq, pwvStart, sizeof(pwvStart))) return 1;
        svc->onEcgLeadEvent(true);
        if (!callSendInfo(kMcuMsgAssessmentPwvReq, pwvStop, sizeof(pwvStop))) return 1;

        // 13d. CombinedStats (7943 -> 7944) must now carry field 3 (stress) and field 5 (spo2)
        if (!callSendInfo(kMcuMsgCombinedStatsReq, nullptr, 0)) return 1;
        if (!svc->waitForPendingDispatches(1500)) {
            std::fprintf(stderr, "[FAIL] timed out waiting for SpO2/HRV/CombinedStats dispatches\n");
            return 1;
        }

        auto evs = listener->snapshot();
        bool sawSpo2PrematureStatus1 = false, sawSpo2Valid = false, sawSpo2BogusComplete = false;
        bool sawSpo2OnWrist407 = false;
        bool sawHrvStart = false, sawHrvData = false, sawHrvStop = false;
        bool sawEcgLead3386 = false, sawCombStressAndSpo2 = false;
        for (size_t i = before; i < evs.size(); ++i) {
            const auto& e = evs[i];
            uint64_t f1 = 0, f2 = 0, f4 = 0, f5 = 0;
            if (e.msgType == kMcuMsgOwStatusResp && e.bytes == std::vector<uint8_t>({0x08, 0x01})) {
                sawSpo2OnWrist407 = true;
            }
            if (e.msgType == kMcuMsgSpo2MeasureResp) {
                const bool hasF5 = pbFindVarintField(e.bytes.data(), e.bytes.size(), 5u, &f5);
                const uint64_t st = hasF5 ? f5 : 0u;  // proto3 omits status=0
                (void)pbFindVarintField(e.bytes.data(), e.bytes.size(), 2u, &f2);
                if (st == 1u) sawSpo2PrematureStatus1 = true;
                if (st == 0u) {
                    if (f2 == 98u) sawSpo2Valid = true;
                    else sawSpo2BogusComplete = true;
                }
            }
            if (e.msgType == kMcuMsgEcgLeadOnResp &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 1u, &f1) && f1 == 1u) {
                sawEcgLead3386 = true;
            }
            if (e.msgType == kMcuMsgHrvMeasureStartResp &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 1u, &f1) && f1 == 1u) {
                sawHrvStart = true;
            }
            if (e.msgType == kMcuMsgHrvMeasureDataResp &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 2u, &f2) && f2 == 52u &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 4u, &f4) && f4 >= 1u && f4 <= 99u) {
                sawHrvData = true;
            }
            if (e.msgType == kMcuMsgHrvMeasureStopResp &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 1u, &f1) && f1 == 1u) {
                sawHrvStop = true;
            }
            if (e.msgType == kMcuMsgCombinedStatsResp) {
                // Verify wire tags 0x1a (field 3 stress_) and 0x2a (field 5 spo2_) exist in CombinedStats.
                bool hasF3 = false, hasF5 = false;
                size_t pos = 0;
                while (pos < e.bytes.size()) {
                    uint64_t tag = 0;
                    if (!pbReadVarint(e.bytes.data(), e.bytes.size(), &pos, &tag)) break;
                    const uint32_t fn = static_cast<uint32_t>(tag >> 3);
                    const uint32_t wt = static_cast<uint32_t>(tag & 7u);
                    if (wt == 2u) {
                        uint64_t subLen = 0;
                        if (!pbReadVarint(e.bytes.data(), e.bytes.size(), &pos, &subLen) ||
                            subLen > e.bytes.size() - pos) break;
                        if (fn == 3u && subLen > 0u) hasF3 = true;
                        if (fn == 5u && subLen > 0u) hasF5 = true;
                        pos += static_cast<size_t>(subLen);
                    } else if (wt == 0u) {
                        uint64_t dummy = 0;
                        if (!pbReadVarint(e.bytes.data(), e.bytes.size(), &pos, &dummy)) break;
                    } else {
                        break;
                    }
                }
                if (hasF3 && hasF5) sawCombStressAndSpo2 = true;
            }
        }
        if (sawSpo2BogusComplete || sawSpo2PrematureStatus1 ||
            !(sawSpo2OnWrist407 && sawSpo2Valid && sawEcgLead3386 &&
              sawHrvStart && sawHrvData && sawHrvStop && sawCombStressAndSpo2)) {
            std::fprintf(stderr,
                         "[FAIL] SpO2/HRV/Assessment self-test mismatch: bogusSpo2=%d premSt1=%d ow407=%d spo2Val=%d ecg3386=%d hrvStart=%d hrvData=%d hrvStop=%d comb35=%d\n",
                         sawSpo2BogusComplete ? 1 : 0, sawSpo2PrematureStatus1 ? 1 : 0,
                         sawSpo2OnWrist407 ? 1 : 0, sawSpo2Valid ? 1 : 0, sawEcgLead3386 ? 1 : 0,
                         sawHrvStart ? 1 : 0, sawHrvData ? 1 : 0, sawHrvStop ? 1 : 0, sawCombStressAndSpo2 ? 1 : 0);
            return 1;
        }
        svc->removeListener(listener, "self-test spo2/hrv cleanup");
    }

    // 14. Verify Watchface idle screen-off focus predicate (must match ONLY HeyLauncher Watchface with QuickCenter closed).
    {
        const std::string wfFocus =
            "  mCurrentFocus=Window{74000b6 u0 com.heytap.wearable.launcher/com.heytap.wearable.launcher.Launcher}\n";
        const std::string ecgFocus =
            "  mCurrentFocus=Window{8cbda50 u0 com.heytap.wearable.ecg/com.heytap.wearable.ecg.view.EcgMainActivity}\n";
        const std::string nullFocus = "  mCurrentFocus=null\n";
        if (!DccStubService::isWatchfaceHoldingScreenIdle(wfFocus, "0") ||
            !DccStubService::isWatchfaceHoldingScreenIdle(wfFocus, "") ||
            DccStubService::isWatchfaceHoldingScreenIdle(wfFocus, "1") ||
            DccStubService::isWatchfaceHoldingScreenIdle(ecgFocus, "0") ||
            DccStubService::isWatchfaceHoldingScreenIdle(nullFocus, "0")) {
            std::fprintf(stderr, "[FAIL] isWatchfaceHoldingScreenIdle predicate mismatch\n");
            return 1;
        }
    }

    // 15. Verify HeySports & AI SportCoach MCU protocol (2153->2154, 2159->2160, 2219->2220,
    //     2179->2182 + live HR -> 341, 2181 pause/resume, 2189->2190, 2235/2237->2236, 2253->2254, 2261->2262).
    {
        svc->addListener(listener, -1);
        const size_t before = listener->snapshot().size();
        // 2153 SportsTypeDataControl {1: action=1, 2: {2: sportType=1001}}
        std::vector<uint8_t> stSub, stCtrl;
        pbAppendUInt32(&stSub, 2u, 1001u, true);
        pbAppendUInt32(&stCtrl, 1u, 1u, true);
        pbAppendBytes(&stCtrl, 2u, stSub);
        if (!callSendInfo(kMcuMsgSportsTypeDataCtrl, stCtrl.data(), static_cast<int32_t>(stCtrl.size()))) return 1;
        // 2159 SettingsActionData {1: action=2 (MODIFY), 2: {2: sportType=1001, 3: type=5}}
        std::vector<uint8_t> setSub, setReq;
        pbAppendUInt32(&setSub, 2u, 1001u, true);
        pbAppendUInt32(&setSub, 3u, 5u, true);
        pbAppendUInt32(&setReq, 1u, 2u, true);
        pbAppendBytes(&setReq, 2u, setSub);
        if (!callSendInfo(kMcuMsgSportSettingsReq, setReq.data(), static_cast<int32_t>(setReq.size()))) return 1;
        // 2219 SwitchToMcu {2: sportType=1001, 9: sessionId=987654}
        std::vector<uint8_t> swReq;
        pbAppendUInt32(&swReq, 2u, 1001u, true);
        pbAppendUInt64(&swReq, 9u, 987654ULL, true);
        if (!callSendInfo(kMcuMsgSwitchToMcuReq, swReq.data(), static_cast<int32_t>(swReq.size()))) return 1;
        // 2179 SportBeginRequest {2: sportType=1001, 7: sessionId=987654}
        std::vector<uint8_t> begReq;
        pbAppendUInt32(&begReq, 2u, 1001u, true);
        pbAppendUInt64(&begReq, 7u, 987654ULL, true);
        if (!callSendInfo(kMcuMsgSportBeginReq, begReq.data(), static_cast<int32_t>(begReq.size()))) return 1;
        // Live real HR sample during active workout -> must emit 341 Sports$SensorData with heartRate=138!
        svc->onHardwareSensorSample(kSensorTypeHeartRate, 138.0f, 3, 0, false);
        // 2189 SportStopRequest {5: stopReason=0}
        std::vector<uint8_t> stopReq;
        pbAppendUInt32(&stopReq, 5u, 0u, true);
        if (!callSendInfo(kMcuMsgSportStopReq, stopReq.data(), static_cast<int32_t>(stopReq.size()))) return 1;
        // AI Coach (2235 -> 2236), CourseList (2253 -> 2254), FatMax (2261 -> 2262)
        if (!callSendInfo(kMcuMsgSportCoachDataReq, nullptr, 0) ||
            !callSendInfo(kMcuMsgSportCourseListReq, nullptr, 0) ||
            !callSendInfo(kMcuMsgSportFatMaxReq, nullptr, 0)) return 1;
        if (!svc->waitForPendingDispatches(1500)) {
            std::fprintf(stderr, "[FAIL] Sports/AI Coach MCU self-test timed out\n");
            return 1;
        }
        auto evs = listener->snapshot();
        bool saw2154 = false, saw2160 = false, saw2220 = false, saw2182 = false;
        bool saw341 = false, saw2190 = false, saw2236 = false, saw2254 = false, saw2262 = false;
        for (size_t i = before; i < evs.size(); ++i) {
            const auto& e = evs[i];
            uint64_t f1 = 0, f2 = 0, f3 = 0, f5 = 0;
            if (e.msgType == kMcuMsgSportsTypeDataRes &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 1u, &f1) && f1 == 1u) saw2154 = true;
            if (e.msgType == kMcuMsgSportSettingsResp &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 1u, &f1) && f1 == 1u) saw2160 = true;
            if (e.msgType == kMcuMsgSwitchToMcuResp &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 1u, &f1) && f1 == 1u &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 2u, &f2) && f2 == 987654ULL) saw2220 = true;
            if (e.msgType == kMcuMsgStartSportResp &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 1u, &f1) && f1 == 0u &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 2u, &f2) && f2 == 1001u) saw2182 = true;
            if (e.msgType == kMcuMsgSportSensorData &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 2u, &f2) && f2 == 138u) saw341 = true;
            if (e.msgType == kMcuMsgSportStopResp &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 1u, &f1) && f1 == 0u) saw2190 = true;
            if (e.msgType == kMcuMsgSportCoachDataResp &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 5u, &f5) && f5 == 1u) saw2236 = true;
            if (e.msgType == kMcuMsgSportCourseListResp &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 3u, &f3) && f3 == 1u) saw2254 = true;
            if (e.msgType == kMcuMsgSportFatMaxResp &&
                pbFindVarintField(e.bytes.data(), e.bytes.size(), 3u, &f3) && f3 == 130u) saw2262 = true;
        }
        if (!(saw2154 && saw2160 && saw2220 && saw2182 && saw341 && saw2190 && saw2236 && saw2254 && saw2262)) {
            std::fprintf(stderr,
                         "[FAIL] Sports/AI Coach MCU mismatch: 2154=%d 2160=%d 2220=%d 2182=%d 341=%d 2190=%d 2236=%d 2254=%d 2262=%d\n",
                         saw2154, saw2160, saw2220, saw2182, saw341, saw2190, saw2236, saw2254, saw2262);
            return 1;
        }
        svc->removeListener(listener, "self-test sports cleanup");
    }

    // 16. Verify health state atomic reboot persistence & midnight rollover
    {
        const std::string testStatePath = "/tmp/oww251_health_state_selftest.dat";
        unlink(testStatePath.c_str());
        svc->enableHealthPersistence(testStatePath);
        if (!svc->saveHealthStateNow()) {
            std::fprintf(stderr, "[FAIL] saveHealthStateNow() failed on %s\n", testStatePath.c_str());
            return 1;
        }
        // Simulate reboot on the SAME day: fresh service loads 350 steps + HR 138 + SpO2 98%,
        // then CHUB STEP_COUNTER restarts at 0 and walks +45 -> total MUST be 395 (never wiped to 45!).
        android::sp<DccStubService> rebooted = new DccStubService();
        if (!rebooted->enableHealthPersistence(testStatePath) ||
            rebooted->getDailyStepsSnapshot() != 350u ||
            rebooted->getLatestHrSnapshot() != 138u ||
            rebooted->getLatestSpo2Snapshot() != 98u) {
            std::fprintf(stderr, "[FAIL] reboot same-day restore mismatch (steps=%u hr=%u spo2=%u)\n",
                         rebooted->getDailyStepsSnapshot(), rebooted->getLatestHrSnapshot(),
                         rebooted->getLatestSpo2Snapshot());
            unlink(testStatePath.c_str());
            return 1;
        }
        rebooted->onHardwareSensorSample(kSensorTypeStepCounter, 0.0f, 3, 0u, false);
        rebooted->onHardwareSensorSample(kSensorTypeStepCounter, 0.0f, 3, 45u, false);
        if (rebooted->getDailyStepsSnapshot() != 395u) {
            std::fprintf(stderr, "[FAIL] post-reboot step accumulation mismatch (got=%u want=395)\n",
                         rebooted->getDailyStepsSnapshot());
            unlink(testStatePath.c_str());
            return 1;
        }
        // Simulate reboot on a NEW day: daily steps reset to 0 while latest HR/SpO2 history preserved!
        android::sp<DccStubService> nextDay = new DccStubService();
        if (!nextDay->enableHealthPersistence(testStatePath, 20990101) ||
            nextDay->getDailyStepsSnapshot() != 0u ||
            nextDay->getLatestHrSnapshot() != 138u ||
            nextDay->getLatestSpo2Snapshot() != 98u) {
            std::fprintf(stderr, "[FAIL] next-day rollover restore mismatch (steps=%u hr=%u spo2=%u)\n",
                         nextDay->getDailyStepsSnapshot(), nextDay->getLatestHrSnapshot(),
                         nextDay->getLatestSpo2Snapshot());
            unlink(testStatePath.c_str());
            return 1;
        }
        unlink(testStatePath.c_str());
    }

    auto sendToSvc = [&](const android::sp<DccStubService>& target,
                         int32_t msgId, const uint8_t* buf, int32_t len) -> bool {
        android::Parcel req, rep;
        req.writeInterfaceToken(android::String16(kDeamonServiceDesc));
        req.writeInt32(msgId);
        req.writeInt32(1);  // McuData non-null
        if (!buf) {
            req.writeInt32(-1);  // Java null byte[] inside McuData
        } else {
            static const uint8_t kEmpty = 0;
            req.writeByteArray(static_cast<size_t>(len), len > 0 ? buf : &kEmpty);
        }
        req.setDataPosition(0);
        if (target->onTransact(1, req, &rep, 0) != android::NO_ERROR) return false;
        rep.setDataPosition(0);
        int32_t rc = -1;
        return rep.readExceptionCode() == 0 && rep.readInt32(&rc) == android::OK && rc == 0;
    };

    // 17. Verify MCU 372 lift-to-wake switch & Sleep Mode (3329 id=5) strictly suppress wrist_tilt_gesture (410)
    {
        android::sp<DccStubService> gsvc = new DccStubService();
        gsvc->addListener(listener, -1);
        // Send MCU 372 PreferenceBody {1:7, 6:{1:2, 3:{1:0}}} -> lift-to-wake OFF
        std::vector<uint8_t> swT, subCmd, prefOff;
        pbAppendUInt32(&swT, 1u, 0u, true);
        pbAppendUInt32(&subCmd, 1u, 2u, true);
        pbAppendBytes(&subCmd, 3u, swT);
        pbAppendUInt32(&prefOff, 1u, 7u, true);
        pbAppendBytes(&prefOff, 6u, subCmd);
        if (!sendToSvc(gsvc, kMcuMsgPreferenceBody, prefOff.data(), static_cast<int32_t>(prefOff.size())) ||
            gsvc->isLiftWristAllowedSnapshot()) {
            std::fprintf(stderr, "[FAIL] MCU 372 lift-wrist OFF did not gate lift-to-wake\n");
            return 1;
        }
        const size_t beforeOff = listener->snapshot().size();
        gsvc->onHardwareSensorSample(kSensorTypeWristTiltGesture, 1.0f, 3, 0u, false);
        gsvc->waitForPendingDispatches(500);
        if (listener->snapshot().size() != beforeOff) {
            std::fprintf(stderr, "[FAIL] wrist_tilt_gesture emitted 410 while MCU 372 lift-wrist OFF\n");
            return 1;
        }
        // Re-enable lift-to-wake via MCU 372 {1:7, 6:{1:2, 3:{1:1}}}, then turn Sleep Mode ON via 3329 {1:5, 2:1}
        std::vector<uint8_t> swOn, subOn, prefOn;
        pbAppendUInt32(&swOn, 1u, 1u, true);
        pbAppendUInt32(&subOn, 1u, 2u, true);
        pbAppendBytes(&subOn, 3u, swOn);
        pbAppendUInt32(&prefOn, 1u, 7u, true);
        pbAppendBytes(&prefOn, 6u, subOn);
        if (!sendToSvc(gsvc, kMcuMsgPreferenceBody, prefOn.data(), static_cast<int32_t>(prefOn.size())) ||
            !gsvc->isLiftWristAllowedSnapshot()) {
            std::fprintf(stderr, "[FAIL] MCU 372 lift-wrist ON did not re-enable lift-to-wake\n");
            return 1;
        }
        std::vector<uint8_t> sleepOn;
        pbAppendUInt32(&sleepOn, 1u, 5u, true);
        pbAppendUInt32(&sleepOn, 2u, 1u, true);
        if (!sendToSvc(gsvc, 3329, sleepOn.data(), static_cast<int32_t>(sleepOn.size())) ||
            gsvc->isLiftWristAllowedSnapshot()) {
            std::fprintf(stderr, "[FAIL] Sleep Mode (3329 id=5 state=1) did not suppress lift-to-wake\n");
            return 1;
        }
        gsvc->waitForPendingDispatches(500);
        const size_t beforeSleep = listener->snapshot().size();
        gsvc->onHardwareSensorSample(kSensorTypeWristTiltGesture, 1.0f, 3, 0u, false);
        gsvc->waitForPendingDispatches(500);
        if (listener->snapshot().size() != beforeSleep) {
            std::fprintf(stderr, "[FAIL] wrist_tilt_gesture emitted 410 during Sleep Mode!\n");
            return 1;
        }
        gsvc->removeListener(listener, "self-test lift/sleep cleanup");
    }

    // 18. Verify Wrist Skin Temperature (15875->15876, 15877->15878 X3 state=1 empty vs 0 data,
    //     7944 field 6 always present so HeyTemperature never opens blank, Samsung packed data[0]==1.0f event, 15881 state set)
    {
        android::sp<DccStubService> tsvc = new DccStubService();
        tsvc->addListener(listener, -1);
        const size_t b0 = listener->snapshot().size();
        // Before any real MLX90632 reading -> 15878 & 7944 field 6 must BOTH report X3 state=1 ("No data")
        if (!sendToSvc(tsvc, kMcuMsgTempStatsReq, nullptr, 0) ||
            !sendToSvc(tsvc, kMcuMsgCombinedStatsReq, nullptr, 0)) return 1;
        tsvc->waitForPendingDispatches(500);
        auto ev0 = listener->snapshot();
        bool sawEmptyState1 = false;
        bool sawCombinedEmptyTempState1 = false;
        for (size_t i = b0; i < ev0.size(); ++i) {
            if (ev0[i].msgType == kMcuMsgTempStatsResp) {
                uint64_t f2 = 99u;
                (void)pbFindVarintField(ev0[i].bytes.data(), ev0[i].bytes.size(), 2u, &f2);
                if (f2 == 1u) sawEmptyState1 = true;
            }
            if (ev0[i].msgType == kMcuMsgCombinedStatsResp) {
                std::vector<uint8_t> f6;
                uint64_t st = 99u;
                if (pbFindBytesField(ev0[i].bytes.data(), ev0[i].bytes.size(), 6u, &f6) &&
                    pbFindVarintField(f6.data(), f6.size(), 2u, &st) && st == 1u) {
                    sawCombinedEmptyTempState1 = true;
                }
            }
        }
        // Feed real Samsung SkinTempSensor packed HIDL batch (data[0]=1.0f, 2 slots: 34.20 C then 34.45 C)
        float packedBatch[16] = {};
        packedBatch[0] = 1.0f;
        packedBatch[1] = 0.0f; packedBatch[2] = 26.50f; packedBatch[3] = 34.20f; packedBatch[4] = 0.0f;
        packedBatch[5] = 1.0f; packedBatch[6] = 26.45f; packedBatch[7] = 34.45f; packedBatch[8] = 1.0f;
        tsvc->onHardwareSkinTempEvent(packedBatch, false);
        std::vector<uint8_t> stSet;
        pbAppendUInt32(&stSet, 1u, 3u, true);
        pbAppendUInt32(&stSet, 2u, 5u, true);
        if (!sendToSvc(tsvc, kMcuMsgTempStateSet, stSet.data(), static_cast<int32_t>(stSet.size()))) return 1;
        const size_t b1 = listener->snapshot().size();
        if (!sendToSvc(tsvc, kMcuMsgTempStatsReq, nullptr, 0) ||
            !sendToSvc(tsvc, kMcuMsgTempDetailReq, nullptr, 0)) return 1;
        tsvc->waitForPendingDispatches(500);
        auto ev1 = listener->snapshot();
        bool sawDataState0 = false, sawRecentFirst = false, sawDetailRec = false;
        for (size_t i = b1; i < ev1.size(); ++i) {
            if (ev1[i].msgType == kMcuMsgTempStatsResp) {
                uint64_t f2 = 99u;
                std::vector<uint8_t> f5;
                if (pbFindVarintField(ev1[i].bytes.data(), ev1[i].bytes.size(), 2u, &f2) && f2 == 0u) {
                    sawDataState0 = true;
                }
                if (pbFindBytesField(ev1[i].bytes.data(), ev1[i].bytes.size(), 5u, &f5) && !f5.empty()) {
                    // Most recent sample (34.45 C vs EMA ~34.21 C -> ~+24) must come BEFORE first sample (0)
                    size_t pos = 0;
                    uint64_t firstVal = 0;
                    if (pbReadVarint(f5.data(), f5.size(), &pos, &firstVal) && firstVal > 0u) {
                        sawRecentFirst = true;
                    }
                }
            }
            if (ev1[i].msgType == kMcuMsgTempDetailResp) {
                std::vector<uint8_t> rec;
                uint64_t symp = 0u;
                if (pbFindBytesField(ev1[i].bytes.data(), ev1[i].bytes.size(), 4u, &rec) &&
                    pbFindVarintField(rec.data(), rec.size(), 5u, &symp) && symp == 3u) {
                    sawDetailRec = true;
                }
            }
        }
        if (!(sawEmptyState1 && sawCombinedEmptyTempState1 && sawDataState0 && sawRecentFirst && sawDetailRec)) {
            std::fprintf(stderr,
                         "[FAIL] SkinTemp self-test mismatch: empty1=%d comb1=%d data0=%d recent=%d detail=%d\n",
                         sawEmptyState1 ? 1 : 0, sawCombinedEmptyTempState1 ? 1 : 0,
                         sawDataState0 ? 1 : 0, sawRecentFirst ? 1 : 0, sawDetailRec ? 1 : 0);
            return 1;
        }
        tsvc->removeListener(listener, "self-test skintemp cleanup");
    }

    // 19. Verify HeyOsa activation & state/data (17671->17672, 17669->17668, 17665->17666, 2563->2564)
    {
        android::sp<DccStubService> osvc = new DccStubService();
        osvc->addListener(listener, -1);
        const size_t b0 = listener->snapshot().size();
        // queryActive (17671) with null byte[] -> 17672 {1:1, 2:0} + 17668 state
        if (!sendToSvc(osvc, kMcuMsgOsaActiveQueryReq, nullptr, 0)) return 1;
        std::vector<uint8_t> osaState;
        pbAppendUInt32(&osaState, 1u, 1u, true);
        pbAppendUInt32(&osaState, 2u, 1u, true);
        pbAppendUInt32(&osaState, 3u, 1u, true);
        pbAppendUInt32(&osaState, 4u, 1u, true);
        if (!sendToSvc(osvc, kMcuMsgOsaStateSet, osaState.data(), static_cast<int32_t>(osaState.size())) ||
            !sendToSvc(osvc, kMcuMsgOsaDataReq, nullptr, 0) ||
            !sendToSvc(osvc, kMcuMsgSleepBreathDetailReq, nullptr, 0)) return 1;
        osvc->waitForPendingDispatches(500);
        auto ev = listener->snapshot();
        bool saw17672 = false, saw17668 = false, saw17666 = false, saw2564 = false;
        for (size_t i = b0; i < ev.size(); ++i) {
            uint64_t f1 = 0u, f4 = 0u;
            if (ev[i].msgType == kMcuMsgOsaActiveQueryResp &&
                pbFindVarintField(ev[i].bytes.data(), ev[i].bytes.size(), 1u, &f1) && f1 == 1u) saw17672 = true;
            if (ev[i].msgType == kMcuMsgOsaStateResp &&
                pbFindVarintField(ev[i].bytes.data(), ev[i].bytes.size(), 4u, &f4) && f4 == 1u) saw17668 = true;
            if (ev[i].msgType == kMcuMsgOsaDataResp) saw17666 = true;
            if (ev[i].msgType == kMcuMsgSleepBreathDetailResp) saw2564 = true;
        }
        if (!(osvc->isOsaActiveSnapshot() && saw17672 && saw17668 && saw17666 && saw2564)) {
            std::fprintf(stderr, "[FAIL] HeyOsa self-test mismatch: act=%d 17672=%d 17668=%d 17666=%d 2564=%d\n",
                         osvc->isOsaActiveSnapshot() ? 1 : 0, saw17672, saw17668, saw17666, saw2564);
            return 1;
        }
        osvc->removeListener(listener, "self-test osa cleanup");
    }

    // 20. Verify AFE4510S ECG/SpO2 mutual exclusion & 60s Checkup SpO2 scheduling
    {
        android::sp<DccStubService> asvc = new DccStubService();
        asvc->addListener(listener, -1);
        asvc->onHardwareSensorSample(kSensorTypeLowLatencyOffbody, 1.0f, 3, 0u, false);
        // 20a. 1553 lead watch alone (without real hardware ECG active) must NOT deadlock 1547 SpO2!
        std::vector<uint8_t> pwvOn, spo2Start, spo2Stop;
        pbAppendUInt32(&pwvOn, 1u, 1u, true);
        pbAppendUInt32(&spo2Start, 1u, 1u, true);
        pbAppendUInt32(&spo2Stop, 1u, 0u, true);
        if (!sendToSvc(asvc, kMcuMsgAssessmentPwvReq, pwvOn.data(), static_cast<int32_t>(pwvOn.size())) ||
            !sendToSvc(asvc, kMcuMsgSpo2MeasureReq, spo2Start.data(), static_cast<int32_t>(spo2Start.size())) ||
            asvc->isSpo2DeferredForAfeSnapshot()) {
            std::fprintf(stderr, "[FAIL] 1553 alone falsely deadlocked 1547 SpO2!\n");
            return 1;
        }
        // 20b. Mid-flight real hardware ECG ON must defer active SpO2 AND extend its deadline (+75s)!
        const int64_t dlBefore = asvc->getSpo2MeasureDeadlineMsSnapshot();
        asvc->onAfeEcgActiveEvent(true);
        const int64_t dlAfter = asvc->getSpo2MeasureDeadlineMsSnapshot();
        if (!asvc->isSpo2DeferredForAfeSnapshot() || dlAfter < dlBefore + 60000LL) {
            std::fprintf(stderr, "[FAIL] Mid-flight ECG did not defer/extend SpO2 deadline (def=%d before=%lld after=%lld)!\n",
                         asvc->isSpo2DeferredForAfeSnapshot() ? 1 : 0,
                         static_cast<long long>(dlBefore), static_cast<long long>(dlAfter));
            return 1;
        }
        // 20c. Cancelling deferred checkup 1547 while on-wrist must arm 1 post-ECG real SpO2 refresh!
        if (!sendToSvc(asvc, kMcuMsgSpo2MeasureReq, spo2Stop.data(), static_cast<int32_t>(spo2Stop.size())) ||
            !asvc->isSpo2PostEcgRefreshPendingSnapshot()) {
            std::fprintf(stderr, "[FAIL] Cancelling deferred checkup SpO2 did not arm post-ECG real refresh!\n");
            return 1;
        }
        // 20d. Cold-start hardware ECG ON with loopRunning && !opticalActualOn must grant immediate GWAK OK!
        android::sp<DccStubService> csvc = new DccStubService();
        const std::string spo2CachePath = "/tmp/oww251_spo2_cache_selftest.dat";
        unlink(spo2CachePath.c_str());
        csvc->enableHealthPersistence(spo2CachePath);
        if (!sendToSvc(csvc, kMcuMsgSpo2MeasureReq, spo2Start.data(), static_cast<int32_t>(spo2Start.size()))) {
            return 1;
        }
        uint8_t realSpo2Pkt[28] = {};
        realSpo2Pkt[4] = 0u;   // NormalEvent
        realSpo2Pkt[5] = 0u;   // Accuracy.NORMAL
        realSpo2Pkt[25] = 2u;  // flag=2 (COMPLETE)
        realSpo2Pkt[26] = 98u; // final SpO2 = 98%
        realSpo2Pkt[27] = 72u; // HR = 72 BPM
        csvc->onSemSensorData(kSemTypeSpo2Manual, realSpo2Pkt, sizeof(realSpo2Pkt), 0);
        csvc->saveHealthStateNow(3u);

        // Reload into a fresh DccStubService (mLatestSpo2MonoMs==0, only persisted wall-clock mLatestSpo2Ts!)
        android::sp<DccStubService> rsvc = new DccStubService();
        if (!rsvc->enableHealthPersistence(spo2CachePath)) {
            unlink(spo2CachePath.c_str());
            return 1;
        }
        unlink(spo2CachePath.c_str());
        rsvc->setOpticalHwStateForTest(/*loopRunning=*/true, /*opticalActualOn=*/false);
        if (rsvc->onAfeEcgActiveEvent(true) != kDccAfeAckOk) {
            std::fprintf(stderr, "[FAIL] Cold-start ECG ON returned BUSY despite idle optical hardware!\n");
            return 1;
        }
        // 20e. Persisted real SpO2 sample (within 15 min wall-clock) must serve cleanly during active ECG!
        const size_t bSpo2 = listener->snapshot().size();
        rsvc->addListener(listener, -1);
        if (!sendToSvc(rsvc, kMcuMsgSpo2MeasureReq, spo2Start.data(), static_cast<int32_t>(spo2Start.size())) ||
            rsvc->isSpo2DeferredForAfeSnapshot()) {
            std::fprintf(stderr, "[FAIL] Fresh real SpO2 cache was not served during active ECG!\n");
            return 1;
        }
        rsvc->waitForPendingDispatches(500);
        auto evS = listener->snapshot();
        bool sawCached98 = false;
        for (size_t i = bSpo2; i < evS.size(); ++i) {
            uint64_t pct = 0;
            if (evS[i].msgType == kMcuMsgSpo2MeasureResp &&
                pbFindVarintField(evS[i].bytes.data(), evS[i].bytes.size(), 2u, &pct) && pct == 98u) {
                sawCached98 = true;
            }
        }
        if (!sawCached98) {
            std::fprintf(stderr, "[FAIL] Fresh real SpO2 cache did not emit 1548 with 98%%!\n");
            return 1;
        }
        rsvc->onAfeEcgActiveEvent(false);
        rsvc->removeListener(listener, "self-test afe rsvc cleanup");
        asvc->onAfeEcgActiveEvent(false);
        asvc->removeListener(listener, "self-test afe asvc cleanup");
    }

    // 21. Verify PasswordSync (3347->3348), BmSwitchToMcu (28161->28162, 28163->28164),
    //     HealthSwitch (16129->16130 Settings$HostSet f18/f22/goals, 16133->16134 McuAllSw, 16137->16138),
    //     DailyOxygenStats (1543->1544), and HeySafety (17165)
    {
        android::sp<DccStubService> msvc = new DccStubService();
        msvc->addListener(listener, -1);
        const size_t b0 = listener->snapshot().size();
        std::vector<uint8_t> pwReq, swOn, swMcu, safRsp, goalStep;
        pbAppendUInt32(&pwReq, 1u, 1u, true);
        pbAppendUInt32(&swOn, 1u, 1u, true);
        pbAppendUInt32(&goalStep, 1u, 9500u, true);
        pbAppendBytes(&swMcu, 1u, goalStep);  // STEPGOAL_FIELD_NUMBER = 1
        pbAppendBytes(&swMcu, 18u, swOn);     // HR_FIELD_NUMBER = 18
        pbAppendBytes(&swMcu, 22u, swOn);     // ALLSPO_FIELD_NUMBER = 22
        pbAppendUInt32(&safRsp, 1u, 0u, true);
        if (!sendToSvc(msvc, kMcuMsgPasswordSyncReq, pwReq.data(), static_cast<int32_t>(pwReq.size())) ||
            !sendToSvc(msvc, kMcuMsgBmSwitchReq, nullptr, 0) ||
            !sendToSvc(msvc, kMcuMsgBmSwitchSuccessReq, nullptr, 0) ||
            !sendToSvc(msvc, kMcuMsgHealthSwitchSet, swMcu.data(), static_cast<int32_t>(swMcu.size())) ||
            !sendToSvc(msvc, kMcuMsgHealthAllSwReq, nullptr, 0) ||
            !sendToSvc(msvc, kMcuMsgSleepRestSettingsReq, nullptr, 0) ||
            !sendToSvc(msvc, kMcuMsgDailyOxygenStatsReq, nullptr, 0) ||
            !sendToSvc(msvc, kMcuMsgSafetyPrepareRsp, safRsp.data(), static_cast<int32_t>(safRsp.size()))) {
            return 1;
        }
        msvc->waitForPendingDispatches(500);
        auto ev = listener->snapshot();
        bool saw3348 = false, saw28162 = false, saw28164 = false, saw16130 = false;
        bool saw16134 = false, saw16138 = false, saw1544 = false;
        for (size_t i = b0; i < ev.size(); ++i) {
            uint64_t f1 = 99u;
            if (ev[i].msgType == kMcuMsgPasswordSyncResp &&
                pbFindVarintField(ev[i].bytes.data(), ev[i].bytes.size(), 1u, &f1) && f1 == 0u) saw3348 = true;
            if (ev[i].msgType == kMcuMsgBmSwitchResp &&
                pbFindVarintField(ev[i].bytes.data(), ev[i].bytes.size(), 1u, &f1) && f1 == 1u) saw28162 = true;
            if (ev[i].msgType == kMcuMsgBmSwitchSuccessResp) saw28164 = true;
            if (ev[i].msgType == kMcuMsgHealthSwitchAck) saw16130 = true;
            if (ev[i].msgType == kMcuMsgHealthAllSwResp) {
                std::vector<uint8_t> g1, hr5, spo25;
                uint64_t gVal = 0, hrEn = 0, spoEn = 0;
                if (pbFindBytesField(ev[i].bytes.data(), ev[i].bytes.size(), 1u, &g1) &&
                    pbFindVarintField(g1.data(), g1.size(), 1u, &gVal) && gVal == 9500u &&
                    pbFindBytesField(ev[i].bytes.data(), ev[i].bytes.size(), 5u, &hr5) &&
                    pbFindVarintField(hr5.data(), hr5.size(), 1u, &hrEn) && hrEn == 1u &&
                    pbFindBytesField(ev[i].bytes.data(), ev[i].bytes.size(), 25u, &spo25) &&
                    pbFindVarintField(spo25.data(), spo25.size(), 1u, &spoEn) && spoEn == 1u) {
                    saw16134 = true;
                }
            }
            if (ev[i].msgType == kMcuMsgSleepRestSettingsResp) saw16138 = true;
            if (ev[i].msgType == kMcuMsgDailyOxygenStatsResp) saw1544 = true;
        }
        if (!(saw3348 && saw28162 && saw28164 && saw16130 && saw16134 && saw16138 && saw1544)) {
            std::fprintf(stderr,
                         "[FAIL] X3 MCU misc self-test mismatch: 3348=%d 28162=%d 28164=%d 16130=%d 16134=%d 16138=%d 1544=%d\n",
                         saw3348, saw28162, saw28164, saw16130, saw16134, saw16138, saw1544);
            return 1;
        }
        msvc->removeListener(listener, "self-test misc cleanup");
    }

    // 22. Verify HealthState v2 persistence round-trip (SkinTemp baseline/records + OSA active state)
    {
        const std::string v2Path = "/tmp/oww251_health_v2_selftest.dat";
        unlink(v2Path.c_str());
        android::sp<DccStubService> s1 = new DccStubService();
        s1->enableHealthPersistence(v2Path);
        s1->onHardwareSensorSample(kSensorTypeSamsungSkinTemp, 34.60f, 3, 0u, false);
        if (!sendToSvc(s1, kMcuMsgOsaActiveQueryReq, nullptr, 0)) return 1;
        if (!s1->saveHealthStateNow()) {
            std::fprintf(stderr, "[FAIL] v2 saveHealthStateNow() failed\n");
            unlink(v2Path.c_str());
            return 1;
        }
        android::sp<DccStubService> s2 = new DccStubService();
        if (!s2->enableHealthPersistence(v2Path) ||
            !s2->isOsaActiveSnapshot() ||
            s2->getSkinTempRecordCountSnapshot() < 1u ||
            std::fabs(s2->getSkinTempBaselineSnapshot() - 34.60f) > 0.05f) {
            std::fprintf(stderr, "[FAIL] v2 health state reload mismatch (osa=%d tempRec=%zu base=%.2f)\n",
                         s2->isOsaActiveSnapshot() ? 1 : 0,
                         s2->getSkinTempRecordCountSnapshot(),
                         s2->getSkinTempBaselineSnapshot());
            unlink(v2Path.c_str());
            return 1;
        }
        unlink(v2Path.c_str());
    }

    // 23. Verify low-power opt-in defaults, hand-touch / passive-query non-triggering, off-wrist lift-wrist gating,
    //     and legacy v2->v3 persistence migration (forced-on v2 bgSwitchFlags reset to OFF, v3 opt-in preserved).
    {
        android::sp<DccStubService> psvc = new DccStubService();
        if (psvc->getOnWristStateSnapshot() != 0u ||
            psvc->getBgSwitchFlagsSnapshot() != 0u ||
            psvc->hasAnyPendingProbeSnapshot()) {
            std::fprintf(stderr, "[FAIL] power defaults mismatch (onWrist=%u bg=0x%x pending=%d)\n",
                         psvc->getOnWristStateSnapshot(), psvc->getBgSwitchFlagsSnapshot(),
                         psvc->hasAnyPendingProbeSnapshot() ? 1 : 0);
            return 1;
        }
        // Brief hand/wrist touch + passive stats queries must NOT wake any optical or skin-temp sensor!
        psvc->onHardwareSensorSample(kSensorTypeLowLatencyOffbody, 1.0f, 3, 0u, false);
        if (!sendToSvc(psvc, kMcuMsgHrStatsReq, nullptr, 0) ||
            !sendToSvc(psvc, kMcuMsgCombinedStatsReq, nullptr, 0) ||
            !sendToSvc(psvc, kMcuMsgTempDetailReq, nullptr, 0) ||
            !sendToSvc(psvc, kMcuMsgTempStatsReq, nullptr, 0) ||
            psvc->hasAnyPendingProbeSnapshot()) {
            std::fprintf(stderr, "[FAIL] brief hand-touch + passive queries unexpectedly armed sensor probes!\n");
            return 1;
        }
        // Confirmed OFF-WRIST must suppress wrist_tilt_gesture lift-to-wake.
        psvc->onHardwareSensorSample(kSensorTypeLowLatencyOffbody, 0.0f, 3, 0u, false);
        if (psvc->isLiftWristAllowedSnapshot()) {
            std::fprintf(stderr, "[FAIL] confirmed OFF-WRIST did not suppress lift-to-wake!\n");
            return 1;
        }
        // Simulate legacy v2 state file with bgSwitchFlags enabled: loading must migrate flags -> 0 while preserving SkinTemp!
        const std::string migPath = "/tmp/oww251_health_v2_to_v3_selftest.dat";
        unlink(migPath.c_str());
        psvc->enableHealthPersistence(migPath);
        psvc->onHardwareSensorSample(kSensorTypeSamsungSkinTemp, 34.40f, 3, 0u, false);
        std::vector<uint8_t> swHrOn, swMcu;
        pbAppendUInt32(&swHrOn, 1u, 1u, true);
        pbAppendBytes(&swMcu, 18u, swHrOn);  // Settings$HostSet HR_FIELD_NUMBER = 18
        if (!sendToSvc(psvc, kMcuMsgHealthSwitchSet, swMcu.data(), static_cast<int32_t>(swMcu.size())) ||
            psvc->getBgSwitchFlagsSnapshot() != 1u ||
            !psvc->saveHealthStateNow(2u)) {
            std::fprintf(stderr, "[FAIL] legacy v2 test file setup failed\n");
            unlink(migPath.c_str());
            return 1;
        }
        android::sp<DccStubService> migrated = new DccStubService();
        if (!migrated->enableHealthPersistence(migPath) ||
            migrated->getBgSwitchFlagsSnapshot() != 0u ||
            migrated->getSkinTempRecordCountSnapshot() < 1u) {
            std::fprintf(stderr, "[FAIL] legacy v2->v3 migration failed (bg=0x%x tempRec=%zu)\n",
                         migrated->getBgSwitchFlagsSnapshot(),
                         migrated->getSkinTempRecordCountSnapshot());
            unlink(migPath.c_str());
            return 1;
        }
        // Explicit opt-in saved as v4 MUST survive reboot!
        if (!sendToSvc(migrated, kMcuMsgHealthSwitchSet, swMcu.data(), static_cast<int32_t>(swMcu.size())) ||
            !migrated->saveHealthStateNow(4u)) {
            std::fprintf(stderr, "[FAIL] v4 explicit opt-in save failed\n");
            unlink(migPath.c_str());
            return 1;
        }
        android::sp<DccStubService> reloadedV4 = new DccStubService();
        if (!reloadedV4->enableHealthPersistence(migPath) ||
            reloadedV4->getBgSwitchFlagsSnapshot() != 1u) {
            std::fprintf(stderr, "[FAIL] v4 opt-in reload mismatch (bg=0x%x)\n",
                         reloadedV4->getBgSwitchFlagsSnapshot());
            unlink(migPath.c_str());
            return 1;
        }
        unlink(migPath.c_str());
    }

    // 24. Verify v0.4.4 strict on-demand lifecycle, non-extendable deadlines, 95s 60s-checkup window,
    //     off-wrist / display-off teardown, and DisplayOffWatcher in-place O_TRUNC detection.
    {
        const std::string guardFile = "/tmp/oww251_display_off_selftest";
        {
            std::ofstream ofs(guardFile, std::ios::out | std::ios::trunc);
            ofs << "0\n";
        }
        gDisplayOffGuardPathOverride.store(guardFile.c_str(), std::memory_order_release);

        android::sp<DccStubService> vsvc = new DccStubService();
        vsvc->addListener(listener, -1);
        vsvc->onHardwareSensorSample(kSensorTypeLowLatencyOffbody, 1.0f, 3, 0u, false);

        // Background periodic 2317 {1:1, 2:300} must be rejected without arming continuous HR
        std::vector<uint8_t> bgHrReq;
        pbAppendUInt32(&bgHrReq, 1u, 1u, true);
        pbAppendUInt32(&bgHrReq, 2u, 300u, true);
        if (!sendToSvc(vsvc, kMcuMsgHrSwitchReq, bgHrReq.data(), static_cast<int32_t>(bgHrReq.size())) ||
            vsvc->hasAnyActiveHardwareSensorWantedSnapshot()) {
            std::fprintf(stderr, "[FAIL] periodic background 2317 (interval=300) armed HR sensor!\n");
            gDisplayOffGuardPathOverride.store(nullptr, std::memory_order_release);
            unlink(guardFile.c_str());
            return 1;
        }
        // Foreground 2317 {1:1, 2:1} arms a non-extendable deadline
        const uint8_t fgHrStart[4] = {0x08, 0x01, 0x10, 0x01};
        if (!sendToSvc(vsvc, kMcuMsgHrSwitchReq, fgHrStart, sizeof(fgHrStart)) ||
            !vsvc->hasAnyActiveHardwareSensorWantedSnapshot()) {
            std::fprintf(stderr, "[FAIL] foreground 2317 failed to arm HR sensor\n");
            gDisplayOffGuardPathOverride.store(nullptr, std::memory_order_release);
            unlink(guardFile.c_str());
            return 1;
        }
        const int64_t dl1 = vsvc->getHrMeasureDeadlineSnapshot();
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        if (!sendToSvc(vsvc, kMcuMsgHrSwitchReq, fgHrStart, sizeof(fgHrStart)) ||
            vsvc->getHrMeasureDeadlineSnapshot() != dl1) {
            std::fprintf(stderr, "[FAIL] duplicate 2317 extended HR deadline!\n");
            gDisplayOffGuardPathOverride.store(nullptr, std::memory_order_release);
            unlink(guardFile.c_str());
            return 1;
        }
        // Confirmed Offbody -> 0 must immediately tear down active HR/SpO2/HRV/Assessment
        const uint8_t spo2On[4] = {0x08, 0x01, 0x10, 0x01};
        const uint8_t hrvOn[2] = {0x08, 0x01};
        (void)sendToSvc(vsvc, kMcuMsgSpo2MeasureReq, spo2On, sizeof(spo2On));
        (void)sendToSvc(vsvc, kMcuMsgHrvMeasureReq, hrvOn, sizeof(hrvOn));
        (void)sendToSvc(vsvc, kMcuMsgAssessmentPwvReq, hrvOn, sizeof(hrvOn));
        const int64_t assessRemMs = vsvc->getAssessmentDeadlineSnapshot() - monotonicMs();
        if (assessRemMs < 80000LL) {
            std::fprintf(stderr, "[FAIL] 60s Checkup assessment window too short (%lld ms < 80000 ms)\n",
                         static_cast<long long>(assessRemMs));
            gDisplayOffGuardPathOverride.store(nullptr, std::memory_order_release);
            unlink(guardFile.c_str());
            return 1;
        }
        vsvc->onHardwareSensorSample(kSensorTypeLowLatencyOffbody, 0.0f, 3, 0u, false);
        if (vsvc->hasAnyActiveHardwareSensorWantedSnapshot()) {
            std::fprintf(stderr, "[FAIL] confirmed Offbody->0 failed to tear down active foreground sensors!\n");
            gDisplayOffGuardPathOverride.store(nullptr, std::memory_order_release);
            unlink(guardFile.c_str());
            return 1;
        }
        // Display OFF ("1\n") teardown + rejection of incoming 2317/1547/1307
        vsvc->onHardwareSensorSample(kSensorTypeLowLatencyOffbody, 1.0f, 3, 0u, false);
        (void)sendToSvc(vsvc, kMcuMsgHrSwitchReq, fgHrStart, sizeof(fgHrStart));
        (void)sendToSvc(vsvc, kMcuMsgSpo2MeasureReq, spo2On, sizeof(spo2On));
        (void)sendToSvc(vsvc, kMcuMsgAssessmentPwvReq, hrvOn, sizeof(hrvOn));
        {
            std::ofstream ofs(guardFile, std::ios::out | std::ios::trunc);
            ofs << "1\n";
        }
        vsvc->abortActiveForegroundMeasurements("selftest_display_off", /*keepActiveSportHr=*/true, true);
        if (vsvc->hasAnyActiveHardwareSensorWantedSnapshot()) {
            std::fprintf(stderr, "[FAIL] display-off teardown left foreground sensors active!\n");
            gDisplayOffGuardPathOverride.store(nullptr, std::memory_order_release);
            unlink(guardFile.c_str());
            return 1;
        }
        (void)sendToSvc(vsvc, kMcuMsgHrSwitchReq, fgHrStart, sizeof(fgHrStart));
        (void)sendToSvc(vsvc, kMcuMsgSpo2MeasureReq, spo2On, sizeof(spo2On));
        (void)sendToSvc(vsvc, kMcuMsgHrvMeasureReq, hrvOn, sizeof(hrvOn));
        if (vsvc->hasAnyActiveHardwareSensorWantedSnapshot()) {
            std::fprintf(stderr, "[FAIL] screen-off guard allowed 2317/1547/1307 while screen OFF!\n");
            gDisplayOffGuardPathOverride.store(nullptr, std::memory_order_release);
            unlink(guardFile.c_str());
            return 1;
        }
        // DisplayOffWatcher catches in-place O_TRUNC ("1\n" -> "0\n") with direct file watch & zero dir watch
        DisplayOffWatcher watcher(guardFile.c_str());
        if (watcher.fd() < 0 || !watcher.hasFileWatch() || watcher.hasDirWatch()) {
            std::fprintf(stderr, "[FAIL] DisplayOffWatcher did not drop dir watch once file watch attached\n");
            gDisplayOffGuardPathOverride.store(nullptr, std::memory_order_release);
            unlink(guardFile.c_str());
            return 1;
        }
        (void)watcher.drainAndRefresh();
        {
            std::ofstream ofs(guardFile, std::ios::out | std::ios::trunc);
            ofs << "0\n";
        }
        struct pollfd wpfd{watcher.fd(), POLLIN, 0};
        if (poll(&wpfd, 1, 200) <= 0 || !(wpfd.revents & POLLIN) ||
            !watcher.drainAndRefresh() || isDisplayOffGuardActive()) {
            std::fprintf(stderr, "[FAIL] DisplayOffWatcher missed in-place O_TRUNC 1->0 wake!\n");
            gDisplayOffGuardPathOverride.store(nullptr, std::memory_order_release);
            unlink(guardFile.c_str());
            return 1;
        }
        vsvc->waitForPendingDispatches(500);
        vsvc->removeListener(listener, "self-test v044 cleanup");
        gDisplayOffGuardPathOverride.store(nullptr, std::memory_order_release);
        unlink(guardFile.c_str());
    }

    // 25. Verify v0.4.5 workout off-wrist pause/resume, abnormal client exit cleanup,
    //     unified optical AFE arbitration, daytime OSA boundary scheduling, and event-driven fgBusy.
    {
        android::sp<DccStubService> wsvc = new DccStubService();
        wsvc->addListener(listener, -1);
        wsvc->onHardwareSensorSample(kSensorTypeLowLatencyOffbody, 1.0f, 3, 0u, false);

        // 25a. Start workout -> HR wanted; take watch OFF-WRIST -> HR paused while workout stays alive;
        //      put watch back ON-WRIST -> HR auto-resumes!
        std::vector<uint8_t> beginReq;
        pbAppendUInt32(&beginReq, 2u, 1u /*running*/, true);
        pbAppendUInt64(&beginReq, 7u, 998877u, true);
        if (!sendToSvc(wsvc, kMcuMsgSportBeginReq, beginReq.data(), static_cast<int32_t>(beginReq.size())) ||
            !wsvc->isSportActiveSnapshot() || !wsvc->hasAnyActiveHardwareSensorWantedSnapshot()) {
            std::fprintf(stderr, "[FAIL] v045 workout begin failed to activate HR\n");
            return 1;
        }
        wsvc->onHardwareSensorSample(kSensorTypeLowLatencyOffbody, 0.0f, 3, 0u, false);
        if (!wsvc->isSportActiveSnapshot() || !wsvc->isSportOffWristPausedSnapshot() ||
            wsvc->hasAnyActiveHardwareSensorWantedSnapshot()) {
            std::fprintf(stderr, "[FAIL] v045 off-wrist during workout did not pause workout HR!\n");
            return 1;
        }
        wsvc->onHardwareSensorSample(kSensorTypeLowLatencyOffbody, 1.0f, 3, 0u, false);
        if (!wsvc->isSportActiveSnapshot() || wsvc->isSportOffWristPausedSnapshot() ||
            !wsvc->hasAnyActiveHardwareSensorWantedSnapshot()) {
            std::fprintf(stderr, "[FAIL] v045 on-wrist return did not auto-resume workout HR!\n");
            return 1;
        }

        // 25b. Dead owner PID ends workout immediately and releases HR hardware.
        wsvc->setSportOwnerPidForTest(12345);
        if (wsvc->reconcileSportLivenessForTest(monotonicMs(), 1 /*alive*/) || !wsvc->isSportActiveSnapshot()) {
            std::fprintf(stderr, "[FAIL] v045 live workout owner falsely terminated\n");
            return 1;
        }
        if (!wsvc->reconcileSportLivenessForTest(monotonicMs() + 20000LL, 0 /*dead*/) ||
            wsvc->isSportActiveSnapshot() || wsvc->hasAnyActiveHardwareSensorWantedSnapshot()) {
            std::fprintf(stderr, "[FAIL] v045 dead workout owner PID failed to stop workout HR!\n");
            return 1;
        }

        // 25c. Last MCU listener death (binderDied) also cleans up active workout session.
        if (!sendToSvc(wsvc, kMcuMsgSportBeginReq, beginReq.data(), static_cast<int32_t>(beginReq.size())) ||
            !wsvc->isSportActiveSnapshot()) {
            std::fprintf(stderr, "[FAIL] v045 workout restart failed\n");
            return 1;
        }
        wsvc->removeListener(listener, "binderDied");
        if (wsvc->isSportActiveSnapshot() || wsvc->hasAnyActiveHardwareSensorWantedSnapshot()) {
            std::fprintf(stderr, "[FAIL] v045 binderDied left zombie workout active!\n");
            return 1;
        }

        // 25d. Unified optical AFE arbitration: ECG > SpO2 > HRV/Stress > HR (never HR+HRV concurrent!).
        OpticalAfeInput a{};
        a.hrvMeasureActive = true;
        a.hrMeasureActive = true;
        a.sportActive = true;
        auto allocHrv = evaluateOpticalAfeAllocation(a);
        if (!allocHrv.wantHrv || allocHrv.wantHr || allocHrv.wantSpo2) {
            std::fprintf(stderr, "[FAIL] v045 HRV+HR optical contention not prevented!\n");
            return 1;
        }
        a.bridgeAfeEcgActive = true;
        auto allocEcg = evaluateOpticalAfeAllocation(a);
        if (allocEcg.wantHr || allocEcg.wantHrv || allocEcg.wantSpo2) {
            std::fprintf(stderr, "[FAIL] v045 ECG AFE lock violated by HR/HRV/SpO2!\n");
            return 1;
        }
        a.bridgeAfeEcgActive = false;
        a.hrvMeasureActive = false;
        a.hrMeasureActive = false;
        a.sportOffWristPaused = true;
        auto allocOffSport = evaluateOpticalAfeAllocation(a);
        if (allocOffSport.wantHr) {
            std::fprintf(stderr, "[FAIL] v045 off-wrist paused workout still wanted HR!\n");
            return 1;
        }

        // 25e. Cross-midnight / daytime sleep-window boundary math & OSA-only scheduling.
        struct tm tDay {};
        tDay.tm_year = 126; tDay.tm_mon = 5; tDay.tm_mday = 15; tDay.tm_hour = 14; tDay.tm_min = 0; tDay.tm_sec = 0; tDay.tm_isdst = -1;
        const time_t epochDay = mktime(&tDay);
        const int64_t to22 = msUntilNextSleepWindowBoundaryForTime(epochDay);
        if (to22 != 8LL * 3600LL * 1000LL) {
            std::fprintf(stderr, "[FAIL] v045 daytime 14:00->22:00 boundary wrong: %lld\n", static_cast<long long>(to22));
            return 1;
        }
        struct tm tLate {};
        tLate.tm_year = 126; tLate.tm_mon = 5; tLate.tm_mday = 15; tLate.tm_hour = 23; tLate.tm_min = 30; tLate.tm_sec = 0; tLate.tm_isdst = -1;
        const int64_t to08 = msUntilNextSleepWindowBoundaryForTime(mktime(&tLate));
        if (to08 != (8LL * 3600LL + 1800LL) * 1000LL) {
            std::fprintf(stderr, "[FAIL] v045 cross-midnight 23:30->08:00 boundary wrong: %lld\n", static_cast<long long>(to08));
            return 1;
        }
        BgSensorScheduleInput osaDay{};
        osaDay.bootStartMs = 1000;
        osaDay.nowMs = 500000;
        osaDay.hasOffbody = true;
        osaDay.onWristState = 1u;
        osaDay.onWristSinceMs = 100000;
        osaDay.bgOsaEnabled = true;
        osaDay.nightOrSleep = false;
        osaDay.sleepModeActive = false;
        osaDay.msUntilNightBoundary = to22;
        auto osaOut = evaluateBgSensorSchedule(osaDay);
        if (osaOut.startProbe != BgProbeKind::None || osaOut.nextWaitMs != to22) {
            std::fprintf(stderr, "[FAIL] v045 daytime OSA-only missed 22:00 boundary wait (got %lld)\n",
                         static_cast<long long>(osaOut.nextWaitMs));
            return 1;
        }
        // Daytime nap via real Sleep Mode immediately triggers OSA SpO2!
        osaDay.sleepModeActive = true;
        auto osaNap = evaluateBgSensorSchedule(osaDay);
        if (osaNap.startProbe != BgProbeKind::Spo2) {
            std::fprintf(stderr, "[FAIL] v045 real sleepModeActive did not start OSA probe!\n");
            return 1;
        }
        // fgBusy returns nextWaitMs == -1 (zero 5s spin).
        osaDay.fgBusy = true;
        auto osaBusy = evaluateBgSensorSchedule(osaDay);
        if (osaBusy.startProbe != BgProbeKind::None || osaBusy.nextWaitMs != -1) {
            std::fprintf(stderr, "[FAIL] v045 fgBusy spun instead of event-driven -1 (got %lld)\n",
                         static_cast<long long>(osaBusy.nextWaitMs));
            return 1;
        }
        wsvc->waitForPendingDispatches(500);
    }

    // 26. Verify v0.4.6 SemSensor disable failure retention + reconnect retry, specific workout-owner
    //     Binder death cleanup while other listeners remain alive, stale sessionId rejection,
    //     exact deadline poll timeout (no 1s spin), timerfd fallback, and CAP_WAKE_ALARM parsing.
    {
        // 26a. SemSensor disable failure MUST keep actual=true & pendingDisable=true until disable succeeds!
        SemOpticalControlSet ctrl{};
        ctrl.spo2.requested = true;
        ctrl.spo2.noteEnableResult(true);
        ctrl.spo2.requested = false;
        int disableCalls = 0;
        int reconnectCalls = 0;
        bool failDisable = true;
        auto disFn = [&](int32_t) -> bool {
            ++disableCalls;
            return !failDisable;
        };
        auto recFn = [&]() -> bool {
            ++reconnectCalls;
            failDisable = false;  // reconnect recovers ISemSensorServices
            return true;
        };
        // Attempt 1 at t=1000ms fails -> actual stays true, retry scheduled at +500ms
        if (ctrl.reconcilePendingDisables(1000, kSemTypeSpo2Manual, kSemTypeHrVariability, kSemTypeStress, disFn, recFn) ||
            !ctrl.spo2.actual || !ctrl.anyPendingDisable() || ctrl.nextDisableRetryWaitMs(1000) != 500LL ||
            reconnectCalls != 0) {
            std::fprintf(stderr, "[FAIL] v046 SemSensor disable failure falsely cleared actual or skipped backoff!\n");
            return 1;
        }
        // Attempt 2 at t=1500ms fails first -> triggers reconnect -> retries immediately -> succeeds!
        if (!ctrl.reconcilePendingDisables(1500, kSemTypeSpo2Manual, kSemTypeHrVariability, kSemTypeStress, disFn, recFn) ||
            ctrl.spo2.actual || ctrl.anyPendingDisable() || reconnectCalls != 1 || disableCalls != 3) {
            std::fprintf(stderr, "[FAIL] v046 SemSensor reconnect+retry failed (actual=%d rec=%d dis=%d)\n",
                         ctrl.spo2.actual ? 1 : 0, reconnectCalls, disableCalls);
            return 1;
        }

        // 26b. Workout owner Binder death stops workout EVEN WHEN system_server listener stays alive!
        android::sp<DccStubService> wsvc2 = new DccStubService();
        android::sp<FakeDataChangeListener> sysProxy = new FakeDataChangeListener();
        android::sp<FakeDataChangeListener> sportApp = new FakeDataChangeListener();
        wsvc2->addListener(sysProxy, -1, 1001);
        wsvc2->addListener(sportApp, kMcuMsgSportBeginReq, 2002);
        wsvc2->onHardwareSensorSample(kSensorTypeLowLatencyOffbody, 1.0f, 3, 0u, false);
        std::vector<uint8_t> beginReq;
        pbAppendUInt32(&beginReq, 2u, 1u, true);
        pbAppendUInt64(&beginReq, 7u, 555666u, true);
        if (!sendToSvc(wsvc2, kMcuMsgSportBeginReq, beginReq.data(), static_cast<int32_t>(beginReq.size())) ||
            !wsvc2->isSportActiveSnapshot()) {
            std::fprintf(stderr, "[FAIL] v046 workout begin with dual listeners failed\n");
            return 1;
        }
        // Stale sessionId stop MUST be ignored while active session 555666 stays running.
        std::vector<uint8_t> staleStop;
        pbAppendUInt32(&staleStop, 5u, 1u, true);
        pbAppendUInt64(&staleStop, 7u, 111222u, true);
        (void)sendToSvc(wsvc2, kMcuMsgSportStopReq, staleStop.data(), static_cast<int32_t>(staleStop.size()));
        if (!wsvc2->isSportActiveSnapshot()) {
            std::fprintf(stderr, "[FAIL] v046 stale sessionId erroneously stopped active workout!\n");
            return 1;
        }
        // Killing sportApp binder (while sysProxy remains registered!) MUST terminate workout immediately!
        wsvc2->removeListener(sportApp, "binderDied");
        if (wsvc2->isSportActiveSnapshot() || wsvc2->hasAnyActiveHardwareSensorWantedSnapshot()) {
            std::fprintf(stderr, "[FAIL] v046 sport owner binderDied left workout running while proxy listener alive!\n");
            return 1;
        }
        wsvc2->waitForPendingDispatches(500);

        // 26c. Exact deadline poll timeout avoids 1s spin during SpO2/HRV/Assessment + timerfd failure fallback.
        ActivePollDeadlineInput pi{};
        pi.nowMs = 10000;
        pi.hasWakeFd = true;
        pi.bgTimerArmed = true;
        pi.earliestActiveDeadlineMs = 55000;  // 45s SpO2 timeout
        if (computeNextSensorPollTimeoutMs(pi) != 45000) {
            std::fprintf(stderr, "[FAIL] v046 poll timeout spun instead of exact 45000ms deadline (got %d)\n",
                         computeNextSensorPollTimeoutMs(pi));
            return 1;
        }
        pi.earliestActiveDeadlineMs = 0;
        pi.bgTimerArmed = false;
        pi.nextBgWaitMs = 120000;
        if (computeNextSensorPollTimeoutMs(pi) != 120000) {
            std::fprintf(stderr, "[FAIL] v046 timerfd_settime failure fallback wrong (got %d)\n",
                         computeNextSensorPollTimeoutMs(pi));
            return 1;
        }
        pi.bgTimerArmed = true;
        if (computeNextSensorPollTimeoutMs(pi) != -1) {
            std::fprintf(stderr, "[FAIL] v046 idle poll timeout not -1 (got %d)\n",
                         computeNextSensorPollTimeoutMs(pi));
            return 1;
        }

        // 26d. CAP_WAKE_ALARM (bit 35) parser verification.
        uint64_t mask = 0;
        if (!parseCapWakeAlarmFromProcStatus("CapEff:\t0000000800000000\n", &mask) || mask != (1ULL << 35u) ||
            parseCapWakeAlarmFromProcStatus("CapEff:\t00000007ffffffff\n", &mask)) {
            std::fprintf(stderr, "[FAIL] v046 CAP_WAKE_ALARM status parser failed\n");
            return 1;
        }
    }

    // 27. Verify v0.4.7 bidirectional AFE ACK (BUSY while optical actual=ON, OK once OFF)
    //     and priority MCU dispatch queue preserving critical control messages over telemetry.
    {
        uint8_t reqPkt[10] = {'G', 'W', 'E', 'V', kDccEventTypeAfeEcgActive, 1u, 0x34u, 0x12u, 0x00u, 0x00u};
        uint8_t evType = 0u, evVal = 0u;
        uint32_t evSeq = 0u;
        bool hasSeq = false;
        if (!parseDccEventPacket(reqPkt, sizeof(reqPkt), &evType, &evVal, nullptr, nullptr, &evSeq, &hasSeq) ||
            evType != kDccEventTypeAfeEcgActive || evVal != 1u || !hasSeq || evSeq != 0x1234u) {
            std::fprintf(stderr, "[FAIL] v047 sequenced GWEV parser failed\n");
            return 1;
        }
        uint8_t ackPkt[10] = {};
        buildDccEventAckPacket(kDccEventTypeAfeEcgActive, kDccAfeAckBusy, 0x1234u, ackPkt);
        if (std::memcmp(ackPkt, kDccEventAckMagic, 4u) != 0 ||
            ackPkt[4] != kDccEventTypeAfeEcgActive || ackPkt[5] != kDccAfeAckBusy ||
            ackPkt[6] != 0x34u || ackPkt[7] != 0x12u) {
            std::fprintf(stderr, "[FAIL] v047 GWAK packet builder failed\n");
            return 1;
        }
        android::sp<DccStubService> asvc = new DccStubService();
        asvc->setOpticalHwStateForTest(/*loopRunning=*/false, /*opticalActualOn=*/true);
        if (asvc->onAfeEcgActiveEvent(true) != kDccAfeAckBusy) {
            std::fprintf(stderr, "[FAIL] v047 AFE ON did not return BUSY when opticalActualOn=1!\n");
            return 1;
        }
        asvc->setOpticalHwStateForTest(/*loopRunning=*/false, /*opticalActualOn=*/false);
        if (asvc->onAfeEcgActiveEvent(true) != kDccAfeAckBusy) {
            std::fprintf(stderr, "[FAIL] granted ECG while the optical worker was offline\n");
            return 1;
        }
        asvc->setOpticalHwStateForTest(/*loopRunning=*/true, /*opticalActualOn=*/false);
        if (asvc->onAfeEcgActiveEvent(true) != kDccAfeAckOk ||
            asvc->onAfeEcgActiveEvent(false) != kDccAfeAckOk) {
            std::fprintf(stderr, "[FAIL] v047 AFE ON/OFF did not return OK once optical confirmed OFF!\n");
            return 1;
        }

        // Priority MCU dispatch queue: telemetry coalesces and yields before critical control messages.
        std::deque<PendingDispatch> q;
        PendingDispatch crit1{10, 1u, kMcuMsgSportStopReq, kMcuMsgSportStopResp, {1}};
        PendingDispatch tel1{20, 2u, kMcuMsgHrSwitchReq, kMcuMsgHrRealtimeResp, {2}};
        PendingDispatch crit2{30, 3u, kMcuMsgSpo2MeasureReq, kMcuMsgSpo2MeasureResp, {3}};
        PendingDispatch tel2{40, 4u, kMcuMsgSportBeginReq, kMcuMsgSportSensorData, {4}};
        (void)enqueueMcuDispatchWithPriority(&q, 4u, crit1);
        (void)enqueueMcuDispatchWithPriority(&q, 4u, tel1);
        (void)enqueueMcuDispatchWithPriority(&q, 4u, crit2);
        (void)enqueueMcuDispatchWithPriority(&q, 4u, tel2);
        PendingDispatch crit3{50, 5u, kMcuMsgAssessmentPwvReq, kMcuMsgEcgLeadOnResp, {5}};
        const auto rEvictTel = enqueueMcuDispatchWithPriority(&q, 4u, crit3);
        if (!rEvictTel.accepted || !rEvictTel.evictedTelemetry || rEvictTel.evictedCritical ||
            rEvictTel.droppedRespMsgId != kMcuMsgHrRealtimeResp) {
            std::fprintf(stderr, "[FAIL] v047 MCU queue did not evict telemetry before critical control!\n");
            return 1;
        }
        // Fill remaining slot with critical control so queue is 100% critical; incoming telemetry must NOT evict critical!
        PendingDispatch crit4{60, 6u, kMcuMsgHrvMeasureCloseReq, kMcuMsgHrvMeasureStopResp, {6}};
        (void)enqueueMcuDispatchWithPriority(&q, 4u, crit4);
        PendingDispatch crit5{70, 7u, kMcuMsgHealthSwitchSet, kMcuMsgHealthSwitchAck, {7}};
        (void)enqueueMcuDispatchWithPriority(&q, 4u, crit5);
        PendingDispatch telDrop{80, 8u, kMcuMsgHrSwitchReq, kMcuMsgHrRealtimeResp, {8}};
        const auto rDropTel = enqueueMcuDispatchWithPriority(&q, 4u, telDrop);
        if (rDropTel.accepted || rDropTel.evictedCritical) {
            std::fprintf(stderr, "[FAIL] v047 incoming telemetry evicted a critical MCU control message!\n");
            return 1;
        }
    }

    // 26. Verify Phase 5 & Phase 6 (v049OafSyncPermAndLink):
    //     (a) OAF_LINK(4) on Android RFCOMM updates isOafLinkConnected/isOafLinkRfcomm WITHOUT
    //         setting isAncsConnected() or broadcasting fake iOS 7216.
    //     (b) 1115 -> DM cmd 142; GWOR (DM, 106, permProto) persists to disk & emits 1113;
    //         fresh instance receiving 1114 replays persisted permProto via 1113.
    //     (c) GWOR (HEALTH, cid 10/12/53/85/123/198/199/218/229 & empty 47/61/83/121/219)
    //         delivers real encoded GWDM responses over the OAF bridge socket.
    //     (d) mOafTxRetryQueue buffers failed sends when bridge socket is offline and flushes
    //         cleanly when onOafLinkStateEvent(true) fires after socket comes online.
    {
        android::sp<DccStubService> s5 = new DccStubService();
        s5->addListener(listener, -1);

        // (a) Android RFCOMM OAF_LINK must NOT fabricate ANCS=1 or emit 7216!
        const size_t beforeOaf = listener->snapshot().size();
        s5->onOafLinkStateEvent(true, "", "AA:BB:CC:DD:EE:FF", /*isRfcomm=*/true, /*syncSettings=*/false);
        s5->waitForPendingDispatches(200);
        auto evOaf = listener->snapshot();
        bool sawFake7216 = false;
        for (size_t i = beforeOaf; i < evOaf.size(); ++i) {
            if (evOaf[i].msgType == 7216) sawFake7216 = true;
        }
        if (!s5->isOafLinkConnected() || !s5->isOafLinkRfcomm() ||
            s5->isAncsConnected() || s5->hasSeenAncsEvent() || sawFake7216) {
            std::fprintf(stderr, "[FAIL] v049 OAF_LINK contaminated ANCS state or emitted fake 7216!\n");
            return 1;
        }

        // (b) 1115 -> DM cmd 142 + GWOR (DM, 106) persist & 1113 notify + 1114 reboot replay
        uint8_t dmPermCmd = 0u;
        if (!mapMcuMsgToOafDmCmd(kMcuMsgSysPermissionRefresh, 0u, &dmPermCmd) || dmPermCmd != 142u) {
            std::fprintf(stderr, "[FAIL] v049 1115 did not map to DM cmd 142!\n");
            return 1;
        }
        const std::string permTmp = "/tmp/oww251_v049_perm_" + std::to_string(::getpid()) + ".pb";
        (void)::unlink(permTmp.c_str());
        s5->setSysPermissionPathForTest(permTmp);
        const std::vector<uint8_t> samplePerm = {0x08u, 0x01u, 0x10u, 0x01u, 0x18u, 0x01u};
        const auto gworPerm = buildOafInboundRequestPacket(106u, kOafBridgeChanDm,
                                                           samplePerm.data(), samplePerm.size());
        uint8_t decCmd = 0u, decChan = 0u;
        const uint8_t* decPtr = nullptr;
        size_t decLen = 0u;
        if (!parseOafInboundRequestPacket(gworPerm.data(), gworPerm.size(),
                                          &decCmd, &decChan, &decPtr, &decLen) ||
            decCmd != 106u || decChan != kOafBridgeChanDm || decLen != samplePerm.size()) {
            (void)::unlink(permTmp.c_str());
            std::fprintf(stderr, "[FAIL] v049 GWOR build/parse round-trip failed!\n");
            return 1;
        }
        const size_t beforePerm = listener->snapshot().size();
        s5->handleInboundOafRequest(decChan, decCmd, decPtr, decLen);
        s5->waitForPendingDispatches(500);
        auto evPerm = listener->snapshot();
        bool saw1113 = false;
        for (size_t i = beforePerm; i < evPerm.size(); ++i) {
            if (evPerm[i].msgType == kMcuMsgSysPermissionNotify && evPerm[i].bytes == samplePerm) {
                saw1113 = true;
            }
        }
        if (!saw1113) {
            (void)::unlink(permTmp.c_str());
            std::fprintf(stderr, "[FAIL] v049 GWOR DM cmd 106 did not emit 1113 permission notify!\n");
            return 1;
        }
        // Reload persisted permission in a fresh DccStubService and verify 1114 -> 1113 replay
        android::sp<DccStubService> s5Reload = new DccStubService();
        s5Reload->setSysPermissionPathForTest(permTmp);
        s5Reload->addListener(listener, -1);
        const size_t beforeReplay = listener->snapshot().size();
        if (!sendToSvc(s5Reload, kMcuMsgSysPermissionQuery, nullptr, 0)) {
            (void)::unlink(permTmp.c_str());
            return 1;
        }
        s5Reload->waitForPendingDispatches(500);
        auto evReplay = listener->snapshot();
        bool sawReplay1113 = false;
        for (size_t i = beforeReplay; i < evReplay.size(); ++i) {
            if (evReplay[i].msgType == kMcuMsgSysPermissionNotify && evReplay[i].bytes == samplePerm) {
                sawReplay1113 = true;
            }
        }
        (void)::unlink(permTmp.c_str());
        if (!sawReplay1113) {
            std::fprintf(stderr, "[FAIL] v049 1114 query did not replay persisted permission via 1113!\n");
            return 1;
        }

        // (c) + (d) Real GWOR health sync round-trip & mOafTxRetryQueue over abstract Unix DGRAM socket
        const std::string testSock = "gw_v049_oaf_test_" + std::to_string(::getpid());
        s5->setOafBridgeSockOverrideForTest(testSock);

        // First test retry queue while socket is NOT yet bound
        const uint8_t queuedBody[] = {0x08u, 0x2Au};
        if (s5->forwardDmPayloadToOafBridgeWithRetry(7941, 135u, queuedBody, sizeof(queuedBody),
                                                     kOafBridgeChanHealth) >= 0 ||
            s5->oafTxRetryQueueSize() != 1u) {
            std::fprintf(stderr, "[FAIL] v049 mOafTxRetryQueue did not enqueue failed send!\n");
            return 1;
        }

        // Bind receiver socket and trigger onOafLinkStateEvent(true) -> must flush queued frame!
        int rxFd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (rxFd < 0) return 1;
        sockaddr_un raddr{};
        raddr.sun_family = AF_UNIX;
        raddr.sun_path[0] = '\0';
        std::memcpy(raddr.sun_path + 1, testSock.data(), testSock.size());
        const socklen_t raddrLen = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + testSock.size());
        if (bind(rxFd, reinterpret_cast<const sockaddr*>(&raddr), raddrLen) != 0) {
            close(rxFd);
            return 1;
        }
        struct timeval rtv{1, 0};
        (void)setsockopt(rxFd, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));

        s5->onOafLinkStateEvent(true, "", "AA:BB:CC:DD:EE:FF", true, false);
        uint8_t rxPkt[2048];
        ssize_t rn = recv(rxFd, rxPkt, sizeof(rxPkt), 0);
        if (s5->oafTxRetryQueueSize() != 0u || rn != 10 ||
            std::memcmp(rxPkt, kOafDmBridgeMagic, 4u) != 0 ||
            rxPkt[4] != 135u || rxPkt[5] != kOafBridgeChanHealth ||
            rxPkt[8] != 0x08u || rxPkt[9] != 0x2Au) {
            close(rxFd);
            std::fprintf(stderr, "[FAIL] v049 mOafTxRetryQueue failed to flush on OAF_LINK reconnect!\n");
            return 1;
        }

        // Populate real steps, HR, SpO2, HRV, and SkinTemp into s5
        s5->onHardwareSensorSample(kSensorTypeLowLatencyOffbody, 1.0f, 3, 0u, false);
        s5->onHardwareSensorSample(kSensorTypeStepCounter, 0.0f, 3, 1000u, false);
        s5->onHardwareSensorSample(kSensorTypeStepCounter, 0.0f, 3, 2500u, false);
        s5->onHardwareSensorSample(kSensorTypeHeartRate, 72.0f, 3, 0u, false);
        const uint8_t spo2On[] = {0x08u, 0x01u, 0x10u, 0x01u};
        (void)sendToSvc(s5, kMcuMsgSpo2MeasureReq, spo2On, sizeof(spo2On));
        uint8_t samSp[28] = {0};
        samSp[4] = 0u; samSp[5] = 0u; samSp[25] = 2u; samSp[26] = 97u; samSp[27] = 72u;
        s5->onSemSensorData(kSemTypeSpo2Manual, samSp, sizeof(samSp), 5000LL);
        float packedTemp[16] = {};
        packedTemp[0] = 1.0f; packedTemp[1] = 0.0f; packedTemp[2] = 26.0f; packedTemp[3] = 34.3f;
        s5->onHardwareSkinTempEvent(packedTemp, false);
        const uint8_t hrvOn[] = {0x08u, 0x01u};
        (void)sendToSvc(s5, kMcuMsgHrvMeasureReq, hrvOn, sizeof(hrvOn));
        uint8_t samHrv[61] = {0};
        uint32_t hCnt = 2u; float sdnn = 50.0f, rmssd = 40.0f, pnn50 = 20.0f;
        std::memcpy(samHrv + 1, &hCnt, 4u);
        std::memcpy(samHrv + 5 + 28 + 16, &sdnn, 4u);
        std::memcpy(samHrv + 5 + 28 + 20, &rmssd, 4u);
        std::memcpy(samHrv + 5 + 28 + 24, &pnn50, 4u);
        s5->onSemSensorData(kSemTypeHrVariability, samHrv, sizeof(samHrv), 6000LL);
        s5->waitForPendingDispatches(500);

        const uint8_t checkCids[] = {10u, 12u, 53u, 85u, 123u, 198u, 199u, 218u, 229u, 47u, 61u, 83u, 121u, 219u};
        for (uint8_t cid : checkCids) {
            const uint8_t reqEmpty[] = {0x08u, 0x00u};
            s5->handleInboundOafRequest(kOafBridgeChanHealth, cid, reqEmpty, sizeof(reqEmpty));
            rn = recv(rxFd, rxPkt, sizeof(rxPkt), 0);
            if (rn < 8 || std::memcmp(rxPkt, kOafDmBridgeMagic, 4u) != 0 ||
                rxPkt[4] != cid || rxPkt[5] != kOafBridgeChanHealth) {
                close(rxFd);
                std::fprintf(stderr, "[FAIL] v049 GWOR health cid=%u missing/malformed GWDM reply (rn=%zd)!\n",
                             static_cast<unsigned>(cid), rn);
                return 1;
            }
            const size_t plLen = (static_cast<size_t>(rxPkt[6]) << 8u) | static_cast<size_t>(rxPkt[7]);
            if (static_cast<size_t>(rn) != 8u + plLen || plLen < 2u) {
                close(rxFd);
                std::fprintf(stderr, "[FAIL] v049 GWOR health cid=%u bad payload len=%zu!\n",
                             static_cast<unsigned>(cid), plLen);
                return 1;
            }
            // Non-empty data CIDs must carry actual records/timestamps (> 2 bytes)
            if ((cid == 12u || cid == 53u || cid == 85u || cid == 123u ||
                 cid == 198u || cid == 199u || cid == 218u || cid == 229u) && plLen <= 2u) {
                close(rxFd);
                std::fprintf(stderr, "[FAIL] v049 GWOR health cid=%u unexpectedly empty (len=%zu)!\n",
                             static_cast<unsigned>(cid), plLen);
                return 1;
            }
            // P0-4: cid 53 must report real restingHr(f3) and NEVER fabricate walkHr(f2) or sleepHr(f4)
            if (cid == 53u) {
                std::vector<uint8_t> hrRec;
                uint64_t fWalk = 999u, fRest = 0u, fSleep = 999u;
                if (!pbFindBytesField(rxPkt + 8u, plLen, 4u, &hrRec) ||
                    !pbFindVarintField(hrRec.data(), hrRec.size(), 3u, &fRest) || fRest == 0u ||
                    (pbFindVarintField(hrRec.data(), hrRec.size(), 2u, &fWalk) && fWalk != 0u) ||
                    (pbFindVarintField(hrRec.data(), hrRec.size(), 4u, &fSleep) && fSleep != 0u)) {
                    close(rxFd);
                    std::fprintf(stderr, "[FAIL] v049 cid 53 fabricated walkHr/sleepHr or missing restingHr!\n");
                    return 1;
                }
            }
        }

        // (e) P0-3 + P0-4: Mid-day incremental sync (reqStart = dayStart + 36000) must still return
        //     today's daily summary for cid 53, cid 218, MCU 2329->2330, and MCU 1835->1836,
        //     while tomorrow's reqStart (dayStart + 86400) must return empty!
        const uint32_t todayStart = localDayStartSec();
        std::vector<uint8_t> midDayReq, tomorrowReq;
        pbAppendUInt32(&midDayReq, 1u, todayStart + 36000u, true);
        pbAppendUInt32(&tomorrowReq, 1u, todayStart + 86400u, true);
        for (uint8_t cid : std::vector<uint8_t>{53u, 218u}) {
            s5->handleInboundOafRequest(kOafBridgeChanHealth, cid, midDayReq.data(), midDayReq.size());
            rn = recv(rxFd, rxPkt, sizeof(rxPkt), 0);
            const size_t plLen = (rn >= 8) ? ((static_cast<size_t>(rxPkt[6]) << 8u) | rxPkt[7]) : 0u;
            if (rn < 8 || plLen <= 2u) {
                close(rxFd);
                std::fprintf(stderr, "[FAIL] v049 mid-day incremental sync cid=%u returned empty!\n",
                             static_cast<unsigned>(cid));
                return 1;
            }
            s5->handleInboundOafRequest(kOafBridgeChanHealth, cid, tomorrowReq.data(), tomorrowReq.size());
            rn = recv(rxFd, rxPkt, sizeof(rxPkt), 0);
            const size_t tomLen = (rn >= 8) ? ((static_cast<size_t>(rxPkt[6]) << 8u) | rxPkt[7]) : 99u;
            if (rn < 8 || tomLen > 2u) {
                close(rxFd);
                std::fprintf(stderr, "[FAIL] v049 tomorrow sync cid=%u leaked today's bucket (len=%zu)!\n",
                             static_cast<unsigned>(cid), tomLen);
                return 1;
            }
        }
        close(rxFd);

        const size_t bInc = listener->snapshot().size();
        if (!sendToSvc(s5, 2329, midDayReq.data(), static_cast<int32_t>(midDayReq.size())) ||
            !sendToSvc(s5, 1835, midDayReq.data(), static_cast<int32_t>(midDayReq.size()))) {
            return 1;
        }
        s5->waitForPendingDispatches(500);
        auto evInc = listener->snapshot();
        bool saw2330Ok = false, saw1836Ok = false;
        for (size_t i = bInc; i < evInc.size(); ++i) {
            if (evInc[i].msgType == 2330) {
                std::vector<uint8_t> hrRec;
                uint64_t fWalk = 999u, fRest = 0u, fSleep = 999u;
                if (pbFindBytesField(evInc[i].bytes.data(), evInc[i].bytes.size(), 4u, &hrRec) &&
                    pbFindVarintField(hrRec.data(), hrRec.size(), 3u, &fRest) && fRest > 0u &&
                    (!pbFindVarintField(hrRec.data(), hrRec.size(), 2u, &fWalk) || fWalk == 0u) &&
                    (!pbFindVarintField(hrRec.data(), hrRec.size(), 4u, &fSleep) || fSleep == 0u)) {
                    saw2330Ok = true;
                }
            } else if (evInc[i].msgType == 1836) {
                std::vector<uint8_t> actRec;
                if (pbFindBytesField(evInc[i].bytes.data(), evInc[i].bytes.size(), 4u, &actRec)) {
                    saw1836Ok = true;
                }
            }
        }
        if (!saw2330Ok || !saw1836Ok) {
            std::fprintf(stderr, "[FAIL] v049 mid-day MCU 2329/1835 failed (2330=%d 1836=%d)!\n",
                         saw2330Ok ? 1 : 0, saw1836Ok ? 1 : 0);
            return 1;
        }

        // (f) P1-11: Workout pause/resume must keep accumulated minutes/calories visible while paused
        //     and exclude paused time from mDailyWorkoutSec on stop!
        android::sp<DccStubService> wsvc = new DccStubService();
        wsvc->onHardwareSensorSample(kSensorTypeLowLatencyOffbody, 1.0f, 3, 0u, false);
        std::vector<uint8_t> spBegin, spPause, spResume, spStop;
        pbAppendUInt32(&spBegin, 2u, 1u, true);
        pbAppendUInt64(&spBegin, 7u, 9001u, true);
        pbAppendUInt32(&spPause, 1u, 1u, true);
        pbAppendUInt64(&spPause, 7u, 9001u, true);
        pbAppendUInt32(&spResume, 1u, 2u, true);
        pbAppendUInt64(&spResume, 7u, 9001u, true);
        pbAppendUInt32(&spStop, 5u, 1u, true);
        pbAppendUInt64(&spStop, 7u, 9001u, true);
        if (!sendToSvc(wsvc, kMcuMsgSportBeginReq, spBegin.data(), static_cast<int32_t>(spBegin.size()))) return 1;
        wsvc->shiftSportStartForTest(600000LL /*10 min active*/, 60.0);
        if (!sendToSvc(wsvc, kMcuMsgSportControlReq, spPause.data(), static_cast<int32_t>(spPause.size()))) return 1;
        // While paused, Four Rings must NOT dip to 0!
        const FourRingsSummary frPaused = wsvc->getFourRingsSummaryForTest();
        if (frPaused.exerciseMin < 10u || frPaused.activeCalories < 60u) {
            std::fprintf(stderr, "[FAIL] v049 paused workout dipped Four Rings (min=%u cal=%u)!\n",
                         frPaused.exerciseMin, frPaused.activeCalories);
            return 1;
        }
        if (!sendToSvc(wsvc, kMcuMsgSportControlReq, spResume.data(), static_cast<int32_t>(spResume.size()))) return 1;
        wsvc->shiftSportStartForTest(300000LL /*+5 min active*/, 30.0);
        if (!sendToSvc(wsvc, kMcuMsgSportStopReq, spStop.data(), static_cast<int32_t>(spStop.size()))) return 1;
        const uint32_t totalSec = wsvc->getDailyWorkoutSecSnapshot();
        if (totalSec < 899u || totalSec > 910u) {
            std::fprintf(stderr, "[FAIL] v049 workout pause/resume accumulated bad duration (%u s, expected ~900s)!\n",
                         totalSec);
            return 1;
        }
    }

    std::printf("[PASS] oww251 dccservice_stub self-test: KSC(389/391), ANCS(7215/7216 3-field+MAC-preserve), GuideUnlock, WatchfaceIdle, OAF(DM 1095+health 7941/9907 16KB+sports+oobe), DetailFetchers(17/17), Sleep/DND(3329->3383/3407)+LiftWrist372Gate, SensorHubBridge(Offbody 405/407, Wrist 410/412, HR 2317/2318, SpO2 1547/1548+AFE4510S-Defer, HRV/Stress 1307..1318, ECGLead 3386, Baro/Alt 15105..15109, Steps 1795/1796, SkinTemp 15875..15881, OSA 17665..17672+2563/2564, HealthSwitch 16129/16130, PasswordSync 3347/3348, BmSwitch 28161..28164, Safety 17165, CombinedStats 7943/7944), Sports+AICoach(2153..2262+341), RebootHealthPersistV3+LowPowerOptIn+v044Teardown+v045AnomalyLifecycle+v046HwStateSafety+v047AfeAckAndMcuQueue+v049OafSyncPermAndLink OK\n");
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--self-test") == 0) {
        return runSelfTest();
    }

    ALOGI("Starting OWW251 deamonserver/dccservice with KSC + 3-field ANCS + OOBE watchdog + WatchfaceIdleMonitor + 17 DetailFetchers + multi-channel OAF + SM-L705F SensorHubBridge + Sports/AI Coach + Reboot Health Persistence");
    android::sp<android::ProcessState> proc(android::ProcessState::self());
    android::sp<android::IServiceManager> sm = android::defaultServiceManager();
    if (!sm) {
        ALOGE("defaultServiceManager() returned null");
        return 1;
    }

    android::sp<DccStubService> svc = new DccStubService();
    (void)svc->enableHealthPersistence(kDefaultHealthStatePath);
    svc->enableRuntimeHelpers(true);
    android::status_t st = sm->addService(android::String16("deamonserver"), svc);
    if (st != android::OK) {
        ALOGE("addService(deamonserver) failed: %d", st);
        return 1;
    }
    ALOGI("Registered binder service 'deamonserver' (%s)", kDeamonServiceDesc);

    android::status_t st2 = sm->addService(android::String16("dccservice"), svc);
    if (st2 != android::OK) {
        ALOGW("addService(dccservice) alias failed: %d (non-fatal)", st2);
    } else {
        ALOGI("Registered compatibility alias 'dccservice'");
    }

    svc->startEventListener();
    svc->startOobeCompletionWatchdog();
    svc->startWatchfaceIdleMonitor();
    svc->startSensorHubBridge();

    proc->startThreadPool();
    android::IPCThreadState::self()->joinThreadPool();
    return 0;
}
