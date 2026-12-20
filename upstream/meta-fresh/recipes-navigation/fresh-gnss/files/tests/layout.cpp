// Compile-time comparison of gnss-types.h with the structs hidl-gen makes from
// AOSP's .hal files. Built by build-android.sh.
// SPDX-License-Identifier: GPL-2.0-or-later
#include <android/hardware/gnss/2.1/IGnss.h>

#define _Alignas(x) __attribute__((aligned(x)))
#include "../gnss-types.h"

namespace V1_0 = android::hardware::gnss::V1_0;
namespace V2_0 = android::hardware::gnss::V2_0;
namespace V2_1 = android::hardware::gnss::V2_1;
using Location = V1_0::GnssLocation;
using Location2 = V2_0::GnssLocation;
using Callback = V1_0::IGnssCallback;
using Sv = Callback::GnssSvInfo;
using Status = Callback::GnssSvStatus;
using Sv2 = V2_0::IGnssCallback::GnssSvInfo;
using Sv3 = V2_1::IGnssCallback::GnssSvInfo;
using Flags = V1_0::GnssLocationFlags;

#define SIZE(ours, theirs) static_assert(sizeof(ours) == sizeof(theirs), #ours)
#define FIELD(ours, a, theirs, b) static_assert(offsetof(ours, a) == offsetof(theirs, b), #ours "." #a)
#define VALUE(ours, theirs) static_assert((int)ours == (int)theirs, #ours)

SIZE(gnss_location, Location);
FIELD(gnss_location, flags, Location, gnssLocationFlags);
FIELD(gnss_location, lat, Location, latitudeDegrees);
FIELD(gnss_location, lon, Location, longitudeDegrees);
FIELD(gnss_location, alt, Location, altitudeMeters);
FIELD(gnss_location, speed, Location, speedMetersPerSec);
FIELD(gnss_location, bearing, Location, bearingDegrees);
FIELD(gnss_location, h_acc, Location, horizontalAccuracyMeters);
FIELD(gnss_location, v_acc, Location, verticalAccuracyMeters);
FIELD(gnss_location, s_acc, Location, speedAccuracyMetersPerSecond);
FIELD(gnss_location, b_acc, Location, bearingAccuracyDegrees);
FIELD(gnss_location, time, Location, timestamp);
SIZE(gnss_location_2_0, Location2);
FIELD(gnss_location_2_0, elapsed_flags, Location2, elapsedRealtime);
FIELD(gnss_location_2_0, elapsed_ns, Location2, elapsedRealtime.timestampNs);
FIELD(gnss_location_2_0, elapsed_uncertainty_ns, Location2, elapsedRealtime.timeUncertaintyNs);
SIZE(gnss_sv, Sv);
FIELD(gnss_sv, svid, Sv, svid);
FIELD(gnss_sv, constellation, Sv, constellation);
FIELD(gnss_sv, cn0, Sv, cN0Dbhz);
FIELD(gnss_sv, elevation, Sv, elevationDegrees);
FIELD(gnss_sv, azimuth, Sv, azimuthDegrees);
FIELD(gnss_sv, frequency, Sv, carrierFrequencyHz);
FIELD(gnss_sv, flags, Sv, svFlag);
SIZE(gnss_sv_status, Status);
FIELD(gnss_sv_status, sv, Status, gnssSvList);
SIZE(gnss_sv_2_0, Sv2);
FIELD(gnss_sv_2_0, constellation, Sv2, constellation);
SIZE(gnss_sv_2_1, Sv3);
FIELD(gnss_sv_2_1, baseband_cn0, Sv3, basebandCN0DbHz);

VALUE(GNSS_HAS_LAT_LONG, Flags::HAS_LAT_LONG);
VALUE(GNSS_HAS_ALTITUDE, Flags::HAS_ALTITUDE);
VALUE(GNSS_HAS_SPEED, Flags::HAS_SPEED);
VALUE(GNSS_HAS_BEARING, Flags::HAS_BEARING);
VALUE(GNSS_HAS_H_ACC, Flags::HAS_HORIZONTAL_ACCURACY);
VALUE(GNSS_HAS_V_ACC, Flags::HAS_VERTICAL_ACCURACY);
VALUE(GNSS_HAS_S_ACC, Flags::HAS_SPEED_ACCURACY);
VALUE(GNSS_HAS_B_ACC, Flags::HAS_BEARING_ACCURACY);
VALUE(GNSS_SV_USED_IN_FIX, Callback::GnssSvFlags::USED_IN_FIX);
VALUE(GNSS_SV_HAS_FREQUENCY, Callback::GnssSvFlags::HAS_CARRIER_FREQUENCY);
VALUE(GNSS_STATUS_ENGINE_ON, Callback::GnssStatusValue::ENGINE_ON);
VALUE(GNSS_STATUS_ENGINE_OFF, Callback::GnssStatusValue::ENGINE_OFF);
VALUE(GNSS_POSITION_MODE_STANDALONE, V1_0::IGnss::GnssPositionMode::STANDALONE);
VALUE(GNSS_RECURRENCE_PERIODIC, V1_0::IGnss::GnssPositionRecurrence::RECURRENCE_PERIODIC);
