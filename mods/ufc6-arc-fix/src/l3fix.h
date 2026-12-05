/* 1.9.9 l3fix: the guest loads a per-pixel byte mask with one dword load done only by lane 3 of each quad
   (local index & 3 == 3), then spreads it to lanes 0..2 with a quad DPP OR (emulated with subgroup shuffles).
   On Arc lanes 0..2 end up without the mask -> every 4th column differs (the vertical stripes).
   Fix: let every lane do the load. All four lanes of a quad read the same dword, so the OR gives the same value
   and the shuffle no longer matters. Pattern: N = OpLogicalNot(OpINotEqual(3, OpBitwiseAnd(3, x))) -> N = true. */
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static uint32_t *l3fix_patch(const uint32_t *code, size_t nw, int *n_fixed)
{
    *n_fixed = 0;
    if (nw < 5 || code[0] != 0x07230203) return NULL;
    uint32_t bound = code[3]; if (bound > (1u << 22)) return NULL;
    uint32_t *cval = (uint32_t *)calloc(bound, 4); uint8_t *isc = (uint8_t *)calloc(bound, 1);
    uint8_t *dop = (uint8_t *)calloc(bound, 1); uint32_t *da = (uint32_t *)calloc(bound, 4), *db = (uint32_t *)calloc(bound, 4);
    uint32_t *o = NULL, t_true = 0;
    if (!cval || !isc || !dop || !da || !db) goto done;
    for (size_t i = 5; i < nw;) {
        uint32_t op = code[i] & 0xffff, len = code[i] >> 16; if (!len || i + len > nw) goto done;
        if (op == 43 && len == 4 && code[i + 2] < bound) { cval[code[i + 2]] = code[i + 3]; isc[code[i + 2]] = 1; }
        else if (op == 41 && len == 3) t_true = code[i + 2];
        else if ((op == 199 || op == 171) && len == 5 && code[i + 2] < bound) { dop[code[i + 2]] = (uint8_t)(op == 199 ? 1 : 2); da[code[i + 2]] = code[i + 3]; db[code[i + 2]] = code[i + 4]; }
        else if (op == 168 && len == 4 && t_true) {
            uint32_t c = code[i + 3];
            if (c < bound && dop[c] == 2) {
                uint32_t a = da[c], b = db[c], x = 0;
                if (a < bound && isc[a] && cval[a] == 3) x = b; else if (b < bound && isc[b] && cval[b] == 3) x = a;
                if (x && x < bound && dop[x] == 1 && ((da[x] < bound && isc[da[x]] && cval[da[x]] == 3) || (db[x] < bound && isc[db[x]] && cval[db[x]] == 3))) {
                    if (!o) { o = (uint32_t *)malloc(nw * 4); if (!o) goto done; memcpy(o, code, nw * 4); }
                    o[i] = (4u << 16) | 83; o[i + 3] = t_true;   /* OpCopyObject %bool %res %true */
                    (*n_fixed)++;
                }
            }
        }
        i += len;
    }
done:
    free(cval); free(isc); free(dop); free(da); free(db);
    if (o && !*n_fixed) { free(o); o = NULL; }
    return o;
}
