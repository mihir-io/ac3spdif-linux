// Run real PCM through the encoder and check that what comes out is a valid
// IEC 61937 stream: whole bursts, the right preamble, the right data type,
// the right burst length and the audio sync words inside HDMI payloads.
#include "engine/encoder.h"
#include "engine/ring.h"

extern "C" {
#include <libavcodec/avcodec.h>
}

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

using namespace ac3spdif;
static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

static bool run_codec(Codec codec, int blocks, int expected_data_type,
                      int sample_rate = 48000, const char* bitrate = "") {
    Config c;
    c.codec = codec;
    c.sample_rate = sample_rate;
    c.bitrate = bitrate;
    c.channels = 6;
    c.prebuffer_bursts = 64;   // never trigger drift correction here
    ByteRing pcm(6 * 4 * 48000 * 2), spdif(static_cast<size_t>(c.burst_bytes()) * 128);
    Encoder encoder(c, pcm, spdif);
    std::string log;
    encoder.on_log = [&](const std::string& line) { log += line + "\n"; };
    encoder.start();

    // A tone per channel, like the self-test.
    // TrueHD delays its first packet by 16 access units. Supply one extra
    // block so the last requested MAT packet is ready before shutdown.
    const int frames = c.burst_samples() * (blocks + (codec == Codec::TrueHD));
    std::vector<float> audio(static_cast<size_t>(frames) * 6);
    for (int f = 0; f < frames; ++f)
        for (int ch = 0; ch < 6; ++ch)
            audio[static_cast<size_t>(f) * 6 + ch] = 0.2f * std::sin(2.0 * M_PI * (200 + 100 * ch) * f / sample_rate);
    size_t bytes = audio.size() * sizeof(float);
    size_t written = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (written < bytes && std::chrono::steady_clock::now() < deadline) {
        written += pcm.write(reinterpret_cast<const uint8_t*>(audio.data()) + written, bytes - written);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const size_t expected_bytes = static_cast<size_t>(blocks) * c.burst_bytes();
    while (spdif.fill_level() < expected_bytes && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    encoder.stop();
    CHECK(encoder.stats().first_burst_frames == c.burst_samples() * (codec == Codec::TrueHD ? 2 : 1));
    if (!log.empty()) std::printf("encoder log: %s", log.c_str());

    std::vector<uint8_t> out(spdif.fill_level());
    spdif.read(out.data(), out.size());
    std::printf("%s: %zu bytes = %.2f bursts\n", codec_short_name(codec), out.size(), double(out.size()) / c.burst_bytes());
    CHECK(out.size() == expected_bytes);
    if (out.size() < expected_bytes) return false;
    bool ok = true;
    for (int b = 0; b < blocks; ++b) {
        const uint8_t* burst = out.data() + static_cast<size_t>(b) * c.burst_bytes();
        uint16_t pa = burst[0] | (burst[1] << 8), pb = burst[2] | (burst[3] << 8);
        uint16_t pc = burst[4] | (burst[5] << 8), pd = burst[6] | (burst[7] << 8);
        if (pa != 0xF872 || pb != 0x4E1F) { std::printf("burst %d: bad preamble %04x %04x\n", b, pa, pb); ok = false; break; }
        if ((pc & 0x1f) != expected_data_type) { std::printf("burst %d: data type %d\n", b, pc & 0x1f); ok = false; break; }
        int payload_bytes = needs_hdmi(codec) ? pd : pd / 8;
        if (payload_bytes <= 0 || payload_bytes > c.burst_bytes() - 8) { std::printf("burst %d: payload %d\n", b, payload_bytes); ok = false; break; }
        if (b == 0) std::printf("  Pc=0x%04x payload %d bytes per burst (%d-byte bursts)\n", pc, payload_bytes, c.burst_bytes());
        if (codec == Codec::EAC3) {
            CHECK(pd > 0 && pd <= 4096);
            if (sample_rate == 48000) CHECK(pd == (c.bitrate.empty() ? 2560 : 4096));
            CHECK(burst[8] == 0x77 && burst[9] == 0x0b);
            CHECK((burst[12] >> 3) > 10);  // E-AC-3 bitstream ID
        }
        if (codec == Codec::TrueHD) {
            CHECK(pd == 61424);
            auto word = [&](int offset) { return burst[8 + offset] | (burst[9 + offset] << 8); };
            CHECK(word(0) == 0x079e && word(30708) == 0xc3c1 && word(61408) == 0xc3c2);
            if (b == 0) CHECK(word(24) == 0xf872 && word(26) == 0x6fba);
            for (int j = 0; j < 24; ++j) {
                int offset = j ? j * 2560 : 20;
                int size = (word(offset) & 0xfff) * 2;
                CHECK(size > 4 && size < 2500);
            }
        }
    }
    CHECK(ok);
    return ok;
}

int main() {
    run_codec(Codec::AC3, 31, 1);    // one second, data type 1 = AC-3
    run_codec(Codec::DTS, 94, 11);   // one second, data type 11 = DTS type I (512 samples)
    if (avcodec_find_encoder_by_name("eac3")) {
        run_codec(Codec::EAC3, 31, 0x15);
        run_codec(Codec::EAC3, 10, 0x15, 48000, "1024k");
        run_codec(Codec::EAC3, 10, 0x15, 44100, "896k");
        run_codec(Codec::EAC3, 10, 0x15, 32000);
    } else std::puts("Skipping DD+ framing, libavcodec lacks eac3");
    if (avcodec_find_encoder_by_name("truehd"))
        run_codec(Codec::TrueHD, 20, 0x16);
    else std::puts("Skipping TrueHD framing, libavcodec lacks truehd");
    if (failures == 0) std::puts("ok");
    return failures == 0 ? 0 : 1;
}
