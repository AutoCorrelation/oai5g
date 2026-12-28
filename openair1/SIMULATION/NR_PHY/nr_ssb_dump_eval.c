/*
 * SPDX-License-Identifier: LicenseRef-CSSL-1.0
 */

#include <ctype.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "PHY/INIT/nr_phy_init.h"
#include "PHY/MODULATION/modulation_UE.h"
#include "PHY/MODULATION/nr_modulation.h"
#include "PHY/NR_REFSIG/nr_refsig.h"
#include "PHY/NR_UE_ESTIMATION/nr_estimation.h"
#include "PHY/NR_UE_TRANSPORT/nr_transport_proto_ue.h"
#include "PHY/defs_nr_UE.h"
#include "PHY/phy_vars.h"
#include "common/config/config_userapi.h"
#include "common/ran_context.h"
#include "common/utils/LOG/log.h"
#include "common/utils/load_module_shlib.h"
#include "common/utils/nr/nr_common.h"
#include "nfapi/oai_integration/vendor_ext.h"
#include "openair1/SIMULATION/NR_PHY/nr_unitary_defs.h"
#include "openair1/SIMULATION/TOOLS/sim.h"
#include <executables/nr-uesoftmodem.h>
#include <executables/softmodem-common.h>

extern void nr_symbol_fep(const NR_DL_FRAME_PARMS *frame_parms,
                          const int slot,
                          const unsigned char symbol,
                          const int link_type,
                          c16_t *rxdata[frame_parms->nb_antennas_rx],
                          c16_t *rxdataF[frame_parms->nb_antennas_rx],
                          time_stats_t *dft_stats);

PHY_VARS_gNB *gNB;
PHY_VARS_NR_UE *UE;
RAN_CONTEXT_t RC;
int64_t uplink_frequency_offset[MAX_NUM_CCs][4];
openair0_config_t openair0_cfg_g[MAX_CARDS] = {};
uint8_t const nr_rv_round_map[4] = {0, 2, 3, 1};
configmodule_interface_t *uniqCfg = NULL;

static softmodem_params_t softmodem_params;
softmodem_params_t *get_softmodem_params(void)
{
  return &softmodem_params;
}

nrUE_params_t nrUE_params = {0};
nrUE_params_t *get_nrUE_params(void)
{
  return &nrUE_params;
}

void inc_ref_sched_response(int _)
{
  (void)_;
  LOG_E(PHY, "fatal\n");
  exit(1);
}

void deref_sched_response(int _)
{
  (void)_;
  LOG_E(PHY, "fatal\n");
  exit(1);
}

void init_downlink_harq_status(NR_DL_UE_HARQ_t *dl_harq)
{
  (void)dl_harq;
}

NR_IF_Module_t *NR_IF_Module_init(int Mod_id)
{
  (void)Mod_id;
  return NULL;
}

nfapi_mode_t nfapi_getmode(void)
{
  return NFAPI_MODE_UNKNOWN;
}

void nr_fill_rx_indication(fapi_nr_rx_indication_t *rx_ind,
                           uint8_t pdu_type,
                           PHY_VARS_NR_UE *ue,
                           int cw_idx,
                           int harq_pid,
                           NR_UE_DLSCH_t *dlsch,
                           const UE_nr_rxtx_proc_t *proc,
                           void *typeSpecific)
{
  (void)rx_ind;
  (void)pdu_type;
  (void)ue;
  (void)cw_idx;
  (void)harq_pid;
  (void)dlsch;
  (void)proc;
  (void)typeSpecific;
}

static int16_t sat_i16(double x)
{
  if (x >= 32767.0)
    return 32767;
  if (x <= -32768.0)
    return -32768;
  return (int16_t)llround(x);
}

static void apply_cfo_comp(const c16_t *src, c16_t *dst, int len, double freq_offset_hz, double fs_hz)
{
  const double dphi = -2.0 * M_PI * freq_offset_hz / fs_hz;
  for (int n = 0; n < len; n++) {
    const double c = cos((double)n * dphi);
    const double s = sin((double)n * dphi);
    const double re = (double)src[n].r;
    const double im = (double)src[n].i;
    dst[n].r = sat_i16(re * c - im * s);
    dst[n].i = sat_i16(re * s + im * c);
  }
}

static int compute_ssb_offset_in_chunk(const NR_DL_FRAME_PARMS *fp, int rx_offset, int symbol_offset)
{
  const int mu = fp->numerology_index;
  const int n_symb_prefix0 = (symbol_offset / (7 * (1 << mu))) + 1;
  const int sync_pos_frame = n_symb_prefix0 * (fp->ofdm_symbol_size + fp->nb_prefix_samples0)
                             + (symbol_offset - n_symb_prefix0) * (fp->ofdm_symbol_size + fp->nb_prefix_samples);
  return rx_offset + sync_pos_frame;
}

static void extract_ssb_pbch_freq(const NR_DL_FRAME_PARMS *fp,
                                  c16_t *win_time,
                                  c16_t rxdataF_pbch[3][1][fp->ofdm_symbol_size])
{
  const int n_fft = fp->ofdm_symbol_size;
  const int n_cp = fp->nb_prefix_samples;
  const int cp_backoff = n_cp / fp->ofdm_offset_divisor;

  for (int s = 0; s < 3; s++) {
    const int symb = s + 1; /* SSB symbols l=1,2,3 */
    const int off = n_cp + symb * (n_cp + n_fft) - cp_backoff;
    c16_t *rx_ptrs[1] = {&win_time[off]};
    c16_t *rxf_ptrs[1] = {rxdataF_pbch[s][0]};
    nr_symbol_fep(fp, 0, (unsigned char)symb, link_type_dl, rx_ptrs, rxf_ptrs, NULL);
  }
}

static int decode_pbch_from_rxdataF(const NR_DL_FRAME_PARMS *fp,
                                    const UE_nr_rxtx_proc_t *proc,
                                    uint16_t nid_cell,
                                    uint8_t ssb_index,
                                    uint8_t n_hf,
                                    int ssb_start_sc,
                                    const c16_t rxdataF_pbch[3][1][fp->ofdm_symbol_size])
{
  const int estimateSz = fp->ofdm_symbol_size;
  int16_t pbch_e_rx[NR_POLAR_PBCH_E];
  uint8_t log2_maxh = 0;

  if (nr_pbch_use_yednn()) {
    __attribute__((aligned(32))) c16_t dl_ch_estimates_pbch[3][1][estimateSz];
    nr_pbch_channel_estimation_yednn(fp,
                                     dl_ch_estimates_pbch,
                                     ssb_index,
                                     n_hf,
                                     ssb_start_sc,
                                     rxdataF_pbch,
                                     nid_cell);
    for (int s = 0; s < 3; s++) {
      nr_generate_pbch_llr(NULL,
                           proc,
                           fp,
                           s + 1,
                           ssb_index,
                           nid_cell,
                           ssb_start_sc,
                           rxdataF_pbch[s],
                           dl_ch_estimates_pbch[s],
                           pbch_e_rx,
                           &log2_maxh);
    }
  } else {
    for (int s = 0; s < 3; s++) {
      __attribute__((aligned(32))) c16_t dl_ch_estimates[1][estimateSz];
      nr_pbch_channel_estimation(fp,
                                 NULL,
                                 dl_ch_estimates[0],
                                 proc,
                                 s,
                                 ssb_index,
                                 n_hf,
                                 ssb_start_sc,
                                 rxdataF_pbch[s][0],
                                 false,
                                 nid_cell);
      nr_generate_pbch_llr(NULL,
                           proc,
                           fp,
                           s + 1,
                           ssb_index,
                           nid_cell,
                           ssb_start_sc,
                           rxdataF_pbch[s],
                           dl_ch_estimates,
                           pbch_e_rx,
                           &log2_maxh);
    }
  }

  fapiPbch_t result = {0};
  int hfb = 0;
  int dec_ssb_idx = 0;
  int sym_off = 0;
  return nr_pbch_decode(NULL, fp, proc, ssb_index, nid_cell, pbch_e_rx, &hfb, &dec_ssb_idx, &sym_off, &result);
}

static double measure_ssb_pbch_re_power(const NR_DL_FRAME_PARMS *fp,
                                        const c16_t rxdataF_pbch[3][1][fp->ofdm_symbol_size],
                                        int ssb_start_sc)
{
  double sum_p = 0.0;
  int count = 0;
  for (int s = 0; s < 3; s++) {
    for (int k = 0; k < 240; k++) {
      if (s == 1 && k >= 48 && k < 192)
        continue; /* skip SSS gap */
      const int sc = (ssb_start_sc + k) % fp->ofdm_symbol_size;
      const double re = (double)rxdataF_pbch[s][0][sc].r;
      const double im = (double)rxdataF_pbch[s][0][sc].i;
      sum_p += re * re + im * im;
      count++;
    }
  }
  return (count > 0) ? (sum_p / (double)count) : 1.0;
}

typedef struct {
  bool valid;
  int ssb_offset;
  uint16_t nid_cell;
  uint8_t ssb_index;
  uint8_t n_hf;
  int freq_offset;
  double p_ssb_re;
} clean_burst_info_t;

static void print_usage(const char *prog)
{
  printf("Usage: %s -F <dump.dat> -c <ssb_sc_offset> [options]\n"
         "  -F <path>   Raw int16 interleaved IQ dump file\n"
         "  -c <int>    SSB start subcarrier offset (e.g., 210, 272, 90)\n"
         "  -R <int>    N_RB_DL (default: 51)\n"
         "  -m <int>    Numerology mu (default: 1)\n"
         "  -f <Hz>     DL carrier frequency in Hz (default: 3450000000)\n"
         "  -N <pci>    Target PCI (-1 for blind search, default: -1)\n"
         "  -n <int>    AWGN trials per SNR point (0 = clean dump only, default: 0)\n"
         "  -s <dB>     Start SNR (dB, default: -16.0)\n"
         "  -S <dB>     End SNR (dB, default: 0.0)\n"
         "  -d <dB>     SNR step (dB, default: 2.0)\n"
         "  -I          Also evaluate full nr_initial_sync under AWGN\n"
         "  -B <int>    Run latency microbenchmark (iters per mode, default: 0)\n"
         "  -L <lvl>    OAI log level (-1..4, default: 0)\n",
         prog);
}

static uint64_t now_ns(void)
{
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static int cmp_u64(const void *a, const void *b)
{
  uint64_t va = *(const uint64_t *)a;
  uint64_t vb = *(const uint64_t *)b;
  return (va > vb) - (va < vb);
}

int main(int argc, char **argv)
{
  const char *dump_path = NULL;
  int ssb_sc_offset = -1;
  int n_rb_dl = 51;
  int mu = 1;
  uint64_t dl_freq_hz = 3450000000ULL;
  int target_pci = -1;
  int n_trials = 0;
  double snr0 = -16.0;
  double snr1 = 0.0;
  double snr_step = 2.0;
  bool run_full_sync_sweep = false;
  int bench_iters = 0;
  int loglvl = 0;

  if ((uniqCfg = load_configmodule(argc, argv, CONFIG_ENABLECMDLINEONLY)) == 0) {
    fprintf(stderr, "Error: configuration module init failed\n");
    return 1;
  }

  int c;
  while ((c = getopt(argc, argv, "--:O:F:c:R:m:f:N:n:s:S:d:IB:L:h")) != -1) {
    if (c == 1 || c == '-' || c == 'O')
      continue;
    switch (c) {
      case 'F':
        dump_path = optarg;
        break;
      case 'c':
        ssb_sc_offset = atoi(optarg);
        break;
      case 'R':
        n_rb_dl = atoi(optarg);
        break;
      case 'm':
        mu = atoi(optarg);
        break;
      case 'f':
        dl_freq_hz = strtoull(optarg, NULL, 10);
        break;
      case 'N':
        target_pci = atoi(optarg);
        break;
      case 'n':
        n_trials = atoi(optarg);
        break;
      case 's':
        snr0 = atof(optarg);
        break;
      case 'S':
        snr1 = atof(optarg);
        break;
      case 'd':
        snr_step = atof(optarg);
        break;
      case 'I':
        run_full_sync_sweep = true;
        break;
      case 'B':
        bench_iters = atoi(optarg);
        break;
      case 'L':
        loglvl = atoi(optarg);
        break;
      case 'h':
      default:
        print_usage(argv[0]);
        return (c == 'h') ? 0 : 1;
    }
  }

  if (!dump_path || ssb_sc_offset < 0) {
    print_usage(argv[0]);
    return 1;
  }

  randominit();
  logInit();
  set_glog(loglvl);

  FILE *fp_in = fopen(dump_path, "rb");
  if (!fp_in) {
    fprintf(stderr, "Failed to open %s\n", dump_path);
    return 1;
  }
  fseek(fp_in, 0, SEEK_END);
  long fbytes = ftell(fp_in);
  fseek(fp_in, 0, SEEK_SET);
  if (fbytes <= 0 || (fbytes % (long)sizeof(c16_t)) != 0) {
    fprintf(stderr, "Invalid IQ dump size: %ld\n", fbytes);
    fclose(fp_in);
    return 1;
  }
  const int total_samples = (int)(fbytes / (long)sizeof(c16_t));
  c16_t *iq_all = malloc16((size_t)total_samples * sizeof(c16_t));
  if (!iq_all || fread(iq_all, sizeof(c16_t), (size_t)total_samples, fp_in) != (size_t)total_samples) {
    fprintf(stderr, "Failed to read IQ samples from %s\n", dump_path);
    fclose(fp_in);
    free(iq_all);
    return 1;
  }
  fclose(fp_in);

  UE = malloc16_clear(sizeof(*UE));
  nrUE_cell_params_t cell = {0};
  cell.rf_frequency = dl_freq_hz;
  cell.rf_freq_offset = 0;
  cell.numerology = (uint8_t)mu;
  cell.N_RB_DL = n_rb_dl;
  cell.ssb_start = ssb_sc_offset;
  cell.band = 78;

  NR_DL_FRAME_PARMS *fp = &UE->frame_parms;
  fp->nb_antennas_rx = 1;
  fp->nb_antennas_tx = 1;
  fp->ofdm_offset_divisor = 8;
  fp->threequarter_fs = 0;
  nr_init_frame_parms_ue_sa(fp, &cell);
  UE->UE_fo_compensation = 1;
  UE->target_Nid_cell = target_pci;
  UE->is_synchronized = 0;

  initFloatingCoresTpool(0, &nrUE_params.Tpool, false, "UE-tpool");
  if (init_nr_ue_signal(UE, 1) != 0) {
    fprintf(stderr, "init_nr_ue_signal failed\n");
    return 1;
  }

  const nr_pbch_ce_mode_t modes[] = {
      NR_PBCH_CE_FIR,
      NR_PBCH_CE_YEDNN,
      NR_PBCH_CE_SP_SEPMIXER_V2_L1,
      NR_PBCH_CE_SP_SEPMIXER_V2_L2,
      NR_PBCH_CE_MLP_MIXER_L1,
      NR_PBCH_CE_SPECTRAL_DELAY_12X3,
      NR_PBCH_CE_PHASE_EQUIV_HYBRID,
      NR_PBCH_CE_U1_WIENER_DC,
  };
  const int n_modes = (int)(sizeof(modes) / sizeof(modes[0]));

  const int chunk_len = 2 * fp->samples_per_frame;
  const int n_chunks = (total_samples >= chunk_len) ? (total_samples / chunk_len) : 1;
  const int effective_len = (total_samples >= chunk_len) ? chunk_len : total_samples;
  const double fs_hz = (double)fp->samples_per_subframe * 1000.0;

  printf("========================================================================\n");
  printf("Dump: %s | samples=%d (%.1f ms) | chunks=%d x %d (%.1f ms)\n",
         dump_path,
         total_samples,
         1000.0 * (double)total_samples / fs_hz,
         n_chunks,
         effective_len,
         1000.0 * (double)effective_len / fs_hz);
  printf("Params: N_RB=%d mu=%d N_FFT=%d Lmax=%d fc=%.2f MHz ssb_sc=%d\n",
         fp->N_RB_DL,
         fp->numerology_index,
         fp->ofdm_symbol_size,
         fp->Lmax,
         (double)fp->dl_CarrierFreq / 1e6,
         ssb_sc_offset);
  printf("========================================================================\n");

  clean_burst_info_t bursts[16] = {0};
  int max_bursts = (n_chunks < 16) ? n_chunks : 16;

  printf("\n[Stage 1] Clean Dump Initial Sync + PBCH CRC Pass Rate\n");
  printf("%-20s | %-10s | %-8s | %s\n", "CE Mode", "Pass/Total", "Rate (%)", "Burst Details");
  printf("---------------------+------------+----------+----------------------------------\n");

  for (int m = 0; m < n_modes; m++) {
    nr_pbch_set_ce_mode(modes[m]);
    int pass = 0;
    char details[256] = "";
    size_t dpos = 0;

    for (int ch = 0; ch < max_bursts; ch++) {
      c16_t *chunk_ptr[1] = {&iq_all[ch * effective_len]};
      UE_nr_rxtx_proc_t proc = {0};
      nr_gscn_info_t gscnInfo[MAX_GSCN_BAND] = {0};
      gscnInfo[0].ssbFirstSC = ssb_sc_offset;
      gscnInfo[0].ssRef = (double)dl_freq_hz;

      UE->target_Nid_cell = target_pci;
      UE->common_vars.freq_offset = 0;
      nr_initial_sync_t ret = nr_initial_sync(&proc, UE, effective_len, chunk_ptr, gscnInfo, 1);

      if (ret.cell_detected) {
        pass++;
        int ssb_off = compute_ssb_offset_in_chunk(fp, ret.rx_offset, UE->symbol_offset);
        dpos += (size_t)snprintf(details + dpos,
                                 sizeof(details) - dpos,
                                 "[B%d:OK pci=%d ssb=%d hf=%d cfo=%d] ",
                                 ch,
                                 fp->Nid_cell,
                                 fp->ssb_index,
                                 fp->half_frame_bit,
                                 UE->common_vars.freq_offset);

        if (!bursts[ch].valid && ssb_off >= 0
            && ssb_off + 4 * (fp->ofdm_symbol_size + fp->nb_prefix_samples) + fp->nb_prefix_samples <= effective_len) {
          bursts[ch].valid = true;
          bursts[ch].ssb_offset = ssb_off;
          bursts[ch].nid_cell = (uint16_t)fp->Nid_cell;
          bursts[ch].ssb_index = (uint8_t)fp->ssb_index;
          bursts[ch].n_hf = (fp->Lmax == 4) ? (uint8_t)(fp->half_frame_bit & 1) : 0;
          bursts[ch].freq_offset = UE->common_vars.freq_offset;
        }
      } else {
        dpos += (size_t)snprintf(details + dpos, sizeof(details) - dpos, "[B%d:FAIL] ", ch);
      }
    }
    printf("%-20s | %4d/%-5d | %7.2f%% | %s\n",
           nr_pbch_ce_mode_name(modes[m]),
           pass,
           max_bursts,
           100.0 * (double)pass / (double)max_bursts,
           details);
  }

  int valid_bursts = 0;
  for (int ch = 0; ch < max_bursts; ch++) {
    if (bursts[ch].valid)
      valid_bursts++;
  }

  if (n_trials > 0 && valid_bursts > 0) {
    const int win_len = fp->nb_prefix_samples + 4 * (fp->ofdm_symbol_size + fp->nb_prefix_samples);
    c16_t *clean_win[16] = {NULL};
    for (int ch = 0; ch < max_bursts; ch++) {
      if (!bursts[ch].valid)
        continue;
      clean_win[ch] = malloc16((size_t)win_len * sizeof(c16_t));
      apply_cfo_comp(&iq_all[ch * effective_len + bursts[ch].ssb_offset],
                     clean_win[ch],
                     win_len,
                     (double)bursts[ch].freq_offset,
                     fs_hz);
      __attribute__((aligned(32))) c16_t rxF_clean[3][1][fp->ofdm_symbol_size];
      extract_ssb_pbch_freq(fp, clean_win[ch], rxF_clean);
      bursts[ch].p_ssb_re = measure_ssb_pbch_re_power(fp, rxF_clean, ssb_sc_offset);
    }

    printf("\n[Stage 2] Paired Synced-PBCH AWGN Sweep on Real Commercial SSB (%d valid burst(s), %d trials/burst/SNR)\n",
           valid_bursts,
           n_trials);
    printf("%-8s | %-12s | %-12s | %-12s | %-12s | %-12s | %-12s | %-12s | %-12s\n",
           "SNR(dB)",
           "FIR",
           "YeDNN",
           "SP-v2-L1",
           "SP-v2-L2",
           "MLP-Mixer",
           "SpecDelay",
           "PhaseHyb",
           "U1WienerDC");
    printf("---------+--------------+--------------+--------------+--------------+--------------+--------------+--------------+-------------\n");

    c16_t *noisy_win = malloc16((size_t)win_len * sizeof(c16_t));
    for (double snr = snr0; snr <= snr1 + 1e-6; snr += snr_step) {
      int pass_cnt[NR_PBCH_CE_NUM_MODES] = {0};
      int total_cnt = valid_bursts * n_trials;

      for (int ch = 0; ch < max_bursts; ch++) {
        if (!bursts[ch].valid)
          continue;
        const double sigma2 = bursts[ch].p_ssb_re * pow(10.0, -snr / 10.0);
        const double sigma_1d = sqrt(sigma2 / 2.0);
        UE_nr_rxtx_proc_t proc = {0};

        for (int tr = 0; tr < n_trials; tr++) {
          for (int i = 0; i < win_len; i++) {
            noisy_win[i].r = sat_i16((double)clean_win[ch][i].r + sigma_1d * gaussdouble(0.0, 1.0));
            noisy_win[i].i = sat_i16((double)clean_win[ch][i].i + sigma_1d * gaussdouble(0.0, 1.0));
          }
          __attribute__((aligned(32))) c16_t rxF_pbch[3][1][fp->ofdm_symbol_size];
          extract_ssb_pbch_freq(fp, noisy_win, rxF_pbch);

          for (int m = 0; m < n_modes; m++) {
            nr_pbch_set_ce_mode(modes[m]);
            int dec_rc = decode_pbch_from_rxdataF(fp,
                                                  &proc,
                                                  bursts[ch].nid_cell,
                                                  bursts[ch].ssb_index,
                                                  bursts[ch].n_hf,
                                                  ssb_sc_offset,
                                                  rxF_pbch);
            if (dec_rc == 0)
              pass_cnt[m]++;
          }
        }
      }

      printf("%7.1f  | %5d/%-6d | %5d/%-6d | %5d/%-6d | %5d/%-6d | %5d/%-6d | %5d/%-6d | %5d/%-6d | %5d/%-6d\n",
             snr,
             pass_cnt[0],
             total_cnt,
             pass_cnt[1],
             total_cnt,
             pass_cnt[2],
             total_cnt,
             pass_cnt[3],
             total_cnt,
             pass_cnt[4],
             total_cnt,
             pass_cnt[5],
             total_cnt,
             pass_cnt[6],
             total_cnt,
             pass_cnt[7],
             total_cnt);
      printf("         | (%6.2f%%)    | (%6.2f%%)    | (%6.2f%%)    | (%6.2f%%)    | (%6.2f%%)    | (%6.2f%%)    | (%6.2f%%)    | (%6.2f%%)\n",
             100.0 * pass_cnt[0] / total_cnt,
             100.0 * pass_cnt[1] / total_cnt,
             100.0 * pass_cnt[2] / total_cnt,
             100.0 * pass_cnt[3] / total_cnt,
             100.0 * pass_cnt[4] / total_cnt,
             100.0 * pass_cnt[5] / total_cnt,
             100.0 * pass_cnt[6] / total_cnt,
             100.0 * pass_cnt[7] / total_cnt);
      fflush(stdout);
    }
    free(noisy_win);

    if (run_full_sync_sweep) {
      printf("\n[Stage 3] Paired Full Initial-Sync (PSS+SSS+PBCH) AWGN Sweep (%d valid burst(s), %d trials/burst/SNR)\n",
             valid_bursts,
             n_trials);
      printf("%-8s | %-12s | %-12s | %-12s | %-12s | %-12s | %-12s | %-12s | %-12s\n",
             "SNR(dB)",
             "FIR",
             "YeDNN",
             "SP-v2-L1",
             "SP-v2-L2",
             "MLP-Mixer",
             "SpecDelay",
             "PhaseHyb",
             "U1WienerDC");
      printf("---------+--------------+--------------+--------------+--------------+--------------+--------------+--------------+-------------\n");

      c16_t *noisy_chunk = malloc16((size_t)effective_len * sizeof(c16_t));
      for (double snr = snr0; snr <= snr1 + 1e-6; snr += snr_step) {
        int pass_cnt[NR_PBCH_CE_NUM_MODES] = {0};
        int total_cnt = valid_bursts * n_trials;

        for (int ch = 0; ch < max_bursts; ch++) {
          if (!bursts[ch].valid)
            continue;
          const c16_t *clean_chunk = &iq_all[ch * effective_len];
          const double sigma2 = bursts[ch].p_ssb_re * pow(10.0, -snr / 10.0);
          const double sigma_1d = sqrt(sigma2 / 2.0);
          UE_nr_rxtx_proc_t proc = {0};
          nr_gscn_info_t gscnInfo[MAX_GSCN_BAND] = {0};
          gscnInfo[0].ssbFirstSC = ssb_sc_offset;
          gscnInfo[0].ssRef = (double)dl_freq_hz;

          for (int tr = 0; tr < n_trials; tr++) {
            for (int i = 0; i < effective_len; i++) {
              noisy_chunk[i].r = sat_i16((double)clean_chunk[i].r + sigma_1d * gaussdouble(0.0, 1.0));
              noisy_chunk[i].i = sat_i16((double)clean_chunk[i].i + sigma_1d * gaussdouble(0.0, 1.0));
            }
            c16_t *in_ptr[1] = {noisy_chunk};
            for (int m = 0; m < n_modes; m++) {
              nr_pbch_set_ce_mode(modes[m]);
              UE->target_Nid_cell = target_pci;
              nr_initial_sync_t ret = nr_initial_sync(&proc, UE, effective_len, in_ptr, gscnInfo, 1);
              if (ret.cell_detected)
                pass_cnt[m]++;
            }
          }
        }

        printf("%7.1f  | %5d/%-6d | %5d/%-6d | %5d/%-6d | %5d/%-6d | %5d/%-6d | %5d/%-6d | %5d/%-6d | %5d/%-6d\n",
               snr,
               pass_cnt[0],
               total_cnt,
               pass_cnt[1],
               total_cnt,
               pass_cnt[2],
               total_cnt,
               pass_cnt[3],
               total_cnt,
               pass_cnt[4],
               total_cnt,
               pass_cnt[5],
               total_cnt,
               pass_cnt[6],
               total_cnt,
               pass_cnt[7],
               total_cnt);
        printf("         | (%6.2f%%)    | (%6.2f%%)    | (%6.2f%%)    | (%6.2f%%)    | (%6.2f%%)    | (%6.2f%%)    | (%6.2f%%)    | (%6.2f%%)\n",
               100.0 * pass_cnt[0] / total_cnt,
               100.0 * pass_cnt[1] / total_cnt,
               100.0 * pass_cnt[2] / total_cnt,
               100.0 * pass_cnt[3] / total_cnt,
               100.0 * pass_cnt[4] / total_cnt,
               100.0 * pass_cnt[5] / total_cnt,
               100.0 * pass_cnt[6] / total_cnt,
               100.0 * pass_cnt[7] / total_cnt);
        fflush(stdout);
      }
      free(noisy_chunk);
    }

    for (int ch = 0; ch < max_bursts; ch++)
      free(clean_win[ch]);
  }

  if (bench_iters > 0 && valid_bursts > 0) {
    int first_b = -1;
    for (int ch = 0; ch < max_bursts; ch++) {
      if (bursts[ch].valid) {
        first_b = ch;
        break;
      }
    }
    if (first_b >= 0) {
      const int win_len = fp->nb_prefix_samples + 4 * (fp->ofdm_symbol_size + fp->nb_prefix_samples);
      c16_t *win_clean = malloc16((size_t)win_len * sizeof(c16_t));
      apply_cfo_comp(&iq_all[first_b * effective_len + bursts[first_b].ssb_offset],
                     win_clean,
                     win_len,
                     (double)bursts[first_b].freq_offset,
                     fs_hz);
      __attribute__((aligned(32))) c16_t rxF_bench[3][1][fp->ofdm_symbol_size];
      extract_ssb_pbch_freq(fp, win_clean, rxF_bench);
      UE_nr_rxtx_proc_t proc = {0};

      const int warmup = (bench_iters / 10 > 50) ? (bench_iters / 10) : 50;
      uint64_t *ce_ns = malloc((size_t)bench_iters * sizeof(uint64_t));
      uint64_t *full_ns = malloc((size_t)bench_iters * sizeof(uint64_t));

      printf("\n[Stage 4] OAI Wrapper Latency Microbenchmark (PCI=%u ssb=%u N_FFT=%d, warmup=%d iters=%d)\n",
             bursts[first_b].nid_cell,
             bursts[first_b].ssb_index,
             fp->ofdm_symbol_size,
             warmup,
             bench_iters);
      printf("%-20s | %-28s | %-28s\n",
             "CE Mode",
             "CE Only us (mean / p95 / max)",
             "CE+LLR+Polar us (mean / p95 / max)");
      printf("---------------------+------------------------------+-----------------------------------\n");

      for (int m = 0; m < n_modes; m++) {
        nr_pbch_set_ce_mode(modes[m]);
        const int estimateSz = fp->ofdm_symbol_size;
        __attribute__((aligned(32))) c16_t dl_ch_estimates_pbch[3][1][estimateSz];
        int16_t pbch_e_rx[NR_POLAR_PBCH_E];
        fapiPbch_t result = {0};
        int hfb = 0, dec_ssb_idx = 0, sym_off = 0;

        for (int i = 0; i < warmup; i++) {
          decode_pbch_from_rxdataF(fp,
                                   &proc,
                                   bursts[first_b].nid_cell,
                                   bursts[first_b].ssb_index,
                                   bursts[first_b].n_hf,
                                   ssb_sc_offset,
                                   rxF_bench);
        }

        uint64_t ce_sum = 0;
        uint64_t full_sum = 0;
        for (int i = 0; i < bench_iters; i++) {
          uint64_t t0 = now_ns();
          if (nr_pbch_use_yednn()) {
            nr_pbch_channel_estimation_yednn(fp,
                                             dl_ch_estimates_pbch,
                                             bursts[first_b].ssb_index,
                                             bursts[first_b].n_hf,
                                             ssb_sc_offset,
                                             rxF_bench,
                                             bursts[first_b].nid_cell);
          } else {
            for (int s = 0; s < 3; s++) {
              nr_pbch_channel_estimation(fp,
                                         NULL,
                                         dl_ch_estimates_pbch[s][0],
                                         &proc,
                                         s,
                                         bursts[first_b].ssb_index,
                                         bursts[first_b].n_hf,
                                         ssb_sc_offset,
                                         rxF_bench[s][0],
                                         false,
                                         bursts[first_b].nid_cell);
            }
          }
          uint64_t t1 = now_ns();
          uint8_t log2_maxh = 0;
          for (int s = 0; s < 3; s++) {
            nr_generate_pbch_llr(NULL,
                                 &proc,
                                 fp,
                                 s + 1,
                                 bursts[first_b].ssb_index,
                                 bursts[first_b].nid_cell,
                                 ssb_sc_offset,
                                 rxF_bench[s],
                                 dl_ch_estimates_pbch[s],
                                 pbch_e_rx,
                                 &log2_maxh);
          }
          nr_pbch_decode(NULL,
                         fp,
                         &proc,
                         bursts[first_b].ssb_index,
                         bursts[first_b].nid_cell,
                         pbch_e_rx,
                         &hfb,
                         &dec_ssb_idx,
                         &sym_off,
                         &result);
          uint64_t t2 = now_ns();

          ce_ns[i] = t1 - t0;
          full_ns[i] = t2 - t0;
          ce_sum += ce_ns[i];
          full_sum += full_ns[i];
        }

        qsort(ce_ns, (size_t)bench_iters, sizeof(uint64_t), cmp_u64);
        qsort(full_ns, (size_t)bench_iters, sizeof(uint64_t), cmp_u64);
        const int p95_idx = (bench_iters * 95) / 100;
        printf("%-20s | %6.2f / %6.2f / %6.2f      | %6.2f / %6.2f / %6.2f\n",
               nr_pbch_ce_mode_name(modes[m]),
               (double)ce_sum / ((double)bench_iters * 1000.0),
               (double)ce_ns[p95_idx] / 1000.0,
               (double)ce_ns[bench_iters - 1] / 1000.0,
               (double)full_sum / ((double)bench_iters * 1000.0),
               (double)full_ns[p95_idx] / 1000.0,
               (double)full_ns[bench_iters - 1] / 1000.0);
      }
      free(ce_ns);
      free(full_ns);
      free(win_clean);
    }
  }

  free(iq_all);
  term_nr_ue_signal(UE);
  free(UE);
  loader_reset();
  logTerm();
  return 0;
}
