# Definitions shared by bin/kwin-latencyctl and scripts/capture_pipeline_window.sh.
# Sourced, not run.

# Length of the precision timing window, and of the separate GPU and audio
# state window after it. Ten seconds holds 600 frames at 60 Hz and 2400 at
# 240 Hz, enough for a p99 of each output.
CAPTURE_WINDOW_SECONDS=10
CAPTURE_STATE_WINDOW_SECONDS=10

# Audio processes whose threads the capture samples; one that is not running
# is skipped. goxlr-daemon drives the GoXLR mixers this project has a patch for.
AUDIO_PROCESSES=(pipewire pipewire-pulse wireplumber goxlr-daemon)

# Journal lines that mark an audio fault, for grep -E.
AUDIO_FAULT_PATTERN='overrun|underrun|xrun|out of buffers|pipewire.*error|goxlr.*recover'

# pw-top prints one table per second. Two tables are a short state sample;
# the bound allows one more second for pw-top to connect.
PIPEWIRE_SNAPSHOT_TABLES=2

# The files KWin writes into $HOME, as globs relative to it: the timing
# telemetry a trace requires, and the colour pipeline logs captured with it.
# tools/analyze_capture.py reads the copies by the same names.
TIMING_TELEMETRY_GLOBS=(
    'kwin perf statistics *.csv'
    'kwin input latency.csv'
    'kwin drm timing *.csv'
)
COLOR_TELEMETRY_GLOBS=(
    'kwin color pipeline.log'
    'kwin drm color match.log'
)

# Print the files in $HOME that match the given globs, one per line.
telemetry_files() {
    # An empty IFS leaves the globs whole: they contain spaces.
    local IFS= pattern file
    for pattern in "$@"; do
        for file in "$HOME"/$pattern; do
            [[ -f $file ]] && printf '%s\n' "$file"
        done
    done
    return 0
}

# Print the value of the first KEY=value line in FILE, or on stdin without one.
# The value is everything after the first "=", so it may contain more of them.
kv_field() {
    awk -v key="$1" \
        'index($0, key "=") == 1 { print substr($0, length(key) + 2); exit }' "${@:2}"
}

# Print the name of the kernel driver bound to a /sys/class/drm/cardN directory.
drm_driver() {
    if [[ -L $1/device/driver ]]; then
        basename "$(readlink -f "$1/device/driver")"
    else
        printf 'unknown\n'
    fi
}

# PID of this user's newest kwin_wayland, or nothing when it is not running.
kwin_pid() {
    pgrep -n -u "$UID" -x kwin_wayland 2>/dev/null || true
}

pipewire_snapshot() {
    command -v pw-top >/dev/null || return 0
    timeout "$(( PIPEWIRE_SNAPSHOT_TABLES + 1 ))" pw-top -b -n "$PIPEWIRE_SNAPSHOT_TABLES" 2>&1 || true
}
