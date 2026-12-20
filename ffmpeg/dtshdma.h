// SPDX-License-Identifier: MIT
// Shared by the libavcodec encoder and the system-FFmpeg build of ac3spdif.
#ifndef AC3SPDIF_DTSHDMA_H
#define AC3SPDIF_DTSHDMA_H

#include "libavcodec/avcodec.h"

// FFmpeg 6.0 predates the AV_PROFILE_* names.
#ifndef AV_PROFILE_DTS_HD_MA
#define AV_PROFILE_DTS_HD_MA FF_PROFILE_DTS_HD_MA
#endif

typedef struct DtsMaContext {
    int precision;
    AVCodecContext *core;
    AVCodecContext *decoder;
    AVFrame *decoded;
    AVFrame *mix;
} DtsMaContext;

int ac3spdif_ma_init(DtsMaContext *s, AVCodecContext *avctx);
int ac3spdif_ma_encode(DtsMaContext *s, AVPacket *packet, const AVFrame *frame);
void ac3spdif_ma_close(DtsMaContext *s);

#endif
