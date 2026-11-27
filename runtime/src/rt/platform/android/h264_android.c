/* H.264 video decode for sceMpeg (PSMF movies) on Android via NDK AMediaCodec.
 *
 * Replaces the Windows Media Foundation implementation (h264_mf.c) on Android.
 * Demuxes MPEG-PS packets into an H.264 elementary stream (annex-B), feeds access
 * units into AMediaCodec ("video/avc"), and converts decoded YUV frames (NV12 or
 * I420) into the requested PSP pixel format (5650, 5551, 4444, 8888).
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdbool.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <media/NdkMediaError.h>

typedef struct {
    int used;
    AMediaCodec *codec;
    int width, height;
    int stride, sliceHeight;
    int cropLeft, cropTop, cropRight, cropBottom;
    int outW, outH;
    int colorFormat;
    int failed;
    int drained;
    /* MPEG-PS input accumulation (unparsed tail) */
    uint8_t *ps; uint32_t psLen, psCap, psPos;
    /* Demuxed H.264 ES byte fifo; esCur = first byte not yet handed to the decoder */
    uint8_t *es; uint32_t esLen, esCap, esCur;
    int64_t nextTimeUs;            /* Synthetic input timestamp in microseconds */
    int behind;                    /* frames the game asked for but got none (once frames flow) */
    int started;                   /* first frame delivered */
    int inFlight;                  /* pictures queued into the codec and not yet out */
    int eosOut;                    /* the codec returned its end-of-stream buffer */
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
    (void)pts;                      /* pictures are delimited by AUD NALs, not PTS (feed_one) */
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

static void convert_frame(Dec *d, const uint8_t *src, uint32_t srcLen,
                          uint8_t *dst, int frameWidth, int pixelMode) {
    /* Failure path: invalid parameters - do not write to dst */
    if (!dst || frameWidth <= 0 || pixelMode < 0 || pixelMode > 3) return;

    int stride = d->stride > 0 ? d->stride : d->width;
    int sliceHeight = d->sliceHeight > 0 ? d->sliceHeight : d->height;
    if (stride <= 0 || sliceHeight <= 0) return; /* Failure path: invalid dimensions */

    int cropL = d->cropLeft >= 0 ? d->cropLeft : 0;
    int cropT = d->cropTop >= 0 ? d->cropTop : 0;
    int w = d->outW > 0 ? d->outW : (d->width - cropL);
    int h = d->outH > 0 ? d->outH : (d->height - cropT);
    if (w <= 0 || h <= 0) return;

    if (w > frameWidth) w = frameWidth;
    if (h > 272) h = 272;

    if (d->colorFormat == 21) {
        /* NV12 (COLOR_FormatYUV420SemiPlanar): Y plane followed by interleaved UV */
        size_t ySize = (size_t)stride * sliceHeight;
        size_t uvLineMax = (size_t)((cropT + h - 1) / 2);
        size_t needed = ySize + uvLineMax * stride + (size_t)((cropL + w + 1) / 2) * 2;
        if (needed > srcLen) return; /* Failure path: buffer too small */

        const uint8_t *yp = src;
        const uint8_t *uvp = src + ySize;

        for (int y = 0; y < h; y++) {
            int srcY = cropT + y;
            const uint8_t *yr = yp + (size_t)srcY * stride;
            const uint8_t *uv = uvp + (size_t)(srcY / 2) * stride;
            uint8_t *o8 = dst + (size_t)y * frameWidth * 4;
            uint16_t *o16 = (uint16_t *)(dst + (size_t)y * frameWidth * 2);

            for (int x = 0; x < w; x++) {
                int srcX = cropL + x;
                int c = yr[srcX] - 16;
                int uvIdx = (srcX / 2) * 2;
                int dd = uv[uvIdx] - 128;     /* U (Cb) */
                int e  = uv[uvIdx + 1] - 128; /* V (Cr) */

                int r = clamp8((298 * c + 409 * e + 128) >> 8);
                int g = clamp8((298 * c - 100 * dd - 208 * e + 128) >> 8);
                int b = clamp8((298 * c + 516 * dd + 128) >> 8);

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
        }
    } else if (d->colorFormat == 19) {
        /* I420 (COLOR_FormatYUV420Planar): Y plane followed by planar U then planar V */
        size_t ySize = (size_t)stride * sliceHeight;
        size_t cStride = ((size_t)stride + 1) / 2;
        size_t cSlice = ((size_t)sliceHeight + 1) / 2;
        size_t uSize = cStride * cSlice;
        size_t cLineMax = (size_t)((cropT + h - 1) / 2);
        size_t needed = ySize + uSize + cLineMax * cStride + (size_t)((cropL + w + 1) / 2);
        if (needed > srcLen) return; /* Failure path: buffer too small */

        const uint8_t *yp = src;
        const uint8_t *up = src + ySize;
        const uint8_t *vp = up + uSize;

        for (int y = 0; y < h; y++) {
            int srcY = cropT + y;
            const uint8_t *yr = yp + (size_t)srcY * stride;
            int cY = srcY / 2;
            const uint8_t *ur = up + (size_t)cY * cStride;
            const uint8_t *vr = vp + (size_t)cY * cStride;
            uint8_t *o8 = dst + (size_t)y * frameWidth * 4;
            uint16_t *o16 = (uint16_t *)(dst + (size_t)y * frameWidth * 2);

            for (int x = 0; x < w; x++) {
                int srcX = cropL + x;
                int c = yr[srcX] - 16;
                int cX = srcX / 2;
                int dd = ur[cX] - 128; /* U (Cb) */
                int e  = vr[cX] - 128; /* V (Cr) */

                int r = clamp8((298 * c + 409 * e + 128) >> 8);
                int g = clamp8((298 * c - 100 * dd - 208 * e + 128) >> 8);
                int b = clamp8((298 * c + 516 * dd + 128) >> 8);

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
                    default: /* 8888 */
                        o8[x * 4 + 0] = (uint8_t)r;
                        o8[x * 4 + 1] = (uint8_t)g;
                        o8[x * 4 + 2] = (uint8_t)b;
                        o8[x * 4 + 3] = 0xFF;
                        break;
                }
            }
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
    AMediaFormat_setInt32(fmt, "low-latency", 1);   /* Android 11+: emit each picture as soon as decoded */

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

/* Push next access unit into the decoder. Returns: 1 on progress, 0 on try again later, -1 on failure, 2 if incomplete */
static int feed_one(Dec *d, int eos) {
    if (d->esCur >= d->esLen) return 2;
    uint32_t end = next_aud(d, d->esCur + 4);
    if (end >= d->esLen && !eos) return 2;  /* Picture incomplete: wait for more feed */
    uint32_t len = end - d->esCur;

    /* Failure path / timeout bound: timeout 2000 us (<= 2 ms) */
    ssize_t inIdx = AMediaCodec_dequeueInputBuffer(d->codec, 2000);
    if (inIdx == AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
        return 0; /* Input queue full: drain output first */
    }
    if (inIdx < 0) {
        /* Failure path: error from dequeueInputBuffer */
        log_error_once("dequeueInputBuffer", (int)inIdx);
        return -1;
    }

    size_t bufSize = 0;
    uint8_t *buf = AMediaCodec_getInputBuffer(d->codec, (size_t)inIdx, &bufSize);
    if (!buf || bufSize < len) {
        /* Failure path: input buffer unavailable or too small */
        log_error_once("getInputBuffer size", (int)bufSize);
        AMediaCodec_queueInputBuffer(d->codec, (size_t)inIdx, 0, 0, 0, 0);
        return -1;
    }

    memcpy(buf, d->es + d->esCur, len);
    media_status_t st = AMediaCodec_queueInputBuffer(d->codec, (size_t)inIdx, 0, len,
                                                     (uint64_t)d->nextTimeUs, 0);
    if (st != AMEDIA_OK) {
        /* Failure path: queueInputBuffer failed */
        log_error_once("queueInputBuffer", (int)st);
        return -1;
    }

    d->esCur = end;
    d->inFlight++;
    d->nextTimeUs += 33367; /* ~29.97 fps (33.367 ms) */
    es_compact(d);
    return 1;
}

/* Pull one decoded frame. 1 = frame written, 0 = need more input/no frame, -1 = failure */
static int pump_out(Dec *d, uint8_t *dst, int frameWidth, int pixelMode, int64_t timeoutUs) {
    for (;;) {
        AMediaCodecBufferInfo info;
        memset(&info, 0, sizeof(info));
        /* Failure path / timeout bound: non-blocking dequeue output buffer (0 us) */
        ssize_t outIdx = AMediaCodec_dequeueOutputBuffer(d->codec, &info, timeoutUs);

        if (outIdx == AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
            return 0; /* No output frame ready yet */
        }
        if (outIdx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            handle_format_change(d);
            continue; /* Format updated, retry output dequeue */
        }
        if (outIdx == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
            continue; /* Deprecated output buffer table changed notification, retry */
        }
        if (outIdx < 0) {
            /* Failure path: AMediaCodec error during dequeueOutputBuffer */
            log_error_once("dequeueOutputBuffer", (int)outIdx);
            d->failed = 1;
            return -1;
        }

        /* Failure path / EOS tracking: stream completed */
        if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) {
            d->drained = 1;
            d->eosOut = 1;
            d->inFlight = 0;
        }

        /* Failure path / empty buffer: release output buffer immediately */
        if (info.size <= 0) {
            AMediaCodec_releaseOutputBuffer(d->codec, (size_t)outIdx, false);
            if (d->drained) return 0;
            continue;
        }

        size_t outBufSize = 0;
        uint8_t *buf = AMediaCodec_getOutputBuffer(d->codec, (size_t)outIdx, &outBufSize);
        if (!buf) {
            /* Failure path: getOutputBuffer returned null, release and return */
            log_error_once("getOutputBuffer null", 0);
            AMediaCodec_releaseOutputBuffer(d->codec, (size_t)outIdx, false);
            return 0;
        }

        if (d->colorFormat == 0) {
            handle_format_change(d);
        }

        /* Failure path: unsupported color format (e.g. 0x7FA30C04), log once and return no frame */
        if (d->colorFormat != 19 && d->colorFormat != 21) {
            static int s_logged_color = 0;
            if (!s_logged_color) {
                s_logged_color = 1;
                fprintf(stderr, "h264: unsupported color format %d (0x%x)\n", d->colorFormat, d->colorFormat);
            }
            AMediaCodec_releaseOutputBuffer(d->codec, (size_t)outIdx, false);
            return 0;
        }

        if (d->inFlight > 0) d->inFlight--;
        /* Valid frame conversion */
        if (dst && frameWidth > 0 && pixelMode >= 0 && pixelMode <= 3) {
            if ((size_t)info.offset < outBufSize && (size_t)info.size <= outBufSize - (size_t)info.offset) {
                const uint8_t *src = buf + info.offset;
                convert_frame(d, src, (uint32_t)info.size, dst, frameWidth, pixelMode);
            }
        }

        /* Failure path / invariant: output buffer ALWAYS released */
        AMediaCodec_releaseOutputBuffer(d->codec, (size_t)outIdx, false);
        return 1;
    }
}

/* ================= public API (called from mpeg.c) ================= */

int sr_h264_create(void) {
    if (getenv("SR_NOH264")) return -1;
    for (int i = 0; i < MAX_DEC; i++) if (!s_dec[i].used) {
        Dec *d = &s_dec[i];
        memset(d, 0, sizeof(*d));
        d->used = 1;
        if (!dec_open(d)) {
            /* Failure path: codec initialization failed, clean up everything */
            if (d->codec) {
                AMediaCodec_delete(d->codec);
                d->codec = NULL;
            }
            free(d->ps); free(d->es);
            memset(d, 0, sizeof(*d));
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
    Dec *d = &s_dec[id];
    if (d->codec) {
        AMediaCodec_stop(d->codec);
        AMediaCodec_delete(d->codec);
        d->codec = NULL;
    }
    free(d->ps);
    free(d->es);
    /* Slot becomes free */
    memset(d, 0, sizeof(*d));
}

void sr_h264_feed(int id, const uint8_t *data, uint32_t len) {
    /* Failure path: invalid id, already failed decoder, or null data */
    if (id < 0 || id >= MAX_DEC || !s_dec[id].used || !data || !len) return;
    Dec *d = &s_dec[id];
    if (d->failed) return;
    if (!buf_reserve(&d->ps, &d->psCap, d->psLen + len)) return; /* Failure path: OOM */
    memcpy(d->ps + d->psLen, data, len);
    d->psLen += len;
    while (ps_parse_one(d)) {}
    if (d->psPos > (1u << 20)) {            /* drop the parsed prefix */
        memmove(d->ps, d->ps + d->psPos, d->psLen - d->psPos);
        d->psLen -= d->psPos;
        d->psPos = 0;
    }
}

uint32_t sr_h264_pending_bytes(int id) {
    /* Failure path: invalid id returns 0 */
    if (id < 0 || id >= MAX_DEC || !s_dec[id].used) return 0;
    Dec *d = &s_dec[id];
    uint32_t es = d->esLen - d->esCur;
    uint32_t ps = d->psLen - d->psPos;
    /* Pictures still inside the codec count too (one packet each): otherwise the movie was declared
     * over as soon as the compressed data was handed over, cutting the last ~1 s of video and audio. */
    uint32_t inside = (!d->failed && !d->eosOut && d->inFlight > 0) ? (uint32_t)d->inFlight * 2048u : 0;
    return (ps >= 2048 ? ps : 0) + es + inside;
}

/* Hand every complete access unit we have to the decoder (until its input queue is full).
 * Returns -1 on failure, else 0. */
static int feed_all(Dec *d, int eos) {
    for (int guard = 0; guard < 4096; guard++) {
        if (d->esCur < d->esLen) {
            int f = feed_one(d, eos);
            if (f < 0) return -1;
            if (f == 0 || f == 2) return 0;      /* input full / next picture incomplete */
        } else if (eos && !d->drained) {
            ssize_t inIdx = AMediaCodec_dequeueInputBuffer(d->codec, 2000);
            if (inIdx == AMEDIACODEC_INFO_TRY_AGAIN_LATER) return 0;
            if (inIdx < 0) { log_error_once("dequeueInputBuffer EOS", (int)inIdx); return -1; }
            media_status_t st = AMediaCodec_queueInputBuffer(d->codec, (size_t)inIdx, 0, 0,
                                                             (uint64_t)d->nextTimeUs,
                                                             AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
            if (st != AMEDIA_OK) { log_error_once("queueInputBuffer EOS", (int)st); return -1; }
            d->drained = 1;
            return 0;
        } else {
            return 0;
        }
    }
    return 0;
}

/* One call per movie frame. Hardware decoders (Qualcomm c2.qti.*) are asynchronous: polling the
 * output with no wait missed ~9% of frames, and every miss shifted the picture one frame later
 * for good (the movie ended ~3 s behind its audio). Now we wait a little for the picture, and
 * when a miss happened anyway, later calls drop queued pictures to catch up with the audio. */
int sr_h264_frame(int id, int eos, uint8_t *dst, int frameWidth, int pixelMode) {
    if (id < 0 || id >= MAX_DEC || !s_dec[id].used) return -1;
    Dec *d = &s_dec[id];
    if (d->failed || !d->codec) return 0;

    int got = 0;
    for (int tries = 0; tries < 8 && !got; tries++) {
        if (feed_all(d, eos) < 0) { d->failed = 1; return 0; }
        /* wait up to ~24 ms in total once frames flow (a 480x272 picture takes ~2 ms); before
         * the first picture the decoder may still need more input, so only poll briefly */
        int r = pump_out(d, dst, frameWidth, pixelMode, d->started ? 3000 : 1000);
        if (r < 0) { d->failed = 1; return 0; }
        if (r > 0) got = 1;
        else if (!d->started && d->esCur >= d->esLen) break;   /* needs more feed first */
    }
    if (!got) {
        if (d->started) d->behind++;
        if (mflog()) fprintf(stderr, "h264: no picture this frame (behind %d)\n", d->behind);
        return 0;
    }
    d->started = 1;
    /* Catch up: for every frame we missed, drop one picture that is already waiting. */
    while (d->behind > 0) {
        feed_all(d, eos);
        int r = pump_out(d, dst, frameWidth, pixelMode, 0);
        if (r <= 0) break;
        d->behind--;
        if (mflog()) fprintf(stderr, "h264: caught up one frame (behind %d)\n", d->behind);
    }
    return 1;
}
