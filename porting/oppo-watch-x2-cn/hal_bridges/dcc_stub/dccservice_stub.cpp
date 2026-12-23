/*
 * No-op Binder Stub for OPPO `dccservice` (Dual-Chip BES MCU daemon).
 *
 * OWW251's stock /system/etc/init/dccservice.rc runs `/system/bin/dccservice`
 * with `onrestart restart zygote` (opening nonexistent `/dev/dcc_data`), while
 * services.jar polls "Checking DccService Ready ..." during boot.
 *
 * This lightweight stub registers `"dccservice"` with Android servicemanager
 * cleanly without touching /dev/dcc_data and without restarting zygote, unblocking
 * SystemServer in 0 ms on Exynos W1000 (which has no BES2700/2800 MCU).
 */

#define LOG_TAG "oww251-dcc-stub"

#include <binder/Binder.h>
#include <binder/IPCThreadState.h>
#include <binder/IServiceManager.h>
#include <binder/Parcel.h>
#include <binder/ProcessState.h>
#include <log/log.h>
#include <utils/String16.h>

#include <cstdio>
#include <cstring>

namespace {

class DccStubService : public android::BBinder {
public:
    android::status_t onTransact(uint32_t code,
                                 const android::Parcel& data,
                                 android::Parcel* reply,
                                 uint32_t flags) override {
        (void)data;
        (void)flags;
        if (code == INTERFACE_TRANSACTION) {
            reply->writeString16(android::String16("android.os.IDccService"));
            return android::NO_ERROR;
        }
        /* Return clean empty success (0 exception code + 0 int32) for stubbed MCU queries */
        if (reply) {
            reply->writeInt32(0);
            reply->writeInt32(0);
        }
        return android::NO_ERROR;
    }
};

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--self-test") == 0) {
        android::sp<DccStubService> svc = new DccStubService();
        std::printf("[PASS] oww251 dccservice_stub instantiated (%p)\n", svc.get());
        return 0;
    }

    ALOGI("Starting OWW251 dccservice binder stub (no BES MCU on SM-L705F)");
    android::sp<android::ProcessState> proc(android::ProcessState::self());
    android::sp<android::IServiceManager> sm = android::defaultServiceManager();
    if (!sm) {
        ALOGE("defaultServiceManager() returned null");
        return 1;
    }
    android::sp<DccStubService> svc = new DccStubService();
    android::status_t st = sm->addService(android::String16("dccservice"), svc);
    if (st != android::OK) {
        ALOGE("addService(dccservice) failed: %d", st);
        return 1;
    }
    ALOGI("Registered stub binder service 'dccservice'");
    proc->startThreadPool();
    android::IPCThreadState::self()->joinThreadPool();
    return 0;
}
