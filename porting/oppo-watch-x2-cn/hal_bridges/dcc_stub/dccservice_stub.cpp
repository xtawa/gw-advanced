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
 * This lightweight stub registers `"deamonserver"` (and `"dccservice"` alias)
 * cleanly without touching /dev/dcc_data*, unblocking SystemServer in 0 ms on
 * Samsung Exynos W1000 (SM-L705F, which has no BES2700/2800 MCU).
 */

#define LOG_TAG "oww251-dcc-stub"

#include <binder/Binder.h>
#include <binder/IPCThreadState.h>
#include <binder/IServiceManager.h>
#include <binder/Parcel.h>
#include <binder/ProcessState.h>
#include <log/log.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utils/String16.h>

#include <cstdio>
#include <cstring>
#include <mutex>

namespace {

static const char* const kDeamonServiceDesc = "com.oppo.sensorhub.service.IDeamonService";
static const char* const kDataEventConnDesc = "com.oppo.sensorhub.service.IDataEventConnection";

class DataEventConnectionStub final : public android::BBinder {
public:
    android::status_t onTransact(uint32_t code,
                                 const android::Parcel& data,
                                 android::Parcel* reply,
                                 uint32_t flags) override {
        (void)data;
        (void)flags;
        if (code == INTERFACE_TRANSACTION) {
            if (reply) reply->writeString16(android::String16(kDataEventConnDesc));
            return android::NO_ERROR;
        }
        switch (code) {
            case 1: /* addRemoveMsgType(int, int) -> int */
            case 3: /* registDataChangedListener(cb) -> int */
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
            default:
                if (reply) {
                    reply->writeNoException();
                    reply->writeInt32(0);
                }
                return android::NO_ERROR;
        }
    }
};

class DccStubService final : public android::BBinder {
public:
    android::status_t onTransact(uint32_t code,
                                 const android::Parcel& data,
                                 android::Parcel* reply,
                                 uint32_t flags) override {
        (void)data;
        (void)flags;
        if (code == INTERFACE_TRANSACTION) {
            if (reply) reply->writeString16(android::String16(kDeamonServiceDesc));
            return android::NO_ERROR;
        }
        switch (code) {
            case 1: /* sendInfo(int, OppoDeamonData) -> int */
            case 2: /* registerCallback(int, IDataChangedListener) -> int */
            case 3: /* unregisterCallback(int, IDataChangedListener) -> int */
                if (reply) {
                    reply->writeNoException();
                    reply->writeInt32(0);
                }
                return android::NO_ERROR;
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
                if (reply) {
                    android::sp<DataEventConnectionStub> conn = new DataEventConnectionStub();
                    reply->writeNoException();
                    reply->writeStrongBinder(conn);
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
    std::mutex mRingLock;
    int mPeerRing[16] = {
        -1, -1, -1, -1, -1, -1, -1, -1,
        -1, -1, -1, -1, -1, -1, -1, -1,
    };
    unsigned mPeerIdx = 0;
};

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--self-test") == 0) {
        android::sp<DccStubService> svc = new DccStubService();
        android::sp<DataEventConnectionStub> conn = new DataEventConnectionStub();
        std::printf("[PASS] oww251 deamonserver/dccservice stub instantiated (svc=%p, conn=%p, iface=%s)\n",
                    svc.get(), conn.get(), kDeamonServiceDesc);
        return 0;
    }

    ALOGI("Starting OWW251 deamonserver/dccservice binder stub (no BES MCU on SM-L705F)");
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

    proc->startThreadPool();
    android::IPCThreadState::self()->joinThreadPool();
    return 0;
}
