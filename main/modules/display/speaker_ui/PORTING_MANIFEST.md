# Exact SDL UI source import manifest

## Baseline

- Source repository: `~/ntt_ws/esp_project/sdl_ui_simulator`
- Source commit: `5a4bb94089ce47a66e4ecd01546adc724d1589a7`
- Baseline report: `docs/ui_porting_baseline/README.md`
- Import date: `2026-09-18`
- Destination root: `main/modules/display/speaker_ui/`

## Integrity policy

Every imported UI source, header, generated component, font, icon, and animation declaration is copied byte-for-byte. No include, formatting, symbol, layout, style, behavior, or API change was made during Phase 1.

`SOURCE_PATHS.txt` contains the 74 imported paths relative to both the source
repository and this module. For Phase 1 through Phase 4,
`SOURCE_FILES.sha256` recorded their source-baseline SHA-256 values.

For release v1.0.0, 72 vendor/import files remain byte-identical. The two
integration surfaces, `src/speaker_ui.c` and `src/speaker_ui.h`, intentionally
carry the hardware/service bindings accepted during later phases. Their entries
now record the frozen v1.0.0 release hashes; layout and imported vendor assets
remain unchanged.

Verify the imported tree from this directory with:

```sh
sha256sum -c SOURCE_FILES.sha256
```

## Path mapping

The mapping is intentionally one-to-one:

```text
sdl_ui_simulator/src/...                    → speaker_ui/src/...
sdl_ui_simulator/vendor/esp_speaker_ui/... → speaker_ui/vendor/esp_speaker_ui/...
```

This preserves the source directory structure and minimizes future integration-only changes.

## Imported scope

- `src/speaker_ui.c` and `src/speaker_ui.h`.
- Desktop compatibility headers used by the reference UI.
- Complete `src/flip_clock/` implementation.
- Launcher icons compiled by the reference target.
- Settings icons and fonts compiled by the reference target.
- Generated Quick Settings component and assets.
- Generated AI Profile screen and assets.
- Animation declaration headers transitively included by the speaker asset header.

## Intentionally not imported into the shared UI module

| Source path | Reason |
|---|---|
| `src/main.c` | SDL executable and self-test runner harness. Its assertions and CLI contract were ported in Phase 3 to the Brookesia host runner without placing SDL ownership in the shared UI module. |
| `src/boot_splash.c` | Boot overlay is outside the agreed shell scope and is not used by screenshots or self-tests. |
| `src/boot_splash.h` | Header belonging to the excluded boot overlay. |

These exclusions are recorded, not substitutions. Their hashes remain available in the Phase 0 baseline.

## Phase 1 result

- Imported files: 74
- Source/hash mismatches: 0
- UI source modifications: 0
- Existing SquareLine Settings removed: no
- Build integration performed: no
- Host behavior changed: no

## Phase 2 integration result

- The module is compiled by `host_sim/CMakeLists.txt` without editing imported files.
- The host entrypoint calls `speaker_ui_create()` and passes the Brookesia LVGL
  pointer input to `speaker_ui_set_input()`.
- SDL ownership remains in Brookesia HAL Linux; LVGL's built-in SDL driver remains
  disabled.
- `sha256sum -c SOURCE_FILES.sha256`: 74/74 passed after integration.
- Launcher, Quick Settings, Settings, AI Profile, and Clock were opened through
  their original gestures/click paths in the host simulator.

## Phase 3 self-test result

- All 11 original `--self-test-*` CLI options are available in the Brookesia host
  executable.
- Test coordinates, gesture thresholds, operation order, assertions, pass/fail
  messages, and assertion exit codes match the source runner.
- Input travels through `Display::inject_touch()` and the normal Brookesia
  Display/HAL Linux/LVGL input path.
- CTest result: 11/11 passed.
- Imported UI source changes: none.

## Phase 4 visual parity result

- All 17 reference screens were captured from the Brookesia RGB565 buffer output
  at 360×360 using the same 30 × 10 ms UI pump interval as the source runner.
- All 16 non-time screens have zero differing pixels at a 5% per-channel fuzz
  threshold.
- All four regions outside Clock's live/animated digit rectangle have zero
  differing pixels at the same threshold.
- Whole-frame differences are limited to RGB565 conversion/renderer rounding and
  the live Clock value/flip-animation phase; no geometry or state mismatch was
  found.
- Imported file integrity remains 74/74 after Phase 4.
- Detailed evidence: `docs/development/ui-porting/phase4.md`.

## Post-Phase 4 host brightness simulation

- A host-only adapter observes the existing Quick Settings brightness level and
  Settings > Display slider without editing this imported module.
- Values are sent to Brookesia Display service's `SetBacklightBrightness` API.
- The Linux HAL renders the result through its SDL backlight overlay.
- Quick Settings uses the original firmware mapping: 40%, 70%, and 100%.
- The Display slider passes its existing 0–100 value directly.
- Auto adjust is intentionally not simulated because no ambient-light input is
  present.
- Imported UI source changes: none.

## Release v1.0.0 integrity baseline

- Vendor/import files unchanged from the original source: 72/72.
- Integration surfaces frozen at the accepted release state: 2/2.
- Total release integrity manifest: 74/74.

## Release v1.1.0 integrity baseline

- Vendor/import files remain unchanged from the original source: 72/72.
- `src/speaker_ui.c` is frozen again after the accepted WLAN state and launcher
  app-order changes; `src/speaker_ui.h` remains unchanged from v1.0.0.
- The hardware-only boot splash is tracked by Git but remains outside the
  original 74-file import manifest.
- Total release integrity manifest: 74/74.

## Music integration integrity baseline

- Vendor/import files remain unchanged in this integration.
- Refresh the two integration-surface hashes, `src/speaker_ui.c` and
  `src/speaker_ui.h`, for the accepted Music screen, launcher entry and navigation.
- The existing 74-file integrity check remains enabled. Music app sources/assets
  are tracked separately by Git, like the previously added 2048 app.

## Radio integration integrity baseline

- Vendor/import files remain unchanged in this integration.
- Refresh the two integration-surface hashes, `src/speaker_ui.c` and
  `src/speaker_ui.h`, for the Radio screen, launcher entry and navigation.
- The existing 74-file integrity check remains enabled. Radio app sources/assets
  are tracked separately by Git, like the 2048 and Music apps.

## Clock wallpaper integration integrity baseline

- Vendor/import files remain unchanged in this integration, including
  `src/flip_clock/`.
- Refresh the `src/speaker_ui.c` hash for the wallpaper image behind the Clock
  column, the sideways swipe that changes it and the frame timer of an
  animated wallpaper; `src/speaker_ui.h` is unchanged.
- The existing 74-file integrity check remains enabled.
