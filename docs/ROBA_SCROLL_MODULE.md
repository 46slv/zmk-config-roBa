# roBa Unified Scroll Module

## Purpose

`zmk,input-processor-roba-scroll` combines automatic X/Y selection, retained
initial movement, active output scaling, velocity tracking, and inertial coast
in one input processor. It replaces the previous serial combination of
`zmk-scroll-snap`, `zmk-input-processor-scroll-inertia`, and
`zip_scroll_scaler` on layer 11.

The reusable implementation is maintained at
<https://github.com/46slv/zmk-input-processor-roba-scroll>. This config pins
commit `f09661cda6a197553005802df1ef74a006507bf9` in `config/west.yml`
(ABI v1 runtime configuration API with 26 fields and NVS persistence).

## Processing Contract

```text
PMW3610 raw X/Y
  -> zip_xy_to_scroll_mapper
  -> roba_scroll
       retained physical-vector axis selection
       direction inversion
       active scaling with per-axis remainder
       direction-aware active remainder
       distance-neutral low-speed eager quantization
       velocity EMA and flick arming
       direct-HID decaying coast
```

The PMW3610 `scroll-layers` property must remain absent. The listener must
receive magnitude-preserving raw motion.

## Attribution

The inertia state machine and fixed-point math were derived from the MIT
licensed `mjmjm0101/zmk-input-processor-scroll-inertia` module, pinned at
commit `f7dadef` during the roBa experiments. Axis-selection behavior was
informed by the MIT licensed `kot149/zmk-scroll-snap` module at `v1`
(`dd21a0f`). The integrated retention and single-scale behavior are local roBa
changes. Source files retain the MIT SPDX identifier.

## Current roBa Trial Preset

```dts
roba_scroll: roba_scroll {
    compatible = "zmk,input-processor-roba-scroll";
    #input-processor-cells = <0>;

    axis-mode = <0>;
    snap-x-ratio = <5 8>;
    snap-y-ratio = <1 1>;
    snap-vertical-sector-deg = <120>;
    snap-angle-offset-deg = <30>;
    snap-events = <2>;
    snap-immediate = <200>;
    snap-lock-ms = <175>;
    snap-lock-events = <8>;
    snap-idle-ms = <175>;
    snap-switch = <1>;
    invert-y;

    axis = <0>;
    layer = <11>;
    scale = <4>;
    scale-div = <60>;
    active-low-speed-threshold = <20>;
    active-low-speed-boost = <0>;
    active-low-speed-eager = <500>;
    tick = <8>;
    gain = <500>;
    blend = <500>;
    start = <12>;
    move = <20>;
    min-events = <4>;
    decel-samples = <3>;
    decay-fast = <988>;
    decay-slow = <988>;
    decay-tail = <988>;
    friction = <260>;
    stop = <3>;
};
```

These are the Magic Trackpad measured-fit plan B defaults: slow decay
(`988`) with stronger friction (`260`) and `decel-samples = 3`. They can be
overridden in RAM at runtime over USB Raw HID without rebuilding firmware.

`scale` and `scale-div` control both active and coast output. Do not add a
downstream scroll scaler.

Below raw magnitude `20`, `active-low-speed-eager=500` advances quantization by
half a whole output unit. The early unit is retained as negative remainder and
repaid by later same-direction input, so continuous distance stays at `4/60`.
`active-low-speed-boost=0` disables Lab 21's 25 percent gain. Physical reversal
clears the old remainder on that axis instead of spending weak reverse input
to cancel it. Velocity tracking, flick arming, medium/high active input, and
coast remain unchanged.

Lab 23 enables angular snap sectors. Each vertical direction receives 120
degrees and each horizontal direction receives the remaining 60 degrees. The
vertical center is rotated 30 degrees toward physical negative X (left) before
`invert-y` is applied. This changes initial axis classification only; selected
HID axes, direction, active scale, and coast behavior are unchanged.

## Parameter Reference

| Group | Properties | Units / practical range |
| --- | --- | --- |
| Axis choice | `axis-mode` | `0` snap, `1` explicit free 2D |
| Legacy direction ratio | `snap-x-ratio`, `snap-y-ratio` | Used when angular sector width is `0` |
| Angular snap | `snap-vertical-sector-deg`, `snap-angle-offset-deg` | Per-direction vertical width and signed physical center rotation; roBa `120`, `30` |
| Initial decision | `snap-events`, `snap-immediate` | Events and raw movement; roBa `2`, `200` |
| Lock | `snap-lock-ms`, `snap-lock-events`, `snap-idle-ms`, `snap-switch` | Time/events/movement; roBa `175`, `8`, `175`, `1` |
| Direction | `invert-x`, `invert-y` | Boolean, after physical-angle selection and before velocity tracking |
| Velocity EMA | `gain`, `blend` | Permille; sum should be `1000` |
| Flick arm | `start`, `move`, `min-events` | Raw velocity/movement/events; roBa `12`, `20`, `4` |
| Release | `release`, `gesture-timeout`, `handoff-ms` | Milliseconds; defaults `24`, `100`, `100` |
| Deceleration | `decel-samples`, `decel-ratio`, `peak-decay` | Events/permille; defaults `3`, `850`, `990` |
| Coast curve | `fast`, `slow`, `decay-fast/slow/tail` | Velocity boundaries and permille/tick |
| Coast cutoff | `friction`, `stop`, `limit`, `span`, `tick` | Loss, velocity, ms; roBa `14`, `3`, `600`, `6000`, `8` |
| Shared output | `scale`, `scale-div` | One active/coast ratio; accepted `4/60` |
| Low-speed active | `active-low-speed-threshold`, `active-low-speed-boost`, `active-low-speed-eager` | Raw delta and permille; trial `20`, `0`, `500` |
| Safety | `layer`, `suppress-limit` | Layer index and absorbed-event cap |
| Optional | `swap-mod`, `unlock-mod`, `exact-magnitude` | Modifier masks and exact-math boolean |

Axis selection thresholds and inertia arming thresholds are separate concepts.
Changing snap sensitivity must not silently change flick arming.

## State Model

Axis selection has `NONE`, `X`, and `Y` states. In snap mode, the processor
retains signed X/Y deltas until it can choose an axis, then flushes all retained
movement on the chosen HID wheel code. Cross-axis movement is retained while
the time/event lock is active and is flushed if a continuous axis switch is
accepted. Idle timeout starts a clean gesture.

Inertia uses `IDLE`, `TRACKING`, and `COASTING`. A selected-axis change cancels
old coast and velocity before the retained new-axis delta is tracked. Layer-off
and endpoint-change events reset axis lock, active remainders, timers, velocity,
and coast together.

Set `axis-mode = <1>` for explicit free two-axis input. It bypasses snap while
keeping active scaling and two-axis inertia.

## Runtime Tuning (USB Raw HID)

`roBa_R` builds the processor with `ROBA_SCROLL_RUNTIME` and exposes a third
HID interface dedicated to tuning:

- `HID_0`: ZMK keyboard/mouse (unchanged);
- `HID_1`: read-only `RoBaStatus` transport `0xFF60/0x01` (unchanged);
- `HID_2`: tuning transport `0xFF60/0x61`, no Report ID, 32-byte Input and
  32-byte Output reports (`CONFIG_ROBA_TUNE_HID=y` with
  `CONFIG_USB_HID_DEVICE_COUNT=3`).

The self-contained MIT implementation lives in `src/roba_tune_protocol.h`,
`src/roba_tune_hid.c` and `tools/roba_tune.py`. Frames are fixed 32 bytes:
request `[ver=1, seq, cmd, payload[29]]`, response
`[ver=1, seq, status, payload[29]]`, little-endian with zero padding.
Commands are `GET_STATUS`, `GET_FIELD`, `SET_FIELDS` (1..5 atomic pairs),
`SAVE`, `REVERT` and `RESET`. `SET_FIELDS` updates RAM only; `SAVE` is the
only command that writes NVS. EP0 `SET_REPORT` callbacks only queue the
32-byte request; a system-workqueue handler applies it and sends the response
from a static DMA-safe TX buffer, so it is serialized with scroll processing.

`tools/roba_tune.py` is a zero-dependency Windows Python CLI (stdlib plus
`ctypes` SetupAPI/HID/kernel32). It matches only VID `0x1D50`, PID `0x615E`,
Usage Page `0xFF60`, Usage `0x61`, and accepts 33-byte Windows writes with a
leading `0x00` Report ID byte.

```powershell
python tools/roba_tune.py status
python tools/roba_tune.py preset trackpad-b          # 0.1 s RAM trial
python tools/roba_tune.py preset trackpad-b --save   # also write NVS
python tools/roba_tune.py set decay-fast=990 friction=320
python tools/roba_tune.py export-dts
```

Built-in presets: `trackpad-b`, `trackpad-c`, `trackpad-e`, `inertia-985`,
`no-coast`. `set` and `preset` automatically split updates into batches of at
most five fields. `export-dts` prints all 26 current values in paste-ready
`roBa.dtsi` property form.

## Host Tests

From a checkout of the standalone module:

```sh
make -C tests clean test
make -C tests clean
```

The suite covers the inherited fixed-point inertia math and the new retained
axis-selection rules. The verified result is `162/162` inertia/scale checks
plus all axis-lock checks passing.

## Hardware Test Matrix

| Case | Expected result |
| --- | --- |
| Very slow short motion | Initial chosen-axis distance appears; it is delayed, not lost |
| Small flick | Active output and a short same-axis coast |
| Medium/fast flick | No axis jump or large release speed step |
| Horizontal/vertical | Correct axis and accepted Lab 16b direction |
| Diagonal | Stable dominant-axis choice |
| Continuous axis change | Old coast cancels; retained new-axis input appears |
| Reverse direction | Old fractional movement is cleared; weak reverse input starts immediately |
| Layer 11 release | All state and pending output reset immediately |
| USB/BLE endpoint change | No old pending movement or coast on the new endpoint |

## Rollback

Set `snap-vertical-sector-deg = <0>` to restore legacy dominant-axis selection.
Set only `snap-angle-offset-deg = <0>` to keep the 120/60 sectors centered on
the sensor axes. Pin the module back to `0c7a8fe` and remove both properties to
restore Lab 22 exactly.
