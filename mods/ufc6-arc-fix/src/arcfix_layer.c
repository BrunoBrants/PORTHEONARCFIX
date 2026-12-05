/* PORTHEON Arc fix: a small Vulkan layer for UFC 6 on Intel Arc cards.
   The Intel Vulkan driver (igvk64.dll) crashes while it compiles the game's giant compute shaders (60-340 thousand
   SPIR-V words). This layer:
     - asks the driver to skip its heavy optimizations for those shaders (VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT)
     - lets only one pipeline be created at a time in the whole process (the driver's compiler is not re-entered)
     - writes what it did to arcfix.log next to this DLL
   It does nothing outside UFC 6's engines ("UFC 6*.exe"): there every call goes straight to the next layer/driver.
   Settings: arcfix.ini next to this DLL ([arcfix] enabled, min_words, no_opt, serialize, log).
   Turn it off: enabled=0 in arcfix.ini, or the environment variable DISABLE_PORTHEON_ARC_FIX=1. */
#define WIN32_LEAN_AND_MEAN
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static HINSTANCE self;
static int cfg_snap = 0; static void snap_alloc_tables(void);
static int cfg_snap_every = 0, cfg_snap_from = 0, cfg_snap_to = 1000000, cfg_snap_maxw = 2048;
static int snap_fmt_list[32], n_snap_fmt; static LONG cfg_snap_window = 1700; static int cfg_dump_spv = 0; static int cfg_snap_minw = 400; static int cfg_snap_minwords = 0; static int cfg_pkrtz = 0; static int cfg_l3fix = 0; static volatile LONG n_l3_mods; static uint32_t hist_fnv_list[16]; static int n_hist_fnv; static volatile LONG n_hist_clears; static volatile LONG n_pk_mods, n_pk_ops; static uint32_t snap_fnv_list[32]; static int n_snap_fnv; static int cfg_sampler_log = 0, cfg_sampler_fix = 0;

static int active = -1;               /* -1 not decided yet, 0 pass-through, 1 on */
static uint32_t skip_fnv[16]; static int n_skipfnv;
static int cfg_no_opt = 1, cfg_serialize = 1, cfg_log = 1, cfg_no_cache = 0, cfg_profile = 0;
static uint32_t cfg_min_words = 60000;
/* 1.4: force_sg = 8/16/32 makes every shader stage that the driver allows run with that fixed subgroup (SIMD) width.
   The PS5 shaders use cross-lane operations translated for one fixed wave width; the Intel compiler may pick SIMD16
   (or 8) for big shaders, which breaks them (striped, blocky picture). 0 = leave as the engine asks. */
static int cfg_force_sg = 0;
/* 1.5: hunt=1: live search for a broken effect. In the game, F9 = drop the next compute effect of the list (the 40 that
   took the most GPU time in the last 10 s, when the hunt starts), F8 = the previous one, F10 = stop (nothing dropped).
   Every step is written to arcfix.log with its number, and beeps. */
static int cfg_quad = 0, quad_ready = 0; static volatile LONG n_quad_patched, n_quad_seen;   /* 1.8: quad_fix */
#include "quadfix.h"
#include "pkrtz.h"
#include "l3fix.h"
static int cfg_barrier = 0;   /* 1.6: barrier=1: a full memory barrier before and after every compute dispatch (Arc ordering test) */
static int cfg_hunt = 0; static int cfg_hunt_start = 1;   /* 1.7.1: hunt_start: the first F9 goes straight to this number */ static uint32_t cfg_hunt_min = 2000;   /* 1.5.1: hunt_min_words: smaller effects (the game's memory fill/copy helpers) are left out */
static uint64_t hunt_cand[40]; static uint32_t hunt_fnv[40], hunt_words[40]; static int hunt_n, hunt_idx = -1;
static volatile uint64_t hunt_skip;
static VkShaderStageFlags sg_stages;   /* stages that accept a required subgroup size on this device */
static int sg_ready;                   /* subgroupSizeControl is on for the device */
static SRWLOCK pipe_lock = SRWLOCK_INIT, map_lock = SRWLOCK_INIT, log_lock = SRWLOCK_INIT;
static FILE *logf;
static LONG n_compute, n_noopt, n_graphics;

static PFN_vkGetInstanceProcAddr next_gipa;
static PFN_GetPhysicalDeviceProcAddr next_phys;
static VkInstance g_instance;

typedef struct {
    void *key; VkDevice device; PFN_vkGetDeviceProcAddr gdpa;
    PFN_vkDestroyDevice DestroyDevice;
    PFN_vkCreateShaderModule CreateShaderModule;
    PFN_vkCreateSampler CreateSampler;
    PFN_vkDestroyShaderModule DestroyShaderModule;
    PFN_vkCreateComputePipelines CreateComputePipelines;
    PFN_vkCreateGraphicsPipelines CreateGraphicsPipelines;
    /* profiler (profile=1) */
    PFN_vkCmdBindPipeline CmdBindPipeline;
    PFN_vkCmdDispatch CmdDispatch;
    PFN_vkCmdDispatchIndirect CmdDispatchIndirect;
    PFN_vkCmdResetQueryPool CmdResetQueryPool;
    PFN_vkCmdWriteTimestamp CmdWriteTimestamp;
    PFN_vkGetQueryPoolResults GetQueryPoolResults;
    PFN_vkQueuePresentKHR QueuePresentKHR;
    PFN_vkCmdPipelineBarrier CmdPipelineBarrier;   /* 1.6: barrier=1 */
    /* 1.7: hunt=2 (draw passes) */
    PFN_vkCmdDraw CmdDraw;
    PFN_vkCmdDrawIndexed CmdDrawIndexed;
    PFN_vkCmdDrawIndirect CmdDrawIndirect;
    PFN_vkCmdDrawIndexedIndirect CmdDrawIndexedIndirect;
    VkQueryPool qpool; float ts_period;
    /* 1.9: snap=1 */
    PFN_vkCreateImage CreateImage; PFN_vkCreateImageView CreateImageView; PFN_vkCreateFramebuffer CreateFramebuffer;
    PFN_vkCreateRenderPass CreateRenderPass; PFN_vkCreateRenderPass2 CreateRenderPass2;
    PFN_vkCmdBeginRendering CmdBeginRendering; PFN_vkCmdEndRendering CmdEndRendering;
    PFN_vkCmdBeginRenderPass CmdBeginRenderPass; PFN_vkCmdBeginRenderPass2 CmdBeginRenderPass2;
    PFN_vkCmdEndRenderPass CmdEndRenderPass; PFN_vkCmdEndRenderPass2 CmdEndRenderPass2;
    PFN_vkQueueSubmit QueueSubmit; PFN_vkQueueSubmit2 QueueSubmit2;
    PFN_vkCreateBuffer CreateBuffer; PFN_vkDestroyBuffer DestroyBuffer; PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements;
    PFN_vkAllocateMemory AllocateMemory; PFN_vkFreeMemory FreeMemory; PFN_vkBindBufferMemory BindBufferMemory;
    PFN_vkDestroyImage DestroyImage; PFN_vkBindImageMemory BindImageMemory; PFN_vkBindImageMemory2 BindImageMemory2;
    PFN_vkMapMemory MapMemory; PFN_vkUnmapMemory UnmapMemory; PFN_vkCmdCopyImageToBuffer CmdCopyImageToBuffer; PFN_vkCmdClearColorImage CmdClearColorImage; PFN_vkDeviceWaitIdle DeviceWaitIdle;
} Dev;
#define MAX_DEV 8
static Dev devs[MAX_DEV];
static Dev *dev_for(VkDevice d) { void *k = *(void **)d; for (int i = 0; i < MAX_DEV; i++) if (devs[i].key == k) return &devs[i]; return NULL; }

/* shader module -> SPIR-V size in words (open addressing, grows) */
typedef struct { uint64_t h; uint32_t words; uint32_t fnv; } Mod;
static Mod *mods; static size_t mod_cap, mod_n;
static size_t mod_slot(uint64_t h) { return (size_t)((h * 0x9E3779B97F4A7C15ull) >> 20) & (mod_cap - 1); }
static void mod_put(uint64_t h, uint32_t words, uint32_t fnv)
{
    AcquireSRWLockExclusive(&map_lock);
    if ((mod_n + 1) * 2 > mod_cap) {
        size_t oc = mod_cap; Mod *om = mods; mod_cap = oc ? oc * 2 : 4096; mods = (Mod *)calloc(mod_cap, sizeof(Mod)); mod_n = 0;
        for (size_t i = 0; i < oc; i++) if (om[i].h) { size_t s = mod_slot(om[i].h); while (mods[s].h) s = (s + 1) & (mod_cap - 1); mods[s] = om[i]; mod_n++; }
        free(om);
    }
    size_t s = mod_slot(h); while (mods[s].h && mods[s].h != h) s = (s + 1) & (mod_cap - 1);
    if (!mods[s].h) mod_n++;
    mods[s].h = h; mods[s].words = words; mods[s].fnv = fnv;
    ReleaseSRWLockExclusive(&map_lock);
}
static Mod mod_get(uint64_t h)
{
    Mod r = {0, 0, 0};
    AcquireSRWLockShared(&map_lock);
    if (mod_cap) { size_t s = mod_slot(h); while (mods[s].h) { if (mods[s].h == h) { r = mods[s]; break; } s = (s + 1) & (mod_cap - 1); } }
    ReleaseSRWLockShared(&map_lock);
    return r;
}
static void mod_del(uint64_t h)   /* mark only: the words are no longer valid for a recycled handle */
{
    AcquireSRWLockExclusive(&map_lock);
    if (mod_cap) { size_t s = mod_slot(h); while (mods[s].h) { if (mods[s].h == h) { mods[s].words = 0; break; } s = (s + 1) & (mod_cap - 1); } }
    ReleaseSRWLockExclusive(&map_lock);
}

static void logx(const char *fmt, ...)
{
    if (!cfg_log || !logf) return;
    va_list a; va_start(a, fmt);
    SYSTEMTIME t; GetLocalTime(&t);
    AcquireSRWLockExclusive(&log_lock);
    fprintf(logf, "%02u:%02u:%02u.%03u [%5lu] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, GetCurrentThreadId());
    vfprintf(logf, fmt, a); fputc('\n', logf); fflush(logf);
    ReleaseSRWLockExclusive(&log_lock);
    va_end(a);
}

static void decide(void)
{
    if (active >= 0) return;
    wchar_t exe[MAX_PATH] = L""; GetModuleFileNameW(NULL, exe, MAX_PATH);
    const wchar_t *base = wcsrchr(exe, L'\\'); base = base ? base + 1 : exe;
    wchar_t dir[MAX_PATH] = L""; GetModuleFileNameW(self, dir, MAX_PATH);
    wchar_t *sl = wcsrchr(dir, L'\\'); if (sl) sl[1] = 0;
    wchar_t ini[MAX_PATH], lg[MAX_PATH]; _snwprintf(ini, MAX_PATH, L"%sarcfix.ini", dir); _snwprintf(lg, MAX_PATH, L"%sarcfix.log", dir);
    wchar_t ev[8] = L"";
    BOOL envOff = GetEnvironmentVariableW(L"DISABLE_PORTHEON_ARC_FIX", ev, 8) && ev[0] == L'1';
    BOOL ufc = !_wcsnicmp(base, L"UFC 6", 5);
    int enabled = GetPrivateProfileIntW(L"arcfix", L"enabled", 1, ini);
    cfg_min_words = (uint32_t)GetPrivateProfileIntW(L"arcfix", L"min_words", 60000, ini);
    cfg_no_opt = GetPrivateProfileIntW(L"arcfix", L"no_opt", 1, ini);
    cfg_serialize = GetPrivateProfileIntW(L"arcfix", L"serialize", 1, ini);
    cfg_log = GetPrivateProfileIntW(L"arcfix", L"log", 1, ini);
    cfg_no_cache = GetPrivateProfileIntW(L"arcfix", L"no_cache", 0, ini);
    cfg_profile = GetPrivateProfileIntW(L"arcfix", L"profile", 0, ini);
    cfg_force_sg = GetPrivateProfileIntW(L"arcfix", L"force_sg", 0, ini);
    if (cfg_force_sg != 8 && cfg_force_sg != 16 && cfg_force_sg != 32) cfg_force_sg = 0;
    cfg_barrier = GetPrivateProfileIntW(L"arcfix", L"barrier", 0, ini);
    cfg_quad = GetPrivateProfileIntW(L"arcfix", L"quad_fix", 0, ini) & 3;
    cfg_snap = GetPrivateProfileIntW(L"arcfix", L"snap", 0, ini);
    cfg_dump_spv = GetPrivateProfileIntW(L"arcfix", L"dump_spv", 0, ini);
    {   wchar_t sf[256] = L""; GetPrivateProfileStringW(L"arcfix", L"hist_clear_fnvs", L"", sf, 256, ini);   /* 1.9.8 */
        wchar_t *p = sf; while (*p && n_hist_fnv < 16) { wchar_t *e; uint32_t v = (uint32_t)wcstoul(p, &e, 16); if (e == p) break; hist_fnv_list[n_hist_fnv++] = v; p = e; while (*p == L',' || *p == L' ') p++; } }
    cfg_pkrtz = GetPrivateProfileIntW(L"arcfix", L"pkrtz", 0, ini);
    cfg_l3fix = GetPrivateProfileIntW(L"arcfix", L"l3fix", 0, ini);
    cfg_sampler_log = GetPrivateProfileIntW(L"arcfix", L"sampler_log", 0, ini);
    cfg_sampler_fix = GetPrivateProfileIntW(L"arcfix", L"sampler_fix", 0, ini);
    cfg_snap_minw = GetPrivateProfileIntW(L"arcfix", L"snap_min_size", 400, ini);
    cfg_snap_window = GetPrivateProfileIntW(L"arcfix", L"snap_window", 1700, ini);
    cfg_snap_every = GetPrivateProfileIntW(L"arcfix", L"snap_every", 0, ini);
    cfg_snap_minwords = GetPrivateProfileIntW(L"arcfix", L"snap_min_words", 0, ini);
    cfg_snap_from = GetPrivateProfileIntW(L"arcfix", L"snap_from", 0, ini);
    cfg_snap_to = GetPrivateProfileIntW(L"arcfix", L"snap_to", 1000000, ini);
    cfg_snap_maxw = GetPrivateProfileIntW(L"arcfix", L"snap_max_size", 2048, ini);
    {   wchar_t sf[256] = L""; GetPrivateProfileStringW(L"arcfix", L"snap_fmts", L"", sf, 256, ini);
        wchar_t *p = sf; while (*p && n_snap_fmt < 32) { int v = (int)wcstol(p, &p, 10); if (v) snap_fmt_list[n_snap_fmt++] = v; while (*p == L',' || *p == L' ') p++; if (*p && (*p < L'0' || *p > L'9')) break; } }
    {   wchar_t sf[512] = L""; GetPrivateProfileStringW(L"arcfix", L"snap_fnvs", L"", sf, 512, ini);   /* 1.9.6: checkpoint only after these shaders */
        wchar_t *p = sf; while (*p && n_snap_fnv < 32) { wchar_t *e; uint32_t v = (uint32_t)wcstoul(p, &e, 16); if (e == p) break; snap_fnv_list[n_snap_fnv++] = v; p = e; while (*p == L',' || *p == L' ') p++; } }
    cfg_hunt = GetPrivateProfileIntW(L"arcfix", L"hunt", 0, ini);
    cfg_hunt_min = (uint32_t)GetPrivateProfileIntW(L"arcfix", L"hunt_min_words", 2000, ini);
    cfg_hunt_start = GetPrivateProfileIntW(L"arcfix", L"hunt_start", 1, ini);
    if (cfg_hunt) cfg_profile = 1;
    if (cfg_snap) snap_alloc_tables();   /* the list comes from the profiler */
    {   wchar_t sk[512] = L""; GetPrivateProfileStringW(L"arcfix", L"skip_fnv", L"", sk, 512, ini);
        for (wchar_t *t = sk; *t && n_skipfnv < 16; ) { wchar_t *e; unsigned long v = wcstoul(t, &e, 16); if (e != t) skip_fnv[n_skipfnv++] = (uint32_t)v; t = (*e) ? e + 1 : e; } }
    active = ufc && enabled && !envOff;
    if (active && cfg_log) {
        logf = _wfopen(lg, L"a");
        char b[MAX_PATH * 3]; WideCharToMultiByte(CP_UTF8, 0, exe, -1, b, sizeof(b), NULL, NULL);
        logx("---- PORTHEON Arc fix 1.9.9 l3fix=%d in %s: min_words=%u no_opt=%d serialize=%d no_cache=%d profile=%d force_sg=%d hunt=%d quad_fix=%d snap=%d", cfg_l3fix, b, cfg_min_words, cfg_no_opt, cfg_serialize, cfg_no_cache, cfg_profile, cfg_force_sg, cfg_hunt, cfg_quad, cfg_snap);
    }
}

static uint32_t fnv32(const uint32_t *c, size_t words) { uint32_t h = 2166136261u; const uint8_t *p = (const uint8_t *)c; for (size_t i = 0; i < words * 4; i++) { h ^= p[i]; h *= 16777619u; } return h; }

static VkResult VKAPI_CALL fx_create_shader_module(VkDevice device, const VkShaderModuleCreateInfo *info, const VkAllocationCallbacks *alloc, VkShaderModule *out)
{
    Dev *d = dev_for(device);
    uint32_t *qp = NULL; VkShaderModuleCreateInfo qi;
    if (quad_ready && info && info->pCode) {
        size_t ow = 0; qp = quadfix_patch(info->pCode, info->codeSize / 4, quad_ready, &ow);
        if (qp) { qi = *info; qi.pCode = qp; qi.codeSize = ow * 4; }
        LONG k = qp ? InterlockedIncrement(&n_quad_patched) : n_quad_patched; LONG s2 = InterlockedIncrement(&n_quad_seen);
        if (qp && (k <= 3 || k % 200 == 0)) logx("quad_fix: %ld fragment shaders made to run whole quads (%ld modules seen)", k, s2);
    }
    uint32_t *pp = NULL; VkShaderModuleCreateInfo pi;
    if (cfg_pkrtz && active == 1) {   /* 1.9.7: PackHalf2x16 rounds toward zero, like the PS5 v_cvt_pkrtz */
        const VkShaderModuleCreateInfo *src = qp ? &qi : info; size_t ow = 0; int nf = 0;
        if (src && src->pCode) pp = pkrtz_patch(src->pCode, src->codeSize / 4, &ow, &nf);
        if (pp) { pi = *src; pi.pCode = pp; pi.codeSize = ow * 4; LONG m = InterlockedIncrement(&n_pk_mods); InterlockedAdd(&n_pk_ops, nf);
                  if (m <= 3 || m % 100 == 0) logx("pkrtz: %ld shaders patched, %ld conversions now round toward zero", m, n_pk_ops); }
    }
    uint32_t *lp = NULL; VkShaderModuleCreateInfo li;
    if (cfg_l3fix && active == 1) {   /* 1.9.9: every lane does the quad's byte-mask load itself (see l3fix.h) */
        const VkShaderModuleCreateInfo *src = pp ? &pi : qp ? &qi : info; int nf = 0;
        if (src && src->pCode) lp = l3fix_patch(src->pCode, src->codeSize / 4, &nf);
        if (lp) { li = *src; li.pCode = lp; LONG m = InterlockedIncrement(&n_l3_mods);
                  if (m <= 5 || m % 20 == 0) logx("l3fix: %ld shaders patched (quad byte-mask load done by every lane)", m); }
    }
    VkResult r = d->CreateShaderModule(device, lp ? &li : pp ? &pi : qp ? &qi : info, alloc, out);
    if (lp) { if (r != VK_SUCCESS) logx("l3fix: module creation FAILED (%d)", (int)r); free(lp); }
    if (pp) { if (r != VK_SUCCESS) logx("pkrtz: module creation FAILED (%d)", (int)r); free(pp); }
    if (qp) { if (r != VK_SUCCESS) logx("quad_fix: module creation FAILED (%d)", (int)r); free(qp); }
    if (r == VK_SUCCESS && info && *out) {
        uint32_t w = (uint32_t)(info->codeSize / 4);
        uint32_t fv = fnv32(info->pCode, w);
        mod_put((uint64_t)*out, w, fv);
        if (cfg_dump_spv && w >= (uint32_t)cfg_dump_spv) {   /* 1.9.4: dump_spv=N saves every module of N words or more as spv\<fnv>.spv */
            wchar_t fn[MAX_PATH]; GetModuleFileNameW(self, fn, MAX_PATH); wchar_t *sl = wcsrchr(fn, L'\\'); if (sl) *sl = 0;
            wcscat(fn, L"\\spv"); CreateDirectoryW(fn, NULL);
            wchar_t nm[32]; _snwprintf(nm, 32, L"\\%08x.spv", fv); wcscat(fn, nm);
            if (GetFileAttributesW(fn) == INVALID_FILE_ATTRIBUTES) { FILE *o = _wfopen(fn, L"wb"); if (o) { fwrite(info->pCode, 4, w, o); fclose(o); } }
        }
    }
    return r;
}
/* 1.9.5: sampler_log=1 writes each distinct sampler setup to the log; sampler_fix bit 1 turns nearest mag/min filters
   into linear, bit 2 turns nearest mip filtering into linear */
static uint64_t smp_seen[256]; static int n_smp_seen; static SRWLOCK smp_lock = SRWLOCK_INIT; static volatile LONG n_smp_total, n_smp_fixed;
static VkResult VKAPI_CALL fx_create_sampler(VkDevice device, const VkSamplerCreateInfo *info, const VkAllocationCallbacks *alloc, VkSampler *out)
{
    Dev *d = dev_for(device);
    VkSamplerCreateInfo ci = *info; int changed = 0;
    if (!ci.unnormalizedCoordinates) {
        if ((cfg_sampler_fix & 1) && (ci.magFilter == VK_FILTER_NEAREST || ci.minFilter == VK_FILTER_NEAREST) && !ci.compareEnable) { ci.magFilter = ci.minFilter = VK_FILTER_LINEAR; changed = 1; }
        if ((cfg_sampler_fix & 2) && ci.mipmapMode == VK_SAMPLER_MIPMAP_MODE_NEAREST && ci.maxLod > 0.0f) { ci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR; changed = 1; }
    }
    LONG t = InterlockedIncrement(&n_smp_total); if (changed) InterlockedIncrement(&n_smp_fixed);
    if (cfg_sampler_log) {
        uint32_t chain = 0; for (const VkBaseInStructure *b = (const VkBaseInStructure *)info->pNext; b; b = b->pNext) chain = chain * 31 + (uint32_t)b->sType;
        uint64_t key = (uint64_t)info->magFilter | (uint64_t)info->minFilter << 2 | (uint64_t)info->mipmapMode << 4 | (uint64_t)info->addressModeU << 6 | (uint64_t)info->addressModeV << 9
            | (uint64_t)info->addressModeW << 12 | (uint64_t)info->anisotropyEnable << 15 | (uint64_t)info->compareEnable << 16 | (uint64_t)info->compareOp << 17 | (uint64_t)info->unnormalizedCoordinates << 20
            | (uint64_t)info->borderColor << 21 | (uint64_t)(chain & 0xffff) << 26 | (uint64_t)(int)(info->mipLodBias * 16) << 42 | (uint64_t)(info->maxLod > 0) << 60;
        int fresh = 0; AcquireSRWLockExclusive(&smp_lock);
        int i; for (i = 0; i < n_smp_seen; i++) if (smp_seen[i] == key) break;
        if (i == n_smp_seen && n_smp_seen < 256) { smp_seen[n_smp_seen++] = key; fresh = 1; }
        ReleaseSRWLockExclusive(&smp_lock);
        if (fresh) logx("sampler #%ld: mag %d min %d mip %d addr %d %d %d aniso %d(%.0f) cmp %d op %d unnorm %d border %d bias %.3f lod %.2f..%.2f pNext %08x%s",
            t, info->magFilter, info->minFilter, info->mipmapMode, info->addressModeU, info->addressModeV, info->addressModeW, info->anisotropyEnable, info->maxAnisotropy,
            info->compareEnable, info->compareOp, info->unnormalizedCoordinates, info->borderColor, info->mipLodBias, info->minLod, info->maxLod, chain, changed ? " -> CHANGED" : "");
    }
    if (changed && (n_smp_fixed <= 3 || n_smp_fixed % 200 == 0)) logx("sampler_fix: %ld of %ld samplers changed", n_smp_fixed, t);
    return d->CreateSampler(device, &ci, alloc, out);
}
static void VKAPI_CALL fx_destroy_shader_module(VkDevice device, VkShaderModule m, const VkAllocationCallbacks *alloc)
{
    Dev *d = dev_for(device); if (m) mod_del((uint64_t)m); d->DestroyShaderModule(device, m, alloc);
}

/* ---------------- profiler: GPU time of each compute pipeline (profile=1) ---------------- */
typedef struct { uint64_t h; uint32_t words, fnv; uint64_t ns, count, win_ns, win_count; int gfx; volatile LONG64 win_draws, win_fs; } PStat;
#define PS_CAP 16384
static PStat pstats[PS_CAP]; static SRWLOCK ps_lock = SRWLOCK_INIT;
static PStat *ps_find(uint64_t h, int add)
{
    size_t s = (size_t)((h * 0x9E3779B97F4A7C15ull) >> 24) & (PS_CAP - 1);
    for (int k = 0; k < PS_CAP; k++, s = (s + 1) & (PS_CAP - 1)) {
        if (pstats[s].h == h) return &pstats[s];
        if (!pstats[s].h) { if (!add) return NULL; pstats[s].h = h; return &pstats[s]; }
    }
    return NULL;
}
static void prof_register(VkPipeline p, uint32_t words, uint32_t fnv, int inl)
{
    (void)inl; AcquireSRWLockExclusive(&ps_lock);
    PStat *s = ps_find((uint64_t)p, 1); if (s) { s->words = words; s->fnv = fnv; s->ns = s->count = s->win_ns = s->win_count = 0; }
    ReleaseSRWLockExclusive(&ps_lock);
}
/* command buffer -> bound compute pipeline */
typedef struct { uint64_t cb, pipe; } CbBind;
#define CB_CAP 8192
static CbBind cbb[CB_CAP]; static SRWLOCK cb_lock = SRWLOCK_INIT;
static void cb_set(VkCommandBuffer cb, VkPipeline p)
{
    uint64_t k = (uint64_t)(uintptr_t)cb; size_t s = (size_t)((k * 0x9E3779B97F4A7C15ull) >> 24) & (CB_CAP - 1);
    AcquireSRWLockExclusive(&cb_lock);
    for (int i = 0; i < CB_CAP; i++, s = (s + 1) & (CB_CAP - 1)) if (cbb[s].cb == k || !cbb[s].cb) { cbb[s].cb = k; cbb[s].pipe = (uint64_t)p; break; }
    ReleaseSRWLockExclusive(&cb_lock);
}
static uint64_t cb_get(VkCommandBuffer cb)
{
    uint64_t k = (uint64_t)(uintptr_t)cb, r = 0; size_t s = (size_t)((k * 0x9E3779B97F4A7C15ull) >> 24) & (CB_CAP - 1);
    AcquireSRWLockShared(&cb_lock);
    for (int i = 0; i < CB_CAP; i++, s = (s + 1) & (CB_CAP - 1)) { if (cbb[s].cb == k) { r = cbb[s].pipe; break; } if (!cbb[s].cb) break; }
    ReleaseSRWLockShared(&cb_lock);
    return r;
}
#define QSLOTS 4096
static uint64_t slot_pipe[QSLOTS]; static volatile LONG slot_used[QSLOTS]; static volatile LONG slot_next;
/* pipelines whose dispatches are dropped (skip_fnv in arcfix.ini) */
static uint64_t skip_pipe[256]; static volatile LONG n_skip_pipe; static volatile LONG skipped_dispatches;
static void skip_register(VkPipeline p, uint32_t fnv, uint32_t words)
{
    for (int i = 0; i < n_skipfnv; i++) if (skip_fnv[i] == fnv) {
        LONG k = InterlockedIncrement(&n_skip_pipe) - 1; if (k < 256) skip_pipe[k] = (uint64_t)p;
        logx("skip: pipeline %llx (fnv %08x, %u words) will not be dispatched", (unsigned long long)(uint64_t)p, fnv, words);
    }
}
static int is_skipped(uint64_t p) { LONG n = n_skip_pipe; if (n > 256) n = 256; for (LONG i = 0; i < n; i++) if (skip_pipe[i] == p) return 1; return 0; }
/* 1.7: the bound graphics pipeline, kept in the same table under key cb+1 (handles are aligned) */
#define CB_GFX(cb) ((VkCommandBuffer)((uintptr_t)(cb) + 1))
static void prof_register_gfx(VkPipeline p, uint32_t words, uint32_t fnv)
{
    AcquireSRWLockExclusive(&ps_lock);
    PStat *s = ps_find((uint64_t)p, 1); if (s) { s->words = words; s->fnv = fnv; s->gfx = 1; s->win_draws = s->win_fs = 0; }
    ReleaseSRWLockExclusive(&ps_lock);
}
/* count a draw of the bound graphics pipeline; returns 1 when the hunt drops it */
static int gfx_draw(VkCommandBuffer cb, int fullscreen)
{
    uint64_t p = cb_get(CB_GFX(cb)); if (!p) return 0;
    if (hunt_skip && p == hunt_skip) return 1;
    AcquireSRWLockShared(&ps_lock);
    PStat *s = ps_find(p, 0); if (s) { InterlockedIncrement64(&s->win_draws); if (fullscreen) InterlockedIncrement64(&s->win_fs); }
    ReleaseSRWLockShared(&ps_lock);
    return 0;
}
static void VKAPI_CALL fx_cmd_draw(VkCommandBuffer cb, uint32_t vc, uint32_t ic, uint32_t fv, uint32_t fi)
{
    Dev *d = dev_for((VkDevice)cb); if (gfx_draw(cb, vc <= 6 && ic == 1)) return; d->CmdDraw(cb, vc, ic, fv, fi);
}
static void VKAPI_CALL fx_cmd_draw_indexed(VkCommandBuffer cb, uint32_t n, uint32_t ic, uint32_t fi, int32_t vo, uint32_t fin)
{
    Dev *d = dev_for((VkDevice)cb); if (gfx_draw(cb, n <= 6 && ic == 1)) return; d->CmdDrawIndexed(cb, n, ic, fi, vo, fin);
}
static void VKAPI_CALL fx_cmd_draw_indirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t st)
{
    Dev *d = dev_for((VkDevice)cb); if (gfx_draw(cb, 0)) return; d->CmdDrawIndirect(cb, b, o, n, st);
}
static void VKAPI_CALL fx_cmd_draw_indexed_indirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t st)
{
    Dev *d = dev_for((VkDevice)cb); if (gfx_draw(cb, 0)) return; d->CmdDrawIndexedIndirect(cb, b, o, n, st);
}
static void VKAPI_CALL fx_cmd_bind(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p)
{
    Dev *d = dev_for((VkDevice)cb);
    if (bp == VK_PIPELINE_BIND_POINT_COMPUTE) cb_set(cb, p);
    else if (bp == VK_PIPELINE_BIND_POINT_GRAPHICS && cfg_hunt == 2) cb_set(CB_GFX(cb), p);
    d->CmdBindPipeline(cb, bp, p);
}
static int prof_begin(Dev *d, VkCommandBuffer cb)
{
    if (!d->qpool) return -1;
    int s = (int)((ULONG)InterlockedIncrement(&slot_next) % QSLOTS);
    slot_pipe[s] = cb_get(cb); InterlockedExchange(&slot_used[s], 1);
    d->CmdResetQueryPool(cb, d->qpool, 2 * s, 2);
    d->CmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, d->qpool, 2 * s);
    return s;
}
static void prof_end(Dev *d, VkCommandBuffer cb, int s) { if (s >= 0) d->CmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, d->qpool, 2 * s + 1); }
static void full_barrier(Dev *d, VkCommandBuffer cb)
{
    if (!cfg_barrier || !d->CmdPipelineBarrier) return;
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    d->CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
}
static void snap_after_dispatch(Dev *d, VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z);
static void hist_clear_before(Dev *d, VkCommandBuffer cb);
static void VKAPI_CALL fx_cmd_dispatch(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z)
{
    Dev *d = dev_for((VkDevice)cb);
    if (n_skip_pipe && is_skipped(cb_get(cb))) { InterlockedIncrement(&skipped_dispatches); return; }
    if (hunt_skip && cb_get(cb) == hunt_skip) return;
    if (n_hist_fnv && cfg_snap) hist_clear_before(d, cb);
    full_barrier(d, cb); int s = prof_begin(d, cb); d->CmdDispatch(cb, x, y, z); prof_end(d, cb, s); full_barrier(d, cb);
    if (cfg_snap) snap_after_dispatch(d, cb, x, y, z);
}
static void VKAPI_CALL fx_cmd_dispatch_indirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o)
{
    Dev *d = dev_for((VkDevice)cb);
    if (n_skip_pipe && is_skipped(cb_get(cb))) { InterlockedIncrement(&skipped_dispatches); return; }
    if (hunt_skip && cb_get(cb) == hunt_skip) return;
    if (n_hist_fnv && cfg_snap) hist_clear_before(d, cb);
    full_barrier(d, cb); int s = prof_begin(d, cb); d->CmdDispatchIndirect(cb, b, o); prof_end(d, cb, s); full_barrier(d, cb);
    if (cfg_snap) snap_after_dispatch(d, cb, 0, 0, 0);
}
static ULONGLONG prof_last_report;
static void prof_collect(Dev *d)
{
    if (!d->qpool) return;
    uint64_t v[4];
    AcquireSRWLockExclusive(&ps_lock);
    for (int s = 0; s < QSLOTS; s++) {
        if (!slot_used[s]) continue;
        if (d->GetQueryPoolResults(d->device, d->qpool, 2 * s, 2, sizeof(v), v, 16, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) < 0) continue;
        if (!v[1] || !v[3]) continue;
        InterlockedExchange(&slot_used[s], 0);
        if (v[2] < v[0]) continue;
        PStat *p = ps_find(slot_pipe[s], 1); if (!p) continue;
        uint64_t ns = (uint64_t)((double)(v[2] - v[0]) * d->ts_period);
        p->ns += ns; p->count++; p->win_ns += ns; p->win_count++;
    }
    ULONGLONG now = GetTickCount64();
    if (now - prof_last_report >= 10000) {
        prof_last_report = now;
        /* top 10 of the last window by GPU time */
        PStat *top[10] = {0}; uint64_t total = 0;
        for (int i = 0; i < PS_CAP; i++) {
            PStat *p = &pstats[i]; if (!p->h || !p->win_count) continue; total += p->win_ns;
            for (int k = 0; k < 10; k++) if (!top[k] || p->win_ns > top[k]->win_ns) { memmove(&top[k + 1], &top[k], sizeof(PStat *) * (9 - k)); top[k] = p; break; }
        }
        logx("profile: last 10 s, compute GPU time %.0f ms (dispatches dropped so far: %ld)", total / 1e6, skipped_dispatches);
        if (cfg_hunt == 2 && hunt_idx < 0) {   /* 1.7: draw passes with full-screen draws (post-processing), most drawn first */
            PStat *t40[40] = {0};
            for (int i = 0; i < PS_CAP; i++) {
                PStat *p = &pstats[i]; if (!p->h || !p->gfx || !p->win_fs) continue;
                for (int k = 0; k < 40; k++) if (!t40[k] || p->win_fs > t40[k]->win_fs) { memmove(&t40[k + 1], &t40[k], sizeof(PStat *) * (39 - k)); t40[k] = p; break; }
            }
            hunt_n = 0; for (int k = 0; k < 40 && t40[k]; k++) { hunt_cand[hunt_n] = t40[k]->h; hunt_fnv[hunt_n] = t40[k]->fnv; hunt_words[hunt_n] = t40[k]->words; hunt_n++; }
            logx("hunt: %d full-screen draw passes in the list", hunt_n);
        }
        for (int i = 0; i < PS_CAP; i++) if (pstats[i].gfx) { pstats[i].win_draws = 0; pstats[i].win_fs = 0; }
        if (cfg_hunt == 1 && hunt_idx < 0) {   /* the hunt list: refreshed every 10 s until the first F9 */
            PStat *t40[40] = {0};
            for (int i = 0; i < PS_CAP; i++) {
                PStat *p = &pstats[i]; if (!p->h || !p->win_count || p->words < cfg_hunt_min) continue;
                for (int k = 0; k < 40; k++) if (!t40[k] || p->win_ns > t40[k]->win_ns) { memmove(&t40[k + 1], &t40[k], sizeof(PStat *) * (39 - k)); t40[k] = p; break; }
            }
            hunt_n = 0; for (int k = 0; k < 40 && t40[k]; k++) { hunt_cand[hunt_n] = t40[k]->h; hunt_fnv[hunt_n] = t40[k]->fnv; hunt_words[hunt_n] = t40[k]->words; hunt_n++; }
        }
        for (int k = 0; k < 10 && top[k]; k++)
            logx("profile:   %8.1f ms  n=%-6llu avg=%.2f ms  words=%u fnv=%08x pipe=%llx", top[k]->win_ns / 1e6, (unsigned long long)top[k]->win_count,
                 top[k]->win_ns / 1e6 / top[k]->win_count, top[k]->words, top[k]->fnv, (unsigned long long)top[k]->h);
        for (int i = 0; i < PS_CAP; i++) { pstats[i].win_ns = 0; pstats[i].win_count = 0; }
    }
    ReleaseSRWLockExclusive(&ps_lock);
}
static VkResult VKAPI_CALL fx_present(VkQueue q, const VkPresentInfoKHR *info)
{
    Dev *d = dev_for((VkDevice)q); prof_collect(d);
    if (cfg_hunt) {
        int step = 0;
        if (GetAsyncKeyState(VK_F9) & 1) step = 1;
        if (GetAsyncKeyState(VK_F8) & 1) step = -1;
        if (GetAsyncKeyState(VK_F10) & 1) step = 99;
        if (step == 99) { hunt_idx = -1; hunt_skip = 0; logx("hunt: stopped, nothing dropped"); MessageBeep(MB_ICONASTERISK); }
        else if (step && hunt_n) {
            if (hunt_idx < 0 && step == 1 && cfg_hunt_start > 1) hunt_idx = cfg_hunt_start - 1; else hunt_idx += step; if (hunt_idx >= hunt_n) hunt_idx = hunt_n - 1; if (hunt_idx < 0) hunt_idx = 0;
            hunt_skip = hunt_cand[hunt_idx];
            logx("hunt: #%d of %d dropped: fnv %08x, %u words, pipe %llx", hunt_idx + 1, hunt_n, hunt_fnv[hunt_idx], hunt_words[hunt_idx], (unsigned long long)hunt_skip);
            MessageBeep(MB_OK);
        } else if (step) logx("hunt: no list yet (wait 10 s in the scene)");
    }
    return d->QueuePresentKHR(q, info);
}

#include "snap.h"
static uint32_t stage_words(const VkPipelineShaderStageCreateInfo *st, uint32_t *fnv)
{
    *fnv = 0;
    if (st->module) { Mod m = mod_get((uint64_t)st->module); *fnv = m.fnv; return m.words; }
    for (const VkBaseInStructure *p = (const VkBaseInStructure *)st->pNext; p; p = p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO) {
            const VkShaderModuleCreateInfo *s = (const VkShaderModuleCreateInfo *)p; uint32_t w = (uint32_t)(s->codeSize / 4);
            *fnv = fnv32(s->pCode, w);
            return w;
        }
    return 0;
}

/* 1.4: fixed subgroup width for one stage. sg holds the struct chained in front of the stage's pNext. Returns 1 when forced. */
static volatile LONG n_sg_forced, n_sg_engine, n_sg_varying, n_sg_full, n_sg_stage;
static int sg_force(VkPipelineShaderStageCreateInfo *st, VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *sg)
{
    if (!cfg_force_sg || !sg_ready) return 0;
    if (!(st->stage & sg_stages)) { InterlockedIncrement(&n_sg_stage); return 0; }
    for (const VkBaseInStructure *p = (const VkBaseInStructure *)st->pNext; p; p = p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO) { InterlockedIncrement(&n_sg_engine); return 0; }
    if (st->flags & VK_PIPELINE_SHADER_STAGE_CREATE_ALLOW_VARYING_SUBGROUP_SIZE_BIT) { InterlockedIncrement(&n_sg_varying); return 0; }
    if (st->flags & VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT) { InterlockedIncrement(&n_sg_full); return 0; }
    sg->sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO;
    sg->pNext = (void *)st->pNext; sg->requiredSubgroupSize = (uint32_t)cfg_force_sg;
    st->pNext = sg; InterlockedIncrement(&n_sg_forced);
    return 1;
}
static void sg_report(void)
{
    static volatile LONG every; LONG k = InterlockedIncrement(&every);
    if (cfg_force_sg && (k <= 3 || k % 500 == 0))
        logx("subgroup: %ld stages fixed at %d lanes; left alone: %ld engine-set, %ld varying, %ld full-subgroups, %ld stage not allowed",
             n_sg_forced, cfg_force_sg, n_sg_engine, n_sg_varying, n_sg_full, n_sg_stage);
}

static VkResult VKAPI_CALL fx_create_compute(VkDevice device, VkPipelineCache cache, uint32_t n, const VkComputePipelineCreateInfo *infos, const VkAllocationCallbacks *alloc, VkPipeline *out)
{
    Dev *d = dev_for(device);
    VkComputePipelineCreateInfo local[16]; VkComputePipelineCreateInfo *ci = n <= 16 ? local : (VkComputePipelineCreateInfo *)malloc(sizeof(*ci) * n);
    memcpy(ci, infos, sizeof(*ci) * n);
    uint32_t maxw = 0, fnv = 0; int changed = 0;
    uint32_t lw[16], lf[16]; uint32_t *ws = n <= 16 ? lw : (uint32_t *)malloc(4 * n), *fs = n <= 16 ? lf : (uint32_t *)malloc(4 * n);
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo lsg[16], *sgs = n <= 16 ? lsg : (VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *)malloc(sizeof(*sgs) * n);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t f; uint32_t w = stage_words(&ci[i].stage, &f); ws[i] = w; fs[i] = f;
        sg_force(&ci[i].stage, &sgs[i]);
        if (w > maxw) { maxw = w; fnv = f; }
        if (cfg_no_opt && w >= cfg_min_words && !(ci[i].flags & VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT)) { ci[i].flags |= VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT; changed++; }
    }
    InterlockedIncrement(&n_compute); if (changed) InterlockedAdd(&n_noopt, changed);
    if (maxw >= cfg_min_words) logx("compute: %u words (spirv fnv %08x)%s, building...", maxw, fnv, changed ? " without heavy optimization" : "");
    LARGE_INTEGER f, t0, t1; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
    if (cfg_serialize) AcquireSRWLockExclusive(&pipe_lock);
    VkResult r = d->CreateComputePipelines(device, cfg_no_cache ? VK_NULL_HANDLE : cache, n, ci, alloc, out);
    if (cfg_serialize) ReleaseSRWLockExclusive(&pipe_lock);
    QueryPerformanceCounter(&t1);
    if (maxw >= cfg_min_words) logx("compute: %u words done in %.0f ms, result %d (totals: %ld compute, %ld without heavy optimization, %ld graphics)",
                                    maxw, (t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart, (int)r, n_compute, n_noopt, n_graphics);
    if (n_skipfnv && r == VK_SUCCESS) for (uint32_t i = 0; i < n; i++) skip_register(out[i], fs[i], ws[i]);
    if ((cfg_profile || cfg_snap) && r == VK_SUCCESS) for (uint32_t i = 0; i < n; i++) prof_register(out[i], ws[i], fs[i], ci[i].stage.module ? 0 : 1);
    if (r != VK_SUCCESS && cfg_force_sg) logx("compute: creation FAILED (%d) with the fixed subgroup width, %u words fnv %08x", (int)r, maxw, fnv);
    sg_report();
    if (ws != lw) { free(ws); free(fs); }
    if (sgs != lsg) free(sgs);
    if (ci != local) free(ci);
    return r;
}
static VkResult VKAPI_CALL fx_create_graphics(VkDevice device, VkPipelineCache cache, uint32_t n, const VkGraphicsPipelineCreateInfo *infos, const VkAllocationCallbacks *alloc, VkPipeline *out)
{
    Dev *d = dev_for(device);
    InterlockedIncrement(&n_graphics);
    VkGraphicsPipelineCreateInfo *gi = NULL; VkPipelineShaderStageCreateInfo *stg = NULL; VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *sgs = NULL;
    if (cfg_force_sg && sg_ready && (sg_stages & ~VK_SHADER_STAGE_COMPUTE_BIT)) {
        uint32_t total = 0; for (uint32_t i = 0; i < n; i++) total += infos[i].stageCount;
        gi = (VkGraphicsPipelineCreateInfo *)malloc(sizeof(*gi) * n); memcpy(gi, infos, sizeof(*gi) * n);
        if (total) { stg = (VkPipelineShaderStageCreateInfo *)malloc(sizeof(*stg) * total); sgs = (VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *)malloc(sizeof(*sgs) * total); }
        for (uint32_t i = 0, k = 0; i < n; i++) {
            if (!infos[i].stageCount || !infos[i].pStages) continue;
            memcpy(&stg[k], infos[i].pStages, sizeof(*stg) * infos[i].stageCount); gi[i].pStages = &stg[k];
            for (uint32_t j = 0; j < infos[i].stageCount; j++) sg_force(&stg[k + j], &sgs[k + j]);
            k += infos[i].stageCount;
        }
    }
    if (cfg_serialize) AcquireSRWLockExclusive(&pipe_lock);
    VkResult r = d->CreateGraphicsPipelines(device, cfg_no_cache ? VK_NULL_HANDLE : cache, n, gi ? gi : infos, alloc, out);
    if (cfg_serialize) ReleaseSRWLockExclusive(&pipe_lock);
    if (gi) { if (r != VK_SUCCESS) logx("graphics: creation FAILED (%d) with the fixed subgroup width", (int)r); free(gi); free(stg); free(sgs); }
    if (cfg_hunt == 2 && r == VK_SUCCESS)   /* 1.7: remember the fragment shader of each draw pass */
        for (uint32_t i = 0; i < n; i++) {
            uint32_t w = 0, f = 0;
            for (uint32_t j = 0; j < infos[i].stageCount && infos[i].pStages; j++)
                if (infos[i].pStages[j].stage == VK_SHADER_STAGE_FRAGMENT_BIT) w = stage_words(&infos[i].pStages[j], &f);
            if (out[i]) prof_register_gfx(out[i], w, f);
        }
    return r;
}

static void VKAPI_CALL fx_destroy_device(VkDevice device, const VkAllocationCallbacks *alloc)
{
    Dev *d = dev_for(device); if (!d) return;
    if (d->qpool) ((PFN_vkDestroyQueryPool)d->gdpa(device, "vkDestroyQueryPool"))(device, d->qpool, NULL);
    PFN_vkDestroyDevice destroy = d->DestroyDevice; memset(d, 0, sizeof(*d)); destroy(device, alloc);
}
static VkResult VKAPI_CALL fx_create_device(VkPhysicalDevice phys, const VkDeviceCreateInfo *info, const VkAllocationCallbacks *alloc, VkDevice *out)
{
    VkLayerDeviceCreateInfo *link = (VkLayerDeviceCreateInfo *)info->pNext;
    while (link && (link->sType != VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO || link->function != VK_LAYER_LINK_INFO)) link = (VkLayerDeviceCreateInfo *)link->pNext;
    if (!link) return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkGetInstanceProcAddr gipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr gdpa = link->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    PFN_vkCreateDevice create = (PFN_vkCreateDevice)gipa(g_instance, "vkCreateDevice");
    /* 1.4: what the device offers for the subgroup width, what the engine turns on, and (force_sg) turning it on */
    VkDeviceCreateInfo dci = *info; VkPhysicalDeviceSubgroupSizeControlFeatures add_f = {0};
    const char *ext_local[256]; int sg_feature_on = 0;
    sg_ready = 0; sg_stages = 0;
    if (active == 1) {
        PFN_vkGetPhysicalDeviceProperties2 gp2 = (PFN_vkGetPhysicalDeviceProperties2)gipa(g_instance, "vkGetPhysicalDeviceProperties2");
        PFN_vkGetPhysicalDeviceFeatures2 gf2 = (PFN_vkGetPhysicalDeviceFeatures2)gipa(g_instance, "vkGetPhysicalDeviceFeatures2");
        VkPhysicalDeviceSubgroupSizeControlProperties scp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES, NULL};
        VkPhysicalDeviceSubgroupProperties sp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES, &scp};
        VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &sp};
        VkPhysicalDeviceSubgroupSizeControlFeatures scf = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES, NULL};
        VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &scf};
        if (gp2 && gf2) {
            gp2(phys, &p2); gf2(phys, &f2);
            logx("subgroup: device api %u.%u, default size %u, sizes %u..%u, required-size stages 0x%x, ops 0x%x, stages 0x%x, quad-ops-all-stages %d; size control %d, full subgroups %d",
                 VK_API_VERSION_MAJOR(p2.properties.apiVersion), VK_API_VERSION_MINOR(p2.properties.apiVersion), sp.subgroupSize,
                 scp.minSubgroupSize, scp.maxSubgroupSize, scp.requiredSubgroupSizeStages, sp.supportedOperations, sp.supportedStages,
                 sp.quadOperationsInAllStages, scf.subgroupSizeControl, scf.computeFullSubgroups);
            int found = 0;
            for (VkBaseOutStructure *p = (VkBaseOutStructure *)info->pNext; p; p = p->pNext) {
                if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES) {
                    VkPhysicalDeviceVulkan13Features *v = (VkPhysicalDeviceVulkan13Features *)p; found = 1;
                    logx("subgroup: engine enables Vulkan 1.3 features: subgroupSizeControl=%d computeFullSubgroups=%d", v->subgroupSizeControl, v->computeFullSubgroups);
                    if (cfg_force_sg && scf.subgroupSizeControl) v->subgroupSizeControl = VK_TRUE;
                    sg_feature_on = v->subgroupSizeControl;
                } else if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES) {
                    VkPhysicalDeviceSubgroupSizeControlFeatures *v = (VkPhysicalDeviceSubgroupSizeControlFeatures *)p; found = 1;
                    logx("subgroup: engine enables subgroupSizeControl=%d computeFullSubgroups=%d", v->subgroupSizeControl, v->computeFullSubgroups);
                    if (cfg_force_sg && scf.subgroupSizeControl) v->subgroupSizeControl = VK_TRUE;
                    sg_feature_on = v->subgroupSizeControl;
                }
            }
            if (!found) logx("subgroup: engine does not ask for subgroup size control");
            if (!found && cfg_force_sg && scf.subgroupSizeControl) {
                add_f.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES; add_f.pNext = (void *)info->pNext;
                add_f.subgroupSizeControl = VK_TRUE; dci.pNext = &add_f; sg_feature_on = 1;
                /* the extension name too, in case the engine's instance asks for an API below 1.3 */
                int has = 0; for (uint32_t i = 0; i < info->enabledExtensionCount; i++) if (!strcmp(info->ppEnabledExtensionNames[i], VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME)) has = 1;
                if (!has && info->enabledExtensionCount < 255) {
                    memcpy(ext_local, info->ppEnabledExtensionNames, sizeof(char *) * info->enabledExtensionCount);
                    ext_local[info->enabledExtensionCount] = VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME;
                    dci.ppEnabledExtensionNames = ext_local; dci.enabledExtensionCount = info->enabledExtensionCount + 1;
                }
            }
            if (cfg_force_sg && sg_feature_on && (uint32_t)cfg_force_sg >= scp.minSubgroupSize && (uint32_t)cfg_force_sg <= scp.maxSubgroupSize) {
                sg_ready = 1; sg_stages = scp.requiredSubgroupSizeStages;
                logx("subgroup: every allowed stage (0x%x) will run %d lanes wide", sg_stages, cfg_force_sg);
            } else if (cfg_force_sg) logx("subgroup: force_sg=%d NOT applied (feature %d, sizes %u..%u)", cfg_force_sg, sg_feature_on, scp.minSubgroupSize, scp.maxSubgroupSize);
        }
    }
    /* 1.8: quad_fix needs VK_KHR_shader_quad_control and VK_KHR_shader_maximal_reconvergence on the device */
    VkPhysicalDeviceShaderQuadControlFeaturesKHR qcf = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_QUAD_CONTROL_FEATURES_KHR, NULL, VK_TRUE};
    VkPhysicalDeviceShaderMaximalReconvergenceFeaturesKHR mrf = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MAXIMAL_RECONVERGENCE_FEATURES_KHR, NULL, VK_TRUE};
    static const char *qext[260]; quad_ready = 0;
    if (active == 1 && cfg_quad) {
        PFN_vkGetPhysicalDeviceFeatures2 gf2 = (PFN_vkGetPhysicalDeviceFeatures2)gipa(g_instance, "vkGetPhysicalDeviceFeatures2");
        VkPhysicalDeviceShaderQuadControlFeaturesKHR q0 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_QUAD_CONTROL_FEATURES_KHR, NULL, 0};
        VkPhysicalDeviceShaderMaximalReconvergenceFeaturesKHR m0 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MAXIMAL_RECONVERGENCE_FEATURES_KHR, &q0, 0};
        VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &m0};
        if (gf2) gf2(phys, &f2);
        int dup = 0; for (VkBaseOutStructure *p = (VkBaseOutStructure *)dci.pNext; p; p = p->pNext)
            if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_QUAD_CONTROL_FEATURES_KHR || p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MAXIMAL_RECONVERGENCE_FEATURES_KHR) dup = 1;
        if (q0.shaderQuadControl && m0.shaderMaximalReconvergence && !dup && dci.enabledExtensionCount < 256) {
            uint32_t n = dci.enabledExtensionCount; int h1 = 0, h2 = 0;
            for (uint32_t i = 0; i < n; i++) { qext[i] = dci.ppEnabledExtensionNames[i];
                if (!strcmp(qext[i], VK_KHR_SHADER_QUAD_CONTROL_EXTENSION_NAME)) h1 = 1; if (!strcmp(qext[i], VK_KHR_SHADER_MAXIMAL_RECONVERGENCE_EXTENSION_NAME)) h2 = 1; }
            if (!h1) qext[n++] = VK_KHR_SHADER_QUAD_CONTROL_EXTENSION_NAME;
            if (!h2) qext[n++] = VK_KHR_SHADER_MAXIMAL_RECONVERGENCE_EXTENSION_NAME;
            dci.ppEnabledExtensionNames = qext; dci.enabledExtensionCount = n;
            mrf.pNext = (void *)dci.pNext; qcf.pNext = &mrf; dci.pNext = &qcf;
            quad_ready = cfg_quad;
            logx("quad_fix: mode %d on (whole quads %d, maximal reconvergence %d)", cfg_quad, cfg_quad & 1, (cfg_quad >> 1) & 1);
        } else logx("quad_fix: NOT applied (quad control %d, maximal reconvergence %d, engine already chains one %d)", q0.shaderQuadControl, m0.shaderMaximalReconvergence, dup);
    }
    VkResult r = create(phys, &dci, alloc, out);
    if (r != VK_SUCCESS && quad_ready) {   /* never lose the game to this test: try once more without it */
        logx("quad_fix: device creation result %d, retrying without quad_fix", (int)r); quad_ready = 0;
        dci.pNext = mrf.pNext; dci.enabledExtensionCount = info->enabledExtensionCount; dci.ppEnabledExtensionNames = info->ppEnabledExtensionNames;
        if (sg_feature_on && add_f.sType) { /* force_sg path had its own list */ }
        r = create(phys, &dci, alloc, out);
    }
    if (r != VK_SUCCESS) { logx("device: creation result %d", (int)r); sg_ready = 0; return r; }
    Dev *d = NULL; for (int i = 0; i < MAX_DEV; i++) if (!devs[i].key) { d = &devs[i]; break; }
    if (!d) return r;   /* should not happen: the device still works, without this layer's hooks resolving */
    d->key = *(void **)*out; d->device = *out; d->gdpa = gdpa;
    d->DestroyDevice = (PFN_vkDestroyDevice)gdpa(*out, "vkDestroyDevice");
    d->CreateShaderModule = (PFN_vkCreateShaderModule)gdpa(*out, "vkCreateShaderModule");
    d->CreateSampler = (PFN_vkCreateSampler)gdpa(*out, "vkCreateSampler");
    d->DestroyShaderModule = (PFN_vkDestroyShaderModule)gdpa(*out, "vkDestroyShaderModule");
    d->CreateComputePipelines = (PFN_vkCreateComputePipelines)gdpa(*out, "vkCreateComputePipelines");
    d->CreateGraphicsPipelines = (PFN_vkCreateGraphicsPipelines)gdpa(*out, "vkCreateGraphicsPipelines");
    if (active) {
        VkPhysicalDeviceProperties p; ((PFN_vkGetPhysicalDeviceProperties)gipa(g_instance, "vkGetPhysicalDeviceProperties"))(phys, &p);
        logx("device: %s, vendor 0x%04x, driver 0x%08x", p.deviceName, p.vendorID, p.driverVersion);
        if (cfg_profile || n_skipfnv || cfg_hunt || cfg_barrier || cfg_snap) {
            d->CmdPipelineBarrier = (PFN_vkCmdPipelineBarrier)gdpa(*out, "vkCmdPipelineBarrier");
            if (cfg_barrier) logx("barrier: full memory barrier around every compute dispatch");
            d->CmdBindPipeline = (PFN_vkCmdBindPipeline)gdpa(*out, "vkCmdBindPipeline");
            d->CmdDispatch = (PFN_vkCmdDispatch)gdpa(*out, "vkCmdDispatch");
            d->CmdDispatchIndirect = (PFN_vkCmdDispatchIndirect)gdpa(*out, "vkCmdDispatchIndirect");
            if (n_skipfnv) logx("skip: %d effect(s) listed in skip_fnv", n_skipfnv);
            if (cfg_hunt == 2) {
                d->CmdDraw = (PFN_vkCmdDraw)gdpa(*out, "vkCmdDraw");
                d->CmdDrawIndexed = (PFN_vkCmdDrawIndexed)gdpa(*out, "vkCmdDrawIndexed");
                d->CmdDrawIndirect = (PFN_vkCmdDrawIndirect)gdpa(*out, "vkCmdDrawIndirect");
                d->CmdDrawIndexedIndirect = (PFN_vkCmdDrawIndexedIndirect)gdpa(*out, "vkCmdDrawIndexedIndirect");
                logx("hunt: draw passes mode (F9 drops the next full-screen draw pass)");
            }
        }
        if (cfg_snap) {
#define G(f, n) d->f = (void *)gdpa(*out, n)
#define G2(f, n, n2) do { G(f, n); if (!d->f) G(f, n2); } while (0)
            G(CreateImage, "vkCreateImage"); G(DestroyImage, "vkDestroyImage"); G(BindImageMemory, "vkBindImageMemory"); G2(BindImageMemory2, "vkBindImageMemory2", "vkBindImageMemory2KHR"); G(CreateImageView, "vkCreateImageView"); G(CreateFramebuffer, "vkCreateFramebuffer");
            G(CreateRenderPass, "vkCreateRenderPass"); G2(CreateRenderPass2, "vkCreateRenderPass2", "vkCreateRenderPass2KHR");
            G2(CmdBeginRendering, "vkCmdBeginRendering", "vkCmdBeginRenderingKHR"); G2(CmdEndRendering, "vkCmdEndRendering", "vkCmdEndRenderingKHR");
            G(CmdBeginRenderPass, "vkCmdBeginRenderPass"); G2(CmdBeginRenderPass2, "vkCmdBeginRenderPass2", "vkCmdBeginRenderPass2KHR");
            G(CmdEndRenderPass, "vkCmdEndRenderPass"); G2(CmdEndRenderPass2, "vkCmdEndRenderPass2", "vkCmdEndRenderPass2KHR");
            G(QueueSubmit, "vkQueueSubmit"); G2(QueueSubmit2, "vkQueueSubmit2", "vkQueueSubmit2KHR");
            G(CreateBuffer, "vkCreateBuffer"); G(DestroyBuffer, "vkDestroyBuffer"); G(GetBufferMemoryRequirements, "vkGetBufferMemoryRequirements");
            G(AllocateMemory, "vkAllocateMemory"); G(FreeMemory, "vkFreeMemory"); G(BindBufferMemory, "vkBindBufferMemory");
            G(MapMemory, "vkMapMemory"); G(UnmapMemory, "vkUnmapMemory"); G(CmdCopyImageToBuffer, "vkCmdCopyImageToBuffer"); G(CmdClearColorImage, "vkCmdClearColorImage"); G(DeviceWaitIdle, "vkDeviceWaitIdle");
            G(CmdPipelineBarrier, "vkCmdPipelineBarrier"); G(QueuePresentKHR, "vkQueuePresentKHR");
#undef G
#undef G2
            ((PFN_vkGetPhysicalDeviceMemoryProperties)gipa(g_instance, "vkGetPhysicalDeviceMemoryProperties"))(phys, &snap_memp);
            logx("snap: ready, F7 saves the next frame's render targets (rendering %d, render pass %d)", d->CmdBeginRendering != NULL, d->CmdBeginRenderPass != NULL);
        }
        if (cfg_profile) {
            d->CmdResetQueryPool = (PFN_vkCmdResetQueryPool)gdpa(*out, "vkCmdResetQueryPool");
            d->CmdWriteTimestamp = (PFN_vkCmdWriteTimestamp)gdpa(*out, "vkCmdWriteTimestamp");
            d->GetQueryPoolResults = (PFN_vkGetQueryPoolResults)gdpa(*out, "vkGetQueryPoolResults");
            d->QueuePresentKHR = (PFN_vkQueuePresentKHR)gdpa(*out, "vkQueuePresentKHR");
            d->ts_period = p.limits.timestampPeriod;
            VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, 2 * QSLOTS, 0};
            VkResult qr = ((PFN_vkCreateQueryPool)gdpa(*out, "vkCreateQueryPool"))(*out, &qi, NULL, &d->qpool);
            logx("profile: timestamp query pool %s (period %.2f ns)", qr == VK_SUCCESS ? "ready" : "FAILED", d->ts_period);
            if (qr != VK_SUCCESS) d->qpool = VK_NULL_HANDLE;
        }
    }
    return r;
}
static VkResult VKAPI_CALL fx_create_instance(const VkInstanceCreateInfo *info, const VkAllocationCallbacks *alloc, VkInstance *out)
{
    decide();
    VkLayerInstanceCreateInfo *link = (VkLayerInstanceCreateInfo *)info->pNext;
    while (link && (link->sType != VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO || link->function != VK_LAYER_LINK_INFO)) link = (VkLayerInstanceCreateInfo *)link->pNext;
    if (!link) return VK_ERROR_INITIALIZATION_FAILED;
    next_gipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr; next_phys = link->u.pLayerInfo->pfnNextGetPhysicalDeviceProcAddr;
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)next_gipa(VK_NULL_HANDLE, "vkCreateInstance");
    VkResult r = create(info, alloc, out); if (r == VK_SUCCESS) g_instance = *out;
    return r;
}

static PFN_vkVoidFunction hook_for(const char *name)
{
    if (!strcmp(name, "vkDestroyDevice")) return (PFN_vkVoidFunction)fx_destroy_device;
    if (active != 1) return NULL;
    if (!strcmp(name, "vkCreateShaderModule")) return (PFN_vkVoidFunction)fx_create_shader_module;
    if ((cfg_sampler_log || cfg_sampler_fix) && !strcmp(name, "vkCreateSampler")) return (PFN_vkVoidFunction)fx_create_sampler;
    if (!strcmp(name, "vkDestroyShaderModule")) return (PFN_vkVoidFunction)fx_destroy_shader_module;
    if (!strcmp(name, "vkCreateComputePipelines")) return (PFN_vkVoidFunction)fx_create_compute;
    if (!strcmp(name, "vkCreateGraphicsPipelines")) return (PFN_vkVoidFunction)fx_create_graphics;
    if (cfg_hunt == 2) {
        if (!strcmp(name, "vkCmdDraw")) return (PFN_vkVoidFunction)fx_cmd_draw;
        if (!strcmp(name, "vkCmdDrawIndexed")) return (PFN_vkVoidFunction)fx_cmd_draw_indexed;
        if (!strcmp(name, "vkCmdDrawIndirect")) return (PFN_vkVoidFunction)fx_cmd_draw_indirect;
        if (!strcmp(name, "vkCmdDrawIndexedIndirect")) return (PFN_vkVoidFunction)fx_cmd_draw_indexed_indirect;
    }
    if (cfg_profile || n_skipfnv || cfg_hunt || cfg_barrier || cfg_snap) {
        if (!strcmp(name, "vkCmdBindPipeline")) return (PFN_vkVoidFunction)fx_cmd_bind;
        if (!strcmp(name, "vkCmdDispatch")) return (PFN_vkVoidFunction)fx_cmd_dispatch;
        if (!strcmp(name, "vkCmdDispatchIndirect")) return (PFN_vkVoidFunction)fx_cmd_dispatch_indirect;
    }
    if (cfg_snap) {
        static const struct { const char *n; void *f; } sh[] = {
            {"vkCreateImage", (void *)sn_create_image}, {"vkDestroyImage", (void *)sn_destroy_image}, {"vkBindImageMemory", (void *)sn_bind_image},
            {"vkBindImageMemory2", (void *)sn_bind_image2}, {"vkFreeMemory", (void *)sn_free_memory}, {"vkBindImageMemory2KHR", (void *)sn_bind_image2}, {"vkCreateImageView", (void *)sn_create_view}, {"vkCreateFramebuffer", (void *)sn_create_fb},
            {"vkCreateRenderPass", (void *)sn_create_rp}, {"vkCreateRenderPass2", (void *)sn_create_rp2}, {"vkCreateRenderPass2KHR", (void *)sn_create_rp2},
            {"vkCmdBeginRendering", (void *)sn_begin_rendering}, {"vkCmdBeginRenderingKHR", (void *)sn_begin_rendering},
            {"vkCmdEndRendering", (void *)sn_end_rendering}, {"vkCmdEndRenderingKHR", (void *)sn_end_rendering},
            {"vkCmdBeginRenderPass", (void *)sn_begin_rp}, {"vkCmdBeginRenderPass2", (void *)sn_begin_rp2}, {"vkCmdBeginRenderPass2KHR", (void *)sn_begin_rp2},
            {"vkCmdEndRenderPass", (void *)sn_end_rp}, {"vkCmdEndRenderPass2", (void *)sn_end_rp2}, {"vkCmdEndRenderPass2KHR", (void *)sn_end_rp2},
            {"vkQueueSubmit", (void *)sn_submit}, {"vkQueueSubmit2", (void *)sn_submit2}, {"vkQueueSubmit2KHR", (void *)sn_submit2},
            {"vkQueuePresentKHR", (void *)sn_present}};
        for (size_t i = 0; i < sizeof(sh) / sizeof(sh[0]); i++) if (!strcmp(name, sh[i].n)) return (PFN_vkVoidFunction)sh[i].f;
    }
    if (cfg_profile && !strcmp(name, "vkQueuePresentKHR")) return (PFN_vkVoidFunction)fx_present;
    return NULL;
}
__declspec(dllexport) PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char *name)
{
    if (!strcmp(name, "vkGetDeviceProcAddr")) return (PFN_vkVoidFunction)vkGetDeviceProcAddr;
    PFN_vkVoidFunction h = hook_for(name); if (h) return h;
    Dev *d = dev_for(device); return d ? d->gdpa(device, name) : NULL;
}
__declspec(dllexport) PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance inst, const char *name)
{
    if (!strcmp(name, "vkGetInstanceProcAddr")) return (PFN_vkVoidFunction)vkGetInstanceProcAddr;
    if (!strcmp(name, "vkCreateInstance")) return (PFN_vkVoidFunction)fx_create_instance;
    if (!strcmp(name, "vkCreateDevice")) return (PFN_vkVoidFunction)fx_create_device;
    if (!strcmp(name, "vkGetDeviceProcAddr")) return (PFN_vkVoidFunction)vkGetDeviceProcAddr;
    PFN_vkVoidFunction h = hook_for(name); if (h) return h;
    return next_gipa ? next_gipa(inst, name) : NULL;
}
static PFN_vkVoidFunction VKAPI_CALL fx_phys(VkInstance inst, const char *name) { return next_phys ? next_phys(inst, name) : next_gipa(inst, name); }
VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface *v)
{
    if (v->loaderLayerInterfaceVersion < 2) return VK_ERROR_INITIALIZATION_FAILED;
    v->loaderLayerInterfaceVersion = 2; v->pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    v->pfnGetDeviceProcAddr = vkGetDeviceProcAddr; v->pfnGetPhysicalDeviceProcAddr = fx_phys;
    return VK_SUCCESS;
}
BOOL WINAPI DllMain(HINSTANCE dll, DWORD reason, LPVOID reserved) { (void)reserved; if (reason == DLL_PROCESS_ATTACH) { self = dll; DisableThreadLibraryCalls(dll); } return TRUE; }
