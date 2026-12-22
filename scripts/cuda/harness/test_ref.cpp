/*
 * test_ref.cpp - host check that the harness's scalar CPU reference agrees with
 * the ggml golden vectors in scripts/fixtures/slm/golden_ops.rec. Every GPU
 * kernel is judged against this reference on the board, so it must be right
 * first. Plain g++, no CUDA.
 */
#include <cassert>

#include "../slm/slm_chunks.h"
#include "gguf_lite.h"
#include "slm_cpu_ref.h"

static std::map<std::string, std::vector<uint8_t>> R;

static std::vector<float> f32s(const std::string &n)
{
    const auto &b = R.at(n);
    std::vector<float> v(b.size() / 4);
    memcpy(v.data(), b.data(), b.size());
    return v;
}

static h16 fp16s(const std::string &n)
{
    const auto f = f32s(n);
    h16 v(f.size());
    for (size_t i = 0; i < f.size(); i++) {
        v[i] = gg_f32_to_f16(f[i]);
    }
    return v;
}

static int fails = 0;

/*
 * slm_rope's control flow, one warp of 32 lanes per head, against the CPU
 * reference. A truncating chunk count skipped every pair at head_dim 32, which
 * is what tiny_qwen2.gguf uses: the kernel returned its input untouched.
 */
static void check_rope_coverage(int hd)
{
    const int half_hd = hd >> 1, nh = 2;
    std::vector<float> table;
    ref_rope_table(hd, 8, 1000000.0f, table);
    h16 in((size_t)nh * hd);
    for (size_t i = 0; i < in.size(); i++) {
        in[i] = gg_f32_to_f16(1.0f + 0.03125f * (float)i);
    }
    const uint32_t pos = 5;
    h16 want = in, got = in;
    ref_rope(table, &pos, nh, hd, 1, want.data());
    std::vector<int> visits(in.size(), 0);
    const float *t = &table[(size_t)pos * hd];
    for (int head = 0; head < nh; head++) {
        const size_t base = (size_t)head * hd;
        for (int c = 0; c < SLM_ROPE_CHUNKS(half_hd); c++) {
            for (int l = 0; l < 32; l++) {
                const int i = (c << 5) + l;
                if (i >= half_hd) {
                    continue;
                }
                const float v0 = gg_f16_to_f32(in[base + i]);
                const float v1 = gg_f16_to_f32(in[base + i + half_hd]);
                got[base + i] = gg_f32_to_f16(v0 * t[2 * i] - v1 * t[2 * i + 1]);
                got[base + i + half_hd] = gg_f32_to_f16(v0 * t[2 * i + 1] + v1 * t[2 * i]);
                visits[base + i]++;
                visits[base + i + half_hd]++;
            }
        }
    }
    bool ok = got == want && got != in;
    for (int v : visits) {
        ok = ok && v == 1;
    }
    printf("rope coverage hd=%-3d every element rotated once: %s\n", hd, ok ? "PASS" : "FAIL");
    fails += !ok;
}

/*
 * slm_add_w8's and slm_swiglu_w8's control flow (#1166): over the whole grid,
 * every element is written exactly once and none past the end, on at most 64
 * CTAs. 573440 and 524288 are Qwen's and Llama's SwiGLU at 64 rows.
 * Only the index arithmetic of slm_chunks.h is the kernels' own here. The loop
 * and its two branches are a copy, so this cannot see an error in theirs:
 * ew_w8_check.cu runs the compiled kernels on the board for that.
 */
static void check_span_coverage(unsigned total)
{
    const unsigned span = SLM_SPAN_OF(total), grid = SLM_SPAN_GRID(total);
    std::vector<uint8_t> visits(total, 0);
    bool ok = grid >= 1 && grid <= 64;
    for (unsigned cta = 0; cta < grid; cta++) {
        for (unsigned w = 0; w < 8; w++) {
            for (unsigned l = 0; l < 32; l++) {
                for (unsigned s = 0; s < span; s++) {
                    const unsigned i = SLM_SPAN_ELEM(cta, span, s, w, l);
                    if (i + 1u < total) {
                        visits[i]++;
                        visits[i + 1]++;
                    } else if (i < total) {
                        visits[i]++;
                    }
                }
            }
        }
    }
    for (uint8_t v : visits) {
        ok = ok && v == 1;
    }
    printf("span coverage total=%-6u grid %2u span %2u every element once: %s\n", total, grid, span,
           ok ? "PASS" : "FAIL");
    fails += !ok;
}

static void cmp_f32(const char *name, const float *got, const std::vector<float> &want, float tol)
{
    double worst = 0;
    for (size_t i = 0; i < want.size(); i++) {
        worst = std::max(worst, (double)fabsf(got[i] - want[i]) / (fabsf(want[i]) + 1e-3));
    }
    const bool ok = worst <= tol;
    printf("%-14s worst relative error %.2e, tol %.1e: %s\n", name, worst, tol, ok ? "PASS" : "FAIL");
    fails += !ok;
}

/* FP16 output against a real-valued reference: half a ULP plus 3e-6 relative. */
static void cmp_h16(const char *name, const h16 &got, const std::vector<float> &want, float ulps)
{
    double worst = 0;
    for (size_t i = 0; i < want.size(); i++) {
        const float a = fabsf(want[i]);
        int e;
        frexpf(a < 6.103515625e-05f ? 6.103515625e-05f : a, &e);
        const float half = ldexpf(0.5f, e - 11);
        const double err = fabsf(gg_f16_to_f32(got[i]) - want[i]) - 3e-6f * a;
        worst = std::max(worst, err / half);
    }
    const bool ok = worst <= ulps;
    printf("%-14s worst error %.2f half-ULP, tol %.2f: %s\n", name, worst, ulps, ok ? "PASS" : "FAIL");
    fails += !ok;
}

/*
 * The HMMA kernels pair each weight byte with an x element by address, in a
 * permuted column order. Replay that map on real blocks: every element of a
 * block must be reached once, and the value read at that byte must decode to
 * the weight of the element it is paired with.
 */
static void check_q4k_map(const uint8_t *blk)
{
    float y[256];
    gg_q4k_block(blk, y);
    uint16_t dh, mh;
    memcpy(&dh, blk, 2);
    memcpy(&mh, blk + 2, 2);
    const float d = gg_f16_to_f32(dh), dmin = gg_f16_to_f32(mh);
    int seen[256] = {0};
    bool ok = true;
    for (int j = 0; j < 4; j++) {
        for (int c = 0; c < 4; c++) {
            for (int i = 0; i < 8; i++) {
                const uint8_t q = blk[16 + j * 32 + 8 * c + i];
                for (int hi = 0; hi < 2; hi++) {
                    const int e = j * 64 + hi * 32 + 8 * c + i;
                    uint32_t sc, mn;
                    gg_q4k_scale_min(blk + 4, 2 * j + hi, sc, mn);
                    const uint32_t n = hi ? (q >> 4) : (q & 15);
                    /* Offset encoding: h = 1 + n/16. */
                    const float h = 1.0f + (float)n / 16.0f;
                    const float w = 16.0f * d * (float)sc * (h - 1.0f) - dmin * (float)mn;
                    ok = ok && fabsf(w - y[e]) <= 1e-5f * (fabsf(y[e]) + 1e-3f);
                    seen[e]++;
                }
            }
        }
    }
    for (int v : seen) {
        ok = ok && v == 1;
    }
    printf("q4k byte map   every element reached once, right value: %s\n", ok ? "PASS" : "FAIL");
    fails += !ok;
}

static void check_q6k_map(const uint8_t *blk)
{
    float y[256];
    gg_q6k_block(blk, y);
    uint16_t dh;
    memcpy(&dh, blk + 208, 2);
    const float d = gg_f16_to_f32(dh);
    int seen[256] = {0};
    bool ok = true;
    for (int h = 0; h < 2; h++) {
        for (int t = 0; t < 2; t++) {
            for (int c = 0; c < 4; c++) {
                const int l = t * 16 + 4 * c;
                for (int g = 0; g < 4; g++) {
                    for (int i = 0; i < 4; i++) {
                        const uint8_t ql = blk[h * 64 + (g & 1) * 32 + l + i];
                        const uint8_t qh = blk[128 + h * 32 + l + i];
                        const int q = (((g >> 1) ? (ql >> 4) : (ql & 15))) |
                                      (((qh >> (2 * g)) & 3) << 4);
                        const int8_t sc = (int8_t)blk[192 + h * 8 + 2 * g + t];
                        const int e = h * 128 + g * 32 + l + i;
                        /* Offset encoding: hv = 1 + q/64, w = f * (64*hv - 96). */
                        const float hv = 1.0f + (float)q / 64.0f;
                        const float w = d * (float)sc * (64.0f * hv - 96.0f);
                        ok = ok && fabsf(w - y[e]) <= 1e-5f * (fabsf(y[e]) + 1e-3f);
                        seen[e]++;
                    }
                }
            }
        }
    }
    for (int v : seen) {
        ok = ok && v == 1;
    }
    printf("q6k byte map   every element reached once, right value: %s\n", ok ? "PASS" : "FAIL");
    fails += !ok;
}

int main(int argc, char **argv)
{
    R = read_rec(argc > 1 ? argv[1] : "scripts/fixtures/slm/golden_ops.rec");

    {
        const auto &b = R.at("q4k.bytes");
        std::vector<float> y(b.size() / 144 * 256);
        for (size_t i = 0; i < b.size() / 144; i++) {
            gg_q4k_block(&b[i * 144], &y[i * 256]);
        }
        cmp_f32("q4k dequant", y.data(), f32s("q4k.dequant"), 1e-5f);
    }
    {
        const auto &b = R.at("q6k.bytes");
        std::vector<float> y(b.size() / 210 * 256);
        for (size_t i = 0; i < b.size() / 210; i++) {
            gg_q6k_block(&b[i * 210], &y[i * 256]);
        }
        cmp_f32("q6k dequant", y.data(), f32s("q6k.dequant"), 1e-5f);
    }
    {
        const h16 x = fp16s("rmsnorm.x");
        const auto gamma = f32s("rmsnorm.gamma");
        const auto want = f32s("rmsnorm.out");
        h16 out(x.size());
        /* ggml's norm eps in the generator is llama.cpp's default for the model. */
        ref_rmsnorm(x.data(), gamma.data(), 1e-6f, (int)x.size(), 1, out.data());
        cmp_h16("rmsnorm", out, want, 2.02f);
    }
    {
        const auto p = f32s("rope.params");
        const auto positions = f32s("rope.positions");
        const int hd = (int)p[0], nh = (int)p[1];
        int maxp = 0;
        for (float v : positions) {
            maxp = std::max(maxp, (int)v);
        }
        std::vector<float> table;
        ref_rope_table(hd, maxp + 1, p[2], table);
        for (size_t i = 0; i < positions.size(); i++) {
            h16 v = fp16s("rope.x");
            const uint32_t pos = (uint32_t)positions[i];
            ref_rope(table, &pos, nh, hd, 1, v.data());
            char name[32];
            snprintf(name, sizeof name, "rope pos=%u", pos);
            cmp_h16(name, v, f32s("rope.out." + std::to_string(i)), 2.02f);
        }
    }
    {
        const auto d = f32s("gqa.dims");
        const int nq = (int)d[0], nk = (int)d[1], dim = (int)d[2], seq = (int)d[3];
        const h16 q = fp16s("gqa.q"), k = fp16s("gqa.k"), v = fp16s("gqa.v");
        h16 out((size_t)nq * dim);
        const uint32_t pos = (uint32_t)seq - 1;
        ref_gqa(q.data(), k.data(), v.data(), &pos, nq, nk, dim, 1, out.data());
        cmp_h16("gqa", out, f32s("gqa.out"), 2.02f);
    }
    {
        const h16 g = fp16s("swiglu.gate"), u = fp16s("swiglu.up");
        h16 out(g.size());
        ref_swiglu(g.data(), u.data(), g.size(), out.data());
        /* Two rounding points, see check_swiglu in runtime/src/slm/golden.rs. */
        cmp_h16("swiglu", out, f32s("swiglu.out"), 4.0f);
    }
    for (int hd : {32, 64, 128, 256}) {
        check_rope_coverage(hd);
    }
    for (unsigned total : {1u, 2u, 511u, 512u, 513u, 1537u, 8960u, 32767u, 32768u, 32769u, 98304u,
                           524288u, 573440u}) {
        check_span_coverage(total);
    }
    check_q4k_map(R.at("q4k.bytes").data());
    check_q6k_map(R.at("q6k.bytes").data());
    printf("%s\n", fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
