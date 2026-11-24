/* H.264 movie decode on Android. First stage: no decoder (sr_h264_create fails), which mpeg.c
 * already handles: movies play their audio with no picture. To be replaced by an AMediaCodec
 * decoder with the same API as h264_mf.c. */
#include <stdint.h>
int  sr_h264_create(void) { return -1; }
void sr_h264_destroy(int id) { (void)id; }
void sr_h264_feed(int id, const uint8_t *data, uint32_t len) { (void)id; (void)data; (void)len; }
uint32_t sr_h264_pending_bytes(int id) { (void)id; return 0; }
int  sr_h264_frame(int id, int eos, uint8_t *dst, int frameWidth, int pixelMode) {
    (void)id; (void)eos; (void)dst; (void)frameWidth; (void)pixelMode; return 0;
}
