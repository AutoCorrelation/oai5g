/*
 * SPDX-License-Identifier: LicenseRef-CSSL-1.0
 */

#include <stddef.h>
#include "nr_ssb_delay_ce.h"
#include "spectral_delay_12x3_lrelu02.h"
#include "phase_equiv_hybrid_lrelu02.h"
#include "u1_wiener_dc_oai_lite.h"

const float *nr_ssb_mixer_spectral_delay_weights(size_t *num_floats, float *lrelu_slope)
{
  if (num_floats)
    *num_floats = SPECTRAL_DELAY_12X3_LRELU02_NUM_FLOATS;
  if (lrelu_slope)
    *lrelu_slope = SPECTRAL_DELAY_12X3_LRELU02_LRELU_SLOPE;
  return SPECTRAL_DELAY_12X3_LRELU02_WEIGHTS;
}

const float *nr_ssb_mixer_phase_equiv_hybrid_weights(size_t *num_floats, float *lrelu_slope)
{
  if (num_floats)
    *num_floats = PHASE_EQUIV_HYBRID_LRELU02_NUM_FLOATS;
  if (lrelu_slope)
    *lrelu_slope = PHASE_EQUIV_HYBRID_LRELU02_LRELU_SLOPE;
  return PHASE_EQUIV_HYBRID_LRELU02_WEIGHTS;
}

const float *nr_ssb_delay_ce_u1_wiener_dc_weights(const nr_ssb_delay_ce_bin_header_t **hdr, size_t *num_floats)
{
  if (hdr)
    *hdr = &U1_WIENER_DC_OAI_LITE_HDR;
  if (num_floats)
    *num_floats = U1_WIENER_DC_OAI_LITE_NUM_FLOATS;
  return U1_WIENER_DC_OAI_LITE_WEIGHTS;
}
