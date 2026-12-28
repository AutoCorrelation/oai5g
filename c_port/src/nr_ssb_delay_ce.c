/*
 * nr_ssb_delay_ce.c
 *
 * Pure Linux C11 implementation of U1WienerDC-OAI-Lite 5G NR SSB PBCH DM-RS
 * Delay-Subspace channel estimator (zero external deps beyond -lm, zero malloc in hot path).
 */

#include "nr_ssb_delay_ce.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__AVX2__) && defined(__FMA__)
#include <immintrin.h>
#define NR_SSB_DCE_USE_AVX2 1
#else
#define NR_SSB_DCE_USE_AVX2 0
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* =========================================================================
 * Scalar math helpers (numerically safe across full float32 range)
 * ========================================================================= */

static inline float dce_lrelu(float x) {
    return (x >= 0.0f) ? x : (NR_SSB_DCE_LRELU_SLOPE * x);
}

static inline float dce_sigmoid(float x) {
    if (x >= 0.0f) {
        return 1.0f / (1.0f + expf(-x));
    }
    float e = expf(x);
    return e / (1.0f + e);
}

static inline float dce_softplus(float x) {
    if (x > 20.0f) return x;
    if (x < -20.0f) return expf(x);
    return log1pf(expf(x));
}

static inline float dce_clamp(float x, float lo, float hi) {
    if (x < lo) return lo;
    if (x > hi) return hi;
    return x;
}

static inline int16_t dce_float_to_s16_sat(float x) {
    float r = roundf(x);
    if (r > 32767.0f) return 32767;
    if (r < -32768.0f) return -32768;
    return (int16_t)r;
}

#if NR_SSB_DCE_USE_AVX2
static inline float dce_hsum256_ps(__m256 v) {
    __m128 hi = _mm256_extractf128_ps(v, 1);
    __m128 lo = _mm256_castps256_ps128(v);
    __m128 s = _mm_add_ps(lo, hi);
    __m128 sh = _mm_movehdup_ps(s);
    s = _mm_add_ps(s, sh);
    sh = _mm_movehl_ps(s, s);
    s = _mm_add_ss(s, sh);
    return _mm_cvtss_f32(s);
}

static inline __m256 dce_lrelu_ps(__m256 x) {
    /* Valid for 0 < slope < 1: max(x, slope * x) == (x >= 0 ? x : slope * x). */
    const __m256 s = _mm256_set1_ps(NR_SSB_DCE_LRELU_SLOPE);
    return _mm256_max_ps(x, _mm256_mul_ps(x, s));
}

static inline __m256 dce_exp_ps(__m256 x) {
    const __m256 exp_hi = _mm256_set1_ps(88.3762626647949f);
    const __m256 exp_lo = _mm256_set1_ps(-88.3762626647949f);
    const __m256 log2e  = _mm256_set1_ps(1.44269504088896341f);
    const __m256 ln2_hi = _mm256_set1_ps(0.693359375f);
    const __m256 ln2_lo = _mm256_set1_ps(-2.12194440e-4f);
    const __m256 c0     = _mm256_set1_ps(1.9875691500e-4f);
    const __m256 c1     = _mm256_set1_ps(1.3981999507e-3f);
    const __m256 c2     = _mm256_set1_ps(8.3334519073e-3f);
    const __m256 c3     = _mm256_set1_ps(4.1665795894e-2f);
    const __m256 c4     = _mm256_set1_ps(1.6666665459e-1f);
    const __m256 c5     = _mm256_set1_ps(5.0000001201e-1f);
    const __m256 one    = _mm256_set1_ps(1.0f);

    x = _mm256_min_ps(_mm256_max_ps(x, exp_lo), exp_hi);
    __m256 fx = _mm256_round_ps(_mm256_mul_ps(x, log2e), _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
    x = _mm256_fnmadd_ps(fx, ln2_hi, x);
    x = _mm256_fnmadd_ps(fx, ln2_lo, x);

    __m256 x2 = _mm256_mul_ps(x, x);
    __m256 y = _mm256_fmadd_ps(c0, x, c1);
    y = _mm256_fmadd_ps(y, x, c2);
    y = _mm256_fmadd_ps(y, x, c3);
    y = _mm256_fmadd_ps(y, x, c4);
    y = _mm256_fmadd_ps(y, x, c5);
    y = _mm256_fmadd_ps(y, x2, _mm256_add_ps(x, one));

    __m256i emm0 = _mm256_cvtps_epi32(fx);
    emm0 = _mm256_add_epi32(emm0, _mm256_set1_epi32(127));
    emm0 = _mm256_slli_epi32(emm0, 23);
    return _mm256_mul_ps(y, _mm256_castsi256_ps(emm0));
}

static inline __m256 dce_tanh_ps(__m256 x) {
    const __m256 sign_mask = _mm256_set1_ps(-0.0f);
    const __m256 one       = _mm256_set1_ps(1.0f);
    const __m256 neg_two   = _mm256_set1_ps(-2.0f);
    const __m256 max_ax    = _mm256_set1_ps(9.0f);

    __m256 sign = _mm256_and_ps(x, sign_mask);
    __m256 ax = _mm256_min_ps(_mm256_andnot_ps(sign_mask, x), max_ax);
    __m256 e = dce_exp_ps(_mm256_mul_ps(neg_two, ax));
    __m256 t = _mm256_div_ps(_mm256_sub_ps(one, e), _mm256_add_ps(one, e));
    return _mm256_or_ps(t, sign);
}

static inline void dce_deinterleave_3d(
    const float *src_r, const float *src_i, int D,
    float dst_r[3][NR_SSB_DCE_MAX_D], float dst_i[3][NR_SSB_DCE_MAX_D]
) {
    for (int d = 0; d < D; ++d) {
        dst_r[0][d] = src_r[d * 3 + 0]; dst_i[0][d] = src_i[d * 3 + 0];
        dst_r[1][d] = src_r[d * 3 + 1]; dst_i[1][d] = src_i[d * 3 + 1];
        dst_r[2][d] = src_r[d * 3 + 2]; dst_i[2][d] = src_i[d * 3 + 2];
    }
}
#endif /* NR_SSB_DCE_USE_AVX2 */

/* =========================================================================
 * Iterative radix-2 Cooley-Tukey unnormalized IFFT (matches torch.fft.ifft * N)
 *   X[k] = sum_{n=0}^{N-1} x[n] * exp(+j * 2*pi*k*n / N)
 * ========================================================================= */

#if NR_SSB_DCE_USE_AVX2
/* Precomputed radix-2 IFFT tables (initialized in nr_ssb_delay_ce_init_from_buffer). */
static uint16_t g_bitrev128[128];
static uint16_t g_bitrev256[256];
static float    g_tw128_r[128], g_tw128_i[128];
static float    g_tw256_r[256], g_tw256_i[256];
static int      g_dce_fft_ready = 0;

static void dce_init_fft_tables(void) {
    if (g_dce_fft_ready) return;
    for (int i = 0; i < 128; ++i) {
        int r = 0;
        for (int b = 0; b < 7; ++b) r = (r << 1) | ((i >> b) & 1);
        g_bitrev128[i] = (uint16_t)r;
    }
    for (int i = 0; i < 256; ++i) {
        int r = 0;
        for (int b = 0; b < 8; ++b) r = (r << 1) | ((i >> b) & 1);
        g_bitrev256[i] = (uint16_t)r;
    }
    /* Stage offset: half = 1, 2, 4, ... stored at tw[half + k]. */
    for (int half = 1; half < 128; half <<= 1) {
        double step = 2.0 * M_PI / (double)(half * 2);
        for (int k = 0; k < half; ++k) {
            double ang = step * (double)k;
            g_tw128_r[half + k] = (float)cos(ang);
            g_tw128_i[half + k] = (float)sin(ang);
        }
    }
    for (int half = 1; half < 256; half <<= 1) {
        double step = 2.0 * M_PI / (double)(half * 2);
        for (int k = 0; k < half; ++k) {
            double ang = step * (double)k;
            g_tw256_r[half + k] = (float)cos(ang);
            g_tw256_i[half + k] = (float)sin(ang);
        }
    }
    g_dce_fft_ready = 1;
}

static void dce_ifft_unnorm_pow2(float *re, float *im, int n) {
    if (!g_dce_fft_ready) dce_init_fft_tables();
    const uint16_t *br = (n == 128) ? g_bitrev128 : g_bitrev256;
    const float *tw_r  = (n == 128) ? g_tw128_r  : g_tw256_r;
    const float *tw_i  = (n == 128) ? g_tw128_i  : g_tw256_i;

    for (int i = 0; i < n; ++i) {
        int j = br[i];
        if (i < j) {
            float tr = re[i]; re[i] = re[j]; re[j] = tr;
            float ti = im[i]; im[i] = im[j]; im[j] = ti;
        }
    }

    /* half = 1 (tw = 1 + 0j) */
    for (int i = 0; i < n; i += 2) {
        float ur = re[i], ui = im[i];
        float vr = re[i + 1], vi = im[i + 1];
        re[i] = ur + vr; im[i] = ui + vi;
        re[i + 1] = ur - vr; im[i + 1] = ui - vi;
    }

    /* half = 2, 4 */
    for (int half = 2; half < 8 && half < n; half <<= 1) {
        int len = half << 1;
        const float *wr_p = tw_r + half;
        const float *wi_p = tw_i + half;
        for (int i = 0; i < n; i += len) {
            for (int k = 0; k < half; ++k) {
                int i1 = i + k, i2 = i1 + half;
                float wr = wr_p[k], wi = wi_p[k];
                float ur = re[i1], ui = im[i1];
                float vr = re[i2] * wr - im[i2] * wi;
                float vi = re[i2] * wi + im[i2] * wr;
                re[i1] = ur + vr; im[i1] = ui + vi;
                re[i2] = ur - vr; im[i2] = ui - vi;
            }
        }
    }

    /* half >= 8: vectorized 8-wide AVX2 butterfly */
    for (int half = 8; half < n; half <<= 1) {
        int len = half << 1;
        const float *wr_p = tw_r + half;
        const float *wi_p = tw_i + half;
        for (int i = 0; i < n; i += len) {
            for (int k = 0; k < half; k += 8) {
                int i1 = i + k, i2 = i1 + half;
                __m256 wr = _mm256_loadu_ps(wr_p + k);
                __m256 wi = _mm256_loadu_ps(wi_p + k);
                __m256 ur = _mm256_loadu_ps(re + i1);
                __m256 ui = _mm256_loadu_ps(im + i1);
                __m256 xr = _mm256_loadu_ps(re + i2);
                __m256 xi = _mm256_loadu_ps(im + i2);
                __m256 vr = _mm256_fnmadd_ps(xi, wi, _mm256_mul_ps(xr, wr));
                __m256 vi = _mm256_fmadd_ps(xr, wi, _mm256_mul_ps(xi, wr));
                _mm256_storeu_ps(re + i1, _mm256_add_ps(ur, vr));
                _mm256_storeu_ps(im + i1, _mm256_add_ps(ui, vi));
                _mm256_storeu_ps(re + i2, _mm256_sub_ps(ur, vr));
                _mm256_storeu_ps(im + i2, _mm256_sub_ps(ui, vi));
            }
        }
    }
}
#else
static void dce_ifft_unnorm_pow2(float *re, float *im, int n) {
    /* Bit-reversal permutation */
    int j = 0;
    for (int i = 1; i < n; ++i) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            float tr = re[i]; re[i] = re[j]; re[j] = tr;
            float ti = im[i]; im[i] = im[j]; im[j] = ti;
        }
    }

    for (int len = 2; len <= n; len <<= 1) {
        int half = len >> 1;
        double ang = 2.0 * M_PI / (double)len;
        float wlen_r = (float)cos(ang);
        float wlen_i = (float)sin(ang);
        for (int i = 0; i < n; i += len) {
            float wr = 1.0f, wi = 0.0f;
            for (int k = 0; k < half; ++k) {
                int i1 = i + k;
                int i2 = i1 + half;
                float ur = re[i1], ui = im[i1];
                float vr = re[i2] * wr - im[i2] * wi;
                float vi = re[i2] * wi + im[i2] * wr;
                re[i1] = ur + vr;
                im[i1] = ui + vi;
                re[i2] = ur - vr;
                im[i2] = ui - vi;
                float nwr = wr * wlen_r - wi * wlen_i;
                float nwi = wr * wlen_i + wi * wlen_r;
                wr = nwr;
                wi = nwi;
            }
        }
    }
}
#endif

/* =========================================================================
 * Weight sizing, binding, loading, and cleanup
 * ========================================================================= */

static size_t dce_operator_floats(uint32_t D, uint32_t r0, uint32_t r1) {
    return (size_t)(
        2u * D * 60u +        /* F0_adj */
        2u * D * 24u +        /* F1_adj */
        2u * D * r0 + r0 +    /* Q0_r, lam0_r */
        2u * D * r1 + r1 +    /* Q1_r, lam1_r */
        2u * 4u * 240u * D +  /* F_syn[4] */
        60u                   /* hann_win */
    );
}

static size_t dce_block_floats(uint32_t C, uint32_t G) {
    uint32_t inv = 38u + C;
    return (size_t)(
        24u * 12u + 24u + 3u * 24u + 3u +  /* dc.mu_net */
        2u * C * 9u +                      /* in_proj */
        2u * C * 5u +                      /* dw_d1 */
        2u * C * 5u +                      /* dw_d2 */
        2u * C * C +                       /* pw */
        G * inv + G +                      /* gate.in_proj */
        G * 5u + G +                       /* gate.dw1 */
        G * G + G +                        /* gate.pw1 */
        G * 3u + G +                       /* gate.dw2 */
        G * (2u * G) + G +                 /* gate.pw2 */
        (2u * C + 6u) * G + (2u * C + 6u) +/* gate.out_proj */
        2u * 3u * C                        /* out_proj */
    );
}

size_t nr_ssb_delay_ce_expected_floats(
    uint32_t D,
    uint32_t r0,
    uint32_t r1,
    uint32_t num_layers,
    uint32_t d_latent,
    uint32_t c_gate
) {
    size_t ops = dce_operator_floats(D, r0, r1);
    size_t glob = (size_t)(
        24u * 12u + 24u + 2u * 24u + 2u +  /* align_gate_net */
        24u * 12u + 24u + 2u * 24u + 2u +  /* init_mu_net */
        2u * d_latent * 6u                 /* stem_z */
    );
    return ops + glob + (size_t)num_layers * dce_block_floats(d_latent, c_gate);
}

static const float *bind_block(
    nr_ssb_delay_ce_block_w_t *blk,
    const float *p,
    uint32_t C,
    uint32_t G
) {
    uint32_t inv = 38u + C;
    blk->dc_mu0_w   = p; p += 24u * 12u;
    blk->dc_mu0_b   = p; p += 24u;
    blk->dc_mu2_w   = p; p += 3u * 24u;
    blk->dc_mu2_b   = p; p += 3u;

    blk->in_wr      = p; p += C * 9u;
    blk->in_wi      = p; p += C * 9u;
    blk->dw1_wr     = p; p += C * 5u;
    blk->dw1_wi     = p; p += C * 5u;
    blk->dw2_wr     = p; p += C * 5u;
    blk->dw2_wi     = p; p += C * 5u;
    blk->pw_wr      = p; p += C * C;
    blk->pw_wi      = p; p += C * C;

    blk->gate_in_w  = p; p += G * inv;
    blk->gate_in_b  = p; p += G;
    blk->gate_dw1_w = p; p += G * 5u;
    blk->gate_dw1_b = p; p += G;
    blk->gate_pw1_w = p; p += G * G;
    blk->gate_pw1_b = p; p += G;
    blk->gate_dw2_w = p; p += G * 3u;
    blk->gate_dw2_b = p; p += G;
    blk->gate_pw2_w = p; p += G * (2u * G);
    blk->gate_pw2_b = p; p += G;
    blk->gate_out_w = p; p += (2u * C + 6u) * G;
    blk->gate_out_b = p; p += (2u * C + 6u);

    blk->out_wr     = p; p += 3u * C;
    blk->out_wi     = p; p += 3u * C;
    return p;
}

int nr_ssb_delay_ce_init_from_buffer(
    nr_ssb_delay_ce_model_t *model,
    const nr_ssb_delay_ce_bin_header_t *hdr,
    const float *weights_buf,
    size_t num_floats
) {
    if (!model || !hdr || !weights_buf) return -1;
    if (hdr->magic != NR_SSB_DCE_BIN_MAGIC || hdr->version != NR_SSB_DCE_BIN_VERSION) return -2;
    if (hdr->num_delays == 0 || hdr->num_delays > NR_SSB_DCE_MAX_D) return -3;
    if (hdr->r0 == 0 || hdr->r0 > NR_SSB_DCE_MAX_R || hdr->r1 == 0 || hdr->r1 > NR_SSB_DCE_MAX_R) return -4;
    if (hdr->num_layers == 0 || hdr->num_layers > NR_SSB_DCE_MAX_LAYERS) return -5;
    if (hdr->d_latent == 0 || hdr->d_latent > NR_SSB_DCE_MAX_C) return -6;
    if (hdr->c_gate == 0 || hdr->c_gate > NR_SSB_DCE_MAX_G) return -7;
    if ((uint32_t)(hdr->d_max - hdr->d_min) != hdr->num_delays) return -8;

    size_t expected = nr_ssb_delay_ce_expected_floats(
        hdr->num_delays, hdr->r0, hdr->r1, hdr->num_layers, hdr->d_latent, hdr->c_gate
    );
    if (num_floats != expected || (size_t)hdr->num_floats != expected) return -9;

    memset(model, 0, sizeof(*model));
    model->d_min = hdr->d_min;
    model->d_max = hdr->d_max;
    model->D = hdr->num_delays;
    model->r0 = hdr->r0;
    model->r1 = hdr->r1;
    model->num_layers = hdr->num_layers;
    model->d_latent = hdr->d_latent;
    model->c_gate = hdr->c_gate;
    model->n_fft = hdr->n_fft;
    model->blob = weights_buf;
    model->num_floats = num_floats;

    uint32_t D = model->D, r0 = model->r0, r1 = model->r1;
    const float *p = weights_buf;

    model->F0_adj_r = p; p += (size_t)D * 60u;
    model->F0_adj_i = p; p += (size_t)D * 60u;
    model->F1_adj_r = p; p += (size_t)D * 24u;
    model->F1_adj_i = p; p += (size_t)D * 24u;
    model->Q0_r_re  = p; p += (size_t)D * r0;
    model->Q0_r_im  = p; p += (size_t)D * r0;
    model->lam0_r   = p; p += r0;
    model->Q1_r_re  = p; p += (size_t)D * r1;
    model->Q1_r_im  = p; p += (size_t)D * r1;
    model->lam1_r   = p; p += r1;
    model->F_syn_re = p; p += (size_t)4u * 240u * D;
    model->F_syn_im = p; p += (size_t)4u * 240u * D;
    model->hann_win = p; p += 60u;

    model->align0_w   = p; p += 24u * 12u;
    model->align0_b   = p; p += 24u;
    model->align2_w   = p; p += 2u * 24u;
    model->align2_b   = p; p += 2u;
    model->init_mu0_w = p; p += 24u * 12u;
    model->init_mu0_b = p; p += 24u;
    model->init_mu2_w = p; p += 2u * 24u;
    model->init_mu2_b = p; p += 2u;
    model->stem_wr    = p; p += (size_t)model->d_latent * 6u;
    model->stem_wi    = p; p += (size_t)model->d_latent * 6u;

    for (uint32_t l = 0; l < model->num_layers; ++l) {
        p = bind_block(&model->blocks[l], p, model->d_latent, model->c_gate);
    }
    if ((size_t)(p - weights_buf) != expected) return -10;
#if NR_SSB_DCE_USE_AVX2
    dce_init_fft_tables();
#endif
    return 0;
}

int nr_ssb_delay_ce_load_bin(nr_ssb_delay_ce_model_t *model, const char *filepath) {
    if (!model || !filepath) return -1;
    FILE *fp = fopen(filepath, "rb");
    if (!fp) return -2;

    nr_ssb_delay_ce_bin_header_t hdr;
    if (fread(&hdr, sizeof(hdr), 1, fp) != 1) {
        fclose(fp);
        return -3;
    }
    if (hdr.magic != NR_SSB_DCE_BIN_MAGIC || hdr.version != NR_SSB_DCE_BIN_VERSION) {
        fclose(fp);
        return -4;
    }
    size_t expected = nr_ssb_delay_ce_expected_floats(
        hdr.num_delays, hdr.r0, hdr.r1, hdr.num_layers, hdr.d_latent, hdr.c_gate
    );
    if ((size_t)hdr.num_floats != expected) {
        fclose(fp);
        return -5;
    }
    float *buf = (float *)malloc(expected * sizeof(float));
    if (!buf) {
        fclose(fp);
        return -6;
    }
    if (fread(buf, sizeof(float), expected, fp) != expected) {
        free(buf);
        fclose(fp);
        return -7;
    }
    fclose(fp);

    int rc = nr_ssb_delay_ce_init_from_buffer(model, &hdr, buf, expected);
    if (rc != 0) {
        free(buf);
        return rc;
    }
    model->owned_blob = buf;
    return 0;
}

void nr_ssb_delay_ce_free(nr_ssb_delay_ce_model_t *model) {
    if (!model) return;
    if (model->owned_blob) {
        free(model->owned_blob);
    }
    memset(model, 0, sizeof(*model));
}

/* =========================================================================
 * Self-contained 3GPP TS 38.211 §7.4.1.4.1 PBCH DM-RS generator
 * ========================================================================= */

void nr_ssb_dce_generate_pbch_dmrs(
    uint16_t pci,
    uint8_t ibar_ssb,
    float dmrs_re[NR_SSB_DCE_NPILOTS],
    float dmrs_im[NR_SSB_DCE_NPILOTS]
) {
    const uint32_t Nc = 1600u;
    const uint32_t len = 2u * NR_SSB_DCE_NPILOTS;
    const uint32_t total = Nc + len;
    const uint32_t c_init =
        ((uint32_t)1u << 11) * (uint32_t)(ibar_ssb + 1u) * (uint32_t)(pci / 4u + 1u)
        + ((uint32_t)1u << 6) * (uint32_t)(ibar_ssb + 1u)
        + (uint32_t)(pci % 4u);

    uint32_t x1 = 1u;
    uint32_t x2 = c_init & 0x7FFFFFFFu;
    const float inv_sqrt2 = 0.7071067811865475244f;

    uint8_t c_bits[2 * NR_SSB_DCE_NPILOTS];
    for (uint32_t n = 0; n < total; ++n) {
        uint32_t b1 = x1 & 1u;
        uint32_t b2 = x2 & 1u;
        if (n >= Nc) {
            c_bits[n - Nc] = (uint8_t)(b1 ^ b2);
        }
        uint32_t new1 = (x1 ^ (x1 >> 3)) & 1u;
        uint32_t new2 = (x2 ^ (x2 >> 1) ^ (x2 >> 2) ^ (x2 >> 3)) & 1u;
        x1 = (x1 >> 1) | (new1 << 30);
        x2 = (x2 >> 1) | (new2 << 30);
    }
    for (int i = 0; i < NR_SSB_DCE_NPILOTS; ++i) {
        dmrs_re[i] = inv_sqrt2 * (1.0f - 2.0f * (float)c_bits[2 * i]);
        dmrs_im[i] = inv_sqrt2 * (1.0f - 2.0f * (float)c_bits[2 * i + 1]);
    }
}

/* =========================================================================
 * Small dense / MLP helpers
 * ========================================================================= */

static void mlp_12_24_out(
    const float x[12],
    const float *w0, const float *b0,
    const float *w2, const float *b2,
    float *out, int out_dim
) {
    float h[24];
#if NR_SSB_DCE_USE_AVX2
    const __m256 xv0 = _mm256_loadu_ps(x);
    const __m128 xv1 = _mm_loadu_ps(x + 8);
    for (int o = 0; o < 24; ++o) {
        const float *row = w0 + o * 12;
        __m256 acc0 = _mm256_mul_ps(_mm256_loadu_ps(row), xv0);
        __m128 acc1 = _mm_mul_ps(_mm_loadu_ps(row + 8), xv1);
        __m128 s = _mm_add_ps(_mm_add_ps(_mm256_castps256_ps128(acc0), _mm256_extractf128_ps(acc0, 1)), acc1);
        s = _mm_add_ps(s, _mm_movehdup_ps(s));
        s = _mm_add_ss(s, _mm_movehl_ps(s, s));
        h[o] = dce_lrelu(b0[o] + _mm_cvtss_f32(s));
    }
    const __m256 hv0 = _mm256_loadu_ps(h);
    const __m256 hv1 = _mm256_loadu_ps(h + 8);
    const __m256 hv2 = _mm256_loadu_ps(h + 16);
    for (int o = 0; o < out_dim; ++o) {
        const float *row = w2 + o * 24;
        __m256 acc = _mm256_mul_ps(_mm256_loadu_ps(row), hv0);
        acc = _mm256_fmadd_ps(_mm256_loadu_ps(row + 8), hv1, acc);
        acc = _mm256_fmadd_ps(_mm256_loadu_ps(row + 16), hv2, acc);
        out[o] = b2[o] + dce_hsum256_ps(acc);
    }
#else
    for (int o = 0; o < 24; ++o) {
        float acc = b0[o];
        const float *row = w0 + o * 12;
        for (int i = 0; i < 12; ++i) acc += row[i] * x[i];
        h[o] = dce_lrelu(acc);
    }
    for (int o = 0; o < out_dim; ++o) {
        float acc = b2[o];
        const float *row = w2 + o * 24;
        for (int i = 0; i < 24; ++i) acc += row[i] * h[i];
        out[o] = acc;
    }
#endif
}

/* =========================================================================
 * Low-rank eigen-HQS & residual helpers
 * ========================================================================= */

/* g_eig[r] = sum_d Q_r[d, r]^* * g[d]  (matches g @ Q_rh.T) */
static void proj_to_eig(
    const float *gr, const float *gi,
    const float *Qr, const float *Qi,
    int D, int R,
    float *er, float *ei
) {
#if NR_SSB_DCE_USE_AVX2
    for (int r = 0; r < R; ++r) {
        er[r] = 0.0f;
        ei[r] = 0.0f;
    }
    for (int d = 0; d < D; ++d) {
        const __m256 xr = _mm256_set1_ps(gr[d]);
        const __m256 xi = _mm256_set1_ps(gi[d]);
        const float *qr_row = Qr + d * R;
        const float *qi_row = Qi + d * R;
        int r = 0;
        for (; r + 8 <= R; r += 8) {
            __m256 qr = _mm256_loadu_ps(qr_row + r);
            __m256 qi = _mm256_loadu_ps(qi_row + r);
            __m256 ar = _mm256_loadu_ps(er + r);
            __m256 ai = _mm256_loadu_ps(ei + r);
            /* conj(Q): ar += xr*qr + xi*qi, ai += xi*qr - xr*qi */
            ar = _mm256_fmadd_ps(xr, qr, ar);
            ar = _mm256_fmadd_ps(xi, qi, ar);
            ai = _mm256_fmadd_ps(xi, qr, ai);
            ai = _mm256_fnmadd_ps(xr, qi, ai);
            _mm256_storeu_ps(er + r, ar);
            _mm256_storeu_ps(ei + r, ai);
        }
        const float sxr = gr[d], sxi = gi[d];
        for (; r < R; ++r) {
            float qr = qr_row[r], qi = qi_row[r];
            er[r] += sxr * qr + sxi * qi;
            ei[r] += sxi * qr - sxr * qi;
        }
    }
#else
    for (int r = 0; r < R; ++r) {
        float ar = 0.0f, ai = 0.0f;
        for (int d = 0; d < D; ++d) {
            float qr = Qr[d * R + r];
            float qi = -Qi[d * R + r]; /* conj(Q_r[d, r]) */
            float xr = gr[d], xi = gi[d];
            ar += xr * qr - xi * qi;
            ai += xr * qi + xi * qr;
        }
        er[r] = ar;
        ei[r] = ai;
    }
#endif
}

/* out[d] = sum_r Q_r[d, r] * e[r]  (matches e @ Q_r.T) */
static void proj_from_eig(
    const float *er, const float *ei,
    const float *Qr, const float *Qi,
    int D, int R,
    float *outr, float *outi
) {
#if NR_SSB_DCE_USE_AVX2
    for (int d = 0; d < D; ++d) {
        const float *qr_row = Qr + d * R;
        const float *qi_row = Qi + d * R;
        __m256 ar = _mm256_setzero_ps();
        __m256 ai = _mm256_setzero_ps();
        int r = 0;
        for (; r + 8 <= R; r += 8) {
            __m256 qr = _mm256_loadu_ps(qr_row + r);
            __m256 qi = _mm256_loadu_ps(qi_row + r);
            __m256 xr = _mm256_loadu_ps(er + r);
            __m256 xi = _mm256_loadu_ps(ei + r);
            ar = _mm256_fmadd_ps(xr, qr, ar);
            ar = _mm256_fnmadd_ps(xi, qi, ar);
            ai = _mm256_fmadd_ps(xr, qi, ai);
            ai = _mm256_fmadd_ps(xi, qr, ai);
        }
        float sar = dce_hsum256_ps(ar);
        float sai = dce_hsum256_ps(ai);
        for (; r < R; ++r) {
            float qr = qr_row[r], qi = qi_row[r];
            float xr = er[r], xi = ei[r];
            sar += xr * qr - xi * qi;
            sai += xr * qi + xi * qr;
        }
        outr[d] = sar;
        outi[d] = sai;
    }
#else
    for (int d = 0; d < D; ++d) {
        float ar = 0.0f, ai = 0.0f;
        const float *qr_row = Qr + d * R;
        const float *qi_row = Qi + d * R;
        for (int r = 0; r < R; ++r) {
            float qr = qr_row[r], qi = qi_row[r];
            float xr = er[r], xi = ei[r];
            ar += xr * qr - xi * qi;
            ai += xr * qi + xi * qr;
        }
        outr[d] = ar;
        outi[d] = ai;
    }
#endif
}

static void fast_init_hqs(
    const nr_ssb_delay_ce_model_t *m,
    nr_ssb_delay_ce_workspace_t *ws,
    float mu0,
    float mu1
) {
    int D = (int)m->D, r0 = (int)m->r0, r1 = (int)m->r1;
    float tmp_r[NR_SSB_DCE_MAX_R], tmp_i[NR_SSB_DCE_MAX_R];
    float g0r[NR_SSB_DCE_MAX_D], g0i[NR_SSB_DCE_MAX_D];
    float g2r[NR_SSB_DCE_MAX_D], g2i[NR_SSB_DCE_MAX_D];
    float pr[NR_SSB_DCE_MAX_D], pi[NR_SSB_DCE_MAX_D];
    float g1r[NR_SSB_DCE_MAX_D], g1i[NR_SSB_DCE_MAX_D];

    for (int r = 0; r < r0; ++r) {
        float d0 = m->lam0_r[r] + mu0;
        if (d0 < 1e-6f) d0 = 1e-6f;
        tmp_r[r] = ws->eig_mf0_r[r] / d0;
        tmp_i[r] = ws->eig_mf0_i[r] / d0;
    }
    proj_from_eig(tmp_r, tmp_i, m->Q0_r_re, m->Q0_r_im, D, r0, g0r, g0i);

    for (int r = 0; r < r0; ++r) {
        float d0 = m->lam0_r[r] + mu0;
        if (d0 < 1e-6f) d0 = 1e-6f;
        tmp_r[r] = ws->eig_mf2_r[r] / d0;
        tmp_i[r] = ws->eig_mf2_i[r] / d0;
    }
    proj_from_eig(tmp_r, tmp_i, m->Q0_r_re, m->Q0_r_im, D, r0, g2r, g2i);

    for (int d = 0; d < D; ++d) {
        pr[d] = 0.5f * (g0r[d] + g2r[d]);
        pi[d] = 0.5f * (g0i[d] + g2i[d]);
    }
    float pe1r[NR_SSB_DCE_MAX_R], pe1i[NR_SSB_DCE_MAX_R];
    proj_to_eig(pr, pi, m->Q1_r_re, m->Q1_r_im, D, r1, pe1r, pe1i);
    for (int r = 0; r < r1; ++r) {
        float d1 = m->lam1_r[r] + mu1;
        if (d1 < 1e-6f) d1 = 1e-6f;
        tmp_r[r] = (ws->eig_mf1_r[r] - m->lam1_r[r] * pe1r[r]) / d1;
        tmp_i[r] = (ws->eig_mf1_i[r] - m->lam1_r[r] * pe1i[r]) / d1;
    }
    proj_from_eig(tmp_r, tmp_i, m->Q1_r_re, m->Q1_r_im, D, r1, g1r, g1i);

    for (int d = 0; d < D; ++d) {
        ws->g_cur_r[d * 3 + 0] = g0r[d];
        ws->g_cur_i[d * 3 + 0] = g0i[d];
        ws->g_cur_r[d * 3 + 1] = pr[d] + g1r[d];
        ws->g_cur_i[d * 3 + 1] = pi[d] + g1i[d];
        ws->g_cur_r[d * 3 + 2] = g2r[d];
        ws->g_cur_i[d * 3 + 2] = g2i[d];
    }
}

static void fast_hqs_dc_step(
    const nr_ssb_delay_ce_model_t *m,
    nr_ssb_delay_ce_workspace_t *ws,
    float mu0, float mu1, float blend
) {
    int D = (int)m->D, r0 = (int)m->r0, r1 = (int)m->r1;
    float gc_sym_r[NR_SSB_DCE_MAX_D] = {0}, gc_sym_i[NR_SSB_DCE_MAX_D] = {0};
    float eg_r[NR_SSB_DCE_MAX_R] = {0}, eg_i[NR_SSB_DCE_MAX_R] = {0};
    float res_r[NR_SSB_DCE_MAX_R] = {0}, res_i[NR_SSB_DCE_MAX_R] = {0};
    float step_r[NR_SSB_DCE_MAX_R] = {0}, step_i[NR_SSB_DCE_MAX_R] = {0};
    float tmp_r[NR_SSB_DCE_MAX_D], tmp_i[NR_SSB_DCE_MAX_D];
    float g0d_r[NR_SSB_DCE_MAX_D], g0d_i[NR_SSB_DCE_MAX_D];
    float g2d_r[NR_SSB_DCE_MAX_D], g2d_i[NR_SSB_DCE_MAX_D];

    /* Sym 0 */
    for (int d = 0; d < D; ++d) { gc_sym_r[d] = ws->g_cur_r[d * 3 + 0]; gc_sym_i[d] = ws->g_cur_i[d * 3 + 0]; }
    proj_to_eig(gc_sym_r, gc_sym_i, m->Q0_r_re, m->Q0_r_im, D, r0, eg_r, eg_i);
    for (int r = 0; r < r0; ++r) {
        float lam = m->lam0_r[r];
        float d0 = lam + mu0; if (d0 < 1e-6f) d0 = 1e-6f;
        res_r[r] = ws->eig_mf0_r[r] - lam * eg_r[r];
        res_i[r] = ws->eig_mf0_i[r] - lam * eg_i[r];
        step_r[r] = res_r[r] / d0;
        step_i[r] = res_i[r] / d0;
    }
    proj_from_eig(res_r, res_i, m->Q0_r_re, m->Q0_r_im, D, r0, tmp_r, tmp_i);
    for (int d = 0; d < D; ++d) { ws->u_r[d * 3 + 0] = tmp_r[d]; ws->u_i[d * 3 + 0] = tmp_i[d]; }
    proj_from_eig(step_r, step_i, m->Q0_r_re, m->Q0_r_im, D, r0, tmp_r, tmp_i);
    for (int d = 0; d < D; ++d) {
        g0d_r[d] = gc_sym_r[d] + tmp_r[d];
        g0d_i[d] = gc_sym_i[d] + tmp_i[d];
        ws->g_dc_r[d * 3 + 0] = g0d_r[d];
        ws->g_dc_i[d * 3 + 0] = g0d_i[d];
    }

    /* Sym 2 */
    for (int d = 0; d < D; ++d) { gc_sym_r[d] = ws->g_cur_r[d * 3 + 2]; gc_sym_i[d] = ws->g_cur_i[d * 3 + 2]; }
    proj_to_eig(gc_sym_r, gc_sym_i, m->Q0_r_re, m->Q0_r_im, D, r0, eg_r, eg_i);
    for (int r = 0; r < r0; ++r) {
        float lam = m->lam0_r[r];
        float d0 = lam + mu0; if (d0 < 1e-6f) d0 = 1e-6f;
        res_r[r] = ws->eig_mf2_r[r] - lam * eg_r[r];
        res_i[r] = ws->eig_mf2_i[r] - lam * eg_i[r];
        step_r[r] = res_r[r] / d0;
        step_i[r] = res_i[r] / d0;
    }
    proj_from_eig(res_r, res_i, m->Q0_r_re, m->Q0_r_im, D, r0, tmp_r, tmp_i);
    for (int d = 0; d < D; ++d) { ws->u_r[d * 3 + 2] = tmp_r[d]; ws->u_i[d * 3 + 2] = tmp_i[d]; }
    proj_from_eig(step_r, step_i, m->Q0_r_re, m->Q0_r_im, D, r0, tmp_r, tmp_i);
    for (int d = 0; d < D; ++d) {
        g2d_r[d] = gc_sym_r[d] + tmp_r[d];
        g2d_i[d] = gc_sym_i[d] + tmp_i[d];
        ws->g_dc_r[d * 3 + 2] = g2d_r[d];
        ws->g_dc_i[d * 3 + 2] = g2d_i[d];
    }

    /* Sym 1: residual uses g_cur[1]; DC uses blended prior */
    for (int d = 0; d < D; ++d) { gc_sym_r[d] = ws->g_cur_r[d * 3 + 1]; gc_sym_i[d] = ws->g_cur_i[d * 3 + 1]; }
    proj_to_eig(gc_sym_r, gc_sym_i, m->Q1_r_re, m->Q1_r_im, D, r1, eg_r, eg_i);
    for (int r = 0; r < r1; ++r) {
        float lam = m->lam1_r[r];
        res_r[r] = ws->eig_mf1_r[r] - lam * eg_r[r];
        res_i[r] = ws->eig_mf1_i[r] - lam * eg_i[r];
    }
    proj_from_eig(res_r, res_i, m->Q1_r_re, m->Q1_r_im, D, r1, tmp_r, tmp_i);
    for (int d = 0; d < D; ++d) { ws->u_r[d * 3 + 1] = tmp_r[d]; ws->u_i[d * 3 + 1] = tmp_i[d]; }

    float pr[NR_SSB_DCE_MAX_D], pi[NR_SSB_DCE_MAX_D];
    for (int d = 0; d < D; ++d) {
        pr[d] = (1.0f - blend) * gc_sym_r[d] + blend * (0.5f * (g0d_r[d] + g2d_r[d]));
        pi[d] = (1.0f - blend) * gc_sym_i[d] + blend * (0.5f * (g0d_i[d] + g2d_i[d]));
    }
    proj_to_eig(pr, pi, m->Q1_r_re, m->Q1_r_im, D, r1, eg_r, eg_i);
    for (int r = 0; r < r1; ++r) {
        float lam = m->lam1_r[r];
        float d1 = lam + mu1; if (d1 < 1e-6f) d1 = 1e-6f;
        step_r[r] = (ws->eig_mf1_r[r] - lam * eg_r[r]) / d1;
        step_i[r] = (ws->eig_mf1_i[r] - lam * eg_i[r]) / d1;
    }
    proj_from_eig(step_r, step_i, m->Q1_r_re, m->Q1_r_im, D, r1, tmp_r, tmp_i);
    for (int d = 0; d < D; ++d) {
        ws->g_dc_r[d * 3 + 1] = pr[d] + tmp_r[d];
        ws->g_dc_i[d * 3 + 1] = pi[d] + tmp_i[d];
    }
}

/* =========================================================================
 * Real 1D conv helpers on [C][D]
 * ========================================================================= */

static void real_pw_conv1d(
    const float *x, float *y,
    const float *w, const float *b,
    int in_ch, int out_ch, int D, int apply_lrelu
) {
#if NR_SSB_DCE_USE_AVX2
    for (int o = 0; o < out_ch; ++o) {
        const float *w_row = w + o * in_ch;
        const float bias = b[o];
        const __m256 vbias = _mm256_set1_ps(bias);
        float *y_row = y + o * D;
        int d = 0;
        for (; d + 32 <= D; d += 32) {
            __m256 a0 = vbias, a1 = vbias, a2 = vbias, a3 = vbias;
            for (int c = 0; c < in_ch; ++c) {
                const __m256 vw = _mm256_set1_ps(w_row[c]);
                const float *xr = x + c * D + d;
                a0 = _mm256_fmadd_ps(vw, _mm256_loadu_ps(xr),      a0);
                a1 = _mm256_fmadd_ps(vw, _mm256_loadu_ps(xr + 8),  a1);
                a2 = _mm256_fmadd_ps(vw, _mm256_loadu_ps(xr + 16), a2);
                a3 = _mm256_fmadd_ps(vw, _mm256_loadu_ps(xr + 24), a3);
            }
            if (apply_lrelu) {
                a0 = dce_lrelu_ps(a0); a1 = dce_lrelu_ps(a1);
                a2 = dce_lrelu_ps(a2); a3 = dce_lrelu_ps(a3);
            }
            _mm256_storeu_ps(y_row + d,      a0);
            _mm256_storeu_ps(y_row + d + 8,  a1);
            _mm256_storeu_ps(y_row + d + 16, a2);
            _mm256_storeu_ps(y_row + d + 24, a3);
        }
        for (; d + 8 <= D; d += 8) {
            __m256 acc = vbias;
            for (int c = 0; c < in_ch; ++c) {
                acc = _mm256_fmadd_ps(_mm256_set1_ps(w_row[c]), _mm256_loadu_ps(x + c * D + d), acc);
            }
            if (apply_lrelu) acc = dce_lrelu_ps(acc);
            _mm256_storeu_ps(y_row + d, acc);
        }
        for (; d < D; ++d) {
            float acc = bias;
            for (int c = 0; c < in_ch; ++c) {
                acc += w_row[c] * x[c * D + d];
            }
            y_row[d] = apply_lrelu ? dce_lrelu(acc) : acc;
        }
    }
#else
    for (int o = 0; o < out_ch; ++o) {
        const float *w_row = w + o * in_ch;
        float bias = b[o];
        float *y_row = y + o * D;
        for (int d = 0; d < D; ++d) {
            float acc = bias;
            for (int c = 0; c < in_ch; ++c) {
                acc += w_row[c] * x[c * D + d];
            }
            y_row[d] = apply_lrelu ? dce_lrelu(acc) : acc;
        }
    }
#endif
}

static void real_dw_conv1d(
    const float *x, float *y,
    const float *w, const float *b,
    int ch, int D, int ksize, int dilation
) {
    int pad = dilation * (ksize - 1) / 2;
#if NR_SSB_DCE_USE_AVX2
    float xpad[NR_SSB_DCE_MAX_D + 16];
    memset(xpad, 0, (size_t)(D + 2 * pad) * sizeof(float));
    for (int c = 0; c < ch; ++c) {
        memcpy(xpad + pad, x + c * D, (size_t)D * sizeof(float));
        const float *w_row = w + c * ksize;
        const float bias = b[c];
        const __m256 vbias = _mm256_set1_ps(bias);
        float *y_row = y + c * D;
        int d = 0;
        for (; d + 8 <= D; d += 8) {
            __m256 acc = vbias;
            for (int k = 0; k < ksize; ++k) {
                acc = _mm256_fmadd_ps(_mm256_set1_ps(w_row[k]), _mm256_loadu_ps(xpad + d + k * dilation), acc);
            }
            _mm256_storeu_ps(y_row + d, acc);
        }
        for (; d < D; ++d) {
            float acc = bias;
            for (int k = 0; k < ksize; ++k) {
                acc += w_row[k] * xpad[d + k * dilation];
            }
            y_row[d] = acc;
        }
    }
#else
    for (int c = 0; c < ch; ++c) {
        const float *x_row = x + c * D;
        const float *w_row = w + c * ksize;
        float bias = b[c];
        float *y_row = y + c * D;
        for (int d = 0; d < D; ++d) {
            float acc = bias;
            for (int k = 0; k < ksize; ++k) {
                int src = d + k * dilation - pad;
                if (src >= 0 && src < D) {
                    acc += w_row[k] * x_row[src];
                }
            }
            y_row[d] = acc;
        }
    }
#endif
}

/* =========================================================================
 * One U1WienerDC Block
 * ========================================================================= */

static void run_u1_wiener_dc_block(
    const nr_ssb_delay_ce_model_t *m,
    const nr_ssb_delay_ce_block_w_t *blk,
    nr_ssb_delay_ce_workspace_t *ws,
    const float ctx[NR_SSB_DCE_CTX_DIM],
    float noise_hat
) {
    int D = (int)m->D;
    int C = (int)m->d_latent;
    int G = (int)m->c_gate;
    int inv_ch = 38 + C;

    /* 1. Analytic low-rank HQS Data-Consistency */
    float mu_raw[3];
    mlp_12_24_out(ctx, blk->dc_mu0_w, blk->dc_mu0_b, blk->dc_mu2_w, blk->dc_mu2_b, mu_raw, 3);
    float n_clamped = (noise_hat > 1e-4f) ? noise_hat : 1e-4f;
    float mu0 = dce_softplus(mu_raw[0]) * n_clamped + 1e-4f;
    float mu1 = dce_softplus(mu_raw[1]) * n_clamped + 1e-4f;
    float blend = dce_sigmoid(mu_raw[2]);
    fast_hqs_dc_step(m, ws, mu0, mu1, blend);

    /* 2. Complex in_proj(9 -> C) on [g_cur, g_dc, u] + residual into Z_in */
#if NR_SSB_DCE_USE_AVX2
    float gc_r[3][NR_SSB_DCE_MAX_D], gc_i[3][NR_SSB_DCE_MAX_D];
    float gd_r[3][NR_SSB_DCE_MAX_D], gd_i[3][NR_SSB_DCE_MAX_D];
    float uu_r[3][NR_SSB_DCE_MAX_D], uu_i[3][NR_SSB_DCE_MAX_D];
    dce_deinterleave_3d(ws->g_cur_r, ws->g_cur_i, D, gc_r, gc_i);
    dce_deinterleave_3d(ws->g_dc_r,  ws->g_dc_i,  D, gd_r, gd_i);
    dce_deinterleave_3d(ws->u_r,     ws->u_i,     D, uu_r, uu_i);
    const float *in9_r[9] = { gc_r[0], gc_r[1], gc_r[2], gd_r[0], gd_r[1], gd_r[2], uu_r[0], uu_r[1], uu_r[2] };
    const float *in9_i[9] = { gc_i[0], gc_i[1], gc_i[2], gd_i[0], gd_i[1], gd_i[2], uu_i[0], uu_i[1], uu_i[2] };

    for (int c = 0; c < C; ++c) {
        const float *wr = blk->in_wr + c * 9;
        const float *wi = blk->in_wi + c * 9;
        float *zr = ws->z_r + c * D, *zi = ws->z_i + c * D;
        float *zor = ws->z_in_r + c * D, *zoi = ws->z_in_i + c * D;
        int d = 0;
        for (; d + 8 <= D; d += 8) {
            __m256 yr = _mm256_loadu_ps(zr + d);
            __m256 yi = _mm256_loadu_ps(zi + d);
            for (int k = 0; k < 9; ++k) {
                __m256 vwr = _mm256_set1_ps(wr[k]);
                __m256 vwi = _mm256_set1_ps(wi[k]);
                __m256 vxr = _mm256_loadu_ps(in9_r[k] + d);
                __m256 vxi = _mm256_loadu_ps(in9_i[k] + d);
                yr = _mm256_fmadd_ps(vwr, vxr, yr);
                yr = _mm256_fnmadd_ps(vwi, vxi, yr);
                yi = _mm256_fmadd_ps(vwi, vxr, yi);
                yi = _mm256_fmadd_ps(vwr, vxi, yi);
            }
            _mm256_storeu_ps(zor + d, yr);
            _mm256_storeu_ps(zoi + d, yi);
        }
        for (; d < D; ++d) {
            float yr = zr[d], yi = zi[d];
            for (int k = 0; k < 9; ++k) {
                yr += wr[k] * in9_r[k][d] - wi[k] * in9_i[k][d];
                yi += wi[k] * in9_r[k][d] + wr[k] * in9_i[k][d];
            }
            zor[d] = yr;
            zoi[d] = yi;
        }
    }

    /* 3. Complex RMS norm along C */
    {
        float psum[NR_SSB_DCE_MAX_D];
        for (int d = 0; d < D; ++d) psum[d] = 0.0f;
        for (int c = 0; c < C; ++c) {
            const float *zr = ws->z_in_r + c * D;
            const float *zi = ws->z_in_i + c * D;
            int d = 0;
            for (; d + 8 <= D; d += 8) {
                __m256 vr = _mm256_loadu_ps(zr + d);
                __m256 vi = _mm256_loadu_ps(zi + d);
                __m256 p = _mm256_loadu_ps(psum + d);
                p = _mm256_fmadd_ps(vr, vr, p);
                p = _mm256_fmadd_ps(vi, vi, p);
                _mm256_storeu_ps(psum + d, p);
            }
            for (; d < D; ++d) psum[d] += zr[d] * zr[d] + zi[d] * zi[d];
        }
        const float inv_c = 1.0f / (float)C;
        const __m256 vinv_c = _mm256_set1_ps(inv_c);
        const __m256 veps = _mm256_set1_ps(1e-6f);
        const __m256 vone = _mm256_set1_ps(1.0f);
        int d = 0;
        for (; d + 8 <= D; d += 8) {
            __m256 p = _mm256_fmadd_ps(_mm256_loadu_ps(psum + d), vinv_c, veps);
            _mm256_storeu_ps(psum + d, _mm256_div_ps(vone, _mm256_sqrt_ps(p)));
        }
        for (; d < D; ++d) psum[d] = 1.0f / sqrtf(psum[d] * inv_c + 1e-6f);
        for (int c = 0; c < C; ++c) {
            const float *zr = ws->z_in_r + c * D;
            const float *zi = ws->z_in_i + c * D;
            float *nr = ws->z_n_r + c * D;
            float *ni = ws->z_n_i + c * D;
            d = 0;
            for (; d + 8 <= D; d += 8) {
                __m256 vscale = _mm256_loadu_ps(psum + d);
                _mm256_storeu_ps(nr + d, _mm256_mul_ps(_mm256_loadu_ps(zr + d), vscale));
                _mm256_storeu_ps(ni + d, _mm256_mul_ps(_mm256_loadu_ps(zi + d), vscale));
            }
            for (; d < D; ++d) {
                nr[d] = zr[d] * psum[d];
                ni[d] = zi[d] * psum[d];
            }
        }
    }

    /* 4. Multi-scale complex DW convs (k=5, dil=1 + dil=2) with zero-padded stack row */
    {
        float xpr[NR_SSB_DCE_MAX_D + 8], xpi[NR_SSB_DCE_MAX_D + 8];
        memset(xpr, 0, (size_t)(D + 8) * sizeof(float));
        memset(xpi, 0, (size_t)(D + 8) * sizeof(float));
        for (int c = 0; c < C; ++c) {
            memcpy(xpr + 4, ws->z_n_r + c * D, (size_t)D * sizeof(float));
            memcpy(xpi + 4, ws->z_n_i + c * D, (size_t)D * sizeof(float));
            const float *w1r = blk->dw1_wr + c * 5, *w1i = blk->dw1_wi + c * 5;
            const float *w2r = blk->dw2_wr + c * 5, *w2i = blk->dw2_wi + c * 5;
            float *or_p = ws->z_conv_r + c * D, *oi_p = ws->z_conv_i + c * D;
            int d = 0;
            for (; d + 8 <= D; d += 8) {
                __m256 ar = _mm256_setzero_ps();
                __m256 ai = _mm256_setzero_ps();
                for (int k = 0; k < 5; ++k) {
                    __m256 x1r = _mm256_loadu_ps(xpr + 2 + d + k);
                    __m256 x1i = _mm256_loadu_ps(xpi + 2 + d + k);
                    __m256 vw1r = _mm256_set1_ps(w1r[k]);
                    __m256 vw1i = _mm256_set1_ps(w1i[k]);
                    ar = _mm256_fmadd_ps(vw1r, x1r, ar);
                    ar = _mm256_fnmadd_ps(vw1i, x1i, ar);
                    ai = _mm256_fmadd_ps(vw1i, x1r, ai);
                    ai = _mm256_fmadd_ps(vw1r, x1i, ai);

                    __m256 x2r = _mm256_loadu_ps(xpr + d + k * 2);
                    __m256 x2i = _mm256_loadu_ps(xpi + d + k * 2);
                    __m256 vw2r = _mm256_set1_ps(w2r[k]);
                    __m256 vw2i = _mm256_set1_ps(w2i[k]);
                    ar = _mm256_fmadd_ps(vw2r, x2r, ar);
                    ar = _mm256_fnmadd_ps(vw2i, x2i, ar);
                    ai = _mm256_fmadd_ps(vw2i, x2r, ai);
                    ai = _mm256_fmadd_ps(vw2r, x2i, ai);
                }
                _mm256_storeu_ps(or_p + d, ar);
                _mm256_storeu_ps(oi_p + d, ai);
            }
            for (; d < D; ++d) {
                float ar = 0.0f, ai = 0.0f;
                for (int k = 0; k < 5; ++k) {
                    float x1r = xpr[2 + d + k], x1i = xpi[2 + d + k];
                    ar += w1r[k] * x1r - w1i[k] * x1i;
                    ai += w1i[k] * x1r + w1r[k] * x1i;
                    float x2r = xpr[d + k * 2], x2i = xpi[d + k * 2];
                    ar += w2r[k] * x2r - w2i[k] * x2i;
                    ai += w2i[k] * x2r + w2r[k] * x2i;
                }
                or_p[d] = ar;
                oi_p[d] = ai;
            }
        }
    }

    /* 5. Extract strictly U(1)-invariant real delay features [38+C][D] */
    {
        const __m256 vhalf = _mm256_set1_ps(0.5f);
        const __m256 veps  = _mm256_set1_ps(1e-4f);
        for (int s = 0; s < 3; ++s) {
            int d = 0;
            for (; d + 8 <= D; d += 8) {
                __m256 vgr = _mm256_loadu_ps(gc_r[s] + d), vgi = _mm256_loadu_ps(gc_i[s] + d);
                __m256 vdr = _mm256_loadu_ps(gd_r[s] + d), vdi = _mm256_loadu_ps(gd_i[s] + d);
                __m256 vur = _mm256_loadu_ps(uu_r[s] + d), vui = _mm256_loadu_ps(uu_i[s] + d);
                _mm256_storeu_ps(ws->inv_feat + (0 + s) * D + d, _mm256_sqrt_ps(_mm256_fmadd_ps(vgr, vgr, _mm256_mul_ps(vgi, vgi))));
                _mm256_storeu_ps(ws->inv_feat + (3 + s) * D + d, _mm256_sqrt_ps(_mm256_fmadd_ps(vdr, vdr, _mm256_mul_ps(vdi, vdi))));
                _mm256_storeu_ps(ws->inv_feat + (6 + s) * D + d, _mm256_sqrt_ps(_mm256_fmadd_ps(vur, vur, _mm256_mul_ps(vui, vui))));
            }
            for (; d < D; ++d) {
                float gr = gc_r[s][d], gi = gc_i[s][d];
                float dr = gd_r[s][d], di = gd_i[s][d];
                float ur = uu_r[s][d], ui = uu_i[s][d];
                ws->inv_feat[(0 + s) * D + d] = sqrtf(gr * gr + gi * gi);
                ws->inv_feat[(3 + s) * D + d] = sqrtf(dr * dr + di * di);
                ws->inv_feat[(6 + s) * D + d] = sqrtf(ur * ur + ui * ui);
            }
            for (d = 0; d < D; ++d) {
                ws->inv_feat[(9 + s) * D + d] = logf(ws->inv_feat[(3 + s) * D + d] + 1e-4f);
            }
        }
        int d = 0;
        for (; d + 8 <= D; d += 8) {
            __m256 d0r = _mm256_loadu_ps(gd_r[0] + d), d0i = _mm256_loadu_ps(gd_i[0] + d);
            __m256 d1r = _mm256_loadu_ps(gd_r[1] + d), d1i = _mm256_loadu_ps(gd_i[1] + d);
            __m256 d2r = _mm256_loadu_ps(gd_r[2] + d), d2i = _mm256_loadu_ps(gd_i[2] + d);
            __m256 p0 = _mm256_fmadd_ps(d0r, d0r, _mm256_mul_ps(d0i, d0i));
            __m256 p1 = _mm256_fmadd_ps(d1r, d1r, _mm256_mul_ps(d1i, d1i));
            __m256 p2 = _mm256_fmadd_ps(d2r, d2r, _mm256_mul_ps(d2i, d2i));
            __m256 c20r = _mm256_fmadd_ps(d2r, d0r, _mm256_mul_ps(d2i, d0i));
            __m256 c20i = _mm256_fnmadd_ps(d2r, d0i, _mm256_mul_ps(d2i, d0r));
            __m256 c10r = _mm256_fmadd_ps(d1r, d0r, _mm256_mul_ps(d1i, d0i));
            __m256 c10i = _mm256_fnmadd_ps(d1r, d0i, _mm256_mul_ps(d1i, d0r));
            __m256 c21r = _mm256_fmadd_ps(d2r, d1r, _mm256_mul_ps(d2i, d1i));
            __m256 c21i = _mm256_fnmadd_ps(d2r, d1i, _mm256_mul_ps(d2i, d1r));
            __m256 pw02 = _mm256_fmadd_ps(vhalf, _mm256_add_ps(p0, p2), veps);
            __m256 pw01 = _mm256_fmadd_ps(vhalf, _mm256_add_ps(p0, p1), veps);
            __m256 pw12 = _mm256_fmadd_ps(vhalf, _mm256_add_ps(p1, p2), veps);
            _mm256_storeu_ps(ws->inv_feat + 12 * D + d, c20r);
            _mm256_storeu_ps(ws->inv_feat + 13 * D + d, c20i);
            _mm256_storeu_ps(ws->inv_feat + 14 * D + d, c10r);
            _mm256_storeu_ps(ws->inv_feat + 15 * D + d, c10i);
            _mm256_storeu_ps(ws->inv_feat + 16 * D + d, c21r);
            _mm256_storeu_ps(ws->inv_feat + 17 * D + d, c21i);
            _mm256_storeu_ps(ws->inv_feat + 18 * D + d, _mm256_div_ps(c20r, pw02));
            _mm256_storeu_ps(ws->inv_feat + 19 * D + d, _mm256_div_ps(c20i, pw02));
            _mm256_storeu_ps(ws->inv_feat + 20 * D + d, _mm256_div_ps(c10r, pw01));
            _mm256_storeu_ps(ws->inv_feat + 21 * D + d, _mm256_div_ps(c10i, pw01));
            _mm256_storeu_ps(ws->inv_feat + 22 * D + d, _mm256_div_ps(c21r, pw12));
            _mm256_storeu_ps(ws->inv_feat + 23 * D + d, _mm256_div_ps(c21i, pw12));
        }
        for (; d < D; ++d) {
            float d0r = gd_r[0][d], d0i = gd_i[0][d];
            float d1r = gd_r[1][d], d1i = gd_i[1][d];
            float d2r = gd_r[2][d], d2i = gd_i[2][d];
            float p0 = d0r * d0r + d0i * d0i;
            float p1 = d1r * d1r + d1i * d1i;
            float p2 = d2r * d2r + d2i * d2i;
            float c20r = d2r * d0r + d2i * d0i, c20i = d2i * d0r - d2r * d0i;
            float c10r = d1r * d0r + d1i * d0i, c10i = d1i * d0r - d1r * d0i;
            float c21r = d2r * d1r + d2i * d1i, c21i = d2i * d1r - d2r * d1i;
            float pw02 = 0.5f * (p0 + p2) + 1e-4f;
            float pw01 = 0.5f * (p0 + p1) + 1e-4f;
            float pw12 = 0.5f * (p1 + p2) + 1e-4f;
            ws->inv_feat[12 * D + d] = c20r; ws->inv_feat[13 * D + d] = c20i;
            ws->inv_feat[14 * D + d] = c10r; ws->inv_feat[15 * D + d] = c10i;
            ws->inv_feat[16 * D + d] = c21r; ws->inv_feat[17 * D + d] = c21i;
            ws->inv_feat[18 * D + d] = c20r / pw02; ws->inv_feat[19 * D + d] = c20i / pw02;
            ws->inv_feat[20 * D + d] = c10r / pw01; ws->inv_feat[21 * D + d] = c10i / pw01;
            ws->inv_feat[22 * D + d] = c21r / pw12; ws->inv_feat[23 * D + d] = c21i / pw12;
        }
        d = 0;
        for (; d + 8 <= D - 1; d += 8) {
            __m256 d0r = _mm256_loadu_ps(gd_r[0] + d), d0i = _mm256_loadu_ps(gd_i[0] + d);
            __m256 d2r = _mm256_loadu_ps(gd_r[2] + d), d2i = _mm256_loadu_ps(gd_i[2] + d);
            __m256 n0r = _mm256_loadu_ps(gd_r[0] + d + 1), n0i = _mm256_loadu_ps(gd_i[0] + d + 1);
            __m256 n2r = _mm256_loadu_ps(gd_r[2] + d + 1), n2i = _mm256_loadu_ps(gd_i[2] + d + 1);
            __m256 re0 = _mm256_fmadd_ps(n0r, d0r, _mm256_mul_ps(n0i, d0i));
            __m256 re2 = _mm256_fmadd_ps(n2r, d2r, _mm256_mul_ps(n2i, d2i));
            __m256 im0 = _mm256_fnmadd_ps(n0r, d0i, _mm256_mul_ps(n0i, d0r));
            __m256 im2 = _mm256_fnmadd_ps(n2r, d2i, _mm256_mul_ps(n2i, d2r));
            _mm256_storeu_ps(ws->inv_feat + 24 * D + d, _mm256_mul_ps(vhalf, _mm256_add_ps(re0, re2)));
            _mm256_storeu_ps(ws->inv_feat + 25 * D + d, _mm256_mul_ps(vhalf, _mm256_add_ps(im0, im2)));
        }
        for (; d < D - 1; ++d) {
            float d0r = gd_r[0][d], d0i = gd_i[0][d];
            float d2r = gd_r[2][d], d2i = gd_i[2][d];
            float n0r = gd_r[0][d + 1], n0i = gd_i[0][d + 1];
            float n2r = gd_r[2][d + 1], n2i = gd_i[2][d + 1];
            ws->inv_feat[24 * D + d] = 0.5f * ((n0r * d0r + n0i * d0i) + (n2r * d2r + n2i * d2i));
            ws->inv_feat[25 * D + d] = 0.5f * ((n0i * d0r - n0r * d0i) + (n2i * d2r - n2r * d2i));
        }
        ws->inv_feat[24 * D + (D - 1)] = 0.0f;
        ws->inv_feat[25 * D + (D - 1)] = 0.0f;

        for (int c = 0; c < C; ++c) {
            const float *zr = ws->z_in_r + c * D;
            const float *zi = ws->z_in_i + c * D;
            float *dst = ws->inv_feat + (26 + c) * D;
            d = 0;
            for (; d + 8 <= D; d += 8) {
                __m256 vr = _mm256_loadu_ps(zr + d);
                __m256 vi = _mm256_loadu_ps(zi + d);
                _mm256_storeu_ps(dst + d, _mm256_sqrt_ps(_mm256_fmadd_ps(vr, vr, _mm256_mul_ps(vi, vi))));
            }
            for (; d < D; ++d) dst[d] = sqrtf(zr[d] * zr[d] + zi[d] * zi[d]);
        }
        for (int k = 0; k < NR_SSB_DCE_CTX_DIM; ++k) {
            const __m256 vctx = _mm256_set1_ps(ctx[k]);
            float *dst = ws->inv_feat + (26 + C + k) * D;
            d = 0;
            for (; d + 8 <= D; d += 8) _mm256_storeu_ps(dst + d, vctx);
            for (; d < D; ++d) dst[d] = ctx[k];
        }
    }
#else
    for (int c = 0; c < C; ++c) {
        const float *wr = blk->in_wr + c * 9;
        const float *wi = blk->in_wi + c * 9;
        for (int d = 0; d < D; ++d) {
            float xr[9] = {
                ws->g_cur_r[d * 3 + 0], ws->g_cur_r[d * 3 + 1], ws->g_cur_r[d * 3 + 2],
                ws->g_dc_r[d * 3 + 0],  ws->g_dc_r[d * 3 + 1],  ws->g_dc_r[d * 3 + 2],
                ws->u_r[d * 3 + 0],     ws->u_r[d * 3 + 1],     ws->u_r[d * 3 + 2]
            };
            float xi[9] = {
                ws->g_cur_i[d * 3 + 0], ws->g_cur_i[d * 3 + 1], ws->g_cur_i[d * 3 + 2],
                ws->g_dc_i[d * 3 + 0],  ws->g_dc_i[d * 3 + 1],  ws->g_dc_i[d * 3 + 2],
                ws->u_i[d * 3 + 0],     ws->u_i[d * 3 + 1],     ws->u_i[d * 3 + 2]
            };
            float yr = 0.0f, yi = 0.0f;
            for (int k = 0; k < 9; ++k) {
                yr += wr[k] * xr[k] - wi[k] * xi[k];
                yi += wi[k] * xr[k] + wr[k] * xi[k];
            }
            int idx = c * D + d;
            ws->z_in_r[idx] = ws->z_r[idx] + yr;
            ws->z_in_i[idx] = ws->z_i[idx] + yi;
        }
    }

    /* 3. Complex RMS norm along C */
    for (int d = 0; d < D; ++d) {
        float psum = 0.0f;
        for (int c = 0; c < C; ++c) {
            float zr = ws->z_in_r[c * D + d];
            float zi = ws->z_in_i[c * D + d];
            psum += zr * zr + zi * zi;
        }
        float inv_rms = 1.0f / sqrtf(psum / (float)C + 1e-6f);
        for (int c = 0; c < C; ++c) {
            ws->z_n_r[c * D + d] = ws->z_in_r[c * D + d] * inv_rms;
            ws->z_n_i[c * D + d] = ws->z_in_i[c * D + d] * inv_rms;
        }
    }

    /* 4. Multi-scale complex DW convs (k=5, dil=1 + dil=2) */
    for (int c = 0; c < C; ++c) {
        const float *xr = ws->z_n_r + c * D;
        const float *xi = ws->z_n_i + c * D;
        const float *w1r = blk->dw1_wr + c * 5, *w1i = blk->dw1_wi + c * 5;
        const float *w2r = blk->dw2_wr + c * 5, *w2i = blk->dw2_wi + c * 5;
        for (int d = 0; d < D; ++d) {
            float ar = 0.0f, ai = 0.0f;
            for (int k = 0; k < 5; ++k) {
                int s1 = d + k - 2;
                if (s1 >= 0 && s1 < D) {
                    ar += w1r[k] * xr[s1] - w1i[k] * xi[s1];
                    ai += w1i[k] * xr[s1] + w1r[k] * xi[s1];
                }
                int s2 = d + k * 2 - 4;
                if (s2 >= 0 && s2 < D) {
                    ar += w2r[k] * xr[s2] - w2i[k] * xi[s2];
                    ai += w2i[k] * xr[s2] + w2r[k] * xi[s2];
                }
            }
            ws->z_conv_r[c * D + d] = ar;
            ws->z_conv_i[c * D + d] = ai;
        }
    }

    /* 5. Extract strictly U(1)-invariant real delay features [38+C][D] */
    for (int d = 0; d < D; ++d) {
        for (int s = 0; s < 3; ++s) {
            float gr = ws->g_cur_r[d * 3 + s], gi = ws->g_cur_i[d * 3 + s];
            float dr = ws->g_dc_r[d * 3 + s],  di = ws->g_dc_i[d * 3 + s];
            float ur = ws->u_r[d * 3 + s],     ui = ws->u_i[d * 3 + s];
            float md = sqrtf(dr * dr + di * di);
            ws->inv_feat[(0 + s) * D + d] = sqrtf(gr * gr + gi * gi);
            ws->inv_feat[(3 + s) * D + d] = md;
            ws->inv_feat[(6 + s) * D + d] = sqrtf(ur * ur + ui * ui);
            ws->inv_feat[(9 + s) * D + d] = logf(md + 1e-4f);
        }
        float d0r = ws->g_dc_r[d * 3 + 0], d0i = ws->g_dc_i[d * 3 + 0];
        float d1r = ws->g_dc_r[d * 3 + 1], d1i = ws->g_dc_i[d * 3 + 1];
        float d2r = ws->g_dc_r[d * 3 + 2], d2i = ws->g_dc_i[d * 3 + 2];
        float p0 = d0r * d0r + d0i * d0i;
        float p1 = d1r * d1r + d1i * d1i;
        float p2 = d2r * d2r + d2i * d2i;
        float c20r = d2r * d0r + d2i * d0i, c20i = d2i * d0r - d2r * d0i;
        float c10r = d1r * d0r + d1i * d0i, c10i = d1i * d0r - d1r * d0i;
        float c21r = d2r * d1r + d2i * d1i, c21i = d2i * d1r - d2r * d1i;
        float pw02 = 0.5f * (p0 + p2) + 1e-4f;
        float pw01 = 0.5f * (p0 + p1) + 1e-4f;
        float pw12 = 0.5f * (p1 + p2) + 1e-4f;
        ws->inv_feat[12 * D + d] = c20r; ws->inv_feat[13 * D + d] = c20i;
        ws->inv_feat[14 * D + d] = c10r; ws->inv_feat[15 * D + d] = c10i;
        ws->inv_feat[16 * D + d] = c21r; ws->inv_feat[17 * D + d] = c21i;
        ws->inv_feat[18 * D + d] = c20r / pw02; ws->inv_feat[19 * D + d] = c20i / pw02;
        ws->inv_feat[20 * D + d] = c10r / pw01; ws->inv_feat[21 * D + d] = c10i / pw01;
        ws->inv_feat[22 * D + d] = c21r / pw12; ws->inv_feat[23 * D + d] = c21i / pw12;

        if (d < D - 1) {
            float n0r = ws->g_dc_r[(d + 1) * 3 + 0], n0i = ws->g_dc_i[(d + 1) * 3 + 0];
            float n2r = ws->g_dc_r[(d + 1) * 3 + 2], n2i = ws->g_dc_i[(d + 1) * 3 + 2];
            ws->inv_feat[24 * D + d] = 0.5f * ((n0r * d0r + n0i * d0i) + (n2r * d2r + n2i * d2i));
            ws->inv_feat[25 * D + d] = 0.5f * ((n0i * d0r - n0r * d0i) + (n2i * d2r - n2r * d2i));
        } else {
            ws->inv_feat[24 * D + d] = 0.0f;
            ws->inv_feat[25 * D + d] = 0.0f;
        }
        for (int c = 0; c < C; ++c) {
            float zr = ws->z_in_r[c * D + d], zi = ws->z_in_i[c * D + d];
            ws->inv_feat[(26 + c) * D + d] = sqrtf(zr * zr + zi * zi);
        }
        for (int k = 0; k < NR_SSB_DCE_CTX_DIM; ++k) {
            ws->inv_feat[(26 + C + k) * D + d] = ctx[k];
        }
    }
#endif

    /* 6. DelayInvariantConvNet -> ws->gate_out [2*C + 6][D] */
    real_pw_conv1d(ws->inv_feat, ws->gate_h, blk->gate_in_w, blk->gate_in_b, inv_ch, G, D, 1);
    real_dw_conv1d(ws->gate_h, ws->gate_tmp, blk->gate_dw1_w, blk->gate_dw1_b, G, D, 5, 1);
    real_pw_conv1d(ws->gate_tmp, ws->gate_h2, blk->gate_pw1_w, blk->gate_pw1_b, G, G, D, 1);
    for (int i = 0; i < G * D; ++i) ws->gate_h[i] += ws->gate_h2[i];

    real_dw_conv1d(ws->gate_h, ws->gate_h2, blk->gate_dw2_w, blk->gate_dw2_b, G, D, 3, 2);
    /* Concatenate [h2, mean_pool(h2)] into gate_tmp? Use pw2 split sum to avoid 2*G buffer! */
    float pool[NR_SSB_DCE_MAX_G];
    for (int g = 0; g < G; ++g) {
        const float *row = ws->gate_h2 + g * D;
        float acc = 0.0f;
        for (int d = 0; d < D; ++d) acc += row[d];
        pool[g] = acc / (float)D;
    }
#if NR_SSB_DCE_USE_AVX2
    for (int o = 0; o < G; ++o) {
        const float *w_row = blk->gate_pw2_w + o * (2 * G);
        float p_bias = blk->gate_pw2_b[o];
        for (int g = 0; g < G; ++g) p_bias += w_row[G + g] * pool[g];
        const __m256 vpb = _mm256_set1_ps(p_bias);
        float *dst = ws->gate_tmp + o * D;
        int d = 0;
        for (; d + 32 <= D; d += 32) {
            __m256 a0 = vpb, a1 = vpb, a2 = vpb, a3 = vpb;
            for (int g = 0; g < G; ++g) {
                const __m256 vw = _mm256_set1_ps(w_row[g]);
                const float *xr = ws->gate_h2 + g * D + d;
                a0 = _mm256_fmadd_ps(vw, _mm256_loadu_ps(xr),      a0);
                a1 = _mm256_fmadd_ps(vw, _mm256_loadu_ps(xr + 8),  a1);
                a2 = _mm256_fmadd_ps(vw, _mm256_loadu_ps(xr + 16), a2);
                a3 = _mm256_fmadd_ps(vw, _mm256_loadu_ps(xr + 24), a3);
            }
            _mm256_storeu_ps(dst + d,      dce_lrelu_ps(a0));
            _mm256_storeu_ps(dst + d + 8,  dce_lrelu_ps(a1));
            _mm256_storeu_ps(dst + d + 16, dce_lrelu_ps(a2));
            _mm256_storeu_ps(dst + d + 24, dce_lrelu_ps(a3));
        }
        for (; d + 8 <= D; d += 8) {
            __m256 acc = vpb;
            for (int g = 0; g < G; ++g) {
                acc = _mm256_fmadd_ps(_mm256_set1_ps(w_row[g]), _mm256_loadu_ps(ws->gate_h2 + g * D + d), acc);
            }
            _mm256_storeu_ps(dst + d, dce_lrelu_ps(acc));
        }
        for (; d < D; ++d) {
            float acc = p_bias;
            for (int g = 0; g < G; ++g) acc += w_row[g] * ws->gate_h2[g * D + d];
            dst[d] = dce_lrelu(acc);
        }
    }
    for (int i = 0; i < G * D; ++i) ws->gate_h[i] += ws->gate_tmp[i];
    real_pw_conv1d(ws->gate_h, ws->gate_out, blk->gate_out_w, blk->gate_out_b, G, 2 * C + 6, D, 0);

    /* 7. Complex pointwise mixing (C -> C) * U(1) Wiener gate -> Z_next */
    {
        const __m256 vone = _mm256_set1_ps(1.0f);
        const __m256 vhalf = _mm256_set1_ps(0.5f);
        const __m256 vqtr = _mm256_set1_ps(0.25f);
        for (int c = 0; c < C; ++c) {
            const float *wr = blk->pw_wr + c * C;
            const float *wi = blk->pw_wi + c * C;
            float *zir = ws->z_in_r + c * D, *zii = ws->z_in_i + c * D;
            float *zor = ws->z_r + c * D, *zoi = ws->z_i + c * D;
            const float *gor = ws->gate_out + c * D;
            const float *goi = ws->gate_out + (C + c) * D;
            int d = 0;
            for (; d + 16 <= D; d += 16) {
                __m256 mr0 = _mm256_setzero_ps(), mi0 = _mm256_setzero_ps();
                __m256 mr1 = _mm256_setzero_ps(), mi1 = _mm256_setzero_ps();
                for (int k = 0; k < C; ++k) {
                    __m256 vwr = _mm256_set1_ps(wr[k]);
                    __m256 vwi = _mm256_set1_ps(wi[k]);
                    const float *xr = ws->z_conv_r + k * D + d;
                    const float *xi = ws->z_conv_i + k * D + d;
                    __m256 x0r = _mm256_loadu_ps(xr),     x0i = _mm256_loadu_ps(xi);
                    __m256 x1r = _mm256_loadu_ps(xr + 8), x1i = _mm256_loadu_ps(xi + 8);
                    mr0 = _mm256_fmadd_ps(vwr, x0r, mr0); mr0 = _mm256_fnmadd_ps(vwi, x0i, mr0);
                    mi0 = _mm256_fmadd_ps(vwi, x0r, mi0); mi0 = _mm256_fmadd_ps(vwr, x0i, mi0);
                    mr1 = _mm256_fmadd_ps(vwr, x1r, mr1); mr1 = _mm256_fnmadd_ps(vwi, x1i, mr1);
                    mi1 = _mm256_fmadd_ps(vwi, x1r, mi1); mi1 = _mm256_fmadd_ps(vwr, x1i, mi1);
                }
                __m256 gr0 = _mm256_add_ps(vone, dce_tanh_ps(_mm256_loadu_ps(gor + d)));
                __m256 gi0 = _mm256_mul_ps(vhalf, dce_tanh_ps(_mm256_loadu_ps(goi + d)));
                _mm256_storeu_ps(zor + d, _mm256_add_ps(_mm256_loadu_ps(zir + d), _mm256_fnmadd_ps(gi0, mi0, _mm256_mul_ps(gr0, mr0))));
                _mm256_storeu_ps(zoi + d, _mm256_add_ps(_mm256_loadu_ps(zii + d), _mm256_fmadd_ps(gi0, mr0, _mm256_mul_ps(gr0, mi0))));
                __m256 gr1 = _mm256_add_ps(vone, dce_tanh_ps(_mm256_loadu_ps(gor + d + 8)));
                __m256 gi1 = _mm256_mul_ps(vhalf, dce_tanh_ps(_mm256_loadu_ps(goi + d + 8)));
                _mm256_storeu_ps(zor + d + 8, _mm256_add_ps(_mm256_loadu_ps(zir + d + 8), _mm256_fnmadd_ps(gi1, mi1, _mm256_mul_ps(gr1, mr1))));
                _mm256_storeu_ps(zoi + d + 8, _mm256_add_ps(_mm256_loadu_ps(zii + d + 8), _mm256_fmadd_ps(gi1, mr1, _mm256_mul_ps(gr1, mi1))));
            }
            for (; d + 8 <= D; d += 8) {
                __m256 mr = _mm256_setzero_ps();
                __m256 mi = _mm256_setzero_ps();
                for (int k = 0; k < C; ++k) {
                    __m256 vwr = _mm256_set1_ps(wr[k]);
                    __m256 vwi = _mm256_set1_ps(wi[k]);
                    __m256 vxr = _mm256_loadu_ps(ws->z_conv_r + k * D + d);
                    __m256 vxi = _mm256_loadu_ps(ws->z_conv_i + k * D + d);
                    mr = _mm256_fmadd_ps(vwr, vxr, mr);
                    mr = _mm256_fnmadd_ps(vwi, vxi, mr);
                    mi = _mm256_fmadd_ps(vwi, vxr, mi);
                    mi = _mm256_fmadd_ps(vwr, vxi, mi);
                }
                __m256 gr = _mm256_add_ps(vone, dce_tanh_ps(_mm256_loadu_ps(gor + d)));
                __m256 gi = _mm256_mul_ps(vhalf, dce_tanh_ps(_mm256_loadu_ps(goi + d)));
                __m256 yr = _mm256_add_ps(_mm256_loadu_ps(zir + d), _mm256_fnmadd_ps(gi, mi, _mm256_mul_ps(gr, mr)));
                __m256 yi = _mm256_add_ps(_mm256_loadu_ps(zii + d), _mm256_fmadd_ps(gi, mr, _mm256_mul_ps(gr, mi)));
                _mm256_storeu_ps(zor + d, yr);
                _mm256_storeu_ps(zoi + d, yi);
            }
            for (; d < D; ++d) {
                float mr = 0.0f, mi = 0.0f;
                for (int k = 0; k < C; ++k) {
                    float xr = ws->z_conv_r[k * D + d];
                    float xi = ws->z_conv_i[k * D + d];
                    mr += wr[k] * xr - wi[k] * xi;
                    mi += wi[k] * xr + wr[k] * xi;
                }
                float gr = 1.0f + tanhf(gor[d]);
                float gi = 0.5f * tanhf(goi[d]);
                zor[d] = zir[d] + (gr * mr - gi * mi);
                zoi[d] = zii[d] + (gr * mi + gi * mr);
            }
        }

        /* 8. Direct shrinkage gate on g_dc + out_proj(Z_next) -> g_cur */
        float out_r[3][NR_SSB_DCE_MAX_D], out_i[3][NR_SSB_DCE_MAX_D];
        for (int s = 0; s < 3; ++s) {
            const float *wr = blk->out_wr + s * C;
            const float *wi = blk->out_wi + s * C;
            const float *gor = ws->gate_out + (2 * C + s) * D;
            const float *goi = ws->gate_out + (2 * C + 3 + s) * D;
            int d = 0;
            for (; d + 8 <= D; d += 8) {
                __m256 sr = _mm256_fmadd_ps(vhalf, dce_tanh_ps(_mm256_loadu_ps(gor + d)), vone);
                __m256 si = _mm256_mul_ps(vqtr, dce_tanh_ps(_mm256_loadu_ps(goi + d)));
                __m256 dr = _mm256_loadu_ps(gd_r[s] + d);
                __m256 di = _mm256_loadu_ps(gd_i[s] + d);
                __m256 or_v = _mm256_fnmadd_ps(si, di, _mm256_mul_ps(sr, dr));
                __m256 oi_v = _mm256_fmadd_ps(si, dr, _mm256_mul_ps(sr, di));
                for (int c = 0; c < C; ++c) {
                    __m256 vwr = _mm256_set1_ps(wr[c]);
                    __m256 vwi = _mm256_set1_ps(wi[c]);
                    __m256 vzr = _mm256_loadu_ps(ws->z_r + c * D + d);
                    __m256 vzi = _mm256_loadu_ps(ws->z_i + c * D + d);
                    or_v = _mm256_fmadd_ps(vwr, vzr, or_v);
                    or_v = _mm256_fnmadd_ps(vwi, vzi, or_v);
                    oi_v = _mm256_fmadd_ps(vwi, vzr, oi_v);
                    oi_v = _mm256_fmadd_ps(vwr, vzi, oi_v);
                }
                _mm256_storeu_ps(out_r[s] + d, or_v);
                _mm256_storeu_ps(out_i[s] + d, oi_v);
            }
            for (; d < D; ++d) {
                float sr = 1.0f + 0.5f * tanhf(gor[d]);
                float si = 0.25f * tanhf(goi[d]);
                float dr = gd_r[s][d], di = gd_i[s][d];
                float or_v = sr * dr - si * di;
                float oi_v = sr * di + si * dr;
                for (int c = 0; c < C; ++c) {
                    float zr = ws->z_r[c * D + d], zi = ws->z_i[c * D + d];
                    or_v += wr[c] * zr - wi[c] * zi;
                    oi_v += wi[c] * zr + wr[c] * zi;
                }
                out_r[s][d] = or_v;
                out_i[s][d] = oi_v;
            }
        }
        for (int d = 0; d < D; ++d) {
            ws->g_cur_r[d * 3 + 0] = out_r[0][d]; ws->g_cur_i[d * 3 + 0] = out_i[0][d];
            ws->g_cur_r[d * 3 + 1] = out_r[1][d]; ws->g_cur_i[d * 3 + 1] = out_i[1][d];
            ws->g_cur_r[d * 3 + 2] = out_r[2][d]; ws->g_cur_i[d * 3 + 2] = out_i[2][d];
        }
    }
#else
    for (int o = 0; o < G; ++o) {
        const float *w_row = blk->gate_pw2_w + o * (2 * G);
        float p_bias = blk->gate_pw2_b[o];
        for (int g = 0; g < G; ++g) p_bias += w_row[G + g] * pool[g];
        for (int d = 0; d < D; ++d) {
            float acc = p_bias;
            for (int g = 0; g < G; ++g) acc += w_row[g] * ws->gate_h2[g * D + d];
            ws->gate_tmp[o * D + d] = dce_lrelu(acc);
        }
    }
    for (int i = 0; i < G * D; ++i) ws->gate_h[i] += ws->gate_tmp[i];
    real_pw_conv1d(ws->gate_h, ws->gate_out, blk->gate_out_w, blk->gate_out_b, G, 2 * C + 6, D, 0);

    /* 7. Complex pointwise mixing (C -> C) * U(1) Wiener gate -> Z_next */
    for (int c = 0; c < C; ++c) {
        const float *wr = blk->pw_wr + c * C;
        const float *wi = blk->pw_wi + c * C;
        for (int d = 0; d < D; ++d) {
            float mr = 0.0f, mi = 0.0f;
            for (int k = 0; k < C; ++k) {
                float xr = ws->z_conv_r[k * D + d];
                float xi = ws->z_conv_i[k * D + d];
                mr += wr[k] * xr - wi[k] * xi;
                mi += wi[k] * xr + wr[k] * xi;
            }
            float gr = 1.0f + tanhf(ws->gate_out[c * D + d]);
            float gi = 0.5f * tanhf(ws->gate_out[(C + c) * D + d]);
            int idx = c * D + d;
            ws->z_r[idx] = ws->z_in_r[idx] + (gr * mr - gi * mi);
            ws->z_i[idx] = ws->z_in_i[idx] + (gr * mi + gi * mr);
        }
    }

    /* 8. Direct shrinkage gate on g_dc + out_proj(Z_next) -> g_cur */
    for (int d = 0; d < D; ++d) {
        for (int s = 0; s < 3; ++s) {
            float sr = 1.0f + 0.5f * tanhf(ws->gate_out[(2 * C + s) * D + d]);
            float si = 0.25f * tanhf(ws->gate_out[(2 * C + 3 + s) * D + d]);
            float dr = ws->g_dc_r[d * 3 + s], di = ws->g_dc_i[d * 3 + s];
            float gdr = sr * dr - si * di;
            float gdi = sr * di + si * dr;

            const float *wr = blk->out_wr + s * C;
            const float *wi = blk->out_wi + s * C;
            float or_v = 0.0f, oi_v = 0.0f;
            for (int c = 0; c < C; ++c) {
                float zr = ws->z_r[c * D + d], zi = ws->z_i[c * D + d];
                or_v += wr[c] * zr - wi[c] * zi;
                oi_v += wi[c] * zr + wr[c] * zi;
            }
            ws->g_cur_r[d * 3 + s] = gdr + or_v;
            ws->g_cur_i[d * 3 + s] = gdi + oi_v;
        }
    }
#endif
}

/* =========================================================================
 * Core Float32 Inference Entry Point
 * ========================================================================= */

int nr_ssb_delay_ce_estimate_from_pilots(
    const nr_ssb_delay_ce_model_t *model,
    nr_ssb_delay_ce_workspace_t *ws,
    const float rp_re[NR_SSB_DCE_NPILOTS],
    const float rp_im[NR_SSB_DCE_NPILOTS],
    uint16_t pci,
    float h_out_re[NR_SSB_DCE_GRID_SIZE],
    float h_out_im[NR_SSB_DCE_GRID_SIZE]
) {
    if (!model || !model->blob || !ws || !rp_re || !rp_im || !h_out_re || !h_out_im) {
        return -1;
    }

    const int D = (int)model->D;
    const int r0 = (int)model->r0;
    const int r1 = (int)model->r1;
    const int C = (int)model->d_latent;
    const float n_fft_f = (float)model->n_fft;

    /* 1. Exact RMS pilot power normalization */
    float p_sum = 0.0f;
    for (int i = 0; i < NR_SSB_DCE_NPILOTS; ++i) {
        p_sum += rp_re[i] * rp_re[i] + rp_im[i] * rp_im[i];
    }
    const float rms = sqrtf(p_sum / (float)NR_SSB_DCE_NPILOTS + 1e-12f);
    const float inv_rms = 1.0f / rms;
    for (int i = 0; i < NR_SSB_DCE_NPILOTS; ++i) {
        ws->rp_norm_r[i] = rp_re[i] * inv_rms;
        ws->rp_norm_i[i] = rp_im[i] * inv_rms;
    }

    /* 2. Hann-windowed 128-pt IFFT noise-tail variance */
    memset(ws->fft128_r, 0, sizeof(ws->fft128_r));
    memset(ws->fft128_i, 0, sizeof(ws->fft128_i));
    for (int i = 0; i < 60; ++i) {
        ws->fft128_r[i] = ws->rp_norm_r[i] * model->hann_win[i];
        ws->fft128_i[i] = ws->rp_norm_i[i] * model->hann_win[i];
    }
    dce_ifft_unnorm_pow2(ws->fft128_r, ws->fft128_i, 128);
    float n0 = 0.0f;
    for (int k = 45; k < 110; ++k) {
        n0 += ws->fft128_r[k] * ws->fft128_r[k] + ws->fft128_i[k] * ws->fft128_i[k];
    }
    n0 /= 65.0f;

    memset(ws->fft128_r, 0, sizeof(ws->fft128_r));
    memset(ws->fft128_i, 0, sizeof(ws->fft128_i));
    for (int i = 0; i < 60; ++i) {
        ws->fft128_r[i] = ws->rp_norm_r[84 + i] * model->hann_win[i];
        ws->fft128_i[i] = ws->rp_norm_i[84 + i] * model->hann_win[i];
    }
    dce_ifft_unnorm_pow2(ws->fft128_r, ws->fft128_i, 128);
    float n2 = 0.0f;
    for (int k = 45; k < 110; ++k) {
        n2 += ws->fft128_r[k] * ws->fft128_r[k] + ws->fft128_i[k] * ws->fft128_i[k];
    }
    n2 /= 65.0f;
    float noise_hat = 0.5f * (n0 + n2);
    if (noise_hat < 1e-6f) noise_hat = 1e-6f;

    /* 3. 3-symbol 144-pilot 256-pt bounded-CFO coherent periodogram */
    memset(ws->z0_r, 0, sizeof(ws->z0_r)); memset(ws->z0_i, 0, sizeof(ws->z0_i));
    memset(ws->z1_r, 0, sizeof(ws->z1_r)); memset(ws->z1_i, 0, sizeof(ws->z1_i));
    memset(ws->z2_r, 0, sizeof(ws->z2_r)); memset(ws->z2_i, 0, sizeof(ws->z2_i));
    for (int i = 0; i < 60; ++i) {
        ws->z0_r[i] = ws->rp_norm_r[i];      ws->z0_i[i] = ws->rp_norm_i[i];
        ws->z2_r[i] = ws->rp_norm_r[84 + i]; ws->z2_i[i] = ws->rp_norm_i[84 + i];
    }
    for (int i = 0; i < 12; ++i) {
        ws->z1_r[i]      = ws->rp_norm_r[60 + i]; ws->z1_i[i]      = ws->rp_norm_i[60 + i];
        ws->z1_r[48 + i] = ws->rp_norm_r[72 + i]; ws->z1_i[48 + i] = ws->rp_norm_i[72 + i];
    }
    dce_ifft_unnorm_pow2(ws->z0_r, ws->z0_i, 256);
    dce_ifft_unnorm_pow2(ws->z1_r, ws->z1_i, 256);
    dce_ifft_unnorm_pow2(ws->z2_r, ws->z2_i, 256);

    static const float om_deg[5] = {-16.0f, -8.0f, 0.0f, 8.0f, 16.0f};
    float ph_r[5], ph_i[5];
    for (int h = 0; h < 5; ++h) {
        float ang = om_deg[h] * ((float)M_PI / 180.0f);
        ph_r[h] = cosf(ang);
        ph_i[h] = sinf(ang);
    }

    float p_sub[NR_SSB_DCE_SEARCH_BINS];
    int best_om[NR_SSB_DCE_SEARCH_BINS];
    for (int bi = 0; bi < NR_SSB_DCE_SEARCH_BINS; ++bi) {
        int idx = (bi < 17) ? (239 + bi) : (bi - 17);
        float z0r = ws->z0_r[idx], z0i = ws->z0_i[idx];
        float z1r = ws->z1_r[idx], z1i = ws->z1_i[idx];
        float z2r = ws->z2_r[idx], z2i = ws->z2_i[idx];
        float bp = -1.0f;
        int bom = 0;
        for (int h = 0; h < 5; ++h) {
            float pr = ph_r[h], pi = ph_i[h];
            /* z0*ph + z1 + z2*conj(ph) */
            float sr = (z0r * pr - z0i * pi) + z1r + (z2r * pr + z2i * pi);
            float si = (z0r * pi + z0i * pr) + z1i + (z2i * pr - z2r * pi);
            float pw = sr * sr + si * si;
            if (pw > bp) {
                bp = pw;
                bom = h;
            }
        }
        p_sub[bi] = bp;
        best_om[bi] = bom;
    }

    int best = 0;
    float peak_val = p_sub[0];
    float p_tot_sub = 0.0f;
    for (int bi = 0; bi < NR_SSB_DCE_SEARCH_BINS; ++bi) {
        p_tot_sub += p_sub[bi];
        if (p_sub[bi] > peak_val) {
            peak_val = p_sub[bi];
            best = bi;
        }
    }
    int idx_b = (best < 17) ? (239 + best) : (best - 17);
    int idx_m = (idx_b - 1) & 255;
    int idx_p = (idx_b + 1) & 255;
    float wpr = ph_r[best_om[best]], wpi = ph_i[best_om[best]];

    int n3[3] = {idx_m, idx_b, idx_p};
    float y3[3];
    for (int t = 0; t < 3; ++t) {
        int ii = n3[t];
        float sr = (ws->z0_r[ii] * wpr - ws->z0_i[ii] * wpi) + ws->z1_r[ii] + (ws->z2_r[ii] * wpr + ws->z2_i[ii] * wpi);
        float si = (ws->z0_r[ii] * wpi + ws->z0_i[ii] * wpr) + ws->z1_i[ii] + (ws->z2_i[ii] * wpr - ws->z2_r[ii] * wpi);
        float pw = sr * sr + si * si;
        y3[t] = logf((pw > 1e-12f) ? pw : 1e-12f);
    }
    float denom = y3[0] - 2.0f * y3[1] + y3[2];
    if (denom >= -1e-6f) denom = -1e-6f;
    float delta = dce_clamp(0.5f * (y3[0] - y3[2]) / denom, -0.5f, 0.5f);
    float tau_peak = ((float)best - 17.0f + delta) * 0.5f;

    float z0br = ws->z0_r[idx_b], z0bi = ws->z0_i[idx_b];
    float z2br = ws->z2_r[idx_b], z2bi = ws->z2_i[idx_b];
    float cx_r = z2br * z0br + z2bi * z0bi;
    float cx_i = z2bi * z0br - z2br * z0bi;
    float omega_t_peak = 0.5f * atan2f(cx_i, cx_r + 1e-12f);

    /* 4. 12-dim strictly U(1)- & R_+-invariant global context */
    float p_sum_s = p_tot_sub + 1e-6f;
    float p_mean_s = p_tot_sub / (float)NR_SSB_DCE_SEARCH_BINS + 1e-6f;
    float pk_pow = 0.5f * ((z0br * z0br + z0bi * z0bi) + (z2br * z2br + z2bi * z2bi)) + 1e-6f;
    float peak_coh = dce_clamp(sqrtf(cx_r * cx_r + cx_i * cx_i) / pk_pow, 0.0f, 1.0f);

    float top3_e = 0.0f, neg_e = 0.0f, mean_pos = 0.0f;
    for (int bi = 0; bi < NR_SSB_DCE_SEARCH_BINS; ++bi) {
        if (abs(bi - best) <= 1) top3_e += p_sub[bi];
        if (bi < 17) neg_e += p_sub[bi];
        mean_pos += (p_sub[bi] / p_sum_s) * (float)bi;
    }
    float dvar = 0.0f;
    for (int bi = 0; bi < NR_SSB_DCE_SEARCH_BINS; ++bi) {
        float df = (float)bi - mean_pos;
        dvar += (p_sub[bi] / p_sum_s) * (df * df);
    }
    float delay_spread_proxy = sqrtf((dvar > 0.0f) ? dvar : 0.0f) / 10.0f;

    /* Lag-4 frequency & lag-2 temporal correlations */
    static const int seg_s[4] = {0, 60, 72, 84};
    static const int seg_n[4] = {60, 12, 12, 60};
    float cf_r = 0.0f, cf_i = 0.0f, pf = 0.0f;
    for (int g = 0; g < 4; ++g) {
        int bs = seg_s[g], nn = seg_n[g];
        for (int i = 0; i < nn - 1; ++i) {
            float ar = ws->rp_norm_r[bs + i + 1], ai = ws->rp_norm_i[bs + i + 1];
            float br = ws->rp_norm_r[bs + i],     bi = ws->rp_norm_i[bs + i];
            cf_r += ar * br + ai * bi;
            cf_i += ai * br - ar * bi;
            pf += (ar * ar + ai * ai) + (br * br + bi * bi);
        }
    }
    float lag4_cf = dce_clamp(sqrtf(cf_r * cf_r + cf_i * cf_i) / (0.5f * pf + 1e-8f), 0.0f, 1.0f);

    float ct_r = 0.0f, ct_i = 0.0f, pt = 0.0f;
    for (int i = 0; i < 60; ++i) {
        float ar = ws->rp_norm_r[84 + i], ai = ws->rp_norm_i[84 + i];
        float br = ws->rp_norm_r[i],      bi = ws->rp_norm_i[i];
        ct_r += ar * br + ai * bi;
        ct_i += ai * br - ar * bi;
        pt += (ar * ar + ai * ai) + (br * br + bi * bi);
    }
    float lag2_ct = dce_clamp(sqrtf(ct_r * ct_r + ct_i * ct_i) / (0.5f * pt + 1e-8f), 0.0f, 1.0f);

    float sig_proxy = 1.0f - noise_hat;
    if (sig_proxy < 1e-4f) sig_proxy = 1e-4f;
    float ctx[NR_SSB_DCE_CTX_DIM];
    ctx[0]  = logf(noise_hat + 1e-6f);
    ctx[1]  = logf(sig_proxy / (noise_hat + 1e-6f));
    ctx[2]  = logf(peak_val / p_mean_s + 1e-6f);
    ctx[3]  = logf(peak_val / (144.0f * noise_hat + 1e-6f) + 1e-6f);
    ctx[4]  = peak_coh;
    ctx[5]  = tau_peak / 8.0f;
    ctx[6]  = omega_t_peak / 0.3f;
    ctx[7]  = top3_e / p_sum_s;
    ctx[8]  = delay_spread_proxy;
    ctx[9]  = neg_e / p_sum_s;
    ctx[10] = lag4_cf;
    ctx[11] = lag2_ct;

    /* 5. Soft-gated coherent pilot derotation */
    float align_raw[2];
    mlp_12_24_out(ctx, model->align0_w, model->align0_b, model->align2_w, model->align2_b, align_raw, 2);
    float tau_eff = dce_sigmoid(align_raw[0]) * tau_peak;
    float omega_eff = dce_sigmoid(align_raw[1]) * omega_t_peak;

    const float two_pi_tau = (2.0f * (float)M_PI / n_fft_f) * tau_eff;
#if NR_SSB_DCE_USE_AVX2
    {
        const double step_ang = (double)two_pi_tau * 4.0;
        const double d_c = cos(step_ang), d_s = sin(step_ang);
        const double cw = cos((double)omega_eff), sw = sin((double)omega_eff);
        double ck = 1.0, sk = 0.0;
        for (int i = 0; i < 60; ++i) {
            /* ph0 = k_rel*two_pi_tau + omega_eff, ph2 = k_rel*two_pi_tau - omega_eff */
            float c0 = (float)(ck * cw - sk * sw);
            float s0 = (float)(sk * cw + ck * sw);
            ws->rp_al_r[i] = ws->rp_norm_r[i] * c0 - ws->rp_norm_i[i] * s0;
            ws->rp_al_i[i] = ws->rp_norm_r[i] * s0 + ws->rp_norm_i[i] * c0;

            float c2 = (float)(ck * cw + sk * sw);
            float s2 = (float)(sk * cw - ck * sw);
            ws->rp_al_r[84 + i] = ws->rp_norm_r[84 + i] * c2 - ws->rp_norm_i[84 + i] * s2;
            ws->rp_al_i[84 + i] = ws->rp_norm_r[84 + i] * s2 + ws->rp_norm_i[84 + i] * c2;

            if (i < 12) {
                float c1 = (float)ck, s1 = (float)sk;
                ws->rp_al_r[60 + i] = ws->rp_norm_r[60 + i] * c1 - ws->rp_norm_i[60 + i] * s1;
                ws->rp_al_i[60 + i] = ws->rp_norm_r[60 + i] * s1 + ws->rp_norm_i[60 + i] * c1;
            } else if (i >= 48) {
                float c1 = (float)ck, s1 = (float)sk;
                ws->rp_al_r[72 + (i - 48)] = ws->rp_norm_r[72 + (i - 48)] * c1 - ws->rp_norm_i[72 + (i - 48)] * s1;
                ws->rp_al_i[72 + (i - 48)] = ws->rp_norm_r[72 + (i - 48)] * s1 + ws->rp_norm_i[72 + (i - 48)] * c1;
            }
            double nck = ck * d_c - sk * d_s;
            double nsk = sk * d_c + ck * d_s;
            ck = nck;
            sk = nsk;
        }
    }

    /* 6. Exact v-invariant matched-filter projection & precomputed eigen coefficients */
    for (int d = 0; d < D; ++d) {
        const float *f0r = model->F0_adj_r + d * 60;
        const float *f0i = model->F0_adj_i + d * 60;
        __m256 va0r = _mm256_setzero_ps(), va0i = _mm256_setzero_ps();
        __m256 va2r = _mm256_setzero_ps(), va2i = _mm256_setzero_ps();
        int i = 0;
        for (; i + 8 <= 60; i += 8) {
            __m256 fr = _mm256_loadu_ps(f0r + i);
            __m256 fi = _mm256_loadu_ps(f0i + i);
            __m256 x0r = _mm256_loadu_ps(ws->rp_al_r + i);
            __m256 x0i = _mm256_loadu_ps(ws->rp_al_i + i);
            __m256 x2r = _mm256_loadu_ps(ws->rp_al_r + 84 + i);
            __m256 x2i = _mm256_loadu_ps(ws->rp_al_i + 84 + i);
            va0r = _mm256_fmadd_ps(fr, x0r, va0r); va0r = _mm256_fnmadd_ps(fi, x0i, va0r);
            va0i = _mm256_fmadd_ps(fi, x0r, va0i); va0i = _mm256_fmadd_ps(fr, x0i, va0i);
            va2r = _mm256_fmadd_ps(fr, x2r, va2r); va2r = _mm256_fnmadd_ps(fi, x2i, va2r);
            va2i = _mm256_fmadd_ps(fi, x2r, va2i); va2i = _mm256_fmadd_ps(fr, x2i, va2i);
        }
        float a0r = dce_hsum256_ps(va0r), a0i = dce_hsum256_ps(va0i);
        float a2r = dce_hsum256_ps(va2r), a2i = dce_hsum256_ps(va2i);
        for (; i < 60; ++i) {
            float fr = f0r[i], fi = f0i[i];
            a0r += fr * ws->rp_al_r[i]      - fi * ws->rp_al_i[i];
            a0i += fi * ws->rp_al_r[i]      + fr * ws->rp_al_i[i];
            a2r += fr * ws->rp_al_r[84 + i] - fi * ws->rp_al_i[84 + i];
            a2i += fi * ws->rp_al_r[84 + i] + fr * ws->rp_al_i[84 + i];
        }
        ws->g_mf_r[d * 3 + 0] = a0r; ws->g_mf_i[d * 3 + 0] = a0i;
        ws->g_mf_r[d * 3 + 2] = a2r; ws->g_mf_i[d * 3 + 2] = a2i;

        const float *f1r = model->F1_adj_r + d * 24;
        const float *f1i = model->F1_adj_i + d * 24;
        __m256 va1r = _mm256_setzero_ps(), va1i = _mm256_setzero_ps();
        for (i = 0; i < 24; i += 8) {
            __m256 fr = _mm256_loadu_ps(f1r + i);
            __m256 fi = _mm256_loadu_ps(f1i + i);
            __m256 x1r = _mm256_loadu_ps(ws->rp_al_r + 60 + i);
            __m256 x1i = _mm256_loadu_ps(ws->rp_al_i + 60 + i);
            va1r = _mm256_fmadd_ps(fr, x1r, va1r); va1r = _mm256_fnmadd_ps(fi, x1i, va1r);
            va1i = _mm256_fmadd_ps(fi, x1r, va1i); va1i = _mm256_fmadd_ps(fr, x1i, va1i);
        }
        ws->g_mf_r[d * 3 + 1] = dce_hsum256_ps(va1r);
        ws->g_mf_i[d * 3 + 1] = dce_hsum256_ps(va1i);
    }
#else
    for (int i = 0; i < 60; ++i) {
        float k_rel = 4.0f * (float)i;
        float ph0 = two_pi_tau * k_rel + omega_eff;
        float c0 = cosf(ph0), s0 = sinf(ph0);
        ws->rp_al_r[i] = ws->rp_norm_r[i] * c0 - ws->rp_norm_i[i] * s0;
        ws->rp_al_i[i] = ws->rp_norm_r[i] * s0 + ws->rp_norm_i[i] * c0;

        float ph2 = two_pi_tau * k_rel - omega_eff;
        float c2 = cosf(ph2), s2 = sinf(ph2);
        ws->rp_al_r[84 + i] = ws->rp_norm_r[84 + i] * c2 - ws->rp_norm_i[84 + i] * s2;
        ws->rp_al_i[84 + i] = ws->rp_norm_r[84 + i] * s2 + ws->rp_norm_i[84 + i] * c2;
    }
    for (int i = 0; i < 24; ++i) {
        float k_rel = (i < 12) ? (4.0f * (float)i) : (4.0f * (float)(48 + i - 12));
        float ph1 = two_pi_tau * k_rel;
        float c1 = cosf(ph1), s1 = sinf(ph1);
        ws->rp_al_r[60 + i] = ws->rp_norm_r[60 + i] * c1 - ws->rp_norm_i[60 + i] * s1;
        ws->rp_al_i[60 + i] = ws->rp_norm_r[60 + i] * s1 + ws->rp_norm_i[60 + i] * c1;
    }

    /* 6. Exact v-invariant matched-filter projection & precomputed eigen coefficients */
    for (int d = 0; d < D; ++d) {
        const float *f0r = model->F0_adj_r + d * 60;
        const float *f0i = model->F0_adj_i + d * 60;
        float a0r = 0.0f, a0i = 0.0f, a2r = 0.0f, a2i = 0.0f;
        for (int i = 0; i < 60; ++i) {
            float fr = f0r[i], fi = f0i[i];
            a0r += fr * ws->rp_al_r[i]      - fi * ws->rp_al_i[i];
            a0i += fi * ws->rp_al_r[i]      + fr * ws->rp_al_i[i];
            a2r += fr * ws->rp_al_r[84 + i] - fi * ws->rp_al_i[84 + i];
            a2i += fi * ws->rp_al_r[84 + i] + fr * ws->rp_al_i[84 + i];
        }
        ws->g_mf_r[d * 3 + 0] = a0r; ws->g_mf_i[d * 3 + 0] = a0i;
        ws->g_mf_r[d * 3 + 2] = a2r; ws->g_mf_i[d * 3 + 2] = a2i;

        const float *f1r = model->F1_adj_r + d * 24;
        const float *f1i = model->F1_adj_i + d * 24;
        float a1r = 0.0f, a1i = 0.0f;
        for (int i = 0; i < 24; ++i) {
            float fr = f1r[i], fi = f1i[i];
            a1r += fr * ws->rp_al_r[60 + i] - fi * ws->rp_al_i[60 + i];
            a1i += fi * ws->rp_al_r[60 + i] + fr * ws->rp_al_i[60 + i];
        }
        ws->g_mf_r[d * 3 + 1] = a1r; ws->g_mf_i[d * 3 + 1] = a1i;
    }
#endif

    float tmp_sr[NR_SSB_DCE_MAX_D], tmp_si[NR_SSB_DCE_MAX_D];
    for (int d = 0; d < D; ++d) { tmp_sr[d] = ws->g_mf_r[d * 3 + 0]; tmp_si[d] = ws->g_mf_i[d * 3 + 0]; }
    proj_to_eig(tmp_sr, tmp_si, model->Q0_r_re, model->Q0_r_im, D, r0, ws->eig_mf0_r, ws->eig_mf0_i);
    for (int d = 0; d < D; ++d) { tmp_sr[d] = ws->g_mf_r[d * 3 + 1]; tmp_si[d] = ws->g_mf_i[d * 3 + 1]; }
    proj_to_eig(tmp_sr, tmp_si, model->Q1_r_re, model->Q1_r_im, D, r1, ws->eig_mf1_r, ws->eig_mf1_i);
    for (int d = 0; d < D; ++d) { tmp_sr[d] = ws->g_mf_r[d * 3 + 2]; tmp_si[d] = ws->g_mf_i[d * 3 + 2]; }
    proj_to_eig(tmp_sr, tmp_si, model->Q0_r_re, model->Q0_r_im, D, r0, ws->eig_mf2_r, ws->eig_mf2_i);

    /* 7. Initial closed-form SNR-adaptive low-rank HQS solve & latent stem */
    float init_raw[2];
    mlp_12_24_out(ctx, model->init_mu0_w, model->init_mu0_b, model->init_mu2_w, model->init_mu2_b, init_raw, 2);
    float n_clamped = (noise_hat > 1e-4f) ? noise_hat : 1e-4f;
    float mu0_init = dce_softplus(init_raw[0]) * n_clamped + 1e-4f;
    float mu1_init = dce_softplus(init_raw[1]) * n_clamped + 1e-4f;
    fast_init_hqs(model, ws, mu0_init, mu1_init);

#if NR_SSB_DCE_USE_AVX2
    {
        float gm_r[3][NR_SSB_DCE_MAX_D], gm_i[3][NR_SSB_DCE_MAX_D];
        float gc_r[3][NR_SSB_DCE_MAX_D], gc_i[3][NR_SSB_DCE_MAX_D];
        dce_deinterleave_3d(ws->g_mf_r, ws->g_mf_i, D, gm_r, gm_i);
        dce_deinterleave_3d(ws->g_cur_r, ws->g_cur_i, D, gc_r, gc_i);
        const float *st6_r[6] = { gm_r[0], gm_r[1], gm_r[2], gc_r[0], gc_r[1], gc_r[2] };
        const float *st6_i[6] = { gm_i[0], gm_i[1], gm_i[2], gc_i[0], gc_i[1], gc_i[2] };
        for (int c = 0; c < C; ++c) {
            const float *wr = model->stem_wr + c * 6;
            const float *wi = model->stem_wi + c * 6;
            float *zor = ws->z_r + c * D, *zoi = ws->z_i + c * D;
            int d = 0;
            for (; d + 8 <= D; d += 8) {
                __m256 yr = _mm256_setzero_ps();
                __m256 yi = _mm256_setzero_ps();
                for (int k = 0; k < 6; ++k) {
                    __m256 vwr = _mm256_set1_ps(wr[k]);
                    __m256 vwi = _mm256_set1_ps(wi[k]);
                    __m256 vxr = _mm256_loadu_ps(st6_r[k] + d);
                    __m256 vxi = _mm256_loadu_ps(st6_i[k] + d);
                    yr = _mm256_fmadd_ps(vwr, vxr, yr);
                    yr = _mm256_fnmadd_ps(vwi, vxi, yr);
                    yi = _mm256_fmadd_ps(vwi, vxr, yi);
                    yi = _mm256_fmadd_ps(vwr, vxi, yi);
                }
                _mm256_storeu_ps(zor + d, yr);
                _mm256_storeu_ps(zoi + d, yi);
            }
            for (; d < D; ++d) {
                float yr = 0.0f, yi = 0.0f;
                for (int k = 0; k < 6; ++k) {
                    yr += wr[k] * st6_r[k][d] - wi[k] * st6_i[k][d];
                    yi += wi[k] * st6_r[k][d] + wr[k] * st6_i[k][d];
                }
                zor[d] = yr;
                zoi[d] = yi;
            }
        }
    }
#else
    for (int c = 0; c < C; ++c) {
        const float *wr = model->stem_wr + c * 6;
        const float *wi = model->stem_wi + c * 6;
        for (int d = 0; d < D; ++d) {
            float xr[6] = {
                ws->g_mf_r[d * 3 + 0], ws->g_mf_r[d * 3 + 1], ws->g_mf_r[d * 3 + 2],
                ws->g_cur_r[d * 3 + 0], ws->g_cur_r[d * 3 + 1], ws->g_cur_r[d * 3 + 2]
            };
            float xi[6] = {
                ws->g_mf_i[d * 3 + 0], ws->g_mf_i[d * 3 + 1], ws->g_mf_i[d * 3 + 2],
                ws->g_cur_i[d * 3 + 0], ws->g_cur_i[d * 3 + 1], ws->g_cur_i[d * 3 + 2]
            };
            float yr = 0.0f, yi = 0.0f;
            for (int k = 0; k < 6; ++k) {
                yr += wr[k] * xr[k] - wi[k] * xi[k];
                yi += wi[k] * xr[k] + wr[k] * xi[k];
            }
            ws->z_r[c * D + d] = yr;
            ws->z_i[c * D + d] = yi;
        }
    }
#endif

    /* 8. Iterative U1WienerDC refinement blocks */
    for (uint32_t l = 0; l < model->num_layers; ++l) {
        run_u1_wiener_dc_block(model, &model->blocks[l], ws, ctx, noise_hat);
    }

    /* 9. Exact v-dependent synthesis, phase re-rotation, and RMS rescaling (symbol-major out) */
    const int v = (int)(pci % 4u);
    const float *fs_r = model->F_syn_re + (size_t)v * 240u * (size_t)D;
    const float *fs_i = model->F_syn_im + (size_t)v * 240u * (size_t)D;
    const float neg_two_pi_tau = (-2.0f * (float)M_PI / n_fft_f) * tau_eff;

#if NR_SSB_DCE_USE_AVX2
    {
        float g_r[3][NR_SSB_DCE_MAX_D], g_i[3][NR_SSB_DCE_MAX_D];
        dce_deinterleave_3d(ws->g_cur_r, ws->g_cur_i, D, g_r, g_i);

        const double ph0_init = (double)neg_two_pi_tau * (-(double)v);
        const double d_c = cos((double)neg_two_pi_tau), d_s = sin((double)neg_two_pi_tau);
        const double cw = cos((double)omega_eff), sw = sin((double)omega_eff);
        double ck = cos(ph0_init), sk = sin(ph0_init);

        for (int k = 0; k < NR_SSB_DCE_NSC; ++k) {
            const float *fr_row = fs_r + k * D;
            const float *fi_row = fs_i + k * D;
            __m256 hr0 = _mm256_setzero_ps(), hi0 = _mm256_setzero_ps();
            __m256 hr1 = _mm256_setzero_ps(), hi1 = _mm256_setzero_ps();
            __m256 hr2 = _mm256_setzero_ps(), hi2 = _mm256_setzero_ps();
            int d = 0;
            for (; d + 8 <= D; d += 8) {
                __m256 fr = _mm256_loadu_ps(fr_row + d);
                __m256 fi = _mm256_loadu_ps(fi_row + d);
                __m256 g0r = _mm256_loadu_ps(g_r[0] + d), g0i = _mm256_loadu_ps(g_i[0] + d);
                __m256 g1r = _mm256_loadu_ps(g_r[1] + d), g1i = _mm256_loadu_ps(g_i[1] + d);
                __m256 g2r = _mm256_loadu_ps(g_r[2] + d), g2i = _mm256_loadu_ps(g_i[2] + d);
                hr0 = _mm256_fmadd_ps(fr, g0r, hr0); hr0 = _mm256_fnmadd_ps(fi, g0i, hr0);
                hi0 = _mm256_fmadd_ps(fr, g0i, hi0); hi0 = _mm256_fmadd_ps(fi, g0r, hi0);
                hr1 = _mm256_fmadd_ps(fr, g1r, hr1); hr1 = _mm256_fnmadd_ps(fi, g1i, hr1);
                hi1 = _mm256_fmadd_ps(fr, g1i, hi1); hi1 = _mm256_fmadd_ps(fi, g1r, hi1);
                hr2 = _mm256_fmadd_ps(fr, g2r, hr2); hr2 = _mm256_fnmadd_ps(fi, g2i, hr2);
                hi2 = _mm256_fmadd_ps(fr, g2i, hi2); hi2 = _mm256_fmadd_ps(fi, g2r, hi2);
            }
            float h_re[3] = { dce_hsum256_ps(hr0), dce_hsum256_ps(hr1), dce_hsum256_ps(hr2) };
            float h_im[3] = { dce_hsum256_ps(hi0), dce_hsum256_ps(hi1), dce_hsum256_ps(hi2) };
            for (; d < D; ++d) {
                float fr = fr_row[d], fi = fi_row[d];
                for (int m = 0; m < 3; ++m) {
                    h_re[m] += fr * g_r[m][d] - fi * g_i[m][d];
                    h_im[m] += fr * g_i[m][d] + fi * g_r[m][d];
                }
            }
            const float cp_m[3] = {
                (float)(ck * cw + sk * sw),
                (float)ck,
                (float)(ck * cw - sk * sw)
            };
            const float sp_m[3] = {
                (float)(sk * cw - ck * sw),
                (float)sk,
                (float)(sk * cw + ck * sw)
            };
            for (int m = 0; m < 3; ++m) {
                int dst = m * NR_SSB_DCE_NSC + k;
                h_out_re[dst] = (h_re[m] * cp_m[m] - h_im[m] * sp_m[m]) * rms;
                h_out_im[dst] = (h_re[m] * sp_m[m] + h_im[m] * cp_m[m]) * rms;
            }
            double nck = ck * d_c - sk * d_s;
            double nsk = sk * d_c + ck * d_s;
            ck = nck;
            sk = nsk;
        }
    }
#else
    for (int k = 0; k < NR_SSB_DCE_NSC; ++k) {
        const float *fr_row = fs_r + k * D;
        const float *fi_row = fs_i + k * D;
        float k_rel = (float)k - (float)v;
        float ph_k = neg_two_pi_tau * k_rel;
        for (int m = 0; m < NR_SSB_DCE_NSYM; ++m) {
            float hr = 0.0f, hi = 0.0f;
            for (int d = 0; d < D; ++d) {
                float fr = fr_row[d], fi = fi_row[d];
                float gr = ws->g_cur_r[d * 3 + m], gi = ws->g_cur_i[d * 3 + m];
                hr += fr * gr - fi * gi;
                hi += fr * gi + fi * gr;
            }
            float ph = ph_k + omega_eff * ((float)m - 1.0f);
            float cp = cosf(ph), sp = sinf(ph);
            int dst = m * NR_SSB_DCE_NSC + k;
            h_out_re[dst] = (hr * cp - hi * sp) * rms;
            h_out_im[dst] = (hr * sp + hi * cp) * rms;
        }
    }
#endif
    return 0;
}

/* =========================================================================
 * OAI c16_t 3-Symbol SSB Wrapper
 * ========================================================================= */

int nr_ssb_delay_ce_estimate_ssb_c16(
    const nr_ssb_delay_ce_model_t *model,
    nr_ssb_delay_ce_workspace_t *ws,
    const nr_ssb_dce_c16_t *const rx_ssb_sym[3],
    uint16_t pci,
    uint8_t ibar_ssb,
    float out_scale,
    nr_ssb_dce_c16_t *const dl_ch_est[3]
) {
    if (!model || !ws || !rx_ssb_sym || !dl_ch_est) return -1;
    for (int m = 0; m < 3; ++m) {
        if (!rx_ssb_sym[m] || !dl_ch_est[m]) return -2;
    }

    float dmrs_re[NR_SSB_DCE_NPILOTS], dmrs_im[NR_SSB_DCE_NPILOTS];
    nr_ssb_dce_generate_pbch_dmrs(pci, ibar_ssb, dmrs_re, dmrs_im);

    const int v = (int)(pci % 4u);
    float rp_re[NR_SSB_DCE_NPILOTS], rp_im[NR_SSB_DCE_NPILOTS];
    int p_idx = 0;

    for (int i = 0; i < 60; ++i, ++p_idx) {
        nr_ssb_dce_c16_t y = rx_ssb_sym[0][4 * i + v];
        float yr = (float)y.r, yi = (float)y.i;
        rp_re[p_idx] = yr * dmrs_re[p_idx] + yi * dmrs_im[p_idx];
        rp_im[p_idx] = yi * dmrs_re[p_idx] - yr * dmrs_im[p_idx];
    }
    for (int i = 0; i < 12; ++i, ++p_idx) {
        nr_ssb_dce_c16_t y = rx_ssb_sym[1][4 * i + v];
        float yr = (float)y.r, yi = (float)y.i;
        rp_re[p_idx] = yr * dmrs_re[p_idx] + yi * dmrs_im[p_idx];
        rp_im[p_idx] = yi * dmrs_re[p_idx] - yr * dmrs_im[p_idx];
    }
    for (int i = 0; i < 12; ++i, ++p_idx) {
        nr_ssb_dce_c16_t y = rx_ssb_sym[1][192 + 4 * i + v];
        float yr = (float)y.r, yi = (float)y.i;
        rp_re[p_idx] = yr * dmrs_re[p_idx] + yi * dmrs_im[p_idx];
        rp_im[p_idx] = yi * dmrs_re[p_idx] - yr * dmrs_im[p_idx];
    }
    for (int i = 0; i < 60; ++i, ++p_idx) {
        nr_ssb_dce_c16_t y = rx_ssb_sym[2][4 * i + v];
        float yr = (float)y.r, yi = (float)y.i;
        rp_re[p_idx] = yr * dmrs_re[p_idx] + yi * dmrs_im[p_idx];
        rp_im[p_idx] = yi * dmrs_re[p_idx] - yr * dmrs_im[p_idx];
    }

    float h_re[NR_SSB_DCE_GRID_SIZE], h_im[NR_SSB_DCE_GRID_SIZE];
    int rc = nr_ssb_delay_ce_estimate_from_pilots(model, ws, rp_re, rp_im, pci, h_re, h_im);
    if (rc != 0) return rc;

    for (int m = 0; m < 3; ++m) {
        for (int k = 0; k < NR_SSB_DCE_NSC; ++k) {
            int idx = m * NR_SSB_DCE_NSC + k;
            dl_ch_est[m][k].r = dce_float_to_s16_sat(h_re[idx] * out_scale);
            dl_ch_est[m][k].i = dce_float_to_s16_sat(h_im[idx] * out_scale);
        }
    }
    return 0;
}
