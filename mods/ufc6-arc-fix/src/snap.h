/* 1.9: snap=1. F7 saves every color and depth target of the next frame, right after each render pass,
   to mods\arc-fix\snap\<time>\ (raw texels + manifest.txt), to find the pass where the Arc image breaks.
   Included by arcfix_layer.c after the Dev table. */

#define SNAP_CAP_IMG  (1u << 17)
#define SNAP_CAP_VIEW (1u << 17)
#define SNAP_CAP_FB   (1u << 14)
#define SNAP_CAP_RP   (1u << 12)
#define SNAP_CAP_CB   (1u << 12)
#define SNAP_MAX      2000
#define SNAP_MAX_BYTES (1400ull << 20)

typedef struct { uint64_t k; VkFormat fmt; uint32_t w, h, mips, layers, usage, samples, type; } SImg;
typedef struct { uint64_t k; uint64_t img; VkFormat fmt; uint32_t mip, layer; } SView;
typedef struct { uint64_t k; uint32_t n; uint64_t v[8]; } SFb;
typedef struct { uint64_t k; uint32_t n; VkFormat fmt[8]; VkImageLayout fin[8]; } SRp;
typedef struct { uint64_t k; uint32_t n; int suspending; uint64_t v[9]; VkImageLayout lay[9]; } SCb;
typedef struct { uint32_t seq; uint64_t cb, img, view; VkFormat fmt; uint32_t w, h, bytes, mip, layer, depth; VkImageLayout lay; VkBuffer buf; VkDeviceMemory mem; } SShot;

static SImg *s_img; static SView *s_view; static SFb *s_fb; static SRp *s_rp; static SCb *s_cb;
static SRWLOCK snap_lock = SRWLOCK_INIT, snap_list_lock = SRWLOCK_INIT;

static volatile LONG snap_state;      /* 0 idle, 1 armed (F7), 2 recording, 3 waiting to write */
static volatile LONG snap_seq; static volatile LONG64 snap_bytes;
static SShot snap_shots[SNAP_MAX]; static LONG n_shots;
static uint64_t snap_submits[8192]; static LONG n_submits;
static VkPhysicalDeviceMemoryProperties snap_memp;
static LONG snap_skipped_usage, snap_skipped_other;

static void *stbl(void *base, size_t sz, uint32_t cap, uint64_t k, int add)
{
    if (!base || !k) return NULL;
    uint32_t h = (uint32_t)((k * 0x9E3779B97F4A7C15ull) >> 40) & (cap - 1);
    for (uint32_t i = 0; i < cap; i++) {
        uint64_t *e = (uint64_t *)((char *)base + sz * ((h + i) & (cap - 1)));
        if (*e == k) return e;
        if (*e == 0) { if (add) { memset(e, 0, sz); *e = k; return e; } return NULL; }
    }
    return NULL;
}
static void snap_alloc_tables(void)
{
    if (s_img) return;
    s_img = (SImg *)calloc(SNAP_CAP_IMG, sizeof(SImg)); s_view = (SView *)calloc(SNAP_CAP_VIEW, sizeof(SView));
    s_fb = (SFb *)calloc(SNAP_CAP_FB, sizeof(SFb)); s_rp = (SRp *)calloc(SNAP_CAP_RP, sizeof(SRp)); s_cb = (SCb *)calloc(SNAP_CAP_CB, sizeof(SCb));
}
static int snap_is_depth(VkFormat f) { return f == VK_FORMAT_D16_UNORM || f == VK_FORMAT_X8_D24_UNORM_PACK32 || f == VK_FORMAT_D32_SFLOAT || f == VK_FORMAT_D16_UNORM_S8_UINT || f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT; }
static uint32_t snap_texel(VkFormat f)
{
    switch (f) {
    case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8_UINT: case VK_FORMAT_R8_SNORM: return 1;
    case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_R16_UNORM: case VK_FORMAT_R16_UINT: case VK_FORMAT_D16_UNORM: case VK_FORMAT_D16_UNORM_S8_UINT: case VK_FORMAT_R8G8_SNORM: return 2;
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_B8G8R8A8_SRGB: case VK_FORMAT_R8G8B8A8_SNORM: case VK_FORMAT_R8G8B8A8_UINT:
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: case VK_FORMAT_A2R10G10B10_UNORM_PACK32: case VK_FORMAT_B10G11R11_UFLOAT_PACK32: case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32:
    case VK_FORMAT_R16G16_SFLOAT: case VK_FORMAT_R16G16_UNORM: case VK_FORMAT_R16G16_SNORM: case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_R32_UINT: case VK_FORMAT_R32_SINT:
    case VK_FORMAT_D32_SFLOAT: case VK_FORMAT_X8_D24_UNORM_PACK32: case VK_FORMAT_D24_UNORM_S8_UINT: case VK_FORMAT_D32_SFLOAT_S8_UINT: case VK_FORMAT_A8B8G8R8_UNORM_PACK32: case VK_FORMAT_A8B8G8R8_SRGB_PACK32: return 4;
    case VK_FORMAT_R16G16B16A16_SFLOAT: case VK_FORMAT_R16G16B16A16_UNORM: case VK_FORMAT_R16G16B16A16_SNORM: case VK_FORMAT_R16G16B16A16_UINT: case VK_FORMAT_R32G32_SFLOAT: case VK_FORMAT_R32G32_UINT: return 8;
    case VK_FORMAT_R32G32B32A32_SFLOAT: case VK_FORMAT_R32G32B32A32_UINT: return 16;
    default: return 0;
    }
}
static uint32_t snap_memtype(uint32_t bits)
{
    int best = -1;
    for (uint32_t i = 0; i < snap_memp.memoryTypeCount; i++) {
        if (!(bits & (1u << i))) continue;
        VkMemoryPropertyFlags f = snap_memp.memoryTypes[i].propertyFlags;
        if (!(f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) || !(f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) continue;
        if (f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) return i;
        if (best < 0) best = (int)i;
    }
    return best < 0 ? UINT32_MAX : (uint32_t)best;
}

/* ---- 1.9.1: checkpoint candidates (screen-sized images that compute passes may write) ---- */
#define SNAP_MAX_CAND 512
typedef struct { uint64_t img; VkFormat fmt; uint32_t w, h, usage, bound; uint64_t mem; } SCand;
static SCand snap_cand[SNAP_MAX_CAND]; static int n_cand;
static volatile LONG snap_disp_frame, snap_disp_last = 200, snap_checkpoints;


typedef struct { LONG k; uint64_t pipe; uint32_t x, y, z; } SDisp;
static SDisp snap_disp[8192]; static volatile LONG n_snap_disp; static LONG snap_win_disp;
static void cand_add(uint64_t img, const VkImageCreateInfo *ci)
{
    if (n_snap_fmt) { int ok = 0; for (int i = 0; i < n_snap_fmt; i++) if (snap_fmt_list[i] == (int)ci->format) ok = 1; if (!ok) return; }
    if (ci->imageType != VK_IMAGE_TYPE_2D || ci->samples != VK_SAMPLE_COUNT_1_BIT || ci->arrayLayers != 1) return;
    if (!(ci->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) || !(ci->usage & (VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))) return;
    if (ci->extent.width < (uint32_t)cfg_snap_minw || ci->extent.height < 200 || ci->extent.width > (uint32_t)cfg_snap_maxw || ci->extent.height > (uint32_t)cfg_snap_maxw) return;
    if (!snap_texel(ci->format) || snap_is_depth(ci->format)) return;
    for (int i = 0; i < n_cand; i++) if (!snap_cand[i].img) { snap_cand[i] = (SCand){img, ci->format, ci->extent.width, ci->extent.height, ci->usage, 0}; return; }
    if (n_cand < SNAP_MAX_CAND) snap_cand[n_cand++] = (SCand){img, ci->format, ci->extent.width, ci->extent.height, ci->usage, 0};
}
static void cand_set(uint64_t img, int bound_or_del, uint64_t mem)   /* 1 bound, -1 destroyed */
{
    for (int i = 0; i < n_cand; i++) if (snap_cand[i].img == img) { if (bound_or_del < 0) snap_cand[i].img = 0; else { snap_cand[i].bound = 1; snap_cand[i].mem = mem; } }
}
static void cand_mem_freed(uint64_t mem) { for (int i = 0; i < n_cand; i++) if (snap_cand[i].img && snap_cand[i].mem == mem) snap_cand[i].img = 0; }

/* ---- resource tracking ---- */
static VkResult VKAPI_CALL sn_create_image(VkDevice device, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *out)
{
    Dev *d = dev_for(device);
    VkImageCreateInfo ci2;   /* 1.9.8: hist_clear needs to clear the history images, so they get transfer-dst usage */
    if (n_hist_fnv && n_snap_fmt) { for (int i = 0; i < n_snap_fmt; i++) if (snap_fmt_list[i] == (int)ci->format) { ci2 = *ci; ci2.usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT; ci = &ci2; break; } }
    VkResult r = d->CreateImage(device, ci, a, out);
    if (r == VK_SUCCESS && *out) {
        AcquireSRWLockExclusive(&snap_lock);
        SImg *e = (SImg *)stbl(s_img, sizeof(SImg), SNAP_CAP_IMG, (uint64_t)*out, 1);
        if (e) { e->fmt = ci->format; e->w = ci->extent.width; e->h = ci->extent.height; e->mips = ci->mipLevels; e->layers = ci->arrayLayers; e->usage = ci->usage; e->samples = ci->samples; e->type = ci->imageType; }
        if ((cfg_snap & 4) || n_hist_fnv) cand_add((uint64_t)*out, ci);
        ReleaseSRWLockExclusive(&snap_lock);
    }
    return r;
}
static VkResult VKAPI_CALL sn_create_view(VkDevice device, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *a, VkImageView *out)
{
    Dev *d = dev_for(device); VkResult r = d->CreateImageView(device, ci, a, out);
    if (r == VK_SUCCESS && *out) {
        AcquireSRWLockExclusive(&snap_lock);
        SView *e = (SView *)stbl(s_view, sizeof(SView), SNAP_CAP_VIEW, (uint64_t)*out, 1);
        if (e) { e->img = (uint64_t)ci->image; e->fmt = ci->format; e->mip = ci->subresourceRange.baseMipLevel; e->layer = ci->subresourceRange.baseArrayLayer; }
        ReleaseSRWLockExclusive(&snap_lock);
    }
    return r;
}
static VkResult VKAPI_CALL sn_create_fb(VkDevice device, const VkFramebufferCreateInfo *ci, const VkAllocationCallbacks *a, VkFramebuffer *out)
{
    Dev *d = dev_for(device); VkResult r = d->CreateFramebuffer(device, ci, a, out);
    if (r == VK_SUCCESS && *out && !(ci->flags & VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT) && ci->pAttachments) {
        AcquireSRWLockExclusive(&snap_lock);
        SFb *e = (SFb *)stbl(s_fb, sizeof(SFb), SNAP_CAP_FB, (uint64_t)*out, 1);
        if (e) { e->n = ci->attachmentCount > 8 ? 8 : ci->attachmentCount; for (uint32_t i = 0; i < e->n; i++) e->v[i] = (uint64_t)ci->pAttachments[i]; }
        ReleaseSRWLockExclusive(&snap_lock);
    }
    return r;
}
static VkResult VKAPI_CALL sn_create_rp(VkDevice device, const VkRenderPassCreateInfo *ci, const VkAllocationCallbacks *a, VkRenderPass *out)
{
    Dev *d = dev_for(device); VkResult r = d->CreateRenderPass(device, ci, a, out);
    if (r == VK_SUCCESS && *out) {
        AcquireSRWLockExclusive(&snap_lock);
        SRp *e = (SRp *)stbl(s_rp, sizeof(SRp), SNAP_CAP_RP, (uint64_t)*out, 1);
        if (e) { e->n = ci->attachmentCount > 8 ? 8 : ci->attachmentCount; for (uint32_t i = 0; i < e->n; i++) { e->fmt[i] = ci->pAttachments[i].format; e->fin[i] = ci->pAttachments[i].finalLayout; } }
        ReleaseSRWLockExclusive(&snap_lock);
    }
    return r;
}
static VkResult VKAPI_CALL sn_create_rp2(VkDevice device, const VkRenderPassCreateInfo2 *ci, const VkAllocationCallbacks *a, VkRenderPass *out)
{
    Dev *d = dev_for(device); VkResult r = d->CreateRenderPass2(device, ci, a, out);
    if (r == VK_SUCCESS && *out) {
        AcquireSRWLockExclusive(&snap_lock);
        SRp *e = (SRp *)stbl(s_rp, sizeof(SRp), SNAP_CAP_RP, (uint64_t)*out, 1);
        if (e) { e->n = ci->attachmentCount > 8 ? 8 : ci->attachmentCount; for (uint32_t i = 0; i < e->n; i++) { e->fmt[i] = ci->pAttachments[i].format; e->fin[i] = ci->pAttachments[i].finalLayout; } }
        ReleaseSRWLockExclusive(&snap_lock);
    }
    return r;
}

/* ---- the copies ---- */
static void snap_copy(Dev *d, VkCommandBuffer cb, uint64_t view, VkImageLayout lay)
{
    SView v; SImg im; int ok = 0;
    AcquireSRWLockShared(&snap_lock);
    SView *pv = (SView *)stbl(s_view, sizeof(SView), SNAP_CAP_VIEW, view, 0);
    if (pv) { v = *pv; SImg *pi = (SImg *)stbl(s_img, sizeof(SImg), SNAP_CAP_IMG, v.img, 0); if (pi) { im = *pi; ok = 1; } }
    ReleaseSRWLockShared(&snap_lock);
    if (!ok) { InterlockedIncrement(&snap_skipped_other); return; }
    if (!(im.usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) { InterlockedIncrement(&snap_skipped_usage); return; }
    if (im.samples != VK_SAMPLE_COUNT_1_BIT || im.type != VK_IMAGE_TYPE_2D || lay == VK_IMAGE_LAYOUT_UNDEFINED || lay == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) { InterlockedIncrement(&snap_skipped_other); return; }
    uint32_t ts = snap_texel(im.fmt), dep = snap_is_depth(im.fmt);
    if (!ts) { InterlockedIncrement(&snap_skipped_other); logx("snap: format %d not saved", (int)im.fmt); return; }
    uint32_t w = im.w >> v.mip, h = im.h >> v.mip; if (!w) w = 1; if (!h) h = 1;
    if (im.fmt == VK_FORMAT_D16_UNORM_S8_UINT) ts = 2; else if (dep) ts = 4;
    uint64_t bytes = (uint64_t)w * h * ts;
    if (InterlockedAdd64(&snap_bytes, (LONG64)bytes) > (LONG64)SNAP_MAX_BYTES) return;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    VkBuffer buf; if (d->CreateBuffer(d->device, &bi, NULL, &buf) != VK_SUCCESS) return;
    VkMemoryRequirements mr; d->GetBufferMemoryRequirements(d->device, buf, &mr);
    uint32_t mt = snap_memtype(mr.memoryTypeBits);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, mt};
    VkDeviceMemory mem;
    if (mt == UINT32_MAX || d->AllocateMemory(d->device, &ai, NULL, &mem) != VK_SUCCESS) { d->DestroyBuffer(d->device, buf, NULL); return; }
    d->BindBufferMemory(d->device, buf, mem, 0);
    LONG slot = -1;
    AcquireSRWLockExclusive(&snap_list_lock); if (n_shots < SNAP_MAX) slot = n_shots++; ReleaseSRWLockExclusive(&snap_list_lock);
    if (slot < 0) { d->FreeMemory(d->device, mem, NULL); d->DestroyBuffer(d->device, buf, NULL); return; }
    VkImageAspectFlags asp = dep ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    int keep = (lay == VK_IMAGE_LAYOUT_GENERAL || lay == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkImageLayout cl = keep ? lay : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT,
        lay, cl, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, (VkImage)v.img, {asp, v.mip, 1, v.layer, 1}};
    d->CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    VkBufferImageCopy rg = {0, 0, 0, {asp, v.mip, v.layer, 1}, {0, 0, 0}, {w, h, 1}};
    d->CmdCopyImageToBuffer(cb, (VkImage)v.img, cl, buf, 1, &rg);
    VkImageMemoryBarrier b2 = b; b2.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT; b2.dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT; b2.oldLayout = cl; b2.newLayout = lay;
    VkBufferMemoryBarrier hb = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, buf, 0, VK_WHOLE_SIZE};
    d->CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 0, NULL, 1, &hb, 1, &b2);
    SShot *s = &snap_shots[slot];
    s->seq = (uint32_t)InterlockedIncrement(&snap_seq); s->cb = (uint64_t)cb; s->img = v.img; s->view = view; s->fmt = im.fmt; s->w = w; s->h = h; s->bytes = (uint32_t)bytes;
    s->mip = v.mip; s->layer = v.layer; s->depth = dep; s->lay = lay; s->buf = buf; s->mem = mem;
}
static void snap_cb_begin(VkCommandBuffer cb, uint32_t n, const uint64_t *views, const VkImageLayout *lays, int suspending)
{
    AcquireSRWLockExclusive(&snap_lock);
    SCb *e = (SCb *)stbl(s_cb, sizeof(SCb), SNAP_CAP_CB, (uint64_t)cb, 1);
    if (e) { e->n = n > 9 ? 9 : n; e->suspending = suspending; for (uint32_t i = 0; i < e->n; i++) { e->v[i] = views[i]; e->lay[i] = lays[i]; } }
    ReleaseSRWLockExclusive(&snap_lock);
}
static void snap_cb_end(Dev *d, VkCommandBuffer cb)
{
    SCb c; int ok = 0;
    AcquireSRWLockExclusive(&snap_lock);
    SCb *e = (SCb *)stbl(s_cb, sizeof(SCb), SNAP_CAP_CB, (uint64_t)cb, 0);
    if (e && e->n) { c = *e; e->n = 0; ok = 1; }
    ReleaseSRWLockExclusive(&snap_lock);
    if (!ok || c.suspending || snap_state != 2 || !(cfg_snap & 1)) return;
    for (uint32_t i = 0; i < c.n; i++) if (c.v[i]) snap_copy(d, cb, c.v[i], c.lay[i]);
}
static void snap_rp_begin(VkCommandBuffer cb, const VkRenderPassBeginInfo *info)
{
    if (snap_state != 2 || !info) return;
    uint64_t views[9]; VkImageLayout lays[9]; uint32_t n = 0;
    const VkRenderPassAttachmentBeginInfo *ab = NULL;
    for (const VkBaseInStructure *p = (const VkBaseInStructure *)info->pNext; p; p = p->pNext) if (p->sType == VK_STRUCTURE_TYPE_RENDER_PASS_ATTACHMENT_BEGIN_INFO) ab = (const VkRenderPassAttachmentBeginInfo *)p;
    AcquireSRWLockShared(&snap_lock);
    SRp *rp = (SRp *)stbl(s_rp, sizeof(SRp), SNAP_CAP_RP, (uint64_t)info->renderPass, 0);
    SFb *fb = (SFb *)stbl(s_fb, sizeof(SFb), SNAP_CAP_FB, (uint64_t)info->framebuffer, 0);
    if (rp) {
        n = rp->n > 8 ? 8 : rp->n;
        for (uint32_t i = 0; i < n; i++) {
            views[i] = ab && i < ab->attachmentCount ? (uint64_t)ab->pAttachments[i] : fb && i < fb->n ? fb->v[i] : 0;
            lays[i] = rp->fin[i];
        }
    }
    ReleaseSRWLockShared(&snap_lock);
    snap_cb_begin(cb, n, views, lays, 0);
}

static void VKAPI_CALL sn_begin_rendering(VkCommandBuffer cb, const VkRenderingInfo *ri)
{
    Dev *d = dev_for((VkDevice)(void *)cb); d->CmdBeginRendering(cb, ri);
    if (snap_state != 2 || !ri) return;
    uint64_t views[9]; VkImageLayout lays[9]; uint32_t n = 0;
    for (uint32_t i = 0; i < ri->colorAttachmentCount && n < 8; i++) { views[n] = (uint64_t)ri->pColorAttachments[i].imageView; lays[n++] = ri->pColorAttachments[i].imageLayout; }
    if (ri->pDepthAttachment && ri->pDepthAttachment->imageView) { views[n] = (uint64_t)ri->pDepthAttachment->imageView; lays[n++] = ri->pDepthAttachment->imageLayout; }
    snap_cb_begin(cb, n, views, lays, (ri->flags & VK_RENDERING_SUSPENDING_BIT) != 0);
}
static void VKAPI_CALL sn_end_rendering(VkCommandBuffer cb) { Dev *d = dev_for((VkDevice)(void *)cb); d->CmdEndRendering(cb); if (snap_state == 2) snap_cb_end(d, cb); }
static void VKAPI_CALL sn_begin_rp(VkCommandBuffer cb, const VkRenderPassBeginInfo *info, VkSubpassContents c) { Dev *d = dev_for((VkDevice)(void *)cb); d->CmdBeginRenderPass(cb, info, c); snap_rp_begin(cb, info); }
static void VKAPI_CALL sn_begin_rp2(VkCommandBuffer cb, const VkRenderPassBeginInfo *info, const VkSubpassBeginInfo *s) { Dev *d = dev_for((VkDevice)(void *)cb); d->CmdBeginRenderPass2(cb, info, s); snap_rp_begin(cb, info); }
static void VKAPI_CALL sn_end_rp(VkCommandBuffer cb) { Dev *d = dev_for((VkDevice)(void *)cb); d->CmdEndRenderPass(cb); if (snap_state == 2) snap_cb_end(d, cb); }
static void VKAPI_CALL sn_end_rp2(VkCommandBuffer cb, const VkSubpassEndInfo *s) { Dev *d = dev_for((VkDevice)(void *)cb); d->CmdEndRenderPass2(cb, s); if (snap_state == 2) snap_cb_end(d, cb); }

static void snap_note_submit(uint64_t cb) { if (snap_state != 2) return; LONG i = InterlockedIncrement(&n_submits) - 1; if (i < 8192) snap_submits[i] = cb; }
static VkResult VKAPI_CALL sn_submit(VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f)
{
    Dev *d = dev_for((VkDevice)(void *)q);
    if (snap_state == 2) for (uint32_t i = 0; i < n; i++) for (uint32_t j = 0; j < s[i].commandBufferCount; j++) snap_note_submit((uint64_t)s[i].pCommandBuffers[j]);
    return d->QueueSubmit(q, n, s, f);
}
static VkResult VKAPI_CALL sn_submit2(VkQueue q, uint32_t n, const VkSubmitInfo2 *s, VkFence f)
{
    Dev *d = dev_for((VkDevice)(void *)q);
    if (snap_state == 2) for (uint32_t i = 0; i < n; i++) for (uint32_t j = 0; j < s[i].commandBufferInfoCount; j++) snap_note_submit((uint64_t)s[i].pCommandBufferInfos[j].commandBuffer);
    return d->QueueSubmit2(q, n, s, f);
}

static void snap_write(Dev *d)
{
    wchar_t dir[MAX_PATH]; GetModuleFileNameW(self, dir, MAX_PATH); wchar_t *sl = wcsrchr(dir, L'\\'); if (sl) *sl = 0;
    SYSTEMTIME t; GetLocalTime(&t);
    wchar_t sub[MAX_PATH]; _snwprintf(sub, MAX_PATH, L"%s\\snap", dir); CreateDirectoryW(sub, NULL);
    _snwprintf(sub, MAX_PATH, L"%s\\snap\\%02d%02d%02d", dir, t.wHour, t.wMinute, t.wSecond); CreateDirectoryW(sub, NULL);
    wchar_t fn[MAX_PATH]; _snwprintf(fn, MAX_PATH, L"%s\\manifest.txt", sub);
    FILE *m = _wfopen(fn, L"w");
    LONG ns = n_submits > 8192 ? 8192 : n_submits;
    if (m) { fprintf(m, "submits %ld\n", ns); for (LONG i = 0; i < ns; i++) fprintf(m, "submit %ld %016llx\n", i, (unsigned long long)snap_submits[i]);
             fprintf(m, "shots %ld skipped_usage %ld skipped_other %ld\n", n_shots, snap_skipped_usage, snap_skipped_other); }
    for (LONG i = 0; i < n_shots; i++) {
        SShot *s = &snap_shots[i]; void *p = NULL;
        if (d->MapMemory(d->device, s->mem, 0, VK_WHOLE_SIZE, 0, &p) == VK_SUCCESS && p) {
            _snwprintf(fn, MAX_PATH, L"%s\\%04u.raw", sub, s->seq);
            FILE *o = _wfopen(fn, L"wb"); if (o) { fwrite(p, 1, s->bytes, o); fclose(o); }
            d->UnmapMemory(d->device, s->mem);
        }
        if (m) fprintf(m, "shot %u cb %016llx img %016llx view %016llx fmt %d w %u h %u mip %u layer %u depth %u layout %d bytes %u\n", s->seq,
                       (unsigned long long)s->cb, (unsigned long long)s->img, (unsigned long long)s->view, (int)s->fmt, s->w, s->h, s->mip, s->layer, s->depth, (int)s->lay, s->bytes);
        d->DestroyBuffer(d->device, s->buf, NULL); d->FreeMemory(d->device, s->mem, NULL);
    }
    if (m) { LONG nd = n_snap_disp > 8192 ? 8192 : n_snap_disp;
        for (LONG i = 0; i < nd; i++) { uint32_t w = 0, f = 0; AcquireSRWLockShared(&ps_lock); PStat *ps = ps_find(snap_disp[i].pipe, 0); if (ps) { w = ps->words; f = ps->fnv; } ReleaseSRWLockShared(&ps_lock);
            fprintf(m, "disp %ld pipe %016llx fnv %08x words %u groups %u %u %u\n", snap_disp[i].k, (unsigned long long)snap_disp[i].pipe, f, w, snap_disp[i].x, snap_disp[i].y, snap_disp[i].z); }
        fclose(m); }
    logx("snap: %ld checkpoints, %d candidate images, %ld dispatches in the frame before", snap_checkpoints, n_cand, snap_disp_last); snap_checkpoints = 0;
    logx("snap: %ld targets saved (%lld MB), %ld command buffers submitted, skipped %ld without copy usage and %ld others", n_shots, (long long)(snap_bytes >> 20), ns, snap_skipped_usage, snap_skipped_other);
    n_shots = 0; n_submits = 0; snap_bytes = 0; snap_seq = 0; snap_skipped_usage = snap_skipped_other = 0;
}
static void VKAPI_CALL sn_destroy_image(VkDevice device, VkImage img, const VkAllocationCallbacks *a)
{
    Dev *d = dev_for(device);
    if (img) { AcquireSRWLockExclusive(&snap_lock); cand_set((uint64_t)img, -1, 0); ReleaseSRWLockExclusive(&snap_lock); }
    d->DestroyImage(device, img, a);
}
static VkResult VKAPI_CALL sn_bind_image(VkDevice device, VkImage img, VkDeviceMemory mem, VkDeviceSize off)
{
    Dev *d = dev_for(device); VkResult r = d->BindImageMemory(device, img, mem, off);
    if (r == VK_SUCCESS) { AcquireSRWLockExclusive(&snap_lock); cand_set((uint64_t)img, 1, (uint64_t)mem); ReleaseSRWLockExclusive(&snap_lock); }
    return r;
}
static void VKAPI_CALL sn_free_memory(VkDevice device, VkDeviceMemory mem, const VkAllocationCallbacks *a)
{
    Dev *d = dev_for(device);
    if (mem) { AcquireSRWLockExclusive(&snap_lock); cand_mem_freed((uint64_t)mem); ReleaseSRWLockExclusive(&snap_lock); }
    d->FreeMemory(device, mem, a);
}
static VkResult VKAPI_CALL sn_bind_image2(VkDevice device, uint32_t n, const VkBindImageMemoryInfo *bi)
{
    Dev *d = dev_for(device); VkResult r = d->BindImageMemory2(device, n, bi);
    if (r == VK_SUCCESS) { AcquireSRWLockExclusive(&snap_lock); for (uint32_t i = 0; i < n; i++) cand_set((uint64_t)bi[i].image, 1, (uint64_t)bi[i].memory); ReleaseSRWLockExclusive(&snap_lock); }
    return r;
}
/* copy one whole candidate image (mip 0, GENERAL layout assumed) */
static void snap_copy_img(Dev *d, VkCommandBuffer cb, SCand c, uint32_t disp)
{
    uint32_t ts = snap_texel(c.fmt); uint64_t bytes = (uint64_t)c.w * c.h * ts;
    if (InterlockedAdd64(&snap_bytes, (LONG64)bytes) > (LONG64)SNAP_MAX_BYTES) return;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    VkBuffer buf; if (d->CreateBuffer(d->device, &bi, NULL, &buf) != VK_SUCCESS) return;
    VkMemoryRequirements mr; d->GetBufferMemoryRequirements(d->device, buf, &mr);
    uint32_t mt = snap_memtype(mr.memoryTypeBits); VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, mt}; VkDeviceMemory mem;
    if (mt == UINT32_MAX || d->AllocateMemory(d->device, &ai, NULL, &mem) != VK_SUCCESS) { d->DestroyBuffer(d->device, buf, NULL); return; }
    d->BindBufferMemory(d->device, buf, mem, 0);
    LONG slot = -1; AcquireSRWLockExclusive(&snap_list_lock); if (n_shots < SNAP_MAX) slot = n_shots++; ReleaseSRWLockExclusive(&snap_list_lock);
    if (slot < 0) { d->FreeMemory(d->device, mem, NULL); d->DestroyBuffer(d->device, buf, NULL); return; }
    VkBufferImageCopy rg = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {c.w, c.h, 1}};
    d->CmdCopyImageToBuffer(cb, (VkImage)c.img, VK_IMAGE_LAYOUT_GENERAL, buf, 1, &rg);
    SShot *s = &snap_shots[slot];
    s->seq = (uint32_t)InterlockedIncrement(&snap_seq); s->cb = (uint64_t)cb; s->img = c.img; s->view = disp; s->fmt = c.fmt; s->w = c.w; s->h = c.h; s->bytes = (uint32_t)bytes;
    s->mip = 0; s->layer = 0; s->depth = 0; s->lay = VK_IMAGE_LAYOUT_GENERAL; s->buf = buf; s->mem = mem;
}
/* called after every dispatch; in the snap frame, every Nth dispatch copies all candidates */
static void snap_after_dispatch(Dev *d, VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z)
{
    LONG k = InterlockedIncrement(&snap_disp_frame);
    if (snap_state != 2 || !(cfg_snap & 4) || k > cfg_snap_window) return;
    { LONG i = InterlockedIncrement(&n_snap_disp) - 1; if (i < 8192) snap_disp[i] = (SDisp){k, cb_get(cb), x, y, z}; }
    LONG every = cfg_snap_every ? cfg_snap_every : (snap_disp_last / 5 > 1 ? snap_disp_last / 5 : 1);
    if (k < cfg_snap_from || k > cfg_snap_to) return;
    if (n_snap_fnv) {   /* checkpoint only after the listed shaders */
        uint32_t f = 0; AcquireSRWLockShared(&ps_lock); PStat *ps = ps_find(cb_get(cb), 0); if (ps) f = ps->fnv; ReleaseSRWLockShared(&ps_lock);
        int hit = 0; for (int i = 0; i < n_snap_fnv; i++) if (snap_fnv_list[i] == f) hit = 1;
        if (!hit) return;
    } else if (cfg_snap_minwords) {   /* checkpoint only after big shaders (the material passes), ignoring snap_every */
        uint32_t w = 0; AcquireSRWLockShared(&ps_lock); PStat *ps = ps_find(cb_get(cb), 0); if (ps) w = ps->words; ReleaseSRWLockShared(&ps_lock);
        if (w < (uint32_t)cfg_snap_minwords) return;
    } else if ((k - cfg_snap_from) % every) return;
    SCand list[SNAP_MAX_CAND]; int n = 0;
    AcquireSRWLockShared(&snap_lock); for (int i = 0; i < n_cand; i++) if (snap_cand[i].img && snap_cand[i].bound) list[n++] = snap_cand[i]; ReleaseSRWLockShared(&snap_lock);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT};
    d->CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    for (int i = 0; i < n; i++) snap_copy_img(d, cb, list[i], (uint32_t)k);
    VkMemoryBarrier mb2 = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_READ_BIT};
    d->CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb2, 0, NULL, 0, NULL);
    InterlockedIncrement(&snap_checkpoints);
}
static int snap_key_prev;
static VkResult VKAPI_CALL sn_present(VkQueue q, const VkPresentInfoKHR *info)
{
    Dev *d = dev_for((VkDevice)(void *)q);
    int k = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
    static int test_armed;
    if ((cfg_snap & 2) && !test_armed) { test_armed = 1; k = 1; snap_key_prev = 0; }   /* snap=2: self test, arms at once */
    if (k && !snap_key_prev && snap_state == 0) { snap_state = 1; logx("snap: F7, the next frame will be saved"); }
    snap_key_prev = k;
    LONG nd = snap_disp_frame;
    VkResult r = !info ? VK_SUCCESS : cfg_profile ? fx_present(q, info) : d->QueuePresentKHR(q, info);   /* NULL info: self test tick */
    /* the window runs for cfg_snap_window dispatches; the files are written 60 presents later, when the GPU is long done (no device-wide wait) */
    static int wait_presents;
    if (snap_state == 2) { if (nd >= cfg_snap_window || (cfg_snap & 2)) { snap_state = 3; wait_presents = (cfg_snap & 2) ? 0 : 60; logx("snap: window closed after %ld dispatches", nd); } }
    if (snap_state == 3) { if (wait_presents-- <= 0) { if (cfg_snap & 2) d->DeviceWaitIdle(d->device); snap_write(d); snap_state = 0; } }
    else if (snap_state == 1) { snap_state = 2; snap_win_disp = 0; n_snap_disp = 0; snap_disp_frame = 0; nd = 0; }
    else if (nd) snap_disp_last = nd;
    if (snap_state != 2) snap_disp_frame = 0; else if (nd) snap_disp_frame = snap_disp_frame;   /* inside the window the count keeps running */
    return r;
}

/* 1.9.8 hist_clear_fnvs: before each dispatch of the listed shaders, clear every tracked candidate image (snap_fmts filter) to zero,
   so the temporal history they would read carries nothing over from the previous frame */
static void hist_clear_before(Dev *d, VkCommandBuffer cb)
{
    uint32_t f = 0; AcquireSRWLockShared(&ps_lock); PStat *ps = ps_find(cb_get(cb), 0); if (ps) f = ps->fnv; ReleaseSRWLockShared(&ps_lock);
    int hit = 0; for (int i = 0; i < n_hist_fnv; i++) if (hist_fnv_list[i] == f) hit = 1;
    if (!hit || !d->CmdClearColorImage) return;
    SCand list[SNAP_MAX_CAND]; int n = 0;
    AcquireSRWLockShared(&snap_lock); for (int i = 0; i < n_cand; i++) if (snap_cand[i].img && snap_cand[i].bound && (snap_cand[i].usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) list[n++] = snap_cand[i]; ReleaseSRWLockShared(&snap_lock);
    if (!n) return;
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT};
    d->CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    VkClearColorValue z = {{0, 0, 0, 0}}; VkImageSubresourceRange r = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    for (int i = 0; i < n; i++) d->CmdClearColorImage(cb, (VkImage)list[i].img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &r);
    VkMemoryBarrier mb2 = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    d->CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb2, 0, NULL, 0, NULL);
    LONG c = InterlockedIncrement(&n_hist_clears); if (c <= 3 || c % 1000 == 0) logx("hist_clear: %ld clears (%d images each)", c, n);
}
