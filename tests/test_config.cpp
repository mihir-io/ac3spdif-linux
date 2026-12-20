#include "engine/config.h"
#include "engine/alsa_devices.h"
#include "engine/pipewire_session.h"

#include <cstdio>

using namespace ac3spdif;

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

int main() {
    Config c;
    CHECK(c.effective_bitrate() == "640k");
    c.bitrate = "1509k";
    CHECK(c.bitrate_was_substituted());
    CHECK(c.effective_bitrate() == "640k");
    c.codec = Codec::DTS;
    CHECK(!c.bitrate_was_substituted());
    CHECK(c.effective_bitrate() == "1509k");
    CHECK(c.encode_layout() == "5.1(side)");
    c.codec = Codec::AC3;
    CHECK(c.encode_layout() == "5.1");
    c.channels = 8;
    CHECK(c.channel_layout() == "7.1");
    CHECK(c.encode_layout() == "5.1");
    CHECK(c.downmixes_to_surround51());
    c.channels = 2;
    CHECK(c.encode_layout() == "stereo");

    CHECK(bitrate_bps("640k") == 640000);
    CHECK(bitrate_bps("1411k") == 1411000);
    CHECK(bitrate_bps("nonsense") == 0);
    CHECK(burst_bytes(Codec::AC3) == 6144);
    CHECK(burst_bytes(Codec::DTS) == 2048);
    CHECK(parse_codec("DD+") == Codec::EAC3);
    CHECK(parse_codec("TrueHD") == Codec::TrueHD);
    CHECK(parse_codec("DTS-HD-MA") == Codec::DTSHDMA);
    CHECK(accepts_bitrate(Codec::EAC3, "768k"));
    CHECK(accepts_bitrate(Codec::EAC3, "192k", 32000));
    CHECK(!accepts_bitrate(Codec::EAC3, "768k", 32000));
    CHECK(accepts_bitrate(Codec::EAC3, "896k", 44100));
    CHECK(!accepts_bitrate(Codec::EAC3, "1024k", 44100));
    CHECK(accepts_bitrate(Codec::EAC3, "1024k", 48000));
    Config ddp;
    ddp.codec = Codec::EAC3;
    ddp.sample_rate = 44100;
    ddp.bitrate = "1024k";
    CHECK(ddp.bitrate_was_substituted() && ddp.effective_bitrate() == "640k");
    CHECK(alsa_iec958_name("hdmi:", ddp.iec60958_rate()).ends_with("AES3=0x0c"));
    CHECK(encode_layout(Codec::TrueHD, 5) == "5.0(side)");
    CHECK(is_hdmi_or_displayport("displayport-out"));
    CHECK(!is_hdmi_or_displayport("spdif"));
    NodeInfo dp;
    dp.props["device.profile.name"] = "output:display-port";
    CHECK(port_type_of(Snapshot{}, dp) == "displayport");
    dp.props.clear();
    dp.props["api.alsa.path"] = "hdmi:CARD=HDMI,DEV=1";
    CHECK(port_type_of(Snapshot{}, dp) == "hdmi");
    CHECK(!accepts_bitrate(Codec::TrueHD, "768k"));
    CHECK(burst_bytes(Codec::EAC3) == 24576);
    CHECK(frame_samples(Codec::TrueHD) == 40);
    CHECK(burst_samples(Codec::TrueHD) == 960);
    CHECK(burst_bytes(Codec::TrueHD) == 61440);
    CHECK(burst_bytes(Codec::DTSHDMA) == 32768);
    CHECK(latency_advice::milliseconds(1, 48000, Codec::TrueHD) == 20);
    CHECK(latency_advice::minimum_bursts(8192, Codec::DTSHDMA, 48000) == 5);

    Snapshot devices;
    for (auto name : {"alsa_output.iec958-stereo", "alsa_output.hdmi-stereo"}) {
        NodeInfo node;
        node.name = name;
        node.media_class = "Audio/Sink";
        node.props["device.api"] = "alsa";
        devices.nodes.push_back(node);
    }
    auto invalid = [](const Config& input) {
        try { input.validate(); } catch (const Failure&) { return true; }
        return false;
    };
    for (Codec codec : kAllCodecs) {
        Config hd;
        hd.codec = codec;
        hd.channels = 8;
        CHECK(parse_codec(codec_id(codec)) == codec);
        CHECK(int64_t(hd.wire_bytes_per_second()) * hd.burst_samples() == hd.burst_bytes() * 48000LL);
        CHECK(hd.downmixes_to_surround51() == (codec != Codec::DTSHDMA));
        CHECK((hd.encode_layout() == "7.1") == (codec == Codec::DTSHDMA));
        if (!needs_hdmi(codec)) continue;
        auto ranked = ranked_bitstream_sinks(devices, codec, true);
        CHECK(ranked.size() == 1 && ranked.front().node.name == "alsa_output.hdmi-stereo");
        CHECK(hd.carrier_rate() == 192000);
        CHECK(hd.carrier_buffer_frames() == 2048);
        CHECK(hd.effective_bitrate().empty() == lossless(codec));
        CHECK(hd.carrier_stride() == (codec == Codec::EAC3 ? 4 : 16));
        CHECK(alsa_iec958_name("hdmi:CARD=HDMI,DEV=0", hd.iec60958_rate())
              .ends_with(codec == Codec::EAC3 ? "AES3=0x0e" : "AES3=0x09"));
        hd.output = "alsa:iec958:CARD=PCH,DEV=0";
        CHECK(invalid(hd));
        hd.output = "alsa:hdmi:CARD=HDMI,DEV=0";
        CHECK(!invalid(hd));
        hd.output.clear();
        hd.transport = Transport::Pcm;
        CHECK(invalid(hd));
        hd.output = "none";
        CHECK(!invalid(hd));
        hd.sample_rate = 44100;
        CHECK(invalid(hd) == lossless(codec));
        hd.sample_rate = 48000;
        hd.bitrate = "768k";
        CHECK(invalid(hd) == lossless(codec));
    }

    Config native;
    native.native_sink = true;
    native.input = "alsa_output.existing";
    CHECK(invalid(native));
    native.input = "auto";
    native.virtual_sink_name.clear();
    CHECK(invalid(native));
    native.virtual_sink_name = "ac3spdif-test";
    CHECK(pipewire_channel_positions(2) == "[ FL FR ]");
    CHECK(pipewire_channel_positions(6) == "[ FL FR FC LFE RL RR ]");
    CHECK(pipewire_channel_positions(8) == "[ FL FR FC LFE RL RR SL SR ]");
    for (Codec codec : kAllCodecs) {
        native.codec = codec;
        for (int channels : {2, 6, 8}) {
            native.channels = channels;
            native.output.clear();
            native.transport = Transport::Passthrough;
            CHECK(!invalid(native));
            native.transport = Transport::Pcm;
            CHECK(invalid(native) == needs_hdmi(codec));
            native.output = "alsa:hdmi:CARD=HDMI,DEV=0";
            CHECK(!invalid(native));
        }
    }

    Config compat;
    compat.native_sink = true;
    compat.dtshd_192 = true;
    compat.output = "alsa:hdmi:CARD=HDMI,DEV=0";
    CHECK(invalid(compat));
    compat.codec = Codec::DTSHDMA;
    CHECK(!invalid(compat));
    CHECK(compat.dtshd_precision() == 16 && compat.encode_layout() == "5.1(side)");
    CHECK(compat.carrier_channels() == 2 && compat.carrier_rate() == 192000);
    CHECK(compat.iec60958_rate() == 192000 && compat.burst_bytes() == 8192);
    CHECK(alsa_iec958_name(compat.alsa_device(), compat.iec60958_rate()).ends_with("AES3=0x0e"));
    compat.channels = 8;
    CHECK(invalid(compat));
    compat.channels = 2;
    CHECK(!invalid(compat) && compat.dtshd_precision() == 24);
    compat.output.clear();
    CHECK(invalid(compat)); // PipeWire's DTS-HD passthrough expects HBR
    compat.output = "none";
    CHECK(!invalid(compat));

    // Floors measured on the reference hardware.
    CHECK(latency_advice::minimum_bursts(512, Codec::AC3, 48000) == 2);
    CHECK(latency_advice::minimum_bursts(1536, Codec::AC3, 48000) == 2);
    CHECK(latency_advice::minimum_bursts(4096, Codec::AC3, 48000) == 4);
    CHECK(latency_advice::minimum_bursts(512, Codec::DTS, 48000) == 4);
    CHECK(latency_advice::minimum_bursts(4096, Codec::DTS, 48000) == 9);
    CHECK(latency_advice::maximum_bursts(Codec::AC3, 48000) == 12);
    CHECK(latency_advice::maximum_bursts(Codec::DTS, 48000) == 36);
    CHECK(latency_advice::milliseconds(6, 48000, Codec::AC3) == 192);

    Config alsa;
    alsa.output = "alsa:iec958:CARD=PCH,DEV=0";
    CHECK(alsa.output_is_alsa());
    CHECK(alsa.alsa_device() == "iec958:CARD=PCH,DEV=0");
    CHECK(alsa.effective_transport() == Transport::Alsa);
    Config bare;
    bare.output = "hdmi:CARD=HDMI,DEV=0";
    CHECK(bare.output_is_alsa());
    Config none;
    none.output = "NONE";
    CHECK(none.output_is_none());

    bool threw = false;
    try { Config bad; bad.channels = 9; bad.validate(); } catch (const Failure&) { threw = true; }
    CHECK(threw);

    CHECK(parse_codec("DTS") == Codec::DTS);
    CHECK(parse_profile("safe") == LatencyProfile::Safe);
    CHECK(profile_matching(12) == LatencyProfile::Maximum);
    CHECK(!profile_matching(5).has_value());
    CHECK(channel_position_names(6)[3] == "LFE");

    if (failures == 0) std::puts("ok");
    return failures == 0 ? 0 : 1;
}
