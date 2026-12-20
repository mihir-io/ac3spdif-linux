// Decode the actual IEC 61937 wire output. A core-only frame is playable
// DTS too, so check the profile, CRCs, channel order and every sample bit.
#include "engine/encoder.h"

extern "C" {
#include "../ffmpeg/dtshdma.h"
#include <libavutil/intreadwrite.h>
}

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <random>
#include <thread>

using namespace ac3spdif;

#define REQUIRE(cond) do { if (!(cond)) throw Failure("failed: " #cond); } while (0)

struct Decoder {
    AVCodecContext* ctx = avcodec_alloc_context3(avcodec_find_decoder(AV_CODEC_ID_DTS));
    AVFrame* audio = av_frame_alloc();
    AVPacket* packet = av_packet_alloc();

    ~Decoder() {
        av_packet_free(&packet);
        av_frame_free(&audio);
        avcodec_free_context(&ctx);
    }

    void open() {
        REQUIRE(ctx && ctx->codec && audio && packet);
        ctx->err_recognition = AV_EF_CRCCHECK | AV_EF_EXPLODE;
        REQUIRE(avcodec_open2(ctx, ctx->codec, nullptr) == 0);
    }

    void decode(const uint8_t* data, int size) {
        av_packet_unref(packet);
        REQUIRE(av_new_packet(packet, size) == 0);
        std::memcpy(packet->data, data, size);
        REQUIRE(avcodec_send_packet(ctx, packet) == 0);
        REQUIRE(avcodec_receive_frame(ctx, audio) == 0);
        REQUIRE(audio->nb_samples == 512 && audio->sample_rate == 48000);
    }
};

static void round_trip(int channels, bool compatibility = false) {
    Config c;
    c.codec = Codec::DTSHDMA;
    c.channels = channels;
    c.output = "none";
    c.dtshd_192 = compatibility;
    c.validate();
    const bool compact = compatibility && channels == 6;
    const int bytes = compatibility ? 8192 : 32768;
    REQUIRE(c.burst_bytes() == bytes);
    c.prebuffer_bursts = 1; // drain each burst before feeding the next, within drift deadband
    ByteRing pcm(512 * channels * sizeof(float)), wire(bytes);
    Encoder encoder(c, pcm, wire);
    Decoder hd, core;
    hd.open();
    core.open();
    std::mt19937 rng(17);
    std::vector<float> samples(512 * channels);
    std::vector<uint8_t> burst(bytes);
    encoder.start();
    for (int block = 0; block < 32; ++block) {
        for (int i = 0; i < 512 * channels; ++i) {
            int value = static_cast<int>(rng() & 0xffffff) - 0x800000;
            if (block == 0) value = 0;
            if (block == 1) value = i % 2 ? -0x800000 : 0x7fffff;
            if (block == 2) value = (i / channels) * (i % channels + 1);
            if (block == 3 && i < 256 * channels) value = 0;
            // Also exercise the fixed-point core history across many packets
            // without the independent-channel fallback for clipped samples.
            if (block >= 8) value /= 16;
            if (compact && block == 4) value &= ~255; // exact 16-bit PCM
            samples[i] = value / 8388608.0f;
        }
        REQUIRE(pcm.write(samples.data(), pcm.capacity()) == pcm.capacity());
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (wire.fill_level() < burst.size() && encoder.running() &&
               std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (!encoder.running()) throw Failure(encoder.last_error());
        REQUIRE(wire.read(burst.data(), burst.size()) == burst.size());
        REQUIRE(AV_RL32(burst.data()) == 0x4e1ff872);
        REQUIRE(AV_RL16(burst.data() + 4) == (compatibility ? 0x0211 : 0x0411));
        int length = AV_RL16(burst.data() + 6);
        REQUIRE(length > 12 && length <= bytes - 8);
        for (int i = 8; i < bytes; i += 2) std::swap(burst[i], burst[i + 1]);
        REQUIRE(AV_RB16(burst.data() + 8) == 0x0100);
        REQUIRE(AV_RB16(burst.data() + 16) == 0xfefe);
        int size = AV_RB16(burst.data() + 18);
        REQUIRE(size > 12 && size + 12 <= length);
        const uint8_t* data = burst.data() + 20;
        REQUIRE(AV_RB32(data) == 0x7ffe8001);
        int core_size = ((AV_RB24(data + 5) >> 4) & 0x3fff) + 1;
        REQUIRE(core_size + 9 < size && AV_RB32(data + core_size) == 0x64582025);
        const uint8_t* exss = data + core_size;
        int header = ((AV_RB16(exss + 5) >> 5) & 0xff) + 1;
        REQUIRE(core_size + header + 6 < size);
        const uint8_t* xll = exss + header;
        REQUIRE(AV_RB32(xll) == 0x41a29547);
        int common = ((AV_RB16(xll + 4) >> 4) & 0xff) + 1;
        REQUIRE(core_size + header + common + 3 <= size);
        // The first 14 bits are the channel-set header length and count.
        unsigned independent = (AV_RB24(xll + common) >> (10 - channels)) & ((1u << channels) - 1);
        if (compact) {
            REQUIRE(core_size == 1024);
            REQUIRE(independent == 0x3fu);
        } else if (block == 0 || block >= 12)
            REQUIRE(independent == (channels == 2 ? 0u : channels == 6 ? 0x20u : 0xf8u));
        core.decode(data, core_size);
        REQUIRE(core.audio->ch_layout.nb_channels == std::min(channels, 6));
        hd.decode(data, size);
        REQUIRE(hd.ctx->profile == AV_PROFILE_DTS_HD_MA);
        REQUIRE(hd.audio->format == (compact ? AV_SAMPLE_FMT_S16P : AV_SAMPLE_FMT_S32P));
        REQUIRE(hd.ctx->bits_per_raw_sample == (compact ? 16 : 24));
        REQUIRE(hd.audio->ch_layout.nb_channels == channels);
        for (int ch = 0; ch < channels; ++ch) {
            for (int i = 0; i < 512; ++i) {
                int32_t actual = compact ? reinterpret_cast<const int16_t*>(hd.audio->data[ch])[i]
                                         : reinterpret_cast<const int32_t*>(hd.audio->data[ch])[i];
                int32_t expected = static_cast<int32_t>(samples[i * channels + ch] * 2147483648.0);
                if (compact) expected = std::min<int64_t>((int64_t(expected) + 32768) >> 16, 32767);
                if (actual != expected) {
                    std::fprintf(stderr, "%dch block %d channel %d sample %d: %d != %d\n",
                                 channels, block, ch, i, actual, expected);
                    throw Failure("lossless comparison");
                }
            }
        }
    }
    encoder.stop();
    std::printf("%dch %d-bit core + DTS-HD MA round trip OK (%d-byte bursts)\n",
                channels, c.dtshd_precision(), bytes);
}

int main() {
    try {
        for (int n : {2, 6, 8}) round_trip(n);
        for (int n : {2, 6}) round_trip(n, true);
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
