// The structures of the launcher are those of the library: to be compiled, for the watch too
#include <QtCore>
#define private public
#include "ambientoffload.h"
#undef private
#include "ambientoffload.cpp"
#include "aod_offload.h"

#define SAME(a, x, b, y) static_assert(offsetof(a, x) == offsetof(b, y) && sizeof(a::x) == sizeof(b::y), #x)
static_assert(sizeof(AmbientOffload::Clock) == sizeof(aod_clock), "clock");
static_assert(sizeof(AmbientOffload::Picture) == sizeof(aod_picture), "picture");
SAME(AmbientOffload::Clock, digits, aod_clock, digits);
SAME(AmbientOffload::Clock, x, aod_clock, x);
SAME(AmbientOffload::Clock, y, aod_clock, y);
SAME(AmbientOffload::Clock, hours, aod_clock, hours);
SAME(AmbientOffload::Clock, leadingZero, aod_clock, leading_zero);
SAME(AmbientOffload::Clock, cellWidth, aod_clock, cell_width);
SAME(AmbientOffload::Clock, cellHeight, aod_clock, cell_height);
SAME(AmbientOffload::Clock, stride, aod_clock, stride);
SAME(AmbientOffload::Clock, cells, aod_clock, cells);
SAME(AmbientOffload::Picture, width, aod_picture, width);
SAME(AmbientOffload::Picture, height, aod_picture, height);
SAME(AmbientOffload::Picture, shift, aod_picture, shift);
SAME(AmbientOffload::Picture, stride, aod_picture, stride);
SAME(AmbientOffload::Picture, clockCount, aod_picture, clock_count);
SAME(AmbientOffload::Picture, background, aod_picture, background);
SAME(AmbientOffload::Picture, clocks, aod_picture, clocks);
static_assert(int(AmbientPicture::H10) == AOD_H10 && int(AmbientPicture::M1) == AOD_M1 && int(AmbientPicture::Digits) == AOD_DIGITS, "digits");
static_assert(AOD_HOURS_24 == 0 && AOD_HOURS_12 == 1, "hours");
