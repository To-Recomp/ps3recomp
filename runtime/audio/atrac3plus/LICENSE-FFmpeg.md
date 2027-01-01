# FFmpeg-derived code

The ATRAC3+ decoder in this directory is a port of FFmpeg's ATRAC3+ decoder. The FFmpeg files are licensed under the
GNU Lesser General Public License, version 2.1 or (at your option) any later version; their original copyright headers
are kept in the ported files. ps3recomp as a whole is GPLv3, which the LGPL-2.1+ allows.

Source: https://github.com/FFmpeg/FFmpeg, branch `master`, commit `d54a7f72202e186fa0e575fd24f6a083a4140938`
(files fetched on 2026-12-29 from `libavcodec/` and `libavutil/`).

| Here | FFmpeg file | Copyright | Changes |
| --- | --- | --- | --- |
| `atrac3plus.cpp` | `libavcodec/atrac3plus.c` | (c) 2010-2013 Maxim Poliakovski | C++ namespace, `GetBitContext`/`VLC` from `ff_compat.hpp`; canonical VLC tables are built as flat lookup tables instead of with `ff_vlc_init_from_lengths`; logging dropped; the spectrum buffer has 256 spare entries so that a corrupt frame cannot write out of bounds |
| `atrac3plus.h` | `libavcodec/atrac3plus.h` | (c) 2010-2013 Maxim Poliakovski | no FFmpeg includes; transform contexts removed from the signatures |
| `atrac3plus_data.h` | `libavcodec/atrac3plus_data.h` | (c) 2010-2013 Maxim Poliakovski | tables unchanged; `atrac3p_spectra_cbs` is `int16_t` (one entry, 172, does not fit `int8_t` in C++) |
| `atrac3plusdsp.cpp` | `libavcodec/atrac3plusdsp.c` | (c) 2010-2013 Maxim Poliakovski | tables and tone synthesis unchanged; `av_tx` MDCT/IDCT replaced by dense matrix products; sine windows generated locally (`sinewin.c`) |
| `atrac3plusdec.cpp` | `libavcodec/atrac3plusdec.c` | (c) 2010-2013 Maxim Poliakovski | frame decoding control flow behind `ps3rt::atrac3p::Decoder` instead of the `AVCodec` callbacks; channel layouts unchanged |
| `atrac.cpp`, `atrac.h` | `libavcodec/atrac.c`, `atrac.h` | (c) 2009-2013 Maxim Poliakovski, (c) 2009 Benjamin Larsson | gain compensation only (the QMF code used by ATRAC3 is not needed) |

New code (GPLv3, no FFmpeg origin): `ff_compat.hpp` (bit reader, VLC lookup, float DSP helpers, libavutil macros),
`header.cpp` (RIFF/WAVE parser), `atrac3plus.hpp` (public interface), `CMakeLists.txt`.
