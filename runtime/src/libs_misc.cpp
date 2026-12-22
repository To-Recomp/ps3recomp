// cellRtc and cellL10n.
#include <chrono>
#include <ctime>

#include "l10n.hpp"
#include "libs.hpp"

namespace ps3rt {
namespace {

// ---- cellRtc ----
// A tick is a count of microseconds since 0001-01-01 00:00:00 (proleptic Gregorian).

constexpr u32 CELL_RTC_ERROR_INVALID_POINTER = 0x80010602, CELL_RTC_ERROR_INVALID_VALUE = 0x80010603,
              CELL_RTC_ERROR_INVALID_YEAR = 0x80010621, CELL_RTC_ERROR_INVALID_MONTH = 0x80010622,
              CELL_RTC_ERROR_INVALID_DAY = 0x80010623;
constexpr s64 kDaysTo1970 = 719162;  // days from 0001-01-01 to 1970-01-01

s64 days_from_civil(s64 y, u32 m, u32 d) {  // days since 1970-01-01
  y -= m <= 2;
  const s64 era = (y >= 0 ? y : y - 399) / 400;
  const u32 yoe = static_cast<u32>(y - era * 400);
  const u32 doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
  const u32 doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<s64>(doe) - 719468;
}

void civil_from_days(s64 z, s64* y, u32* m, u32* d) {
  z += 719468;
  const s64 era = (z >= 0 ? z : z - 146096) / 146097;
  const u32 doe = static_cast<u32>(z - era * 146097);
  const u32 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const s64 yy = static_cast<s64>(yoe) + era * 400;
  const u32 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const u32 mp = (5 * doy + 2) / 153;
  *d = doy - (153 * mp + 2) / 5 + 1;
  *m = mp < 10 ? mp + 3 : mp - 9;
  *y = yy + (*m <= 2);
}

bool leap(u32 y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
u32 days_in_month(u32 y, u32 m) {
  static const u32 d[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  return m == 2 && leap(y) ? 29 : d[m - 1];
}

s64 local_offset_us() {
  std::time_t t = std::time(nullptr);
  std::tm lt, gt;
#if defined(_WIN32)
  localtime_s(&lt, &t);
  gmtime_s(&gt, &t);
#else
  localtime_r(&t, &lt);
  gmtime_r(&t, &gt);
#endif
  lt.tm_isdst = gt.tm_isdst = 0;
  return static_cast<s64>(std::difftime(std::mktime(&lt), std::mktime(&gt))) * 1000000;
}

u64 now_tick() {
  const u64 us = static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
  return us + static_cast<u64>(kDaysTo1970) * 86400ull * 1000000ull;
}

void put_date(Memory& m, ea_t p, u64 tick) {
  const u64 us_day = 86400ull * 1000000ull;
  const s64 days = static_cast<s64>(tick / us_day) - kDaysTo1970;
  const u64 rem = tick % us_day;
  s64 y;
  u32 mo, d;
  civil_from_days(days, &y, &mo, &d);
  m.w16(p, static_cast<u16>(y));
  m.w16(p + 2, static_cast<u16>(mo));
  m.w16(p + 4, static_cast<u16>(d));
  m.w16(p + 6, static_cast<u16>(rem / 3600000000ull));
  m.w16(p + 8, static_cast<u16>(rem / 60000000ull % 60));
  m.w16(p + 10, static_cast<u16>(rem / 1000000ull % 60));
  m.w32(p + 12, static_cast<u32>(rem % 1000000ull));
}

u64 cellRtcGetCurrentTick(Args& a) {
  if (!a.ptr(0)) return R(CELL_RTC_ERROR_INVALID_POINTER);
  a.mem.w64(a.ptr(0), now_tick());
  return R(CELL_OK);
}

u64 cellRtcGetCurrentClock(Args& a) {
  // (CellRtcDateTime*, s32 time_zone minutes)
  if (!a.ptr(0)) return R(CELL_RTC_ERROR_INVALID_POINTER);
  put_date(a.mem, a.ptr(0), now_tick() + static_cast<u64>(static_cast<s64>(a.s32_(1)) * 60 * 1000000));
  return R(CELL_OK);
}

u64 cellRtcGetCurrentClockLocalTime(Args& a) {
  if (!a.ptr(0)) return R(CELL_RTC_ERROR_INVALID_POINTER);
  put_date(a.mem, a.ptr(0), now_tick() + static_cast<u64>(local_offset_us()));
  return R(CELL_OK);
}

u64 cellRtcConvertUtcToLocalTime(Args& a) {
  // (const CellRtcTick* utc, CellRtcTick* local)
  if (!a.ptr(0) || !a.ptr(1)) return R(CELL_RTC_ERROR_INVALID_POINTER);
  a.mem.w64(a.ptr(1), a.mem.r64(a.ptr(0)) + static_cast<u64>(local_offset_us()));
  return R(CELL_OK);
}

u64 cellRtcConvertLocalTimeToUtc(Args& a) {
  if (!a.ptr(0) || !a.ptr(1)) return R(CELL_RTC_ERROR_INVALID_POINTER);
  a.mem.w64(a.ptr(1), a.mem.r64(a.ptr(0)) - static_cast<u64>(local_offset_us()));
  return R(CELL_OK);
}

u64 cellRtcGetDayOfWeek(Args& a) {
  // (year, month, day) -> 0 = Sunday
  const u32 y = a.u32_(0), m = a.u32_(1), d = a.u32_(2);
  if (y < 1 || y > 9999 || m < 1 || m > 12 || d < 1 || d > 31) return R(CELL_RTC_ERROR_INVALID_VALUE);
  const s64 days = days_from_civil(y, m, d);
  return static_cast<u64>(((days % 7) + 7 + 4) % 7);  // 1970-01-01 was a Thursday
}

u64 check_date(Memory& m, ea_t p) {
  const u32 y = m.r16(p), mo = m.r16(p + 2), d = m.r16(p + 4), h = m.r16(p + 6), mi = m.r16(p + 8), s = m.r16(p + 10), us = m.r32(p + 12);
  if (y < 1 || y > 9999) return CELL_RTC_ERROR_INVALID_YEAR;
  if (mo < 1 || mo > 12) return CELL_RTC_ERROR_INVALID_MONTH;
  if (d < 1 || d > days_in_month(y, mo)) return CELL_RTC_ERROR_INVALID_DAY;
  if (h > 23) return 0x80010624;
  if (mi > 59) return 0x80010625;
  if (s > 59) return 0x80010626;
  if (us > 999999) return 0x80010627;
  return 0;
}

u64 cellRtcCheckValid(Args& a) {
  if (!a.ptr(0)) return R(CELL_RTC_ERROR_INVALID_POINTER);
  return R(static_cast<u32>(check_date(a.mem, a.ptr(0))));
}

u64 cellRtcGetTick(Args& a) {
  // (const CellRtcDateTime*, CellRtcTick*)
  if (!a.ptr(0) || !a.ptr(1)) return R(CELL_RTC_ERROR_INVALID_POINTER);
  if (const u64 e = check_date(a.mem, a.ptr(0))) return R(static_cast<u32>(e));
  const ea_t p = a.ptr(0);
  const s64 days = days_from_civil(a.mem.r16(p), a.mem.r16(p + 2), a.mem.r16(p + 4)) + kDaysTo1970;
  const u64 secs = static_cast<u64>(days) * 86400 + a.mem.r16(p + 6) * 3600ull + a.mem.r16(p + 8) * 60ull + a.mem.r16(p + 10);
  a.mem.w64(a.ptr(1), secs * 1000000ull + a.mem.r32(p + 12));
  return R(CELL_OK);
}

u64 cellRtcSetTick(Args& a) {
  // (CellRtcDateTime*, const CellRtcTick*)
  if (!a.ptr(0) || !a.ptr(1)) return R(CELL_RTC_ERROR_INVALID_POINTER);
  put_date(a.mem, a.ptr(0), a.mem.r64(a.ptr(1)));
  return R(CELL_OK);
}

u64 cellRtcIsLeapYear(Args& a) { return leap(a.u32_(0)) ? 1 : 0; }
u64 cellRtcGetDaysInMonth(Args& a) {
  const u32 y = a.u32_(0), m = a.u32_(1);
  if (y < 1 || m < 1 || m > 12) return R(CELL_RTC_ERROR_INVALID_VALUE);
  return days_in_month(y, m);
}

// ---- cellL10n ----

u64 l10n_get_converter(Args& a) {
  const u32 src = a.u32_(0), dst = a.u32_(1);
  if (src >= L10N_CODE_COUNT || dst >= L10N_CODE_COUNT) return R(0xFFFFFFFF);
  return (src << 16) | dst;
}

u64 l10n_convert_str(Args& a) {
  // (s32 cd, const void* src, u32* src_len, void* dst, u32* dst_len): both lengths are updated to what was used / produced
  const u32 cd = a.u32_(0);
  if (!a.ptr(2) || !a.ptr(4) || !a.ptr(1) || !a.ptr(3)) return R(L10N_CONVERTER_UNKNOWN);
  const u32 sl = a.mem.r32(a.ptr(2)), dl = a.mem.r32(a.ptr(4));
  if (!a.mem.is_mapped(a.ptr(1), sl) || !a.mem.is_mapped(a.ptr(3), dl)) return R(CELL_EFAULT);
  size_t su = 0, du = 0;
  const L10nResult r = l10n_convert(cd >> 16, cd & 0xFFFF, a.mem.base() + a.ptr(1), sl, &su, a.mem.base() + a.ptr(3), dl, &du);
  a.mem.w32(a.ptr(2), static_cast<u32>(su));
  a.mem.w32(a.ptr(4), static_cast<u32>(du));
  return R(static_cast<u32>(r));
}

}  // namespace

void register_lib_misc(Runtime& r) {
  Hle& h = r.hle;
  const char* RTC = "cellRtc";
  HLE_ADD(h, RTC, cellRtcGetCurrentTick);
  HLE_ADD(h, RTC, cellRtcGetCurrentClock);
  HLE_ADD(h, RTC, cellRtcGetCurrentClockLocalTime);
  HLE_ADD(h, RTC, cellRtcConvertUtcToLocalTime);
  HLE_ADD(h, RTC, cellRtcConvertLocalTimeToUtc);
  HLE_ADD(h, RTC, cellRtcGetDayOfWeek);
  HLE_ADD(h, RTC, cellRtcCheckValid);
  HLE_ADD(h, RTC, cellRtcGetTick);
  HLE_ADD(h, RTC, cellRtcSetTick);
  HLE_ADD(h, RTC, cellRtcIsLeapYear);
  HLE_ADD(h, RTC, cellRtcGetDaysInMonth);
  HLE_ADD(h, "cellL10n", l10n_get_converter);
  HLE_ADD(h, "cellL10n", l10n_convert_str);
}

}  // namespace ps3rt
