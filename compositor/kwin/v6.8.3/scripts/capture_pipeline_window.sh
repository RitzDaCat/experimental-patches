#!/usr/bin/env bash

set -euo pipefail

destination=${1:?destination directory required}

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
# shellcheck source=lib/capture-common.sh
source "$root/scripts/lib/capture-common.sh"
duration_seconds=$CAPTURE_WINDOW_SECONDS
auxiliary_duration_seconds=$CAPTURE_STATE_WINDOW_SECONDS
NS_PER_SECOND=1000000000
"$root/scripts/check_trace_safety.sh"
mkdir -p "$destination"

clock_file="$destination/clock-correlation.tsv"
python3 "$root/tools/capture_clock_sync.py" pre-window --header > "$clock_file"

# Every DRM card that drives a connected display: the one GPU on a desktop,
# and each scanout GPU on a hybrid laptop or a multi-GPU machine.
display_cards() {
    local status card
    for status in /sys/class/drm/card[0-9]*-*/status; do
        [[ -r $status && $(< "$status") == connected ]] || continue
        card=${status%/status}
        card=${card##*/}
        printf '%s\n' "${card%%-*}"
    done | sort -u
}

probe_source="$root/tools/drm_color_pipeline_probe.cpp"
probe_binary="$root/artifacts/build/tools/drm_color_pipeline_probe"
mapfile -t drm_cards < <(display_cards)
probe_ready=0
probe_missing='g++ and pkg-config needed'
if (( ${#drm_cards[@]} )) && command -v g++ >/dev/null && command -v pkg-config >/dev/null; then
    if [[ -x $probe_binary && ! $probe_source -nt $probe_binary ]]; then
        probe_ready=1
    else
        mkdir -p "$(dirname "$probe_binary")"
        # The probe needs the colour pipeline API of a recent libdrm. Without
        # it the capture goes on and the dump says why it is missing.
        # shellcheck disable=SC2046
        if pkg-config --exists libdrm \
            && g++ -std=c++20 -O2 -Wall -Wextra -Wpedantic \
                $(pkg-config --cflags libdrm) "$probe_source" \
                -o "$probe_binary" $(pkg-config --libs libdrm) 2> "$probe_binary.log"; then
            probe_ready=1
        else
            libdrm_version=$(pkg-config --modversion libdrm 2>/dev/null || printf 'unavailable')
            probe_missing="it does not build against libdrm $libdrm_version, see $probe_binary.log"
        fi
    fi
fi

# Dump the DRM color state of every display card. A card the user cannot open
# is named in the output, so a missing dump is never silent.
probe_drm_color() {
    local phase=$1 card device
    if (( ! probe_ready )); then
        printf 'DRM color probe unavailable (display cards: %s; %s)\n' \
            "${drm_cards[*]:-none}" "$probe_missing" > "$destination/drm-color-$phase.txt"
        return 0
    fi
    for card in "${drm_cards[@]}"; do
        device=/dev/dri/$card
        printf '== %s (%s)\n' "$device" "$(drm_driver "/sys/class/drm/$card")"
        if [[ -r $device && -w $device ]]; then
            "$probe_binary" --device "$device" --blob-dir "$destination/drm-blobs-$phase/$card" 2>&1 || true
        else
            printf 'not readable and writable by %s\n' "$(id -un)"
        fi
    done > "$destination/drm-color-$phase.txt"
    find "$destination/drm-blobs-$phase" -type f -print0 2>/dev/null \
        | sort -z | xargs -0 -r sha256sum > "$destination/drm-blobs-$phase.sha256"
}

probe_drm_color before

critical_processes=(kwin_wayland "${AUDIO_PROCESSES[@]}")
declare -a labels pids tids before_runtime before_wait before_switches

for process_name in "${critical_processes[@]}"; do
    while read -r pid; do
        [[ -n $pid ]] || continue
        for task in /proc/"$pid"/task/*; do
            [[ -r $task/comm && -r $task/schedstat ]] || continue
            read -r thread_name < "$task/comm"
            tid=${task##*/}
            labels+=("$process_name/$thread_name")
            pids+=("$pid")
            tids+=("$tid")
            read -r runtime wait switches < "$task/schedstat"
            before_runtime+=("$runtime")
            before_wait+=("$wait")
            before_switches+=("$switches")
        done
    done < <(pgrep -u "$UID" -x "$process_name" 2>/dev/null || true)
done

# Every thread with its scheduling class, priority and CPU, busiest first.
process_table() {
    ps -eLo pid,tid,cls,rtprio,pri,psr,pcpu,stat,time,comm,args --sort=-pcpu
}

boot_id=$(< /proc/sys/kernel/random/boot_id)
live_pid=$(kwin_pid)
kwin_start_epoch=
if [[ -n $live_pid && -d /proc/$live_pid ]]; then
    kwin_start_epoch=$("$root/scripts/process_start_epoch" "$live_pid")
fi
process_table > "$destination/processes-before.txt"
cat /proc/interrupts > "$destination/interrupts-before.txt"

python3 "$root/tools/capture_clock_sync.py" window-start >> "$clock_file"
# CLOCK_BOOTTIME includes suspend; CLOCK_MONOTONIC does not. Deriving the boot
# epoch from the monotonic clock places it late by the total suspended time, so
# after a resume the analyzer rejects live telemetry as "from an earlier boot".
start_clocks=$(python3 "$root/tools/capture_clock_sync.py" start --window-keys)
start_epoch_ns=$(kv_field start_epoch_ns <<<"$start_clocks")
start_epoch=$(( start_epoch_ns / NS_PER_SECOND ))
{
    printf 'duration_seconds=%s\n' "$duration_seconds"
    printf 'start_epoch=%s\n' "$start_epoch"
    printf '%s\n' "$start_clocks"
    printf 'kernel=%s\n' "$(uname -r)"
    printf 'boot_id=%s\n' "$boot_id"
    printf 'kwin_pid=%s\n' "$live_pid"
    printf 'kwin_start_epoch=%s\n' "$kwin_start_epoch"
} > "$destination/window.txt"

sleep "$duration_seconds"

end_clocks=$(python3 "$root/tools/capture_clock_sync.py" end --window-keys)
end_epoch_ns=$(kv_field end_epoch_ns <<<"$end_clocks")
end_epoch=$(( end_epoch_ns / NS_PER_SECOND ))
# Epoch nanoseconds as fractional seconds, which journalctl --since/--until
# take, so the fault scan covers exactly the window.
epoch_seconds() {
    printf '%d.%09d' "$(( $1 / NS_PER_SECOND ))" "$(( $1 % NS_PER_SECOND ))"
}
printf 'end_epoch=%s\n%s\n' "$end_epoch" "$end_clocks" >> "$destination/window.txt"
python3 "$root/tools/capture_clock_sync.py" post-window >> "$clock_file"
printf 'label\tpid\ttid\tcpu_ms\trunqueue_wait_ms\tswitches\n' \
    > "$destination/thread-deltas.tsv"
for index in "${!tids[@]}"; do
    task=/proc/"${pids[$index]}"/task/"${tids[$index]}"
    [[ -r $task/schedstat ]] || continue
    read -r runtime wait switches < "$task/schedstat"
    awk \
        -v label="${labels[$index]}" \
        -v pid="${pids[$index]}" \
        -v tid="${tids[$index]}" \
        -v before_runtime="${before_runtime[$index]}" \
        -v before_wait="${before_wait[$index]}" \
        -v before_switches="${before_switches[$index]}" \
        -v runtime="$runtime" \
        -v wait="$wait" \
        -v switches="$switches" \
        'BEGIN { printf "%s\t%s\t%s\t%.6f\t%.6f\t%d\n", label, pid, tid, (runtime - before_runtime) / 1000000, (wait - before_wait) / 1000000, switches - before_switches }' \
        >> "$destination/thread-deltas.tsv"
done

process_table > "$destination/processes-after.txt"
cat /proc/interrupts > "$destination/interrupts-after.txt"

probe_drm_color after

# GPU and audio samplers run after the precision window. Their driver queries
# and text formatting are valuable state evidence, but must not perturb the
# frame-timing distribution being measured above.
declare -a background_pids=()
python3 "$root/tools/capture_clock_sync.py" auxiliary_start --window-keys >> "$destination/window.txt"
"$root/scripts/sample_gpus.sh" "$auxiliary_duration_seconds" "$destination" \
    > "$destination/gpu-samplers.txt" 2>&1 &
background_pids+=("$!")
if command -v pw-top >/dev/null; then
    timeout "$auxiliary_duration_seconds" pw-top -b > "$destination/pipewire-window.txt" 2>&1 &
    background_pids+=("$!")
fi
for background_pid in "${background_pids[@]}"; do
    wait "$background_pid" 2>/dev/null || true
done
python3 "$root/tools/capture_clock_sync.py" auxiliary_end --window-keys >> "$destination/window.txt"

pipewire_snapshot > "$destination/pipewire-after.txt"
journalctl --user --since "@$(epoch_seconds "$start_epoch_ns")" --until "@$(epoch_seconds "$end_epoch_ns")" --no-pager -o short-precise 2>/dev/null \
    | grep -Ei "$AUDIO_FAULT_PATTERN" \
    > "$destination/audio-faults.txt" || true

telemetry_destination="$destination/kwin-telemetry"
mkdir -p "$telemetry_destination"
printf 'source\tbytes\tmodified_epoch\n' > "$destination/telemetry-files.tsv"
while IFS= read -r telemetry_file; do
    printf '%s\t%s\t%s\n' \
        "$telemetry_file" \
        "$(stat -c %s "$telemetry_file")" \
        "$(stat -c %Y "$telemetry_file")" \
        >> "$destination/telemetry-files.tsv"
    cp -a "$telemetry_file" "$telemetry_destination/"
done < <(telemetry_files "${TIMING_TELEMETRY_GLOBS[@]}" "${COLOR_TELEMETRY_GLOBS[@]}")

printf 'Pipeline window saved: %s\n' "$destination"
