#!/usr/bin/env bash
# End-to-end smoke test. Runs a separate PipeWire server with no hardware
# devices or desktop policy manager. Requires pw-cat, pw-link and FFmpeg.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
cli=${1:-"$root/build/ac3spdif"}
test -x "$cli"
tmp=$(mktemp -d)
export PIPEWIRE_RUNTIME_DIR="$tmp" XDG_RUNTIME_DIR="$tmp"
export PIPEWIRE_CORE=pipewire-ac3spdif-test PIPEWIRE_REMOTE=pipewire-ac3spdif-test
cleanup() {
    if [[ -n ${player:-} ]]; then kill -TERM "$player" 2>/dev/null || true; wait "$player" || true; fi
    if [[ -n ${app:-} ]]; then kill -INT "$app" 2>/dev/null || true; wait "$app" || true; fi
    if [[ -n ${server:-} ]]; then kill -TERM "$server" 2>/dev/null || true; wait "$server" || true; fi
    if [[ $1 != 0 ]]; then
        tail -n 12 "$tmp"/*.log >&2 || true
    fi
    rm -rf -- "$tmp"
}
trap 'cleanup $?' EXIT
# Supply a private default-route store in place of the desktop session manager.
sed '/^context.objects = \[/a\    { factory = metadata args = { metadata.name = default } }' \
    /usr/share/pipewire/pipewire.conf >"$tmp/lab.conf"
pipewire -c "$tmp/lab.conf" </dev/null >"$tmp/server.log" 2>&1 &
server=$!
for i in {1..100}; do [[ -S $tmp/$PIPEWIRE_CORE ]] && break; sleep .02; done
test -S "$tmp/$PIPEWIRE_CORE"
pw-metadata -n default 0 default.configured.audio.sink '{"name":"saved-playback"}' Spa:String:JSON >/dev/null

wait_port() {
    for i in {1..100}; do
        if pw-link -io | grep -Fx "$1" >/dev/null; then return; fi
        sleep .02
    done
    echo "Port did not appear: $1" >&2
    return 1
}

check() {
    local codec=$1 channels=$2 rate=$3 format=$4
    shift 4
    local -a positions=(FL FR FC LFE RL RR SL SR)
    local labels
    labels=$(IFS=,; echo "${positions[*]:0:channels}")
    local dump="$tmp/audio.spdif"
    local expected=test-encoder
    local -a routing=()
    if [[ $codec == ac3 ]]; then routing=(--no-default); expected=saved-playback; fi
    "$cli" --native-sink "${routing[@]}" --sink-name test-encoder --output none \
        --codec "$codec" --channels "$channels" --rate "$rate" --prebuffer 2 \
        --dump "$dump" --meters --status 0.25 "$@" </dev/null >"$tmp/cli.log" 2>&1 &
    app=$!
    # Emulate WirePlumber's port negotiation on this private server.
    local id=""
    for i in {1..100}; do
        id=$(pw-cli ls Node | awk '/id [0-9]+, type PipeWire:Interface:Node/ {id=$2+0} /node.name = "test-encoder"/ {print id}')
        [[ -n "$id" ]] && break
        sleep .02
    done
    test -n "$id"
    pw-cli set-param "$id" PortConfig "{ direction = Input mode = dsp monitor = false format = { mediaType = audio mediaSubtype = raw format = F32P rate = $rate channels = $channels position = [ ${labels//,/ } ] } }" >/dev/null
    wait_port test-encoder:playback_FL
    # The sink must encode while idle, including before the first connection.
    sleep .45
    test -s "$dump"
    pw-metadata -n default 0 | grep -F "$expected" >/dev/null
    if pw-link -io | grep -E 'ac3spdif-capture|test-encoder:monitor_' >/dev/null; then
        echo "Unexpected monitor or capture node" >&2
        return 1
    fi
    python3 - "$channels" "$rate" >"$tmp/input.raw" <<'PY'
import math, struct, sys
channels, rate = map(int, sys.argv[1:])
for i in range(rate):
    y = math.sin(2 * math.pi * 80 * i / rate)
    sys.stdout.buffer.write(struct.pack(f"<{channels}f", *(y * (c+2)/20 for c in range(channels))))
PY
    pw-cat --playback --target 0 --raw --channels "$channels" --channel-map "$labels" \
        --format f32 --rate "$rate" -P '{ node.name = "test-feed" node.always-process = true adapter.auto-port-config = { mode = dsp monitor = false position = preserve } }' \
        - <"$tmp/input.raw" >"$tmp/player.log" 2>&1 &
    player=$!
    wait_port test-feed:output_FL
    for ch in "${positions[@]:0:channels}"; do pw-link "test-feed:output_$ch" "test-encoder:playback_$ch"; done
    wait "$player"
    unset player
    local before
    before=$(stat -c %s "$dump")
    sleep .4
    (( $(stat -c %s "$dump") > before ))
    kill -INT "$app"
    wait "$app"
    unset app
    grep -q 'native PipeWire sink' "$tmp/cli.log"
    grep -q 'peak level per channel' "$tmp/cli.log"
    pw-metadata -n default 0 | grep -F saved-playback >/dev/null
    if grep -q 'silence blocks' "$tmp/cli.log"; then
        echo "PipeWire stopped delivering PCM while idle" >&2
        return 1
    fi
    if pw-link -io | grep -F test-encoder: >/dev/null; then return 1; fi

    local stream=$dump
    if [[ $format != spdif ]]; then
        stream="$tmp/stream"
        python3 "$root/scripts/unpack-hdmi.py" "$dump" >"$stream"
    fi
    ffmpeg -nostdin -v error -xerror -err_detect explode -f "$format" -i "$stream" -f s16le -y "$tmp/output.raw"
    python3 - "$tmp/output.raw" "$channels" "$tmp/cli.log" <<'PY'
import array, pathlib, re, sys
samples = array.array('h', pathlib.Path(sys.argv[1]).read_bytes())
assert samples and max(samples) > 1000, "decoded stream was silent"
summary = pathlib.Path(sys.argv[3]).read_text().split("peak level per channel over the whole run")[-1]
peaks = [float(v) for v in re.findall(r'[A-Z]+ (\d\.\d{3})', summary)]
assert len(peaks) == int(sys.argv[2]), peaks
assert all(abs(v - (i + 2) / 20) < .015 for i, v in enumerate(peaks)), peaks
PY
    echo "OK $codec $channels channels $rate Hz $*"
}
check ac3 6 48000 spdif
check dts 6 48000 spdif
check eac3 6 48000 eac3
check truehd 6 48000 truehd
check dtshdma 6 48000 dts
check dtshdma 6 48000 dts --dtshd-192
check dtshdma 2 48000 dts --dtshd-192 --no-link-group
check dtshdma 8 48000 dts
check ac3 2 44100 spdif
check eac3 2 32000 eac3
