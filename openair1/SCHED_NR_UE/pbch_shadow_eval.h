/*
 * SPDX-License-Identifier: LicenseRef-CSSL-1.0
 */

#ifndef PBCH_SHADOW_EVAL_H
#define PBCH_SHADOW_EVAL_H

#include <stdbool.h>
#include <stdint.h>
#include "PHY/defs_nr_UE.h"

/* Asynchronous paired PBCH CE evaluator.
 *
 * Controlled via environment variables:
 *   OAI_PBCH_SHADOW_EVAL=1          Enable paired shadow evaluation across all CE modes
 *   OAI_PBCH_SHADOW_EVERY=<N>       Print summary table every N bursts (default: 50)
 *   OAI_PBCH_SHADOW_OUT=<path.csv>  Optional per-burst CSV output for McNemar/plotting
 */
bool pbch_shadow_eval_enabled(void);

/* Non-blocking enqueue of the current SSB PBCH frequency-domain burst.
 * Drops the burst if the ring buffer is full so real-time RX is never stalled. */
void pbch_shadow_eval_submit(const PHY_VARS_NR_UE *ue,
                             const UE_nr_rxtx_proc_t *proc,
                             uint ssb_index,
                             uint n_hf,
                             const c16_t rxdataF_pbch[3][ue->frame_parms.nb_antennas_rx][ue->frame_parms.ofdm_symbol_size]);

#endif /* PBCH_SHADOW_EVAL_H */
