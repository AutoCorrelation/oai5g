/*
 * SPDX-License-Identifier: LicenseRef-CSSL-1.0
 */

#include "pbch_shadow_eval.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "PHY/NR_UE_ESTIMATION/nr_estimation.h"
#include "PHY/NR_UE_TRANSPORT/nr_transport_proto_ue.h"
#include "common/utils/LOG/log.h"
#include "radio/COMMON/common_lib.h"

#define PBCH_SHADOW_QUEUE_CAP 32
#define PBCH_SHADOW_N_BINS 4
#define PBCH_SHADOW_DEFAULT_FLOOR_DB 11.5f

typedef struct {
  NR_DL_FRAME_PARMS fp;
  UE_nr_rxtx_proc_t proc;
  int nb_ant;
  int symb_sz;
  int ssb_start_sc;
  uint ssb_index;
  uint n_hf;
  uint nid;
  double rx_gain_dB;
  int rsrp_dBm;
  float sinr_dB;
  double cfo_hz;
  size_t rx_cap;
  c16_t *rx_buf; /* [3][nb_ant][symb_sz] */
} shadow_job_t;

typedef struct {
  uint64_t evaluated;
  uint64_t dropped;
  uint64_t pass[NR_PBCH_CE_NUM_MODES];
  uint64_t fail[NR_PBCH_CE_NUM_MODES];
  uint64_t ce_ns_sum[NR_PBCH_CE_NUM_MODES];
  uint64_t ce_ns_max[NR_PBCH_CE_NUM_MODES];
  uint64_t paired_win[NR_PBCH_CE_NUM_MODES][NR_PBCH_CE_NUM_MODES];
  uint64_t sinr_bin_total[PBCH_SHADOW_N_BINS];
  uint64_t sinr_bin_pass[PBCH_SHADOW_N_BINS][NR_PBCH_CE_NUM_MODES];
  int rsrp_min;
  int rsrp_max;
  int64_t rsrp_sum;
  float raw_rsrp_min;
  float raw_rsrp_max;
  double raw_rsrp_sum;
  float sinr_min;
  float sinr_max;
  double sinr_sum;
  double last_rx_gain_dB;
  uint16_t last_pci;
  int last_ssb;
} shadow_stats_t;

static struct {
  pthread_mutex_t mtx;
  pthread_cond_t cv;
  pthread_t worker;
  bool started;
  bool stop;
  shadow_job_t ring[PBCH_SHADOW_QUEUE_CAP];
  int head;
  int tail;
  int count;
  int report_every;
  float floor_db;
  FILE *csv_fp;
  shadow_stats_t stats;
} g_shadow = {
    .mtx = PTHREAD_MUTEX_INITIALIZER,
    .cv = PTHREAD_COND_INITIALIZER,
    .floor_db = PBCH_SHADOW_DEFAULT_FLOOR_DB,
    .stats = {.rsrp_min = 1000, .rsrp_max = -1000, .raw_rsrp_min = 1000.0f, .raw_rsrp_max = -1000.0f, .sinr_min = 1000.0f, .sinr_max = -1000.0f},
};

static int g_shadow_enabled_cached = -1;

static uint64_t shadow_now_ns(void)
{
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static int sinr_bin_index(float sinr_dB)
{
  if (sinr_dB < 0.0f)
    return 0;
  if (sinr_dB < 5.0f)
    return 1;
  if (sinr_dB < 10.0f)
    return 2;
  return 3;
}

static const char *sinr_bin_label(int bin)
{
  switch (bin) {
    case 0:
      return "<0 dB";
    case 1:
      return "0..5 dB";
    case 2:
      return "5..10 dB";
    default:
      return ">=10 dB";
  }
}

static void shadow_print_report(const char *tag)
{
  const shadow_stats_t *st = &g_shadow.stats;
  if (st->evaluated == 0)
    return;

  const double raw_avg = st->raw_rsrp_sum / (double)st->evaluated;
  const char *regime = (raw_avg <= (double)g_shadow.floor_db) ? "FLOOR-CLAMPED" : "LINEAR";

  LOG_I(PHY,
        "PBCH shadow paired eval [%s]: bursts=%lu dropped=%lu pci=%u last_ssb=%d rx_gain=%.1f dB "
        "raw_rsrp(min/avg/max)=%.1f/%.1f/%.1f dB/RE [%s] rsrp(min/avg/max)=%d/%.1f/%d dBm "
        "sinr(min/avg/max)=%.1f/%.1f/%.1f dB\n",
        tag,
        (unsigned long)st->evaluated,
        (unsigned long)st->dropped,
        (unsigned)st->last_pci,
        st->last_ssb,
        st->last_rx_gain_dB,
        st->raw_rsrp_min,
        raw_avg,
        st->raw_rsrp_max,
        regime,
        st->rsrp_min,
        (double)st->rsrp_sum / (double)st->evaluated,
        st->rsrp_max,
        st->sinr_min,
        st->sinr_sum / (double)st->evaluated,
        st->sinr_max);
  LOG_I(PHY,
        "  %-20s | %-11s | %-7s | %-10s | %-10s | %-11s\n",
        "CE Mode",
        "Pass/Total",
        "Rate(%)",
        "ce_avg(us)",
        "ce_max(us)",
        "vs_FIR(+/-)");
  for (int m = 0; m < NR_PBCH_CE_NUM_MODES; m++) {
    const double rate = 100.0 * (double)st->pass[m] / (double)st->evaluated;
    const double avg_us = (double)st->ce_ns_sum[m] / ((double)st->evaluated * 1000.0);
    const double max_us = (double)st->ce_ns_max[m] / 1000.0;
    LOG_I(PHY,
          "  %-20s | %5lu/%-5lu | %6.2f%% | %10.2f | %10.2f | +%lu/-%lu\n",
          nr_pbch_ce_mode_name((nr_pbch_ce_mode_t)m),
          (unsigned long)st->pass[m],
          (unsigned long)st->evaluated,
          rate,
          avg_us,
          max_us,
          (unsigned long)st->paired_win[m][NR_PBCH_CE_FIR],
          (unsigned long)st->paired_win[NR_PBCH_CE_FIR][m]);
  }
  for (int b = 0; b < PBCH_SHADOW_N_BINS; b++) {
    if (st->sinr_bin_total[b] == 0)
      continue;
    char line[512];
    int pos = snprintf(line, sizeof(line), "  [SINR %-8s n=%4lu]", sinr_bin_label(b), (unsigned long)st->sinr_bin_total[b]);
    for (int m = 0; m < NR_PBCH_CE_NUM_MODES && pos < (int)sizeof(line) - 1; m++) {
      pos += snprintf(line + pos,
                      sizeof(line) - (size_t)pos,
                      " %s=%.1f%%",
                      nr_pbch_ce_mode_name((nr_pbch_ce_mode_t)m),
                      100.0 * (double)st->sinr_bin_pass[b][m] / (double)st->sinr_bin_total[b]);
    }
    LOG_I(PHY, "%s\n", line);
  }
}

static void shadow_eval_one(const shadow_job_t *job)
{
  const int nb_ant = job->nb_ant;
  const int symb_sz = job->symb_sz;
  const c16_t(*rxF)[nb_ant][symb_sz] = (const c16_t(*)[nb_ant][symb_sz])job->rx_buf;
  __attribute__((aligned(32))) c16_t dl_ch[3][nb_ant][symb_sz];
  int16_t pbch_e_rx[NR_POLAR_PBCH_E];
  int ok[NR_PBCH_CE_NUM_MODES] = {0};
  uint64_t ce_ns[NR_PBCH_CE_NUM_MODES] = {0};

  /* Same formula as nr_initial_sync.c and nr_ue_measurements.c. */
  const uint32_t rsrp_avg = nr_ue_calculate_ssb_rsrp(&job->fp, rxF[1], job->ssb_start_sc);
  const float raw_rsrp_dB = (rsrp_avg > 0) ? (10.0f * log10f((float)rsrp_avg)) : 0.0f;

  for (int m = 0; m < NR_PBCH_CE_NUM_MODES; m++) {
    const uint64_t t0 = shadow_now_ns();
    int rc = nr_pbch_channel_estimation_mode((nr_pbch_ce_mode_t)m,
                                             &job->fp,
                                             dl_ch,
                                             &job->proc,
                                             job->ssb_index,
                                             job->n_hf,
                                             job->ssb_start_sc,
                                             rxF,
                                             job->nid);
    ce_ns[m] = shadow_now_ns() - t0;
    if (rc != 0) {
      ok[m] = 0;
      continue;
    }

    uint8_t log2_maxh = 0;
    for (int t = 0; t < 3; t++) {
      nr_generate_pbch_llr(NULL,
                           &job->proc,
                           &job->fp,
                           t + 1,
                           (int)job->ssb_index,
                           (int)job->nid,
                           job->ssb_start_sc,
                           rxF[t],
                           dl_ch[t],
                           pbch_e_rx,
                           &log2_maxh);
    }

    fapiPbch_t pbch_res = {0};
    int hfb = 0, dec_ssb = 0, sym_off = 0;
    int dec_rc = nr_pbch_decode(NULL,
                                &job->fp,
                                &job->proc,
                                (int)job->ssb_index,
                                (int)job->nid,
                                pbch_e_rx,
                                &hfb,
                                &dec_ssb,
                                &sym_off,
                                &pbch_res);
    ok[m] = (dec_rc == 0) ? 1 : 0;
  }

  shadow_stats_t *st = &g_shadow.stats;
  st->evaluated++;
  st->last_pci = (uint16_t)job->nid;
  st->last_ssb = (int)job->ssb_index;
  st->last_rx_gain_dB = job->rx_gain_dB;
  st->rsrp_sum += job->rsrp_dBm;
  if (job->rsrp_dBm < st->rsrp_min)
    st->rsrp_min = job->rsrp_dBm;
  if (job->rsrp_dBm > st->rsrp_max)
    st->rsrp_max = job->rsrp_dBm;
  st->raw_rsrp_sum += raw_rsrp_dB;
  if (raw_rsrp_dB < st->raw_rsrp_min)
    st->raw_rsrp_min = raw_rsrp_dB;
  if (raw_rsrp_dB > st->raw_rsrp_max)
    st->raw_rsrp_max = raw_rsrp_dB;
  st->sinr_sum += job->sinr_dB;
  if (job->sinr_dB < st->sinr_min)
    st->sinr_min = job->sinr_dB;
  if (job->sinr_dB > st->sinr_max)
    st->sinr_max = job->sinr_dB;

  const int bin = sinr_bin_index(job->sinr_dB);
  st->sinr_bin_total[bin]++;

  for (int m = 0; m < NR_PBCH_CE_NUM_MODES; m++) {
    if (ok[m]) {
      st->pass[m]++;
      st->sinr_bin_pass[bin][m]++;
    } else {
      st->fail[m]++;
    }
    st->ce_ns_sum[m] += ce_ns[m];
    if (ce_ns[m] > st->ce_ns_max[m])
      st->ce_ns_max[m] = ce_ns[m];
    for (int b = 0; b < NR_PBCH_CE_NUM_MODES; b++) {
      if (ok[m] && !ok[b])
        st->paired_win[m][b]++;
    }
  }

  if (g_shadow.csv_fp != NULL) {
    fprintf(g_shadow.csv_fp,
            "%u,%u,%u,%u,%.1f,%.2f,%d,%.1f,%.1f",
            (unsigned)job->proc.frame_rx,
            (unsigned)job->proc.nr_slot_rx,
            job->nid,
            job->ssb_index,
            job->rx_gain_dB,
            raw_rsrp_dB,
            job->rsrp_dBm,
            job->sinr_dB,
            job->cfo_hz);
    for (int m = 0; m < NR_PBCH_CE_NUM_MODES; m++) {
      fprintf(g_shadow.csv_fp, ",%d,%.2f", ok[m], (double)ce_ns[m] / 1000.0);
    }
    fputc('\n', g_shadow.csv_fp);
  }

  if (g_shadow.report_every > 0 && (st->evaluated % (uint64_t)g_shadow.report_every) == 0) {
    shadow_print_report("periodic");
    if (g_shadow.csv_fp != NULL)
      fflush(g_shadow.csv_fp);
  }
}

static void *shadow_worker_main(void *arg)
{
  (void)arg;
  shadow_job_t local = {0};

  for (;;) {
    pthread_mutex_lock(&g_shadow.mtx);
    while (g_shadow.count == 0 && !g_shadow.stop)
      pthread_cond_wait(&g_shadow.cv, &g_shadow.mtx);
    if (g_shadow.count == 0 && g_shadow.stop) {
      pthread_mutex_unlock(&g_shadow.mtx);
      break;
    }

    shadow_job_t *slot = &g_shadow.ring[g_shadow.head];
    const size_t n_elem = (size_t)3 * (size_t)slot->nb_ant * (size_t)slot->symb_sz;
    if (local.rx_cap < n_elem) {
      free(local.rx_buf);
      local.rx_buf = malloc(n_elem * sizeof(c16_t));
      local.rx_cap = (local.rx_buf != NULL) ? n_elem : 0;
    }
    const bool have_copy = (local.rx_buf != NULL && slot->rx_buf != NULL);
    if (have_copy) {
      local.fp = slot->fp;
      local.proc = slot->proc;
      local.nb_ant = slot->nb_ant;
      local.symb_sz = slot->symb_sz;
      local.ssb_start_sc = slot->ssb_start_sc;
      local.ssb_index = slot->ssb_index;
      local.n_hf = slot->n_hf;
      local.nid = slot->nid;
      local.rx_gain_dB = slot->rx_gain_dB;
      local.rsrp_dBm = slot->rsrp_dBm;
      local.sinr_dB = slot->sinr_dB;
      local.cfo_hz = slot->cfo_hz;
      memcpy(local.rx_buf, slot->rx_buf, n_elem * sizeof(c16_t));
    }
    g_shadow.head = (g_shadow.head + 1) % PBCH_SHADOW_QUEUE_CAP;
    g_shadow.count--;
    pthread_mutex_unlock(&g_shadow.mtx);

    if (have_copy)
      shadow_eval_one(&local);
  }

  free(local.rx_buf);
  return NULL;
}

static void shadow_shutdown(void)
{
  pthread_mutex_lock(&g_shadow.mtx);
  if (!g_shadow.started) {
    pthread_mutex_unlock(&g_shadow.mtx);
    return;
  }
  g_shadow.stop = true;
  pthread_cond_broadcast(&g_shadow.cv);
  pthread_t th = g_shadow.worker;
  pthread_mutex_unlock(&g_shadow.mtx);

  pthread_join(th, NULL);

  shadow_print_report("final");
  if (g_shadow.csv_fp != NULL) {
    fflush(g_shadow.csv_fp);
    fclose(g_shadow.csv_fp);
    g_shadow.csv_fp = NULL;
  }
  for (int i = 0; i < PBCH_SHADOW_QUEUE_CAP; i++) {
    free(g_shadow.ring[i].rx_buf);
    g_shadow.ring[i].rx_buf = NULL;
    g_shadow.ring[i].rx_cap = 0;
  }
  g_shadow.started = false;
}

static void shadow_ensure_started_locked(void)
{
  if (g_shadow.started)
    return;

  const char *every_env = getenv("OAI_PBCH_SHADOW_EVERY");
  g_shadow.report_every = (every_env != NULL && atoi(every_env) > 0) ? atoi(every_env) : 50;

  const char *floor_env = getenv("OAI_PBCH_SHADOW_FLOOR_DB");
  g_shadow.floor_db = (floor_env != NULL && floor_env[0] != '\0') ? strtof(floor_env, NULL) : PBCH_SHADOW_DEFAULT_FLOOR_DB;

  const char *csv_path = getenv("OAI_PBCH_SHADOW_OUT");
  if (csv_path != NULL && csv_path[0] != '\0') {
    g_shadow.csv_fp = fopen(csv_path, "w");
    if (g_shadow.csv_fp != NULL) {
      fprintf(g_shadow.csv_fp, "frame,slot,pci,ssb_index,rx_gain_dB,raw_rsrp_dB,rsrp_dBm,sinr_dB,cfo_hz");
      for (int m = 0; m < NR_PBCH_CE_NUM_MODES; m++) {
        const char *name = nr_pbch_ce_mode_name((nr_pbch_ce_mode_t)m);
        fprintf(g_shadow.csv_fp, ",ok_%s,ce_us_%s", name, name);
      }
      fputc('\n', g_shadow.csv_fp);
      fflush(g_shadow.csv_fp);
    } else {
      LOG_W(PHY, "Failed to open OAI_PBCH_SHADOW_OUT=%s\n", csv_path);
    }
  }

  g_shadow.stop = false;
  if (pthread_create(&g_shadow.worker, NULL, shadow_worker_main, NULL) == 0) {
    g_shadow.started = true;
    atexit(shadow_shutdown);
  } else if (g_shadow.csv_fp != NULL) {
    fclose(g_shadow.csv_fp);
    g_shadow.csv_fp = NULL;
  }
}

bool pbch_shadow_eval_enabled(void)
{
  int v = __atomic_load_n(&g_shadow_enabled_cached, __ATOMIC_ACQUIRE);
  if (v < 0) {
    const char *env = getenv("OAI_PBCH_SHADOW_EVAL");
    v = (env != NULL && atoi(env) != 0) ? 1 : 0;
    __atomic_store_n(&g_shadow_enabled_cached, v, __ATOMIC_RELEASE);
  }
  return v != 0;
}

void pbch_shadow_eval_submit(const PHY_VARS_NR_UE *ue,
                             const UE_nr_rxtx_proc_t *proc,
                             uint ssb_index,
                             uint n_hf,
                             const c16_t rxdataF_pbch[3][ue->frame_parms.nb_antennas_rx][ue->frame_parms.ofdm_symbol_size])
{
  if (!pbch_shadow_eval_enabled() || ue == NULL || proc == NULL)
    return;

  const NR_DL_FRAME_PARMS *fp = &ue->frame_parms;
  const int nb_ant = fp->nb_antennas_rx;
  const int symb_sz = fp->ofdm_symbol_size;
  const size_t n_elem = (size_t)3 * (size_t)nb_ant * (size_t)symb_sz;

  pthread_mutex_lock(&g_shadow.mtx);
  shadow_ensure_started_locked();
  if (!g_shadow.started || g_shadow.stop || g_shadow.count >= PBCH_SHADOW_QUEUE_CAP) {
    g_shadow.stats.dropped++;
    pthread_mutex_unlock(&g_shadow.mtx);
    return;
  }

  shadow_job_t *slot = &g_shadow.ring[g_shadow.tail];
  if (slot->rx_cap < n_elem) {
    free(slot->rx_buf);
    slot->rx_buf = malloc(n_elem * sizeof(c16_t));
    slot->rx_cap = (slot->rx_buf != NULL) ? n_elem : 0;
  }
  if (slot->rx_buf == NULL) {
    g_shadow.stats.dropped++;
    pthread_mutex_unlock(&g_shadow.mtx);
    return;
  }

  slot->fp = *fp;
  slot->proc = *proc;
  slot->nb_ant = nb_ant;
  slot->symb_sz = symb_sz;
  slot->ssb_start_sc = fp->ssb_start_subcarrier;
  slot->ssb_index = ssb_index;
  slot->n_hf = n_hf;
  slot->nid = (uint)fp->Nid_cell;
  slot->rx_gain_dB = openair0_cfg_g[ue->rf_map.card].rx_gain[0];
  slot->rsrp_dBm = ue->measurements.ssb_rsrp_dBm[ssb_index];
  slot->sinr_dB = ue->measurements.ssb_sinr_dB[ssb_index];
  slot->cfo_hz = ue->freq_offset;
  memcpy(slot->rx_buf, rxdataF_pbch, n_elem * sizeof(c16_t));

  g_shadow.tail = (g_shadow.tail + 1) % PBCH_SHADOW_QUEUE_CAP;
  g_shadow.count++;
  pthread_cond_signal(&g_shadow.cv);
  pthread_mutex_unlock(&g_shadow.mtx);
}
