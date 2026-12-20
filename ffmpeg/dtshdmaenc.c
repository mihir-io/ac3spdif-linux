// SPDX-License-Identifier: MIT
// Native FFmpeg registration. Installed into libavcodec by build-ffmpeg.sh.
#include "codec_internal.h"
#include "dtshdma.h"

static int ma_init(AVCodecContext *ctx)
{
    return ac3spdif_ma_init(ctx->priv_data, ctx);
}

static int ma_encode(AVCodecContext *ctx, AVPacket *pkt, const AVFrame *frame, int *got)
{
    int ret = ac3spdif_ma_encode(ctx->priv_data, pkt, frame);
    *got = ret >= 0;
    return ret;
}

static int ma_close(AVCodecContext *ctx)
{
    ac3spdif_ma_close(ctx->priv_data);
    return 0;
}

const FFCodec ff_dtshdma_encoder = {
    .p.name          = "dtshdma",
    CODEC_LONG_NAME("DTS-HD Master Audio (DTS core + XLL)"),
    .p.type          = AVMEDIA_TYPE_AUDIO,
    .p.id            = AV_CODEC_ID_DTS,
    .p.capabilities  = AV_CODEC_CAP_EXPERIMENTAL,
    .priv_data_size  = sizeof(DtsMaContext),
    .init            = ma_init,
    .close           = ma_close,
    FF_CODEC_ENCODE_CB(ma_encode),
    .caps_internal   = FF_CODEC_CAP_INIT_CLEANUP,
    CODEC_SAMPLEFMTS(AV_SAMPLE_FMT_S32),
    CODEC_SAMPLERATES(48000),
    CODEC_CH_LAYOUTS(AV_CHANNEL_LAYOUT_STEREO, AV_CHANNEL_LAYOUT_5POINT1,
                     AV_CHANNEL_LAYOUT_7POINT1),
};
