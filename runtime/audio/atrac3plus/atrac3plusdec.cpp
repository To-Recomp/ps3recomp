/*
 * ATRAC3+ compatible decoder
 *
 * Copyright (c) 2010-2013 Maxim Poliakovski
 *
 * This file is part of FFmpeg.
 *
 * FFmpeg is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * FFmpeg is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with FFmpeg; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

/* ps3recomp: ported from FFmpeg, see LICENSE-FFmpeg.md for the source revision and the changes. */

/**
 * @file
 * Sony ATRAC3+ compatible decoder: frame level control flow of libavcodec/atrac3plusdec.c
 * (channel unit loop, residual spectrum reconstruction, IMDCT / gain compensation / tones / IPQF),
 * wrapped in the ps3rt::atrac3p::Decoder interface.
 */

#include <cmath>
#include <memory>
#include <mutex>
#include <vector>

#include "atrac.h"
#include "atrac3plus.h"
#include "atrac3plus.hpp"
#include "ff_compat.hpp"

namespace ps3rt::atrac3p {

namespace {
using namespace ff;

const uint8_t channel_map[8][8] = {
    { 0, },
    { 0, 1, },
    { 0, 1, 2, },
    { 0, 1, 2, 3, },
    { 0, },
    { 0, 1, 2, 4, 5, 3, },
    { 0, 1, 2, 4, 5, 6, 3, },
    { 0, 1, 2, 4, 5, 6, 7, 3, },
};

std::once_flag g_static_once;
void init_static() {
  std::call_once(g_static_once, [] {
    ff_atrac3p_init_vlcs();
    ff_atrac3p_init_dsp_static();
  });
}
}  // namespace

struct Decoder::Impl {
  GetBitContext gb;
  AVFloatDSPContext fdsp;
  AVCodecContext avctx;

  alignas(32) float samples[2][ATRAC3P_FRAME_SAMPLES];  ///< quantized MDCT spectrum
  alignas(32) float mdct_buf[2][ATRAC3P_FRAME_SAMPLES]; ///< output of the IMDCT
  alignas(32) float time_buf[2][ATRAC3P_FRAME_SAMPLES]; ///< output of the gain compensation
  alignas(32) float outp_buf[2][ATRAC3P_FRAME_SAMPLES];

  AtracGCContext gainc_ctx;  ///< gain compensation context
  std::vector<Atrac3pChanUnitCtx> ch_units;

  int channels = 0;
  int num_channel_blocks = 0;
  uint8_t channel_blocks[5] = {};
  std::vector<float> pcm;  ///< interleaved float output of one frame
  const uint8_t* channel_map = nullptr;

  bool set_channel_params(int n);
  void init_units();
  void decode_residual_spectrum(Atrac3pChanUnitCtx* ch_unit, float out[2][ATRAC3P_FRAME_SAMPLES], int num_channels);
  void reconstruct_frame(Atrac3pChanUnitCtx* ch_unit, int num_channels);
  bool decode(const uint8_t* data, size_t size, float* out);  // planar -> interleaved float
};

bool Decoder::Impl::set_channel_params(int n) {
  memset(channel_blocks, 0, sizeof(channel_blocks));
  switch (n) {
    case 1:
      num_channel_blocks = 1;
      channel_blocks[0] = CH_UNIT_MONO;
      break;
    case 2:
      num_channel_blocks = 1;
      channel_blocks[0] = CH_UNIT_STEREO;
      break;
    case 3:
      num_channel_blocks = 2;
      channel_blocks[0] = CH_UNIT_STEREO;
      channel_blocks[1] = CH_UNIT_MONO;
      break;
    case 4:
      num_channel_blocks = 3;
      channel_blocks[0] = CH_UNIT_STEREO;
      channel_blocks[1] = CH_UNIT_MONO;
      channel_blocks[2] = CH_UNIT_MONO;
      break;
    case 6:
      num_channel_blocks = 4;
      channel_blocks[0] = CH_UNIT_STEREO;
      channel_blocks[1] = CH_UNIT_MONO;
      channel_blocks[2] = CH_UNIT_STEREO;
      channel_blocks[3] = CH_UNIT_MONO;
      break;
    case 7:
      num_channel_blocks = 5;
      channel_blocks[0] = CH_UNIT_STEREO;
      channel_blocks[1] = CH_UNIT_MONO;
      channel_blocks[2] = CH_UNIT_STEREO;
      channel_blocks[3] = CH_UNIT_MONO;
      channel_blocks[4] = CH_UNIT_MONO;
      break;
    case 8:
      num_channel_blocks = 5;
      channel_blocks[0] = CH_UNIT_STEREO;
      channel_blocks[1] = CH_UNIT_MONO;
      channel_blocks[2] = CH_UNIT_STEREO;
      channel_blocks[3] = CH_UNIT_STEREO;
      channel_blocks[4] = CH_UNIT_MONO;
      break;
    default:
      return false;
  }
  channel_map = ::ps3rt::atrac3p::channel_map[n - 1];
  return true;
}

void Decoder::Impl::init_units() {
  ch_units.assign(num_channel_blocks, Atrac3pChanUnitCtx{});
  for (int i = 0; i < num_channel_blocks; i++) {
    for (int ch = 0; ch < 2; ch++) {
      ch_units[i].channels[ch].ch_num          = ch;
      ch_units[i].channels[ch].wnd_shape       = &ch_units[i].channels[ch].wnd_shape_hist[0][0];
      ch_units[i].channels[ch].wnd_shape_prev  = &ch_units[i].channels[ch].wnd_shape_hist[1][0];
      ch_units[i].channels[ch].gain_data       = &ch_units[i].channels[ch].gain_data_hist[0][0];
      ch_units[i].channels[ch].gain_data_prev  = &ch_units[i].channels[ch].gain_data_hist[1][0];
      ch_units[i].channels[ch].tones_info      = &ch_units[i].channels[ch].tones_info_hist[0][0];
      ch_units[i].channels[ch].tones_info_prev = &ch_units[i].channels[ch].tones_info_hist[1][0];
    }

    ch_units[i].waves_info      = &ch_units[i].wave_synth_hist[0];
    ch_units[i].waves_info_prev = &ch_units[i].wave_synth_hist[1];
  }
}

void Decoder::Impl::decode_residual_spectrum(Atrac3pChanUnitCtx* ch_unit, float out[2][ATRAC3P_FRAME_SAMPLES], int num_channels) {
  int i, sb, ch, qu, nspeclines, RNG_index;
  float *dst, q;
  int16_t *src;
  /* calculate RNG table index for each subband */
  int sb_RNG_index[ATRAC3P_SUBBANDS] = { 0 };

  if (ch_unit->mute_flag) {
    for (ch = 0; ch < num_channels; ch++)
      memset(out[ch], 0, ATRAC3P_FRAME_SAMPLES * sizeof(*out[ch]));
    return;
  }

  for (qu = 0, RNG_index = 0; qu < ch_unit->used_quant_units; qu++)
    RNG_index += ch_unit->channels[0].qu_sf_idx[qu] +
                 ch_unit->channels[1].qu_sf_idx[qu];

  for (sb = 0; sb < ch_unit->num_coded_subbands; sb++, RNG_index += 128)
    sb_RNG_index[sb] = RNG_index & 0x3FC;

  /* inverse quant and power compensation */
  for (ch = 0; ch < num_channels; ch++) {
    /* clear channel's residual spectrum */
    memset(out[ch], 0, ATRAC3P_FRAME_SAMPLES * sizeof(*out[ch]));

    for (qu = 0; qu < ch_unit->used_quant_units; qu++) {
      src        = &ch_unit->channels[ch].spectrum[ff_atrac3p_qu_to_spec_pos[qu]];
      dst        = &out[ch][ff_atrac3p_qu_to_spec_pos[qu]];
      nspeclines = ff_atrac3p_qu_to_spec_pos[qu + 1] -
                   ff_atrac3p_qu_to_spec_pos[qu];

      if (ch_unit->channels[ch].qu_wordlen[qu] > 0) {
        q = ff_atrac3p_sf_tab[ch_unit->channels[ch].qu_sf_idx[qu]] *
            ff_atrac3p_mant_tab[ch_unit->channels[ch].qu_wordlen[qu]];
        for (i = 0; i < nspeclines; i++)
          dst[i] = src[i] * q;
      }
    }

    for (sb = 0; sb < ch_unit->num_coded_subbands; sb++)
      ff_atrac3p_power_compensation(ch_unit, &fdsp, ch, &out[ch][0],
                                    sb_RNG_index[sb], sb);
  }

  if (ch_unit->unit_type == CH_UNIT_STEREO) {
    for (sb = 0; sb < ch_unit->num_coded_subbands; sb++) {
      if (ch_unit->swap_channels[sb]) {
        for (i = 0; i < ATRAC3P_SUBBAND_SAMPLES; i++)
          FFSWAP(float, out[0][sb * ATRAC3P_SUBBAND_SAMPLES + i],
                        out[1][sb * ATRAC3P_SUBBAND_SAMPLES + i]);
      }

      /* flip coefficients' sign if requested */
      if (ch_unit->negate_coeffs[sb])
        for (i = 0; i < ATRAC3P_SUBBAND_SAMPLES; i++)
          out[1][sb * ATRAC3P_SUBBAND_SAMPLES + i] = -(out[1][sb * ATRAC3P_SUBBAND_SAMPLES + i]);
    }
  }
}

void Decoder::Impl::reconstruct_frame(Atrac3pChanUnitCtx* ch_unit, int num_channels) {
  int ch, sb;

  for (ch = 0; ch < num_channels; ch++) {
    for (sb = 0; sb < ch_unit->num_subbands; sb++) {
      /* inverse transform and windowing */
      ff_atrac3p_imdct(&fdsp,
                       &samples[ch][sb * ATRAC3P_SUBBAND_SAMPLES],
                       &mdct_buf[ch][sb * ATRAC3P_SUBBAND_SAMPLES],
                       (ch_unit->channels[ch].wnd_shape_prev[sb] << 1) +
                       ch_unit->channels[ch].wnd_shape[sb], sb);

      /* gain compensation and overlapping */
      ff_atrac_gain_compensation(&gainc_ctx,
                                 &mdct_buf[ch][sb * ATRAC3P_SUBBAND_SAMPLES],
                                 &ch_unit->prev_buf[ch][sb * ATRAC3P_SUBBAND_SAMPLES],
                                 &ch_unit->channels[ch].gain_data_prev[sb],
                                 &ch_unit->channels[ch].gain_data[sb],
                                 ATRAC3P_SUBBAND_SAMPLES,
                                 &time_buf[ch][sb * ATRAC3P_SUBBAND_SAMPLES]);
    }

    /* zero unused subbands in both output and overlapping buffers */
    memset(&ch_unit->prev_buf[ch][ch_unit->num_subbands * ATRAC3P_SUBBAND_SAMPLES],
           0,
           (ATRAC3P_SUBBANDS - ch_unit->num_subbands) *
           ATRAC3P_SUBBAND_SAMPLES *
           sizeof(ch_unit->prev_buf[ch][ch_unit->num_subbands * ATRAC3P_SUBBAND_SAMPLES]));
    memset(&time_buf[ch][ch_unit->num_subbands * ATRAC3P_SUBBAND_SAMPLES],
           0,
           (ATRAC3P_SUBBANDS - ch_unit->num_subbands) *
           ATRAC3P_SUBBAND_SAMPLES *
           sizeof(time_buf[ch][ch_unit->num_subbands * ATRAC3P_SUBBAND_SAMPLES]));

    /* resynthesize and add tonal signal */
    if (ch_unit->waves_info->tones_present ||
        ch_unit->waves_info_prev->tones_present) {
      for (sb = 0; sb < ch_unit->num_subbands; sb++)
        if (ch_unit->channels[ch].tones_info[sb].num_wavs ||
            ch_unit->channels[ch].tones_info_prev[sb].num_wavs) {
          ff_atrac3p_generate_tones(ch_unit, &fdsp, ch, sb,
                                    &time_buf[ch][sb * 128]);
        }
    }

    /* subband synthesis and acoustic signal output */
    ff_atrac3p_ipqf(&ch_unit->ipqf_ctx[ch], &time_buf[ch][0], &outp_buf[ch][0]);
  }

  /* swap window shape and gain control buffers. */
  for (ch = 0; ch < num_channels; ch++) {
    FFSWAP(uint8_t *, ch_unit->channels[ch].wnd_shape,
           ch_unit->channels[ch].wnd_shape_prev);
    FFSWAP(AtracGainInfo *, ch_unit->channels[ch].gain_data,
           ch_unit->channels[ch].gain_data_prev);
    FFSWAP(Atrac3pWavesData *, ch_unit->channels[ch].tones_info,
           ch_unit->channels[ch].tones_info_prev);
  }

  FFSWAP(Atrac3pWaveSynthParams *, ch_unit->waves_info, ch_unit->waves_info_prev);
}

bool Decoder::Impl::decode(const uint8_t* data, size_t size, float* out) {
  int ch_unit_id, ch_block = 0, out_ch_index = 0, channels_to_process;

  init_get_bits8(&gb, data, size);

  if (get_bits1(&gb))  /* invalid start bit */
    return false;

  while (get_bits_left(&gb) >= 2 &&
         (ch_unit_id = get_bits(&gb, 2)) != CH_UNIT_TERMINATOR) {
    if (ch_unit_id == CH_UNIT_EXTENSION)  /* channel unit extension: unsupported by the FFmpeg decoder too */
      return false;
    if (ch_block >= num_channel_blocks || channel_blocks[ch_block] != ch_unit_id)  /* frame data doesn't match channel configuration */
      return false;

    ch_units[ch_block].unit_type = ch_unit_id;
    channels_to_process          = ch_unit_id + 1;

    if (ff_atrac3p_decode_channel_unit(&gb, &ch_units[ch_block], channels_to_process, &avctx) < 0 || gb.corrupt)
      return false;

    decode_residual_spectrum(&ch_units[ch_block], samples, channels_to_process);
    reconstruct_frame(&ch_units[ch_block], channels_to_process);

    for (int i = 0; i < channels_to_process; i++) {
      float* dst = out + channel_map[out_ch_index + i];
      const float* src = outp_buf[i];
      for (int s = 0; s < ATRAC3P_FRAME_SAMPLES; s++)
        dst[size_t(s) * channels] = src[s];
    }

    ch_block++;
    out_ch_index += channels_to_process;
  }

  /* every channel unit of the configuration has to be present */
  return !gb.corrupt && ch_block == num_channel_blocks;
}

Decoder::Decoder() = default;
Decoder::~Decoder() = default;

bool Decoder::init(const StreamInfo& info) {
  if (!info.block_align) return false;
  init_static();
  auto impl = std::make_unique<Impl>();
  impl->channels = info.channels;
  impl->pcm.resize(size_t(kFrameSamples) * info.channels);
  if (info.channels < 1 || info.channels > 8 || !impl->set_channel_params(info.channels)) return false;
  ff_atrac_init_gain_compensation(&impl->gainc_ctx, 6, 2);
  impl->init_units();
  impl_ = std::move(impl);
  return true;
}

void Decoder::reset() {
  if (!impl_) return;
  impl_->init_units();
}

int Decoder::channels() const { return impl_ ? impl_->channels : 0; }

bool Decoder::decode_frame_float(const uint8_t* frame, size_t size, float* out) {
  if (!impl_) return false;
  const size_t n = size_t(kFrameSamples) * size_t(impl_->channels);
  std::memset(out, 0, n * sizeof(float));
  if (impl_->decode(frame, size, out)) return true;
  std::memset(out, 0, n * sizeof(float));
  return false;
}

bool Decoder::decode_frame(const uint8_t* frame, size_t size, int16_t* out) {
  if (!impl_) return false;
  const size_t n = size_t(kFrameSamples) * size_t(impl_->channels);
  float* pcm = impl_->pcm.data();
  const bool ok = decode_frame_float(frame, size, pcm);
  for (size_t i = 0; i < n; i++) {
    long v = std::lrintf(pcm[i] * 32768.0f);
    out[i] = static_cast<int16_t>(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
  }
  return ok;
}

}  // namespace ps3rt::atrac3p
