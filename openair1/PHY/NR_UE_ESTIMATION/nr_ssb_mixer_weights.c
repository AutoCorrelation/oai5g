/*
 * SPDX-License-Identifier: LicenseRef-CSSL-1.0
 */

#include <stddef.h>
#include "spectral_delay_12x3_lrelu02.h"
#include "phase_equiv_hybrid_lrelu02.h"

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
