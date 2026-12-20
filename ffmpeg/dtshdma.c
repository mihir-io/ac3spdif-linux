// SPDX-License-Identifier: MIT
// DTS-HD MA, 48 kHz, 16/24-bit, 512 samples. ETSI TS 102 114 sections 7 and 8.
// 24-bit XLL can use a fixed-point core correction. For the smaller 16-bit
// carrier budget, store each channel independently to bound worst-case size.
#include "dtshdma.h"
#include "libavutil/crc.h"
#include "libavutil/intreadwrite.h"

#include <string.h>

enum {
    SAMPLES = 512, SEGMENT = 256, MAX_CHANNELS = 8,
    EXSS_HEADER = 32, COMMON_HEADER = 14, CHANNEL_HEADER = 16, NAVI = 6
};

// The bit writer operates on zero-filled, pre-sized fields, MSB first.
// Checking the field boundary also catches mistakes in the size calculations.
typedef struct Bits {
    uint8_t *data;
    int pos, limit;
} Bits;

static void put(Bits *b, int count, uint32_t value)
{
    if (b->pos + count > b->limit) {
        b->pos = b->limit + 1;
        return;
    }
    while (count > 0) {
        int avail = 8 - (b->pos & 7);
        int take = count < avail ? count : avail;
        count -= take;
        b->data[b->pos / 8] |= ((value >> count) & ((1u << take) - 1)) << (avail - take);
        b->pos += take;
    }
}

static int finish_header(Bits *b, int skip)
{
    const AVCRC *table = av_crc_get_table(AV_CRC_16_CCITT);
    int end = b->limit / 8;
    if (b->pos > b->limit)
        return AVERROR_BUG;
    // libavutil returns the non-reflected CCITT remainder byte swapped.
    AV_WL16(b->data + end, av_crc(table, 0xffff, b->data + skip, end - skip));
    return 0;
}

static int exss_header(uint8_t *dst, int channels, int xll_size, int precision)
{
    Bits b = {dst, 0, 8 * (EXSS_HEADER - 2)};
    const int descriptor_bytes = channels == 8 ? 15 : 14;
    int descriptor_end;

    put(&b, 32, 0x64582025);
    put(&b, 8, 0);                         // user bits
    put(&b, 3, 0);                         // substream 0, short sizes
    put(&b, 8, EXSS_HEADER - 1);
    put(&b, 16, EXSS_HEADER + xll_size - 1);
    put(&b, 1, 1);                         // static fields
    put(&b, 2, 2);                         // 48 kHz clock
    put(&b, 3, 0);                         // 512 ticks
    put(&b, 7, 0);                         // no timestamp, one presentation and asset
    put(&b, 1, 1);                         // active substream
    put(&b, 8, 1);                         // active asset
    put(&b, 1, 0);                         // no mixing metadata
    put(&b, 16, xll_size - 1);

    descriptor_end = b.pos + descriptor_bytes * 8;
    put(&b, 9, descriptor_bytes - 1);
    put(&b, 6, 0);                         // asset 0, no text fields
    put(&b, 5, precision - 1);
    put(&b, 4, 12);                        // 48 kHz
    put(&b, 8, channels - 1);
    put(&b, 1, 1);                         // one channel per speaker
    if (channels > 2) put(&b, 1, 0);       // no embedded stereo
    if (channels > 6) put(&b, 1, 0);       // no embedded 5.1 in XLL
    put(&b, 1, 1);
    put(&b, 2, channels == 8 ? 2 : 0);
    put(&b, channels == 8 ? 12 : 4, channels == 8 ? 0x84b : channels == 6 ? 0xf : 2);
    put(&b, 5, 0);                         // no remaps, DRC or dialnorm
    put(&b, 2, 0);                         // multiple coding components
    put(&b, 12, 0x201);                    // core substream + XLL
    put(&b, 16, xll_size - 1);
    put(&b, 1, 1);                         // XLL sync at every frame
    put(&b, 10, 0);                        // no smoothing buffer or delay
    put(&b, 16, 0);                        // sync offset
    put(&b, 3, 0);                         // HD stream ID
    if (b.pos > descriptor_end) return AVERROR_BUG;
    b.pos = descriptor_end;
    put(&b, 1, 1);                         // backward-compatible core
    put(&b, 5, 0);                         // substream 0, asset 0
    return finish_header(&b, 5);
}

typedef struct Channel {
    int order;
    int width[2];
    int32_t residual[SAMPLES];
} Channel;

static uint32_t fold(int32_t value)
{
    return ((uint32_t)value << 1) ^ -(uint32_t)(value < 0);
}

// Choose the cheapest fixed predictor independently per channel. Prediction
// spans both segments but the linear code width can change halfway through.
// Order 0 needs at most 25 bits for the difference of two 24-bit signals.
static void analyse(Channel *ch, const int32_t *src, int stride, const int32_t *core, int precision)
{
    int32_t work[SAMPLES];
    int best = 100;
    for (int i = 0; i < SAMPLES; ++i)
        work[i] = precision == 16 ? av_clip_int16(((int64_t)src[i * stride] + 32768) >> 16)
                                 : (src[i * stride] >> 8) - (core ? core[i] >> 8 : 0);
    for (int order = 0; order <= 3; ++order) {
        int widths[2] = {0};
        if (order)
            for (int i = SAMPLES - 1; i > 0; --i)
                work[i] -= work[i - 1];
        for (int seg = 0; seg < 2; ++seg) {
            uint32_t used = 0;
            for (int i = 0; i < SEGMENT; ++i)
                used |= fold(work[seg * SEGMENT + i]);
            // A zero allocation means silence. Width 1 is reserved.
            if (used) widths[seg] = FFMAX(2, av_log2(used) + 1);
        }
        // The four-bit allocation fields in 16-bit XLL top out at 16.
        // Order zero always fits, even with full-scale uncorrelated PCM.
        if (precision == 16 && (widths[0] > 16 || widths[1] > 16)) continue;
        if (widths[0] + widths[1] < best) {
            best = widths[0] + widths[1];
            ch->order = order;
            memcpy(ch->width, widths, sizeof(widths));
            memcpy(ch->residual, work, sizeof(work));
        }
    }
}

static int xll_headers(uint8_t *dst, int size, const Channel *ch, int n,
                       const int lengths[2], unsigned independent, int precision)
{
    const int mask_bits = n == 8 ? 11 : n == 6 ? 6 : 3;
    Bits b = {dst, 0, 8 * (COMMON_HEADER - 2)};
    put(&b, 32, 0x41a29547);
    put(&b, 4, 0);                         // XLL version 1
    put(&b, 8, COMMON_HEADER - 1);
    put(&b, 5, 15);                        // 16-bit frame size
    put(&b, 16, size - 1);
    put(&b, 4, 0);                         // one channel set
    put(&b, 4, 1);                         // two segments
    put(&b, 4, 8);                         // 256 samples each
    put(&b, 5, 15);                        // 16-bit segment lengths
    put(&b, 3, 0);                         // no band CRC or scalable LSBs
    put(&b, 5, mask_bits - 1);
    if (finish_header(&b, 4) < 0) return AVERROR_BUG;

    b = (Bits){dst + COMMON_HEADER, 0, 8 * (CHANNEL_HEADER - 2)};
    put(&b, 10, CHANNEL_HEADER - 1);
    put(&b, 4, n - 1);
    put(&b, n, independent);
    put(&b, 5, precision - 1);             // PCM precision
    put(&b, 5, precision - 1);             // storage precision
    put(&b, 4, 12);                        // 48 kHz
    put(&b, 4, 0);                         // no rate modifier or replacement
    put(&b, 4, 0xb);                       // primary, no downmix, hierarchy, mask
    put(&b, mask_bits, n == 8 ? 0x7a7 : n == 6 ? 0x3f : 6);
    put(&b, 1, 0);                         // no pairwise decorrelation
    for (int i = 0; i < n; ++i) put(&b, 4, 0); // no adaptive prediction
    for (int i = 0; i < n; ++i) put(&b, 2, ch[i].order);
    if (finish_header(&b, 0) < 0) return AVERROR_BUG;

    b = (Bits){dst + COMMON_HEADER + CHANNEL_HEADER, 0, 8 * (NAVI - 2)};
    put(&b, 16, lengths[0] - 1);
    put(&b, 16, lengths[1] - 1);
    return finish_header(&b, 0);
}

static int append_xll(AVPacket *packet, const int32_t *pcm, int n, const DtsMaContext *s)
{
    // DTS speaker mask order, indexed into FFmpeg's native packed layout.
    static const int map[3][MAX_CHANNELS] = {
        {0, 1}, {2, 0, 1, 4, 5, 3}, {2, 0, 1, 3, 4, 5, 6, 7}
    };
    const int *order = map[n == 8 ? 2 : n == 6 ? 1 : 0];
    const int alloc_bits = s->precision == 16 ? 4 : 5;
    Channel ch[MAX_CHANNELS];
    int lengths[2], ret, core_size = packet->size;
    int xll_size = COMMON_HEADER + CHANNEL_HEADER + NAVI;
    uint8_t *dst;

    unsigned independent = 0;
    for (int i = 0; i < n; ++i) {
        const int index = order[i];
        const int32_t *core = NULL;
        // Code the LFE independently. The legacy 7.1 downmix also has no
        // one-to-one correspondence with the four original surround channels.
        if (s->decoded && index != 3 && (n != 8 || index < 3)) {
            core = (const int32_t *)s->decoded->extended_data[index];
            // The public core decoder clips on output. Its internal sample
            // can differ at the rails, so avoid subtraction on that channel.
            for (int j = 0; j < SAMPLES; ++j)
                if (core[j] == INT32_MIN || core[j] == 0x7fffff00) {
                    core = NULL;
                    break;
                }
        }
        if (!core) independent |= 1u << i;
        analyse(&ch[i], pcm + index, n, core, s->precision);
    }
    for (int seg = 0; seg < 2; ++seg) {
        int bits = 1 + seg + n * (1 + (seg ? 1 : 2) * alloc_bits);
        for (int i = 0; i < n; ++i)
            bits += ch[i].width[seg] * SEGMENT;
        lengths[seg] = (bits + 7) / 8;
        xll_size += lengths[seg];
    }
    xll_size = FFALIGN(xll_size, 4);
    if ((core_size & 3) || core_size + EXSS_HEADER + xll_size > 32768 - 20)
        return AVERROR_INVALIDDATA;
    if ((ret = av_grow_packet(packet, EXSS_HEADER + xll_size)) < 0)
        return ret;
    dst = packet->data + core_size;
    memset(dst, 0, EXSS_HEADER + xll_size);
    if ((ret = exss_header(dst, n, xll_size, s->precision)) < 0) return ret;
    dst += EXSS_HEADER;
    if ((ret = xll_headers(dst, xll_size, ch, n, lengths, independent, s->precision)) < 0) return ret;
    dst += COMMON_HEADER + CHANNEL_HEADER + NAVI;
    for (int seg = 0; seg < 2; ++seg) {
        Bits b = {dst, 0, lengths[seg] * 8};
        if (seg) put(&b, 1, 0);            // new parameters
        put(&b, 1, 0);                     // separate per channel
        put(&b, n, 0);                     // linear codes
        for (int i = 0; i < n; ++i) {
            int width = ch[i].width[seg];
            if (!seg) put(&b, alloc_bits, 0); // no adaptive predictor warm-up
            put(&b, alloc_bits, width ? width - 1 : 0);
        }
        for (int i = 0; i < n; ++i)
            for (int j = 0; j < SEGMENT; ++j)
                put(&b, ch[i].width[seg], fold(ch[i].residual[seg * SEGMENT + j]));
        if (b.pos > b.limit || b.limit - b.pos >= 8) return AVERROR_BUG;
        dst += lengths[seg];
    }
    return 0;
}

int ac3spdif_ma_init(DtsMaContext *s, AVCodecContext *avctx)
{
    const AVCodec *codec = avcodec_find_encoder_by_name("dca");
    const AVCodec *decoder = avcodec_find_decoder(AV_CODEC_ID_DTS);
    int n = avctx->ch_layout.nb_channels;
    int ret;
    if (!codec) return AVERROR_ENCODER_NOT_FOUND;
    s->precision = avctx->bits_per_raw_sample ? avctx->bits_per_raw_sample : 24;
    if (s->precision != 24 && (s->precision != 16 || n == 8)) return AVERROR(EINVAL);
    if (s->precision == 24 && !decoder) return AVERROR_DECODER_NOT_FOUND;
    if (avctx->sample_rate != 48000 || avctx->sample_fmt != AV_SAMPLE_FMT_S32 ||
        (n != 2 && n != 6 && n != 8))
        return AVERROR(EINVAL);
    avctx->codec_type = AVMEDIA_TYPE_AUDIO;
    avctx->codec_id = AV_CODEC_ID_DTS;
    avctx->profile = AV_PROFILE_DTS_HD_MA;
    avctx->frame_size = SAMPLES;
    avctx->bits_per_raw_sample = s->precision;
    avctx->bit_rate = 0;
    s->core = avcodec_alloc_context3(codec);
    if (!s->core) return AVERROR(ENOMEM);
    s->core->sample_fmt = AV_SAMPLE_FMT_S32;
    s->core->sample_rate = 48000;
    s->core->time_base = avctx->time_base;
    // A 1024-byte core + 6144 bytes of 5.1 PCM leaves 1024 bytes for
    // headers and padding inside an 8192-byte Type IV burst.
    s->core->bit_rate = s->precision == 16 ? 768000 : 1509000;
    s->core->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;
    s->core->ch_layout = n == 2 ? (AVChannelLayout)AV_CHANNEL_LAYOUT_STEREO :
                                  (AVChannelLayout)AV_CHANNEL_LAYOUT_5POINT1;
    if ((ret = avcodec_open2(s->core, codec, NULL)) < 0) return ret;
    if (s->core->frame_size != SAMPLES) return AVERROR_INVALIDDATA;
    if (s->precision == 16) return 0;
    s->decoder = avcodec_alloc_context3(decoder);
    s->decoded = av_frame_alloc();
    if (!s->decoder || !s->decoded) return AVERROR(ENOMEM);
    // Maintain the synthesis filter history across packets, just as the
    // receiver does. The floating-point core path cannot yield exact deltas.
    s->decoder->flags |= AV_CODEC_FLAG_BITEXACT;
    s->decoder->thread_count = 1;
    if ((ret = avcodec_open2(s->decoder, decoder, NULL)) < 0) return ret;
    if (n == 8) {
        s->mix = av_frame_alloc();
        if (!s->mix) return AVERROR(ENOMEM);
        s->mix->format = s->core->sample_fmt;
        s->mix->sample_rate = s->core->sample_rate;
        s->mix->ch_layout = s->core->ch_layout;
        s->mix->nb_samples = SAMPLES;
        return av_frame_get_buffer(s->mix, 0);
    }
    return 0;
}

int ac3spdif_ma_encode(DtsMaContext *s, AVPacket *packet, const AVFrame *frame)
{
    const int32_t *pcm = (const int32_t *)frame->data[0];
    int ret, n = frame->ch_layout.nb_channels;
    if (frame->nb_samples != SAMPLES || n != (s->mix ? 8 : s->core->ch_layout.nb_channels))
        return AVERROR(EINVAL);
    if (s->mix) {
        int32_t *out;
        if ((ret = av_frame_make_writable(s->mix)) < 0) return ret;
        s->mix->pts = frame->pts;
        out = (int32_t *)s->mix->data[0];
        for (int i = 0; i < SAMPLES; ++i) {
            const int32_t *in = pcm + i * 8;
            memcpy(out, in, 4 * sizeof(*in));
            // Mix the rear and side pairs only in the legacy core.
            out[4] = ((int64_t)in[4] + in[6]) / 2;
            out[5] = ((int64_t)in[5] + in[7]) / 2;
            out += 6;
        }
    }
    if ((ret = avcodec_send_frame(s->core, s->mix ? s->mix : frame)) < 0) return ret;
    if ((ret = avcodec_receive_packet(s->core, packet)) < 0) return ret;
    if (s->decoder) {
        if ((ret = avcodec_send_packet(s->decoder, packet)) < 0) return ret;
        if ((ret = avcodec_receive_frame(s->decoder, s->decoded)) < 0) return ret;
        if (s->decoded->format != AV_SAMPLE_FMT_S32P || s->decoded->nb_samples != SAMPLES ||
            av_channel_layout_compare(&s->decoded->ch_layout, &s->core->ch_layout))
            return AVERROR_INVALIDDATA;
    }
    if ((ret = av_packet_make_writable(packet)) < 0) return ret;
    return append_xll(packet, pcm, n, s);
}

void ac3spdif_ma_close(DtsMaContext *s)
{
    av_frame_free(&s->mix);
    av_frame_free(&s->decoded);
    avcodec_free_context(&s->decoder);
    avcodec_free_context(&s->core);
}
