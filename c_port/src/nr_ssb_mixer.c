/*
 * nr_ssb_mixer.c
 *
 * Pure Linux C11 implementation of 5G NR SSB PBCH DM-RS neural channel estimators:
 *   - NR_SSB_MIXER_SPECTRAL_DELAY_12X3
 *   - NR_SSB_MIXER_PHASE_EQUIV_HYBRID
 *
 * Zero external library dependencies (standard C11 + libm -lm only).
 * Zero heap allocation during inference (uses caller-provided workspace).
 */

#include "nr_ssb_mixer.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__AVX2__) && defined(__FMA__)
#include <immintrin.h>
#define NR_SSB_MIXER_USE_AVX2 1
#else
#define NR_SSB_MIXER_USE_AVX2 0
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* =========================================================================
 * Precomputed 20-point orthonormal DFT twiddle table (initialized once, const)
 * ========================================================================= */

static float g_dft20_cos[NR_SSB_NRB][NR_SSB_NRB];
static float g_dft20_sin[NR_SSB_NRB][NR_SSB_NRB];
static int   g_dft20_ready = 0;

static void init_dft20_tables(void) {
    if (g_dft20_ready) {
        return;
    }
    const double scale = 1.0 / sqrt((double)NR_SSB_NRB);
    for (int k = 0; k < NR_SSB_NRB; ++k) {
        for (int n = 0; n < NR_SSB_NRB; ++n) {
            double angle = 2.0 * M_PI * (double)(k * n) / (double)NR_SSB_NRB;
            g_dft20_cos[k][n] = (float)(scale * cos(angle));
            g_dft20_sin[k][n] = (float)(scale * sin(angle));
        }
    }
    g_dft20_ready = 1;
}

/* =========================================================================
 * Scalar & math helpers
 * ========================================================================= */

static inline float lrelu_f(float x, float slope) {
    return (x >= 0.0f) ? x : (slope * x);
}

static inline float sigmoid_f(float x) {
    return 1.0f / (1.0f + expf(-x));
}

static inline float clamp_f(float x, float lo, float hi) {
    if (x < lo) return lo;
    if (x > hi) return hi;
    return x;
}

static inline int16_t float_to_s16_sat(float x) {
    float r = roundf(x);
    if (r > 32767.0f) return 32767;
    if (r < -32768.0f) return -32768;
    return (int16_t)r;
}

/* =========================================================================
 * Weight layout & parsing (exact match with scripts/export_oai_c_weights.py)
 * ========================================================================= */

static size_t spectral_block_floats(void) {
    return (size_t)(
        128 + 128 +          /* ln1_w, ln1_b */
        20 * 64 + 20 * 64 +  /* delay_w_r, delay_w_i */
        40 * 20 + 40 +       /* gate_fc1_w, gate_fc1_b */
        40 * 40 + 40 +       /* gate_fc2_w, gate_fc2_b */
        128 + 128 +          /* ln2_w, ln2_b */
        256 * 128 + 256 +    /* ch_fc1_w, ch_fc1_b */
        128 * 256 + 128      /* ch_fc2_w, ch_fc2_b */
    );
}

static size_t complex_block_floats(void) {
    return (size_t)(
        128 + 128 +          /* ln1_w, ln1_b */
        64 * 20 + 64 +       /* c1_wr, c1_br */
        64 * 20 + 64 +       /* c1_wi, c1_bi */
        20 * 64 + 20 +       /* c2_wr, c2_br */
        20 * 64 + 20 +       /* c2_wi, c2_bi */
        128 + 128 +          /* ln2_w, ln2_b */
        256 * 128 + 256 +    /* ch_fc1_w, ch_fc1_b */
        128 * 256 + 128      /* ch_fc2_w, ch_fc2_b */
    );
}

size_t nr_ssb_mixer_expected_floats(nr_ssb_mixer_arch_t arch) {
    if (arch == NR_SSB_MIXER_SPECTRAL_DELAY_12X3) {
        return (size_t)(
            128 * 2 * 12 * 3 + 128 +       /* stem conv2d (128,2,12,3) + bias */
            20 * 128 +                     /* pos_emb */
            3 * spectral_block_floats() +  /* 3 spectral delay blocks */
            128 + 128 +                    /* final norm */
            72 * 128 + 72                  /* head (72, 128) + bias */
        );
    }
    if (arch == NR_SSB_MIXER_PHASE_EQUIV_HYBRID) {
        return (size_t)(
            4 +                            /* gate_alpha_f, gate_beta_f, gate_alpha_t, gate_beta_t */
            32 * 2 * 5 * 3 + 32 +          /* stem conv0 (32,2,5,3) + bias */
            128 * 32 * 16 * 3 + 128 +      /* stem conv1 (128,32,16,3) + bias */
            20 * 128 +                     /* pos_emb */
            2 * complex_block_floats() +   /* layer 0 and layer 2 */
            1 * spectral_block_floats() +  /* layer 1 */
            128 + 128 +                    /* final norm */
            576 * 128 + 576 +              /* head_proj (576, 128) + bias */
            16 * 16 * 5 * 3 + 16 +         /* ref_conv0 (16,16,5,3) + bias */
            2 * 16 * 3 * 3 + 2             /* ref_conv1 (2,16,3,3) + bias */
        );
    }
    return 0;
}

static const float *bind_spectral_block(nr_ssb_spectral_block_w_t *blk, const float *p) {
    blk->ln1_w      = p; p += 128;
    blk->ln1_b      = p; p += 128;
    blk->delay_w_r  = p; p += 20 * 64;
    blk->delay_w_i  = p; p += 20 * 64;
    blk->gate_fc1_w = p; p += 40 * 20;
    blk->gate_fc1_b = p; p += 40;
    blk->gate_fc2_w = p; p += 40 * 40;
    blk->gate_fc2_b = p; p += 40;
    blk->ln2_w      = p; p += 128;
    blk->ln2_b      = p; p += 128;
    blk->ch_fc1_w   = p; p += 256 * 128;
    blk->ch_fc1_b   = p; p += 256;
    blk->ch_fc2_w   = p; p += 128 * 256;
    blk->ch_fc2_b   = p; p += 128;
    return p;
}

static const float *bind_complex_block(nr_ssb_complex_block_w_t *blk, const float *p) {
    blk->ln1_w    = p; p += 128;
    blk->ln1_b    = p; p += 128;
    blk->c1_wr    = p; p += 64 * 20;
    blk->c1_br    = p; p += 64;
    blk->c1_wi    = p; p += 64 * 20;
    blk->c1_bi    = p; p += 64;
    blk->c2_wr    = p; p += 20 * 64;
    blk->c2_br    = p; p += 20;
    blk->c2_wi    = p; p += 20 * 64;
    blk->c2_bi    = p; p += 20;
    blk->ln2_w    = p; p += 128;
    blk->ln2_b    = p; p += 128;
    blk->ch_fc1_w = p; p += 256 * 128;
    blk->ch_fc1_b = p; p += 256;
    blk->ch_fc2_w = p; p += 128 * 256;
    blk->ch_fc2_b = p; p += 128;
    return p;
}

int nr_ssb_mixer_init_from_buffer(
    nr_ssb_mixer_model_t *model,
    nr_ssb_mixer_arch_t arch,
    const float *weights_buf,
    size_t num_floats,
    float lrelu_slope
) {
    if (!model || !weights_buf) {
        return -1;
    }
    size_t expected = nr_ssb_mixer_expected_floats(arch);
    if (expected == 0 || num_floats != expected) {
        return -2;
    }

    init_dft20_tables();
    memset(model, 0, sizeof(*model));
    model->arch = arch;
    model->lrelu_slope = lrelu_slope;
    model->blob = weights_buf;
    model->num_floats = num_floats;

    const float *p = weights_buf;
    if (arch == NR_SSB_MIXER_SPECTRAL_DELAY_12X3) {
        model->stem_conv0_w = p; p += 128 * 2 * 12 * 3;
        model->stem_conv0_b = p; p += 128;
        model->pos_emb      = p; p += 20 * 128;
        p = bind_spectral_block(&model->spec_blk[0], p);
        p = bind_spectral_block(&model->spec_blk[1], p);
        p = bind_spectral_block(&model->spec_blk[2], p);
        model->final_ln_w   = p; p += 128;
        model->final_ln_b   = p; p += 128;
        model->head_w       = p; p += 72 * 128;
        model->head_b       = p; p += 72;
    } else {
        model->gate_alpha_f = *p++;
        model->gate_beta_f  = *p++;
        model->gate_alpha_t = *p++;
        model->gate_beta_t  = *p++;
        model->stem_conv0_w = p; p += 32 * 2 * 5 * 3;
        model->stem_conv0_b = p; p += 32;
        model->stem_conv1_w = p; p += 128 * 32 * 16 * 3;
        model->stem_conv1_b = p; p += 128;
        model->pos_emb      = p; p += 20 * 128;
        p = bind_complex_block(&model->comp_blk[0], p);
        p = bind_spectral_block(&model->spec_blk[0], p);
        p = bind_complex_block(&model->comp_blk[1], p);
        model->final_ln_w   = p; p += 128;
        model->final_ln_b   = p; p += 128;
        model->head_w       = p; p += 576 * 128;
        model->head_b       = p; p += 576;
        model->ref_conv0_w  = p; p += 16 * 16 * 5 * 3;
        model->ref_conv0_b  = p; p += 16;
        model->ref_conv1_w  = p; p += 2 * 16 * 3 * 3;
        model->ref_conv1_b  = p; p += 2;
    }

    if ((size_t)(p - weights_buf) != expected) {
        return -3;
    }
    return 0;
}

int nr_ssb_mixer_load_bin(nr_ssb_mixer_model_t *model, const char *filepath) {
    if (!model || !filepath) {
        return -1;
    }
    FILE *fp = fopen(filepath, "rb");
    if (!fp) {
        return -2;
    }

    nr_ssb_mixer_bin_header_t hdr;
    if (fread(&hdr, sizeof(hdr), 1, fp) != 1) {
        fclose(fp);
        return -3;
    }
    if (hdr.magic != NR_SSB_MIXER_BIN_MAGIC || hdr.version != NR_SSB_MIXER_BIN_VERSION) {
        fclose(fp);
        return -4;
    }
    nr_ssb_mixer_arch_t arch = (nr_ssb_mixer_arch_t)hdr.arch;
    size_t expected = nr_ssb_mixer_expected_floats(arch);
    if (expected == 0 || (size_t)hdr.num_floats != expected) {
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

    int rc = nr_ssb_mixer_init_from_buffer(model, arch, buf, expected, hdr.lrelu_slope);
    if (rc != 0) {
        free(buf);
        return rc;
    }
    model->owned_blob = buf;
    return 0;
}

void nr_ssb_mixer_free(nr_ssb_mixer_model_t *model) {
    if (!model) {
        return;
    }
    if (model->owned_blob) {
        free(model->owned_blob);
    }
    memset(model, 0, sizeof(*model));
}

/* =========================================================================
 * 3GPP TS 38.211 §5.2.1 & §7.4.1.4.1 PBCH DM-RS Gold Sequence Generator
 * ========================================================================= */

void nr_ssb_generate_pbch_dmrs(
    uint16_t pci,
    uint8_t ibar_ssb,
    float dmrs_re[NR_SSB_NPILOTS],
    float dmrs_im[NR_SSB_NPILOTS]
) {
    const int n_c = 1600;
    const int len = 2 * NR_SSB_NPILOTS; /* 288 */
    const int total = n_c + len;

    uint8_t x1[1600 + 288];
    uint8_t x2[1600 + 288];

    memset(x1, 0, 31);
    x1[0] = 1;

    uint32_t c_init = ((1u << 11) * ((uint32_t)ibar_ssb + 1u) * ((uint32_t)(pci / 4u) + 1u))
                    + ((1u << 6) * ((uint32_t)ibar_ssb + 1u))
                    + (uint32_t)(pci % 4u);

    for (int n = 0; n < 31; ++n) {
        x2[n] = (uint8_t)((c_init >> n) & 1u);
    }
    for (int n = 0; n < total - 31; ++n) {
        x1[n + 31] = (uint8_t)(x1[n + 3] ^ x1[n]);
        x2[n + 31] = (uint8_t)(x2[n + 3] ^ x2[n + 2] ^ x2[n + 1] ^ x2[n]);
    }

    const float inv_sqrt2 = 0.7071067811865475244f;
    for (int i = 0; i < NR_SSB_NPILOTS; ++i) {
        uint8_t c0 = (uint8_t)(x1[n_c + 2 * i] ^ x2[n_c + 2 * i]);
        uint8_t c1 = (uint8_t)(x1[n_c + 2 * i + 1] ^ x2[n_c + 2 * i + 1]);
        dmrs_re[i] = inv_sqrt2 * (c0 ? -1.0f : 1.0f);
        dmrs_im[i] = inv_sqrt2 * (c1 ? -1.0f : 1.0f);
    }
}

/* =========================================================================
 * Exact 2D Linear Interpolation (boundary_mode="hold")
 * Matches src/baselines/estimators.py::LS2DLinearEstimator
 * ========================================================================= */

static void interp_1d_segment_hold(
    const float *p_re,
    const float *p_im,
    int n_pilots,
    int k_first_pilot,
    int k_start,
    int k_end,
    int sym_m,
    float grid_out[2 * NR_SSB_GRID_SIZE]
) {
    float *re_plane = grid_out;
    float *im_plane = grid_out + NR_SSB_GRID_SIZE;
    const int k_last_pilot = k_first_pilot + 4 * (n_pilots - 1);

    for (int k = k_start; k < k_end; ++k) {
        float vr, vi;
        if (k <= k_first_pilot) {
            vr = p_re[0];
            vi = p_im[0];
        } else if (k >= k_last_pilot) {
            vr = p_re[n_pilots - 1];
            vi = p_im[n_pilots - 1];
        } else {
            int rel = k - k_first_pilot;
            int idx = rel >> 2;
            int rem = rel & 3;
            float alpha = 0.25f * (float)rem;
            float w0 = 1.0f - alpha;
            vr = w0 * p_re[idx] + alpha * p_re[idx + 1];
            vi = w0 * p_im[idx] + alpha * p_im[idx + 1];
        }
        re_plane[k * NR_SSB_NSYM + sym_m] = vr;
        im_plane[k * NR_SSB_NSYM + sym_m] = vi;
    }
}

void nr_ssb_ls2d_interpolate(
    const float rp_re[NR_SSB_NPILOTS],
    const float rp_im[NR_SSB_NPILOTS],
    uint16_t pci,
    float grid_out[2 * NR_SSB_GRID_SIZE]
) {
    const int v = (int)(pci % 4u);
    /* Symbol 0 (SSB sym 1): 60 pilots at k = 4*i + v */
    interp_1d_segment_hold(rp_re + 0,  rp_im + 0,  60, v,       0,   240, 0, grid_out);
    /* Symbol 1 (SSB sym 2) left: 12 pilots at k = 4*i + v */
    interp_1d_segment_hold(rp_re + 60, rp_im + 60, 12, v,       0,   48,  1, grid_out);
    /* Symbol 1 (SSB sym 2) right: 12 pilots at k = 192 + 4*i + v */
    interp_1d_segment_hold(rp_re + 72, rp_im + 72, 12, 192 + v, 192, 240, 1, grid_out);
    /* Symbol 2 (SSB sym 3): 60 pilots at k = 4*i + v */
    interp_1d_segment_hold(rp_re + 84, rp_im + 84, 60, v,       0,   240, 2, grid_out);

    /* Symbol 1 central SSS hole [48..191]: temporal average of symbols 0 and 2 */
    float *re_plane = grid_out;
    float *im_plane = grid_out + NR_SSB_GRID_SIZE;
    for (int k = 48; k < 192; ++k) {
        int base = k * NR_SSB_NSYM;
        re_plane[base + 1] = 0.5f * (re_plane[base + 0] + re_plane[base + 2]);
        im_plane[base + 1] = 0.5f * (im_plane[base + 0] + im_plane[base + 2]);
    }
}

/* =========================================================================
 * Neural Network Primitives (exact float32 match with PyTorch; AVX2+FMA path)
 * ========================================================================= */

#if NR_SSB_MIXER_USE_AVX2

static inline float hsum256_ps(__m256 v) {
    __m128 lo = _mm256_castps256_ps128(v);
    __m128 hi = _mm256_extractf128_ps(v, 1);
    __m128 sum = _mm_add_ps(lo, hi);
    __m128 shuf = _mm_movehdup_ps(sum);
    sum = _mm_add_ps(sum, shuf);
    shuf = _mm_movehl_ps(shuf, sum);
    sum = _mm_add_ss(sum, shuf);
    return _mm_cvtss_f32(sum);
}

static inline __m256 lrelu_ps(__m256 x, __m256 vslope) {
    __m256 neg = _mm256_mul_ps(x, vslope);
    __m256 mask = _mm256_cmp_ps(x, _mm256_setzero_ps(), _CMP_GE_OQ);
    return _mm256_blendv_ps(neg, x, mask);
}

static void layernorm_tokens(
    const float *x,
    float *y,
    const float *gamma,
    const float *beta,
    int n_tokens,
    int d_model
) {
    const float inv_d = 1.0f / (float)d_model;
    for (int s = 0; s < n_tokens; ++s) {
        const float *xs = x + s * d_model;
        float *ys = y + s * d_model;
        __m256 vsum = _mm256_setzero_ps();
        int c = 0;
        for (; c + 8 <= d_model; c += 8) {
            vsum = _mm256_add_ps(vsum, _mm256_loadu_ps(xs + c));
        }
        float mean = hsum256_ps(vsum);
        for (; c < d_model; ++c) {
            mean += xs[c];
        }
        mean *= inv_d;

        const __m256 vmean = _mm256_set1_ps(mean);
        __m256 vvar = _mm256_setzero_ps();
        c = 0;
        for (; c + 8 <= d_model; c += 8) {
            __m256 d = _mm256_sub_ps(_mm256_loadu_ps(xs + c), vmean);
            vvar = _mm256_fmadd_ps(d, d, vvar);
        }
        float var = hsum256_ps(vvar);
        for (; c < d_model; ++c) {
            float d = xs[c] - mean;
            var += d * d;
        }
        var *= inv_d;

        const float inv_std = 1.0f / sqrtf(var + NR_SSB_MIXER_LN_EPS);
        const __m256 vinv = _mm256_set1_ps(inv_std);
        c = 0;
        for (; c + 8 <= d_model; c += 8) {
            __m256 norm = _mm256_mul_ps(_mm256_sub_ps(_mm256_loadu_ps(xs + c), vmean), vinv);
            __m256 out = _mm256_fmadd_ps(norm, _mm256_loadu_ps(gamma + c), _mm256_loadu_ps(beta + c));
            _mm256_storeu_ps(ys + c, out);
        }
        for (; c < d_model; ++c) {
            ys[c] = (xs[c] - mean) * inv_std * gamma[c] + beta[c];
        }
    }
}

/* Stream each weight row once across up to 10 tokens held in L1d cache. */
static void linear_batch_avx2(
    const float *x,
    float *y,
    const float *w,
    const float *b,
    int n_batch,
    int in_f,
    int out_f,
    int add_to_y,
    int apply_lrelu,
    float lrelu_slope
) {
    int n0 = 0;
    for (; n0 + 10 <= n_batch; n0 += 10) {
        const float *x0 = x + (n0 + 0) * in_f;
        const float *x1 = x + (n0 + 1) * in_f;
        const float *x2 = x + (n0 + 2) * in_f;
        const float *x3 = x + (n0 + 3) * in_f;
        const float *x4 = x + (n0 + 4) * in_f;
        const float *x5 = x + (n0 + 5) * in_f;
        const float *x6 = x + (n0 + 6) * in_f;
        const float *x7 = x + (n0 + 7) * in_f;
        const float *x8 = x + (n0 + 8) * in_f;
        const float *x9 = x + (n0 + 9) * in_f;

        for (int o = 0; o < out_f; ++o) {
            const float *wo = w + (size_t)o * (size_t)in_f;
            __m256 a0 = _mm256_setzero_ps();
            __m256 a1 = _mm256_setzero_ps();
            __m256 a2 = _mm256_setzero_ps();
            __m256 a3 = _mm256_setzero_ps();
            __m256 a4 = _mm256_setzero_ps();
            __m256 a5 = _mm256_setzero_ps();
            __m256 a6 = _mm256_setzero_ps();
            __m256 a7 = _mm256_setzero_ps();
            __m256 a8 = _mm256_setzero_ps();
            __m256 a9 = _mm256_setzero_ps();

            int i = 0;
            for (; i + 8 <= in_f; i += 8) {
                __m256 wv = _mm256_loadu_ps(wo + i);
                a0 = _mm256_fmadd_ps(wv, _mm256_loadu_ps(x0 + i), a0);
                a1 = _mm256_fmadd_ps(wv, _mm256_loadu_ps(x1 + i), a1);
                a2 = _mm256_fmadd_ps(wv, _mm256_loadu_ps(x2 + i), a2);
                a3 = _mm256_fmadd_ps(wv, _mm256_loadu_ps(x3 + i), a3);
                a4 = _mm256_fmadd_ps(wv, _mm256_loadu_ps(x4 + i), a4);
                a5 = _mm256_fmadd_ps(wv, _mm256_loadu_ps(x5 + i), a5);
                a6 = _mm256_fmadd_ps(wv, _mm256_loadu_ps(x6 + i), a6);
                a7 = _mm256_fmadd_ps(wv, _mm256_loadu_ps(x7 + i), a7);
                a8 = _mm256_fmadd_ps(wv, _mm256_loadu_ps(x8 + i), a8);
                a9 = _mm256_fmadd_ps(wv, _mm256_loadu_ps(x9 + i), a9);
            }

            float v[10];
            v[0] = hsum256_ps(a0) + b[o];
            v[1] = hsum256_ps(a1) + b[o];
            v[2] = hsum256_ps(a2) + b[o];
            v[3] = hsum256_ps(a3) + b[o];
            v[4] = hsum256_ps(a4) + b[o];
            v[5] = hsum256_ps(a5) + b[o];
            v[6] = hsum256_ps(a6) + b[o];
            v[7] = hsum256_ps(a7) + b[o];
            v[8] = hsum256_ps(a8) + b[o];
            v[9] = hsum256_ps(a9) + b[o];

            for (; i < in_f; ++i) {
                float wi = wo[i];
                v[0] += wi * x0[i]; v[1] += wi * x1[i];
                v[2] += wi * x2[i]; v[3] += wi * x3[i];
                v[4] += wi * x4[i]; v[5] += wi * x5[i];
                v[6] += wi * x6[i]; v[7] += wi * x7[i];
                v[8] += wi * x8[i]; v[9] += wi * x9[i];
            }

            for (int t = 0; t < 10; ++t) {
                float val = apply_lrelu ? lrelu_f(v[t], lrelu_slope) : v[t];
                if (add_to_y) {
                    y[(n0 + t) * out_f + o] += val;
                } else {
                    y[(n0 + t) * out_f + o] = val;
                }
            }
        }
    }

    for (; n0 < n_batch; ++n0) {
        const float *xn = x + n0 * in_f;
        float *yn = y + n0 * out_f;
        for (int o = 0; o < out_f; ++o) {
            const float *wo = w + (size_t)o * (size_t)in_f;
            __m256 acc = _mm256_setzero_ps();
            int i = 0;
            for (; i + 8 <= in_f; i += 8) {
                acc = _mm256_fmadd_ps(_mm256_loadu_ps(wo + i), _mm256_loadu_ps(xn + i), acc);
            }
            float val = hsum256_ps(acc) + b[o];
            for (; i < in_f; ++i) {
                val += wo[i] * xn[i];
            }
            if (apply_lrelu) {
                val = lrelu_f(val, lrelu_slope);
            }
            if (add_to_y) {
                yn[o] += val;
            } else {
                yn[o] = val;
            }
        }
    }
}

static inline void linear_vec(
    const float *x,
    float *y,
    const float *w,
    const float *b,
    int in_f,
    int out_f
) {
    linear_batch_avx2(x, y, w, b, 1, in_f, out_f, 0, 0, 0.0f);
}

static void deinterleave_tokens_20x64(
    const float *tok,
    float x_re[NR_SSB_NRB][NR_SSB_MIXER_D_HALF],
    float x_im[NR_SSB_NRB][NR_SSB_MIXER_D_HALF]
) {
    for (int n = 0; n < NR_SSB_NRB; ++n) {
        const float *src = tok + n * NR_SSB_MIXER_D_MODEL;
        float *re = x_re[n];
        float *im = x_im[n];
        for (int h = 0; h < NR_SSB_MIXER_D_HALF; ++h) {
            re[h] = src[2 * h];
            im[h] = src[2 * h + 1];
        }
    }
}

static void apply_channel_mlp_residual(
    float *tok,
    float *tok_ln,
    float *ch_hid,
    const float *ln2_w,
    const float *ln2_b,
    const float *fc1_w,
    const float *fc1_b,
    const float *fc2_w,
    const float *fc2_b,
    float lrelu_slope
) {
    (void)ch_hid;
    float hid_batch[10 * NR_SSB_MIXER_D_CH_MIX];
    layernorm_tokens(tok, tok_ln, ln2_w, ln2_b, NR_SSB_NRB, NR_SSB_MIXER_D_MODEL);
    for (int s0 = 0; s0 < NR_SSB_NRB; s0 += 10) {
        linear_batch_avx2(
            tok_ln + s0 * NR_SSB_MIXER_D_MODEL, hid_batch,
            fc1_w, fc1_b, 10, NR_SSB_MIXER_D_MODEL, NR_SSB_MIXER_D_CH_MIX,
            0, 1, lrelu_slope
        );
        linear_batch_avx2(
            hid_batch, tok + s0 * NR_SSB_MIXER_D_MODEL,
            fc2_w, fc2_b, 10, NR_SSB_MIXER_D_CH_MIX, NR_SSB_MIXER_D_MODEL,
            1, 0, 0.0f
        );
    }
}

/* Fast AVX2 conv2d for spectral stem: Conv2d(2->128, k=(12,3), s=(12,3), p=0) on (2,240,3) -> tok[20][128]. */
static void stem_spectral_avx2(
    const float *grid_in,
    const float *w,
    const float *b,
    const float *pos_emb,
    float *tok_out
) {
    /* Gather each RB's contiguous [2][12][3] = 72-float patch once. */
    float col[NR_SSB_NRB * 72];
    for (int rb = 0; rb < NR_SSB_NRB; ++rb) {
        float *dst = col + rb * 72;
        const int h0 = rb * 12;
        memcpy(dst + 0,  grid_in + (0 * 240 + h0) * 3, 36 * sizeof(float));
        memcpy(dst + 36, grid_in + (1 * 240 + h0) * 3, 36 * sizeof(float));
    }
    linear_batch_avx2(col, tok_out, w, b, NR_SSB_NRB, 72, NR_SSB_MIXER_D_MODEL, 0, 0, 0.0f);
    for (int i = 0; i < NR_SSB_NRB * NR_SSB_MIXER_D_MODEL; i += 8) {
        _mm256_storeu_ps(tok_out + i, _mm256_add_ps(_mm256_loadu_ps(tok_out + i), _mm256_loadu_ps(pos_emb + i)));
    }
}

/* Fast AVX2 conv2d for hybrid stem0: Conv2d(2->32, k=(5,3), s=1, p=(2,1)) + LReLU. */
static void stem_hybrid_conv0_avx2(
    const float *grid_in,
    float *stem_mid,
    const float *w,
    const float *b,
    float lrelu_slope
) {
    /* Zero-padded [2][244][5] removes all boundary branches inside inner loop. */
    float in_pad[2][244][5];
    memset(in_pad, 0, sizeof(in_pad));
    for (int ic = 0; ic < 2; ++ic) {
        for (int h = 0; h < 240; ++h) {
            const float *src = grid_in + (ic * 240 + h) * 3;
            in_pad[ic][h + 2][1] = src[0];
            in_pad[ic][h + 2][2] = src[1];
            in_pad[ic][h + 2][3] = src[2];
        }
    }

    float w_pad[NR_SSB_MIXER_STEM_CH][32];
    memset(w_pad, 0, sizeof(w_pad));
    for (int oc = 0; oc < NR_SSB_MIXER_STEM_CH; ++oc) {
        memcpy(w_pad[oc], w + oc * 30, 30 * sizeof(float));
    }

    const __m256 vslope = _mm256_set1_ps(lrelu_slope);
    for (int oh = 0; oh < 240; ++oh) {
        for (int ow = 0; ow < 3; ++ow) {
            float patch[32];
            int idx = 0;
            for (int ic = 0; ic < 2; ++ic) {
                for (int kh = 0; kh < 5; ++kh) {
                    const float *row = &in_pad[ic][oh + kh][ow];
                    patch[idx++] = row[0];
                    patch[idx++] = row[1];
                    patch[idx++] = row[2];
                }
            }
            patch[30] = 0.0f;
            patch[31] = 0.0f;
            const __m256 p0 = _mm256_loadu_ps(patch + 0);
            const __m256 p1 = _mm256_loadu_ps(patch + 8);
            const __m256 p2 = _mm256_loadu_ps(patch + 16);
            const __m256 p3 = _mm256_loadu_ps(patch + 24);
            const int out_pos = oh * 3 + ow;

            for (int oc = 0; oc < NR_SSB_MIXER_STEM_CH; ++oc) {
                const float *wo = w_pad[oc];
                __m256 acc = _mm256_mul_ps(p0, _mm256_loadu_ps(wo + 0));
                acc = _mm256_fmadd_ps(p1, _mm256_loadu_ps(wo + 8), acc);
                acc = _mm256_fmadd_ps(p2, _mm256_loadu_ps(wo + 16), acc);
                acc = _mm256_fmadd_ps(p3, _mm256_loadu_ps(wo + 24), acc);
                float val = hsum256_ps(acc) + b[oc];
                __m256 vv = lrelu_ps(_mm256_set1_ps(val), vslope);
                stem_mid[oc * NR_SSB_GRID_SIZE + out_pos] = _mm256_cvtss_f32(vv);
            }
        }
    }
}

/* Fast AVX2 im2col+GEMM for hybrid stem1: Conv2d(32->128, k=(16,3), s=(12,3), p=(2,0)). */
static void stem_hybrid_conv1_avx2(
    const float *stem_mid,
    const float *w,
    const float *b,
    const float *pos_emb,
    float *tok_out
) {
    const int k_dim = NR_SSB_MIXER_STEM_CH * 16 * 3; /* 1536 */
    /* Process 10 RBs at a time to bound stack scratch to 60 KB. */
    float col[10 * NR_SSB_MIXER_STEM_CH * 16 * 3];

    for (int rb0 = 0; rb0 < NR_SSB_NRB; rb0 += 10) {
        for (int t = 0; t < 10; ++t) {
            const int rb = rb0 + t;
            const int ih0 = rb * 12 - 2;
            float *dst = col + t * k_dim;
            for (int ic = 0; ic < NR_SSB_MIXER_STEM_CH; ++ic) {
                const float *src_ic = stem_mid + ic * NR_SSB_GRID_SIZE;
                float *dst_ic = dst + ic * 48;
                if (ih0 >= 0 && ih0 + 16 <= 240) {
                    memcpy(dst_ic, src_ic + ih0 * 3, 48 * sizeof(float));
                } else {
                    for (int kh = 0; kh < 16; ++kh) {
                        const int ih = ih0 + kh;
                        if ((unsigned)ih < 240u) {
                            dst_ic[kh * 3 + 0] = src_ic[ih * 3 + 0];
                            dst_ic[kh * 3 + 1] = src_ic[ih * 3 + 1];
                            dst_ic[kh * 3 + 2] = src_ic[ih * 3 + 2];
                        } else {
                            dst_ic[kh * 3 + 0] = 0.0f;
                            dst_ic[kh * 3 + 1] = 0.0f;
                            dst_ic[kh * 3 + 2] = 0.0f;
                        }
                    }
                }
            }
        }
        linear_batch_avx2(
            col, tok_out + rb0 * NR_SSB_MIXER_D_MODEL,
            w, b, 10, k_dim, NR_SSB_MIXER_D_MODEL, 0, 0, 0.0f
        );
    }

    for (int i = 0; i < NR_SSB_NRB * NR_SSB_MIXER_D_MODEL; i += 8) {
        _mm256_storeu_ps(tok_out + i, _mm256_add_ps(_mm256_loadu_ps(tok_out + i), _mm256_loadu_ps(pos_emb + i)));
    }
}

/* Fast AVX2 hybrid refinement head: head_proj + ref_conv0 (16->16, 5x3) + ref_conv1 (16->2, 3x3). */
static void head_hybrid_ref_avx2(
    const float *tok_ln,
    const float *head_w,
    const float *head_b,
    const float *ref0_w,
    const float *ref0_b,
    const float *ref1_w,
    const float *ref1_b,
    float lrelu_slope,
    float *grid_delta
) {
    /* 1. Project [20][128] -> [20][576] directly into padded HWC [244][5][16]. */
    float in_hwc[244][5][16];
    memset(in_hwc, 0, sizeof(in_hwc));
    float y_batch[10 * 16 * 36];

    for (int rb0 = 0; rb0 < NR_SSB_NRB; rb0 += 10) {
        linear_batch_avx2(
            tok_ln + rb0 * NR_SSB_MIXER_D_MODEL, y_batch,
            head_w, head_b, 10, NR_SSB_MIXER_D_MODEL, 16 * 36, 0, 0, 0.0f
        );
        for (int t = 0; t < 10; ++t) {
            const float *yt = y_batch + t * (16 * 36);
            const int k_base = (rb0 + t) * 12;
            for (int c = 0; c < 16; ++c) {
                for (int dk = 0; dk < 12; ++dk) {
                    const int k = k_base + dk + 2;
                    in_hwc[k][1][c] = yt[(c * 12 + dk) * 3 + 0];
                    in_hwc[k][2][c] = yt[(c * 12 + dk) * 3 + 1];
                    in_hwc[k][3][c] = yt[(c * 12 + dk) * 3 + 2];
                }
            }
        }
    }

    /* Pack ref0_w [16][16][5][3] -> [16][5][3][16] for contiguous 2x8-wide FMA. */
    float w0_hwc[16][5][3][16];
    for (int oc = 0; oc < 16; ++oc) {
        for (int ic = 0; ic < 16; ++ic) {
            for (int kh = 0; kh < 5; ++kh) {
                for (int kw = 0; kw < 3; ++kw) {
                    w0_hwc[oc][kh][kw][ic] = ref0_w[((oc * 16 + ic) * 5 + kh) * 3 + kw];
                }
            }
        }
    }

    /* 2. ref_conv0 (16->16, 5x3, p=2,1) + LReLU into padded HWC [242][5][16]. */
    float mid_hwc[242][5][16];
    memset(mid_hwc, 0, sizeof(mid_hwc));
    const __m256 vslope = _mm256_set1_ps(lrelu_slope);
    for (int oh = 0; oh < 240; ++oh) {
        for (int ow = 0; ow < 3; ++ow) {
            float *out_pix = mid_hwc[oh + 1][ow + 1];
            for (int oc = 0; oc < 16; ++oc) {
                __m256 acc0 = _mm256_setzero_ps();
                __m256 acc1 = _mm256_setzero_ps();
                for (int kh = 0; kh < 5; ++kh) {
                    for (int kw = 0; kw < 3; ++kw) {
                        const float *xp = in_hwc[oh + kh][ow + kw];
                        const float *wp = w0_hwc[oc][kh][kw];
                        acc0 = _mm256_fmadd_ps(_mm256_loadu_ps(xp + 0), _mm256_loadu_ps(wp + 0), acc0);
                        acc1 = _mm256_fmadd_ps(_mm256_loadu_ps(xp + 8), _mm256_loadu_ps(wp + 8), acc1);
                    }
                }
                float val = hsum256_ps(_mm256_add_ps(acc0, acc1)) + ref0_b[oc];
                out_pix[oc] = _mm256_cvtss_f32(lrelu_ps(_mm256_set1_ps(val), vslope));
            }
        }
    }

    /* Pack ref1_w [2][16][3][3] -> [2][3][3][16]. */
    float w1_hwc[2][3][3][16];
    for (int oc = 0; oc < 2; ++oc) {
        for (int ic = 0; ic < 16; ++ic) {
            for (int kh = 0; kh < 3; ++kh) {
                for (int kw = 0; kw < 3; ++kw) {
                    w1_hwc[oc][kh][kw][ic] = ref1_w[((oc * 16 + ic) * 3 + kh) * 3 + kw];
                }
            }
        }
    }

    /* 3. ref_conv1 (16->2, 3x3, p=1,1) -> grid_delta [2][240][3]. */
    for (int oh = 0; oh < 240; ++oh) {
        for (int ow = 0; ow < 3; ++ow) {
            const int out_pos = oh * 3 + ow;
            for (int oc = 0; oc < 2; ++oc) {
                __m256 acc0 = _mm256_setzero_ps();
                __m256 acc1 = _mm256_setzero_ps();
                for (int kh = 0; kh < 3; ++kh) {
                    for (int kw = 0; kw < 3; ++kw) {
                        const float *xp = mid_hwc[oh + kh][ow + kw];
                        const float *wp = w1_hwc[oc][kh][kw];
                        acc0 = _mm256_fmadd_ps(_mm256_loadu_ps(xp + 0), _mm256_loadu_ps(wp + 0), acc0);
                        acc1 = _mm256_fmadd_ps(_mm256_loadu_ps(xp + 8), _mm256_loadu_ps(wp + 8), acc1);
                    }
                }
                grid_delta[oc * NR_SSB_GRID_SIZE + out_pos] = hsum256_ps(_mm256_add_ps(acc0, acc1)) + ref1_b[oc];
            }
        }
    }
}

#else /* Pure C11 scalar fallback */

static void layernorm_tokens(
    const float *x,
    float *y,
    const float *gamma,
    const float *beta,
    int n_tokens,
    int d_model
) {
    const float inv_d = 1.0f / (float)d_model;
    for (int s = 0; s < n_tokens; ++s) {
        const float *xs = x + s * d_model;
        float *ys = y + s * d_model;
        float mean = 0.0f;
        for (int c = 0; c < d_model; ++c) {
            mean += xs[c];
        }
        mean *= inv_d;

        float var = 0.0f;
        for (int c = 0; c < d_model; ++c) {
            float d = xs[c] - mean;
            var += d * d;
        }
        var *= inv_d;

        float inv_std = 1.0f / sqrtf(var + NR_SSB_MIXER_LN_EPS);
        for (int c = 0; c < d_model; ++c) {
            ys[c] = (xs[c] - mean) * inv_std * gamma[c] + beta[c];
        }
    }
}

static void linear_vec(
    const float *x,
    float *y,
    const float *w,
    const float *b,
    int in_f,
    int out_f
) {
    for (int o = 0; o < out_f; ++o) {
        const float *wo = w + o * in_f;
        float acc = b[o];
        for (int i = 0; i < in_f; ++i) {
            acc += wo[i] * x[i];
        }
        y[o] = acc;
    }
}

static void conv2d_chw(
    const float *in,
    float *out,
    const float *w,
    const float *b,
    int c_in, int h_in, int w_in,
    int c_out, int k_h, int k_w,
    int s_h, int s_w,
    int p_h, int p_w,
    int apply_lrelu,
    float lrelu_slope
) {
    const int h_out = (h_in + 2 * p_h - k_h) / s_h + 1;
    const int w_out = (w_in + 2 * p_w - k_w) / s_w + 1;
    const int in_hw = h_in * w_in;
    const int out_hw = h_out * w_out;
    const int kw_kh = k_h * k_w;

    for (int oc = 0; oc < c_out; ++oc) {
        const float bias = b[oc];
        const float *w_oc = w + oc * (c_in * kw_kh);
        float *out_oc = out + oc * out_hw;

        for (int oh = 0; oh < h_out; ++oh) {
            const int ih0 = oh * s_h - p_h;
            for (int ow = 0; ow < w_out; ++ow) {
                const int iw0 = ow * s_w - p_w;
                float acc = bias;

                for (int ic = 0; ic < c_in; ++ic) {
                    const float *in_ic = in + ic * in_hw;
                    const float *w_ic = w_oc + ic * kw_kh;
                    for (int kh = 0; kh < k_h; ++kh) {
                        int ih = ih0 + kh;
                        if ((unsigned)ih >= (unsigned)h_in) continue;
                        const float *in_row = in_ic + ih * w_in;
                        const float *w_row = w_ic + kh * k_w;
                        for (int kw = 0; kw < k_w; ++kw) {
                            int iw = iw0 + kw;
                            if ((unsigned)iw >= (unsigned)w_in) continue;
                            acc += in_row[iw] * w_row[kw];
                        }
                    }
                }
                if (apply_lrelu) {
                    acc = lrelu_f(acc, lrelu_slope);
                }
                out_oc[oh * w_out + ow] = acc;
            }
        }
    }
}

static void apply_channel_mlp_residual(
    float *tok,
    float *tok_ln,
    float *ch_hid,
    const float *ln2_w,
    const float *ln2_b,
    const float *fc1_w,
    const float *fc1_b,
    const float *fc2_w,
    const float *fc2_b,
    float lrelu_slope
) {
    layernorm_tokens(tok, tok_ln, ln2_w, ln2_b, NR_SSB_NRB, NR_SSB_MIXER_D_MODEL);
    for (int s = 0; s < NR_SSB_NRB; ++s) {
        const float *xs = tok_ln + s * NR_SSB_MIXER_D_MODEL;
        float *ts = tok + s * NR_SSB_MIXER_D_MODEL;
        linear_vec(xs, ch_hid, fc1_w, fc1_b, NR_SSB_MIXER_D_MODEL, NR_SSB_MIXER_D_CH_MIX);
        for (int h = 0; h < NR_SSB_MIXER_D_CH_MIX; ++h) {
            ch_hid[h] = lrelu_f(ch_hid[h], lrelu_slope);
        }
        for (int o = 0; o < NR_SSB_MIXER_D_MODEL; ++o) {
            const float *wo = fc2_w + o * NR_SSB_MIXER_D_CH_MIX;
            float acc = fc2_b[o];
            for (int h = 0; h < NR_SSB_MIXER_D_CH_MIX; ++h) {
                acc += wo[h] * ch_hid[h];
            }
            ts[o] += acc;
        }
    }
}

#endif /* NR_SSB_MIXER_USE_AVX2 */

/* =========================================================================
 * SpectralDelayMixerBlock (20-pt Orthonormal Complex DFT + Dynamic Delay Gate)
 * ========================================================================= */

static void run_spectral_delay_block(
    const nr_ssb_spectral_block_w_t *blk,
    nr_ssb_mixer_workspace_t *ws,
    float lrelu_slope
) {
    layernorm_tokens(ws->tok, ws->tok_ln, blk->ln1_w, blk->ln1_b, NR_SSB_NRB, NR_SSB_MIXER_D_MODEL);

#if NR_SSB_MIXER_USE_AVX2
    float x_re[NR_SSB_NRB][NR_SSB_MIXER_D_HALF];
    float x_im[NR_SSB_NRB][NR_SSB_MIXER_D_HALF];
    deinterleave_tokens_20x64(ws->tok_ln, x_re, x_im);

    /* 1. 20-point orthonormal forward DFT (contiguous 8-wide complex channels). */
    for (int k = 0; k < NR_SSB_NRB; ++k) {
        float *dr = ws->dft_r + k * NR_SSB_MIXER_D_HALF;
        float *di = ws->dft_i + k * NR_SSB_MIXER_D_HALF;
        for (int h = 0; h < NR_SSB_MIXER_D_HALF; h += 8) {
            __m256 ar = _mm256_setzero_ps();
            __m256 ai = _mm256_setzero_ps();
            for (int n = 0; n < NR_SSB_NRB; ++n) {
                const __m256 vc = _mm256_set1_ps(g_dft20_cos[k][n]);
                const __m256 vs = _mm256_set1_ps(g_dft20_sin[k][n]);
                const __m256 xr = _mm256_loadu_ps(&x_re[n][h]);
                const __m256 xi = _mm256_loadu_ps(&x_im[n][h]);
                ar = _mm256_fmadd_ps(xr, vc, _mm256_fmadd_ps(xi, vs, ar));
                ai = _mm256_fmadd_ps(xi, vc, _mm256_fnmadd_ps(xr, vs, ai));
            }
            _mm256_storeu_ps(dr + h, ar);
            _mm256_storeu_ps(di + h, ai);
        }
    }

    /* 2. Global delay power profile delay_pow[20] -> dyn_gate (20 -> 40 -> 40). */
    float delay_pow[NR_SSB_NRB];
    const float inv_half = 1.0f / (float)NR_SSB_MIXER_D_HALF;
    for (int k = 0; k < NR_SSB_NRB; ++k) {
        const float *dr = ws->dft_r + k * NR_SSB_MIXER_D_HALF;
        const float *di = ws->dft_i + k * NR_SSB_MIXER_D_HALF;
        __m256 vsum = _mm256_setzero_ps();
        for (int h = 0; h < NR_SSB_MIXER_D_HALF; h += 8) {
            __m256 vr = _mm256_loadu_ps(dr + h);
            __m256 vi = _mm256_loadu_ps(di + h);
            vsum = _mm256_add_ps(vsum, _mm256_sqrt_ps(_mm256_fmadd_ps(vr, vr, _mm256_mul_ps(vi, vi))));
        }
        delay_pow[k] = hsum256_ps(vsum) * inv_half;
    }

    float gate_hid[2 * NR_SSB_NRB];
    float gate_out[2 * NR_SSB_NRB];
    linear_batch_avx2(delay_pow, gate_hid, blk->gate_fc1_w, blk->gate_fc1_b, 1, NR_SSB_NRB, 2 * NR_SSB_NRB, 0, 1, lrelu_slope);
    linear_batch_avx2(gate_hid, gate_out, blk->gate_fc2_w, blk->gate_fc2_b, 1, 2 * NR_SSB_NRB, 2 * NR_SSB_NRB, 0, 0, 0.0f);

    /* 3. Complex delay filtering. */
    for (int k = 0; k < NR_SSB_NRB; ++k) {
        const __m256 vmr = _mm256_set1_ps(1.0f + gate_out[2 * k]);
        const __m256 vmi = _mm256_set1_ps(gate_out[2 * k + 1]);
        const float *wr = blk->delay_w_r + k * NR_SSB_MIXER_D_HALF;
        const float *wi = blk->delay_w_i + k * NR_SSB_MIXER_D_HALF;
        const float *dr = ws->dft_r + k * NR_SSB_MIXER_D_HALF;
        const float *di = ws->dft_i + k * NR_SSB_MIXER_D_HALF;
        float *fr_out = ws->dft_fr + k * NR_SSB_MIXER_D_HALF;
        float *fi_out = ws->dft_fi + k * NR_SSB_MIXER_D_HALF;
        for (int h = 0; h < NR_SSB_MIXER_D_HALF; h += 8) {
            const __m256 vwr = _mm256_loadu_ps(wr + h);
            const __m256 vwi = _mm256_loadu_ps(wi + h);
            const __m256 vdr = _mm256_loadu_ps(dr + h);
            const __m256 vdi = _mm256_loadu_ps(di + h);
            const __m256 gr = _mm256_fmsub_ps(vwr, vmr, _mm256_mul_ps(vwi, vmi));
            const __m256 gi = _mm256_fmadd_ps(vwr, vmi, _mm256_mul_ps(vwi, vmr));
            _mm256_storeu_ps(fr_out + h, _mm256_fmsub_ps(vdr, gr, _mm256_mul_ps(vdi, gi)));
            _mm256_storeu_ps(fi_out + h, _mm256_fmadd_ps(vdr, gi, _mm256_mul_ps(vdi, gr)));
        }
    }

    /* 4. 20-point orthonormal inverse DFT + residual add into ws->tok. */
    for (int n = 0; n < NR_SSB_NRB; ++n) {
        float *tn = ws->tok + n * NR_SSB_MIXER_D_MODEL;
        float out_r[NR_SSB_MIXER_D_HALF];
        float out_i[NR_SSB_MIXER_D_HALF];
        for (int h = 0; h < NR_SSB_MIXER_D_HALF; h += 8) {
            __m256 ar = _mm256_setzero_ps();
            __m256 ai = _mm256_setzero_ps();
            for (int k = 0; k < NR_SSB_NRB; ++k) {
                const __m256 vc = _mm256_set1_ps(g_dft20_cos[k][n]);
                const __m256 vs = _mm256_set1_ps(g_dft20_sin[k][n]);
                const __m256 fr = _mm256_loadu_ps(ws->dft_fr + k * NR_SSB_MIXER_D_HALF + h);
                const __m256 fi = _mm256_loadu_ps(ws->dft_fi + k * NR_SSB_MIXER_D_HALF + h);
                ar = _mm256_fmadd_ps(fr, vc, _mm256_fnmadd_ps(fi, vs, ar));
                ai = _mm256_fmadd_ps(fr, vs, _mm256_fmadd_ps(fi, vc, ai));
            }
            _mm256_storeu_ps(out_r + h, ar);
            _mm256_storeu_ps(out_i + h, ai);
        }
        for (int h = 0; h < NR_SSB_MIXER_D_HALF; ++h) {
            tn[2 * h]     += out_r[h];
            tn[2 * h + 1] += out_i[h];
        }
    }
#else
    /* 1. 20-point orthonormal forward DFT along token axis S=20 for each of 64 complex channels */
    for (int k = 0; k < NR_SSB_NRB; ++k) {
        float *dr = ws->dft_r + k * NR_SSB_MIXER_D_HALF;
        float *di = ws->dft_i + k * NR_SSB_MIXER_D_HALF;
        memset(dr, 0, NR_SSB_MIXER_D_HALF * sizeof(float));
        memset(di, 0, NR_SSB_MIXER_D_HALF * sizeof(float));

        for (int n = 0; n < NR_SSB_NRB; ++n) {
            const float c = g_dft20_cos[k][n];
            const float s = g_dft20_sin[k][n]; /* exp(-j*angle) = c - j*s */
            const float *yn = ws->tok_ln + n * NR_SSB_MIXER_D_MODEL;
            for (int h = 0; h < NR_SSB_MIXER_D_HALF; ++h) {
                float xr = yn[2 * h];
                float xi = yn[2 * h + 1];
                dr[h] += xr * c + xi * s;
                di[h] += xi * c - xr * s;
            }
        }
    }

    /* 2. Global delay power profile delay_pow[20] -> dyn_gate (20 -> 40 -> 40) */
    float delay_pow[NR_SSB_NRB];
    const float inv_half = 1.0f / (float)NR_SSB_MIXER_D_HALF;
    for (int k = 0; k < NR_SSB_NRB; ++k) {
        const float *dr = ws->dft_r + k * NR_SSB_MIXER_D_HALF;
        const float *di = ws->dft_i + k * NR_SSB_MIXER_D_HALF;
        float sum_mag = 0.0f;
        for (int h = 0; h < NR_SSB_MIXER_D_HALF; ++h) {
            sum_mag += sqrtf(dr[h] * dr[h] + di[h] * di[h]);
        }
        delay_pow[k] = sum_mag * inv_half;
    }

    float gate_hid[2 * NR_SSB_NRB];
    float gate_out[2 * NR_SSB_NRB];
    linear_vec(delay_pow, gate_hid, blk->gate_fc1_w, blk->gate_fc1_b, NR_SSB_NRB, 2 * NR_SSB_NRB);
    for (int i = 0; i < 2 * NR_SSB_NRB; ++i) {
        gate_hid[i] = lrelu_f(gate_hid[i], lrelu_slope);
    }
    linear_vec(gate_hid, gate_out, blk->gate_fc2_w, blk->gate_fc2_b, 2 * NR_SSB_NRB, 2 * NR_SSB_NRB);

    /* 3. Complex delay filtering: yd_filt = yd * (delay_w * (1 + mod_r + j*mod_i)) */
    for (int k = 0; k < NR_SSB_NRB; ++k) {
        const float mr = 1.0f + gate_out[2 * k];
        const float mi = gate_out[2 * k + 1];
        const float *wr = blk->delay_w_r + k * NR_SSB_MIXER_D_HALF;
        const float *wi = blk->delay_w_i + k * NR_SSB_MIXER_D_HALF;
        const float *dr = ws->dft_r + k * NR_SSB_MIXER_D_HALF;
        const float *di = ws->dft_i + k * NR_SSB_MIXER_D_HALF;
        float *fr_out = ws->dft_fr + k * NR_SSB_MIXER_D_HALF;
        float *fi_out = ws->dft_fi + k * NR_SSB_MIXER_D_HALF;

        for (int h = 0; h < NR_SSB_MIXER_D_HALF; ++h) {
            float gr = wr[h] * mr - wi[h] * mi;
            float gi = wr[h] * mi + wi[h] * mr;
            fr_out[h] = dr[h] * gr - di[h] * gi;
            fi_out[h] = dr[h] * gi + di[h] * gr;
        }
    }

    /* 4. 20-point orthonormal inverse DFT + residual add into ws->tok */
    for (int n = 0; n < NR_SSB_NRB; ++n) {
        float *tn = ws->tok + n * NR_SSB_MIXER_D_MODEL;
        for (int k = 0; k < NR_SSB_NRB; ++k) {
            const float c = g_dft20_cos[k][n];
            const float s = g_dft20_sin[k][n]; /* exp(+j*angle) = c + j*s */
            const float *fr = ws->dft_fr + k * NR_SSB_MIXER_D_HALF;
            const float *fi = ws->dft_fi + k * NR_SSB_MIXER_D_HALF;
            for (int h = 0; h < NR_SSB_MIXER_D_HALF; ++h) {
                tn[2 * h]     += fr[h] * c - fi[h] * s;
                tn[2 * h + 1] += fr[h] * s + fi[h] * c;
            }
        }
    }
#endif

    /* 5. Channel-Mixing MLP + residual */
    apply_channel_mlp_residual(
        ws->tok, ws->tok_ln, ws->ch_hid,
        blk->ln2_w, blk->ln2_b,
        blk->ch_fc1_w, blk->ch_fc1_b,
        blk->ch_fc2_w, blk->ch_fc2_b,
        lrelu_slope
    );
}

/* =========================================================================
 * ComplexTokenMixerBlock (SO(2) Complex Linear Token-Mixing + Channel MLP)
 * ========================================================================= */

static void run_complex_token_block(
    const nr_ssb_complex_block_w_t *blk,
    nr_ssb_mixer_workspace_t *ws,
    float lrelu_slope
) {
    layernorm_tokens(ws->tok, ws->tok_ln, blk->ln1_w, blk->ln1_b, NR_SSB_NRB, NR_SSB_MIXER_D_MODEL);

#if NR_SSB_MIXER_USE_AVX2
    /* All 64 complex channels share the same weights: batch 8 channels per YMM. */
    float x_re[NR_SSB_NRB][NR_SSB_MIXER_D_HALF];
    float x_im[NR_SSB_NRB][NR_SSB_MIXER_D_HALF];
    deinterleave_tokens_20x64(ws->tok_ln, x_re, x_im);
    const __m256 vslope = _mm256_set1_ps(lrelu_slope);

    for (int h = 0; h < NR_SSB_MIXER_D_HALF; h += 8) {
        float ur[NR_SSB_MIXER_D_TOK_MIX][8];
        float ui[NR_SSB_MIXER_D_TOK_MIX][8];

        for (int d = 0; d < NR_SSB_MIXER_D_TOK_MIX; ++d) {
            const float *wr = blk->c1_wr + d * NR_SSB_NRB;
            const float *wi = blk->c1_wi + d * NR_SSB_NRB;
            __m256 yr = _mm256_set1_ps(blk->c1_br[d] - blk->c1_bi[d]);
            __m256 yi = _mm256_set1_ps(blk->c1_bi[d] + blk->c1_br[d]);
            for (int s = 0; s < NR_SSB_NRB; ++s) {
                const __m256 vwr = _mm256_set1_ps(wr[s]);
                const __m256 vwi = _mm256_set1_ps(wi[s]);
                const __m256 xr = _mm256_loadu_ps(&x_re[s][h]);
                const __m256 xi = _mm256_loadu_ps(&x_im[s][h]);
                yr = _mm256_fmadd_ps(vwr, xr, _mm256_fnmadd_ps(vwi, xi, yr));
                yi = _mm256_fmadd_ps(vwi, xr, _mm256_fmadd_ps(vwr, xi, yi));
            }
            _mm256_storeu_ps(ur[d], lrelu_ps(yr, vslope));
            _mm256_storeu_ps(ui[d], lrelu_ps(yi, vslope));
        }

        for (int s = 0; s < NR_SSB_NRB; ++s) {
            const float *wr = blk->c2_wr + s * NR_SSB_MIXER_D_TOK_MIX;
            const float *wi = blk->c2_wi + s * NR_SSB_MIXER_D_TOK_MIX;
            __m256 vr = _mm256_set1_ps(blk->c2_br[s] - blk->c2_bi[s]);
            __m256 vi = _mm256_set1_ps(blk->c2_bi[s] + blk->c2_br[s]);
            for (int d = 0; d < NR_SSB_MIXER_D_TOK_MIX; ++d) {
                const __m256 vwr = _mm256_set1_ps(wr[d]);
                const __m256 vwi = _mm256_set1_ps(wi[d]);
                const __m256 vur = _mm256_loadu_ps(ur[d]);
                const __m256 vui = _mm256_loadu_ps(ui[d]);
                vr = _mm256_fmadd_ps(vwr, vur, _mm256_fnmadd_ps(vwi, vui, vr));
                vi = _mm256_fmadd_ps(vwi, vur, _mm256_fmadd_ps(vwr, vui, vi));
            }
            float out_r[8], out_i[8];
            _mm256_storeu_ps(out_r, vr);
            _mm256_storeu_ps(out_i, vi);
            float *ts = ws->tok + s * NR_SSB_MIXER_D_MODEL + 2 * h;
            for (int lane = 0; lane < 8; ++lane) {
                ts[2 * lane]     += out_r[lane];
                ts[2 * lane + 1] += out_i[lane];
            }
        }
    }
#else
    /* ctok1: (20 -> 64) complex linear for each of 64 complex channels */
    for (int h = 0; h < NR_SSB_MIXER_D_HALF; ++h) {
        float xr[NR_SSB_NRB];
        float xi[NR_SSB_NRB];
        for (int s = 0; s < NR_SSB_NRB; ++s) {
            xr[s] = ws->tok_ln[s * NR_SSB_MIXER_D_MODEL + 2 * h];
            xi[s] = ws->tok_ln[s * NR_SSB_MIXER_D_MODEL + 2 * h + 1];
        }
        float *ur = ws->ctok_ur + h * NR_SSB_MIXER_D_TOK_MIX;
        float *ui = ws->ctok_ui + h * NR_SSB_MIXER_D_TOK_MIX;

        for (int d = 0; d < NR_SSB_MIXER_D_TOK_MIX; ++d) {
            const float *wr = blk->c1_wr + d * NR_SSB_NRB;
            const float *wi = blk->c1_wi + d * NR_SSB_NRB;
            float yr = blk->c1_br[d] - blk->c1_bi[d];
            float yi = blk->c1_bi[d] + blk->c1_br[d];
            /* Note: PyTorch ComplexLinearTokens computes:
             *   yr = (W_r xr + b_r) - (W_i xi + b_i)
             *   yi = (W_i xr + b_i) + (W_r xi + b_r)
             */
            for (int s = 0; s < NR_SSB_NRB; ++s) {
                yr += wr[s] * xr[s] - wi[s] * xi[s];
                yi += wi[s] * xr[s] + wr[s] * xi[s];
            }
            ur[d] = lrelu_f(yr, lrelu_slope);
            ui[d] = lrelu_f(yi, lrelu_slope);
        }

        /* ctok2: (64 -> 20) complex linear + residual add */
        for (int s = 0; s < NR_SSB_NRB; ++s) {
            const float *wr = blk->c2_wr + s * NR_SSB_MIXER_D_TOK_MIX;
            const float *wi = blk->c2_wi + s * NR_SSB_MIXER_D_TOK_MIX;
            float vr = blk->c2_br[s] - blk->c2_bi[s];
            float vi = blk->c2_bi[s] + blk->c2_br[s];
            for (int d = 0; d < NR_SSB_MIXER_D_TOK_MIX; ++d) {
                vr += wr[d] * ur[d] - wi[d] * ui[d];
                vi += wi[d] * ur[d] + wr[d] * ui[d];
            }
            ws->tok[s * NR_SSB_MIXER_D_MODEL + 2 * h]     += vr;
            ws->tok[s * NR_SSB_MIXER_D_MODEL + 2 * h + 1] += vi;
        }
    }
#endif

    /* Channel-Mixing MLP + residual */
    apply_channel_mlp_residual(
        ws->tok, ws->tok_ln, ws->ch_hid,
        blk->ln2_w, blk->ln2_b,
        blk->ch_fc1_w, blk->ch_fc1_b,
        blk->ch_fc2_w, blk->ch_fc2_b,
        lrelu_slope
    );
}

/* =========================================================================
 * Coarse STO/CFO Phase Slope Estimator & Separable Grid Rotator
 * ========================================================================= */

static void estimate_coarse_sto_cfo(
    const float rp_re[NR_SSB_NPILOTS],
    const float rp_im[NR_SSB_NPILOTS],
    float *wf_out,
    float *wt_out,
    float *cf_out,
    float *ct_out
) {
    /* Segments: s0[0..59], s1l[60..71], s1r[72..83], s2[84..143] */
    const int seg_start[4] = {0, 60, 72, 84};
    const int seg_len[4]   = {60, 12, 12, 60};

    float cf_re = 0.0f, cf_im = 0.0f, pow_f = 0.0f;
    for (int g = 0; g < 4; ++g) {
        int base = seg_start[g];
        int n = seg_len[g];
        for (int i = 0; i < n - 1; ++i) {
            float ar = rp_re[base + i + 1], ai = rp_im[base + i + 1];
            float br = rp_re[base + i],     bi = rp_im[base + i];
            /* a * conj(b) */
            cf_re += ar * br + ai * bi;
            cf_im += ai * br - ar * bi;
            pow_f += (ar * ar + ai * ai) + (br * br + bi * bi);
        }
    }
    pow_f = 0.5f * pow_f + 1e-8f;
    *wf_out = 0.25f * atan2f(cf_im, cf_re);
    *cf_out = clamp_f(sqrtf(cf_re * cf_re + cf_im * cf_im) / pow_f, 0.0f, 1.0f);

    float ct_re = 0.0f, ct_im = 0.0f, pow_t = 0.0f;
    for (int i = 0; i < 60; ++i) {
        float ar = rp_re[84 + i], ai = rp_im[84 + i];
        float br = rp_re[i],      bi = rp_im[i];
        ct_re += ar * br + ai * bi;
        ct_im += ai * br - ar * bi;
        pow_t += (ar * ar + ai * ai) + (br * br + bi * bi);
    }
    pow_t = 0.5f * pow_t + 1e-8f;
    *wt_out = 0.5f * atan2f(ct_im, ct_re);
    *ct_out = clamp_f(sqrtf(ct_re * ct_re + ct_im * ct_im) / pow_t, 0.0f, 1.0f);
}

static void rotate_grid_inplace(
    float grid[2 * NR_SSB_GRID_SIZE],
    float wf_eff,
    float wt_eff,
    float sign
) {
    float rot_kr[NR_SSB_NSC], rot_ki[NR_SSB_NSC];
    float rot_mr[NR_SSB_NSYM], rot_mi[NR_SSB_NSYM];

    for (int k = 0; k < NR_SSB_NSC; ++k) {
        float ang = sign * wf_eff * ((float)k - 119.5f);
        rot_kr[k] = cosf(ang);
        rot_ki[k] = sinf(ang);
    }
    for (int m = 0; m < NR_SSB_NSYM; ++m) {
        float ang = sign * wt_eff * ((float)m - 1.0f);
        rot_mr[m] = cosf(ang);
        rot_mi[m] = sinf(ang);
    }

    float *re_plane = grid;
    float *im_plane = grid + NR_SSB_GRID_SIZE;
    for (int k = 0; k < NR_SSB_NSC; ++k) {
        float kr = rot_kr[k], ki = rot_ki[k];
        int base = k * NR_SSB_NSYM;
        for (int m = 0; m < NR_SSB_NSYM; ++m) {
            float rr = kr * rot_mr[m] - ki * rot_mi[m];
            float ri = kr * rot_mi[m] + ki * rot_mr[m];
            float xr = re_plane[base + m];
            float xi = im_plane[base + m];
            re_plane[base + m] = xr * rr - xi * ri;
            im_plane[base + m] = xr * ri + xi * rr;
        }
    }
}

/* =========================================================================
 * Core Float32 Inference Entry Point
 * ========================================================================= */

int nr_ssb_mixer_estimate_from_pilots(
    const nr_ssb_mixer_model_t *model,
    nr_ssb_mixer_workspace_t *ws,
    const float rp_re[NR_SSB_NPILOTS],
    const float rp_im[NR_SSB_NPILOTS],
    uint16_t pci,
    float h_out_re[NR_SSB_GRID_SIZE],
    float h_out_im[NR_SSB_GRID_SIZE]
) {
    if (!model || !model->blob || !ws || !rp_re || !rp_im || !h_out_re || !h_out_im) {
        return -1;
    }

    /* 1. RMS pilot power normalization (exact positive scale-equivariance) */
    float p_sum = 0.0f;
    for (int i = 0; i < NR_SSB_NPILOTS; ++i) {
        p_sum += rp_re[i] * rp_re[i] + rp_im[i] * rp_im[i];
    }
    const float rms = sqrtf(p_sum / (float)NR_SSB_NPILOTS + 1e-12f);
    const float inv_rms = 1.0f / rms;
    for (int i = 0; i < NR_SSB_NPILOTS; ++i) {
        ws->rp_norm_re[i] = rp_re[i] * inv_rms;
        ws->rp_norm_im[i] = rp_im[i] * inv_rms;
    }

    /* 2. Exact LS-2D linear pre-interpolation -> ws->grid_in [2][240][3] */
    nr_ssb_ls2d_interpolate(ws->rp_norm_re, ws->rp_norm_im, pci, ws->grid_in);
    memcpy(ws->grid_base, ws->grid_in, sizeof(ws->grid_base));

    /* 3. Optional confidence-gated STO/CFO phase derotation (phase_equiv_hybrid) */
    float wf_eff = 0.0f, wt_eff = 0.0f;
    if (model->arch == NR_SSB_MIXER_PHASE_EQUIV_HYBRID) {
        float wf, wt, cf, ct;
        estimate_coarse_sto_cfo(ws->rp_norm_re, ws->rp_norm_im, &wf, &wt, &cf, &ct);
        float gf = sigmoid_f(model->gate_alpha_f * cf + model->gate_beta_f);
        float gt = sigmoid_f(model->gate_alpha_t * ct + model->gate_beta_t);
        wf_eff = gf * wf;
        wt_eff = gt * wt;
        rotate_grid_inplace(ws->grid_in,   wf_eff, wt_eff, -1.0f);
        rotate_grid_inplace(ws->grid_base, wf_eff, wt_eff, -1.0f);
    }

    /* 4. Stem -> token buffer ws->tok [20][128] + pos_emb */
#if NR_SSB_MIXER_USE_AVX2
    if (model->arch == NR_SSB_MIXER_SPECTRAL_DELAY_12X3) {
        stem_spectral_avx2(ws->grid_in, model->stem_conv0_w, model->stem_conv0_b, model->pos_emb, ws->tok);
    } else {
        stem_hybrid_conv0_avx2(ws->grid_in, ws->stem_mid, model->stem_conv0_w, model->stem_conv0_b, model->lrelu_slope);
        stem_hybrid_conv1_avx2(ws->stem_mid, model->stem_conv1_w, model->stem_conv1_b, model->pos_emb, ws->tok);
    }
#else
    if (model->arch == NR_SSB_MIXER_SPECTRAL_DELAY_12X3) {
        /* Conv2d(2 -> 128, k=(12,3), s=(12,3)) produces (128, 20, 1); transpose to (20, 128) */
        float stem_chw[NR_SSB_MIXER_D_MODEL * NR_SSB_NRB];
        conv2d_chw(
            ws->grid_in, stem_chw,
            model->stem_conv0_w, model->stem_conv0_b,
            2, 240, 3,
            NR_SSB_MIXER_D_MODEL, 12, 3,
            12, 3, 0, 0,
            0, model->lrelu_slope
        );
        for (int s = 0; s < NR_SSB_NRB; ++s) {
            for (int c = 0; c < NR_SSB_MIXER_D_MODEL; ++c) {
                ws->tok[s * NR_SSB_MIXER_D_MODEL + c] =
                    stem_chw[c * NR_SSB_NRB + s] + model->pos_emb[s * NR_SSB_MIXER_D_MODEL + c];
            }
        }
    } else {
        /* Overlapping stem: Conv2d(2->32, 5x3, p=2,1) + LReLU -> Conv2d(32->128, 16x3, s=12,3, p=2,0) */
        conv2d_chw(
            ws->grid_in, ws->stem_mid,
            model->stem_conv0_w, model->stem_conv0_b,
            2, 240, 3,
            NR_SSB_MIXER_STEM_CH, 5, 3,
            1, 1, 2, 1,
            1, model->lrelu_slope
        );
        float stem_chw[NR_SSB_MIXER_D_MODEL * NR_SSB_NRB];
        conv2d_chw(
            ws->stem_mid, stem_chw,
            model->stem_conv1_w, model->stem_conv1_b,
            NR_SSB_MIXER_STEM_CH, 240, 3,
            NR_SSB_MIXER_D_MODEL, 16, 3,
            12, 3, 2, 0,
            0, model->lrelu_slope
        );
        for (int s = 0; s < NR_SSB_NRB; ++s) {
            for (int c = 0; c < NR_SSB_MIXER_D_MODEL; ++c) {
                ws->tok[s * NR_SSB_MIXER_D_MODEL + c] =
                    stem_chw[c * NR_SSB_NRB + s] + model->pos_emb[s * NR_SSB_MIXER_D_MODEL + c];
            }
        }
    }
#endif

    /* 5. Mixer Backbone Blocks */
    if (model->arch == NR_SSB_MIXER_SPECTRAL_DELAY_12X3) {
        run_spectral_delay_block(&model->spec_blk[0], ws, model->lrelu_slope);
        run_spectral_delay_block(&model->spec_blk[1], ws, model->lrelu_slope);
        run_spectral_delay_block(&model->spec_blk[2], ws, model->lrelu_slope);
    } else {
        run_complex_token_block(&model->comp_blk[0], ws, model->lrelu_slope);
        run_spectral_delay_block(&model->spec_blk[0], ws, model->lrelu_slope);
        run_complex_token_block(&model->comp_blk[1], ws, model->lrelu_slope);
    }

    /* 6. Final LayerNorm + Head -> ws->grid_delta [2][240][3] */
    layernorm_tokens(ws->tok, ws->tok_ln, model->final_ln_w, model->final_ln_b, NR_SSB_NRB, NR_SSB_MIXER_D_MODEL);

#if NR_SSB_MIXER_USE_AVX2
    if (model->arch == NR_SSB_MIXER_SPECTRAL_DELAY_12X3) {
        float y_all[NR_SSB_NRB * 72];
        linear_batch_avx2(ws->tok_ln, y_all, model->head_w, model->head_b, NR_SSB_NRB, NR_SSB_MIXER_D_MODEL, 72, 0, 0, 0.0f);
        for (int rb = 0; rb < NR_SSB_NRB; ++rb) {
            const float *y_tok = y_all + rb * 72;
            memcpy(ws->grid_delta + (0 * NR_SSB_NSC + rb * 12) * NR_SSB_NSYM, y_tok + 0,  36 * sizeof(float));
            memcpy(ws->grid_delta + (1 * NR_SSB_NSC + rb * 12) * NR_SSB_NSYM, y_tok + 36, 36 * sizeof(float));
        }
    } else {
        head_hybrid_ref_avx2(
            ws->tok_ln,
            model->head_w, model->head_b,
            model->ref_conv0_w, model->ref_conv0_b,
            model->ref_conv1_w, model->ref_conv1_b,
            model->lrelu_slope,
            ws->grid_delta
        );
    }
#else
    if (model->arch == NR_SSB_MIXER_SPECTRAL_DELAY_12X3) {
        float y_tok[2 * 12 * 3];
        for (int rb = 0; rb < NR_SSB_NRB; ++rb) {
            linear_vec(
                ws->tok_ln + rb * NR_SSB_MIXER_D_MODEL,
                y_tok,
                model->head_w, model->head_b,
                NR_SSB_MIXER_D_MODEL, 72
            );
            for (int ri = 0; ri < 2; ++ri) {
                for (int dk = 0; dk < 12; ++dk) {
                    int k = rb * 12 + dk;
                    for (int m = 0; m < 3; ++m) {
                        ws->grid_delta[(ri * NR_SSB_NSC + k) * NR_SSB_NSYM + m] =
                            y_tok[(ri * 12 + dk) * 3 + m];
                    }
                }
            }
        }
    } else {
        float y_tok[NR_SSB_MIXER_HEAD_CH * 12 * 3];
        for (int rb = 0; rb < NR_SSB_NRB; ++rb) {
            linear_vec(
                ws->tok_ln + rb * NR_SSB_MIXER_D_MODEL,
                y_tok,
                model->head_w, model->head_b,
                NR_SSB_MIXER_D_MODEL, NR_SSB_MIXER_HEAD_CH * 36
            );
            for (int c = 0; c < NR_SSB_MIXER_HEAD_CH; ++c) {
                for (int dk = 0; dk < 12; ++dk) {
                    int k = rb * 12 + dk;
                    for (int m = 0; m < 3; ++m) {
                        ws->head_mid[(c * NR_SSB_NSC + k) * NR_SSB_NSYM + m] =
                            y_tok[(c * 12 + dk) * 3 + m];
                    }
                }
            }
        }
        conv2d_chw(
            ws->head_mid, ws->ref_mid,
            model->ref_conv0_w, model->ref_conv0_b,
            NR_SSB_MIXER_HEAD_CH, 240, 3,
            NR_SSB_MIXER_HEAD_CH, 5, 3,
            1, 1, 2, 1,
            1, model->lrelu_slope
        );
        conv2d_chw(
            ws->ref_mid, ws->grid_delta,
            model->ref_conv1_w, model->ref_conv1_b,
            NR_SSB_MIXER_HEAD_CH, 240, 3,
            2, 3, 3,
            1, 1, 1, 1,
            0, model->lrelu_slope
        );
    }
#endif

    /* 7. Residual connection: h_norm = grid_base + grid_delta */
    for (int i = 0; i < 2 * NR_SSB_GRID_SIZE; ++i) {
        ws->grid_base[i] += ws->grid_delta[i];
    }

    /* 8. Inverse phase re-rotation (phase_equiv_hybrid) */
    if (model->arch == NR_SSB_MIXER_PHASE_EQUIV_HYBRID) {
        rotate_grid_inplace(ws->grid_base, wf_eff, wt_eff, +1.0f);
    }

    /* 9. Rescale by original pilot RMS and write symbol-major [m * 240 + k] output */
    const float *re_plane = ws->grid_base;
    const float *im_plane = ws->grid_base + NR_SSB_GRID_SIZE;
    for (int m = 0; m < NR_SSB_NSYM; ++m) {
        for (int k = 0; k < NR_SSB_NSC; ++k) {
            int src = k * NR_SSB_NSYM + m;
            int dst = m * NR_SSB_NSC + k;
            h_out_re[dst] = re_plane[src] * rms;
            h_out_im[dst] = im_plane[src] * rms;
        }
    }
    return 0;
}

/* =========================================================================
 * OAI c16_t 3-Symbol SSB Wrapper
 * ========================================================================= */

int nr_ssb_mixer_estimate_ssb_c16(
    const nr_ssb_mixer_model_t *model,
    nr_ssb_mixer_workspace_t *ws,
    const nr_ssb_c16_t *const rx_ssb_sym[3],
    uint16_t pci,
    uint8_t ibar_ssb,
    float out_scale,
    nr_ssb_c16_t *const dl_ch_est[3]
) {
    if (!model || !ws || !rx_ssb_sym || !dl_ch_est) {
        return -1;
    }
    for (int m = 0; m < 3; ++m) {
        if (!rx_ssb_sym[m] || !dl_ch_est[m]) {
            return -2;
        }
    }

    /* 1. Generate 144 QPSK PBCH DM-RS reference symbols */
    float dmrs_re[NR_SSB_NPILOTS];
    float dmrs_im[NR_SSB_NPILOTS];
    nr_ssb_generate_pbch_dmrs(pci, ibar_ssb, dmrs_re, dmrs_im);

    /* 2. Extract 144 pilot REs from rx_ssb_sym[0..2] and de-rotate: r_p = y_p * conj(x_p) */
    const int v = (int)(pci % 4u);
    float rp_re[NR_SSB_NPILOTS];
    float rp_im[NR_SSB_NPILOTS];
    int p_idx = 0;

    /* Sym 0 (SSB sym 1): 60 pilots */
    for (int i = 0; i < 60; ++i, ++p_idx) {
        nr_ssb_c16_t y = rx_ssb_sym[0][4 * i + v];
        float yr = (float)y.r, yi = (float)y.i;
        float dr = dmrs_re[p_idx], di = dmrs_im[p_idx];
        rp_re[p_idx] = yr * dr + yi * di;
        rp_im[p_idx] = yi * dr - yr * di;
    }
    /* Sym 1 (SSB sym 2) left: 12 pilots */
    for (int i = 0; i < 12; ++i, ++p_idx) {
        nr_ssb_c16_t y = rx_ssb_sym[1][4 * i + v];
        float yr = (float)y.r, yi = (float)y.i;
        float dr = dmrs_re[p_idx], di = dmrs_im[p_idx];
        rp_re[p_idx] = yr * dr + yi * di;
        rp_im[p_idx] = yi * dr - yr * di;
    }
    /* Sym 1 (SSB sym 2) right: 12 pilots */
    for (int i = 0; i < 12; ++i, ++p_idx) {
        nr_ssb_c16_t y = rx_ssb_sym[1][192 + 4 * i + v];
        float yr = (float)y.r, yi = (float)y.i;
        float dr = dmrs_re[p_idx], di = dmrs_im[p_idx];
        rp_re[p_idx] = yr * dr + yi * di;
        rp_im[p_idx] = yi * dr - yr * di;
    }
    /* Sym 2 (SSB sym 3): 60 pilots */
    for (int i = 0; i < 60; ++i, ++p_idx) {
        nr_ssb_c16_t y = rx_ssb_sym[2][4 * i + v];
        float yr = (float)y.r, yi = (float)y.i;
        float dr = dmrs_re[p_idx], di = dmrs_im[p_idx];
        rp_re[p_idx] = yr * dr + yi * di;
        rp_im[p_idx] = yi * dr - yr * di;
    }

    /* 3. Run scale-equivariant neural channel estimation in float32 */
    float h_re[NR_SSB_GRID_SIZE];
    float h_im[NR_SSB_GRID_SIZE];
    int rc = nr_ssb_mixer_estimate_from_pilots(model, ws, rp_re, rp_im, pci, h_re, h_im);
    if (rc != 0) {
        return rc;
    }

    /* 4. Quantize back to OAI c16_t with saturation */
    for (int m = 0; m < 3; ++m) {
        for (int k = 0; k < NR_SSB_NSC; ++k) {
            int idx = m * NR_SSB_NSC + k;
            dl_ch_est[m][k].r = float_to_s16_sat(h_re[idx] * out_scale);
            dl_ch_est[m][k].i = float_to_s16_sat(h_im[idx] * out_scale);
        }
    }
    return 0;
}
