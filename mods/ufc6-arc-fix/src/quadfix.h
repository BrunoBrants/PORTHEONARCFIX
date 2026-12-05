/* 1.8: quad_fix. The engine emulates the PS5's quad (2x2 pixel) operations, such as its own derivatives,
   with subgroup shuffles in fragment shaders. Vulkan does not promise that the helper pixels of a quad
   take part in those shuffles; NVIDIA and AMD always run whole quads, Intel may not. This patch adds
   VK_KHR_shader_quad_control's RequireFullQuadsKHR (bit 1) and VK_KHR_shader_maximal_reconvergence's
   MaximallyReconvergesKHR (bit 2) to every fragment entry point that uses subgroup operations.
   Returns a malloc'd copy (caller frees) or NULL when the module is left as it is. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int qf_str_words(const char *s) { return (int)(strlen(s) + 1 + 3) / 4; }
static uint32_t *qf_put_ext(uint32_t *o, const char *s)
{
    int n = qf_str_words(s); o[0] = (uint32_t)((n + 1) << 16) | 10u; memset(o + 1, 0, n * 4); memcpy(o + 1, s, strlen(s)); return o + 1 + n;
}
static uint32_t *quadfix_patch(const uint32_t *c, size_t words, int mode, size_t *out_words)
{
    if (!c || words < 5 || c[0] != 0x07230203u || !(mode & 3)) return NULL;
    size_t last_cap = 0, last_ep = 0; uint32_t frag[8]; int nfrag = 0, uses_sg = 0, has_qc_cap = 0;
    int has_full = 0, has_maxr = 0;
    for (size_t i = 5; i < words; ) {
        uint32_t wc = c[i] >> 16, op = c[i] & 0xffff;
        if (!wc || i + wc > words) return NULL;
        if (op == 17) { last_cap = i + wc; if (wc > 1) { uint32_t cap = c[i + 1]; if (cap >= 61 && cap <= 68) uses_sg = 1; if (cap == 5087) has_qc_cap = 1; } }
        else if (op == 15) { last_ep = i + wc; if (wc > 2 && c[i + 1] == 4 && nfrag < 8) frag[nfrag++] = c[i + 2]; }
        else if (op == 16 && wc > 2) { if (c[i + 2] == 5089) has_full = 1; if (c[i + 2] == 6023) has_maxr = 1; }
        else if (op == 54) break;   /* first OpFunction: the preamble is over */
        i += wc;
    }
    if (!nfrag || !uses_sg || !last_cap || !last_ep || last_ep < last_cap) return NULL;
    int want_full = (mode & 1) && !has_full, want_maxr = (mode & 2) && !has_maxr;
    if (!want_full && !want_maxr) return NULL;
    const char *e1 = "SPV_KHR_quad_control", *e2 = "SPV_KHR_maximal_reconvergence";
    size_t add_pre = 0, add_em = 0;
    if (want_full) { add_pre += (has_qc_cap ? 0 : 2) + 1 + qf_str_words(e1); add_em += 3 * nfrag; }
    if (want_maxr) { add_pre += 1 + qf_str_words(e2); add_em += 3 * nfrag; }
    uint32_t *o = (uint32_t *)malloc((words + add_pre + add_em) * 4), *p = o;
    if (!o) return NULL;
    memcpy(p, c, last_cap * 4); p += last_cap;
    if (want_full && !has_qc_cap) { p[0] = (2u << 16) | 17u; p[1] = 5087; p += 2; }
    if (want_full) p = qf_put_ext(p, e1);
    if (want_maxr) p = qf_put_ext(p, e2);
    memcpy(p, c + last_cap, (last_ep - last_cap) * 4); p += last_ep - last_cap;
    for (int f = 0; f < nfrag; f++) {
        if (want_full) { p[0] = (3u << 16) | 16u; p[1] = frag[f]; p[2] = 5089; p += 3; }
        if (want_maxr) { p[0] = (3u << 16) | 16u; p[1] = frag[f]; p[2] = 6023; p += 3; }
    }
    memcpy(p, c + last_ep, (words - last_ep) * 4); p += words - last_ep;
    *out_words = (size_t)(p - o);
    return o;
}
