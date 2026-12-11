# KWin and NVIDIA reference map

Reference diagrams of the colour path and the frame timing path, from the
client buffer to the panel, for the exact versions below. Older audits
(`WAYLAND_FRAME_PIPELINE.md`, `END_TO_END_INTERACTIVE_PIPELINE.md`,
`NVIDIA_FENCE_AND_COMMIT_QUEUE.md`, `HDR_SDR_COLOR_PIPELINE_AUDIT.md`) describe
KWin 6.7.3 and NVIDIA 610.43.03; where they disagree with this file, this file
is the current one.

## Versions

| Component | Version | Source read |
| --- | --- | --- |
| KWin | 6.8.4 plus this repository's series, revision 44 | upstream `v6.8.4` (`0cfbdfe0`, incorporating `19404161`, `47f03822`, `4881e5cd`, `d645dc2d`) + consolidated patches `0001`–`0011` |
| NVIDIA | open kernel modules 620.73.04 | `/usr/src/nvidia-620.73.04` (`kernel-open/nvidia-drm`, `src/nvidia-modeset`) |
| Kernel | 7.3.5-2-cachyos (capture baseline) | |
| GPU | GeForce RTX 4090 | |
| Hardware dumps | `tools/drm_color_pipeline_probe.cpp` | `docs/data/nvidia-620.73.04/` |

KWin `path:line` anchors below were recorded against the revision 30 tree (before
the 27-patch to 9-patch consolidation); patch identifiers (`0001`–`0011`) and
behavioral descriptions reflect revisions 35–44 (see
[REV38_39_MAGIC_NUMBER_AUDIT.md](REV38_39_MAGIC_NUMBER_AUDIT.md) for the rev
38–39 timing-constant replacements, and §2.15 below for rev 43–44 direct-scanout
delta commits and 8 kHz input / cursor fast paths). Each KWin row says whether
the code is upstream (U) or from a patch in this series (`0001`–`0011`). NVIDIA
locations are relative to `/usr/src/nvidia-620.73.04`.

Short names: `nvidia-drm/` is `kernel-open/nvidia-drm/nvidia-drm-*.c`,
`nvkms/` is `src/nvidia-modeset/src/nvkms-*.c`, `kapi` is
`src/nvidia-modeset/kapi/src/nvkms-kapi.c`, `nvkms-linux` is
`kernel-open/nvidia-modeset/nvidia-modeset-linux.c`.

Update this file when either version changes: re-run the probe, re-read the
cited locations, and change the version table first.

## Part 1: Colour

### 1.1 Whole chain

```mermaid
flowchart LR
    C["Client buffer<br/>format + image description"] --> D{"KWin: direct<br/>scanout possible?"}
    D -- "yes: plane pipeline matches" --> P["NVIDIA plane pipeline<br/>Lite in practice"]
    D -- "no" --> R["KWin GL render<br/>into layerBlendingColor"]
    R --> PP["Primary plane<br/>pipeline Bypass"]
    P --> B["Head blend<br/>planes + cursor"]
    PP --> B
    K["Cursor plane<br/>AR24, no pipeline"] --> B
    B --> O["Head output LUT<br/>NV_CRTC_REGAMMA_*"]
    O --> X["Connector<br/>Colorspace, HDR_OUTPUT_METADATA, max bpc"]
    X --> L["Panel"]
```

What sits in the blend space depends on the post-blend offload (section 1.5):
with the offload on, every plane holds linear light and the output LUT does the
PQ or gamma 2.2 encode; with it off, planes hold encoded values and the output
LUT does only the residual mapping.

### 1.2 NVIDIA plane hardware

`plane_build_single_pipeline()` (`kernel-open/nvidia-drm/nvidia-drm-color-pipeline.c:150-290`)
builds each pipeline from the same list of hardware stages. A stage is left out
of a pipeline, never reordered.

```mermaid
flowchart LR
    FMT["FMT<br/>3x4 matrix<br/>YUV to RGB"] --> ILUT
    subgraph ILUT["ILUT: one FP16 LUT surface"]
        TF["1D curve<br/>PQ 125 EOTF only"] --> DL["1D LUT<br/>1024, linear interp"] --> MU["Multiplier<br/>S31.32"]
    end
    ILUT --> C00["CSC00<br/>3x4 matrix<br/>RGB to LMS"]
    C00 --> L0["CSC0LUT<br/>PQ inverse EOTF<br/>no bypass"]
    L0 --> C01["CSC01<br/>3x4 matrix<br/>LMS to ICtCp"]
    C01 --> TMO["TMO<br/>1D LUT 1024<br/>single channel"]
    TMO --> C10["CSC10<br/>3x4 matrix<br/>ICtCp to LMS"]
    C10 --> L1["CSC1LUT<br/>PQ EOTF<br/>no bypass"]
    L1 --> C11["CSC11<br/>3x4 matrix<br/>blend matrix"]
    C11 --> BL["to head blend"]
```

| Pipeline | Stages present | Where offered |
| --- | --- | --- |
| NVIDIA Full | FMT, ILUT (TF, LUT, multiplier), CSC00, CSC0LUT, CSC01, TMO, CSC10, CSC1LUT, CSC11 (11 colorops) | primary planes (`supportsICtCp`) |
| NVIDIA Lite | FMT, ILUT (TF, LUT, multiplier), CSC11 (5 colorops) | every plane |
| NVIDIA FP Full | CSC00, CSC0LUT, CSC01, TMO, CSC10, CSC1LUT, CSC11 (7 colorops) | primary planes |
| NVIDIA FP Lite | CSC11 (1 colorop) | every plane |

Facts from the source that the colorop API does not show:

- The three ILUT colorops are folded into one FP16 LUT surface:
  `multiplier x LUT(TF(x))`, where the LUT is indexed by the PQ output when the
  TF is set (`kernel-open/nvidia-drm/nvidia-drm-crtc.c:640-835`). The curve
  colorop offers PQ only, so sRGB or gamma 2.2 decode must go through the LUT.
  PQ 125 adds an implicit 125x to the multiplier
  (`nvidia-drm-color-pipeline.c:386-403`, `430-441`).
- TMO is one channel. It works on intensity (I of ICtCp) via hardware channel 1 (G), while `create_drm_tmo_surface()` enforces `r == g == b` (`nvidia-drm-crtc.c:887-898`). Raw RGB data fed through it loses its colour balance (the pink tint that revision 30 removed). Revision 42's Vendor Full ICtCp TMO pipeline (`0006`) swaps R↔G in `NV_PLANE_LMS_TO_ITP_CTM` and `NV_PLANE_ITP_TO_LMS_CTM` so `I` lands on hardware channel 1 (G) while `Ct`/`Cp` pass through untouched.
- CSC0LUT and CSC1LUT are switched on in hardware only when the driver's own
  ICtCp mode is on or CSC01 or CSC10 is not identity
  (`src/nvidia-modeset/src/nvkms-evo3.c:700-745`, `1130-1180`). Otherwise
  they cancel, so the result matches the API either way.
- FP pipelines have no FMT and no ILUT, because the FMT stage is skipped for
  FP16 input (`nvidia-drm-color-pipeline.c:507-519`).
- Setting the plane colour pipeline client cap clears the vendor plane state
  (`NV_PLANE_*`), even while `COLOR_PIPELINE` is Bypass
  (`nvidia-drm-color-pipeline.c:610-618`). A colorop the chosen pipeline
  lacks counts as bypassed (`312-366`). With Bypass, NVKMS may program its own
  CSC defaults, because the CTMs do not default to identity (`670-677`).

### 1.3 NVIDIA head (post-blend)

```mermaid
flowchart LR
    PL["Plane outputs<br/>after CSC11"] --> BL["Blend"]
    CU["Cursor plane<br/>no pipeline"] --> BL
    BL --> DV["Divisor<br/>NV_CRTC_REGAMMA_DIVISOR"]
    DV --> OT["Curve<br/>NV_CRTC_REGAMMA_TF: PQ or Default"]
    OT --> OL["LUT<br/>NV_CRTC_REGAMMA_LUT 1024 UNORM16"]
    OL --> HD["Head output<br/>HDR infoframe from connector"]
```

- The output LUT is one UNORM16 surface. With TF PQ it uses a logarithmic
  segment table and the LUT is indexed by the PQ output; with TF Default it is
  a uniform 1024-entry LUT (`nvidia-drm-crtc.c:970-1110`).
- Legacy `GAMMA_LUT` is used only when `NV_CRTC_REGAMMA_LUT` is unset,
  `NV_CRTC_REGAMMA_TF` is not PQ and the divisor is at most 1
  (`nvidia-drm-crtc.c:985-991`, `1100-1109`). With neither LUT and TF Default
  the output LUT is off (`2816-2839`).
- There is no post-blend matrix. Legacy CRTC `CTM` is written into every
  plane's CSC11 (`nvidia-drm-crtc.c:1489-1500`), and a plane's `BLEND_CTM`
  replaces it (`nvkms-evo3.c:1156-1158`). Legacy CRTC `DEGAMMA_LUT` is folded
  into every plane's ILUT, and only when no plane multiplier is set
  (`nvidia-drm-crtc.c:822-835`, `1553-1592`).
- The cursor is blended before the output LUT, so cursor pixels must be in the
  blend space.

### 1.4 Probe results

| Dump | State | What it shows |
| --- | --- | --- |
| `drm-probe-revision29-desktop.txt` | revision 29, desktop | both primary planes Bypass with AB30 buffers; output LUT TF Default on both heads |
| `drm-probe-revision29-lockscreen.txt` | revision 29, lock screen, cursor visible | 4K head: primary plane on NVIDIA Full with an AR24 buffer, output TF Default (the pink case); 1080p head: NVIDIA Lite with output TF PQ and divisor 26.316 |

The NVIDIA Full selection in the lock screen dump came from the compensation
code that revision 30 removed. Revisions 30 through 35 have not been re-probed
yet.

### 1.5 KWin colour decisions

#### Client description

| Step | Rule | Location |
| --- | --- | --- |
| Default | no colour-management object: NV12/XYUV and other formats sRGB (BT.709, gamma 2.2), P010 BT2020PQ | `src/wayland/surface.cpp:298-345` (U) |
| Parametric | PQ range forced to min..min+10000; maxHdr from maxCLL, else mastering max | `src/wayland/colormanagement_v1.cpp:288-338` (U) |
| Windows clients | wine, wine64 and gamescope are detected and get reference 203 and max 1000 from `Windows_HDR` | `colormanagement_v1.cpp:317-322`, `src/scene/surfaceitem_wayland.cpp:206-219` (U) |
| Intent | default Perceptual; "absolute" maps to RelativeColorimetric | `surface_p.h:93`, `colormanagement_v1.cpp:218-234` (U) |

#### Output colour state

```mermaid
flowchart TD
    E["EDID, ICC, user overrides,<br/>brightness, Night Light"] --> CD["createColorDescription<br/>drm_output.cpp:439-536"]
    CD --> NL["applyNightLight<br/>drm_output.cpp:410-417"]
    NL --> T{"tryKmsColorOffloading<br/>drm_output.cpp:744-836"}
    T -- "PreferAccuracy" --> SA["no CRTC pipeline<br/>layerBlendingColor = encoding<br/>shadow buffer if needed"]
    T -- "otherwise" --> TC{"test commit:<br/>blending to encoding<br/>on the CRTC"}
    TC -- "pass" --> OK["blendingColor = gamma 2.2<br/>CRTC does the encode"]
    TC -- "fail, output gamma 2.2, no ICC" --> SM{"matrix-only pipeline<br/>test<br/>drm_output.cpp:815-827"}
    TC -- "fail, PQ or ICC" --> SH["shadow buffer if needed<br/>layerBlendingColor = encoding"]
    SM -- "pass" --> OK
    SM -- "fail" --> SH
```

All of this is upstream. It re-runs on queued output changes, brightness
changes from `present`, and channel factor changes.

#### Layer setup (once per frame)

```mermaid
flowchart TD
    S["Compositor::setupLayers<br/>compositor.cpp:740-922"] --> A["assignLayers<br/>primary plane + cursor<br/>no overlays on NVIDIA release builds"]
    A --> N{"scene composited?"}
    N -- "yes" --> RS["resetPostBlendPipeline"]
    N -- "no" --> E{"a scanout candidate's<br/>desc to blendingColor<br/>is not identity?"}
    E -- "no" --> RS
    E -- "yes" --> PB{"setPostBlendPipeline<br/>linear blend, CRTC encodes<br/>(0007 keeps this with a cursor)"}
    PB -- "refused or test fails" --> RS
    PB -- "ok" --> PL["plane pipeline =<br/>desc to layerBlendingColor"]
    RS --> PL
    PL --> EC{"early checks: no shadow buffer,<br/>not PreferAccuracy<br/>drm_egl_layer.cpp:112-127"}
    EC -- "fail" --> ERR
    EC -- "pass" --> M{"first NVIDIA pipeline<br/>that matches structurally"}
    M -- "match" --> SC["direct scanout"]
    M -- "none" --> ERR["setupLayers error<br/>compositor.cpp:905-910"]
    SC --> TP{"testPresentation"}
    TP -- "fail" --> FB
    ERR --> FB["fall back: scene + cursor,<br/>then scene only<br/>compositor.cpp:1057-1081"]
    FB --> SG["scene composited: offload reset,<br/>scene renders into blendingColor"]
    TP -- "pass" --> RL["renderLayers<br/>repaint layers with stale colour (0007)"]
    SG --> RL
```

| Step | Location |
| --- | --- |
| Overlay use off for NVIDIA in release builds | `src/backends/drm/drm_output.cpp:363-373` (U) |
| Offload decision; replaces upstream's single-layer test | `src/compositor.cpp:865-891` (`0007`), reset at `892-895` (U) |
| `setPostBlendPipeline`: needs atomic, colour pipelines, no lease, no shadow buffer; skips the test in steady state | `drm_output.cpp:838-874` (U) |
| Plane pipeline built and matched | `compositor.cpp:512-601` (U, `0004` telemetry); `drm_pipeline.cpp:298-315` (U) |
| Early scanout checks: shadow buffer, PreferAccuracy | `drm_egl_layer.cpp:112-127` (U) |
| Rendered layers without a shadow buffer (the cursor, and the scene when the offload is off) draw into `layerBlendingColor` | `drm_egl_layer_surface.cpp:171` (`0007`) |
| Stale colour repaint | `compositor.cpp:1095-1099`, `drm_egl_layer.cpp:86-89`, `drm_egl_layer_surface.cpp:309-312` (`0007`) |
| Fallbacks | `compositor.cpp:1057-1081`, `1146-1176` (U) |

Plane pipelines and the post-blend offload, and so all of `0007`'s effect, exist
only when `KWIN_DRM_USE_COLOR_PIPELINE=1`: `setPostBlendPipeline` needs
`colorPipelineSupported()` (`drm_output.cpp:844`), which is false otherwise.
Upstream 6.8.3 defaults the variable to off (`src/backends/drm/drm_gpu.cpp:61`,
`207`). In revision 35, `0007` is additionally gated behind `[LatencyExperiment]`
`LinearCursorOffload` / `KWIN_LINEAR_CURSOR_OFFLOAD` (`0001`, default on when
the running kernel matches `/etc/kwin-latency/allowed-kernel`). Revision 35 has
no NVIDIA-specific plane gate.

#### Pipeline pick

KWin takes the first pipeline in kernel order (Full, Lite, FP Full, FP Lite)
whose colorops can hold the KWin pipeline. Format does not affect the pick; the
atomic test decides whether the driver accepts the buffer on it, and there is
no retry with the next pipeline. Derived from the matcher
(`drm_colorop.cpp:171-295`), not run:

| Case | KWin ops | Pick |
| --- | --- | --- |
| 8 or 10-bit gamma 2.2 client, offload on | gamma 2.2 TF, matrix | Lite: LUT does TF, multiplier the range, CSC11 the gamut |
| Same, offload off, gamut differs | TF, matrix, inverse TF | none, composited |
| Same, offload off, same gamut | TF, inverse TF | Lite (one LUT) |
| FP16 linear, no tone mapping | matrix, clamp, matrix | Lite (LUT does the clamp) |
| Tone-mapped source (HDR above the output peak) | tone mapper ops plus a clamp | none, composited: no slot after Full's last matrix |

#### Head programming

| Output | Post-blend ops | NVIDIA output LUT | Location |
| --- | --- | --- | --- |
| HDR, offload on | multiplier, inverse PQ | TF PQ, divisor = range / scale | `drm_colorop.cpp:521-645` (`0006`) |
| HDR, offload off | gamma 2.2 TF, inverse PQ | TF Default, uniform LUT | same |
| SDR, offload on | multiplier, inverse gamma 2.2 | TF Default, uniform LUT | same |

With `0006` (`[LatencyExperiment] NvidiaOutputLut` / `KWIN_NVIDIA_OUTPUT_LUT`,
default on under `0001`), the NVIDIA output LUT replaces `GAMMA_LUT` at CRTC
creation (`drm_crtc.cpp:65-88`, `116-119`). Toggling `NvidiaOutputLut=false`
live on a CRTC created with `0006` active falls back to a uniform
`NV_CRTC_REGAMMA_LUT` (rather than rebinding legacy `GAMMA_LUT`), and moving
from disabled startup to `NV_CRTC_REGAMMA_*` requires a KWin restart. Connector
properties (Colorspace, HDR_OUTPUT_METADATA from EDID, max bpc) are written on
modeset commits, and on the next ordinary commit when `needsModesetProperties`
is set (`drm_pipeline.cpp:91-96`, `199-204`, `395-470`, U).

### 1.6 Open colour items

Found while mapping; none is fixed in revision 35.

1. Test churn: if the offload test passes but scanout then fails, the fallback
   resets the offload and the next frame tests it again
   (`drm_output.cpp:838-874`, `compositor.cpp:1057-1081`, U; reached more often
   with `0007`).
2. SDR with the offload, and HDR without it, encode through a uniform
   1024-entry LUT. Near black the first step spans about 4% of output. Not
   measured.
3. The cursor plane is AR24 only, so a linear cursor bands in dark tones. The
   default Breeze cursor is black and white and does not show it.
4. `scanoutNeedsEncode` always builds the pipeline as fixed point
   (`compositor.cpp:883`), while scanout uses the buffer type (`566`).
5. HDR_OUTPUT_METADATA writes the EDID max frame-average luminance into the
   max mastering luminance and max_cll fields too (`drm_pipeline.cpp:765-771`,
   U).
6. With plane pipelines off on NVIDIA, the legacy CRTC `CTM` is in neither
   chain and is never cleared (`drm_crtc.cpp:93`, `108`, U).
7. Not traced: which formats NVIDIA accepts on Lite (the probe does not decode
   `IN_FORMATS`), and the blend precision in linear.

## Part 2: Frame timing

### 2.1 Threads

| Thread | Priority | Runs | Location |
| --- | --- | --- | --- |
| KWin main | SCHED_RR minimum | Wayland dispatch, input dispatch, RenderLoop timers, composite, page flip events, fence notifiers | `src/main_wayland.cpp:297`, `src/utils/realtime.cpp:17-28` (U) |
| libinput-connection | SCHED_RR minimum | libinput fd read and event queue | `src/backends/libinput/libinputbackend.cpp:17-25` (U) |
| DrmCommitThread, one per output | SCHED_RR minimum | atomic commits at the target time | `src/backends/drm/drm_commit_thread.cpp:40-149` (U) |

### 2.2 Input to photon, one frame

```mermaid
sequenceDiagram
    autonumber
    participant HW as Mouse / keyboard
    participant LI as libinput thread
    participant M as KWin main thread
    participant C as Client
    participant CT as DRM commit thread
    participant NV as nvidia-drm / NVKMS
    participant P as Panel
    HW->>LI: evdev event, fd readable
    LI->>LI: libinput_dispatch, queue events
    LI->>M: eventsRead (queued signal, only if queue was empty)
    M->>M: processEvents: drain queue, coalesce relative motion
    M->>C: wl_pointer / wl_keyboard, flushed at end of loop pass
    C->>C: render frame on GPU
    C->>M: wl_surface.commit + acquire fence
    M->>M: transaction waits on fence (0009 skips for lone direct-scanout VRR/tearing surface)
    M->>M: apply state, RenderLoop::scheduleRepaint
    M->>M: PreciseTimer wake = target - expected time
    M->>M: composite: setupLayers, atomic TEST_ONLY
    M->>M: render if composited, GL fence
    M->>CT: present: addCommit, fence deadline set, wake eventfd (0009)
    CT->>CT: sleep_until target - safety margin
    CT->>CT: ppoll() on buffer fences + wake eventfd (0009) / poll(0) stock
    CT->>NV: DRM_IOCTL_MODE_ATOMIC NONBLOCK + PAGE_FLIP_EVENT
    NV->>P: flip latches at next vblank (VRR: when frame is ready)
    NV->>M: page flip event
    M->>C: presentation feedback, frame callbacks
    M->>CT: pageFlipped: next commit may go
```

### 2.3 Input path

```mermaid
flowchart TD
    FD["libinput fd readable<br/>connection.cpp:233-234"] --> HE["handleEvent: QRecursiveMutex,<br/>libinput_dispatch, queue<br/>connection.cpp:258-292"]
    HE --> Q{"queue was empty?"}
    Q -- "yes" --> ER["emit eventsRead<br/>queued to main thread"]
    Q -- "no" --> W["already pending drain"]
    ER --> PE["processEvents on main thread<br/>drains whole queue under mutex<br/>connection.cpp:386-404"]
    PE --> CO["coalesce relative motion<br/>connection.cpp:508-529"]
    CO --> PM["PointerInputRedirection::processMotion<br/>pointer_input.cpp:250-289"]
    CO --> KB["KeyboardInputRedirection::processKey<br/>keyboard_input.cpp:279"]
    PM --> CU["Cursors::setPos, CursorItem::setPosition<br/>cursor.cpp:57-60, workspacescene.cpp:173"]
    PM --> FW["ForwardInputFilter to seat<br/>input.cpp:2100-2147"]
    KB --> FW
    FW --> FL["wl_display_flush_clients<br/>at aboutToBlock<br/>display.cpp:128, 143-145"]
    CU --> CR["cursor plane path, 2.4"]
```

All upstream, except opt-in telemetry from this series around the drain.

### 2.4 Cursor plane

```mermaid
flowchart TD
    MV["cursor moved"] --> SR["OutputLayer::scheduleRepaint<br/>outputlayer.cpp:76-86"]
    SR --> RL["RenderLoop::scheduleRepaint<br/>(wakes a frame)"]
    SR --> T0["0 ms single-shot QTimer<br/>coalesces one loop pass<br/>compositor.cpp:791-798"]
    T0 --> PA["presentAsync with maxVrrCursorDelay<br/>compositor.cpp:809-828"]
    PA --> TT["TEST_ONLY of the full state on main thread,<br/>then a cursor-only partial commit<br/>drm_pipeline.cpp:490-527"]
    TT --> AC["addCommit to commit thread"]
    AC --> MG{"primary commit ready?"}
    MG -- "yes" --> ME["merged with it<br/>drm_commit_thread.cpp:235-265"]
    MG -- "no, VRR + game driving" --> HD["held until lastFlip + delay<br/>delay = 1 s / max(min VRR Hz + 2, 30)"]
    MG -- "no, VRR, no repaint driver" --> NW["no delay: goes now if<br/>lastFlip + 1/max Hz has passed<br/>compositor.cpp:810-817"]
    MG -- "no, fixed refresh" --> OW["own commit at next target"]
    RL --> CP{"composite runs before<br/>the 0 ms timer?"}
    CP -- "yes" --> WF["timer stopped,<br/>cursor goes with the frame<br/>compositor.cpp:838-842"]
```

Upstream disables the cursor plane under tearing (`drm_output.cpp:112-134`) and
downgrades a tearing request whenever a cursor or overlay plane is enabled
(`drm_output.cpp:307-314`). In revision 35, patch `0008`
(`TearingWithOtherPlanes`, default on under `[LatencyExperiment]`) keeps the
hardware cursor plane enabled and decides tearing per commit: a commit stays
tearing while only the primary plane's `FB_ID` changes, and falls back to VSync
when another plane changes, modeset properties change, or CRTC color-pipeline
or CRTC assignment state changes. Cursor-demoted frames immediately following
async flips are excluded from training `0005` (`DrmSafetyMargin`).

### 2.5 Client commit readiness

```mermaid
flowchart TD
    SC["wl_surface.commit<br/>surface.cpp:280, 378"] --> TR["Transaction::commit<br/>transaction.cpp:206-238"]
    TR --> F{"acquire fence"}
    F -- "linux-drm-syncobj" --> EV["DRM_IOCTL_SYNCOBJ_EVENTFD<br/>transaction.cpp:241-253"]
    F -- "implicit" --> SF["DMA_BUF_IOCTL_EXPORT_SYNC_FILE<br/>per plane<br/>transaction.cpp:256-290"]
    EV --> NO["QSocketNotifier on main thread<br/>no timeout"]
    SF --> NO
    NO --> RD{"isReady: fences, previous<br/>transaction, FIFO barrier<br/>transaction.cpp:47-59"}
    RD --> CT{"commit timing:<br/>requested time later than now?<br/>transaction.cpp:27, 237"}
    CT -- "yes" --> WT["hold; at prePaint compare with the<br/>next presentation time; fallback timer<br/>transaction.cpp:189-204, surface.cpp:1263-1279"]
    CT -- "no" --> AP["applyState: damaged, committed<br/>surface.cpp:750, 772"]
    AP --> SR["scheduleFrame to RenderLoop<br/>surfaceitem_wayland.cpp:117-122"]
```

The FIFO barrier is cleared when the frame is queued by `present()`, not at
the page flip (`surfaceitem_wayland.cpp:286`, `surface.cpp:1313-1326`). Frame
callbacks go out after `present()` with the previous flip's timestamp;
presentation feedback goes out at the page flip (`presentationtime.cpp:67-97`).
Under revision 35, patch `0009` (`EarlyBufferApply`, default on under
`[LatencyExperiment]`) bypasses the main-thread `Transaction::watchSyncObj()`
wait for a lone surface previously scanned out directly on a tearing or VRR
output with explicit sync (`linux-drm-syncobj`), no hardware cursor shown, and
no secondary consumer: it exports the acquire timeline point as a `sync_file`
and applies the state immediately so `DrmCommitThread` waits on the fence in
`ppoll()` instead of stalling `wl_surface.commit` on the main thread.

### 2.6 RenderLoop scheduling

```mermaid
flowchart TD
    SR["scheduleRepaint<br/>renderloop.cpp:683-718"] --> VD{"VRR or tearing, an active window<br/>on this output at 33.3 ms or faster,<br/>and damage not from it?<br/>renderloop.cpp:731-748"}
    VD -- "yes" --> DF["defer: stock 33.3 ms timer;<br/>0003 coalescer: max(lastFlip + cadence, now)<br/>renderloop.cpp:226-245"]
    VD -- "no" --> PF{"pending frames<br/>below cap? (1 VRR/tearing, 2 else)"}
    DF --> PF
    PF -- "no" --> RS["pendingReschedule"]
    PF -- "yes" --> EX["expected = min(render prediction +<br/>DRM safety + scheduler margin, 2 vblank)<br/>renderloop.cpp:403-405"]
    EX --> TG{"mode"}
    TG -- "VSync" --> VS["whole vblanks from last flip,<br/>double/triple hysteresis<br/>renderloop.cpp:407-461"]
    TG -- "tearing" --> TE["target = presentNotBefore"]
    TG -- "VRR" --> VR["target = max(presentNotBefore,<br/>lastFlip + 1/max Hz)"]
    VS --> WK["wake = target - expected<br/>absolute timerfd PreciseTimer<br/>renderloop.cpp:494-497"]
    TE --> WK
    VR --> WK
    WK --> DI["dispatch: stamp wake,<br/>train margin, frameRequested<br/>renderloop.cpp:611-617"]
    DI --> CM["Compositor::composite"]
```

This series' gated controllers run when the running kernel matches
`/etc/kwin-latency/allowed-kernel` (overridable via
`KWIN_COMPOSITOR_EXPERIMENT_KERNEL_RELEASE`) and `kwinrc`
`[LatencyExperiment] Enabled` is on (default on since revision 32;
`src/core/latencyexperiment.cpp`, `0001`). Patch `0002` (`PreciseTimer`
clamping and idle syscall elision) is unconditional; otherwise stock values run
on the same paths.

| Controller | What it learns | Location |
| --- | --- | --- |
| Wake margin | timer lateness (actual minus armed wake): second-largest plus a guard, per presentation mode, window 256; floor refresh/256, ceiling refresh/4 | `renderloop.cpp:257-371` (`0003`) |
| Render budget | raw render span without the stock 2 ms floor; floor refresh/64, ceiling 2 x refresh, window 128 | `renderloop.cpp:82-219` (`0003`) |
| Commit allowance | whole DRM safety base from fixed-refresh page flip timestamps, hit or miss within interval/8; floor refresh/2048, ceiling stock (`vblank + 1 ms`) | `drm_commit_thread.cpp:522`, `578-595`; `drm_safety_margin.cpp:16-62` (`0005`) |
| VRR repaint coalescing | defer non-driver damage to the game's cadence instead of 33.3 ms | `renderloop.cpp:226-236` (`0003`) |

The stock DRM safety margin is a base of vblank time plus 1 ms (overridable
with `KWIN_DRM_OVERRIDE_SAFETY_MARGIN`) plus an extra of up to
min(3 ms, interval/2) learned from lateness (`drm_commit_thread.cpp:213-229`,
`503`, U).

### 2.7 Compositor frame and DRM commit

```mermaid
flowchart TD
    CO["composite<br/>compositor.cpp:924-1213"] --> PN["prepareNewFrame, OutputFrame,<br/>VRR / tearing choice, prePaint"]
    PN --> SL["setupLayers: import scanout buffers,<br/>TEST_ONLY on main thread<br/>drm_pipeline.cpp:120-184"]
    SL --> RN["renderLayers: GL per composited layer"]
    RN --> ER["endRendering: glFlush, EGL native fence<br/>(glFinish if none, or with<br/>KWIN_DRM_FORCE_GL_FINISH_PRESENT)<br/>drm_egl_layer_surface.cpp:269-287"]
    ER --> PR["present, addCommit<br/>target: tearing now; VRR now if<br/>lastFlip + 1/max Hz passed; else next vblank<br/>drm_commit_thread.cpp:360-379"]
    PR --> DL["SYNC_IOC_SET_DEADLINE = target - safety<br/>drm_commit.cpp:261-268"]
    PR --> FC["frame callbacks, FIFO clear"]
    DL --> TH["commit thread"]
    TH --> IF{"flip in flight?"}
    IF -- "yes" --> WC["wait on condition variable,<br/>1 s page flip timeout"]
    IF -- "no" --> SU["sleep_until target - safety<br/>not woken by new commits<br/>drm_commit_thread.cpp:85-95"]
    SU --> OP["optimizeCommits: merge,<br/>TEST_ONLY on this thread"]
    OP --> RY{"ready: target + 500 us reached<br/>and every buffer fence signalled<br/>(0009 waits via ppoll on fds + wake eventfd)"}
    RY -- "not ready" --> RT["retry: ppoll wakeup (0009) or +50 us VRR/tearing,<br/>+1 vblank VSync"]
    RY -- "ready" --> SB["DRM_IOCTL_MODE_ATOMIC<br/>NONBLOCK, PAGE_FLIP_EVENT,<br/>ASYNC for tearing"]
    SB --> PF["page flip event on main thread<br/>drm_gpu.cpp:587-632"]
    PF --> PFD["presentation feedback,<br/>notifyFrameCompleted,<br/>queued commits re-targeted to next vblank,<br/>commit thread may go again<br/>drm_commit_thread.cpp:415-437"]
```

`IN_FENCE_FD` is now set for every driver (`drm_commit.cpp:129-130`, U), but
the buffer is already signalled before `DRM_IOCTL_MODE_ATOMIC` is issued. In
revision 35, patch `0009` replaces the 50 us readiness-poll loop on VRR/tearing
commits with `ppoll()` over the buffer readiness fds plus an `eventfd` signalled
by `addCommit()` (guarding against null `bufferRef`, empty fd sets, and
`POLLERR`/`POLLHUP`/`POLLNVAL` spins). A busy main thread still delays every
output's next commit, because each commit thread waits for the main thread to
handle the previous page flip.

### 2.8 Waits and bounds in KWin

| Wait | Location | Bound |
| --- | --- | --- |
| libinput mutex, reader vs drain | `connection.cpp:265`, `386` | none |
| Wayland flush | `display.cpp:128` | end of the current loop pass |
| Transaction fence notifier | `transaction.cpp:22-31` | none (bypassed by `0009` for lone direct-scanout VRR/tearing surfaces) |
| Commit timing and FIFO fallback timer | `surface.cpp:1263-1279`, `surface_p.h:220` | ceil ms of max(target minus now when commit timing waits, FIFO interval when the FIFO barrier waits); FIFO interval 50 ms until the first frame, then max(1.25 x refresh, 33.3 ms) |
| VRR deferral | `renderloop.cpp:236`, `244` | stock 33.3 ms; coalescer max(cadence, refresh) |
| Compositor wake | `renderloop.cpp:497` | expected time, at most 2 vblanks |
| Cursor timer | `compositor.cpp:794-798` | 0 ms |
| Commit thread, flip in flight | `drm_commit_thread.cpp:50` | 1 s |
| Commit thread, idle | `drm_commit_thread.cpp:52` | none |
| Commit thread sleep | `drm_commit_thread.cpp:89` | target minus safety margin |
| Fence not ready | `drm_commit_thread.cpp:103`, `105` | `ppoll()` on buffer fds + wake `eventfd` (`0009`) or 50 us fallback (VRR, tearing); 1 vblank (VSync) |
| VRR cursor delay | `drm_commit_thread.cpp:123`, `130` | lastFlip + at most 33.3 ms, 50 us polling |
| `glFinish` fallback | `drm_egl_layer_surface.cpp:278` | only without a native fence |

### 2.9 NVIDIA commit to scanout

The whole commit runs on the caller's ioctl thread, which is KWin's commit
thread. There is no driver workqueue for the commit itself.

```mermaid
sequenceDiagram
    autonumber
    participant CT as KWin commit thread (ioctl)
    participant DRM as nvidia-drm
    participant K as NVKMS (nvkms_lock)
    participant HW as Display engine
    participant KQ as nvkms_kthread_q
    participant M as KWin main thread
    CT->>DRM: DRM_IOCTL_MODE_ATOMIC NONBLOCK
    DRM->>DRM: atomic_check: colorops to plane state,<br/>build ILUT / TMO / OLUT surfaces on CPU
    DRM->>K: NVKMS_IOCTL_FLIP commit=false (validate)
    DRM->>DRM: flip_list not empty? return -EBUSY
    DRM->>DRM: swap_state, prepare_planes (implicit fences)
    DRM->>DRM: fences to display semaphores, dma_fence callback
    DRM->>K: NVKMS_IOCTL_FLIP commit=true
    K->>K: nvPreFlip: sync core update only if<br/>usage bounds rise or VRR state changes
    K->>HW: push window methods, kickoff
    DRM-->>CT: return 0
    HW->>HW: SEMAPHORE_ACQUIRE holds flip until fence READY
    HW->>HW: latch in the blank (non-tearing)<br/>or immediately (async)
    HW->>KQ: completion notifier, RM event, 0 us timer
    KQ->>K: take nvkms_lock, flip occurred event
    KQ->>K: second work item, nvkms_lock, GET_NEXT_EVENT
    KQ->>DRM: nv_drm_event_callback, nv_dev->lock
    DRM->>M: drm_crtc_send_vblank_event (timestamp, see 2.10)
```

| Step | Location |
| --- | --- |
| Commit entry, EBUSY with a pending flip (one flip per CRTC) | `nvidia-drm/modeset.c:761-815` |
| Check: plane colour state and LUT surfaces | `nvidia-drm/modeset.c:550-656`, `crtc.c:1540-1620`, `2742-2880` |
| Fences to display semaphores (at least 256) | `nvidia-drm/modeset.c:167-322`; `src/nvidia-modeset/kapi/src/nvkms-kapi-notifiers.c:255-339` |
| Commit and NVKMS flip | `nvidia-drm/modeset.c:403-548`; `nvkms/flip.c:551-763` |
| Synchronous core update when usage bounds rise, up to 3 s | `nvkms/hw-flip.c:2837-2876`; `nvkms/dma.c:195-235` |
| VRR active toggle syncs the channel | `nvkms/vrr.c:640-694`, `747` |
| Hardware fence wait | `kapi:2711-2725`; `nvkms/evo3.c:3578-3683` |
| Latch mode, async flips | `nvidia-drm/crtc.c:1710-1722`, `1810-1822`; `nvkms/evo3.c:3811-3827` |
| Completion chain | `nvkms/evo.c:4965-4972`; `nvkms-linux:838-861`, `1043-1199`; `kapi:3910-3970`; `nvidia-drm/drv.c:162-213`; `nvidia-drm/modeset.c:711-759` |

Facts that shape latency:

- Every commit and every TEST_ONLY makes an NVKMS validate ioctl under the
  global `nvkms_lock`, the same lock the completion chain takes twice.
  Commits on another output, or a synchronous core update, delay this
  output's flip event.
- The fence wait is in display hardware. The source has no CPU timeout, so a
  fence that never signals stalls that window channel.
- The flip event fires after the last previously active non-cursor layer
  reports flip occurred (`nvidia-drm/modeset.c:97-139`).
- Tearing is forced off when the format, size or layout changes, or when an
  ILUT or TMO surface changes (`nvkms/hw-flip.c:275-318`, `357-368`).
- `nvkms_kthread_q` is one SCHED_OTHER kthread for all NVKMS deferred work;
  `irq/115-nvidia` runs at SCHED_FIFO 50 (read from `ps` on this machine).

### 2.10 Flip timestamps

```mermaid
flowchart TD
    EV["drm_crtc_send_vblank_event"] --> Q{"nvidia_drm vblank<br/>module option"}
    Q -- "N (running)" --> N0["drm_vblank_init never called<br/>(kernel has crtc_state->no_vblank)<br/>nvidia-drm/drv.c:1002-1013"]
    N0 --> NT["timestamp = ktime_get() at dispatch,<br/>sequence 0<br/>drm_vblank.c:1155-1161"]
    Q -- "Y" --> YT["RG semaphore hardware time at blank start,<br/>plus blank lines x line time<br/>= first active line<br/>nvkms/rm.c:5355-5407, nvkms/modeset.c:3049-3148"]
    NT --> KW["KWin pageFlipHandler uses it as<br/>lastFlip and presentation time<br/>drm_gpu.cpp:587-624"]
    YT --> KW
```

With `vblank=N`, which is the driver default and what this machine runs, the
flip time KWin sees is `ktime_get()` when the event is dispatched. That time
feeds KWin's next target, client presentation feedback, and this series'
learned commit allowance. The `drm_vblank.c` lines are from the kernel v7.2
source; the 7.3 source is not on this machine. With `vblank=Y`, NVIDIA stamps
the event with a GPU timer value moved to the first active line, the DRM
convention; events before the first vblank interrupt carry a
millisecond-resolution time instead (`nvidia-drm/modeset.c:658-702`,
`nvidia-drm/crtc.c:2670-2694`, `3282-3303`).

Measured on 2026-11-23 with `tools/analyze_flip_timing.py` (perf tracepoints
`irq:irq_handler_entry` for the NVIDIA interrupt and
`drm:drm_vblank_event_delivered`, recorded on CLOCK_MONOTONIC, the clock of
the flip timestamp; data in
`data/nvidia-620.73.04/flip-timing-vblank-off-lockscreen.txt`). Lock screen,
idle machine, 40 flips per CRTC in 20 s. KWin receives the timestamp
truncated to microseconds.

| | DP-2, 3840x2160 240.02 | DP-3, 1920x1080 59.99 |
| --- | --- | --- |
| Last interrupt to timestamp | min 5.7, median 9.2, max 21.5 us | min 5.4, median 7.9, max 10.3 us |
| Timestamp phase spread in the frame | 30.9 us | 18.5 us |
| KWin interval (1e12 / refresh mHz) | 4166388 ns (240016 mHz) | 16669722 ns (59989 mHz) |
| Measured frame | 4166416.8 ns (+7 ppm) | 16699492.3 ns (+1786 ppm) |
| Blank (vtotal - vdisplay) | 269 lines, 461.4 us | 44 lines, 653.7 us |

Every event was delivered by `nvidia-modeset/kthread_q`, each one 5 to 22 us
after an NVIDIA interrupt, consistent with the window channel's completion
notifier (`nvkms/evo.c:4956-4972`). The interrupt line also fires about
1250 times a second for other reasons, so the capture shows the timing, not
which interrupt it was. The dispatch delay is small at idle. Its size
with a game running and two outputs contending for `nvkms_lock` is not
measured.

```mermaid
flowchart LR
    BS["blank start<br/>(latch, assumed)"] -->|"interrupt latency<br/>not measured"| IRQ["flip-done interrupt<br/>irq 115"]
    IRQ -->|"5.4 to 21.5 us<br/>measured"| N["vblank=N stamp<br/>ktime_get()"]
    BS -->|"blank: 461.4 us DP-2<br/>653.7 us DP-3"| Y["first active line<br/>= vblank=Y stamp"]
```

Where the flip-done interrupt sits in the frame is not proven. A non-tearing
flip latches in the blank, and the stamps sit at one fixed phase, so the
likely reading is that the `vblank=N` stamp marks the blank start, one blank
length before the first active line. If so:

- KWin's stock commit allowance is the blank time plus 1 ms
  (`drm_commit_thread.cpp:395-405`, `drm_connector.cpp:83-86`), which
  assumes stamps at the first active line. On `vblank=N` stock KWin then
  commits one blank length earlier than it needs to: 461.4 us on DP-2,
  653.7 us on DP-3.
- `0005` (`DrmSafetyMargin`) starts at that allowance and lowers it while no
  commit misses (`drm_safety_margin.cpp:27-62`), so it can learn the extra
  blank away.
- Clients get a presentation time one blank length before the first pixel.

The `vblank=Y` capture settles it: its stamps would be one blank length
later than these if the reading is right.

### 2.11 Cursor in the driver

- A cursor move is a PIO write plus an update with no release, each write
  spinning up to 100 ms for FIFO space (`nvkms/cursor3.c:34-77`). The cursor
  image goes on the core channel with the flip (`nvkms/hw-flip.c:2453-2459`).
- With VRR active, a cursor move without a main-layer flip shows at the next
  flip or when a 33 ms unstall timer fires (`nvkms/cursor.c:262-276`,
  `nvkms/vrr.c:936-959`).
- A cursor-only commit with an unchanged cursor image makes nvidia-drm send
  its event at once, stamped now (`nvidia-drm/modeset.c:867-905`). A cursor
  image change, a CRTC colour change or an infoframe change pulls in every
  plane, so the commit becomes a hardware-timed flip (`568-584`, `641-647`).
- The cursor position is written by PIO while the flip is programmed, so the
  main layer's fence semaphore does not hold it back
  (`nvkms/hw-flip.c:2455-2459`).

### 2.12 Colour changes on the timing path

- A new LUT blob builds a new LUT surface on every check, TEST_ONLY included.
  620.73.04 reuses freed surfaces of the same size
  (`nvidia-drm/crtc.c:425-578`); a pool miss costs allocate, map and create
  surface calls.
- A CRTC colour change rebuilds every plane's ILUT and the OLUT
  (`nvidia-drm/crtc.c:1540-1564`, `2808`).
- No CPU wait and no extra frame: ILUT and TMO are window methods, OLUT is a
  core method, all latched with the same update
  (`nvkms/evo3.c:4347-4492`, `5080-5170`).
- 610.43.03 waited on a LUT notifier for colour changes
  (NVIDIA 610.43.03 `kernel-open/nvidia-drm/nvidia-drm-modeset.c:759`, `908`);
  620.73.04 has no `checkLutNotifier`.

### 2.13 Waits and bounds in the driver

| Wait | Location | Bound |
| --- | --- | --- |
| Blocking commit flip wait (KWin uses NONBLOCK) | `nvidia-drm/modeset.c:932-935` | 3 s |
| Core notifier busy wait (usage bounds, VRR toggle) | `nvkms/dma.c:33`, `219-227` | 3 s |
| Pushbuffer room | `nvkms/dma.c:101-162` | 5 s |
| Cursor PIO space | `nvkms/cursor3.c:44` | 100 ms |
| VRR cursor unstall | `nvkms/vrr.c:942` | 33 ms |
| VRR max frame time | `nvkms/vrr.c:658` | 1e6 / min refresh us |
| Display semaphore acquire | `nvkms/evo3.c:3578-3683` | none in source |
| Post-flip usage bounds lower | `nvkms/hw-flip.c:3107` | 10 s timer |

### 2.14 Real refresh period

The mode's refresh rate sets both KWin's vblank interval
(`renderloop.cpp:395`, `457-460`) and the commit thread's
(`drm_commit_thread.cpp:397-400`, `485-490`). Both place the next vblank at
the last flip plus whole intervals. The interval is 1e12 divided by the
refresh rate in whole mHz. On DP-3 the real frame is 29.8 us longer than
that interval (+1786 ppm, measured from the flip times in 2.10). Each idle
frame without a flip moves KWin's guess 29.8 us early:

- The first frame after an idle gap is planned that much early, and waits
  that much longer for the latch: 1.78 ms after 1 s idle on DP-3, 6.9 us on
  DP-2.
- `0005` (`DrmSafetyMargin`) scores a flip against its target with a tolerance
  of 1/8 of the interval (`drm_commit_thread.cpp:460-477`). The drift can land
  in the "one frame late" band without any commit being late:

```mermaid
flowchart TD
    G["idle gap of k frames on DP-3<br/>drift d = k x 29.8 us"] --> A{"d"}
    A -- "d <= 2.08 ms<br/>k <= 69, up to 1.15 s" --> H["scored as a hit"]
    A -- "2.08 ms < d < 14.59 ms" --> I["ignored"]
    A -- "14.59 ms <= d <= real frame - lead<br/>k from 490, from 8.18 s" --> M["scored as a miss,<br/>though the commit was on time"]
    A -- "d > real frame - lead" --> E["lands one vblank earlier,<br/>scored as a hit"]
    M --> F["provenUnsafeLead rises to the lead;<br/>the allowance cannot go below it<br/>until the mode changes<br/>drm_safety_margin.cpp:27-62"]
```

The miss band runs from 8.18 s of idle up to 8.43 s at the stock lead
(1652.5 us) and up to 9.35 s as the learned lead shrinks. Not observed in a
capture yet; this is read from the code and the measured period. On DP-2 the
same band needs more than six minutes of idle. The mode asks DP-3 for
140250 kHz and the measured frame matches 140000 kHz, so the GPU likely
programs a rounder pixel clock than the mode; not confirmed.

### 2.15 Direct-scanout delta commits & 8 kHz input fast paths (revisions 43–44)

Revisions 43 (`0010`) and 44 (`0011`) target the remaining per-frame DRM ioctl
overhead and per-event RT main-thread input cost:

```mermaid
flowchart TD
    subgraph Input["8 kHz Input Path (0011)"]
        E["evdev packets"] --> D["LibInput RT thread: single dispatch() + reusable vector"]
        D --> W["eventfd write - 0 Qt QMetaCallEvent allocs"]
        W --> C["Main thread O(1) vector swap + device-checked coalesce"]
        C --> ID["IdleDetector: steady_clock stamp only, lazy timerEvent"]
        C --> PL{"Pointer locked?"}
        PL -- "yes" --> WL["Wayland send via resourceMap().equal_range()"]
        PL -- "no" --> CU["presentAsync: cached in-bounds cursor skips TEST_ONLY"]
        CU --> WL
    end
    subgraph Present["Direct-Scanout Present Path (0008, 0010, 0011)"]
        BAT["Client buffer commit"] --> IMM["ImmediateDispatchScope (0010): no compositeTimer hop"]
        IMM --> TP["testPresent cache (0008 + 0011 cursor sync): 0 TEST_ONLY"]
        TP --> DEL["Steady-state delta commit (0010): 1 object, 1 prop (FB_ID)"]
        DEL --> CT["DrmCommitThread ppoll() or opt-in NVIDIA IN_FENCE_FD"]
    end
```

- **Cursor `TEST_ONLY` elimination (`0011`):** On steady-state in-bounds hardware
  cursor moves (`DrmPlane::TypeIndex::Cursor`, matching validated pipeline +
  cursor framebuffer ID under `DirectScanoutFirst`), `DrmPipeline::presentAsync()`
  skips synchronous `CommitMode::Test` (avoiding main-thread `nvkms_lock`
  contention) and updates `m_validatedPresentState`'s cursor `targetRect` in
  place so the next primary `testPresent()` also hits cache. Off-screen
  clipping, cursor FB changes, modeset epochs, failed commits, or
  `DirectScanoutFirst=false` fail closed to full `CommitMode::Test`
  (verified by `DrmTest::testAsyncCursorMoveSkipsRedundantAtomicTest`).
- **FB-only delta commits (`0010`):** Steady-state direct-scanout flips emit a
  1-object, 1-property (`FB_ID`) atomic commit instead of re-serializing 30–50
  unchanged plane/CRTC properties (verified by
  `DrmTest::testSteadyStateDeltaCommit`).

## Part 3: Open items

Found while mapping; unless noted below, these remain open in revision 35.
Colour items are in 1.6.

1. Flip timestamps with `nvidia_drm vblank=N` come 5 to 22 us after an
   NVIDIA interrupt at idle (2.10), likely at the blank start rather than
   the first active line. Not measured: the delay under a game and two busy
   outputs, and the `vblank=Y` capture that places the interrupt in the frame.
2. Cursor-only commits get an immediate event stamped now. KWin takes it as
   the last presentation and the commit thread's last page flip
   (`drm_pipeline.cpp:547-552`, `renderloop.cpp:588-591`,
   `drm_commit_thread.cpp:427`), which moves the VSync grid off the real
   vblank. `0005` also trains on these commits and scores them as hits
   (cursor-demoted frames following async flips are excluded by `0008`).
3. A cursor move wakes a full composite as well as the cursor commit under
   VSync; with nothing else to update the frame re-adds the primary plane
   (`drm_pipeline.cpp:83-90`). Cost not measured.
4. Under VRR a cursor move can wait up to 33.3 ms in KWin and 33 ms in the
   driver for a frame to carry it.
5. Every NVKMS ioctl and both completion hops share `nvkms_lock`, so two
   outputs delay each other's flips.
6. The KWin commit thread's timed sleep before `target - safety` is not woken
   by a new commit (patch `0009` adds an `eventfd` wakeup when waiting on
   buffer fences in `ppoll()`), and every output's next commit still waits for
   the main thread to handle the previous flip (2.7).
7. LUT surface reuse may hand a surface back while the old flip still scans it
   out (`nvidia-drm/crtc.c:2403-2409`, `2636-2640`). Not verified; depends on
   whether the hardware reads LUTs every frame.
8. KWin and `0005` use the mode's refresh rate, but DP-3 runs 1786 ppm slower
   (2.14). The first frame after idle waits longer than planned, and an idle
   gap of about 8.2 to 9.4 s on DP-3 makes `0005` score an on-time commit as a
   miss, which pins its floor.
9. Not traced: RM interrupt paths and VRR trap methods (closed or firmware
   side), Qt's order between timerfd, DRM fd and Wayland fd in one loop pass,
   `fifo_v1.cpp`, `commit_timing_v1.cpp` and Xwayland.
