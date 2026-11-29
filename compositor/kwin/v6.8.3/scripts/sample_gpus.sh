#!/usr/bin/env bash
# Sample every GPU's load, clocks, power and temperature for a bounded time.
#
# usage: sample_gpus.sh SECONDS DESTINATION
#
# NVIDIA's proprietary driver exposes none of this in sysfs, so it is read
# with nvidia-smi once for all NVIDIA GPUs. Every other DRM driver (amdgpu,
# i915, xe, nouveau, ...) is read from the sysfs files it provides; each card
# gets a CSV with one column per file found, so a driver that lacks a file
# simply has no column for it. A card with nothing readable is named in the
# output rather than skipped silently. Each card is named with its PCI
# address, and the NVIDIA rows carry pci.bus_id, so the CSVs of a hybrid or
# multi-GPU machine can be told apart. power/runtime_status records whether a
# card was runtime suspended, which reading some of these files can end.

set -euo pipefail

duration_seconds=${1:?duration in seconds required}
destination=${2:?destination directory required}
# One sample per second: the GPU's own power and clock counters update at
# about this rate, and these samples describe state, not frame timing.
sample_period_seconds=1
# The DRM class directory; tests point it at a fake tree.
drm_class=${DRM_CLASS_DIR:-/sys/class/drm}
# shellcheck source=lib/capture-common.sh
source "$(dirname -- "${BASH_SOURCE[0]}")/lib/capture-common.sh"

# Readable files relative to the card or its device directory, by sysfs name.
# Patterns expand to every match: xe has one directory per tile and GT.
sysfs_columns=(
    power/runtime_status      # every PCI device
    gpu_busy_percent          # amdgpu
    mem_busy_percent          # amdgpu
    gt_act_freq_mhz           # i915
    gt_cur_freq_mhz           # i915
    'tile*/gt*/freq0/act_freq'  # xe
    'tile*/gt*/freq0/cur_freq'  # xe
)
# hwmon files, read from the card's first hwmon directory. i915 and xe report
# cumulative energy in microjoules instead of power.
hwmon_columns=(power1_average power1_input energy1_input temp1_input)

nvidia_gpus=0
declare -a sampler_pids=()

for card_path in "$drm_class"/card[0-9]*; do
    [[ ${card_path##*/} =~ ^card[0-9]+$ ]] || continue
    card=${card_path##*/}
    device=$card_path/device
    driver=$(drm_driver "$card_path")
    if [[ $driver == nvidia ]]; then
        nvidia_gpus=$(( nvidia_gpus + 1 ))
        continue
    fi

    declare -a files=() names=()
    for column in "${sysfs_columns[@]}"; do
        # The device holds the PCI device's files, power/ included (the card
        # directory has its own power/ for the DRM minor); the card directory
        # holds i915's gt files.
        for base in "$device" "$card_path"; do
            matches=()
            for file in "$base"/$column; do
                [[ -r $file ]] && matches+=("$file")
            done
            if (( ${#matches[@]} )); then
                for file in "${matches[@]}"; do
                    files+=("$file")
                    name=${file#"$base"/}
                    names+=("${name//\//_}")
                done
                break
            fi
        done
    done
    hwmon=$(compgen -G "$device/hwmon/hwmon*" | head -n 1 || true)
    for column in "${hwmon_columns[@]}"; do
        if [[ -n $hwmon && -r $hwmon/$column ]]; then
            files+=("$hwmon/$column")
            names+=("$column")
        fi
    done
    # Only power/runtime_status is a PCI device with no GPU counters.
    if (( ${#files[@]} == 0 )) || [[ ${names[*]} == power_runtime_status ]]; then
        printf '%s (%s): no readable load, clock or power files\n' "$card" "$driver"
        continue
    fi

    printf '%s (%s, %s): sampling %s\n' "$card" "$driver" "$(basename "$(readlink -f "$device")")" "${names[*]}"
    (
        output="$destination/gpu-$card.csv"
        (IFS=,; printf 'epoch_ns,%s\n' "${names[*]}") > "$output"
        deadline=$(( SECONDS + duration_seconds ))
        while (( SECONDS < deadline )); do
            row=$(date +%s%N)
            for file in "${files[@]}"; do
                # A file that cannot be read this time (a suspended card can
                # refuse) leaves an empty cell; the sampler keeps going.
                { value=$(< "$file"); } 2>/dev/null || value=
                row+=,$value
            done
            printf '%s\n' "$row" >> "$output"
            sleep "$sample_period_seconds"
        done
    ) &
    sampler_pids+=("$!")
done

if (( nvidia_gpus )); then
    if command -v nvidia-smi >/dev/null; then
        printf 'nvidia: sampling %d GPU(s) with nvidia-smi\n' "$nvidia_gpus"
        timeout "$duration_seconds" nvidia-smi \
            --query-gpu=timestamp,index,pci.bus_id,pstate,utilization.gpu,utilization.memory,clocks.current.graphics,clocks.current.memory,power.draw,temperature.gpu \
            --format=csv -l "$sample_period_seconds" > "$destination/nvidia-window.csv" 2>&1 &
        sampler_pids+=("$!")
    else
        printf 'nvidia: %d GPU(s) found but nvidia-smi is not installed\n' "$nvidia_gpus"
    fi
fi

for pid in "${sampler_pids[@]}"; do
    status=0
    wait "$pid" || status=$?
    # timeout ends nvidia-smi on purpose and exits 124.
    (( status == 0 || status == 124 )) || printf 'sampler %s exited with status %s\n' "$pid" "$status"
done
