// Settings round-trip: per-codec values survive a save and load
// independently, the legacy single-value file migrates, and the engine
// config and service arguments use the active codec's values.
#include "app/settings.h"

#include <glib.h>
#include <glib/gstdio.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

using namespace ac3spdif;
static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

int main() {
    char tmpl[] = "/tmp/ac3spdif-settings-XXXXXX";
    char* dir = mkdtemp(tmpl);
    if (!dir) { std::puts("cannot create temp dir"); return 1; }
    // Must happen before GLib reads the config dir for the first time.
    setenv("XDG_CONFIG_HOME", dir, 1);

    Settings a;
    a.codec = Codec::AC3;
    a.set_prebuffer_bursts(2);
    a.set_bitrate("448k");
    a.codec = Codec::DTS;
    a.set_prebuffer_bursts(4);
    a.set_bitrate("1411k");
    a.channels = 2;
    a.meters_in_panel = true;
    a.output = "alsa:iec958:CARD=PCH,DEV=0";
    a.save();
    CHECK(g_file_test(Settings::path().c_str(), G_FILE_TEST_EXISTS));

    Settings b;
    b.load();
    CHECK(b.codec == Codec::DTS);
    CHECK(b.prebuffer_bursts() == 4);
    CHECK(b.bitrate() == "1411k");
    b.codec = Codec::AC3;
    CHECK(b.prebuffer_bursts() == 2);
    CHECK(b.bitrate() == "448k");
    CHECK(b.channels == 2);
    CHECK(b.meters_in_panel);
    CHECK(b.output == "alsa:iec958:CARD=PCH,DEV=0");

    // The active codec's values reach the engine and the service.
    b.codec = Codec::DTS;
    Config config = b.to_config();
    CHECK(config.prebuffer_bursts == 4 && config.bitrate == "1411k" && config.codec == Codec::DTS);
    auto args = b.cli_arguments();
    bool prebuffer_ok = false, bitrate_ok = false;
    for (size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] == "--prebuffer" && args[i + 1] == "4") prebuffer_ok = true;
        if (args[i] == "--bitrate" && args[i + 1] == "1411k") bitrate_ok = true;
    }
    CHECK(prebuffer_ok && bitrate_ok);

    b.codec = Codec::EAC3;
    b.set_bitrate("768k");
    b.codec = Codec::TrueHD;
    b.set_prebuffer_bursts(5);
    b.codec = Codec::DTSHDMA;
    b.channels = 8;
    b.output = "alsa:hdmi:CARD=HDMI,DEV=0";
    b.set_prebuffer_bursts(7);
    b.save();
    Settings hd;
    hd.load();
    CHECK(hd.codec == Codec::DTSHDMA && hd.to_config().encode_layout() == "7.1");
    CHECK(hd.prebuffer_bursts() == 7 && hd.bitrate().empty());
    CHECK(hd.per_codec.at(Codec::TrueHD).prebuffer_bursts == 5);
    CHECK(hd.per_codec.at(Codec::EAC3).bitrate == "768k");
    bool has_ma = false;
    for (auto& arg : hd.cli_arguments()) {
        CHECK(arg != "--bitrate");
        if (arg == "dtshdma") has_ma = true;
    }
    CHECK(has_ma);
    hd.dtshd_192 = true;
    CHECK(!hd.to_config().dtshd_192); // 7.1 always requires HBR
    hd.channels = 6;
    hd.save();
    Settings saved;
    saved.load();
    CHECK(saved.to_config().dtshd_192 && saved.to_config().dtshd_precision() == 16);
    bool has_compat = false;
    for (const auto& arg : saved.cli_arguments()) if (arg == "--dtshd-192") has_compat = true;
    CHECK(has_compat);
    saved.output.clear();
    CHECK(!saved.to_config().dtshd_192);
    hd.codec = Codec::TrueHD;
    CHECK(!hd.to_config().dtshd_192);
    for (const auto& arg : hd.cli_arguments()) CHECK(arg != "--dtshd-192");
    CHECK(hd.to_config().effective_bitrate().empty());
    for (const auto& arg : hd.cli_arguments()) CHECK(arg != "--bitrate");
    hd.codec = Codec::EAC3;
    hd.sample_rate = 44100;
    hd.set_bitrate("896k");
    hd.save();
    Settings ddp;
    ddp.load();
    CHECK(ddp.codec == Codec::EAC3 && ddp.bitrate() == "896k");
    ddp.sample_rate = 32000;
    ddp.save();
    Settings limited;
    limited.load();
    CHECK(limited.bitrate().empty() && limited.to_config().effective_bitrate() == "640k");

    // A one-off native run must not lose the user's named capture source.
    Settings one_run;
    one_run.choose_input("alsa_input.other");
    one_run.native_sink = true;
    one_run.set_default_sink = false;
    one_run.link_group = false;
    one_run.save();
    CHECK(one_run.to_config().native_sink && one_run.to_config().input == "auto");
    Settings next;
    next.load();
    CHECK(!next.native_sink && !next.remember_native_sink);
    CHECK(next.to_config().input == "alsa_input.other");
    next.native_sink = next.remember_native_sink = true;
    next.save();
    Settings remembered;
    remembered.load();
    CHECK(remembered.native_sink && remembered.remember_native_sink);
    for (Codec codec : kAllCodecs) {
        remembered.codec = codec;
        Config active = remembered.to_config();
        CHECK(active.native_sink && active.input == "auto" && active.codec == codec);
        auto service = remembered.cli_arguments();
        CHECK(std::count(service.begin(), service.end(), "--native-sink") == 1);
        CHECK(std::count(service.begin(), service.end(), "alsa_input.other") == 0);
        CHECK(std::count(service.begin(), service.end(), "--no-default") == 1);
        CHECK(std::count(service.begin(), service.end(), "--no-link-group") == 1);
    }
    remembered.remember_native_sink = false;
    remembered.save();
    CHECK(remembered.to_config().native_sink);
    next.load();
    CHECK(!next.native_sink && next.input == "alsa_input.other");
    remembered.remember_native_sink = true;
    remembered.choose_input("auto");
    remembered.save();
    next.load();
    CHECK(!next.native_sink && !next.remember_native_sink && next.input == "auto");
    for (const auto& arg : next.cli_arguments()) CHECK(arg != "--native-sink");

    // A file from before the per-codec split: one shared value each, owned
    // by whichever codec was active.
    {
        std::ofstream legacy(Settings::path());
        legacy << "[ac3spdif]\ncodec=dts\nprebuffer_bursts=3\nbitrate=1024k\nchannels=8\n";
    }
    Settings c;
    c.load();
    CHECK(c.codec == Codec::DTS);
    CHECK(!c.native_sink && !c.remember_native_sink);
    CHECK(c.prebuffer_bursts() == 3);
    CHECK(c.bitrate() == "1024k");
    CHECK(c.channels == 8);
    c.codec = Codec::AC3;
    CHECK(c.prebuffer_bursts() == 6);
    CHECK(c.bitrate().empty());

    // A stale bitrate from the other codec's list is dropped, not carried.
    {
        std::ofstream bad(Settings::path());
        bad << "[ac3spdif]\ncodec=ac3\n[ac3]\nbitrate=1509k\nprebuffer_bursts=99\n";
    }
    Settings d;
    d.load();
    CHECK(d.bitrate().empty());
    CHECK(d.prebuffer_bursts() == 6);

    g_unlink(Settings::path().c_str());
    std::string sub = std::string(dir) + "/ac3spdif";
    g_rmdir(sub.c_str());
    g_rmdir(dir);
    if (failures == 0) std::puts("ok");
    return failures == 0 ? 0 : 1;
}
