/* 1.9.7 pkrtz: GLSL.std.450 PackHalf2x16 rounds to nearest on Intel, while the PS5 instruction it stands for
   (v_cvt_pkrtz_f16_f32) rounds toward zero. After each PackHalf2x16 this adds a fix-up: per half, if the
   rounded value is larger in magnitude than the input, step its bits down by one (that is the toward-zero result,
   and also turns an overflow to infinity into the largest finite half). Returns a new malloc'd module or NULL. */
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static uint32_t *pkrtz_patch(const uint32_t *code, size_t nw, size_t *out_words, int *n_fixed)
{
    *n_fixed = 0;
    if (nw < 5 || code[0] != 0x07230203) return NULL;
    uint32_t glsl = 0, t_uint = 0, t_float = 0, t_bool = 0, t_v2f = 0;
    size_t first_fn = 0; int has_pack = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = code[i] & 0xffff, len = code[i] >> 16; if (!len || i + len > nw) return NULL;
        if (op == 11 && len >= 3 && !strcmp((const char *)&code[i + 2], "GLSL.std.450")) glsl = code[i + 1];
        else if (op == 21 && code[i + 2] == 32 && code[i + 3] == 0) t_uint = code[i + 1];
        else if (op == 22 && code[i + 2] == 32) t_float = code[i + 1];
        else if (op == 20) t_bool = code[i + 1];
        else if (op == 54 && !first_fn) first_fn = i;
        else if (op == 12 && glsl && code[i + 3] == glsl && code[i + 4] == 58) has_pack = 1;
        i += len;
    }
    if (!has_pack || !glsl || !t_uint || !t_float || !first_fn) return NULL;
    for (size_t i = 5; i < first_fn;) {   /* v2float */
        uint32_t op = code[i] & 0xffff, len = code[i] >> 16;
        if (op == 23 && code[i + 2] == t_float && code[i + 3] == 2) t_v2f = code[i + 1];
        i += len;
    }
    if (!t_v2f) return NULL;
    uint32_t bound = code[3];
    uint32_t *o = (uint32_t *)malloc((nw * 3 + 64) * 4 + 1024 * 1024); if (!o) return NULL;
    size_t k = 0, cap = nw * 3 + 64 + 256 * 1024;
    memcpy(o, code, 5 * 4); k = 5;
    uint32_t c0 = 0, c1 = 0, c16 = 0, cffff = 0, c10000 = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = code[i] & 0xffff, len = code[i] >> 16;
        if (i == first_fn) {   /* new constants (and bool) go at the end of the declarations */
            if (!t_bool) { t_bool = bound++; o[k++] = (2u << 16) | 20; o[k++] = t_bool; }
            c0 = bound++; c1 = bound++; c16 = bound++; cffff = bound++; c10000 = bound++;
            uint32_t v[5] = {0, 1, 16, 0xffff, 0x10000}, id[5] = {c0, c1, c16, cffff, c10000};
            for (int j = 0; j < 5; j++) { o[k++] = (4u << 16) | 43; o[k++] = t_uint; o[k++] = id[j]; o[k++] = v[j]; }
        }
        if (k + len + 64 > cap) { free(o); return NULL; }
        if (op == 12 && len == 6 && code[i + 3] == glsl && code[i + 4] == 58 && code[i + 1] == t_uint) {
            uint32_t res = code[i + 2], v = code[i + 5], tmp = bound++;
            o[k++] = code[i]; o[k++] = t_uint; o[k++] = tmp; o[k++] = glsl; o[k++] = 58; o[k++] = v;
            uint32_t e0 = bound++, e1 = bound++, lo = bound++, hi = bound++, ul = bound++, uh = bound++, fl = bound++, fh = bound++;
            uint32_t al = bound++, ah = bound++, bl = bound++, bh = bound++, gl = bound++, gh = bound++, dl = bound++, dh = bound++, d = bound++;
#define I(n, ...) do { uint32_t a_[] = {__VA_ARGS__}; o[k++] = ((uint32_t)(n) << 16) | a_[0]; memcpy(&o[k], a_ + 1, ((n) - 1) * 4); k += (n) - 1; } while (0)
            I(5, 81, t_float, e0, v, 0);  I(5, 81, t_float, e1, v, 1);
            I(5, 199, t_uint, lo, tmp, cffff);  I(5, 194, t_uint, hi, tmp, c16);
            I(6, 12, t_v2f, ul, glsl, 62, lo);  I(6, 12, t_v2f, uh, glsl, 62, hi);
            I(5, 81, t_float, fl, ul, 0);  I(5, 81, t_float, fh, uh, 0);
            I(6, 12, t_float, al, glsl, 4, fl);  I(6, 12, t_float, ah, glsl, 4, fh);
            I(6, 12, t_float, bl, glsl, 4, e0);  I(6, 12, t_float, bh, glsl, 4, e1);
            I(5, 186, t_bool, gl, al, bl);  I(5, 186, t_bool, gh, ah, bh);
            I(6, 169, t_uint, dl, gl, c1, c0);  I(6, 169, t_uint, dh, gh, c10000, c0);
            I(5, 128, t_uint, d, dl, dh);  I(5, 130, t_uint, res, tmp, d);
#undef I
            (*n_fixed)++;
        } else { memcpy(&o[k], &code[i], len * 4); k += len; }
        i += len;
    }
    o[3] = bound; *out_words = k;
    if (!*n_fixed) { free(o); return NULL; }
    return o;
}
