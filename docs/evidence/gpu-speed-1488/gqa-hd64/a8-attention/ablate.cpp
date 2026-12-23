#include "gqa_emu.h"
#define SLM_GQA_EMU 1
#include "slm_gqa_hmma.cu"
#include "gqa_check.h"
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
typedef uint16_t u16;
static const GqaShape S{32, 8, 64};
/* slm_gqa_w8 (slm_ops.cu), one CTA: per lane FP32 sums with fused
 * multiply-adds as nvcc contracts them, butterfly sums, 8 interleaved warps. */
template <int NW, bool SP> static void w8_cta(const u16 *q, const u16 *k, const u16 *v, int T, u16 *o, int hkv)
{
    using gqemu::h2f; const int hd = 64, per = 512; const float is = 1.0f / sqrtf(64.0f);
    auto fexp = [](float x) { return gq_ex2(x * 1.4426950408889634f); };
    static thread_local float acc[8][64]; float mxs[8], sums[8], fq[64];
    for (int i = 0; i < hd; i++) fq[i] = h2f(q[i]);
    for (int w = 0; w < NW; w++) {
        for (float &a : acc[w]) a = 0;
        float mx = -INFINITY, sum = 0; bool first = true;
        for (int t = w; t < T; t += NW) {
            const size_t off = (size_t)t * per + (size_t)hkv * hd; float a[32], b[32];
            for (int l = 0; l < 32; l++) { a[l] = fmaf(fq[l], h2f(k[off + l]), 0.0f); a[l] = fmaf(fq[32 + l], h2f(k[off + 32 + l]), a[l]); }
            for (int m = 16; m > 0; m >>= 1) { for (int l = 0; l < 32; l++) b[l] = a[l] + a[l ^ m]; memcpy(a, b, sizeof a); }
            const float lg = a[0] * is;
            if (lg > mx) { const float f = first ? 0.0f : fexp(mx - lg); sum *= f; for (float &x : acc[w]) x *= f; mx = lg; }
            first = false; float p = fexp(lg - mx); if (SP) { const float a1 = h2f(gqemu::f2h(p)); p = a1 + h2f(gqemu::f2h(p - a1)); } sum += p;
            for (int i = 0; i < hd; i++) acc[w][i] = fmaf(p, h2f(v[off + i]), acc[w][i]);
        }
        mxs[w] = mx; sums[w] = sum;
    }
    float gm = -INFINITY, tot = 0, f[8];
    for (int i = 0; i < NW; i++) gm = fmaxf(gm, mxs[i]);
    for (int i = 0; i < NW; i++) { f[i] = sums[i] > 0 ? expf(mxs[i] - gm) : 0.0f; tot = fmaf(f[i], sums[i], tot); }
    const float inv = tot > 0 ? 1.0f / tot : 0.0f;
    for (int i = 0; i < hd; i++) { float a = 0; for (int m = 0; m < NW; m++) a = fmaf(f[m], acc[m][i], a); o[i] = gqemu::f2h(a * inv); }
}
static void *mapf(const char *p, size_t &n)
{
    int fd = open(p, O_RDONLY); if (fd < 0) { perror(p); exit(3); } n = lseek(fd, 0, SEEK_END);
    void *m = mmap(nullptr, n, PROT_READ, MAP_PRIVATE, fd, 0); close(fd); return m;
}
int main(int argc, char **argv)
{   /* real <attn.bin> <end.kv> <layer> <first pos> <rows> <pf|dec> */
    if (argc != 7) return 2;
    size_t na, nk; const uint8_t *A = (const uint8_t *)mapf(argv[1], na), *KV = (const uint8_t *)mapf(argv[2], nk);
    const int L = atoi(argv[3]), p0 = atoi(argv[4]), B = atoi(argv[5]); const bool dec = std::string(argv[6]) == "dec";
    const size_t rec = 8 + 8192, cap = 4096, half = cap * 512 * 16;
    if (nk != 8 + 4 * half) return 3;
    const u16 *K = (const u16 *)(KV + 8) + (size_t)L * cap * 512, *V = K + half;
    GqaData d; d.B = B; d.tmax = p0 + B; d.cap = d.tmax; std::vector<u16> cpu;
    for (int b = 0; b < B; b++) {
        const uint8_t *r = A + ((size_t)(p0 + b - 2048) * 16 + L) * rec; uint32_t h[2]; memcpy(h, r, 8);
        if (h[0] != (uint32_t)(p0 + b) || h[1] != (uint32_t)L) { fprintf(stderr, "record order\n"); return 3; }
        d.pos.push_back(h[0]); const u16 *x = (const u16 *)(r + 8);
        d.q.insert(d.q.end(), x, x + 2048); cpu.insert(cpu.end(), x + 2048, x + 4096);
    }
    d.k.assign(K, K + (size_t)d.tmax * 512); d.v.assign(V, V + (size_t)d.tmax * 512);
    std::vector<double> ref; gqa_ref_exact(S, d, ref);
    u16 *q16 = (u16 *)aligned_alloc(16, d.q.size() * 2), *k16 = (u16 *)aligned_alloc(16, d.k.size() * 2), *v16 = (u16 *)aligned_alloc(16, d.v.size() * 2);
    memcpy(q16, d.q.data(), d.q.size() * 2); memcpy(k16, d.k.data(), d.k.size() * 2); memcpy(v16, d.v.data(), d.v.size() * 2);
    std::vector<u16> hd(d.q.size(), 0x7E00), w8(d.q.size(), 0x7E00), w8s(d.q.size(), 0x7E00), w1(d.q.size(), 0x7E00), w1s(d.q.size(), 0x7E00);
    for (int b = 0; b < B; b++) for (int h = 0; h < 32; h++) w8_cta<8, false>(q16 + (b * 32 + h) * 64, k16, v16, (int)d.pos[b] + 1, &w8[(b * 32 + h) * 64], h / 4);
    for (int b = 0; b < B; b++) for (int h = 0; h < 32; h++) w8_cta<8, true>(q16 + (b * 32 + h) * 64, k16, v16, (int)d.pos[b] + 1, &w8s[(b * 32 + h) * 64], h / 4);
    for (int b = 0; b < B; b++) for (int h = 0; h < 32; h++) w8_cta<1, false>(q16 + (b * 32 + h) * 64, k16, v16, (int)d.pos[b] + 1, &w1[(b * 32 + h) * 64], h / 4);
    for (int b = 0; b < B; b++) for (int h = 0; h < 32; h++) w8_cta<1, true>(q16 + (b * 32 + h) * 64, k16, v16, (int)d.pos[b] + 1, &w1s[(b * 32 + h) * 64], h / 4);
    if (dec) {
        static gq_dec_smem<GQ_DS_HD64, GQ_NR_HD64> sm;
        for (int hkv = 0; hkv < 8; hkv++) for (int sl = 0; sl < 64 / GQ_DS_HD64; sl++)
            gqemu::run_cta(GQ_DEC_WARPS, &sm, sizeof sm, [&](int lane, int w) { gqa_dec_body<true, 64, GQ_DS_HD64, GQ_NR_HD64>(q16, k16, v16, d.pos.data(), hd.data(), 32, 8, 64, B, lane, w, hkv, sl, &sm); });
    } else {
        static gq_pf_smem<64> sm; const int gy = ((B * 4 + 15) / 16 + GQ_PF_WARPS - 1) / GQ_PF_WARPS;
        for (int hkv = 0; hkv < 8; hkv++) for (int y = 0; y < gy; y++)
            gqemu::run_cta(GQ_PF_WARPS, &sm, sizeof sm, [&](int lane, int w) { gqa_pf_body<true, 64>(q16, k16, v16, d.pos.data(), hd.data(), 32, 8, 64, B, lane, w, hkv, y, &sm); });
    }
    double mr = 0; for (double r : ref) mr += r * r; mr = std::sqrt(mr / ref.size());
    const std::vector<u16> *o[5] = {&hd, &w8, &w8s, &w1, &w1s}; const char *nm[5] = {"hd64", "w8", "w8+split", "1chain", "1chain+split"};
    for (int i = 0; i < 5; i++) {
        const GqaErr e = gqa_compare(*o[i], ref); double s = 0;
        for (size_t j = 0; j < ref.size(); j++) { const double x = gg_f16_to_f32((*o[i])[j]) - ref[j]; s += x * x; }
        printf("%s %d layer %2d %-4s ulp max %.4f mean %.4f abs max %.3e rms err %.4e rms ref %.4e over %ld nonfinite %ld %s\n", dec ? "dec" : "pf", p0, L, nm[i], e.max_ulp, e.mean_ulp, e.max_abs, std::sqrt(s / ref.size()), mr, e.over, e.nonfinite, e.pass ? "PASS" : "FAIL");
    }
}
