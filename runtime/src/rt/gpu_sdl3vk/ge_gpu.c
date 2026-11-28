/* GPU GE rasterizer: full GPU rendering with persistent framebuffers (see README.md).
 *
 * AI disclosure: original Vulkan backend (NOT a port of PPSSPP's GPU), written with
 * substantial assistance from an LLM (Anthropic Claude). It reproduces PSP/GE pixel rules
 * derived from PPSSPP's software renderer (via ge.c), so it is GPLv2+. See CREDITS.md.
 *
 * Architecture: ge.c keeps doing vertex decode + T&L + clipping + primitive acceptance
 * (the parts validated against PPSSPP), then hands SCREEN-SPACE primitives to this
 * backend through the GeGpuHooks seam. Every primitive renders on the GPU — there is no
 * software-rasterizer fallback; unmappable blend modes are approximated (see
 * build_state). GE framebuffers are PERSISTENT GPU images (color RGBA8 + shared D16
 * depth keyed by zbp): no guest-VRAM upload/readback per flush. Guest VRAM is read only
 * when a target is first created (or invalidated by a CPU write: movie decode, DMA),
 * and written only on the rare paths that genuinely consume it (CLUT load from VRAM,
 * target eviction). Presentation blits the GPU image directly to the swapchain.
 *
 * Batches accumulate across GE lists and are submitted only when something consumes the
 * target: a retarget, a present, self-sampling (render-to-texture feedback), buffer
 * exhaustion. A submit is GPU-only (record + submit + fence); there is no pixel
 * conversion on the CPU in the steady state.
 *
 * Faithfulness notes (vs ge.c, the reference):
 *  - Coverage: x/y pre-snapped to the PSP 28.4 grid; Vulkan rasterizes at pixel centers
 *    with a top-left fill rule, matching raster_tri's integer edges.
 *  - Interpolation: all varyings noperspective; u*rw, v*rw, rw interpolate affinely and
 *    divide per pixel, exactly like the software inner loop.
 *  - Culling: draw_prim already reorders vertices for cull mode/strip parity; raster_tri
 *    keeps positive-cross (clockwise in Vulkan's framebuffer convention), so front face
 *    is CLOCKWISE with back-face culling.
 *  - Textures decode through ge.c's own sampler (ge_decode_tex_rgba); CLUT/swizzle is
 *    reference-correct by construction. Render-to-texture binds the target image
 *    directly when the address/stride match (a snapshot copy for feedback loops).
 *  - Approximated (no software fallback): doubled DST-alpha blend factors (halved),
 *    min/max/absdiff blend equations (factors ignored / subtract), two distinct FIX
 *    constants (dst rounded to ZERO/ONE), partial-byte write masks (>= 0x80 disables
 *    the channel), ordered dithering (skipped), lines/points (1px quads, not DDA).
 *    Doubled SRC-alpha factors are exact (premultiplied in the shader).
 */
#include "ge_gpu.h"
#include "sdl3vk.h"

#define _CRT_SECURE_NO_WARNINGS
#include "../recomp.h"
#include "../ge_shared.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>   /* texture packs: FindFirstFileA, CreateDirectoryA */
#else
#include "win_compat.h"
#endif
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

#define FB_W 512            /* full PSP framebuffer stride */
#define FB_H 272
#define DRAW_W 480          /* pixels the GE can actually write */
/* Internal resolution: every target (and its depth) is s_sc times the PSP size in each
 * direction; geometry, scissors and blits scale with it, while guest VRAM (readback/upload)
 * and texel addressing stay at 1x. SW/SH are the scaled image size. */
static int s_sc = 1;
#define SW ((uint32_t)(FB_W * s_sc))
#define SH ((uint32_t)(FB_H * s_sc))
#define MAX_VERTS  524288
#define MAX_BATCH  4096
#define MAX_PIPES  1024
#define MAX_TEX    1024
#define MAX_TGT    8
#define MAX_DEP    4

static const uint32_t k_vert_spv[] =
#include "psp_vert.inc"
;
static const uint32_t k_frag_spv[] =
#include "psp_frag.inc"
;
static const uint32_t k_frag_dual_spv[] =   /* + the dual-source blend output (sdl3vk_dual_src) */
#include "psp_frag_dual.inc"
;
static const uint32_t k_gr_vert_spv[] =     /* glow buffer resolve (glow_resolve) */
#include "glow_resolve_vert.inc"
;
static const uint32_t k_gr_frag_spv[] =
#include "glow_resolve_frag.inc"
;

/* ---- captured vertex (must match psp.vert input layout) ------------------------------ */
typedef struct { float x, y, z, rw, u, v, fog; uint32_t rgba;
                 float px, py, pz, pw; } GpuVert;   /* p*: previous-frame clip position (pw 0: none) */

/* fragment push constants (must match psp.frag PC block) */
typedef struct { int32_t cfg[4]; float texenv[4]; float fogcol[4]; float texsize[4]; int32_t depal[4]; } PushPC;
enum { F_TEX = 1, F_RGBA = 2, F_DBL = 4, F_FOG = 8, F_PERSP = 16, F_CLEAR = 32,
       F_NEAREST = 64, F_SA2X = 128, F_SA2XI = 256, F_DEPAL = 512, F_STENCIL = 1024, F_LOWRES = 2048, F_LOWRES1 = 8192 };

typedef struct {
    uint8_t blend_on, srcf, dstf, eq;      /* VkBlendFactor / VkBlendOp values */
    uint8_t cull;                          /* VkCullModeFlagBits */
    uint8_t ztest, zwrite, zfunc;          /* VkCompareOp */
    uint8_t cmask;                         /* VkColorComponentFlags */
    uint8_t arepl;                         /* alpha = stencil value (texenv.w), not blended */
    uint8_t tfunc;                         /* texture function (psp.frag SPEC_TFUNC), 0xFF: any */
    uint16_t spec;                         /* fragment flags the shader is built for (psp.frag SPEC) */
} PipeKey;
/* SR_CTRL "spec 0": every pipeline gets the full shader (A/B of the specialization, live) */
volatile int g_spec_off = 0;
/* glow buffer reads: 5 (default) resolve it once into a 1x RGBA image read with plain bilinear
 * filtering (glow_resolve); 1 one palette read per 1x block in the composite's shader; 4 the old
 * four-point average. SR_CTRL "glowtaps 1|4|5" (A/B, live) */
volatile int g_glow_taps = 5;
#define GR_W 512                           /* glow resolve image: 1x, a PSP texture at most */
#define GR_H 512
static int s_gr_inuse = 0;                 /* pending batches sample the resolve image (glow_resolve) */

typedef struct {
    PipeKey key;
    int32_t sx, sy, sw, sh;                /* scissor rect */
    float   bconst[4];                     /* blend constants (FIX factors) */
    PushPC  pc;
    VkDescriptorSet dset;
    uint32_t first, count;
    int32_t draw;                          /* frame-interpolation draw id (-1: 2D / none) */
} Batch;

/* per-draw frame interpolation reprojection (psp.vert, instance-rate vertex attributes 5-10) */
typedef struct { float R[16]; float vs[4]; float vc[4]; } PushVS;
static VkBuffer s_fivs_buf; static VkDeviceMemory s_fivs_m;
#define FIVS_SLOTS 8                        /* replays in flight (high refresh rate: several a frame) */
static PushVS  *s_fivs_map;                /* instance buffer: FIVS_SLOTS x (entry 0 = none, one per draw) */
static int      s_fivs_slot = 0, s_fivs_ci[FIVS_SLOTS] = { -1, -1, -1, -1, -1, -1, -1, -1 };

typedef struct {
    uint64_t key, hash;                    /* state key + content hash; 0,0 = empty */
    VkImage img; VkDeviceMemory mem; VkImageView view; VkSampler smp;
    VkDescriptorSet set;
    int w, h;
    int pending;                           /* referenced by not-yet-submitted batches */
    int updates;
    uint64_t lru;
} TexEnt;

typedef struct { PipeKey key; VkPipeline pipe; int used; } PipeEnt;

/* shared depth buffer, keyed by guest zbuf placement */
typedef struct {
    int used;
    uint32_t zba, zstride;                 /* key: zbp & 0x1FFFFF, stride */
    VkImage img; VkDeviceMemory mem; VkImageView view;
    VkImageLayout layout;
} DepthEnt;

/* persistent GE render target */
typedef struct {
    int used;
    uint32_t fba, stride, fmt;             /* key: framebuffer addr (masked), stride px, psm */
    VkImage img; VkDeviceMemory mem; VkImageView view;
    VkImageLayout layout;
    VkDescriptorSet set_n, set_l;          /* sampled (nearest / linear) for RTT + blit src */
    DepthEnt *dep;
    VkFramebuffer fb;                      /* for (this color, this->dep) */
    int gpu_valid;                         /* GPU contents are the truth (newer than VRAM) */
    uint64_t lru;
    uint64_t render_gen;                   /* bumped per submit that rendered into this */
    uint64_t clean_gen;                    /* render_gen when guest VRAM last matched */
    uint32_t used_h;                       /* rows rendered since the last VRAM seed (0 = none) */
    int superseded;                        /* a newer target at the same address rendered since */
} Target;

/* Bytes of guest VRAM a target has actually rendered: only these rows can differ from VRAM.
 * (Using the full 272 rows made small effect buffers overlap textures stored right after them:
 * those draws took the readback path every frame.) */
static uint32_t tgt_len(const void *tp) {
    const Target *t = (const Target *)tp;
    return t->stride * t->used_h * (t->fmt == 3 ? 4u : 2u);
}
/* A target whose GPU contents are the current truth for its address range. */
static int tgt_live(const void *tp) {
    const Target *t = (const Target *)tp;
    return t->used && t->gpu_valid && !t->superseded;
}

/* ---- backend state -------------------------------------------------------------------- */
static int s_ready = 0;
static GeState  *s_ge;
static uint16_t *s_zbuf;

static VkPhysicalDevice s_pdev;
static VkDevice   s_dev;
static VkQueue    s_queue;
static VkCommandPool s_pool;
static VkCommandBuffer s_cmd;


static VkRenderPass s_rp;

static VkBuffer s_vbuf, s_xfer;            /* vertices; pixel transfer staging (1MB) */
static VkDeviceMemory s_vbuf_m, s_xfer_m;
static GpuVert *s_vmap;
/* Host copy of each vertex's y (same ring index as s_vmap): submit_pending scans it for the rows a
 * batch touched. Reading s_vmap itself is a read of write-combined GPU-mapped memory -- very slow,
 * and it was most of the GE time in sprite-heavy scenes. */
static float s_vy[MAX_VERTS];
static void    *s_xfer_map;

static VkDescriptorSetLayout s_dlayout;
static VkDescriptorPool s_dpool_tex, s_dpool_fix;
static VkPipelineLayout s_playout;
static VkShaderModule s_vs, s_fs;

static TexEnt  s_tex[MAX_TEX];
static int     s_tex_n = 0;
static VkImage s_white; static VkDeviceMemory s_white_mem;
static VkImageView s_white_view; static VkSampler s_white_smp;
static VkDescriptorSet s_white_set;

/* snapshot copy of a target for self-sampling (feedback) draws */
static VkImage s_snapimg; static VkDeviceMemory s_snapimg_mem;
static VkImageView s_snap_view; static VkImageLayout s_snap_layout;
static VkSampler s_smp_n, s_smp_l;         /* shared nearest/linear samplers (clamp) */
static VkDescriptorSet s_snap_n, s_snap_l;
static Target *s_snap_src = NULL;          /* what the snapshot currently holds */
static uint32_t s_snap_w, s_snap_h;        /* the part of it copied (image pixels from 0,0) */
/* Image pixels of `t` a feedback read needs: its row width, and the rows down to the last one
 * the texture touches (+1 for the bilinear neighbour). The glow buffer is 128x64 of a target
 * the size of the screen: copying all of it moved 1920x1088 pixels at 4x for 512x256 used. */
static void snap_extent(const Target *t, uint32_t pix, uint32_t rowpx, uint32_t h, uint32_t *w_out, uint32_t *h_out) {
    uint64_t w = (uint64_t)t->stride * (uint64_t)s_sc;
    const uint64_t last = (uint64_t)pix + (uint64_t)(h ? h : 1) * (rowpx ? rowpx : t->stride);
    uint64_t r = ((last + t->stride - 1) / (t->stride ? t->stride : 1) + 1) * (uint64_t)s_sc;
    if (!t->stride || w > SW || w == 0) w = SW;
    if (r > SH || r == 0) r = SH;
    *w_out = (uint32_t)w; *h_out = (uint32_t)r;
}

/* Palettes for "depal" draws (a render target sampled as a CLUT16/CLUT32 texture): each
 * row of this image holds one decoded palette (entry i at x = i), bound as set 1. Rows are
 * handed out in a ring so pending batches keep the palette they were built with. */
#define CLUT_W    1024
#define CLUT_ROWS 64
static VkImage s_clutimg; static VkDeviceMemory s_clutimg_mem;
static VkImageView s_clut_view; static VkImageLayout s_clut_layout;
static VkDescriptorSet s_clut_set;
static int s_clut_row = -1;                /* row holding the palette below */
static uint64_t s_clut_row_hash = 0;
static unsigned long s_cnt_depal = 0;
/* Readbacks drain the GPU, so the stats line lists which call sites (source lines) caused them
 * in each 5 s window. */
#define RB_SITES 16
static struct { int line; unsigned long n; } s_rb_site[RB_SITES];
static uint64_t s_snap_srcgen = 0;

static PipeEnt s_pipes[MAX_PIPES];
static int s_pipe_n = 0;

static Target   s_tgts[MAX_TGT];
static DepthEnt s_deps[MAX_DEP];
static Target  *s_cur = NULL;              /* target of the pending batches */
static uint64_t s_lru = 1;

static Batch    s_batch[MAX_BATCH];
static uint32_t s_nbatch = 0, s_nverts = 0;

/* ---- frame interpolation: per-frame recording ----------------------------------------------
 * With interpolation on, every 3D GE draw gets an entry (its model->clip matrix, camera matrix,
 * viewport and a match key) and every GPU submission of the frame is logged (target + batches).
 * At the frame's end the log is replayed into shadow images with each draw's vertices moved
 * halfway to where the previous frame had them (see fi_replay). */
#define FI_MAX_DRAWS 8192
#define FI_MAX_OPS   2048
#define FI_MAX_BATCH 32768
#define FI_HASH      16384                 /* power of two, > 2 * FI_MAX_DRAWS */
typedef struct { float m[16], pv[16], vp[6], off[2]; uint32_t key[5], occ; int has_prev; } FiDraw;
typedef struct { uint32_t k[6]; int idx; } FiSlot;       /* (key, occurrence) -> draw */
typedef struct { uint32_t k[5]; uint32_t n; } FiOcc;     /* key -> occurrences so far */
typedef struct {
    FiDraw d[FI_MAX_DRAWS]; int nd;
    FiSlot h[FI_HASH];
    FiOcc  o[FI_HASH];
} FiFrame;
enum { FI_OP_RENDER, FI_OP_SNAP, FI_OP_GLOWRES };
typedef struct { int type, tgt; uint32_t b0, nb; } FiOp;   /* FI_OP_SNAP/GLOWRES: b0 x nb = extent */

static int      s_fi_on = 0;               /* interpolation enabled (graphics.cfg / SR_INTERP) */
static int      s_fi_mem = 0;              /* recording buffers allocated */
void gegpu_interp_set(int on);
static FiFrame *s_fi[2];                   /* [s_fi_cur] = frame being recorded, other = previous */
static int      s_fi_cur = 0;
static int      s_fi_ok = 0;               /* the frame being recorded can be replayed */
static int      s_fi_prev_ok = 0;          /* the previous frame's draw table is usable */
static int32_t  s_fi_draw = -1;            /* draw id for batches appended now */
static FiOp     s_fi_ops[FI_MAX_OPS];  static int s_fi_nops = 0;
static PushPC   s_fi_oppc[FI_MAX_OPS];     /* FI_OP_GLOWRES: the resolve's palette state */
static Batch   *s_fi_b;                    /* FI_MAX_BATCH batches logged this frame */
static uint32_t s_fi_nb = 0;
static unsigned long s_cnt_interp = 0, s_cnt_interp_skip = 0;
static unsigned long s_fi_stat[2][3];      /* [skinned][matched, camera only, as is] draws replayed */
static void fi_invalidate(void) { s_fi_ok = 0; }
static int  s_draw_has_prev = 0;           /* current draw: vertices carry previous positions */
static int  fi_seed(int ti);               /* copy a target into its shadow before first use */
static int  s_fi_seeded[MAX_TGT];                /* per target slot: shadow seeded this frame */

static int s_log = 0;
static unsigned long s_cnt_submit = 0, s_cnt_tri = 0, s_cnt_spr = 0, s_cnt_line = 0;
static unsigned long s_cnt_present_gpu = 0, s_cnt_present_cpu = 0, s_cnt_rtt = 0;
static unsigned long s_cnt_readback = 0, s_cnt_upload = 0, s_cnt_dirty = 0;
static unsigned long s_cnt_snap = 0, s_cnt_texup = 0, s_cnt_xferblit = 0;

static uint32_t s_texscratch[512 * 512];
static uint32_t s_pxscratch[FB_W * FB_H];

#define VKC(expr) do { VkResult vr_ = (expr); if (vr_ != VK_SUCCESS) { \
    fprintf(stderr, "gegpu: %s failed: %d\n", #expr, (int)vr_); return 0; } } while (0)

/* ---- small helpers -------------------------------------------------------------------- */

static uint32_t find_mem(uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(s_pdev, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want)
            return i;
    return UINT32_MAX;
}

static int make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer *buf,
                       VkDeviceMemory *mem, void **map) {
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.size = size; bci.usage = usage;
    VKC(vkCreateBuffer(s_dev, &bci, NULL, buf));
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(s_dev, *buf, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = find_mem(mr.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VKC(vkAllocateMemory(s_dev, &mai, NULL, mem));
    VKC(vkBindBufferMemory(s_dev, *buf, *mem, 0));
    if (map) VKC(vkMapMemory(s_dev, *mem, 0, VK_WHOLE_SIZE, 0, map));
    return 1;
}

static int make_image(uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage,
                      VkImage *img, VkDeviceMemory *mem) {
    VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ici.imageType = VK_IMAGE_TYPE_2D; ici.format = fmt;
    ici.extent.width = w; ici.extent.height = h; ici.extent.depth = 1;
    ici.mipLevels = 1; ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT; ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage; ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VKC(vkCreateImage(s_dev, &ici, NULL, img));
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(s_dev, *img, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = find_mem(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VKC(vkAllocateMemory(s_dev, &mai, NULL, mem));
    VKC(vkBindImageMemory(s_dev, *img, *mem, 0));
    return 1;
}

static int make_view(VkImage img, VkFormat fmt, VkImageAspectFlags aspect, VkImageView *view) {
    VkImageViewCreateInfo vci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vci.image = img; vci.viewType = VK_IMAGE_VIEW_TYPE_2D; vci.format = fmt;
    vci.subresourceRange.aspectMask = aspect;
    vci.subresourceRange.levelCount = 1; vci.subresourceRange.layerCount = 1;
    VKC(vkCreateImageView(s_dev, &vci, NULL, view));
    return 1;
}

/* Transition an image whose layout we track to `want` (full barrier; correctness over
 * fine-grained sync — these happen a handful of times per frame). */
static void to_layout(VkCommandBuffer cmd, VkImage img, VkImageAspectFlags aspect,
                      VkImageLayout *cur, VkImageLayout want) {
    if (*cur == want) return;
    VkImageMemoryBarrier mb = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    mb.oldLayout = *cur; mb.newLayout = want;
    mb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    mb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    mb.image = img;
    mb.subresourceRange.aspectMask = aspect;
    mb.subresourceRange.levelCount = 1;
    mb.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 0, NULL, 0, NULL, 1, &mb);
    *cur = want;
}

/* Before every render pass: everything written so far (the previous passes' depth and color,
 * copies, uploads) is visible to it. Layout changes carry their own barrier, but the depth
 * buffer never changes layout between passes and a finished target is sampled in the same
 * layout it was left in, so without this nothing orders those. NVIDIA got away with it; on AMD
 * passes overlap and read stale depth / color in tiles (issue #9: flickering black squares). */
static void pass_barrier(VkCommandBuffer cmd) {
    VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 1, &mb, 0, NULL, 0, NULL);
}

/* Host time spent in a few hot paths, reported with the 5 s stats line (microseconds). */
static uint64_t s_t_wait, s_t_texdec, s_t_readback, s_t_upload;
static unsigned long s_n_wait;
static uint64_t now_us(void) {
    struct timespec ts; timespec_get(&ts, TIME_UTC);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)(ts.tv_nsec / 1000);
}

/* Command buffers. Work is submitted without waiting: the single queue executes submissions
 * in order and every layout change is an ALL_COMMANDS barrier, so GPU-side dependencies hold
 * across submissions. The CPU only waits when it needs results (readback, gpu_idle) or before
 * reusing a command buffer, staging range or vertex range the GPU may still be reading. (Each
 * draw flush used to wait for the GPU: ~8 round trips per frame, over a quarter of the frame
 * time at 4x resolution, which dropped frames and starved the audio in fights.) */
#define CMD_RING 32
static VkCommandBuffer s_cmds[CMD_RING];
static VkFence  s_fences[CMD_RING];
static int      s_inflight[CMD_RING];
static int      s_ci = 0;

/* SR_GPUTIME=1: GPU time per kind of work (timestamps around every command buffer), printed with
 * the 5 s stats. Kinds: game passes, interpolation seed backup/restore, replays, HFR output
 * copies, everything else (palette passes, copies, uploads). */
enum { GT_PASS, GT_SEEDS, GT_REPLAY, GT_OUT, GT_OTHER, GT_N };
static int s_gt_on = -1, s_gt_cat = GT_OTHER, s_gt_slot[CMD_RING];
static VkQueryPool s_gt_pool;
static double s_gt_ns[GT_N], s_gt_tick_ns = 1.0;
static unsigned long s_gt_cnt[GT_N];
static void gt_collect(int ci) {             /* the slot's previous command buffer has finished */
    if (s_gt_slot[ci] < 0) return;
    uint64_t r[4];
    if (vkGetQueryPoolResults(s_dev, s_gt_pool, (uint32_t)ci * 2, 2, sizeof r, r, 2 * sizeof(uint64_t),
                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) >= 0
        && r[1] && r[3] && r[2] >= r[0]) {
        s_gt_ns[s_gt_slot[ci]] += (double)(r[2] - r[0]) * s_gt_tick_ns;
        s_gt_cnt[s_gt_slot[ci]]++;
    }
    s_gt_slot[ci] = -1;
}
static void gt_init(void) {
    const char *e = getenv("SR_GPUTIME");
    s_gt_on = e && e[0] == '1';
    for (int i = 0; i < CMD_RING; i++) s_gt_slot[i] = -1;
    if (!s_gt_on) return;
    VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(s_pdev, &pp);
    s_gt_tick_ns = pp.limits.timestampPeriod;
    VkQueryPoolCreateInfo qi = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
    qi.queryType = VK_QUERY_TYPE_TIMESTAMP; qi.queryCount = CMD_RING * 2;
    if (vkCreateQueryPool(s_dev, &qi, NULL, &s_gt_pool) != VK_SUCCESS) s_gt_on = 0;
    else fprintf(stderr, "gegpu: GPU timestamps on (%.2f ns/tick)\n", s_gt_tick_ns);
}

static int cmd_begin(void) {
    s_cmd = s_cmds[s_ci];
    if (s_inflight[s_ci]) {
        const uint64_t t0 = now_us();
        VKC(vkWaitForFences(s_dev, 1, &s_fences[s_ci], VK_TRUE, UINT64_MAX));
        VKC(vkResetFences(s_dev, 1, &s_fences[s_ci]));
        s_inflight[s_ci] = 0;
        s_t_wait += now_us() - t0; s_n_wait++;
    }
    if (s_gt_on > 0) gt_collect(s_ci);
    vkResetCommandBuffer(s_cmd, 0);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VKC(vkBeginCommandBuffer(s_cmd, &bi));
    if (s_gt_on > 0) {
        vkCmdResetQueryPool(s_cmd, s_gt_pool, (uint32_t)s_ci * 2, 2);
        vkCmdWriteTimestamp(s_cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, s_gt_pool, (uint32_t)s_ci * 2);
    }
    return 1;
}

/* Submit the command buffer begun by cmd_begin without waiting for it. */
static int cmd_submit(void) {
    if (s_gt_on > 0) {
        vkCmdWriteTimestamp(s_cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s_gt_pool, (uint32_t)s_ci * 2 + 1);
        s_gt_slot[s_ci] = s_gt_cat;
    }
    s_gt_cat = GT_OTHER;
    VKC(vkEndCommandBuffer(s_cmd));
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1; si.pCommandBuffers = &s_cmd;
    sdl3vk_qlock();                        /* the presenter thread shares the queue */
    const VkResult qr = vkQueueSubmit(s_queue, 1, &si, s_fences[s_ci]);
    sdl3vk_qunlock();
    VKC(qr);
    s_inflight[s_ci] = 1;
    s_ci = (s_ci + 1) % CMD_RING;
    return 1;
}

/* Wait until the GPU has finished everything submitted so far. */
static void gpu_idle(void) {
    const uint64_t t0 = now_us();
    sdl3vk_qlock(); vkQueueWaitIdle(s_queue); sdl3vk_qunlock();
    s_t_wait += now_us() - t0; s_n_wait++;
}

/* Submit and wait: only where the CPU reads the results (readback into guest VRAM). */
static int cmd_submit_wait(void) {
    if (!cmd_submit()) return 0;
    gpu_idle();
    return 1;
}

/* Upload staging: a ring in one host-visible buffer. Every range is consumed by the submission
 * recorded right after it is filled; when the ring wraps, the GPU is drained first so no pending
 * copy still reads the range being overwritten. */
#define UP_SIZE (32u << 20)
static VkBuffer s_up; static VkDeviceMemory s_up_m; static uint8_t *s_up_map;
static uint32_t s_up_off = 0;
static uint32_t up_alloc(uint32_t n) {
    n = (n + 255u) & ~255u;
    if (s_up_off + n > UP_SIZE) { gpu_idle(); s_up_off = 0; }
    const uint32_t o = s_up_off;
    s_up_off += n;
    return o;
}

/* ---- guest framebuffer <-> RGBA8 (must match ge.c unpack_color / pack_fb exactly) ----- */

static uint32_t fb_unpack(uint32_t raw, uint32_t fmt) {
    uint32_t r, g, b, a;
    switch (fmt & 3) {
        case 0: r=(raw&0x1F)*255/31; g=((raw>>5)&0x3F)*255/63; b=((raw>>11)&0x1F)*255/31; a=255; break;
        case 1: r=(raw&0x1F)*255/31; g=((raw>>5)&0x1F)*255/31; b=((raw>>10)&0x1F)*255/31; a=(raw&0x8000)?255:0; break;
        case 2: r=(raw&0xF)*17; g=((raw>>4)&0xF)*17; b=((raw>>8)&0xF)*17; a=((raw>>12)&0xF)*17; break;
        default: return raw;
    }
    return r | (g << 8) | (b << 16) | (a << 24);
}

static uint32_t fb_pack(uint32_t px, uint32_t fmt) {
    uint32_t r = px & 0xFF, g = (px >> 8) & 0xFF, b = (px >> 16) & 0xFF, a = px >> 24;
    switch (fmt & 3) {
        case 0: return ((r>>3)&0x1F) | (((g>>2)&0x3F)<<5) | (((b>>3)&0x1F)<<11);
        case 1: return ((r>>3)&0x1F) | (((g>>3)&0x1F)<<5) | (((b>>3)&0x1F)<<10) | (a>=128?0x8000u:0);
        case 2: return ((r>>4)&0xF) | (((g>>4)&0xF)<<4) | (((b>>4)&0xF)<<8) | (((a>>4)&0xF)<<12);
        default: return px;
    }
}

/* ---- pipelines ------------------------------------------------------------------------ */

/* Pipelines compiled in earlier sessions (pipelines.bin in the data directory): a variant seen
 * before is ready at once instead of compiling on first use (a hitch the first time an effect
 * shows up). Data from another GPU/driver is dropped (header check). Saved by stats_tick when
 * new pipelines appeared (temp file + rename) and at shutdown. */
static VkPipelineCache s_pcache = VK_NULL_HANDLE;
static int s_pcache_dirty = 0;
static void pcache_load(void) {
    void *buf = NULL; size_t n = 0;
    FILE *f = fopen("pipelines.bin", "rb");
    if (f) {
        fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
        if (sz > 32 && sz < (64L << 20) && (buf = malloc((size_t)sz)) != NULL && fread(buf, 1, (size_t)sz, f) == (size_t)sz) n = (size_t)sz;
        fclose(f);
    }
    if (n) {
        VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(s_pdev, &pp);
        const uint32_t *h = (const uint32_t *)buf;
        if (h[1] != VK_PIPELINE_CACHE_HEADER_VERSION_ONE || h[2] != pp.vendorID || h[3] != pp.deviceID ||
            memcmp(&h[4], pp.pipelineCacheUUID, VK_UUID_SIZE)) n = 0;
    }
    VkPipelineCacheCreateInfo ci = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
    ci.initialDataSize = n; ci.pInitialData = n ? buf : NULL;
    if (vkCreatePipelineCache(s_dev, &ci, NULL, &s_pcache) != VK_SUCCESS) {
        ci.initialDataSize = 0; ci.pInitialData = NULL; n = 0;
        if (vkCreatePipelineCache(s_dev, &ci, NULL, &s_pcache) != VK_SUCCESS) s_pcache = VK_NULL_HANDLE;
    }
    fprintf(stderr, "gegpu: pipeline cache %s (%zu bytes)\n", n ? "loaded" : "empty", n);
    free(buf);
}
static void pcache_save(void) {
    if (!s_pcache || !s_pcache_dirty) return;
    s_pcache_dirty = 0;
    size_t n = 0;
    if (vkGetPipelineCacheData(s_dev, s_pcache, &n, NULL) != VK_SUCCESS || !n) return;
    void *buf = malloc(n);
    if (!buf) return;
    if (vkGetPipelineCacheData(s_dev, s_pcache, &n, buf) == VK_SUCCESS) {
        FILE *f = fopen("pipelines.bin.tmp", "wb");
        if (f) {
            const int ok = fwrite(buf, 1, n, f) == n;
            if (fclose(f) == 0 && ok) { remove("pipelines.bin"); rename("pipelines.bin.tmp", "pipelines.bin"); }
        }
    }
    free(buf);
}

static VkPipeline pipe_create(const PipeKey *k) {
    VkPipelineShaderStageCreateInfo st[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
    };
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;   st[0].module = s_vs; st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = s_fs; st[1].pName = "main";
    const int32_t spec_v[2] = { k->spec, k->tfunc == 0xFF ? -1 : k->tfunc };
    const VkSpecializationMapEntry sme[2] = { { 0, 0, sizeof(int32_t) }, { 1, sizeof(int32_t), sizeof(int32_t) } };
    const VkSpecializationInfo spi = { 2, sme, sizeof(spec_v), spec_v };
    st[1].pSpecializationInfo = &spi;

    VkVertexInputBindingDescription bind[2] = { { 0, sizeof(GpuVert), VK_VERTEX_INPUT_RATE_VERTEX },
                                                { 1, sizeof(PushVS), VK_VERTEX_INPUT_RATE_INSTANCE } };
    VkVertexInputAttributeDescription at[11] = {
        { 0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0 },
        { 1, 0, VK_FORMAT_R32G32_SFLOAT,       16 },
        { 2, 0, VK_FORMAT_R32_SFLOAT,          24 },
        { 3, 0, VK_FORMAT_R8G8B8A8_UNORM,      28 },
        { 4, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 32 },
        { 5, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0 },  { 6, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 16 },
        { 7, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 32 }, { 8, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 48 },
        { 9, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 64 }, { 10, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 80 },
    };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    vi.vertexBindingDescriptionCount = 2;    vi.pVertexBindingDescriptions = bind;
    vi.vertexAttributeDescriptionCount = 11; vi.pVertexAttributeDescriptions = at;

    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vp.viewportCount = 1; vp.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = k->cull;
    /* raster_tri keeps POSITIVE cross product in y-down screen coords; Vulkan's signed
     * area has the opposite sign convention, so those triangles are Vulkan-"clockwise". */
    rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rs.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    ds.depthTestEnable = k->ztest;
    ds.depthWriteEnable = k->zwrite;
    ds.depthCompareOp = (VkCompareOp)k->zfunc;

    VkPipelineColorBlendAttachmentState ba = {0};
    ba.blendEnable = k->blend_on;
    ba.srcColorBlendFactor = (VkBlendFactor)k->srcf;
    ba.dstColorBlendFactor = (VkBlendFactor)k->dstf;
    ba.colorBlendOp = (VkBlendOp)k->eq;
    /* PSP: dst alpha = clamp(sa + da); stencil writes: arepl 1 = the shader's alpha is the
     * stencil value (blending off), 2 = a stencil value of 0 on a blended draw (the colour blend
     * still needs the fragment's alpha, so the alpha result is forced to 0 by the factors) */
    ba.srcAlphaBlendFactor = k->arepl == 2 ? VK_BLEND_FACTOR_ZERO : VK_BLEND_FACTOR_ONE;
    ba.dstAlphaBlendFactor = k->arepl ? VK_BLEND_FACTOR_ZERO : VK_BLEND_FACTOR_ONE;
    ba.alphaBlendOp = VK_BLEND_OP_ADD;
    ba.colorWriteMask = k->cmask;
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    cb.attachmentCount = 1; cb.pAttachments = &ba;

    VkDynamicState dyn[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                             VK_DYNAMIC_STATE_BLEND_CONSTANTS };
    VkPipelineDynamicStateCreateInfo dn = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dn.dynamicStateCount = 3; dn.pDynamicStates = dyn;

    VkGraphicsPipelineCreateInfo pci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    pci.stageCount = 2; pci.pStages = st;
    pci.pVertexInputState = &vi; pci.pInputAssemblyState = &ia;
    pci.pViewportState = &vp; pci.pRasterizationState = &rs;
    pci.pMultisampleState = &ms; pci.pDepthStencilState = &ds;
    pci.pColorBlendState = &cb; pci.pDynamicState = &dn;
    pci.layout = s_playout; pci.renderPass = s_rp;

    VkPipeline p = VK_NULL_HANDLE;
    const uint64_t t0 = now_us();
    VkResult r = vkCreateGraphicsPipelines(s_dev, s_pcache, 1, &pci, NULL, &p);
    if (r != VK_SUCCESS) fprintf(stderr, "gegpu: pipeline create failed: %d\n", (int)r);
    else {
        s_pcache_dirty = 1;
        static int nlog = 0;   /* how long a variant took (cache hit: well under 1 ms) */
        if (nlog++ < 60) fprintf(stderr, "gegpu: pipeline %d spec %x tf %d: %.1f ms\n", s_pipe_n, k->spec, k->tfunc, (now_us() - t0) / 1000.0);
    }
    return p;
}

static VkPipeline pipe_get(const PipeKey *k) {
    for (int i = 0; i < s_pipe_n; i++)
        if (!memcmp(&s_pipes[i].key, k, sizeof(*k))) return s_pipes[i].pipe;
    if (s_pipe_n >= MAX_PIPES) return VK_NULL_HANDLE;
    VkPipeline p = pipe_create(k);
    if (!p) return VK_NULL_HANDLE;
    s_pipes[s_pipe_n].key = *k; s_pipes[s_pipe_n].pipe = p; s_pipe_n++;
    return p;
}

/* ---- descriptors ------------------------------------------------------------------------ */

static VkDescriptorSet make_descriptor(VkImageView view, VkSampler smp, VkDescriptorPool pool) {
    VkDescriptorSetAllocateInfo dai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    dai.descriptorPool = pool; dai.descriptorSetCount = 1; dai.pSetLayouts = &s_dlayout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(s_dev, &dai, &set) != VK_SUCCESS) return VK_NULL_HANDLE;
    VkDescriptorImageInfo dii = { smp, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet wr = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
    wr.dstSet = set; wr.descriptorCount = 1;
    wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    wr.pImageInfo = &dii;
    vkUpdateDescriptorSets(s_dev, 1, &wr, 0, NULL);
    return set;
}

/* ---- batch submission (GPU only, no VRAM I/O) ------------------------------------------- */

static uint32_t s_flushgen = 1;            /* bumped per submit: invalidates state template */

static void batches_reset(void) {
    s_nbatch = 0;            /* s_nverts keeps growing: the vertex buffer is a ring (ensure_room) */
    s_gr_inuse = 0;
    s_flushgen++;
    for (int i = 0; i < s_tex_n; i++) s_tex[i].pending = 0;
}

static VkRenderPass s_rp_v[8];         /* bit 1: color not loaded, 2: depth not loaded, 4: depth not stored (pass_rp) */
static unsigned long s_cnt_noload[3];
static int s_full_area = -1;          /* SR_FULLAREA=1: whole-target render area (A/B) */
/* The part of the target a pass's draws can touch (the union of their scissors). A tiled GPU
 * (Adreno, Mali) loads and stores only the render area: a pass drawing into a small effect
 * buffer, or a strip of the screen, no longer moves the whole target through memory -- at 4x a
 * full target is 1920x1088 color + depth for every pass, the main cost there. */
static VkRect2D batches_area(const Batch *b, uint32_t n) {
    int32_t x0 = INT32_MAX, y0 = INT32_MAX, x1 = 0, y1 = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (b[i].sw <= 0 || b[i].sh <= 0) continue;
        if (b[i].sx < x0) x0 = b[i].sx;
        if (b[i].sy < y0) y0 = b[i].sy;
        if (b[i].sx + b[i].sw > x1) x1 = b[i].sx + b[i].sw;
        if (b[i].sy + b[i].sh > y1) y1 = b[i].sy + b[i].sh;
    }
    VkRect2D r = { { 0, 0 }, { SW, SH } };
    if (x0 >= x1 || y0 >= y1) return r;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    int64_t X0 = (int64_t)x0 * s_sc, Y0 = (int64_t)y0 * s_sc, X1 = (int64_t)x1 * s_sc, Y1 = (int64_t)y1 * s_sc;
    if (X1 > SW) X1 = SW;
    if (Y1 > SH) Y1 = SH;
    if (X0 >= X1 || Y0 >= Y1) return r;
    r.offset.x = (int32_t)X0; r.offset.y = (int32_t)Y0;
    r.extent.width = (uint32_t)(X1 - X0); r.extent.height = (uint32_t)(Y1 - Y0);
    return r;
}

/* Load/store ops for a pass. When the pass starts with clears (GE clear mode sprites, often a
 * screen cleared in strips) that together cover the whole render area and write all of
 * color+alpha (or depth), the old content is never seen: the tiled GPU need not read it from
 * memory first. `keep_depth` 0 (only known for replays, where the whole frame is recorded): no
 * later pass reads this depth, so it need not be written back either. Load/store ops don't
 * affect render pass compatibility: the same pipelines and framebuffers work with all of them. */
static uint8_t s_cov[FB_H][512];
/* What a draw writes no matter what was there before: bit 1 all of color+alpha, bit 2 depth.
 * 0 when its result depends on the old content (blending, a depth or alpha test that can fail,
 * the minz/maxz discard, alpha kept by the mask). GE clear mode, or an ordinary opaque draw:
 * this game clears the screen with plain untextured sprites (stencil REPLACE writes alpha). */
static int batch_overwrites(const Batch *d) {
    const uint32_t fl = (uint32_t)d->pc.cfg[0] >> 8;
    if (!(fl & F_CLEAR)) {
        if (d->key.blend_on || (d->pc.cfg[1] & 7) != 1 || (fl & F_PERSP)) return 0;
        if (d->key.ztest && d->key.zfunc != VK_COMPARE_OP_ALWAYS) return 0;
    }
    return (d->key.cmask == 0xF ? 1 : 0) | (d->key.zwrite ? 2 : 0);
}
static VkRenderPass pass_rp(const Batch *b, uint32_t n, VkRect2D a, int keep_depth) {
    if (!n || s_full_area || !s_rp_v[7]) return s_rp;
    const Batch *c = &b[0];
    {   /* SR_CTRL "drawlog": how the first draw of each pass of that frame looks */
        extern volatile int g_drawlog_on;
        if (g_drawlog_on)
            fprintf(stderr, "PASSDBG n %u area %d,%d %ux%u | b0 flags %x count %u cmask %x zw %d zt %d zf %d at %x blend %d ow %d sc %d,%d %dx%d\n",
                    n, a.offset.x, a.offset.y, a.extent.width, a.extent.height, (unsigned)c->pc.cfg[0] >> 8, c->count,
                    c->key.cmask, c->key.zwrite, c->key.ztest, c->key.zfunc, (unsigned)c->pc.cfg[1], c->key.blend_on,
                    batch_overwrites(c), c->sx, c->sy, c->sw, c->sh);
    }
    int v = keep_depth ? 0 : 4;
    const int ow = batch_overwrites(c);
    if (ow) {
        /* PSP pixels the leading clears cover (each sprite: 6 vertices forming a rectangle) */
        const int ax0 = a.offset.x / s_sc, ay0 = a.offset.y / s_sc;
        const int ax1 = (a.offset.x + (int)a.extent.width + s_sc - 1) / s_sc;
        const int ay1 = (a.offset.y + (int)a.extent.height + s_sc - 1) / s_sc;
        if (ax1 <= 512 && ay1 <= FB_H) {
            for (int y = ay0; y < ay1; y++) memset(&s_cov[y][ax0], 0, (size_t)(ax1 - ax0));
            extern volatile int g_drawlog_on;
            for (uint32_t i = 0; i < n; i++) {
                const Batch *d = &b[i];
                if (batch_overwrites(d) != ow || d->count % 6) {
                    if (g_drawlog_on)
                        fprintf(stderr, "PASSCOV stop at b%u: ow %d/%d flags %x cmask %x zw %d count %u\n", i,
                                batch_overwrites(d), ow, (unsigned)d->pc.cfg[0] >> 8, d->key.cmask, d->key.zwrite, d->count);
                    break;
                }
                if (g_drawlog_on) {
                    float bx0 = 1e9f, by0 = 1e9f, bx1 = -1e9f, by1 = -1e9f;
                    for (uint32_t k = d->first; k < d->first + d->count; k++) {
                        const GpuVert *w = &s_vmap[k];
                        if (w->x < bx0) bx0 = w->x;
                        if (w->x > bx1) bx1 = w->x;
                        if (w->y < by0) by0 = w->y;
                        if (w->y > by1) by1 = w->y;
                    }
                    fprintf(stderr, "PASSCOV b%u: %u sprites verts %.2f,%.2f..%.2f,%.2f sc %d,%d %dx%d\n", i, d->count / 6,
                            bx0, by0, bx1, by1, d->sx, d->sy, d->sw, d->sh);
                }
                for (uint32_t g = 0; g < d->count; g += 6) {
                    const GpuVert *q = &s_vmap[d->first + g];
                    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f, ar = 0.0f;
                    for (int t = 0; t < 2; t++) {
                        const GpuVert *w = q + t * 3;
                        ar += fabsf((w[1].x - w[0].x) * (w[2].y - w[0].y) - (w[2].x - w[0].x) * (w[1].y - w[0].y)) * 0.5f;
                        for (int k = 0; k < 3; k++) {
                            if (w[k].x < x0) x0 = w[k].x;
                            if (w[k].x > x1) x1 = w[k].x;
                            if (w[k].y < y0) y0 = w[k].y;
                            if (w[k].y > y1) y1 = w[k].y;
                        }
                    }
                    const float bb = (x1 - x0) * (y1 - y0);
                    if (bb <= 0.0f || fabsf(ar - bb) > bb * 0.002f) {   /* not a solid rectangle */
                        if (g_drawlog_on)
                            fprintf(stderr, "PASSCOV b%u sprite %u not a rectangle: area %.2f bbox %.2f\n", i, g / 6, ar, bb);
                        continue;
                    }
                    int cx0 = (int)ceilf(x0 > (float)d->sx ? x0 : (float)d->sx);
                    int cy0 = (int)ceilf(y0 > (float)d->sy ? y0 : (float)d->sy);
                    int cx1 = (int)floorf(x1 < (float)(d->sx + d->sw) ? x1 : (float)(d->sx + d->sw));
                    int cy1 = (int)floorf(y1 < (float)(d->sy + d->sh) ? y1 : (float)(d->sy + d->sh));
                    if (cx0 < ax0) cx0 = ax0;
                    if (cy0 < ay0) cy0 = ay0;
                    if (cx1 > ax1) cx1 = ax1;
                    if (cy1 > ay1) cy1 = ay1;
                    for (int y = cy0; y < cy1; y++) if (cx1 > cx0) memset(&s_cov[y][cx0], 1, (size_t)(cx1 - cx0));
                }
            }
            int full = 1;
            for (int y = ay0; y < ay1 && full; y++)
                for (int x = ax0; x < ax1; x++) if (!s_cov[y][x]) {
                    full = 0;
                    if (g_drawlog_on) {
                        int nmiss = 0;   /* how much is uncovered, to tell a seam from a missing strip */
                        for (int yy = ay0; yy < ay1; yy++)
                            for (int xx = ax0; xx < ax1; xx++) nmiss += !s_cov[yy][xx];
                        fprintf(stderr, "PASSCOV area %d,%d..%d,%d first hole %d,%d, %d px uncovered\n",
                                ax0, ay0, ax1, ay1, x, y, nmiss);
                    }
                    break;
                }
            if (full) {
                if (ow & 1) { v |= 1; s_cnt_noload[0]++; }
                if (ow & 2) { v |= 2; s_cnt_noload[1]++; }
            }
        }
    }
    if (v & 4) s_cnt_noload[2]++;
    return s_rp_v[v];
}

/* Render all pending batches into s_cur. Leaves the color image SHADER_READ_ONLY. */
static int submit_pending(void) {
    if (!s_nbatch || !s_cur) { if (s_nbatch == 0) batches_reset(); return 1; }
    Target *t = s_cur;
    s_gt_cat = GT_PASS;
    if (!cmd_begin()) { batches_reset(); return 0; }
    /* interpolation: before this frame first draws into the target, keep its image as it was
     * (the replay must start from the same content the real frame started from: trails and
     * afterimages blend the previous frame) */
    if (s_fi_on && s_fi_ok && !fi_seed((int)(t - s_tgts))) fi_invalidate();

    to_layout(s_cmd, t->img, VK_IMAGE_ASPECT_COLOR_BIT, &t->layout,
              VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    to_layout(s_cmd, t->dep->img, VK_IMAGE_ASPECT_DEPTH_BIT, &t->dep->layout,
              VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);

    VkRenderPassBeginInfo rbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    rbi.framebuffer = t->fb;
    rbi.renderArea = s_full_area ? (VkRect2D){ { 0, 0 }, { SW, SH } } : batches_area(s_batch, s_nbatch);
    rbi.renderPass = pass_rp(s_batch, s_nbatch, rbi.renderArea, 1);
    pass_barrier(s_cmd);
    vkCmdBeginRenderPass(s_cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);

    VkViewport vp = { 0, 0, (float)SW, (float)SH, 0.0f, 1.0f };
    vkCmdSetViewport(s_cmd, 0, 1, &vp);
    VkDeviceSize zero = 0;
    vkCmdBindVertexBuffers(s_cmd, 0, 1, &s_vbuf, &zero);
    vkCmdBindVertexBuffers(s_cmd, 1, 1, &s_fivs_buf, &zero);   /* entry 0: no reprojection */

    vkCmdBindDescriptorSets(s_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_playout, 1, 1, &s_clut_set, 0, NULL);
    if (s_fi_on && s_fi_ok) {              /* log this submission for the interpolated replay */
        if (s_fi_nops < FI_MAX_OPS && s_fi_nb + s_nbatch <= FI_MAX_BATCH) {
            FiOp *op = &s_fi_ops[s_fi_nops++];
            op->type = FI_OP_RENDER; op->tgt = (int)(t - s_tgts); op->b0 = s_fi_nb; op->nb = s_nbatch;
            memcpy(&s_fi_b[s_fi_nb], s_batch, s_nbatch * sizeof(Batch));
            s_fi_nb += s_nbatch;
        } else fi_invalidate();
    }
    VkPipeline cur = VK_NULL_HANDLE;
    for (uint32_t i = 0; i < s_nbatch; i++) {
        Batch *b = &s_batch[i];
        VkPipeline p = pipe_get(&b->key);
        if (!p) continue;
        if (p != cur) { vkCmdBindPipeline(s_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p); cur = p; }
        VkRect2D sc = { { b->sx * s_sc, b->sy * s_sc }, { (uint32_t)(b->sw * s_sc), (uint32_t)(b->sh * s_sc) } };
        vkCmdSetScissor(s_cmd, 0, 1, &sc);
        vkCmdSetBlendConstants(s_cmd, b->bconst);
        vkCmdPushConstants(s_cmd, s_playout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(b->pc), &b->pc);
        vkCmdBindDescriptorSets(s_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_playout, 0, 1, &b->dset, 0, NULL);
        vkCmdDraw(s_cmd, b->count, 1, b->first, 0);
    }
    vkCmdEndRenderPass(s_cmd);
    /* render pass final layouts (see init): color -> SHADER_READ_ONLY, depth stays */
    t->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    int ok = cmd_submit();
    t->gpu_valid = 1;
    t->render_gen++;
    s_cnt_submit++;
    /* rows these draws can have touched: lowest vertex, clamped to the scissor */
    for (uint32_t i = 0; i < s_nbatch; i++) {
        const Batch *b = &s_batch[i];
        float my = 0.0f;
        for (uint32_t v = b->first; v < b->first + b->count; v++)
            if (s_vy[v] > my) my = s_vy[v];
        uint32_t bh = my >= (float)FB_H ? FB_H : (uint32_t)ceilf(my);
        const uint32_t lim = (uint32_t)(b->sy + b->sh);
        if (bh > lim) bh = lim;
        if (bh > t->used_h) t->used_h = bh;
    }
    /* the newest rendering at an address wins over other formats' targets there */
    t->superseded = 0;
    for (int i = 0; i < MAX_TGT; i++)
        if (&s_tgts[i] != t && s_tgts[i].used && s_tgts[i].fba == t->fba) s_tgts[i].superseded = 1;
    if (s_log)
        fprintf(stderr, "GEGPU submit #%lu batches=%u verts=%u tgt=0x%08x/%u fmt=%u\n",
                s_cnt_submit, s_nbatch, s_nverts, t->fba, t->stride, t->fmt);
    batches_reset();
    return ok;
}

static void stats_tick(void) {
    static unsigned long last_ms = 0;
    unsigned long now = (unsigned long)(now_us() / 1000u);   /* not clock(): CPU time off Windows */
    if (now - last_ms < 5000) return;
    last_ms = now;
    pcache_save();
    fprintf(stderr, "GEGPU stats: submits=%lu tris=%lu spr=%lu lines=%lu rtt=%lu snap=%lu "
            "present[gpu=%lu cpu=%lu] upload=%lu readback=%lu texup=%lu dirty=%lu xferblit=%lu depal=%lu interp=%lu/%lu pipes=%d texs=%d\n",
            s_cnt_submit, s_cnt_tri, s_cnt_spr, s_cnt_line, s_cnt_rtt, s_cnt_snap,
            s_cnt_present_gpu, s_cnt_present_cpu, s_cnt_upload, s_cnt_readback, s_cnt_texup,
            s_cnt_dirty, s_cnt_xferblit, s_cnt_depal, s_cnt_interp, s_cnt_interp_skip, s_pipe_n, s_tex_n);
    fprintf(stderr, "GEGPU time (5 s): gpu waits %lu = %.0f ms, tex decode %.0f ms, readback %.0f ms, upload %.0f ms\n",
            s_n_wait, s_t_wait / 1000.0, s_t_texdec / 1000.0, s_t_readback / 1000.0, s_t_upload / 1000.0);
    s_n_wait = 0; s_t_wait = s_t_texdec = s_t_readback = s_t_upload = 0;
    if (getenv("SR_GPUTIME")) {
        fprintf(stderr, "GEGPU passes (5 s): color not loaded %lu, depth not loaded %lu, depth not stored %lu\n", s_cnt_noload[0], s_cnt_noload[1], s_cnt_noload[2]);
        memset(s_cnt_noload, 0, sizeof s_cnt_noload);
    }
    if (s_gt_on > 0) {
        double tot = 0; for (int i = 0; i < GT_N; i++) tot += s_gt_ns[i];
        fprintf(stderr, "GEGPU gpu time (5 s): total %.0f ms | passes %.0f ms (%lu) | seeds %.0f (%lu) | replays %.0f (%lu) | out copies %.0f (%lu) | other %.0f (%lu)\n",
                tot / 1e6, s_gt_ns[GT_PASS] / 1e6, s_gt_cnt[GT_PASS], s_gt_ns[GT_SEEDS] / 1e6, s_gt_cnt[GT_SEEDS],
                s_gt_ns[GT_REPLAY] / 1e6, s_gt_cnt[GT_REPLAY], s_gt_ns[GT_OUT] / 1e6, s_gt_cnt[GT_OUT],
                s_gt_ns[GT_OTHER] / 1e6, s_gt_cnt[GT_OTHER]);
        memset(s_gt_ns, 0, sizeof s_gt_ns); memset(s_gt_cnt, 0, sizeof s_gt_cnt);
    }
    if (s_fi_stat[0][0] + s_fi_stat[0][1] + s_fi_stat[0][2] + s_fi_stat[1][0] + s_fi_stat[1][1] + s_fi_stat[1][2]) {
        fprintf(stderr, "GEGPU interp draws (5 s): rigid matched %lu camera %lu as-is %lu | skinned matched %lu camera %lu as-is %lu\n",
                s_fi_stat[0][0], s_fi_stat[0][1], s_fi_stat[0][2], s_fi_stat[1][0], s_fi_stat[1][1], s_fi_stat[1][2]);
        memset(s_fi_stat, 0, sizeof(s_fi_stat));
    }
    if (s_rb_site[0].line) {
        fprintf(stderr, "GEGPU readbacks by site (5 s):");
        for (int i = 0; i < RB_SITES && s_rb_site[i].line; i++)
            fprintf(stderr, " L%d=%lu", s_rb_site[i].line, s_rb_site[i].n);
        fprintf(stderr, "\n");
        memset(s_rb_site, 0, sizeof(s_rb_site));
    }
}

/* ---- targets ----------------------------------------------------------------------------- */

static int target_readback_impl(Target *t);
static int target_upload_impl(Target *t);
static int target_readback_at(Target *t, int line) {
    if (t && t->gpu_valid && t->clean_gen != t->render_gen)
        for (int i = 0; i < RB_SITES; i++)
            if (s_rb_site[i].line == line || !s_rb_site[i].line) { s_rb_site[i].line = line; s_rb_site[i].n++; break; }
    const uint64_t t0 = now_us(); int r = target_readback_impl(t); s_t_readback += now_us() - t0; return r;
}
#define target_readback(t) target_readback_at((t), __LINE__)
static int target_upload(Target *t) {
    const uint64_t t0 = now_us(); int r = target_upload_impl(t); s_t_upload += now_us() - t0; return r;
}

/* 1x staging image between a scaled target and guest VRAM (render scale > 1 only). */
static VkImage s_rsimg; static VkDeviceMemory s_rsimg_mem;
static VkImageLayout s_rs_layout = VK_IMAGE_LAYOUT_UNDEFINED;

/* Record a nearest-filtered blit between a scaled target image and the 1x staging image
 * (down = target -> staging). Leaves the source TRANSFER_SRC and the destination
 * TRANSFER_DST. */
static void rs_blit(Target *t, int down) {
    VkImage src = down ? t->img : s_rsimg, dst = down ? s_rsimg : t->img;
    VkImageLayout *sl = down ? &t->layout : &s_rs_layout, *dl = down ? &s_rs_layout : &t->layout;
    to_layout(s_cmd, src, VK_IMAGE_ASPECT_COLOR_BIT, sl, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    to_layout(s_cmd, dst, VK_IMAGE_ASPECT_COLOR_BIT, dl, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit bl = {0};
    bl.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    bl.srcSubresource.layerCount = 1;
    bl.dstSubresource = bl.srcSubresource;
    bl.srcOffsets[1].x = (int32_t)(down ? SW : FB_W); bl.srcOffsets[1].y = (int32_t)(down ? SH : FB_H);
    bl.srcOffsets[1].z = 1;
    bl.dstOffsets[1].x = (int32_t)(down ? FB_W : SW); bl.dstOffsets[1].y = (int32_t)(down ? FB_H : SH);
    bl.dstOffsets[1].z = 1;
    vkCmdBlitImage(s_cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_NEAREST);
}

/* Write the target's GPU contents back to guest VRAM (eviction, CLUT-from-VRAM). */
static int target_readback_impl(Target *t) {
    if (!t->gpu_valid) return 1;
    if (t == s_cur && s_nbatch) submit_pending();
    if (t->clean_gen == t->render_gen) return 1;   /* VRAM already current */
    if (!cmd_begin()) return 0;
    VkImage from = t->img;
    if (s_sc > 1) {
        rs_blit(t, 1);
        to_layout(s_cmd, s_rsimg, VK_IMAGE_ASPECT_COLOR_BIT, &s_rs_layout,
                  VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        from = s_rsimg;
    } else {
        to_layout(s_cmd, t->img, VK_IMAGE_ASPECT_COLOR_BIT, &t->layout,
                  VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    }
    VkBufferImageCopy c = {0};
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    c.imageSubresource.layerCount = 1;
    c.imageExtent.width = FB_W; c.imageExtent.height = FB_H; c.imageExtent.depth = 1;
    vkCmdCopyImageToBuffer(s_cmd, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s_xfer, 1, &c);
    if (!cmd_submit_wait()) return 0;
    const uint32_t *src = (const uint32_t *)s_xfer_map;
    uint32_t wb = t->stride < DRAW_W ? t->stride : DRAW_W;
    for (uint32_t y = 0; y < t->used_h && y < FB_H; y++) {   /* rows below were never rendered */
        if (t->fmt == 3) {
            memcpy((uint32_t *)SR_HOST((0x04000000u | t->fba) + y * t->stride * 4),
                   src + y * FB_W, wb * 4);
        } else {
            uint16_t *dst = (uint16_t *)SR_HOST((0x04000000u | t->fba) + y * t->stride * 2);
            for (uint32_t x = 0; x < wb; x++) dst[x] = (uint16_t)fb_pack(src[y * FB_W + x], t->fmt);
        }
    }
    t->clean_gen = t->render_gen;
    s_cnt_readback++;
    return 1;
}

/* Fill the target's color image from guest VRAM (creation / CPU-dirty reacquire). */
static int target_upload_impl(Target *t) {
    uint32_t *dst = s_pxscratch;
    for (uint32_t y = 0; y < FB_H; y++) {
        if (t->fmt == 3) {
            memcpy(dst + y * FB_W, (const uint32_t *)SR_HOST((0x04000000u | t->fba) + y * t->stride * 4),
                   t->stride * 4);
        } else {
            const uint16_t *src = (const uint16_t *)SR_HOST((0x04000000u | t->fba) + y * t->stride * 2);
            for (uint32_t x = 0; x < t->stride; x++) dst[y * FB_W + x] = fb_unpack(src[x], t->fmt);
        }
        for (uint32_t x = t->stride; x < FB_W; x++) dst[y * FB_W + x] = 0;
    }
    const uint32_t uo = up_alloc(FB_W * FB_H * 4);
    memcpy(s_up_map + uo, s_pxscratch, FB_W * FB_H * 4);
    if (!cmd_begin()) return 0;
    VkImage to = s_sc > 1 ? s_rsimg : t->img;
    to_layout(s_cmd, to, VK_IMAGE_ASPECT_COLOR_BIT, s_sc > 1 ? &s_rs_layout : &t->layout,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy c = {0};
    c.bufferOffset = uo;
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    c.imageSubresource.layerCount = 1;
    c.imageExtent.width = FB_W; c.imageExtent.height = FB_H; c.imageExtent.depth = 1;
    vkCmdCopyBufferToImage(s_cmd, s_up, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    if (s_sc > 1) rs_blit(t, 0);             /* 1x VRAM image -> scaled target */
    to_layout(s_cmd, t->img, VK_IMAGE_ASPECT_COLOR_BIT, &t->layout,
              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (!cmd_submit()) return 0;
    t->gpu_valid = 1;
    t->render_gen++;                       /* image content changed (snapshot reuse check) */
    t->clean_gen = t->render_gen;          /* VRAM is the source: in sync by definition */
    t->used_h = 0;                         /* nothing newer than VRAM yet */
    s_cnt_upload++;
    return 1;
}

static void target_destroy(Target *t) {
    if (!t->used) return;
    gpu_idle();                            /* in-flight submissions may still use its image */
    fi_invalidate();                       /* logged submissions refer to targets by slot */
    if (s_snap_src == t) s_snap_src = NULL;
    if (t->fb) vkDestroyFramebuffer(s_dev, t->fb, NULL);
    if (t->set_n) vkFreeDescriptorSets(s_dev, s_dpool_fix, 1, &t->set_n);
    if (t->set_l) vkFreeDescriptorSets(s_dev, s_dpool_fix, 1, &t->set_l);
    if (t->view) vkDestroyImageView(s_dev, t->view, NULL);
    if (t->img) vkDestroyImage(s_dev, t->img, NULL);
    if (t->mem) vkFreeMemory(s_dev, t->mem, NULL);
    memset(t, 0, sizeof(*t));
}

static DepthEnt *depth_acquire(uint32_t zba, uint32_t zstride) {
    for (int i = 0; i < MAX_DEP; i++)
        if (s_deps[i].used && s_deps[i].zba == zba && s_deps[i].zstride == zstride)
            return &s_deps[i];
    DepthEnt *d = NULL;
    for (int i = 0; i < MAX_DEP; i++) if (!s_deps[i].used) { d = &s_deps[i]; break; }
    if (!d) {   /* evict slot 0 arbitrarily (depth contents are transient frame data) */
        { sdl3vk_qlock(); vkDeviceWaitIdle(s_dev); sdl3vk_qunlock(); }
        d = &s_deps[0];
        vkDestroyImageView(s_dev, d->view, NULL);
        vkDestroyImage(s_dev, d->img, NULL);
        vkFreeMemory(s_dev, d->mem, NULL);
        /* targets holding this depth must drop their framebuffers */
        for (int i = 0; i < MAX_TGT; i++)
            if (s_tgts[i].used && s_tgts[i].dep == d) {
                vkDestroyFramebuffer(s_dev, s_tgts[i].fb, NULL);
                s_tgts[i].fb = VK_NULL_HANDLE; s_tgts[i].dep = NULL;
            }
        memset(d, 0, sizeof(*d));
    }
    if (!make_image(SW, SH, VK_FORMAT_D16_UNORM,
                    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                    &d->img, &d->mem)) return NULL;
    if (!make_view(d->img, VK_FORMAT_D16_UNORM, VK_IMAGE_ASPECT_DEPTH_BIT, &d->view)) return NULL;
    d->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    d->zba = zba; d->zstride = zstride; d->used = 1;
    /* initialize from the (CPU) software z-buffer once — games clear depth before use,
     * this just avoids garbage on the very first frame */
    const uint32_t uo = up_alloc(FB_W * FB_H * 2);
    memcpy(s_up_map + uo, s_zbuf, FB_W * FB_H * 2);
    if (cmd_begin()) {
        to_layout(s_cmd, d->img, VK_IMAGE_ASPECT_DEPTH_BIT, &d->layout,
                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy c = {0};
        c.bufferOffset = uo;
        c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        c.imageSubresource.layerCount = 1;
        c.imageExtent.width = FB_W; c.imageExtent.height = FB_H; c.imageExtent.depth = 1;
        if (s_sc == 1) {
            vkCmdCopyBufferToImage(s_cmd, s_up, d->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
        } else {                           /* scaled depth has no 1x source: start cleared */
            VkClearDepthStencilValue z0 = { 0.0f, 0 };
            VkImageSubresourceRange rng = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 };
            vkCmdClearDepthStencilImage(s_cmd, d->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &z0, 1, &rng);
        }
        to_layout(s_cmd, d->img, VK_IMAGE_ASPECT_DEPTH_BIT, &d->layout,
                  VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        cmd_submit();
    }
    return d;
}

static Target *target_acquire(void) {
    uint32_t fba = s_ge->fbp & 0x001FFFFFu;
    uint32_t stride = s_ge->fbw ? s_ge->fbw : 512;
    if (stride > 512) stride = 512;
    uint32_t fmt = s_ge->fbfmt & 3;
    uint32_t zba = s_ge->zbp & 0x001FFFFFu;
    uint32_t zstride = s_ge->zbw ? s_ge->zbw : stride;
    if (zstride > 512) zstride = 512;

    /* One target per (address, stride, format). Effects reuse small scratch buffers in two
     * formats alternately (the Overdive jump flips 0x154000 between 4444/64 and 5551/128 up
     * to 20 times a second); converting through guest VRAM on every flip (readback, destroy,
     * re-create, upload) stalled the game and broke up the audio. The other format's target
     * is kept and marked superseded once this one renders. SR_GPU_REINTERPRET_COPY=1 restores
     * the VRAM round trip for games that really read one format's pixels as another. */
    static int reint_copy = -1;
    if (reint_copy < 0) { const char *e = getenv("SR_GPU_REINTERPRET_COPY"); reint_copy = e && e[0] == '1'; }
    Target *t = NULL;
    for (int i = 0; i < MAX_TGT; i++)
        if (s_tgts[i].used && s_tgts[i].fba == fba && s_tgts[i].stride == stride && s_tgts[i].fmt == fmt) {
            t = &s_tgts[i]; break;
        }
    if (!t && reint_copy)
        for (int i = 0; i < MAX_TGT; i++)
            if (s_tgts[i].used && s_tgts[i].fba == fba) { t = &s_tgts[i]; break; }

    if (t && (t->stride != stride || t->fmt != fmt)) {
        /* same address reinterpreted: preserve pixels through VRAM */
        static int nlog = 0;
        if (nlog < 30) {
            nlog++;
            fprintf(stderr, "GEGPU reinterpret: fba=%06x stride %u->%u fmt %u->%u (dirty=%d)\n",
                    (unsigned)fba, (unsigned)t->stride, (unsigned)stride, (unsigned)t->fmt, (unsigned)fmt,
                    t->gpu_valid && t->clean_gen != t->render_gen);
        }
        target_readback(t);
        if (t == s_cur) { submit_pending(); s_cur = NULL; }
        target_destroy(t);
        t = NULL;
    }

    if (!t) {
        for (int i = 0; i < MAX_TGT; i++) if (!s_tgts[i].used) { t = &s_tgts[i]; break; }
        if (!t) {   /* LRU eviction, preserving contents */
            Target *old = NULL;
            for (int i = 0; i < MAX_TGT; i++)
                if (s_tgts[i].used && (!old || s_tgts[i].lru < old->lru) && &s_tgts[i] != s_cur)
                    old = &s_tgts[i];
            target_readback(old);
            if (old == s_cur) { submit_pending(); s_cur = NULL; }
            target_destroy(old);
            t = old;
        }
        memset(t, 0, sizeof(*t));
        t->fba = fba; t->stride = stride; t->fmt = fmt; t->used = 1;
        t->layout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (!make_image(SW, SH, VK_FORMAT_R8G8B8A8_UNORM,
                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                        &t->img, &t->mem)) { t->used = 0; return NULL; }
        if (!make_view(t->img, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, &t->view)) return NULL;
        t->set_n = make_descriptor(t->view, s_smp_n, s_dpool_fix);
        t->set_l = make_descriptor(t->view, s_smp_l, s_dpool_fix);
        if (!target_upload(t)) return NULL;   /* seed from guest VRAM */
    } else if (!t->gpu_valid) {
        if (!target_upload(t)) return NULL;   /* CPU dirtied VRAM (movie/DMA): re-seed */
    }

    DepthEnt *d = depth_acquire(zba, zstride);
    if (!d) return NULL;
    if (t->dep != d || !t->fb) {
        if (t->fb) vkDestroyFramebuffer(s_dev, t->fb, NULL);
        VkImageView views[2] = { t->view, d->view };
        VkFramebufferCreateInfo fbc = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
        fbc.renderPass = s_rp; fbc.attachmentCount = 2; fbc.pAttachments = views;
        fbc.width = SW; fbc.height = SH; fbc.layers = 1;
        if (vkCreateFramebuffer(s_dev, &fbc, NULL, &t->fb) != VK_SUCCESS) return NULL;
        t->dep = d;
    }
    t->lru = s_lru++;
    return t;
}

/* Ensure s_cur points at the GE's current target, submitting pending work on a switch. */
static int begin_target(void) {
    uint32_t fba = s_ge->fbp & 0x001FFFFFu;
    uint32_t stride = s_ge->fbw ? s_ge->fbw : 512;
    if (stride > 512) stride = 512;
    if (s_cur && s_cur->used && s_cur->fba == fba &&
        s_cur->fmt == (s_ge->fbfmt & 3) && s_cur->stride == stride && s_cur->gpu_valid) {
        s_cur->lru = s_lru++;
        return 1;
    }
    if (s_nbatch) submit_pending();
    s_cur = target_acquire();
    return s_cur != NULL;
}

/* ---- texture cache (RAM textures, decoded by ge.c's reference sampler) ------------------- */

static uint64_t fnv64(uint64_t h, const void *data, size_t n) {
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

static uint64_t tex_hash(void) {
    uint32_t bpp_num;
    switch (s_ge->tex_fmt) {
        case 3: case 7: bpp_num = 32; break;
        case 4: bpp_num = 4;  break;
        case 5: bpp_num = 8;  break;
        default: bpp_num = 16; break;
    }
    uint32_t stride = s_ge->tex_bufw ? s_ge->tex_bufw : (uint32_t)s_ge->tex_w;
    uint64_t bytes = ((uint64_t)stride * (uint64_t)s_ge->tex_h * bpp_num) >> 3;
    if (bytes > 4u << 20) bytes = 4u << 20;
    const uint8_t *p = (const uint8_t *)SR_HOST(s_ge->tex_addr);
    uint64_t h = 1469598103934665603ull;
    h = fnv64(h, &bytes, sizeof(bytes));
    /* VRAM textures are often drawn into by the CPU a little at a time (the boot "saves data
     * automatically" notice is text written into a mostly black 512x512 image): sparse samples
     * miss that and the stale first upload shows (black). Hash all of it, 8 bytes at a time. */
    if ((s_ge->tex_addr & 0x0F000000u) == 0x04000000u) {
        const uint64_t *w = (const uint64_t *)p;
        for (uint64_t i = 0; i < bytes / 8; i++) h = (h ^ w[i]) * 0x100000001b3ull + (h >> 29);
        return h;
    }
    uint64_t step = bytes / 64; if (step < 16) step = 16;
    for (uint64_t off = 0; off + 16 <= bytes; off += step) h = fnv64(h, p + off, 16);
    if (bytes >= 16) h = fnv64(h, p + bytes - 16, 16);
    return h;
}

/* Palette identity for CLUT textures. This must be part of the cache KEY, not just the
 * content hash: particle systems (explosions, fire) draw one greyscale texture through
 * many palettes in a single frame. Keyed without the CLUT those draws alias one cache
 * entry and ping-pong it — a full CPU decode + GPU upload + queue wait on EVERY draw. */
static uint64_t clut_hash(void) {
    /* asked for on every palette draw, but palettes change rarely: a byte-wise FNV over the 2 KB
     * cost a few microseconds each time, a memcmp against the last one is ~50x cheaper */
    static uint8_t last[sizeof(s_ge->clutram)]; static uint32_t last_fmt, last_gen; static uint64_t last_h; static int have;
    if (have && last_fmt == s_ge->clut_fmt &&
        (last_gen == s_ge->clut_gen || !memcmp(last, s_ge->clutram, sizeof(last)))) {
        last_gen = s_ge->clut_gen;     /* no GE_LOADCLUT since, or one that loaded the same */
        return last_h;
    }
    last_gen = s_ge->clut_gen;
    uint64_t h = 1469598103934665603ull;
    h = fnv64(h, s_ge->clutram, sizeof(s_ge->clutram));
    h = fnv64(h, &s_ge->clut_fmt, sizeof(s_ge->clut_fmt));
    memcpy(last, s_ge->clutram, sizeof(last)); last_fmt = s_ge->clut_fmt; last_h = h; have = 1;
    return h;
}

/* Decode the current CLUT into a palette row for a depal draw and return the row. The row
 * is reused while the palette is unchanged; a wrap of the ring first renders the pending
 * batches, which may still reference the rows being overwritten. */
static int clut_row_get(void) {
    uint64_t h = clut_hash();
    if (s_clut_row >= 0 && h == s_clut_row_hash) return s_clut_row;
    int row = s_clut_row + 1;
    if (row >= CLUT_ROWS) { submit_pending(); row = 0; }
    const uint32_t uo = up_alloc(CLUT_W * 4);
    uint32_t *px = (uint32_t *)(s_up_map + uo);
    const uint32_t epsm = s_ge->clut_fmt & 3;
    for (uint32_t i = 0; i < CLUT_W; i++) {
        uint32_t raw;
        if (epsm == 3) memcpy(&raw, &s_ge->clutram[(i * 4) & 2047], 4);
        else { uint16_t r16; memcpy(&r16, &s_ge->clutram[(i * 2) & 2047], 2); raw = r16; }
        px[i] = fb_unpack(raw, epsm);
    }
    if (!cmd_begin()) return 0;
    to_layout(s_cmd, s_clutimg, VK_IMAGE_ASPECT_COLOR_BIT, &s_clut_layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy bic = {0};
    bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    bic.imageSubresource.layerCount = 1;
    bic.bufferOffset = uo;
    bic.imageOffset.y = row;
    bic.imageExtent.width = CLUT_W; bic.imageExtent.height = 1; bic.imageExtent.depth = 1;
    vkCmdCopyBufferToImage(s_cmd, s_up, s_clutimg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
    to_layout(s_cmd, s_clutimg, VK_IMAGE_ASPECT_COLOR_BIT, &s_clut_layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    cmd_submit();
    s_clut_row = row;
    s_clut_row_hash = h;
    return row;
}

/* ---- texture packs ------------------------------------------------------------------------
 * textures/<hash>.png (next to the executable) replaces a game texture; the image may be any
 * size (higher resolution for HD packs): it is sampled with the game's own UVs. <hash> is 16 hex
 * digits of a hash of the texture as decoded (its RGBA pixels and size), so it does not depend
 * on where the game keeps it. graphics.cfg texture_dump=1 (or SR_TEXDUMP=1) writes every texture
 * the game uses to textures/dump/<hash>.png: edit a copy, put it in textures/, restart. */
static int       s_tp_init = 0, s_tp_dump = 0, s_tp_n = 0;
static uint64_t *s_tp_have = NULL;          /* sorted hashes of textures/*.png */
static uint64_t  s_tp_dumped[8192]; static int s_tp_ndumped = 0;
static char s_tp_dir[MAX_PATH];             /* <SR_MODDIR or .>/textures */
static int u64cmp(const void *a, const void *b) {
    const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}
/* PPSSPP texture packs (textures.ini in textures/ or textures/ULUS10567/), texpack_ppsspp.c */
int ppx_init(const char *texdir);
const char *ppx_lookup(const GeState *ge);
static int s_ppx_n = 0;
static void tp_init(void) {
    s_tp_init = 1;
    const char *e = getenv("SR_TEXDUMP");
    s_tp_dump = e ? atoi(e) != 0 : sdl3vk_cfg_get("texture_dump", 0) != 0;
    const char *md = getenv("SR_MODDIR");   /* test runs keep the player's folder clean */
    snprintf(s_tp_dir, sizeof(s_tp_dir), "%s/textures", md && *md ? md : ".");
    char pat[MAX_PATH + 16];
    if (s_tp_dump) {
        CreateDirectoryA(s_tp_dir, NULL);
        snprintf(pat, sizeof(pat), "%s/dump", s_tp_dir); CreateDirectoryA(pat, NULL);
    }
    if (!sdl3vk_cfg_get("texture_packs", 1)) return;   /* launcher / graphics.cfg: packs off */
    s_ppx_n = ppx_init(s_tp_dir);
    WIN32_FIND_DATAA fd;
    snprintf(pat, sizeof(pat), "%s/*.png", s_tp_dir);
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    int cap = 0;
    do {
        unsigned long long v; char tail[8];
        if (sscanf(fd.cFileName, "%16llx%7s", &v, tail) != 2 || _stricmp(tail, ".png")) continue;
        if (s_tp_n == cap) { cap = cap ? cap * 2 : 256; s_tp_have = realloc(s_tp_have, (size_t)cap * sizeof(uint64_t)); }
        s_tp_have[s_tp_n++] = v;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    qsort(s_tp_have, (size_t)s_tp_n, sizeof(uint64_t), u64cmp);
    fprintf(stderr, "texture pack: %d replacement textures in textures/\n", s_tp_n);
}
/* The replacement for the texture just decoded into px (w x h), or NULL. Dumps it if asked. */
static uint32_t *tp_replace(const uint32_t *px, int w, int h, int *rw, int *rh) {
    if (!s_tp_init) tp_init();
    if (s_ppx_n) {                                      /* a PPSSPP pack: its key first */
        const char *pp = ppx_lookup(s_ge);
        if (pp) { uint32_t *img = sdl3vk_png_load(pp, rw, rh); if (img) return img; }
    }
    if (!s_tp_n && !s_tp_dump) return NULL;
    uint64_t th = 1469598103934665603ull;
    th = fnv64(th, &w, sizeof(w)); th = fnv64(th, &h, sizeof(h));
    th = fnv64(th, px, (size_t)w * (size_t)h * 4);
    char path[MAX_PATH + 40];
    if (s_tp_dump) {
        int seen = 0;
        for (int i = 0; i < s_tp_ndumped; i++) if (s_tp_dumped[i] == th) { seen = 1; break; }
        if (!seen && s_tp_ndumped < 8192) {
            s_tp_dumped[s_tp_ndumped++] = th;
            snprintf(path, sizeof(path), "%s/dump/%016llx.png", s_tp_dir, (unsigned long long)th);
            if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) sdl3vk_png_save(path, px, w, h);
        }
    }
    if (!s_tp_n || !bsearch(&th, s_tp_have, (size_t)s_tp_n, sizeof(uint64_t), u64cmp)) return NULL;
    snprintf(path, sizeof(path), "%s/%016llx.png", s_tp_dir, (unsigned long long)th);
    return sdl3vk_png_load(path, rw, rh);
}

static void tex_free(TexEnt *e) {
    vkFreeDescriptorSets(s_dev, s_dpool_tex, 1, &e->set);
    vkDestroySampler(s_dev, e->smp, NULL);
    vkDestroyImageView(s_dev, e->view, NULL);
    vkDestroyImage(s_dev, e->img, NULL);
    vkFreeMemory(s_dev, e->mem, NULL);
}

static uint64_t s_texlru = 1;

/* Evict the least-recently-used quarter of the cache (the working set survives; the
 * old full-clear rebuilt EVERY texture every frame once a scene exceeded the cap). */
static void tex_evict_lru(void) {
    fi_invalidate();                       /* logged batches may reference freed sets */
    { sdl3vk_qlock(); vkDeviceWaitIdle(s_dev); sdl3vk_qunlock(); }
    int goal = s_tex_n - MAX_TEX / 4;
    while (s_tex_n > goal) {
        int v = 0;
        for (int i = 1; i < s_tex_n; i++)
            if (s_tex[i].lru < s_tex[v].lru) v = i;
        TexEnt *e = &s_tex[v];
        tex_free(e);
        *e = s_tex[--s_tex_n];
    }
}

static int tex_upload(VkImage img, const uint32_t *px, int w, int h) {
    const uint32_t uo = up_alloc((uint32_t)w * (uint32_t)h * 4);
    memcpy(s_up_map + uo, px, (size_t)w * (size_t)h * 4);
    if (!cmd_begin()) return 0;
    VkImageLayout lay = VK_IMAGE_LAYOUT_UNDEFINED;
    to_layout(s_cmd, img, VK_IMAGE_ASPECT_COLOR_BIT, &lay, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy bic = {0};
    bic.bufferOffset = uo;
    bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    bic.imageSubresource.layerCount = 1;
    bic.imageExtent.width = (uint32_t)w; bic.imageExtent.height = (uint32_t)h; bic.imageExtent.depth = 1;
    vkCmdCopyBufferToImage(s_cmd, s_up, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
    to_layout(s_cmd, img, VK_IMAGE_ASPECT_COLOR_BIT, &lay, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    return cmd_submit();
}

static int tex_make(const uint32_t *px, int w, int h, int linear, int clamp_u, int clamp_v,
                    VkImage *img, VkDeviceMemory *mem, VkImageView *view, VkSampler *smp) {
    if (!make_image((uint32_t)w, (uint32_t)h, VK_FORMAT_R8G8B8A8_UNORM,
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, img, mem))
        return 0;
    if (!tex_upload(*img, px, w, h)) return 0;
    if (!make_view(*img, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, view)) return 0;
    VkSamplerCreateInfo sci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sci.magFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    sci.minFilter = sci.magFilter;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = clamp_u ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sci.addressModeV = clamp_v ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    VKC(vkCreateSampler(s_dev, &sci, NULL, smp));
    return 1;
}

/* A texture decoded from VRAM (the slow path) may reach past the target it starts in, or start
 * in plain VRAM and run into one: the Overdive Kill effect reads 256x256 8888 at 0x156000, which
 * starts inside the 128-wide 4444 target at 0x154000 and covers 256 KB behind it. Every live
 * target under those bytes is written back first; before, only the first one was, and the rest
 * of the texture showed stale VRAM (issue #11: noise at the screen edge during Overdive). */
static void readback_under_texture(const GeState *g, const Target *done) {
    static const uint8_t bpp2[11] = { 4, 4, 4, 8, 1, 2, 4, 8, 2, 2, 2 };   /* half-bytes per texel */
    const uint32_t ta = g->tex_addr & 0x001FFFFFu;
    const uint32_t bw = g->tex_bufw ? g->tex_bufw : (uint32_t)g->tex_w;
    const uint32_t len = bw * (uint32_t)g->tex_h * bpp2[g->tex_fmt < 11 ? g->tex_fmt : 3] / 2u;
    for (int i = 0; i < MAX_TGT; i++) {
        Target *ti = &s_tgts[i];
        if (ti == done || !tgt_live(ti)) continue;
        if (ti->fba < ta + len && ta < ti->fba + tgt_len(ti)) target_readback(ti);
    }
}

/* Texture filtering (issue #13; Esc menu, graphics.cfg tex_filter / ui_filter): 0 = as the game
 * asks, 1 = sharp (nearest), 2 = smooth (bilinear). "ui" are 2D screen-space draws (through-mode
 * vertices: HUD, menus, text), the rest is the 3D world. Only textures from main memory follow
 * the setting; framebuffer effects (glow, Overdive) keep the game's own filtering. */
static int s_filt[2] = { -1, -1 };
void gegpu_set_filter(int ui, int v) { s_filt[ui ? 1 : 0] = v; }
static int tex_linear(const GeState *g) {
    const int game = (g->tex_filter & 1) || ((g->tex_filter >> 8) & 1);
    if ((g->tex_addr & 0x0F000000u) == 0x04000000u) return game;      /* VRAM: maybe a render target */
    if (s_filt[0] < 0) { s_filt[0] = sdl3vk_cfg_get("tex_filter", 0); s_filt[1] = sdl3vk_cfg_get("ui_filter", 0); }
    const int o = s_filt[(g->vtype >> 23) & 1];
    return o == 1 ? 0 : o == 2 ? 1 : game;
}

/* Texture upscaling (Esc menu, graphics.cfg tex_upscale = 1 off, 2..4 = xBRZ factor), like
 * PPSSPP's: each texture from main memory is scaled once when it is decoded and kept in the cache.
 * Textures in VRAM (framebuffer effects) and texture-pack replacements are left as they are. */
static int s_upscale = -1;
void gegpu_set_upscale(int f) { s_upscale = f; }
extern void xbrz_scale_rgba(int factor, const uint32_t *src, uint32_t *dst, int w, int h);
static uint32_t *tex_upscale(const uint32_t *px, int w, int h, int *rw, int *rh) {
    extern int sr_mpeg_is_video_buf(uint32_t addr);
    if (s_upscale < 0) s_upscale = sdl3vk_cfg_get("tex_upscale", 1);
    const int f = s_upscale;
    if (f < 2 || f > 4 || (s_ge->tex_addr & 0x0F000000u) == 0x04000000u || sr_mpeg_is_video_buf(s_ge->tex_addr)) return NULL;
    uint32_t *out = (uint32_t *)malloc((size_t)w * h * f * f * 4);
    if (!out) return NULL;
    const uint64_t t0 = now_us();
    xbrz_scale_rgba(f, px, out, w, h);
    s_t_texdec += now_us() - t0;
    *rw = w * f; *rh = h * f;
    return out;
}

/* Button prompts (Esc menu, graphics.cfg button_prompts=1): the PSP buttons in the game's font
 * texture (square, triangle, circle, cross, L, R, SELECT, START) are drawn over with Xbox-style
 * ones (X, Y, B, A, LT, RT, VIEW, MENU) from prompts_xbox.h, which tools/gen_xbox_prompts.py draws
 * from scratch. The font is found by the hash of its decoded pixels (as in textures/dump/). */
#include "prompts_xbox.h"
#define FONT_TEX_HASH 0x63ae467143862b79ull
static int s_prompts = -1;
void gegpu_set_prompts(int v) { s_prompts = v; }
static void prompts_patch(uint32_t *px, int w, int h) {
    if (s_prompts != 1 || w != 512 || h != 256) return;
    uint64_t th = 1469598103934665603ull;
    th = fnv64(th, &w, sizeof(w)); th = fnv64(th, &h, sizeof(h));
    th = fnv64(th, px, (size_t)w * (size_t)h * 4);
    if (th != FONT_TEX_HASH) return;
    for (unsigned i = 0; i < sizeof(s_xbox_patch) / sizeof(s_xbox_patch[0]); i++) {
        const XboxPatch *p = &s_xbox_patch[i];
        for (int y = 0; y < p->h; y++)
            memcpy(px + (size_t)(p->y + y) * (size_t)w + p->x, p->px + y * p->w, (size_t)p->w * 4);
    }
}

static VkDescriptorSet tex_get(void) {
    int w = s_ge->tex_w, h = s_ge->tex_h;
    if (w <= 0 || h <= 0 || w > 512 || h > 512) return s_white_set;
    int linear  = tex_linear(s_ge);
    int clamp_u = s_ge->tex_wrap & 1, clamp_v = (s_ge->tex_wrap >> 8) & 1;
    uint64_t key = (uint64_t)s_ge->tex_addr | ((uint64_t)s_ge->tex_fmt << 32)
                 | ((uint64_t)(uint32_t)w << 36) | ((uint64_t)(uint32_t)h << 46)
                 | ((uint64_t)s_ge->tex_swizzle << 56) | ((uint64_t)(unsigned)linear << 57)
                 | ((uint64_t)(unsigned)clamp_u << 58) | ((uint64_t)(unsigned)clamp_v << 59);
    key ^= (uint64_t)s_ge->tex_bufw << 16;
    if (s_upscale < 0) s_upscale = sdl3vk_cfg_get("tex_upscale", 1);
    key ^= (uint64_t)(s_upscale > 1 ? s_upscale : 0) << 60;   /* a new factor makes new entries */
    if (s_prompts < 0) s_prompts = sdl3vk_cfg_get("button_prompts", 0) != 0;
    key ^= (uint64_t)s_prompts << 63;                          /* and so do other prompts */
    if (s_ge->tex_fmt >= 4 && s_ge->tex_fmt <= 7)
        key ^= clut_hash() | 1;        /* distinct entry per (texture, palette) pair */
    uint64_t hash = tex_hash();
    for (int i = 0; i < s_tex_n; i++) {
        TexEnt *e = &s_tex[i];
        if (e->key != key) continue;
        e->lru = s_texlru++;
        if (e->hash == hash) { e->pending = 1; return e->set; }
        /* same texture state, new contents: update in place (cache stays bounded) */
        if (e->pending) submit_pending();
        if (e->updates < 1000) e->updates++;
        { const uint64_t t0 = now_us(); ge_decode_tex_rgba(s_texscratch); s_t_texdec += now_us() - t0; }
        int rw = w, rh = h;
        uint32_t *rep = tp_replace(s_texscratch, w, h, &rw, &rh);
        if (!rep) { prompts_patch(s_texscratch, w, h); if (e->updates < 2) rep = tex_upscale(s_texscratch, w, h, &rw, &rh); }
        if (rep && rw == e->w && rh == e->h) {  /* same size as before: just new pixels */
            const int ok = tex_upload(e->img, rep, rw, rh);
            free(rep);
            if (!ok) return s_white_set;
        } else if (rep || e->w != w || e->h != h) {   /* a replacement (or back from one): new image size */
            { sdl3vk_qlock(); vkDeviceWaitIdle(s_dev); sdl3vk_qunlock(); }
            fi_invalidate();
            tex_free(e);
            const int ok = tex_make(rep ? rep : s_texscratch, rep ? rw : w, rep ? rh : h, linear, clamp_u, clamp_v,
                                    &e->img, &e->mem, &e->view, &e->smp);
            const int has = rep != NULL;
            free(rep);
            e->set = ok ? make_descriptor(e->view, e->smp, s_dpool_tex) : VK_NULL_HANDLE;
            if (!e->set) { *e = s_tex[--s_tex_n]; return s_white_set; }
            e->w = has ? rw : w; e->h = has ? rh : h;
        } else if (!tex_upload(e->img, s_texscratch, e->w, e->h)) return s_white_set;
        e->hash = hash;
        e->pending = 1;
        s_cnt_texup++;
        return e->set;
    }

    if (s_tex_n >= MAX_TEX) {
        submit_pending();   /* batches reference sets about to be freed */
        tex_evict_lru();
    }
    { const uint64_t t0 = now_us(); ge_decode_tex_rgba(s_texscratch); s_t_texdec += now_us() - t0; }
    TexEnt *e = &s_tex[s_tex_n];
    memset(e, 0, sizeof(*e));
    int rw = w, rh = h;
    uint32_t *rep = tp_replace(s_texscratch, w, h, &rw, &rh);
    if (!rep) { prompts_patch(s_texscratch, w, h); rep = tex_upscale(s_texscratch, w, h, &rw, &rh); }
    const int ok = tex_make(rep ? rep : s_texscratch, rep ? rw : w, rep ? rh : h, linear, clamp_u, clamp_v,
                            &e->img, &e->mem, &e->view, &e->smp);
    const int has = rep != NULL;
    free(rep);
    if (!ok) return s_white_set;
    e->set = make_descriptor(e->view, e->smp, s_dpool_tex);
    if (!e->set) return s_white_set;
    e->key = key; e->hash = hash;
    e->w = has ? rw : w; e->h = has ? rh : h;
    e->pending = 1;
    e->lru = s_texlru++;
    s_cnt_texup++;
    s_tex_n++;
    return e->set;
}

/* ---- capture --------------------------------------------------------------------------- */

static float snap16(float v) { return floorf(v * 16.0f + 0.375f) * (1.0f / 16.0f); }

static const GeVtx *s_put_prev = NULL;   /* next put_vert's previous-frame position, if any */
static void put_vert(float x, float y, float z, float rw, float u, float v, float fog,
                     int r, int g, int b, int a) {
    s_vy[s_nverts] = snap16(y);
    GpuVert *o = &s_vmap[s_nverts++];
    if (s_put_prev && s_put_prev->pcw != 0.0f) {
        o->px = s_put_prev->pcx; o->py = s_put_prev->pcy; o->pz = s_put_prev->pcz; o->pw = s_put_prev->pcw;
    } else o->px = o->py = o->pz = o->pw = 0.0f;
    s_put_prev = NULL;
    o->x = snap16(x); o->y = s_vy[s_nverts - 1]; o->z = z; o->rw = rw;
    o->u = u; o->v = v; o->fog = fog;
    uint32_t cr = (uint32_t)(r < 0 ? 0 : r > 255 ? 255 : r);
    uint32_t cg = (uint32_t)(g < 0 ? 0 : g > 255 ? 255 : g);
    uint32_t cb = (uint32_t)(b < 0 ? 0 : b > 255 ? 255 : b);
    uint32_t ca = (uint32_t)(a < 0 ? 0 : a > 255 ? 255 : a);
    o->rgba = cr | (cg << 8) | (cb << 16) | (ca << 24);
}

/* PSP blend factor -> VkBlendFactor + shader premultiply flags. Never fails: factors
 * with no VK equivalent are approximated (see file header). */
static int map_factor(uint32_t f, int src_side, uint32_t fixed, int *need_const, int *premul) {
    switch (f & 0xF) {
        case 0: return src_side ? VK_BLEND_FACTOR_DST_COLOR : VK_BLEND_FACTOR_SRC_COLOR;
        case 1: return src_side ? VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR : VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case 2: return VK_BLEND_FACTOR_SRC_ALPHA;
        case 3: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case 4: return VK_BLEND_FACTOR_DST_ALPHA;
        case 5: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        case 6: { /* 2*src alpha: exact on the src side (shader premultiplies rgb) */
            if (src_side) { *premul = F_SA2X; return VK_BLEND_FACTOR_ONE; }
            /* dst side: the shader's second output carries min(1, 2*alpha) (dual-source
             * blending); without the feature, halved (the vortex in the finale washed out) */
            extern int sdl3vk_dual_src;
            return sdl3vk_dual_src ? VK_BLEND_FACTOR_SRC1_ALPHA : VK_BLEND_FACTOR_SRC_ALPHA;
        }
        case 7: {
            if (src_side) { *premul = F_SA2XI; return VK_BLEND_FACTOR_ONE; }
            extern int sdl3vk_dual_src;
            return sdl3vk_dual_src ? VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        }
        case 8: return VK_BLEND_FACTOR_DST_ALPHA;              /* 2*dst alpha approx */
        case 9: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        default:
            if ((fixed & 0xFFFFFF) == 0)        return VK_BLEND_FACTOR_ZERO;
            if ((fixed & 0xFFFFFF) == 0xFFFFFF) return VK_BLEND_FACTOR_ONE;
            *need_const = 1;
            return VK_BLEND_FACTOR_CONSTANT_COLOR;
    }
}

/* ---- glow buffer resolve ------------------------------------------------------------------
 * The game composites its glow buffer (a 128x64 4444 target read through a CLUT16 palette) over
 * the whole screen. Read in the composite's shader, every screen pixel did four palette reads of
 * the upscaled target: at 3x that one draw cost about a third of the GPU. glow_resolve turns the
 * buffer into a 1x RGBA image first (shaders/glow_resolve.frag: the palette entry at each 1x
 * block's centre, what the one-point read computed), and the composite samples that with plain
 * bilinear filtering. Interpolated replays re-resolve from the replayed buffer (FI_OP_GLOWRES). */
static VkImage s_gr_img; static VkDeviceMemory s_gr_mem; static VkImageView s_gr_view;
static VkDescriptorSet s_gr_set;
static VkRenderPass s_gr_rp; static VkFramebuffer s_gr_fb; static VkPipeline s_gr_pipe;
static int s_gr_ok = 0;


static void glow_resolve_init(void) {
    if (!make_image(GR_W, GR_H, VK_FORMAT_R8G8B8A8_UNORM,
                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, &s_gr_img, &s_gr_mem)) return;
    if (!make_view(s_gr_img, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, &s_gr_view)) return;
    if (!(s_gr_set = make_descriptor(s_gr_view, s_smp_l, s_dpool_fix))) return;

    VkAttachmentDescription at = {0};
    at.format = VK_FORMAT_R8G8B8A8_UNORM; at.samples = VK_SAMPLE_COUNT_1_BIT;
    at.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; at.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    at.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; at.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    at.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED; at.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkAttachmentReference cref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub = {0};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1; sub.pColorAttachments = &cref;
    VkRenderPassCreateInfo rpc = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
    rpc.attachmentCount = 1; rpc.pAttachments = &at; rpc.subpassCount = 1; rpc.pSubpasses = &sub;
    if (vkCreateRenderPass(s_dev, &rpc, NULL, &s_gr_rp) != VK_SUCCESS) return;
    VkFramebufferCreateInfo fbc = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
    fbc.renderPass = s_gr_rp; fbc.attachmentCount = 1; fbc.pAttachments = &s_gr_view;
    fbc.width = GR_W; fbc.height = GR_H; fbc.layers = 1;
    if (vkCreateFramebuffer(s_dev, &fbc, NULL, &s_gr_fb) != VK_SUCCESS) return;

    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo smc = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    smc.codeSize = sizeof(k_gr_vert_spv); smc.pCode = k_gr_vert_spv;
    if (vkCreateShaderModule(s_dev, &smc, NULL, &vs) != VK_SUCCESS) return;
    smc.codeSize = sizeof(k_gr_frag_spv); smc.pCode = k_gr_frag_spv;
    if (vkCreateShaderModule(s_dev, &smc, NULL, &fs) != VK_SUCCESS) { vkDestroyShaderModule(s_dev, vs, NULL); return; }
    VkPipelineShaderStageCreateInfo st[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
    };
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;   st[0].module = vs; st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = fs; st[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vp.viewportCount = 1; vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba = {0};
    cba.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    cb.attachmentCount = 1; cb.pAttachments = &cba;
    VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dn = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dn.dynamicStateCount = 2; dn.pDynamicStates = dyn;
    VkGraphicsPipelineCreateInfo pci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    pci.stageCount = 2; pci.pStages = st;
    pci.pVertexInputState = &vi; pci.pInputAssemblyState = &ia; pci.pViewportState = &vp;
    pci.pRasterizationState = &rs; pci.pMultisampleState = &ms; pci.pColorBlendState = &cb;
    pci.pDynamicState = &dn; pci.layout = s_playout; pci.renderPass = s_gr_rp;
    const VkResult r = vkCreateGraphicsPipelines(s_dev, s_pcache, 1, &pci, NULL, &s_gr_pipe);
    vkDestroyShaderModule(s_dev, vs, NULL); vkDestroyShaderModule(s_dev, fs, NULL);
    if (r != VK_SUCCESS) { fprintf(stderr, "gegpu: glow resolve pipeline failed: %d\n", (int)r); return; }
    s_gr_ok = 1;
}

/* Record the resolve of `src` (its 1x texels 0..w-1 x 0..h-1, palette state in pc) into the
 * resolve image. Leaves the resolve image SHADER_READ_ONLY. */
static void glow_resolve_record(VkCommandBuffer cmd, VkImage src, VkImageLayout *src_layout,
                                VkDescriptorSet src_set, const PushPC *pc, uint32_t w, uint32_t h) {
    to_layout(cmd, src, VK_IMAGE_ASPECT_COLOR_BIT, src_layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    pass_barrier(cmd);
    VkRenderPassBeginInfo rbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    rbi.renderPass = s_gr_rp; rbi.framebuffer = s_gr_fb;
    rbi.renderArea.extent.width = w; rbi.renderArea.extent.height = h;
    vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport v = { 0, 0, (float)w, (float)h, 0.0f, 1.0f };
    vkCmdSetViewport(cmd, 0, 1, &v);
    vkCmdSetScissor(cmd, 0, 1, &rbi.renderArea);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_gr_pipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_playout, 0, 1, &src_set, 0, NULL);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_playout, 1, 1, &s_clut_set, 0, NULL);
    vkCmdPushConstants(cmd, s_playout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(*pc), pc);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd);
}

/* Build pipeline key + push constants for the current GE state. Always succeeds. */
static void build_state(int persp, int sprite, Batch *b) {
    GeState *g = s_ge;
    PipeKey *k = &b->key;
    memset(b, 0, sizeof(*b));

    int clear = g->clear;
    int premul = 0;

    /* scissor, clamped to the drawable region */
    int sx1 = g->scis_x1 > 0 ? g->scis_x1 : 0, sy1 = g->scis_y1 > 0 ? g->scis_y1 : 0;
    int ws_x2 = DRAW_W - 1;
    if (g->ws_clip) {   /* widescreen: a squeezed flat draw stays inside the PSP screen's area */
        extern float g_ge_ws;
        /* the PSP screen [0, 480) squeezed around the draw's anchor */
        const float s = 1.0f / g_ge_ws, a = g->ws_anchor;
        const int x1 = (int)(a - a * s + 0.5f), x2 = (int)(a + (480.0f - a) * s + 0.5f);
        if (sx1 < x1) sx1 = x1;
        ws_x2 = x2 - 1;
    }
    int sx2 = g->scis_x2 < ws_x2 ? g->scis_x2 : ws_x2;
    int sy2 = g->scis_y2 < FB_H - 1 ? g->scis_y2 : FB_H - 1;
    if (sx1 > sx2 || sy1 > sy2) { b->sw = 0; return; }   /* nothing drawable */
    b->sx = sx1; b->sy = sy1; b->sw = sx2 - sx1 + 1; b->sh = sy2 - sy1 + 1;

    int stencil_flag = 0;                  /* F_STENCIL: alpha output = stencil value */
    /* color write mask (partial-byte masks approximate: >= 0x80 disables the channel) */
    if (clear) {
        k->cmask = ((g->clear_mode & 0x100) ? (VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                               VK_COLOR_COMPONENT_B_BIT) : 0)
                 | ((g->clear_mode & 0x200) ? VK_COLOR_COMPONENT_A_BIT : 0);
    } else {
        uint32_t mr = g->mask_rgb & 0xFF, mg = (g->mask_rgb >> 8) & 0xFF, mb = (g->mask_rgb >> 16) & 0xFF;
        uint32_t ma = (uint32_t)g->mask_alpha & 0xFF;
        k->cmask = (mr >= 0x80 ? 0 : VK_COLOR_COMPONENT_R_BIT) | (mg >= 0x80 ? 0 : VK_COLOR_COMPONENT_G_BIT)
                 | (mb >= 0x80 ? 0 : VK_COLOR_COMPONENT_B_BIT) | (ma >= 0x80 ? 0 : VK_COLOR_COMPONENT_A_BIT);
        /* Framebuffer alpha is the stencil buffer: outside clear mode only stencil ops change
         * it (PPSSPP's software renderer: new_color |= stencil << 24), never the fragment's
         * alpha or blending. With the stencil test off it stays as it was. SR_ALPHAWRITE=1
         * restores the old behaviour (blended alpha written). */
        static int aw = -1;
        if (aw < 0) aw = getenv("SR_ALPHAWRITE") ? 1 : 0;
        static int am = -1;   /* SR_ALPHAMASK_MODE (bisecting): 0 all targets, 1 display only, 2 others only */
        if (am < 0) { const char *e = getenv("SR_ALPHAMASK_MODE"); am = e ? atoi(e) : 0; }
        const int disp = (g->fbp & 0xFFFFFF) < 0x110000;
        if (!g->stencil_enable && !aw && (am == 0 || (am == 1 && disp) || (am == 2 && !disp)))
            k->cmask &= (uint8_t)~VK_COLOR_COMPONENT_A_BIT;
        /* Stencil test on: the stencil value is the alpha channel. The op for passing pixels
         * decides what is written: REPLACE -> ref, ZERO -> 0 (the shader outputs it as alpha,
         * blending leaves alpha alone), KEEP -> nothing. This game only uses func ALWAYS with
         * REPLACE (ref 0) while drawing 3D. Not emulated: other test functions (there is no
         * stencil buffer to test against), INVERT/INCR/DECR (need the old value: kept as is),
         * and the zfail op (depth-failed pixels keep their alpha). */
        static int nsa = -1;  /* SR_NOSTENCILALPHA=1 (bisecting): stencil test on keeps blended alpha */
        if (nsa < 0) nsa = getenv("SR_NOSTENCILALPHA") ? 1 : 0;
        if (g->stencil_enable && !aw && !nsa) {
            const uint32_t func = g->stencil_test & 7, ref = (g->stencil_test >> 8) & 0xFF;
            const uint32_t zpass = (g->stencil_op >> 16) & 7;
            static int warned = 0;
            if ((func != 1 || zpass > 2) && warned < 8) {
                warned++;
                fprintf(stderr, "GE stencil: func %u ref %02x ops %06x - approximated (alpha kept)\n",
                        func, ref, g->stencil_op & 0xFFFFFF);
            }
            if (zpass == 2 || zpass == 1) {
                stencil_flag = F_STENCIL;
                b->pc.texenv[3] = (float)(zpass == 2 ? ref : 0) / 255.0f;
                k->arepl = 1;
            } else k->cmask &= (uint8_t)~VK_COLOR_COMPONENT_A_BIT;
        }
    }

    /* blending */
    b->bconst[3] = 1.0f;
    if (!clear && g->blend_enable) {
        uint32_t eq = (g->blend_mode >> 8) & 7;
        int nc_a = 0, nc_b = 0;
        int sf = map_factor(g->blend_mode & 0xF, 1, g->blend_fixa, &nc_a, &premul);
        int df = map_factor((g->blend_mode >> 4) & 0xF, 0, g->blend_fixb, &nc_b, &premul);
        if (nc_a && nc_b && (g->blend_fixa & 0xFFFFFF) != (g->blend_fixb & 0xFFFFFF)) {
            /* one constant register in VK: keep src exact, round dst to ZERO/ONE */
            uint32_t fb_ = g->blend_fixb;
            uint32_t lum = (fb_ & 0xFF) + ((fb_ >> 8) & 0xFF) + ((fb_ >> 16) & 0xFF);
            df = lum >= 384 ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ZERO;
            nc_b = 0;
        }
        {   /* SR_BLENDLOG: report each approximated blend setup once */
            static int bl = -1; static uint32_t seen[64]; static int nseen = 0;
            if (bl < 0) bl = getenv("SR_BLENDLOG") ? 1 : 0;
            const uint32_t fa = g->blend_mode & 0xF, fb = (g->blend_mode >> 4) & 0xF;
            extern int sdl3vk_dual_src;   /* doubled SRC alpha on the dst side is exact with dual-source blending */
            const char *why = eq >= 3 ? "min/max/absdiff equation" : (((fb == 6 || fb == 7) && !sdl3vk_dual_src) || fa == 8 || fa == 9 || fb == 8 || fb == 9)
                              ? "doubled alpha factor" : (fa >= 10 && fb >= 10 && (g->blend_fixa & 0xFFFFFF) != (g->blend_fixb & 0xFFFFFF)
                                 && (g->blend_fixb & 0xFFFFFF) != 0 && (g->blend_fixb & 0xFFFFFF) != 0xFFFFFF) ? "two FIX constants" : NULL;
            const uint32_t key = g->blend_mode ^ (g->blend_fixa * 31) ^ (g->blend_fixb * 131);
            int known = 0;
            for (int i = 0; i < nseen; i++) if (seen[i] == key) known = 1;
            if (bl && why && !known && nseen < 64) {
                seen[nseen++] = key;
                fprintf(stderr, "BLEND approx (%s): mode=%06x fixa=%06x fixb=%06x tex=%d fb=%06x\n", why, g->blend_mode,
                        g->blend_fixa & 0xFFFFFF, g->blend_fixb & 0xFFFFFF, g->tex_enable, g->fbp);
            }
        }
        uint32_t fixed = nc_a ? g->blend_fixa : g->blend_fixb;
        b->bconst[0] = (float)(fixed & 0xFF) / 255.0f;
        b->bconst[1] = (float)((fixed >> 8) & 0xFF) / 255.0f;
        b->bconst[2] = (float)((fixed >> 16) & 0xFF) / 255.0f;
        k->blend_on = 1;
        k->srcf = (uint8_t)sf; k->dstf = (uint8_t)df;
        switch (eq) {
            case 1:  k->eq = VK_BLEND_OP_SUBTRACT; break;
            case 2:  k->eq = VK_BLEND_OP_REVERSE_SUBTRACT; break;
            case 3:  k->eq = VK_BLEND_OP_MIN; break;          /* factors ignored: approx */
            case 4:  k->eq = VK_BLEND_OP_MAX; break;
            case 5:  k->eq = VK_BLEND_OP_SUBTRACT; break;     /* absdiff: approx */
            default: k->eq = VK_BLEND_OP_ADD; break;
        }
    }

    /* depth */
    static const uint8_t zmap[8] = {
        VK_COMPARE_OP_NEVER, VK_COMPARE_OP_ALWAYS, VK_COMPARE_OP_EQUAL, VK_COMPARE_OP_NOT_EQUAL,
        VK_COMPARE_OP_LESS, VK_COMPARE_OP_LESS_OR_EQUAL, VK_COMPARE_OP_GREATER, VK_COMPARE_OP_GREATER_OR_EQUAL,
    };
    if (clear) {
        /* clear mode (sprites AND triangles): bit 10 = unconditional depth fill, no test */
        k->ztest = k->zwrite = (g->clear_mode & 0x400) ? 1 : 0;
        k->zfunc = VK_COMPARE_OP_ALWAYS;
    } else {
        k->ztest = g->ztest_enable ? 1 : 0;
        k->zwrite = (k->ztest && !g->zwrite_disable) ? 1 : 0;
        k->zfunc = k->ztest ? zmap[g->ztest & 7] : VK_COMPARE_OP_ALWAYS;
    }

    /* culling: draw_prim already reordered vertices; rasterizer keeps positive winding */
    k->cull = (!sprite && g->cull_enable && !clear) ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;

    /* fragment config */
    int textured = g->tex_enable && !clear && g->tex_addr;
    if (k->arepl && k->blend_on) {          /* see pipe_create: the shader alpha feeds the blend */
        if (b->pc.texenv[3] == 0.0f) k->arepl = 2;
        else { k->arepl = 0; k->cmask &= (uint8_t)~VK_COLOR_COMPONENT_A_BIT; }   /* nonzero ref: not seen; keep */
        stencil_flag = 0;
    }
    int flags = premul | stencil_flag;
    if (clear) flags |= F_CLEAR;
    if (persp && !(clear && sprite)) flags |= F_PERSP;   /* minz/maxz discard */
    if (persp && g->fog_enable && !clear) flags |= F_FOG;
    b->pc.texsize[0] = b->pc.texsize[1] = 1.0f;
    if (textured) {
        flags |= F_TEX;
        if (g->tex_func & 0x100)   flags |= F_RGBA;
        if (g->tex_func & 0x10000) flags |= F_DBL;
        if (!tex_linear(g)) flags |= F_NEAREST;
        b->pc.texsize[0] = (float)g->tex_w;
        b->pc.texsize[1] = (float)g->tex_h;
    }
    b->pc.cfg[1] = (!clear && g->atest_enable) ? (int32_t)g->atest : 1 /* func ALWAYS */;
    b->pc.cfg[2] = (int32_t)g->minz;
    b->pc.cfg[3] = (int32_t)g->maxz;
    b->pc.texenv[0] = (float)(g->tex_env & 0xFF) / 255.0f;
    b->pc.texenv[1] = (float)((g->tex_env >> 8) & 0xFF) / 255.0f;
    b->pc.texenv[2] = (float)((g->tex_env >> 16) & 0xFF) / 255.0f;
    b->pc.fogcol[0] = (float)(g->fog_color & 0xFF) / 255.0f;
    b->pc.fogcol[1] = (float)((g->fog_color >> 8) & 0xFF) / 255.0f;
    b->pc.fogcol[2] = (float)((g->fog_color >> 16) & 0xFF) / 255.0f;

    /* texture binding: a render target sampled directly (render-to-texture), or the
     * RAM-texture cache, or white for untextured */
    b->dset = s_white_set;
    if (textured) {
        Target *src = NULL;
        if ((g->tex_addr & 0x0F000000u) == 0x04000000u) {
            uint32_t ta = g->tex_addr & 0x001FFFFFu;
            /* A target starting exactly at the texture wins over one whose rows merely run over
             * that address: the Overdive effects read the 8888 target at 0x156000, which lies in
             * the range of the 4444 target at 0x154000; taking that one sent the draw down the
             * slow path to stale VRAM (issue #11: pink scanlines, noise at the screen edge). */
            for (int i = 0; i < MAX_TGT && !src; i++)
                if (tgt_live(&s_tgts[i]) && s_tgts[i].fba == ta) src = &s_tgts[i];
            for (int i = 0; i < MAX_TGT && !src; i++) {
                Target *ti = &s_tgts[i];
                if (tgt_live(ti) && ta >= ti->fba && ta < ti->fba + tgt_len(ti)) src = ti;
            }
        }
        if (src) {
            static int nortt = -1;
            if (nortt < 0) { const char *nv = getenv("SR_GPU_NORTT");
                             nortt = (nv && nv[0] && strcmp(nv, "0") != 0) ? 1 : 0; }
            int linear = (g->tex_filter & 1) || ((g->tex_filter >> 8) & 1);
            uint32_t bpp_s = src->fmt == 3 ? 4 : 2;
            uint32_t toff = (g->tex_addr & 0x001FFFFFu) - src->fba;
            s_cnt_rtt++;
            /* GPU-direct: bind the target image, addressing any pixel-aligned sub-rect
             * through the texel offset in texsize.zw — no readback, no CPU decode.
             * tex_fmt must EQUAL the target's psm: reinterpreting one 16-bit format as
             * another scrambles channels/alpha and must go through VRAM pack/unpack.
             * SR_GPU_NORTT=1 forces the readback path for all draws (debug bisect). */
            /* A target read through a palette of the same texel width ("depal": CLUT32 over
             * an 8888 buffer, CLUT16 over a 16-bit one) also stays on the GPU: the shader
             * rebuilds the raw texel and looks it up in a palette row (clut_row_get). */
            int depal = (g->tex_fmt == 7 && src->fmt == 3) || (g->tex_fmt == 6 && src->fmt != 3);
            /* A depal read may also use a different row width than the target was rendered
             * with (the Overdive effect renders 128 wide and reads the same bytes 64 wide):
             * the shader then maps each texel through its linear VRAM offset (depal[3]). */
            const int remap = depal && g->tex_bufw && g->tex_bufw != src->stride;
            if (!nortt && (g->tex_fmt == src->fmt || depal) && !g->tex_swizzle &&
                (g->tex_bufw == src->stride || g->tex_bufw == 0 || remap) && (toff % bpp_s) == 0) {
                uint32_t pix = toff / bpp_s;
                /* The glow buffer (a 128-wide target the game blurs the frame into) holds about
                 * 128x72 texels at 1x and is stretched over the screen, which makes the glow soft.
                 * At a higher internal resolution it kept the scale's detail, so the glow came
                 * back as a sharp copy of the picture a few pixels off: ghosting (issue #21).
                 * Its reads average a scale x scale block (psp.frag F_LOWRES), as at 1x. */
                {   /* SR_RTTLOG=1: render-target reads (which effect reads what) */
                    static int rl = -1, nr = 0; if (rl < 0) rl = getenv("SR_RTTLOG") ? 1 : 0;
                    if (rl && nr < 400) { nr++;
                        fprintf(stderr, "RTT read: tgt %06x stride %u fmt %u | tex %06x %ux%u fmt %u lin %d depal %d through %d -> fb %06x\n",
                                (unsigned)src->fba, (unsigned)src->stride, (unsigned)src->fmt, (unsigned)(g->tex_addr & 0x1FFFFFu),
                                (unsigned)g->tex_w, (unsigned)g->tex_h, (unsigned)g->tex_fmt, linear, depal, persp, sprite,
                                (unsigned)(s_cur ? s_cur->fba : 0)); } }
                { extern uint32_t g_ge_glow_buf;
                  static int sharp = -1; if (sharp < 0) sharp = getenv("SR_GLOWSHARP") ? 1 : 0;   /* A/B tests */
                  if (s_sc > 1 && !sharp && !remap && linear && g_ge_glow_buf && src->fba == (g_ge_glow_buf & 0x001FFFFFu)) {
                      flags |= F_LOWRES;
                      if (g_glow_taps != 4) flags |= F_LOWRES1;   /* also the fallback when the resolve cannot run */
                      static int n = 0;
                      if (n++ < 3) fprintf(stderr, "gegpu: glow buffer read softened (%ux%u, scale %d)\n", (unsigned)g->tex_w, (unsigned)g->tex_h, s_sc);
                  } }
                if (depal) {
                    flags |= F_DEPAL;
                    b->pc.depal[0] = (int32_t)(src->fmt | ((g->clut_fmt & 3) << 4) | (linear << 8)
                                               | (src->stride << 12));
                    b->pc.depal[1] = (int32_t)(((g->clut_fmt >> 2) & 0x1F) | (((g->clut_fmt >> 8) & 0xFF) << 8)
                                               | ((((g->clut_fmt >> 16) & 0x1F) << 4) << 16));
                    b->pc.depal[2] = clut_row_get();
                    b->pc.depal[3] = remap ? (int32_t)g->tex_bufw : 0;
                    s_cnt_depal++;
                }
                if (src == s_cur) {
                    /* feedback loop: sample a snapshot copy; reuse the previous snapshot
                     * while nothing new has rendered into the target */
                    if (s_nbatch) submit_pending();
                    uint32_t need_w, need_h;
                    snap_extent(src, pix, g->tex_bufw ? g->tex_bufw : src->stride, g->tex_h, &need_w, &need_h);
                    if (s_snap_src != src || s_snap_srcgen != src->render_gen || need_w > s_snap_w || need_h > s_snap_h) {
                        if (cmd_begin()) {
                            to_layout(s_cmd, src->img, VK_IMAGE_ASPECT_COLOR_BIT, &src->layout,
                                      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
                            to_layout(s_cmd, s_snapimg, VK_IMAGE_ASPECT_COLOR_BIT, &s_snap_layout,
                                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                            VkImageCopy ic = {0};
                            ic.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                            ic.srcSubresource.layerCount = 1;
                            ic.dstSubresource = ic.srcSubresource;
                            ic.extent.width = need_w; ic.extent.height = need_h; ic.extent.depth = 1;
                            vkCmdCopyImage(s_cmd, src->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                           s_snapimg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
                            to_layout(s_cmd, s_snapimg, VK_IMAGE_ASPECT_COLOR_BIT, &s_snap_layout,
                                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                            to_layout(s_cmd, src->img, VK_IMAGE_ASPECT_COLOR_BIT, &src->layout,
                                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                            cmd_submit();
                        }
                        s_snap_src = src;
                        s_snap_srcgen = src->render_gen;
                        s_snap_w = need_w; s_snap_h = need_h;
                        s_cnt_snap++;
                        if (s_fi_on && s_fi_ok) {
                            if (s_fi_nops < FI_MAX_OPS) {
                                FiOp *op = &s_fi_ops[s_fi_nops++];
                                op->type = FI_OP_SNAP; op->tgt = (int)(src - s_tgts); op->b0 = need_w; op->nb = need_h;
                            } else fi_invalidate();
                        }
                    }
                    b->dset = linear ? s_snap_l : s_snap_n;
                } else {
                    if (s_nbatch && src->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
                        submit_pending();
                    if (src->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && cmd_begin()) {
                        to_layout(s_cmd, src->img, VK_IMAGE_ASPECT_COLOR_BIT, &src->layout,
                                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                        cmd_submit();
                    }
                    b->dset = linear ? src->set_l : src->set_n;
                }
                /* texel coords map 1:1 onto the 512x272 image, shifted by the sub-rect */
                b->pc.texsize[0] = (float)FB_W;
                b->pc.texsize[1] = (float)FB_H;
                b->pc.texsize[2] = (float)(pix % src->stride);
                b->pc.texsize[3] = (float)(pix / src->stride);
                /* the glow buffer read at low resolution: resolve it once (glow_resolve), then
                 * sample the 1x result. Region: the texels the read reaches (+1 for bilinear). */
                const uint32_t gw = pix % src->stride + g->tex_w + 1, gh = pix / src->stride + g->tex_h + 1;
                if (g_glow_taps == 5 && s_gr_ok && (flags & F_LOWRES) && (flags & F_DEPAL) && !remap &&
                    src != s_cur && gw <= GR_W && gh <= GR_H && g->tex_w && g->tex_h) {
                    if (s_nbatch && s_gr_inuse) submit_pending();   /* they read the previous resolve */
                    if (cmd_begin()) {
                        glow_resolve_record(s_cmd, src->img, &src->layout, src->set_n, &b->pc, gw, gh);
                        cmd_submit();
                    }
                    if (s_fi_on && s_fi_ok) {
                        if (s_fi_nops < FI_MAX_OPS) {
                            const int o = s_fi_nops++;
                            FiOp *op = &s_fi_ops[o];
                            op->type = FI_OP_GLOWRES; op->tgt = (int)(src - s_tgts); op->b0 = gw; op->nb = gh;
                            s_fi_oppc[o] = b->pc;
                        } else fi_invalidate();
                    }
                    flags &= ~(uint32_t)(F_DEPAL | F_LOWRES | F_LOWRES1);
                    b->dset = s_gr_set;
                    b->pc.texsize[0] = (float)GR_W;
                    b->pc.texsize[1] = (float)GR_H;
                    s_gr_inuse = 1;
                }
            } else {
                /* incompatible stride/format reinterpretation: VRAM + decoder (rare) */
                static int nlog = 0;
                if (nlog < 30) {
                    nlog++;
                    fprintf(stderr, "RTT slow: tex=%06x fmt=%u swz=%u bufw=%u %ux%u | tgt fba=%06x fmt=%u stride=%u cur=%d\n",
                            (unsigned)(g->tex_addr & 0x1FFFFFu), (unsigned)g->tex_fmt, (unsigned)g->tex_swizzle,
                            (unsigned)g->tex_bufw, (unsigned)g->tex_w, (unsigned)g->tex_h,
                            (unsigned)src->fba, (unsigned)src->fmt, (unsigned)src->stride, src == s_cur);
                }
                target_readback(src);
                readback_under_texture(g, src);
                b->dset = tex_get();
            }
        } else {
            if ((g->tex_addr & 0x0F000000u) == 0x04000000u) readback_under_texture(g, NULL);
            b->dset = tex_get();
        }
    }
    b->pc.cfg[0] = (int32_t)((g->tex_func & 7) | ((uint32_t)flags << 8));
    /* the shader variant: exactly these flags (+ 4096 alpha test on) and texture function */
    if (g_spec_off) { b->key.spec = 0xFFFF; b->key.tfunc = 0xFF; }
    else {
        b->key.spec = (uint16_t)((flags & 0x2FFF) | ((b->pc.cfg[1] & 7) != 1 ? 4096 : 0));
        b->key.tfunc = (flags & F_TEX) ? (uint8_t)(g->tex_func & 7) : 0;
    }
}

/* ---- built-state template (state rebuilt per CHANGE, not per primitive) ------------------ */

typedef struct {
    uint32_t clear, clear_mode;
    int blend_enable; uint32_t blend_mode, fixa, fixb;
    uint32_t mask_rgb; int mask_alpha;
    int scis[4];
    int ztest_enable, zwrite_disable; uint32_t ztest, minz, maxz;
    int cull_enable; uint32_t cull;
    int tex_enable; uint32_t tex_addr, tex_bufw, tex_fmt, tex_wrap, tex_func, tex_env, tex_filter;
    int tex_w, tex_h; int tex_swizzle;
    uint32_t clut_fmt, clut_gen;
    int atest_enable; uint32_t atest;
    int fog_enable; uint32_t fog_color;
    int persp, sprite;
    uint32_t flushgen;
} StateSnap;
static StateSnap s_snapst;
static Batch     s_tmpl;
static int       s_tmpl_ok = 0;

static void snap_fill(StateSnap *o, int persp, int sprite) {
    GeState *g = s_ge;
    memset(o, 0, sizeof(*o));
    o->clear = (uint32_t)g->clear; o->clear_mode = g->clear_mode;
    o->blend_enable = g->blend_enable; o->blend_mode = g->blend_mode;
    o->fixa = g->blend_fixa; o->fixb = g->blend_fixb;
    o->mask_rgb = g->mask_rgb; o->mask_alpha = g->mask_alpha;
    o->scis[0] = g->scis_x1; o->scis[1] = g->scis_y1; o->scis[2] = g->scis_x2; o->scis[3] = g->scis_y2;
    o->ztest_enable = g->ztest_enable; o->zwrite_disable = g->zwrite_disable;
    o->ztest = g->ztest; o->minz = g->minz; o->maxz = g->maxz;
    o->cull_enable = g->cull_enable; o->cull = g->cull;
    o->tex_enable = g->tex_enable; o->tex_addr = g->tex_addr; o->tex_bufw = g->tex_bufw;
    o->tex_fmt = g->tex_fmt; o->tex_wrap = g->tex_wrap; o->tex_func = g->tex_func;
    o->tex_env = g->tex_env; o->tex_filter = g->tex_filter;
    o->tex_w = g->tex_w; o->tex_h = g->tex_h; o->tex_swizzle = g->tex_swizzle;
    o->clut_fmt = g->clut_fmt; o->clut_gen = g->clut_gen;
    o->atest_enable = g->atest_enable; o->atest = g->atest;
    o->fog_enable = g->fog_enable; o->fog_color = g->fog_color;
    o->persp = persp; o->sprite = sprite;
    o->flushgen = s_flushgen;
}

static void state_get(int persp, int sprite, Batch *out) {
    StateSnap sn; snap_fill(&sn, persp, sprite);
    if (s_tmpl_ok && !memcmp(&sn, &s_snapst, sizeof(sn))) { *out = s_tmpl; return; }
    begin_target();                       /* build_state may bind sibling targets */
    build_state(persp, sprite, &s_tmpl);
    snap_fill(&s_snapst, persp, sprite);  /* re-fill: build_state may have submitted */
    s_tmpl_ok = 1;
    *out = s_tmpl;
}

static void append(Batch *b, uint32_t first, uint32_t count) {
    if (b->sw <= 0 || count == 0) return;
    b->draw = s_fi_draw;                  /* interpolation needs one draw's matrices per batch */
    if (s_nbatch) {
        Batch *last = &s_batch[s_nbatch - 1];
        if (last->first + last->count == first && last->draw == b->draw &&
            !memcmp(&last->key, &b->key, sizeof(b->key)) &&
            last->sx == b->sx && last->sy == b->sy && last->sw == b->sw && last->sh == b->sh &&
            !memcmp(last->bconst, b->bconst, sizeof(b->bconst)) &&
            !memcmp(&last->pc, &b->pc, sizeof(b->pc)) && last->dset == b->dset) {
            last->count += count;
            return;
        }
    }
    b->first = first; b->count = count;
    s_batch[s_nbatch++] = *b;
}

static void ensure_room(uint32_t verts) {
    if (s_nbatch >= MAX_BATCH - 1) submit_pending();
    if (s_nverts + verts > MAX_VERTS) {
        /* vertex ring full: submissions in flight may still read the start of the buffer */
        submit_pending();
        gpu_idle();
        s_nverts = 0;
        fi_invalidate();                  /* this frame's earlier vertices are overwritten */
    }
}

/* ---- primitive hooks ---------------------------------------------------------------------- */

static int hook_tri(const GeVtx *A, const GeVtx *B, const GeVtx *C, int persp) {
    if (!s_ready) return 0;
    static int nocull = -1;
    if (nocull < 0) nocull = getenv("SR_NOCULL") ? 1 : 0;
    Batch b;
    state_get(persp, 0, &b);
    if (nocull) b.key.cull = VK_CULL_MODE_NONE;
    if (!begin_target()) return 1;        /* target alloc failed: drop draw, stay on GPU */
    ensure_room(3);
    uint32_t first = s_nverts;
    /* flat shading: provoking vertex is the LAST one on the PSP; clear triangles always
     * use C's color (raster_tri clear branch) */
    int flat = !s_ge->shade_gouraud || s_ge->clear;
    const GeVtx *ca = flat ? C : A;
    const GeVtx *cb = flat ? C : B;
    const int pv = s_draw_has_prev;        /* skinned draw: vertices carry last frame's position */
    s_put_prev = pv ? A : NULL;
    put_vert(A->x, A->y, A->z, A->rw, A->u, A->v, A->fog, ca->r, ca->g, ca->b, ca->a);
    s_put_prev = pv ? B : NULL;
    put_vert(B->x, B->y, B->z, B->rw, B->u, B->v, B->fog, cb->r, cb->g, cb->b, cb->a);
    s_put_prev = pv ? C : NULL;
    put_vert(C->x, C->y, C->z, C->rw, C->u, C->v, C->fog, C->r, C->g, C->b, C->a);
    append(&b, first, 3);
    s_cnt_tri++;
    return 1;
}

/* SR_GPU_SKIPTEX=<hex vram offset>: drop textured draws sampling that address (bisect a
 * post-effect pass without touching the game). */
static int skip_draw(void) {
    static long skip = -2;
    if (skip == -2) { const char *e = getenv("SR_GPU_SKIPTEX"); skip = e ? strtol(e, NULL, 16) : -1; }
    return skip >= 0 && s_ge->tex_enable && (long)(s_ge->tex_addr & 0x001FFFFFu) == skip;
}

static int hook_sprite(const GeVtx *p0, const GeVtx *p1, int persp) {
    if (!s_ready) return 0;
    if (skip_draw()) return 1;
    Batch b;
    state_get(persp, 1, &b);
    if (!begin_target()) return 1;

    float xa = floorf(fminf(p0->x, p1->x)), xb = floorf(fmaxf(p0->x, p1->x));
    float ya = floorf(fminf(p0->y, p1->y)), yb = floorf(fmaxf(p0->y, p1->y));
    if (xb <= xa || yb <= ya) return 1;

    float u0 = p0->u, v0 = p0->v, u1 = p1->u, v1 = p1->v;
    if (persp) {
        u0 = p0->u / (p0->rw != 0.0f ? p0->rw : 1.0f);
        v0 = p0->v / (p0->rw != 0.0f ? p0->rw : 1.0f);
        u1 = p1->u / (p1->rw != 0.0f ? p1->rw : 1.0f);
        v1 = p1->v / (p1->rw != 0.0f ? p1->rw : 1.0f);
    }
    /* The quad's corners carry the vertex UVs, so each pixel centre interpolates to
     * u0 + (x - xa + 0.5) * du: the same pixel-centre convention as triangles. */
    float ua = u0, ub = u1;
    float va = v0, vb = v1;

    float z = p1->z, fog = p1->fog;
    int r = p1->r, g = p1->g, bb_ = p1->b, a = p1->a;

    ensure_room(6);
    uint32_t first = s_nverts;
    put_vert(xa, ya, z, 1.0f, ua, va, fog, r, g, bb_, a);
    put_vert(xb, ya, z, 1.0f, ub, va, fog, r, g, bb_, a);
    put_vert(xa, yb, z, 1.0f, ua, vb, fog, r, g, bb_, a);
    put_vert(xb, ya, z, 1.0f, ub, va, fog, r, g, bb_, a);
    put_vert(xb, yb, z, 1.0f, ub, vb, fog, r, g, bb_, a);
    put_vert(xa, yb, z, 1.0f, ua, vb, fog, r, g, bb_, a);
    append(&b, first, 6);
    s_cnt_spr++;
    return 1;
}

/* Lines as 1-pixel-wide quads (the software DDA's pixel set, approximately). */
static int hook_line(const GeVtx *A, const GeVtx *B, int persp) {
    if (!s_ready) return 0;
    Batch b;
    state_get(persp, 1, &b);              /* sprite semantics: no culling */
    if (!begin_target()) return 1;

    float dx = B->x - A->x, dy = B->y - A->y;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 1e-6f) { dx = 1.0f; dy = 0.0f; len = 1.0f; }
    float nx = -dy / len * 0.5f, ny = dx / len * 0.5f;   /* half-width perpendicular */
    float ex = dx / len * 0.5f, ey = dy / len * 0.5f;    /* endpoint extension */
    float ax = A->x + 0.5f, ay = A->y + 0.5f;            /* DDA truncates; sample centers */
    float bx = B->x + 0.5f, by = B->y + 0.5f;

    /* flat shading uses B (the provoking vertex) */
    int flat = !s_ge->shade_gouraud;
    const GeVtx *cA = flat ? B : A;

    ensure_room(6);
    uint32_t first = s_nverts;
    put_vert(ax - ex - nx, ay - ey - ny, A->z, A->rw, A->u, A->v, A->fog, cA->r, cA->g, cA->b, cA->a);
    put_vert(ax - ex + nx, ay - ey + ny, A->z, A->rw, A->u, A->v, A->fog, cA->r, cA->g, cA->b, cA->a);
    put_vert(bx + ex - nx, by + ey - ny, B->z, B->rw, B->u, B->v, B->fog, B->r, B->g, B->b, B->a);
    put_vert(ax - ex + nx, ay - ey + ny, A->z, A->rw, A->u, A->v, A->fog, cA->r, cA->g, cA->b, cA->a);
    put_vert(bx + ex + nx, by + ey + ny, B->z, B->rw, B->u, B->v, B->fog, B->r, B->g, B->b, B->a);
    put_vert(bx + ex - nx, by + ey - ny, B->z, B->rw, B->u, B->v, B->fog, B->r, B->g, B->b, B->a);
    append(&b, first, 6);
    s_cnt_line++;
    return 1;
}

static int hook_point(const GeVtx *A, int persp) {
    if (!s_ready) return 0;
    Batch b;
    state_get(persp, 1, &b);
    if (!begin_target()) return 1;
    float x0 = floorf(A->x), y0 = floorf(A->y);
    ensure_room(6);
    uint32_t first = s_nverts;
    put_vert(x0,        y0,        A->z, A->rw, A->u, A->v, A->fog, A->r, A->g, A->b, A->a);
    put_vert(x0 + 1.0f, y0,        A->z, A->rw, A->u, A->v, A->fog, A->r, A->g, A->b, A->a);
    put_vert(x0,        y0 + 1.0f, A->z, A->rw, A->u, A->v, A->fog, A->r, A->g, A->b, A->a);
    put_vert(x0 + 1.0f, y0,        A->z, A->rw, A->u, A->v, A->fog, A->r, A->g, A->b, A->a);
    put_vert(x0 + 1.0f, y0 + 1.0f, A->z, A->rw, A->u, A->v, A->fog, A->r, A->g, A->b, A->a);
    put_vert(x0,        y0 + 1.0f, A->z, A->rw, A->u, A->v, A->fog, A->r, A->g, A->b, A->a);
    append(&b, first, 6);
    s_cnt_line++;
    return 1;
}

/* ---- CPU writes to VRAM (movie decode, DMA): invalidate overlapping targets --------------- */

static void hook_vram_dirty(uint32_t addr, uint32_t bytes) {
    if (!s_ready) return;
    if ((addr & 0x0F000000u) != 0x04000000u) return;
    uint32_t a0 = addr & 0x001FFFFFu;
    for (int i = 0; i < MAX_TGT; i++) {
        Target *t = &s_tgts[i];
        if (!t->used || !t->gpu_valid) continue;
        uint32_t bpp_t = t->fmt == 3 ? 4 : 2;
        uint32_t flen = t->stride * FB_H * bpp_t;
        if (a0 < t->fba + flen && t->fba < a0 + bytes) {
            if (t == s_cur && s_nbatch) submit_pending();
            t->gpu_valid = 0;             /* next use re-seeds from guest VRAM */
            s_cnt_dirty++;
        }
    }
}

/* CPU reads of VRAM (DMA memcpy source): materialize overlapping GPU-resident targets first. */
static void hook_vram_read(uint32_t addr, uint32_t bytes) {
    if (!s_ready) return;
    if ((addr & 0x0F000000u) != 0x04000000u) return;
    uint32_t a0 = addr & 0x001FFFFFu;
    int pending = 1;
    for (int i = 0; i < MAX_TGT; i++) {
        Target *t = &s_tgts[i];
        if (!tgt_live(t)) continue;
        if (a0 < t->fba + tgt_len(t) && t->fba < a0 + bytes) {
            if (pending) { submit_pending(); pending = 0; }
            target_readback(t);
        }
    }
}

/* ---- GE block transfer: GPU-side image blit ------------------------------------------------ */

/* Find the target whose address range contains VRAM offset `a` (gpu_valid not required). */
static Target *target_containing(uint32_t a) {
    for (int i = 0; i < MAX_TGT; i++) {
        Target *t = &s_tgts[i];
        if (!t->used || t->superseded) continue;
        uint32_t bpp_t = t->fmt == 3 ? 4 : 2;
        if (a >= t->fba && a < t->fba + t->stride * FB_H * bpp_t) return t;
    }
    return NULL;
}

/* Perform the block transfer as a vkCmdCopyImage between two framebuffer targets. Returns 1
 * on success (guest VRAM left stale for the destination, like any rendered-to target); 0
 * falls back to the CPU copy in ge.c (readback + memmove + dirty-invalidate). */
static int hook_xfer(uint32_t startdata) {
    if (!s_ready) return 0;
    uint32_t srcBase = (s_ge->xf_src & 0xFFFFF0u) | ((s_ge->xf_srcw & 0xFF0000u) << 8);
    uint32_t dstBase = (s_ge->xf_dst & 0xFFFFF0u) | ((s_ge->xf_dstw & 0xFF0000u) << 8);
    if ((srcBase & 0x0F000000u) != 0x04000000u || (dstBase & 0x0F000000u) != 0x04000000u)
        return 0;                                       /* RAM endpoint: CPU path */
    uint32_t srcStride = s_ge->xf_srcw & 0x7F8u;
    uint32_t dstStride = s_ge->xf_dstw & 0x7F8u;
    uint32_t bpp = (startdata & 1) ? 4 : 2;
    Target *src = target_containing(srcBase & 0x001FFFFFu);
    Target *dst = target_containing(dstBase & 0x001FFFFFu);
    if (!src || !dst || src == dst || !src->gpu_valid) return 0;
    uint32_t bpp_s = src->fmt == 3 ? 4 : 2;
    /* raw-byte copy must match the converted RGBA images texel-for-texel */
    if (src->fmt != dst->fmt || bpp_s != bpp) return 0;
    if (src->stride != srcStride || dst->stride != dstStride) return 0;
    uint32_t soff = ((srcBase & 0x001FFFFFu) - src->fba) / bpp;
    uint32_t doff = ((dstBase & 0x001FFFFFu) - dst->fba) / bpp;
    uint32_t sx = (s_ge->xf_spos & 0x3FFu) + soff % src->stride;
    uint32_t sy = ((s_ge->xf_spos >> 10) & 0x3FFu) + soff / src->stride;
    uint32_t dx = (s_ge->xf_dpos & 0x3FFu) + doff % dst->stride;
    uint32_t dy = ((s_ge->xf_dpos >> 10) & 0x3FFu) + doff / dst->stride;
    uint32_t w = (s_ge->xf_size & 0x3FFu) + 1, h = ((s_ge->xf_size >> 10) & 0x3FFu) + 1;
    if (sx + w > FB_W || dx + w > FB_W || sy + h > FB_H || dy + h > FB_H) return 0;
    if (!dst->gpu_valid && !target_upload(dst)) return 0;   /* seed rows we don't overwrite */
    if (s_nbatch && (s_cur == src || s_cur == dst)) submit_pending();
    if (!cmd_begin()) return 0;
    to_layout(s_cmd, src->img, VK_IMAGE_ASPECT_COLOR_BIT, &src->layout,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    to_layout(s_cmd, dst->img, VK_IMAGE_ASPECT_COLOR_BIT, &dst->layout,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy ic = {0};
    ic.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ic.srcSubresource.layerCount = 1;
    ic.dstSubresource = ic.srcSubresource;
    ic.srcOffset.x = (int32_t)(sx * s_sc); ic.srcOffset.y = (int32_t)(sy * s_sc);
    ic.dstOffset.x = (int32_t)(dx * s_sc); ic.dstOffset.y = (int32_t)(dy * s_sc);
    ic.extent.width = w * s_sc; ic.extent.height = h * s_sc; ic.extent.depth = 1;
    vkCmdCopyImage(s_cmd, src->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   dst->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
    to_layout(s_cmd, dst->img, VK_IMAGE_ASPECT_COLOR_BIT, &dst->layout,
              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (!cmd_submit()) return 0;
    dst->render_gen++;                       /* content changed (snapshot/present tracking) */
    if (dy + h > dst->used_h) dst->used_h = dy + h > FB_H ? FB_H : dy + h;
    dst->lru = s_lru++;
    s_cnt_xferblit++;
    fi_invalidate();                       /* target-to-target blits are not logged */
    return 1;
}

/* ---- GE sync points ------------------------------------------------------------------------ */

void gegpu_flush(const char *reason) {
    if (!s_ready) return;
    if (reason && strcmp(reason, "listend") == 0) { stats_tick(); return; }
    if (reason && strcmp(reason, "xfersrc") == 0) {
        /* GE block transfer is about to READ guest memory: materialize any GPU-resident
         * target overlapping the source rows into guest VRAM (the transfer itself runs on
         * the CPU in ge.c; the destination range is invalidated via vram_dirty after). */
        submit_pending();
        uint32_t srcBase = (s_ge->xf_src & 0xFFFFF0u) | ((s_ge->xf_srcw & 0xFF0000u) << 8);
        if ((srcBase & 0x0F000000u) != 0x04000000u) return;
        uint32_t srcStride = s_ge->xf_srcw & 0x7F8u;
        uint32_t srcY = (s_ge->xf_spos >> 10) & 0x3FFu;
        uint32_t h = ((s_ge->xf_size >> 10) & 0x3FFu) + 1;
        uint32_t a0 = srcBase & 0x001FFFFFu;
        uint32_t bytes = (srcY + h) * (srcStride ? srcStride : 512u) * 4u;  /* conservative */
        for (int i = 0; i < MAX_TGT; i++) {
            Target *t = &s_tgts[i];
            if (!tgt_live(t)) continue;
            if (a0 < t->fba + tgt_len(t) && t->fba < a0 + bytes)
                target_readback(t);
        }
        return;
    }
    if (reason && strcmp(reason, "syncall") == 0) {
        /* debug dumps: materialize every GPU-resident target into guest VRAM */
        submit_pending();
        for (int i = 0; i < MAX_TGT; i++)
            if (tgt_live(&s_tgts[i])) target_readback(&s_tgts[i]);
        return;
    }
    if (reason && strcmp(reason, "loadclut") == 0) {
        /* the CLUT loader is about to READ guest VRAM: materialize any target there */
        uint32_t ca = s_ge->clut_addr & 0x001FFFFFu;
        for (int i = 0; i < MAX_TGT; i++) {
            Target *t = &s_tgts[i];
            if (!tgt_live(t)) continue;
            if (ca < t->fba + tgt_len(t) && t->fba < ca + 2048)
                target_readback(t);
        }
        return;
    }
    submit_pending();
}

/* ---- frame interpolation: matching, reprojection, replay ------------------------------------ */

static uint32_t fi_hash(const uint32_t *k, int n) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) { h ^= k[i]; h *= 16777619u; h ^= h >> 15; }
    return h;
}

/* GE primitive start: register the draw in the frame table (3D only) and make it current. */
static void hook_draw_begin(const GeDrawInfo *d) {
    s_draw_has_prev = !d->through && d->has_prev;
    if (!s_fi_on || !s_fi_ok) { s_fi_draw = -1; return; }
    FiFrame *f = s_fi[s_fi_cur];
    if (d->through || f->nd >= FI_MAX_DRAWS) { s_fi_draw = -1; if (!d->through) fi_invalidate(); return; }
    /* occurrence of this key so far in the frame */
    uint32_t occ = 0;
    for (uint32_t i = fi_hash(d->key, 5) & (FI_HASH - 1);; i = (i + 1) & (FI_HASH - 1)) {
        FiOcc *o = &f->o[i];
        if (!o->n) { memcpy(o->k, d->key, sizeof(o->k)); o->n = 1; occ = 0; break; }
        if (!memcmp(o->k, d->key, sizeof(o->k))) { occ = o->n++; break; }
    }
    FiDraw *x = &f->d[f->nd];
    memcpy(x->m, d->m, sizeof(x->m)); memcpy(x->pv, d->pv, sizeof(x->pv));
    memcpy(x->vp, d->vp, sizeof(x->vp)); memcpy(x->off, d->off, sizeof(x->off));
    memcpy(x->key, d->key, sizeof(x->key)); x->occ = occ; x->has_prev = d->has_prev;
    uint32_t k6[6]; memcpy(k6, d->key, 5 * sizeof(uint32_t)); k6[5] = occ;
    for (uint32_t i = fi_hash(k6, 6) & (FI_HASH - 1);; i = (i + 1) & (FI_HASH - 1)) {
        FiSlot *sl = &f->h[i];
        if (sl->idx < 0) { memcpy(sl->k, k6, sizeof(k6)); sl->idx = f->nd; break; }
    }
    s_fi_draw = f->nd++;
}

static int fi_find(const FiFrame *f, const FiDraw *x) {
    uint32_t k6[6]; memcpy(k6, x->key, 5 * sizeof(uint32_t)); k6[5] = x->occ;
    for (uint32_t i = fi_hash(k6, 6) & (FI_HASH - 1);; i = (i + 1) & (FI_HASH - 1)) {
        const FiSlot *sl = &f->h[i];
        if (sl->idx < 0) return -1;
        if (!memcmp(sl->k, k6, sizeof(k6))) return sl->idx;
    }
}

/* How many draws with this key the frame has. */
static uint32_t fi_count(const FiFrame *f, const uint32_t *key) {
    for (uint32_t i = fi_hash(key, 5) & (FI_HASH - 1);; i = (i + 1) & (FI_HASH - 1)) {
        const FiOcc *o = &f->o[i];
        if (!o->n) return 0;
        if (!memcmp(o->k, key, sizeof(o->k))) return o->n;
    }
}
static int fi_origin(const float *m, float *o) {       /* where a draw's own origin lands (NDC) */
    if (fabsf(m[15]) < 1e-6f) return 0;
    o[0] = m[12] / m[15]; o[1] = m[13] / m[15];
    return 1;
}
/* The previous frame's draw for x. Draws with the same key are told apart by their order in the
 * frame, but when one of them comes or goes (a blinking "NEW" tag in a menu, issue #11) the
 * order shifts and each gets paired with its neighbour, so the in-between frame drew it halfway
 * to the other's place (scrolling the pause menu moved its rows by two). Take the nearest one
 * on screen instead (up to FI_NEAREST_MAX same-key draws), each
 * previous draw at most once; a draw with no free partner is not interpolated. */
#define FI_NEAREST_MAX 256   /* the pause menu draws 46 rows of text with one key */
static uint8_t s_fi_used[FI_MAX_DRAWS];
/* When the two frames have a different number of draws with this key (a letter of the Game
 * Over title blinking, issue #11), some draw has no true partner, and the nearest free one can
 * be the next letter over: then only a partner in practically the same place counts (the draw
 * is otherwise not moved). FI_SAME_POS is in NDC (2 = screen height): under a pixel at 1x; 0.02
 * still let the Game Over letters' little corner marks swap places. */
#define FI_SAME_POS 0.005f
static int fi_match(const FiFrame *f, const FiFrame *cur, const FiDraw *x) {
    const uint32_t n = fi_count(f, x->key);
    const int strict = n != fi_count(cur, x->key);
    float ox[2];
    const int have_o = fi_origin(x->m, ox);
    if (n == 0) return -1;
    if ((n == 1 && !strict) || n > FI_NEAREST_MAX || !have_o) {
        const int j = fi_find(f, x);
        if (j < 0 || s_fi_used[j]) return -1;
        if (strict && have_o) {
            float oj[2];
            if (!fi_origin(f->d[j].m, oj) || fabsf(oj[0] - ox[0]) + fabsf(oj[1] - ox[1]) > FI_SAME_POS) return -1;
        }
        s_fi_used[j] = 1;
        return j;
    }
    FiDraw q = *x;
    int best = -1; float bd = 1e30f;
    for (uint32_t k = 0; k < n; k++) {
        q.occ = k;
        const int j = fi_find(f, &q);
        if (j < 0 || s_fi_used[j]) continue;
        float oj[2];
        if (!fi_origin(f->d[j].m, oj)) continue;
        const float d = (oj[0] - ox[0]) * (oj[0] - ox[0]) + (oj[1] - ox[1]) * (oj[1] - ox[1]);
        if (d < bd) { bd = d; best = j; }
    }
    if (best >= 0 && strict && bd > FI_SAME_POS * FI_SAME_POS) best = -1;
    if (best >= 0) s_fi_used[best] = 1;
    return best;
}

static void fi_frame_clear(FiFrame *f) {
    f->nd = 0;
    for (int i = 0; i < FI_HASH; i++) { f->h[i].idx = -1; f->o[i].n = 0; }
}

/* 4x4 column-major inverse (Gauss-Jordan with partial pivoting). Returns 0 if singular. */
static int inv44(const float *m, float *o) {
    double a[4][8];
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) { a[r][c] = m[c * 4 + r]; a[r][c + 4] = r == c; }
    }
    for (int c = 0; c < 4; c++) {
        int p = c;
        for (int r = c + 1; r < 4; r++) if (fabs(a[r][c]) > fabs(a[p][c])) p = r;
        if (fabs(a[p][c]) < 1e-12) return 0;
        if (p != c) for (int k = 0; k < 8; k++) { double t = a[c][k]; a[c][k] = a[p][k]; a[p][k] = t; }
        const double iv = 1.0 / a[c][c];
        for (int k = 0; k < 8; k++) a[c][k] *= iv;
        for (int r = 0; r < 4; r++) if (r != c) {
            const double f = a[r][c];
            if (f != 0.0) for (int k = 0; k < 8; k++) a[r][k] -= f * a[c][k];
        }
    }
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) o[c * 4 + r] = (float)a[r][c + 4];
    return 1;
}
static void mul44(const float *a, const float *b, float *o) {
    for (int c = 0; c < 4; c++)
        for (int r = 0; r < 4; r++)
            o[c * 4 + r] = a[r] * b[c * 4] + a[4 + r] * b[c * 4 + 1] + a[8 + r] * b[c * 4 + 2] + a[12 + r] * b[c * 4 + 3];
}

/* The camera most draws of a frame use (its proj*view). */
static const float *fi_main_pv(const FiFrame *f) {
    int best = -1, bestn = 0;
    const int lim = f->nd < 64 ? f->nd : 64;          /* candidates from the first draws */
    for (int i = 0; i < lim; i++) {
        int n = 0;
        for (int j = 0; j < f->nd; j += (f->nd > 512 ? 4 : 1))
            if (!memcmp(f->d[j].pv, f->d[i].pv, sizeof(f->d[i].pv))) n++;
        if (n > bestn) { bestn = n; best = i; }
    }
    return best >= 0 ? f->d[best].pv : NULL;
}

/* Where a matrix sends a few points around the view, as a screen-scale distance: used to tell
 * smooth motion from a camera cut, where interpolating would show a meaningless in-between. */
static float fi_screen_jump(const float *pa, const float *pb) {
    float ia[16];
    if (!inv44(pa, ia)) return 1e9f;
    static const float probe[3][4] = { { 0, 0, 0.5f, 1 }, { 0.5f, 0.5f, 0.5f, 1 }, { -0.5f, -0.5f, 0.9f, 1 } };
    float worst = 0.0f;
    for (int k = 0; k < 3; k++) {
        /* a clip-space probe of frame a, back to world, into frame b */
        float c[4] = { probe[k][0], probe[k][1], probe[k][2], probe[k][3] }, w[4], cb[4];
        for (int r = 0; r < 4; r++) w[r] = ia[r] * c[0] + ia[4 + r] * c[1] + ia[8 + r] * c[2] + ia[12 + r] * c[3];
        for (int r = 0; r < 4; r++) cb[r] = pb[r] * w[0] + pb[4 + r] * w[1] + pb[8 + r] * w[2] + pb[12 + r] * w[3];
        if (cb[3] <= 1e-4f) return 1e9f;
        const float dx = cb[0] / cb[3] - c[0], dy = cb[1] / cb[3] - c[1];
        const float d = sqrtf(dx * dx + dy * dy);
        if (d > worst) worst = d;
    }
    return worst;                                      /* in NDC units (2 = screen width) */
}

/* Shadow targets: private images the interpolated frame is replayed into, one per target slot.
 * They share the real targets' depth buffers (the real frame is finished when they are used). */
typedef struct {
    VkImage img; VkDeviceMemory mem; VkImageView view; VkImageLayout layout;
    VkDescriptorSet set_n, set_l;
    VkFramebuffer fb; DepthEnt *fb_dep;
} Shadow;
static Shadow s_shadow[MAX_TGT];
static PushVS *s_fi_vs;                    /* per-draw reprojection for the replay */

static Shadow *shadow_get(int i) {
    Shadow *s = &s_shadow[i];
    Target *t = &s_tgts[i];
    if (!t->used || !t->dep) return NULL;
    if (!s->img) {
        if (!make_image(SW, SH, VK_FORMAT_R8G8B8A8_UNORM,
                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                        &s->img, &s->mem)) { s->img = VK_NULL_HANDLE; return NULL; }
        if (!make_view(s->img, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, &s->view)) return NULL;
        s->layout = VK_IMAGE_LAYOUT_UNDEFINED;
        s->set_n = make_descriptor(s->view, s_smp_n, s_dpool_fix);
        s->set_l = make_descriptor(s->view, s_smp_l, s_dpool_fix);
    }
    if (!s->fb || s->fb_dep != t->dep) {
        if (s->fb) vkDestroyFramebuffer(s_dev, s->fb, NULL);
        VkImageView views[2] = { s->view, t->dep->view };
        VkFramebufferCreateInfo fbc = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
        fbc.renderPass = s_rp; fbc.attachmentCount = 2; fbc.pAttachments = views;
        fbc.width = SW; fbc.height = SH; fbc.layers = 1;
        if (vkCreateFramebuffer(s_dev, &fbc, NULL, &s->fb) != VK_SUCCESS) { s->fb = VK_NULL_HANDLE; return NULL; }
        s->fb_dep = t->dep;
    }
    return s;
}

/* Record (into the open command buffer) a copy of target ti as it is now into its shadow, once
 * per frame: the starting point of the replay. Returns 0 if the shadow can't be made. */
static int fi_seed(int ti) {
    if (s_fi_seeded[ti]) return 1;
    Target *rt = &s_tgts[ti];
    Shadow *sh = shadow_get(ti);
    if (!sh || !rt->used) return 0;
    to_layout(s_cmd, rt->img, VK_IMAGE_ASPECT_COLOR_BIT, &rt->layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    to_layout(s_cmd, sh->img, VK_IMAGE_ASPECT_COLOR_BIT, &sh->layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy ic = {0};
    ic.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; ic.srcSubresource.layerCount = 1;
    ic.dstSubresource = ic.srcSubresource;
    ic.extent.width = SW; ic.extent.height = SH; ic.extent.depth = 1;
    vkCmdCopyImage(s_cmd, rt->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sh->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
    to_layout(s_cmd, sh->img, VK_IMAGE_ASPECT_COLOR_BIT, &sh->layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    s_fi_seeded[ti] = 1;
    return 1;
}

/* Replays: does a later pass of the recorded frame use this pass's depth buffer? If not, the
 * pass need not write its depth back to memory (the next real frame clears depth first, and
 * the replays already leave the real depth buffer holding replayed content). */
static int fi_depth_later(int o) {
    const DepthEnt *dz = s_tgts[s_fi_ops[o].tgt].dep;
    for (int p = o + 1; p < s_fi_nops; p++) {
        const FiOp *q = &s_fi_ops[p];
        if (q->type != FI_OP_RENDER || s_tgts[q->tgt].dep != dz) continue;
        for (uint32_t k = 0; k < q->nb; k++)
            if (s_fi_b[q->b0 + k].key.ztest || s_fi_b[q->b0 + k].key.zwrite) return 1;
    }
    return 0;
}

/* Replay the frame just finished into shadow targets, every 3D draw moved to time t between the
 * previous frame (0) and this one (1). Returns the shadow slot holding `disp`, or -1. */
static int fi_replay(Target *disp, float t) {
    FiFrame *cur = s_fi[s_fi_cur], *prev = s_fi[s_fi_cur ^ 1];
    if (!s_fi_ok || !s_fi_prev_ok || !s_fi_nops || !cur->nd) return -1;
    const float *pvc = fi_main_pv(cur), *pvp = fi_main_pv(prev);
    if (!pvc || !pvp) return -1;
    if (fi_screen_jump(pvp, pvc) > 0.6f) return -1;       /* camera cut: nothing in between */
    float cam[16], inv[16];                                /* camera-only step for unmatched draws */
    {
        float mid[16];
        for (int k = 0; k < 16; k++) mid[k] = pvp[k] + (pvc[k] - pvp[k]) * t;
        if (!inv44(pvc, inv)) return -1;
        mul44(mid, inv, cam);
    }
    memset(s_fi_used, 0, (size_t)prev->nd);
    for (int i = 0; i < cur->nd; i++) {
        const FiDraw *x = &cur->d[i];
        PushVS *v = &s_fi_vs[i];
        memset(v, 0, sizeof(*v));
        const int j = fi_match(prev, cur, x);
        float R[16];
        int have = 0;
        {   /* SR_FIDBG=1: why draws do (not) match the previous frame */
            static int dbg = -1, nd = 0;
            if (dbg < 0) dbg = getenv("SR_FIDBG") ? 1 : 0;
            if (dbg && nd < 40 && (i % 50) == 0) {
                nd++;
                fprintf(stderr, "FIDBG draw %d key %06x/%u/%u/%06x/%06x occ %u -> prev %d (prev nd %d) jump %.3f\n",
                        i, x->key[0], x->key[1], x->key[2], x->key[3], x->key[4], x->occ, j, prev->nd,
                        j >= 0 ? fi_screen_jump(prev->d[j].m, x->m) : -1.0f);
            }
        }
        if (j >= 0 && fi_screen_jump(prev->d[j].m, x->m) < 0.6f) {
            float mid[16], ix[16];
            for (int k = 0; k < 16; k++) mid[k] = prev->d[j].m[k] + (x->m[k] - prev->d[j].m[k]) * t;
            if (inv44(x->m, ix)) { mul44(mid, ix, R); have = 1; }
            static int dbg2 = -1;   /* SR_FIDBG2=1: draws that move in the in-between frame */
            if (dbg2 < 0) dbg2 = getenv("SR_FIDBG2") ? 1 : 0;
            if (dbg2 && have) {
                float dev = 0.0f;
                for (int k = 0; k < 16; k++) dev = fmaxf(dev, fabsf(R[k] - ((k % 5) == 0 ? 1.0f : 0.0f)));
                if (dev > 1e-3f) {
                    float a[2] = { 0 }, b[2] = { 0 };
                    fi_origin(x->m, a); fi_origin(prev->d[j].m, b);
                    fprintf(stderr, "FIDBG2 n%lu draw %d key %x/%u/%u/%06x occ %u/%u -> %d occ %u  origin %.3f,%.3f <- %.3f,%.3f dev %.3f\n",
                            (unsigned long)s_cnt_interp, i, x->key[0], x->key[1], x->key[2], x->key[3], x->occ,
                            fi_count(cur, x->key), j, prev->d[j].occ, a[0], a[1], b[0], b[1], dev);
                }
            }
        }
        {   /* matching statistics (stats line): 0 matched, 1 camera only, 2 drawn as is */
            const int kind = have ? 0 : !memcmp(x->pv, pvc, sizeof(x->pv)) ? 1 : 2;
            const int skin = ((x->key[0] >> 9) & 3) != 0;
            s_fi_stat[skin][kind]++;
        }
        if (!have && !memcmp(x->pv, pvc, sizeof(x->pv))) { memcpy(R, cam, sizeof(R)); have = 1; }
        if (!have || x->vp[0] == 0.0f || x->vp[1] == 0.0f || x->vp[2] == 0.0f) continue;   /* drawn as is */
        memcpy(v->R, R, sizeof(R));
        v->vs[0] = x->vp[0]; v->vs[1] = x->vp[1]; v->vs[2] = x->vp[2]; v->vs[3] = 1.0f;
        v->vc[0] = x->vp[3] - x->off[0]; v->vc[1] = x->vp[4] - x->off[1]; v->vc[2] = x->vp[5];
        /* matched skinned draw whose vertices carry last frame's positions: every vertex moves
         * halfway on its own (limbs too); R stays the fallback for vertices without one */
        if (x->has_prev && j >= 0 && ((x->key[0] >> 9) & 3)) { v->vs[3] = 2.0f; v->vc[3] = t; }
    }

    /* every target the frame drew into was copied to its shadow before its first draw
     * (fi_seed): the replay starts from exactly what the real frame started from */
    for (int o = 0; o < s_fi_nops; o++)
        if (s_fi_ops[o].type == FI_OP_RENDER && !s_fi_seeded[s_fi_ops[o].tgt]) return -1;
    /* the draws' reprojections go to one slot of the instance buffer (entry 0 of each slot stays
     * zero); wait if the replay that last used this slot may still be running */
    const int slot = s_fivs_slot; s_fivs_slot = (slot + 1) % FIVS_SLOTS;
    if (s_fivs_ci[slot] >= 0 && s_inflight[s_fivs_ci[slot]])
        VKC(vkWaitForFences(s_dev, 1, &s_fences[s_fivs_ci[slot]], VK_TRUE, UINT64_MAX));
    memcpy(s_fivs_map + (size_t)slot * (FI_MAX_DRAWS + 1) + 1, s_fi_vs, (size_t)cur->nd * sizeof(PushVS));
    const VkDeviceSize vs_off = (VkDeviceSize)slot * (FI_MAX_DRAWS + 1) * sizeof(PushVS);
    s_gt_cat = GT_REPLAY;
    if (!cmd_begin()) return -1;
    s_fivs_ci[slot] = s_ci;
    VkDeviceSize zero = 0;
    for (int o = 0; o < s_fi_nops; o++) {
        const FiOp *op = &s_fi_ops[o];
        Shadow *sh = &s_shadow[op->tgt];
        if (op->type == FI_OP_GLOWRES) {   /* glow resolve: from the shadow if drawn this frame */
            Target *rt = &s_tgts[op->tgt];
            if (s_fi_seeded[op->tgt]) glow_resolve_record(s_cmd, sh->img, &sh->layout, sh->set_n, &s_fi_oppc[o], op->b0, op->nb);
            else                      glow_resolve_record(s_cmd, rt->img, &rt->layout, rt->set_n, &s_fi_oppc[o], op->b0, op->nb);
            continue;
        }
        if (op->type == FI_OP_SNAP) {      /* feedback source copy: the shadow if drawn this frame */
            const int sd = s_fi_seeded[op->tgt];
            Target *rt = &s_tgts[op->tgt];
            VkImage src = sd ? sh->img : rt->img;
            VkImageLayout *sl = sd ? &sh->layout : &rt->layout;
            to_layout(s_cmd, src, VK_IMAGE_ASPECT_COLOR_BIT, sl, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            to_layout(s_cmd, s_snapimg, VK_IMAGE_ASPECT_COLOR_BIT, &s_snap_layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkImageCopy ic = {0};
            ic.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; ic.srcSubresource.layerCount = 1;
            ic.dstSubresource = ic.srcSubresource;
            ic.extent.width = op->b0 ? op->b0 : SW; ic.extent.height = op->nb ? op->nb : SH; ic.extent.depth = 1;
            vkCmdCopyImage(s_cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s_snapimg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
            to_layout(s_cmd, s_snapimg, VK_IMAGE_ASPECT_COLOR_BIT, &s_snap_layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            to_layout(s_cmd, src, VK_IMAGE_ASPECT_COLOR_BIT, sl, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            continue;
        }
        Target *rt = &s_tgts[op->tgt];
        to_layout(s_cmd, sh->img, VK_IMAGE_ASPECT_COLOR_BIT, &sh->layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        to_layout(s_cmd, rt->dep->img, VK_IMAGE_ASPECT_DEPTH_BIT, &rt->dep->layout,
                  VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        VkRenderPassBeginInfo rbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
        rbi.framebuffer = sh->fb;
        rbi.renderArea = s_full_area ? (VkRect2D){ { 0, 0 }, { SW, SH } } : batches_area(&s_fi_b[op->b0], op->nb);
        rbi.renderPass = pass_rp(&s_fi_b[op->b0], op->nb, rbi.renderArea, fi_depth_later(o));
        pass_barrier(s_cmd);
    vkCmdBeginRenderPass(s_cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport vp = { 0, 0, (float)SW, (float)SH, 0.0f, 1.0f };
        vkCmdSetViewport(s_cmd, 0, 1, &vp);
        vkCmdBindVertexBuffers(s_cmd, 0, 1, &s_vbuf, &zero);
        vkCmdBindVertexBuffers(s_cmd, 1, 1, &s_fivs_buf, &vs_off);
        vkCmdBindDescriptorSets(s_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_playout, 1, 1, &s_clut_set, 0, NULL);
        VkPipeline curp = VK_NULL_HANDLE;
        for (uint32_t k = 0; k < op->nb; k++) {
            const Batch *b = &s_fi_b[op->b0 + k];
            VkPipeline p = pipe_get(&b->key);
            if (!p) continue;
            if (p != curp) { vkCmdBindPipeline(s_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p); curp = p; }
            VkRect2D sc = { { b->sx * s_sc, b->sy * s_sc }, { (uint32_t)(b->sw * s_sc), (uint32_t)(b->sh * s_sc) } };
            vkCmdSetScissor(s_cmd, 0, 1, &sc);
            vkCmdSetBlendConstants(s_cmd, b->bconst);
            vkCmdPushConstants(s_cmd, s_playout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(b->pc), &b->pc);
            /* render-to-texture sources become their shadows */
            VkDescriptorSet ds = b->dset;
            for (int q = 0; q < MAX_TGT; q++) {
                if (!s_tgts[q].used || !s_shadow[q].img || !s_fi_seeded[q]) continue;   /* undrawn: real = start of frame */
                if (ds == s_tgts[q].set_n) { ds = s_shadow[q].set_n; break; }
                if (ds == s_tgts[q].set_l) { ds = s_shadow[q].set_l; break; }
            }
            vkCmdBindDescriptorSets(s_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_playout, 0, 1, &ds, 0, NULL);
            vkCmdDraw(s_cmd, b->count, 1, b->first, (b->draw >= 0 && b->draw < cur->nd) ? (uint32_t)b->draw + 1 : 0);
        }
        vkCmdEndRenderPass(s_cmd);
        sh->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    cmd_submit();
    s_snap_src = NULL;                     /* the snapshot image now holds shadow content */
    s_cnt_interp++;
    return (int)(disp - s_tgts);
}

/* Frame boundary (sceDisplaySetFrameBuf): replay the finished frame at time t into the shadow
 * targets, then start recording the next frame. Returns the shadow image to show, or NULL. */
void *gegpu_interp_frame(uint32_t fbaddr, int fmt, float t) {
    if (!s_ready || !s_fi_on) return NULL;
    if (s_nbatch) submit_pending();
    uint32_t fba = fbaddr & 0x001FFFFFu;
    Target *disp = NULL;
    for (int i = 0; i < MAX_TGT; i++)
        if (tgt_live(&s_tgts[i]) && s_tgts[i].fba == fba) { disp = &s_tgts[i]; break; }
    int slot = -1;
    if (t >= 0.0f && disp && (int)disp->fmt == (fmt & 3)) {
        int used = 0;
        for (int o = 0; o < s_fi_nops; o++) if (s_fi_ops[o].tgt == (int)(disp - s_tgts)) used = 1;
        if (used) slot = fi_replay(disp, t);
    }
    if (slot < 0) s_cnt_interp_skip++;
    /* next frame */
    s_fi_prev_ok = s_fi_ok && s_fi[s_fi_cur]->nd > 0;
    s_fi_cur ^= 1;
    fi_frame_clear(s_fi[s_fi_cur]);
    s_fi_nops = 0; s_fi_nb = 0;
    memset(s_fi_seeded, 0, sizeof(s_fi_seeded));
    s_fi_draw = -1;
    if (s_nverts > MAX_VERTS / 2) {        /* restart the vertex ring between frames, not inside one */
        gpu_idle();
        s_nverts = 0;
    }
    { extern int g_mpeg_live; s_fi_ok = (g_mpeg_live <= 0); }
    if (slot < 0) return NULL;
    Shadow *sh = &s_shadow[slot];
    if (!cmd_begin()) return NULL;
    to_layout(s_cmd, sh->img, VK_IMAGE_ASPECT_COLOR_BIT, &sh->layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    cmd_submit();
    return (void *)sh->img;
}

int gegpu_interp_enabled(void) { return s_ready && s_fi_on; }

/* Switch interpolation on or off at a frame boundary (settings menu). */
void gegpu_interp_set(int on) {
    on = on && s_fi_mem;
    if (on && !s_fi_on) {                  /* start recording with a clean slate */
        fi_frame_clear(s_fi[0]); fi_frame_clear(s_fi[1]);
        memset(s_fi_seeded, 0, sizeof(s_fi_seeded));
        s_fi_nops = 0; s_fi_nb = 0; s_fi_prev_ok = 0;
    }
    s_fi_on = on;
    s_fi_ok = 0;                           /* the frame in progress started unrecorded */
    s_fi_draw = -1;
}

/* Hand a shadow image returned by gegpu_interp_frame to the presenter. */
int gegpu_present_interp(void *img) {
    if (!img) return -1;
    {   /* SR_SLOWINTERP=<ms>: every in-between frame costs this much more (a slow GPU, for tests) */
        static int ms = -1;
        if (ms < 0) { const char *e = getenv("SR_SLOWINTERP"); ms = e ? atoi(e) : 0; }
        if (ms > 0) Sleep((DWORD)ms);
    }
    { extern int g_sdl3vk_mid; g_sdl3vk_mid = 1; }   /* shotseq names it as an in-between frame */
    const int r = sdl3vk_present_image(img);
    { extern int g_sdl3vk_mid; g_sdl3vk_mid = 0; }
    return r;
}

/* ---- high refresh rate: several in-between frames per game frame ---------------------------
 * Each replay draws over the shadows, so the second and later replays first put back what the
 * shadows held before the first one (their seeds, kept in s_seedbk). Every result, and the real
 * frame itself, is copied into an output image of its own (visible area only), which the
 * presenter thread shows at its time. Outputs come in two sets: the presenter is still showing
 * one while the next game frame fills the other. */
typedef struct { VkImage img; VkDeviceMemory mem; VkImageLayout layout; int w, h; } PlainImg;
static PlainImg s_seedbk[MAX_TGT];
static PlainImg s_hfr[2][GEGPU_HFR_MAX];

static void plain_free(PlainImg *p) {
    if (p->img) vkDestroyImage(s_dev, p->img, NULL);
    if (p->mem) vkFreeMemory(s_dev, p->mem, NULL);
    memset(p, 0, sizeof(*p));
}
static int plain_get(PlainImg *p, int w, int h) {
    if (p->img && p->w == w && p->h == h) return 1;
    plain_free(p);
    if (!make_image((uint32_t)w, (uint32_t)h, VK_FORMAT_R8G8B8A8_UNORM,
                    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &p->img, &p->mem)) {
        memset(p, 0, sizeof(*p));
        return 0;
    }
    p->layout = VK_IMAGE_LAYOUT_UNDEFINED; p->w = w; p->h = h;
    return 1;
}
/* record a w x h copy (top-left) from src to dst; both left in the given final layouts */
static void img_copy(VkImage src, VkImageLayout *sl, VkImageLayout s_after,
                     VkImage dst, VkImageLayout *dl, VkImageLayout d_after, int w, int h) {
    to_layout(s_cmd, src, VK_IMAGE_ASPECT_COLOR_BIT, sl, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    to_layout(s_cmd, dst, VK_IMAGE_ASPECT_COLOR_BIT, dl, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy ic = {0};
    ic.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; ic.srcSubresource.layerCount = 1;
    ic.dstSubresource = ic.srcSubresource;
    ic.extent.width = (uint32_t)w; ic.extent.height = (uint32_t)h; ic.extent.depth = 1;
    vkCmdCopyImage(s_cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
    to_layout(s_cmd, dst, VK_IMAGE_ASPECT_COLOR_BIT, dl, d_after);
    to_layout(s_cmd, src, VK_IMAGE_ASPECT_COLOR_BIT, sl, s_after);
}
/* seeds <-> backups for every shadow seeded this frame (dir 0: save, 1: restore) */
static int fi_seeds(int dir) {
    s_gt_cat = GT_SEEDS;
    if (!cmd_begin()) return 0;
    for (int i = 0; i < MAX_TGT; i++) {
        if (!s_fi_seeded[i] || !s_shadow[i].img) continue;
        Shadow *sh = &s_shadow[i];
        PlainImg *b = &s_seedbk[i];
        if (dir == 0) {
            if (!plain_get(b, SW, SH)) { cmd_submit(); return 0; }
            img_copy(sh->img, &sh->layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                     b->img, &b->layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, SW, SH);
        } else {
            img_copy(b->img, &b->layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     sh->img, &sh->layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, SW, SH);
        }
    }
    cmd_submit();
    return 1;
}
static void *hfr_out(int set, int n, VkImage src, VkImageLayout *sl, VkImageLayout s_after) {
    PlainImg *o = &s_hfr[set & 1][n];
    const int w = DRAW_W * s_sc, h = FB_H * s_sc;
    s_gt_cat = GT_OUT;
    if (!plain_get(o, w, h) || !cmd_begin()) return NULL;
    img_copy(src, sl, s_after, o->img, &o->layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, w, h);
    cmd_submit();
    return (void *)o->img;
}

/* Frame boundary with the high refresh rate presenter: out[0..n-2] are the frame at t = 1/k ..
 * (k-1)/k between the previous game frame and this one, out[n-1] is this frame. n < k when
 * the frame can't be interpolated (camera cut, nothing recorded). Returns 0 when this frame is
 * not GPU-resident (a movie written by the CPU): the caller presents it the old way. */
int gegpu_interp_frames(uint32_t fbaddr, int fmt, int k, int set, void **out) {
    if (!s_ready) return 0;
    if (s_nbatch) submit_pending();
    stats_tick();
    if (k > GEGPU_HFR_MAX) k = GEGPU_HFR_MAX;
    const uint32_t fba = fbaddr & 0x001FFFFFu;
    Target *disp = NULL;
    for (int i = 0; i < MAX_TGT; i++)
        if (tgt_live(&s_tgts[i]) && s_tgts[i].fba == fba) { disp = &s_tgts[i]; break; }
    const int ok = disp && disp->gpu_valid && (int)disp->fmt == (fmt & 3);
    int n = 0;
    if (s_fi_on && ok && k >= 2) {
        int used = 0;
        for (int o = 0; o < s_fi_nops; o++) if (s_fi_ops[o].tgt == (int)(disp - s_tgts)) used = 1;
        for (int j = 1; used && j < k; j++) {
            if (j == 1 ? !fi_seeds(0) : !fi_seeds(1)) break;
            const int slot = fi_replay(disp, (float)j / (float)k);
            if (slot < 0) break;
            Shadow *sh = &s_shadow[slot];
            void *img = hfr_out(set, n, sh->img, &sh->layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            if (!img) break;
            out[n++] = img;
        }
    }
    if (n == 0) s_cnt_interp_skip++;
    if (s_fi_on) {                         /* next frame (as gegpu_interp_frame) */
        s_fi_prev_ok = s_fi_ok && s_fi[s_fi_cur]->nd > 0;
        s_fi_cur ^= 1;
        fi_frame_clear(s_fi[s_fi_cur]);
        s_fi_nops = 0; s_fi_nb = 0;
        memset(s_fi_seeded, 0, sizeof(s_fi_seeded));
        s_fi_draw = -1;
        { extern int g_mpeg_live; s_fi_ok = (g_mpeg_live <= 0); }
    }
    if (s_nverts > MAX_VERTS / 2) { gpu_idle(); s_nverts = 0; }
    if (!ok) { s_cnt_present_cpu++; return 0; }
    void *real = hfr_out(set, n, disp->img, &disp->layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    if (!real) return 0;
    out[n++] = real;
    s_cnt_present_gpu++;
    return n;
}

/* Present: hand the GPU image straight to the swapchain. Returns 0 if this address is
 * not GPU-resident (CPU-written movie frames, pre-GPU content) — caller uses the
 * guest-VRAM path. */
int gegpu_present(uint32_t fbaddr, int fmt, uint32_t stride) {
    (void)stride;
    if (!s_ready) return -1;
    stats_tick();
    uint32_t fba = fbaddr & 0x001FFFFFu;
    Target *t = NULL;
    for (int i = 0; i < MAX_TGT; i++)
        if (tgt_live(&s_tgts[i]) && s_tgts[i].fba == fba) { t = &s_tgts[i]; break; }
    if (!t || !t->gpu_valid || (int)t->fmt != (fmt & 3)) { s_cnt_present_cpu++; return -1; }
    if (t == s_cur && s_nbatch) submit_pending();

    static int safe = -1;
    if (safe < 0) { const char *sv = getenv("SR_GPU_SAFE"); safe = (sv && sv[0] && strcmp(sv, "0") != 0) ? 1 : 0; }
    if (safe) target_readback(t);         /* keep guest VRAM current (A/B compare, debug) */

    if (t->layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
        if (!cmd_begin()) return -1;
        to_layout(s_cmd, t->img, VK_IMAGE_ASPECT_COLOR_BIT, &t->layout,
                  VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        if (!cmd_submit()) return -1;
    }
    s_cnt_present_gpu++;
    return sdl3vk_present_image((void *)t->img);
}

/* ---- render scale change at runtime -------------------------------------------------------
 * Everything sized by the scale (targets, depth buffers, interpolation shadows, the feedback
 * snapshot, the 1x staging image) is written back / dropped and made again at the new size on
 * demand. Targets go back to guest VRAM first so nothing on screen is lost: the next frame
 * re-creates them from it. Called between frames (the settings panel, game paused). */
int gegpu_set_scale(int sc) {
    if (!s_ready || sc < 1 || sc == s_sc) return s_sc;
    submit_pending();
    for (int i = 0; i < MAX_TGT; i++) if (tgt_live(&s_tgts[i])) target_readback(&s_tgts[i]);
    { sdl3vk_qlock(); vkDeviceWaitIdle(s_dev); sdl3vk_qunlock(); }
    fi_invalidate();
    s_cur = NULL; s_snap_src = NULL;
    for (int i = 0; i < MAX_TGT; i++) {
        Shadow *sh = &s_shadow[i];
        if (sh->fb) vkDestroyFramebuffer(s_dev, sh->fb, NULL);
        if (sh->set_n) vkFreeDescriptorSets(s_dev, s_dpool_fix, 1, &sh->set_n);
        if (sh->set_l) vkFreeDescriptorSets(s_dev, s_dpool_fix, 1, &sh->set_l);
        if (sh->view) vkDestroyImageView(s_dev, sh->view, NULL);
        if (sh->img) vkDestroyImage(s_dev, sh->img, NULL);
        if (sh->mem) vkFreeMemory(s_dev, sh->mem, NULL);
        memset(sh, 0, sizeof(*sh));
        target_destroy(&s_tgts[i]);
    }
    for (int i = 0; i < MAX_DEP; i++) {
        DepthEnt *d = &s_deps[i];
        if (!d->used) continue;
        if (d->view) vkDestroyImageView(s_dev, d->view, NULL);
        if (d->img) vkDestroyImage(s_dev, d->img, NULL);
        if (d->mem) vkFreeMemory(s_dev, d->mem, NULL);
        memset(d, 0, sizeof(*d));
    }
    if (s_snap_n) vkFreeDescriptorSets(s_dev, s_dpool_fix, 1, &s_snap_n);
    if (s_snap_l) vkFreeDescriptorSets(s_dev, s_dpool_fix, 1, &s_snap_l);
    vkDestroyImageView(s_dev, s_snap_view, NULL);
    vkDestroyImage(s_dev, s_snapimg, NULL); vkFreeMemory(s_dev, s_snapimg_mem, NULL);
    if (s_rsimg) { vkDestroyImage(s_dev, s_rsimg, NULL); vkFreeMemory(s_dev, s_rsimg_mem, NULL); }
    s_rsimg = VK_NULL_HANDLE; s_rsimg_mem = VK_NULL_HANDLE; s_rs_layout = VK_IMAGE_LAYOUT_UNDEFINED;

    for (int i = 0; i < MAX_TGT; i++) plain_free(&s_seedbk[i]);
    for (int i = 0; i < 2 * GEGPU_HFR_MAX; i++) plain_free(&s_hfr[i / GEGPU_HFR_MAX][i % GEGPU_HFR_MAX]);
    s_sc = sc;
    if (s_sc > 1 && !make_image(FB_W, FB_H, VK_FORMAT_R8G8B8A8_UNORM,
                                VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                &s_rsimg, &s_rsimg_mem)) s_rsimg = VK_NULL_HANDLE;
    if (!make_image(SW, SH, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                    &s_snapimg, &s_snapimg_mem) ||
        !make_view(s_snapimg, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, &s_snap_view)) {
        fprintf(stderr, "gegpu: out of memory changing the render scale\n");
        return s_sc;
    }
    s_snap_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    s_snap_n = make_descriptor(s_snap_view, s_smp_n, s_dpool_fix);
    s_snap_l = make_descriptor(s_snap_view, s_smp_l, s_dpool_fix);
    gegpu_interp_set(s_fi_on);             /* interpolation restarts from a clean slate */
    fprintf(stderr, "gegpu: internal resolution now %ux%u (scale %d)\n", DRAW_W * s_sc, FB_H * s_sc, s_sc);
    return s_sc;
}

/* ---- init ----------------------------------------------------------------------------------- */

static const GeGpuHooks k_hooks = {
    hook_tri, hook_sprite, hook_line, hook_point, gegpu_flush, hook_vram_dirty, hook_xfer, hook_vram_read, hook_draw_begin,
};

int gegpu_init(void) {
    { const char *e = getenv("SR_FULLAREA"); s_full_area = e && e[0] == '1'; }
    Sdl3VkInfo vi;
    if (!sdl3vk_get_vk(&vi)) { fprintf(stderr, "gegpu: sdl3vk not initialized\n"); return 0; }
    s_pdev  = (VkPhysicalDevice)vi.physical;
    s_dev   = (VkDevice)vi.device;
    s_queue = (VkQueue)vi.queue;
    s_ge    = ge_state_ptr();
    s_zbuf  = ge_zbuf_ptr();
    {
        const char *lg = getenv("SR_GPU_LOG");
        s_log = (lg && lg[0] && strcmp(lg, "0") != 0) ? 1 : 0;
    }

    VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpi.queueFamilyIndex = vi.queue_family;
    VKC(vkCreateCommandPool(s_dev, &cpi, NULL, &s_pool));
    VkCommandBufferAllocateInfo cbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    cbi.commandPool = s_pool; cbi.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cbi.commandBufferCount = CMD_RING;
    VKC(vkAllocateCommandBuffers(s_dev, &cbi, s_cmds));
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    for (int i = 0; i < CMD_RING; i++) VKC(vkCreateFence(s_dev, &fci, NULL, &s_fences[i]));
    gt_init();
    s_cmd = s_cmds[0];

    /* render pass: LOAD/STORE both attachments; color ends SHADER_READ_ONLY so finished
     * targets are always samplable/presentable, depth stays an attachment */
    VkAttachmentDescription at[2] = {0};
    at[0].format = VK_FORMAT_R8G8B8A8_UNORM;
    at[0].samples = VK_SAMPLE_COUNT_1_BIT;
    at[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; at[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    at[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    at[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    at[0].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    at[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    at[1] = at[0];
    at[1].format = VK_FORMAT_D16_UNORM;
    at[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    at[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkAttachmentReference cref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkAttachmentReference zref = { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub = {0};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1; sub.pColorAttachments = &cref;
    sub.pDepthStencilAttachment = &zref;
    VkRenderPassCreateInfo rpc = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
    rpc.attachmentCount = 2; rpc.pAttachments = at;
    rpc.subpassCount = 1; rpc.pSubpasses = &sub;
    VKC(vkCreateRenderPass(s_dev, &rpc, NULL, &s_rp));
    s_rp_v[0] = s_rp;
    for (int v = 1; v < 8; v++) {
        VkAttachmentDescription av[2] = { at[0], at[1] };
        if (v & 1) { av[0].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; av[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED; }
        if (v & 2) { av[1].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; av[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED; }
        if (v & 4) av[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        rpc.pAttachments = av;
        if (vkCreateRenderPass(s_dev, &rpc, NULL, &s_rp_v[v]) != VK_SUCCESS) { s_rp_v[7] = VK_NULL_HANDLE; break; }
    }
    rpc.pAttachments = at;

    if (!make_buffer(MAX_VERTS * sizeof(GpuVert), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                     &s_vbuf, &s_vbuf_m, (void **)&s_vmap)) return 0;
    if (!make_buffer(FIVS_SLOTS * (FI_MAX_DRAWS + 1) * sizeof(PushVS), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                     &s_fivs_buf, &s_fivs_m, (void **)&s_fivs_map)) return 0;
    memset(s_fivs_map, 0, FIVS_SLOTS * (FI_MAX_DRAWS + 1) * sizeof(PushVS));
    if (!make_buffer(1u << 20, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                     &s_xfer, &s_xfer_m, &s_xfer_map)) return 0;
    if (!make_buffer(UP_SIZE, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                     &s_up, &s_up_m, (void **)&s_up_map)) return 0;

    VkDescriptorSetLayoutBinding db = {0};
    db.binding = 0; db.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    db.descriptorCount = 1; db.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo dlc = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    dlc.bindingCount = 1; dlc.pBindings = &db;
    VKC(vkCreateDescriptorSetLayout(s_dev, &dlc, NULL, &s_dlayout));

    VkDescriptorPoolSize dps = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, MAX_TEX };
    VkDescriptorPoolCreateInfo dpc = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    dpc.maxSets = MAX_TEX; dpc.poolSizeCount = 1; dpc.pPoolSizes = &dps;
    dpc.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;   /* LRU eviction */
    VKC(vkCreateDescriptorPool(s_dev, &dpc, NULL, &s_dpool_tex));
    VkDescriptorPoolSize dpsf = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4 * MAX_TGT + 6 };   /* targets, their interpolation shadows, fixed sets */
    dpc.maxSets = 4 * MAX_TGT + 6; dpc.pPoolSizes = &dpsf;
    dpc.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    VKC(vkCreateDescriptorPool(s_dev, &dpc, NULL, &s_dpool_fix));

    /* push constants: fragment state only (80 bytes; the frame-interpolation reprojection is an
     * instance-rate vertex buffer, since 128 bytes is all some GPUs allow) */
    {
        VkPhysicalDeviceProperties pp;
        vkGetPhysicalDeviceProperties(s_pdev, &pp);
        if (pp.limits.maxPushConstantsSize < sizeof(PushPC))
            fprintf(stderr, "gegpu: maxPushConstantsSize %u < %u: renderer unavailable\n",
                    pp.limits.maxPushConstantsSize, (unsigned)sizeof(PushPC));
    }
    VkPushConstantRange pcr[1] = { { VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PushPC) } };
    VkPipelineLayoutCreateInfo plc = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    VkDescriptorSetLayout sets[2] = { s_dlayout, s_dlayout };   /* texture, depal palettes */
    plc.setLayoutCount = 2; plc.pSetLayouts = sets;
    plc.pushConstantRangeCount = 1; plc.pPushConstantRanges = pcr;
    VKC(vkCreatePipelineLayout(s_dev, &plc, NULL, &s_playout));

    VkShaderModuleCreateInfo smc = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    smc.codeSize = sizeof(k_vert_spv); smc.pCode = k_vert_spv;
    VKC(vkCreateShaderModule(s_dev, &smc, NULL, &s_vs));
    extern int sdl3vk_dual_src;
    if (sdl3vk_dual_src) { smc.codeSize = sizeof(k_frag_dual_spv); smc.pCode = k_frag_dual_spv; }
    else { smc.codeSize = sizeof(k_frag_spv); smc.pCode = k_frag_spv; }
    VKC(vkCreateShaderModule(s_dev, &smc, NULL, &s_fs));
    pcache_load();

    /* shared clamp samplers (render-target sampling + snapshot) */
    {
        VkSamplerCreateInfo sci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        sci.magFilter = VK_FILTER_NEAREST; sci.minFilter = VK_FILTER_NEAREST;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        VKC(vkCreateSampler(s_dev, &sci, NULL, &s_smp_n));
        sci.magFilter = VK_FILTER_LINEAR; sci.minFilter = VK_FILTER_LINEAR;
        VKC(vkCreateSampler(s_dev, &sci, NULL, &s_smp_l));
    }

    /* 1x1 white texture for untextured draws */
    {
        uint32_t white = 0xFFFFFFFFu;
        if (!tex_make(&white, 1, 1, 0, 1, 1, &s_white, &s_white_mem, &s_white_view, &s_white_smp))
            return 0;
        s_white_set = make_descriptor(s_white_view, s_white_smp, s_dpool_fix);
        if (!s_white_set) return 0;
        glow_resolve_init();
        if (!s_gr_ok) fprintf(stderr, "gegpu: glow resolve unavailable (reads the buffer directly)\n");
    }

    s_sc = sdl3vk_render_scale();
    if (s_sc > 1) {
        if (!make_image(FB_W, FB_H, VK_FORMAT_R8G8B8A8_UNORM,
                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                        &s_rsimg, &s_rsimg_mem)) return 0;
    }
    fprintf(stderr, "gegpu: internal resolution %ux%u (scale %d)\n", DRAW_W * s_sc, FB_H * s_sc, s_sc);

    /* frame interpolation (graphics.cfg frame_interpolation=1, or SR_INTERP=1/0) */
    {
        const char *e = getenv("SR_INTERP");
        s_fi[0] = (FiFrame *)calloc(1, sizeof(FiFrame));
        s_fi[1] = (FiFrame *)calloc(1, sizeof(FiFrame));
        s_fi_b = (Batch *)malloc(FI_MAX_BATCH * sizeof(Batch));
        s_fi_vs = (PushVS *)malloc(FI_MAX_DRAWS * sizeof(PushVS));
        s_fi_mem = s_fi[0] && s_fi[1] && s_fi_b && s_fi_vs;
        gegpu_interp_set(e && e[0] ? (e[0] != '0') : sdl3vk_cfg_get("frame_interpolation", 1));
        fprintf(stderr, "gegpu: frame interpolation %s\n", s_fi_on ? "on (60 fps output)" : "off");
    }

    /* snapshot image for feedback (self-sampling) draws */
    if (!make_image(SW, SH, VK_FORMAT_R8G8B8A8_UNORM,
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                    &s_snapimg, &s_snapimg_mem)) return 0;
    if (!make_view(s_snapimg, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, &s_snap_view)) return 0;
    s_snap_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    s_snap_n = make_descriptor(s_snap_view, s_smp_n, s_dpool_fix);
    s_snap_l = make_descriptor(s_snap_view, s_smp_l, s_dpool_fix);
    if (!s_snap_n || !s_snap_l) return 0;

    /* palette rows for depal draws; row contents are defined before any draw reads them */
    if (!make_image(CLUT_W, CLUT_ROWS, VK_FORMAT_R8G8B8A8_UNORM,
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                    &s_clutimg, &s_clutimg_mem)) return 0;
    if (!make_view(s_clutimg, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, &s_clut_view)) return 0;
    s_clut_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (!cmd_begin()) return 0;
    to_layout(s_cmd, s_clutimg, VK_IMAGE_ASPECT_COLOR_BIT, &s_clut_layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (!cmd_submit_wait()) return 0;
    s_clut_set = make_descriptor(s_clut_view, s_smp_n, s_dpool_fix);
    if (!s_clut_set) return 0;

    s_ready = 1;
    ge_set_gpu_hooks(&k_hooks);
    fprintf(stderr, "gegpu: full GPU GE active (persistent targets, no software fallback)\n");
    return 1;
}

void gegpu_shutdown(void) {
    if (!s_ready) return;
    submit_pending();
    ge_set_gpu_hooks(NULL);
    s_ready = 0;
    { sdl3vk_qlock(); vkDeviceWaitIdle(s_dev); sdl3vk_qunlock(); }
    pcache_save();
    /* process exit follows immediately; Vulkan objects die with the device */
}
