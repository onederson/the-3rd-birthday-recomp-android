/* H.264 video decode for sceMpeg (PSMF movies) on Android via NDK AMediaCodec.
 *
 * Replaces the Windows Media Foundation implementation (h264_mf.c) on Android.
 * Demuxes MPEG-PS packets into an H.264 elementary stream (annex-B), feeds access
 * units into AMediaCodec ("video/avc"), and converts decoded YUV frames (NV12 or
 * I420) into the requested PSP pixel format (5650, 5551, 4444, 8888).
 *
 * A worker thread per decoder talks to the codec: it queues every complete access unit and
 * copies decoded pictures into a small ring (MC_OUT_SLOTS). The game thread only takes the next
 * picture from the ring and converts it (NEON on arm64), so a slow hardware decode no longer
 * blocks the frame. Pictures come out in display order (no "low-latency" mode: these streams
 * have B-frames, and low-latency output skips the reordering).
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdbool.h>
#include <pthread.h>
#include <time.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <media/NdkMediaError.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#define MC_OUT_SLOTS 6                  /* decoded pictures buffered ahead of the game */

/* One decoded picture, with the layout it was decoded in. */
typedef struct {
    uint8_t *yuv; uint32_t cap, len;
    int width, height, stride, sliceHeight;
    int cropLeft, cropTop, outW, outH;
    int colorFormat;
} Slot;

typedef struct {
    int used;
    AMediaCodec *codec;
    /* current output format (worker thread only; copied into each Slot) */
    int width, height;
    int stride, sliceHeight;
    int cropLeft, cropTop, cropRight, cropBottom;
    int outW, outH;
    int colorFormat;
    int failed;
    /* MPEG-PS input accumulation (unparsed tail) */
    uint8_t *ps; uint32_t psLen, psCap, psPos;
    /* Demuxed H.264 ES byte fifo; esCur = first byte not yet handed to the decoder */
    uint8_t *es; uint32_t esLen, esCap, esCur;
    int64_t nextTimeUs;            /* Synthetic input timestamp in microseconds (worker) */
    int behind;                    /* frames the game asked for but got none (once frames flow) */
    int started;                   /* first frame delivered */
    int inFlight;                  /* pictures queued into the codec and not yet out */
    int eos;                       /* the game has fed the whole movie */
    int eosIn;                     /* end-of-stream queued into the codec */
    int eosOut;                    /* the codec returned its end-of-stream buffer */
    /* worker thread and the decoded-picture ring; everything above except the format fields
     * and nextTimeUs is shared and guarded by mu */
    pthread_t th; int thStarted, stop;
    pthread_mutex_t mu;
    pthread_cond_t condIn;         /* worker: new input, a slot freed, eos, stop */
    pthread_cond_t condOut;        /* game: a picture arrived, eos out, failure */
    Slot slots[MC_OUT_SLOTS];
    int qHead, qCount;
    /* the last picture handed to the game: rewritten into the buffer on a miss, since the game
     * alternates two buffers and the one it gets back otherwise holds the picture before last */
    uint8_t *lastFrame; uint32_t lastFrameCap, lastFrameLen;
} Dec;

#define MAX_DEC 4
static Dec s_dec[MAX_DEC];

static int mflog(void) {
    static int v = -1;
    if (v < 0) v = getenv("SR_MPEGLOG") ? 1 : 0;
    return v;
}

static void log_error_once(const char *msg, int code) {
    static int logged = 0;
    if (!logged) {
        logged = 1;
        fprintf(stderr, "h264: AMediaCodec error (%s, code %d)\n", msg, code);
    }
}

/* ---- buffers -------------------------------------------------------------------------- */
static int buf_reserve(uint8_t **d, uint32_t *cap, uint32_t need) {
    if (need <= *cap) return 1;
    uint32_t n = *cap ? *cap : 65536;
    while (n < need) n *= 2;
    uint8_t *p = (uint8_t *)realloc(*d, n);
    if (!p) return 0; /* Failure path: out of memory */
    *d = p; *cap = n;
    return 1;
}

static void es_append(Dec *d, const uint8_t *p, uint32_t n, int64_t pts) {
    (void)pts;                      /* pictures are delimited by AUD NALs, not PTS (next_aud) */
    if (!buf_reserve(&d->es, &d->esCap, d->esLen + n)) return; /* Failure path: OOM */
    memcpy(d->es + d->esLen, p, n);
    d->esLen += n;
}

/* Drop consumed bytes so the fifo stays small (the ring is ~1.2MB; the game feeds as we drain). */
static void es_compact(Dec *d) {
    if (d->esCur == d->esLen) { d->esLen = d->esCur = 0; return; }
    if (d->esCur < (1u << 20)) return;
    memmove(d->es, d->es + d->esCur, d->esLen - d->esCur);
    d->esLen -= d->esCur;
    d->esCur = 0;
}

/* ---- MPEG program-stream demux --------------------------------------------------------- */
/* Parse one syntactic element at psPos. Returns 1 if it consumed something, 0 if it needs
 * more bytes. Video PES payloads (stream id 0xE0-0xEF) are appended to the ES fifo. */
static int ps_parse_one(Dec *d) {
    const uint8_t *p = d->ps + d->psPos;
    uint32_t n = d->psLen - d->psPos;
    if (n < 4) return 0;
    /* resync to a start code */
    if (!(p[0] == 0 && p[1] == 0 && p[2] == 1)) {
        uint32_t i = 1;
        while (i + 3 <= n && !(p[i] == 0 && p[i+1] == 0 && p[i+2] == 1)) i++;
        d->psPos += i;
        return (d->psLen - d->psPos) >= 4;
    }
    uint8_t code = p[3];
    if (code == 0xBA) {                          /* pack header: 14 bytes + stuffing */
        if (n < 14) return 0;
        uint32_t skip = 14 + (p[13] & 7);
        if (n < skip) return 0;
        d->psPos += skip;
        return 1;
    }
    if (code == 0xB9) { d->psPos += 4; return 1; }   /* program end */
    if (code < 0xBB) { d->psPos += 4; return 1; }    /* unexpected: skip the start code */
    if (n < 6) return 0;
    uint32_t len = ((uint32_t)p[4] << 8) | p[5];
    uint32_t tot = 6 + len;
    if (n < tot) return 0;
    if (code >= 0xE0 && code <= 0xEF && len >= 3 && (p[6] & 0xC0) == 0x80) {
        uint32_t hdr = 9 + p[8];
        int64_t pts = -1;
        if ((p[7] & 0x80) && p[8] >= 5 && len >= 8) {
            pts = ((int64_t)(p[9]  >> 1 & 7) << 30) |
                  ((int64_t) p[10]          << 22) |
                  ((int64_t)(p[11] >> 1)    << 15) |
                  ((int64_t) p[12]          << 7)  |
                  ((int64_t)(p[13] >> 1));
        }
        if (tot > hdr) es_append(d, p + hdr, tot - hdr, pts);
    }
    d->psPos += tot;
    return 1;
}

/* Returns the offset of the next delimiter's start code at or after `from`, or esLen. */
static uint32_t next_aud(Dec *d, uint32_t from) {
    const uint8_t *e = d->es;
    for (uint32_t i = from; i + 3 < d->esLen; i++) {
        if (e[i + 2] > 1) { i += 2; continue; }           /* quick skip: can't be 00 00 01 */
        if (e[i] == 0 && e[i + 1] == 0 && e[i + 2] == 1 && (e[i + 3] & 0x1F) == 9)
            return (i > from && e[i - 1] == 0) ? i - 1 : i;  /* keep a 4-byte start code whole */
    }
    return d->esLen;
}

/* A complete access unit is waiting (or the last one, once the game has fed everything). */
static int au_ready(Dec *d) {
    if (d->esCur >= d->esLen) return 0;
    return d->eos || next_aud(d, d->esCur + 4) < d->esLen;
}

/* ---- AMediaCodec Output Format --------------------------------------------------------- */
static void handle_format_change(Dec *d) {
    AMediaFormat *fmt = AMediaCodec_getOutputFormat(d->codec);
    if (!fmt) return; /* Failure path: getOutputFormat returned NULL */

    int32_t val = 0;
    if (AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_COLOR_FORMAT, &val)) {
        d->colorFormat = val;
        /* COLOR_FormatYUV420Flexible (0x7F420888), what Codec2 decoders report in buffer mode: the
         * bytes are I420 for the platform software decoders and NV12 for hardware ones (Qualcomm,
         * MediaTek, Exynos). Map it to the concrete layout by the codec's name. */
        if (val == 0x7F420888) {
            char *name = NULL;
            int sw = 0;
            if (AMediaCodec_getName(d->codec, &name) == AMEDIA_OK && name) {
                sw = !strncmp(name, "c2.android.", 11) || !strncmp(name, "OMX.google.", 11);
                if (mflog()) fprintf(stderr, "h264: codec %s, flexible YUV -> %s\n", name, sw ? "I420" : "NV12");
                AMediaCodec_releaseName(d->codec, name);
            }
            d->colorFormat = sw ? 19 : 21;
        }
    }
    if (AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_WIDTH, &val) && val > 0) {
        d->width = val;
    }
    if (AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT, &val) && val > 0) {
        d->height = val;
    }
    if ((AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_STRIDE, &val) ||
         AMediaFormat_getInt32(fmt, "stride", &val)) && val > 0) {
        d->stride = val;
    } else {
        d->stride = d->width;
    }
    if ((AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_SLICE_HEIGHT, &val) ||
         AMediaFormat_getInt32(fmt, "slice-height", &val)) && val > 0) {
        d->sliceHeight = val;
    } else {
        d->sliceHeight = d->height;
    }

    int32_t cl = 0, cr = -1, ct = 0, cb = -1;
    bool has_crop = AMediaFormat_getInt32(fmt, "crop-left", &cl) &&
                    AMediaFormat_getInt32(fmt, "crop-right", &cr) &&
                    AMediaFormat_getInt32(fmt, "crop-top", &ct) &&
                    AMediaFormat_getInt32(fmt, "crop-bottom", &cb);
    if (has_crop && cr >= cl && cb >= ct) {
        d->cropLeft = cl;
        d->cropTop = ct;
        d->cropRight = cr;
        d->cropBottom = cb;
        d->outW = cr - cl + 1;
        d->outH = cb - ct + 1;
    } else {
        d->cropLeft = 0;
        d->cropTop = 0;
        d->cropRight = d->width - 1;
        d->cropBottom = d->height - 1;
        d->outW = d->width;
        d->outH = d->height;
    }

    if (mflog()) {
        fprintf(stderr, "h264: output format: %dx%d (crop %d,%d-%d,%d -> %dx%d), stride %d, slice %d, color 0x%x (%d)\n",
                d->width, d->height, d->cropLeft, d->cropTop, d->cropRight, d->cropBottom,
                d->outW, d->outH, d->stride, d->sliceHeight, d->colorFormat, d->colorFormat);
    }

    AMediaFormat_delete(fmt);
}

/* ---- Pixel Format Conversion (BT.601 limited range) ------------------------------------ */
static inline uint8_t clamp8(int v) {
    return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v;
}

static inline void put_px(uint8_t *o8, uint16_t *o16, int x, int pixelMode, int r, int g, int b) {
    switch (pixelMode) {
        case 0:  /* 5650 */
            o16[x] = (uint16_t)((r >> 3) | ((g >> 2) << 5) | ((b >> 3) << 11));
            break;
        case 1:  /* 5551 */
            o16[x] = (uint16_t)((r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10) | 0x8000);
            break;
        case 2:  /* 4444 */
            o16[x] = (uint16_t)((r >> 4) | ((g >> 4) << 4) | ((b >> 4) << 8) | 0xF000);
            break;
        default: /* 8888: R,G,B,A byte order in guest memory */
            o8[x * 4 + 0] = (uint8_t)r;
            o8[x * 4 + 1] = (uint8_t)g;
            o8[x * 4 + 2] = (uint8_t)b;
            o8[x * 4 + 3] = 0xFF;
            break;
    }
}

#if defined(__aarch64__)
/* 16 pixels: Y (16 bytes) and the 8 U / 8 V samples under them -> the PSP pixel format. Same
 * integer math as the scalar path, bit for bit (narrowing >>8 then unsigned saturation = clamp8). */
static inline void neon_px16(uint8x16_t y16, uint8x8_t u8, uint8x8_t v8, uint8_t *o8, uint16_t *o16, int pixelMode) {
    const int16x8_t k16 = vdupq_n_s16(16), k128 = vdupq_n_s16(128);
    const int16x4_t k298 = vdup_n_s16(298), k409 = vdup_n_s16(409), kn100 = vdup_n_s16(-100),
                    kn208 = vdup_n_s16(-208), k516 = vdup_n_s16(516);
    const int32x4_t krnd = vdupq_n_s32(128);
    const uint8x8x2_t uz = vzip_u8(u8, u8), vz = vzip_u8(v8, v8);   /* one chroma per 2 pixels */
    const uint8x16_t u16 = vcombine_u8(uz.val[0], uz.val[1]);
    const uint8x16_t v16 = vcombine_u8(vz.val[0], vz.val[1]);
    const int16x8_t ys[2] = { vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vget_low_u8(y16))), k16),
                              vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vget_high_u8(y16))), k16) };
    const int16x8_t us[2] = { vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vget_low_u8(u16))), k128),
                              vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vget_high_u8(u16))), k128) };
    const int16x8_t vs[2] = { vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vget_low_u8(v16))), k128),
                              vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vget_high_u8(v16))), k128) };
    uint8x8_t r8[2], g8[2], b8[2];
    for (int h = 0; h < 2; h++) {
        const int16x4_t yl = vget_low_s16(ys[h]), yh = vget_high_s16(ys[h]);
        const int16x4_t ul = vget_low_s16(us[h]), uh = vget_high_s16(us[h]);
        const int16x4_t vl = vget_low_s16(vs[h]), vh = vget_high_s16(vs[h]);
        const int32x4_t cl = vmlal_s16(krnd, yl, k298), ch = vmlal_s16(krnd, yh, k298);
        const int32x4_t rl = vmlal_s16(cl, vl, k409), rh = vmlal_s16(ch, vh, k409);
        const int32x4_t gl = vmlal_s16(vmlal_s16(cl, ul, kn100), vl, kn208);
        const int32x4_t gh = vmlal_s16(vmlal_s16(ch, uh, kn100), vh, kn208);
        const int32x4_t bl = vmlal_s16(cl, ul, k516), bh = vmlal_s16(ch, uh, k516);
        r8[h] = vqmovun_s16(vcombine_s16(vshrn_n_s32(rl, 8), vshrn_n_s32(rh, 8)));
        g8[h] = vqmovun_s16(vcombine_s16(vshrn_n_s32(gl, 8), vshrn_n_s32(gh, 8)));
        b8[h] = vqmovun_s16(vcombine_s16(vshrn_n_s32(bl, 8), vshrn_n_s32(bh, 8)));
    }
    if (pixelMode == 3) {
        uint8x16x4_t rgba;
        rgba.val[0] = vcombine_u8(r8[0], r8[1]);
        rgba.val[1] = vcombine_u8(g8[0], g8[1]);
        rgba.val[2] = vcombine_u8(b8[0], b8[1]);
        rgba.val[3] = vdupq_n_u8(0xFF);
        vst4q_u8(o8, rgba);
        return;
    }
    for (int h = 0; h < 2; h++) {
        uint16x8_t p;
        if (pixelMode == 0)          /* 5650 */
            p = vorrq_u16(vorrq_u16(vmovl_u8(vshr_n_u8(r8[h], 3)), vshlq_n_u16(vmovl_u8(vshr_n_u8(g8[h], 2)), 5)),
                          vshlq_n_u16(vmovl_u8(vshr_n_u8(b8[h], 3)), 11));
        else if (pixelMode == 1)     /* 5551 */
            p = vorrq_u16(vorrq_u16(vmovl_u8(vshr_n_u8(r8[h], 3)), vshlq_n_u16(vmovl_u8(vshr_n_u8(g8[h], 3)), 5)),
                          vorrq_u16(vshlq_n_u16(vmovl_u8(vshr_n_u8(b8[h], 3)), 10), vdupq_n_u16(0x8000)));
        else                         /* 4444 */
            p = vorrq_u16(vorrq_u16(vmovl_u8(vshr_n_u8(r8[h], 4)), vshlq_n_u16(vmovl_u8(vshr_n_u8(g8[h], 4)), 4)),
                          vorrq_u16(vshlq_n_u16(vmovl_u8(vshr_n_u8(b8[h], 4)), 8), vdupq_n_u16(0xF000)));
        vst1q_u16(o16 + h * 8, p);
    }
}
#endif

static void convert_frame(const Slot *s, uint8_t *dst, int frameWidth, int pixelMode) {
    const uint8_t *src = s->yuv;
    const uint32_t srcLen = s->len;
    /* Failure path: invalid parameters - do not write to dst */
    if (!src || !dst || frameWidth <= 0 || pixelMode < 0 || pixelMode > 3) return;

    int stride = s->stride > 0 ? s->stride : s->width;
    int sliceHeight = s->sliceHeight > 0 ? s->sliceHeight : s->height;
    if (stride <= 0 || sliceHeight <= 0) return; /* Failure path: invalid dimensions */

    int cropL = s->cropLeft >= 0 ? s->cropLeft : 0;
    int cropT = s->cropTop >= 0 ? s->cropTop : 0;
    int w = s->outW > 0 ? s->outW : (s->width - cropL);
    int h = s->outH > 0 ? s->outH : (s->height - cropT);
    if (w <= 0 || h <= 0) return;

    if (w > frameWidth) w = frameWidth;
    if (h > 272) h = 272;

    const int nv12 = s->colorFormat == 21;      /* else 19: I420 */
    if (!nv12 && s->colorFormat != 19) return;
    const size_t ySize = (size_t)stride * sliceHeight;
    const size_t cStride = nv12 ? (size_t)stride : ((size_t)stride + 1) / 2;
    const size_t cSlice = ((size_t)sliceHeight + 1) / 2;
    const size_t cLineMax = (size_t)((cropT + h - 1) / 2);
    const size_t needed = nv12 ? ySize + cLineMax * cStride + (size_t)((cropL + w + 1) / 2) * 2
                               : ySize + cStride * cSlice + cLineMax * cStride + (size_t)((cropL + w + 1) / 2);
    if (needed > srcLen) return; /* Failure path: buffer too small */

    const uint8_t *yp = src;
    const uint8_t *up = src + ySize;                         /* NV12: interleaved U,V */
    const uint8_t *vp = nv12 ? up + 1 : up + cStride * cSlice;
    const int cStep = nv12 ? 2 : 1;

    for (int y = 0; y < h; y++) {
        const int srcY = cropT + y;
        const uint8_t *yr = yp + (size_t)srcY * stride;
        const uint8_t *ur = up + (size_t)(srcY / 2) * cStride;
        const uint8_t *vr = vp + (size_t)(srcY / 2) * cStride;
        uint8_t *o8 = dst + (size_t)y * frameWidth * 4;
        uint16_t *o16 = (uint16_t *)(dst + (size_t)y * frameWidth * 2);
        int x = 0;
#if defined(__aarch64__)
        if (!(cropL & 1)) {                    /* chroma pairs start on an even pixel */
            const uint8_t *yr0 = yr + cropL;
            const int c0 = cropL / 2;
            for (; x + 15 < w; x += 16) {
                uint8x8_t u8, v8;
                if (nv12) {
                    const uint8x8x2_t uv = vld2_u8(ur + (size_t)(c0 + x / 2) * 2);
                    u8 = uv.val[0]; v8 = uv.val[1];
                } else {
                    u8 = vld1_u8(ur + c0 + x / 2);
                    v8 = vld1_u8(vr + c0 + x / 2);
                }
                neon_px16(vld1q_u8(yr0 + x), u8, v8, o8 + x * 4, o16 + x, pixelMode);
            }
        }
#endif
        for (; x < w; x++) {
            const int srcX = cropL + x;
            const int cX = (srcX / 2) * cStep;
            const int c = yr[srcX] - 16;
            const int dd = ur[cX] - 128;     /* U (Cb) */
            const int e  = vr[cX] - 128;     /* V (Cr) */
            put_px(o8, o16, x, pixelMode,
                   clamp8((298 * c + 409 * e + 128) >> 8),
                   clamp8((298 * c - 100 * dd - 208 * e + 128) >> 8),
                   clamp8((298 * c + 516 * dd + 128) >> 8));
        }
    }
}

/* ---- Codec Open ------------------------------------------------------------------------ */
static int dec_open(Dec *d) {
    d->codec = AMediaCodec_createDecoderByType("video/avc");
    if (!d->codec) {
        /* Failure path: H.264 decoder unavailable */
        if (mflog()) fprintf(stderr, "h264: AMediaCodec_createDecoderByType(video/avc) failed\n");
        return 0;
    }

    AMediaFormat *fmt = AMediaFormat_new();
    if (!fmt) {
        /* Failure path: format allocation failed */
        AMediaCodec_delete(d->codec);
        d->codec = NULL;
        return 0;
    }

    AMediaFormat_setString(fmt, AMEDIAFORMAT_KEY_MIME, "video/avc");
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_WIDTH, 480);
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT, 272);
    /* No "low-latency": PSP movies use B-frames, and low-latency output may hand pictures out in
     * decode order (a frame jumping back now and then). The worker absorbs the reorder delay. */

    media_status_t st = AMediaCodec_configure(d->codec, fmt, NULL, NULL, 0);
    AMediaFormat_delete(fmt);
    if (st != AMEDIA_OK) {
        /* Failure path: configure failed, release codec */
        if (mflog()) fprintf(stderr, "h264: AMediaCodec_configure failed: %d\n", (int)st);
        AMediaCodec_delete(d->codec);
        d->codec = NULL;
        return 0;
    }

    st = AMediaCodec_start(d->codec);
    if (st != AMEDIA_OK) {
        /* Failure path: start failed, release codec */
        if (mflog()) fprintf(stderr, "h264: AMediaCodec_start failed: %d\n", (int)st);
        AMediaCodec_delete(d->codec);
        d->codec = NULL;
        return 0;
    }

    d->width = 480;
    d->height = 272;
    d->stride = 480;
    d->sliceHeight = 272;
    d->cropLeft = 0;
    d->cropTop = 0;
    d->cropRight = 479;
    d->cropBottom = 271;
    d->outW = 480;
    d->outH = 272;
    d->colorFormat = 0;
    d->nextTimeUs = 0;
    return 1;
}

/* ---- worker thread ---------------------------------------------------------------------- */
static void fail_locked(Dec *d, const char *what, int code) {
    log_error_once(what, code);
    d->failed = 1;
    pthread_cond_broadcast(&d->condOut);
}

/* Copy a decoded output buffer into the ring (called with mu held, ring not full). */
static void slot_push_locked(Dec *d, const uint8_t *src, uint32_t len) {
    Slot *s = &d->slots[(d->qHead + d->qCount) % MC_OUT_SLOTS];
    if (!buf_reserve(&s->yuv, &s->cap, len)) return;        /* OOM: the picture is lost */
    memcpy(s->yuv, src, len);
    s->len = len;
    s->width = d->width; s->height = d->height;
    s->stride = d->stride; s->sliceHeight = d->sliceHeight;
    s->cropLeft = d->cropLeft; s->cropTop = d->cropTop;
    s->outW = d->outW; s->outH = d->outH;
    s->colorFormat = d->colorFormat;
    d->qCount++;
}

static void *dec_worker(void *arg) {
    Dec *d = (Dec *)arg;
    pthread_setname_np(pthread_self(), "H264Dec");
    uint8_t *au = NULL; uint32_t auCap = 0, auLen = 0;   /* access unit waiting for an input buffer */
    int inBlocked = 0;                                   /* the codec refused input last time */

    pthread_mutex_lock(&d->mu);
    for (;;) {
        for (;;) {
            if (d->stop || d->failed) goto out;
            const int ringFree = d->qCount < MC_OUT_SLOTS;
            const int canOut = ringFree && !d->eosOut && (d->inFlight > 0 || d->eosIn);
            const int haveIn = auLen > 0 || au_ready(d) || (d->eos && !d->eosIn && d->esCur >= d->esLen);
            /* input the codec keeps refusing while the ring is full only frees up when the game
             * takes a picture: sleep until then instead of spinning */
            const int canIn = haveIn && !(inBlocked && !ringFree);
            if (canIn || canOut) break;
            pthread_cond_wait(&d->condIn, &d->mu);
            inBlocked = 0;
        }
        /* take the next access unit out of the fifo */
        int sendEos = 0;
        if (auLen == 0 && au_ready(d)) {
            const uint32_t end = next_aud(d, d->esCur + 4);
            const uint32_t len = end - d->esCur;
            if (len > 0 && buf_reserve(&au, &auCap, len)) { memcpy(au, d->es + d->esCur, len); auLen = len; }
            d->esCur = end;
            es_compact(d);
        } else if (auLen == 0 && d->eos && !d->eosIn && d->esCur >= d->esLen) {
            sendEos = 1;
        }
        const int ringFree = d->qCount < MC_OUT_SLOTS;
        pthread_mutex_unlock(&d->mu);

        /* input */
        int queued = 0;
        if (auLen > 0 || sendEos) {
            const ssize_t inIdx = AMediaCodec_dequeueInputBuffer(d->codec, 1000);
            if (inIdx >= 0) {
                size_t bufSize = 0;
                uint8_t *buf = AMediaCodec_getInputBuffer(d->codec, (size_t)inIdx, &bufSize);
                media_status_t st;
                if (sendEos) {
                    st = AMediaCodec_queueInputBuffer(d->codec, (size_t)inIdx, 0, 0, (uint64_t)d->nextTimeUs,
                                                      AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
                } else if (!buf || bufSize < auLen) {
                    AMediaCodec_queueInputBuffer(d->codec, (size_t)inIdx, 0, 0, 0, 0);
                    pthread_mutex_lock(&d->mu);
                    fail_locked(d, "getInputBuffer size", (int)bufSize);
                    continue;
                } else {
                    memcpy(buf, au, auLen);
                    st = AMediaCodec_queueInputBuffer(d->codec, (size_t)inIdx, 0, auLen, (uint64_t)d->nextTimeUs, 0);
                    d->nextTimeUs += 33367;      /* ~29.97 fps (33.367 ms) */
                }
                pthread_mutex_lock(&d->mu);
                if (st != AMEDIA_OK) { fail_locked(d, "queueInputBuffer", (int)st); continue; }
                if (sendEos) d->eosIn = 1; else d->inFlight++;
                pthread_mutex_unlock(&d->mu);
                auLen = 0;
                queued = 1;
            } else if (inIdx != AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
                pthread_mutex_lock(&d->mu);
                fail_locked(d, "dequeueInputBuffer", (int)inIdx);
                continue;
            }
        }
        inBlocked = (auLen > 0 || sendEos) && !queued;

        /* output: wait a little for a picture (shorter while input is still pending) */
        pthread_mutex_lock(&d->mu);
        const int wantOut = ringFree && !d->eosOut && (d->inFlight > 0 || d->eosIn);
        pthread_mutex_unlock(&d->mu);
        if (wantOut) {
            AMediaCodecBufferInfo info;
            memset(&info, 0, sizeof(info));
            const ssize_t outIdx = AMediaCodec_dequeueOutputBuffer(d->codec, &info, auLen > 0 ? 1000 : 4000);
            if (outIdx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
                handle_format_change(d);
            } else if (outIdx >= 0) {
                size_t outBufSize = 0;
                uint8_t *buf = AMediaCodec_getOutputBuffer(d->codec, (size_t)outIdx, &outBufSize);
                if (buf && info.size > 0 && d->colorFormat == 0) handle_format_change(d);
                if (buf && info.size > 0 && d->colorFormat != 19 && d->colorFormat != 21) {
                    static int s_logged_color = 0;  /* e.g. 0x7FA30C04: no frame, but keep counting */
                    if (!s_logged_color) {
                        s_logged_color = 1;
                        fprintf(stderr, "h264: unsupported color format %d (0x%x)\n", d->colorFormat, d->colorFormat);
                    }
                }
                pthread_mutex_lock(&d->mu);
                if (info.size > 0) {
                    if (d->inFlight > 0) d->inFlight--;
                    if (buf && (d->colorFormat == 19 || d->colorFormat == 21) &&
                        (size_t)info.offset < outBufSize && (size_t)info.size <= outBufSize - (size_t)info.offset)
                        slot_push_locked(d, buf + info.offset, (uint32_t)info.size);
                }
                if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) { d->eosOut = 1; d->inFlight = 0; }
                pthread_cond_broadcast(&d->condOut);
                pthread_mutex_unlock(&d->mu);
                AMediaCodec_releaseOutputBuffer(d->codec, (size_t)outIdx, false);
            } else if (outIdx != AMEDIACODEC_INFO_TRY_AGAIN_LATER && outIdx != AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
                pthread_mutex_lock(&d->mu);
                fail_locked(d, "dequeueOutputBuffer", (int)outIdx);
                continue;
            }
        }
        pthread_mutex_lock(&d->mu);
    }
out:
    pthread_mutex_unlock(&d->mu);
    free(au);
    return NULL;
}

static int worker_start(Dec *d) {
    pthread_mutex_init(&d->mu, NULL);
    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&d->condIn, &ca);
    pthread_cond_init(&d->condOut, &ca);
    pthread_condattr_destroy(&ca);
    if (pthread_create(&d->th, NULL, dec_worker, d) != 0) {
        pthread_cond_destroy(&d->condIn);
        pthread_cond_destroy(&d->condOut);
        pthread_mutex_destroy(&d->mu);
        return 0;
    }
    d->thStarted = 1;
    return 1;
}

static void dec_free(Dec *d) {
    if (d->thStarted) {
        pthread_mutex_lock(&d->mu);
        d->stop = 1;
        pthread_cond_broadcast(&d->condIn);
        pthread_mutex_unlock(&d->mu);
        pthread_join(d->th, NULL);
        pthread_cond_destroy(&d->condIn);
        pthread_cond_destroy(&d->condOut);
        pthread_mutex_destroy(&d->mu);
    }
    if (d->codec) {
        AMediaCodec_stop(d->codec);
        AMediaCodec_delete(d->codec);
    }
    for (int i = 0; i < MC_OUT_SLOTS; i++) free(d->slots[i].yuv);
    free(d->lastFrame);
    free(d->ps);
    free(d->es);
    memset(d, 0, sizeof(*d));              /* slot becomes free */
}

/* ================= public API (called from mpeg.c) ================= */

int sr_h264_create(void) {
    if (getenv("SR_NOH264")) return -1;
    for (int i = 0; i < MAX_DEC; i++) if (!s_dec[i].used) {
        Dec *d = &s_dec[i];
        memset(d, 0, sizeof(*d));
        d->used = 1;
        if (!dec_open(d) || !worker_start(d)) {
            /* Failure path: codec or thread initialization failed, clean up everything */
            dec_free(d);
            return -1;
        }
        if (mflog()) fprintf(stderr, "h264: android decoder %d open\n", i);
        return i;
    }
    return -1; /* Failure path: no free decoder slots */
}

void sr_h264_destroy(int id) {
    /* Failure path: invalid or already destroyed id does nothing */
    if (id < 0 || id >= MAX_DEC || !s_dec[id].used) return;
    dec_free(&s_dec[id]);
}

void sr_h264_feed(int id, const uint8_t *data, uint32_t len) {
    /* Failure path: invalid id, already failed decoder, or null data */
    if (id < 0 || id >= MAX_DEC || !s_dec[id].used || !data || !len) return;
    Dec *d = &s_dec[id];
    pthread_mutex_lock(&d->mu);
    if (!d->failed && buf_reserve(&d->ps, &d->psCap, d->psLen + len)) {
        memcpy(d->ps + d->psLen, data, len);
        d->psLen += len;
        while (ps_parse_one(d)) {}
        if (d->psPos > (1u << 20)) {            /* drop the parsed prefix */
            memmove(d->ps, d->ps + d->psPos, d->psLen - d->psPos);
            d->psLen -= d->psPos;
            d->psPos = 0;
        }
        pthread_cond_signal(&d->condIn);
    }
    pthread_mutex_unlock(&d->mu);
}

uint32_t sr_h264_pending_bytes(int id) {
    /* Failure path: invalid id returns 0 */
    if (id < 0 || id >= MAX_DEC || !s_dec[id].used) return 0;
    Dec *d = &s_dec[id];
    pthread_mutex_lock(&d->mu);
    uint32_t es = d->esLen - d->esCur;
    uint32_t ps = d->psLen - d->psPos;
    /* Pictures still inside the codec or waiting in the ring count too (one packet each):
     * otherwise the movie was declared over as soon as the compressed data was handed over,
     * cutting the last ~1 s of video and audio. */
    uint32_t pics = d->failed ? 0 : (uint32_t)(d->qCount + (d->eosOut ? 0 : d->inFlight));
    pthread_mutex_unlock(&d->mu);
    return (ps >= 2048 ? ps : 0) + es + pics * 2048u;
}

static void wait_picture_locked(Dec *d, int ms) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_nsec += (long)ms * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec += ts.tv_nsec / 1000000000L; ts.tv_nsec %= 1000000000L; }
    while (d->qCount == 0 && !d->eosOut && !d->failed)
        if (pthread_cond_timedwait(&d->condOut, &d->mu, &ts) != 0) break;
}

/* One call per movie frame. A miss shifts the picture one frame later for good (the movie ended
 * ~3 s behind its audio before this was handled), so: wait a little for the picture when none is
 * ready, and after a miss drop pictures already waiting to catch up with the audio. */
int sr_h264_frame(int id, int eos, uint8_t *dst, int frameWidth, int pixelMode) {
    if (id < 0 || id >= MAX_DEC || !s_dec[id].used) return -1;
    Dec *d = &s_dec[id];
    if (!d->codec) return 0;
    const uint32_t fbBytes = (dst && frameWidth > 0 && pixelMode >= 0 && pixelMode <= 3)
        ? (uint32_t)frameWidth * 272u * (pixelMode == 3 ? 4u : 2u) : 0u;

    pthread_mutex_lock(&d->mu);
    if (eos && !d->eos) { d->eos = 1; pthread_cond_signal(&d->condIn); }
    if (d->qCount == 0 && !d->eosOut && !d->failed) {
        const int work = d->esCur < d->esLen || d->inFlight > 0 || (d->eos && !d->eosOut);
        /* a 480x272 picture takes ~2 ms; before the first one the decoder may still need more
         * input (and the reorder delay), so only wait briefly then */
        if (work) wait_picture_locked(d, d->started ? 24 : 8);
    }
    if (d->qCount == 0) {
        if (d->started) d->behind++;
        const int behind = d->behind;
        pthread_mutex_unlock(&d->mu);
        if (mflog()) fprintf(stderr, "h264: no picture this frame (behind %d)\n", behind);
        if (fbBytes && d->lastFrame && d->lastFrameLen == fbBytes) memcpy(dst, d->lastFrame, fbBytes);
        return 0;
    }
    /* Catch up: for every frame we missed, drop one picture that is already waiting. */
    while (d->behind > 0 && d->qCount > 1) {
        d->qHead = (d->qHead + 1) % MC_OUT_SLOTS;
        d->qCount--;
        d->behind--;
        if (mflog()) fprintf(stderr, "h264: caught up one frame (behind %d)\n", d->behind);
    }
    /* the head slot is ours until qCount drops: the worker only writes behind it */
    const Slot *s = &d->slots[d->qHead];
    pthread_mutex_unlock(&d->mu);

    if (fbBytes) {
        convert_frame(s, dst, frameWidth, pixelMode);
        if (buf_reserve(&d->lastFrame, &d->lastFrameCap, fbBytes)) {
            memcpy(d->lastFrame, dst, fbBytes);
            d->lastFrameLen = fbBytes;
        }
    }

    pthread_mutex_lock(&d->mu);
    d->qHead = (d->qHead + 1) % MC_OUT_SLOTS;
    d->qCount--;
    d->started = 1;
    pthread_cond_signal(&d->condIn);
    pthread_mutex_unlock(&d->mu);
    return 1;
}
