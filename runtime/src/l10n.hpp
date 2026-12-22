// Character set conversion behind cellL10n (the code numbers are the SDK's L10N_* enumeration).
#pragma once
#include <vector>

#include "ps3rt/types.hpp"

namespace ps3rt {

enum L10nCode : u32 {
  L10N_UTF8 = 0, L10N_UTF16, L10N_UTF32, L10N_UCS2, L10N_UCS4, L10N_ISO_8859_1, L10N_ISO_8859_2, L10N_ISO_8859_3, L10N_ISO_8859_4,
  L10N_ISO_8859_5, L10N_ISO_8859_6, L10N_ISO_8859_7, L10N_ISO_8859_8, L10N_ISO_8859_9, L10N_ISO_8859_10, L10N_ISO_8859_11,
  L10N_ISO_8859_13, L10N_ISO_8859_14, L10N_ISO_8859_15, L10N_ISO_8859_16, L10N_CODEPAGE_437, L10N_CODEPAGE_850, L10N_CODEPAGE_863,
  L10N_CODEPAGE_866, L10N_CODEPAGE_932, L10N_CODEPAGE_936, L10N_CODEPAGE_949, L10N_CODEPAGE_950, L10N_CODEPAGE_1251,
  L10N_CODEPAGE_1252, L10N_EUC_CN, L10N_EUC_JP, L10N_EUC_KR, L10N_ISO_2022_JP, L10N_ARIB, L10N_HZ, L10N_GB18030, L10N_RIS_506,
  L10N_CODEPAGE_852, L10N_CODEPAGE_1250, L10N_CODEPAGE_737, L10N_CODEPAGE_1253, L10N_CODEPAGE_857, L10N_CODEPAGE_1254,
  L10N_CODEPAGE_775, L10N_CODEPAGE_1257, L10N_CODEPAGE_855, L10N_CODEPAGE_858, L10N_CODEPAGE_860, L10N_CODEPAGE_861,
  L10N_CODEPAGE_865, L10N_CODEPAGE_869,
  L10N_CODE_COUNT
};

enum L10nResult : s32 { L10N_OK = 0, L10N_SRC_ILLEGAL = 1, L10N_DST_EXHAUSTED = 2, L10N_CONVERTER_UNKNOWN = 3 };

// Converts as much of src as fits. `*src_used` / `*dst_used` are set to the bytes consumed / produced. Stops with
// L10N_SRC_ILLEGAL at an undecodable sequence and with L10N_DST_EXHAUSTED when the next character does not fit.
L10nResult l10n_convert(u32 src_code, u32 dst_code, const u8* src, size_t src_len, size_t* src_used, u8* dst, size_t dst_len,
                        size_t* dst_used);

}  // namespace ps3rt
