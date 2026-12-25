# Changelog

## 0.8.13

Use with WhateverXe Graphics 0.4.5.

This release is for the Huawei MateBook E 2022.

### Changed

- The touch panel now provides the multi finger gestures of a native trackpad: with two or more fingers on the panel the system offers the same gestures as for the precision touchpad, and the pointer does not move while the gesture runs. The single finger behaviour is unchanged, and the scroll of two fingers through the mouse wheel of 0.8.12 is still available with `-wex-drc-panel-no-mt2`.

## 0.8.12

Use with WhateverXe Graphics 0.4.5.

This release is for the Huawei MateBook E 2022.

### Fixed

- Fix the 0.8.11 release taking away the pointer of the magnet keyboard and the precision touchpad. The keyboard, the touchpad and the touch panel share one composite device, and the absolute mouse replacement of the touch panel was applied to every interface of the device. The replacement is now limited to the descriptor that declares the touch panel, so the keyboard and the touchpad work again.

## 0.8.11

Use with WhateverXe Graphics 0.4.5.

This release is for the Huawei MateBook E 2022.

### Changed

- The built-in touch panel now behaves like a tablet touch screen: the pointer moves to the finger, a single finger taps and drags, and two fingers scroll vertically and horizontally. The relative pointer behaviour of 0.8.10 is still available with `-wex-drc-panel-relative`.

## 0.8.10

Use with WhateverXe Graphics 0.4.5.

This release is for the Huawei MateBook E 2022.

### Fixed

- Fix the 0.8.9 release failing to load on some systems, which left the display, keyboard, mouse and touchpad inactive. The touch panel uses the relative pointer behaviour of 0.8.8 again.
- Fix the touch panel of the magnet input suite causing system-wide input lag even when the screen was not touched. The global HID hooks now reject unrelated reports by length and report id and identify the panel and the touchpad by cached device identity, without a property lookup on every frame.

### Changed

- Add `-wex-no-panel` to disable the touch panel translation.

## 0.8.9

Use with WhateverXe Graphics 0.4.5.

This release is for the Huawei MateBook E 2022.

### Fixed

- Fix the touch panel of the magnet input suite causing system-wide input lag even when the screen was not touched. The global HID hooks now reject unrelated reports by length and report id and identify the panel and the touchpad by cached device identity, without a property lookup on every frame.
- Fix the touch panel of the magnet input suite behaving like a trackpad. The pointer now moves to the position under the finger, and a tap clicks at that position.

### Changed

- Add `-wex-no-panel` to disable the touch panel translation and `-wex-drc-panel-relative` to restore the relative pointer behaviour of 0.8.8.

## 0.8.8

Use with WhateverXe Graphics 0.4.5.

This release is the WhateverXe 0.8.7 baseline with the touch panel of the
magnet input suite repaired further. It is intended for the Huawei MateBook
E 2022.

### Fixed

- Fix the touch panel of the magnet input suite not driving the pointer. The synthesised mouse report declared its axes as absolute, and a pointer is driven by displacement, so the system accepted the frames without producing any movement. The axes are relative now, and the movement of the finger is converted into the displacement of the pointer.
- Fix the touch panel of the magnet input suite clicking on every frame of a contact instead of once. The button is pressed when a contact starts and released when it ends, which turns a tap into a click and a movement into a drag.
- Fix the report descriptor of the touch panel of the magnet input suite being published unchanged as the ReportDescriptor property of the device, so a consumer that reads the property saw the original descriptor without the mouse collection.
- Fix the touch panel of the magnet input suite not scrolling with two fingers after a single finger contact, because the accumulated scroll was not reset when the contacts lifted.

## 0.8.7

Use with WhateverXe Graphics 0.4.5.

This release is the WhateverXe 0.8.6 baseline with the complete DRC-WXX
patch set applied. It is intended for the Huawei MateBook E 2022.

### Fixed

- Fix the touch panel of the magnet input suite not driving the pointer. The synthesised mouse report used the report id of the vendor collection of the panel, so the system read the frame as a vendor report and dropped it for the length mismatch. The mouse collection now uses a report id that the panel does not use.
- Fix the touch panel of the magnet input suite not driving the pointer, because the device kept its Digitizer, Touch Screen usage and the system has no driver for a touch screen. The absolute mouse collection is now the primary collection of the device, the digitizer and the vendor collection are kept.
- Fix the report descriptor of the touch panel of the magnet input suite, whose padding of the synthesised mouse report was declared outside of any collection.
- Fix the report descriptor of the magnet input suite being left unrepaired, because the vendor and product identifiers are not published yet while the report descriptor is parsed.
- Fix the reports of the magnet keyboard being rewritten as touch panel reports, by limiting the translation to the device whose descriptor was repaired.

## 0.8.6

Use with WhateverXe Graphics 0.4.5.

This release is the WhateverXe 0.8.6 baseline with the complete DRC-WXX
patch set applied. It is intended for the Huawei MateBook E 2022.

### Added

- Support the dual-link Command-Mode MIPI DSI OLED panel of the Huawei MateBook E 2022, including the display power sequence that keeps the pipe alive across a display sleep.
- Support the Type-C DP-Alt HBR3 link of the Huawei MateBook E 2022, which unlocks 2560x1440 at 120 Hz on a two lane dock.
- Support the magnetically attached keyboard, precision touchpad and touch panel of the Huawei MateBook E 2022. The panel descriptor is extended with an absolute mouse collection, the panel reports are translated into absolute mouse reports, and the touchpad is bridged to VoodooInput as a native Magic Trackpad, so the system settings provide the multi finger gestures.
- Add the `-wex-drc-dsi` boot argument to enable the DRC display and input support, and the `-wex-no-ec` boot argument to disable the embedded controller power wall control.

### Fixed

- Fix a timeout when re-establishing the internal eDP link after display sleep.
- Fix incorrect color-depth signaling when macOS reuses an existing eDP or DisplayPort link.
- Fix an unnecessary delay during DisplayPort link training on displays that advertise extended receiver capabilities.
- Fix a hardware video processing stall that could occur if interrupt retry setup failed at startup.
- Fix the deadlock of the display buffer allocation, which could leave the panel white on the Huawei MateBook E 2022.

## 0.8.5

Update WhateverXe to 0.8.5 and keep WhateverXe Graphics at 0.4.5.

### Fixed

- Fix an issue in WhateverXe 0.8.4 that prevented Safari from loading a library required for hardware video decoding with WhateverXe Graphics 0.4.5.
- Fix a startup issue on some laptops where the internal display stayed black or graphics acceleration was unavailable after the firmware handed over the display.

## 0.8.4

Update WhateverXe and [WhateverXe Graphics](https://github.com/b00t0x/WhateverXe-Graphics/releases) together.

### Fixed

- Fix an issue on some laptops where the internal display worked but Metal and hardware video acceleration were unavailable.
- Fix a framebuffer allocation failure that could leave the display blank at startup when the image ends partway through a memory page, as on some 2880×1800 panels.
- Fix display startup on supported Alder Lake and Raptor Lake systems where an unused USB-C display port could block the boot display.
- Fix an eDP handoff failure where the panel could keep display stream compression enabled when switching to an uncompressed link.
- Prevent a kernel panic when the driver cannot identify a video engine interrupt in time.

## 0.8.3

### Added

- Add experimental VESA AUX brightness control for internal eDP on Alder Lake and Raptor Lake. Hardware validation on internal panels is pending.

### Fixed

- Improve experimental internal eDP support on Alder Lake and Raptor Lake at startup and after display sleep.
- Fix a GPU recovery failure that could stall a normal restart after a graphics hang.

## 0.8.2

Update WhateverXe and [WhateverXe Graphics](https://github.com/b00t0x/WhateverXe-Graphics/releases) together.

### Fixed

- Fix a regression introduced in 0.8.1 that could leave displays black after macOS starts.

### Added in 0.8.1

- Add experimental 10-bit framebuffer support for the supported MIPI DSI panels.

### Fixes from 0.8.1

- Preserve firmware display output when only one of the two graphics components is installed.
- Correct missing or duplicate display wake notifications after system sleep.
- Fix graphics memory mapping at buffer boundaries.

## 0.8.0

Use the latest [WhateverXe Graphics](https://github.com/b00t0x/WhateverXe-Graphics/releases) package with this update.

### Added

- Add Raptor Lake-U graphics support.
- Add experimental system sleep/wake support, tested on MIPI DSI laptop configurations with Big Sur and Tahoe and model-specific ACPI settings.
- Add an optional 60 Hz mode for matching MIPI DSI panels in MiniBook X N100 and U300.

### Fixed

- Fix a regression introduced in 0.7.0 that disabled graphics acceleration on some supported Tiger Lake configurations.
- Fix restart and shutdown with the supported MIPI DSI panels, and accelerated startup with USB-C displays already connected.
- Fix rotated MIPI DSI display-mode selection and improve display restoration after sleep.
- Improve compatibility with supported macOS updates when kernel or system-driver code placement changes.

## 0.7.0

Use the latest [WhateverXe Graphics](https://github.com/b00t0x/WhateverXe-Graphics/releases) package with this update.

### Added

- Add USB-C DisplayPort Alt Mode output on Alder Lake-class GPUs, including multi-display startup and reconnection.
- Add experimental MIPI DSI display support with graphics acceleration, brightness control, display off/on, rotation, HiDPI and external-display coexistence. Tested on GPD MicroPC 2 and CHUWI MiniBook X N100 only; do not expect it to work on other devices. System sleep/wake remains unsupported.

### Fixed

- Fix graphics initialization and acceleration on additional supported Tiger Lake and Alder/Raptor Lake GPU variants, including single-channel configurations.
- Fix graphics initialization on compatible Sequoia and Tahoe updates without requiring an exact OS build match.
- Fix display freezes during cursor resizing and improve multi-display startup and display off/on with MIPI DSI panels.
- Fix system power-off hangs with a USB-C display connected on Alder Lake-class GPUs.

## 0.6.1

Use the latest [WhateverXe Graphics](https://github.com/b00t0x/WhateverXe-Graphics/releases) package.

### Added

- Add experimental internal display (eDP) and brightness support for Alder Lake-N / Twin Lake and Alder Lake-H/P/U / Raptor Lake-H/P/U GPUs. Not yet tested on hardware.

### Fixed

- Fix DEBUG boot freezes and restart loops caused by excessive kernel stack usage.

## 0.6.0

Use the latest [WhateverXe Graphics](https://github.com/b00t0x/WhateverXe-Graphics/releases) package.

### Added

- Add Alder Lake-H/P/U and Raptor Lake-H/P/U GPU support with automatic resource detection and VBT-selected fixed HDMI routes.
- Add experimental fixed TC DisplayPort output with matching AUX wiring; Alder Lake-H has been tested through a DP-to-HDMI adapter.
- Support startup with multiple fixed TC displays, including supported firmware-scaled boot displays.

### Fixed

- Improve display clock ownership, output shutdown and reuse across the shared external-display paths.
- Stop display teardown and reuse when required shutdown steps fail.
- [WhateverXe Graphics 0.3.0](https://github.com/b00t0x/WhateverXe-Graphics/releases) fixes shader compilation failures on Sonoma–Tahoe by expanding supported AIR inputs.

Alder Lake-H hardware checks cover Big Sur–Tahoe. Other newly accepted mobile configurations remain untested. Internal panels and Type-C-managed output on the newly supported mobile GPUs still need implementation; existing DisplayPort reconnection and Sequoia App Store video hangs remain unresolved. See the [README](https://github.com/b00t0x/WhateverXe#tested-features-and-known-issues) for coverage and limits.

## 0.5.0

The newly added GPUs require [WhateverXe Graphics 0.2.0](https://github.com/b00t0x/WhateverXe-Graphics/releases). Its rendering fixes also benefit previously supported GPUs; updating both components is recommended.

### Added

- Add Alder Lake-S graphics acceleration and HDMI/DisplayPort output, including compatible USB-C wiring and up to three displays.
- Accept Tiger Lake-H45, Alder Lake-HX and Raptor Lake-S/HX using shared support. These configurations still need hardware testing.
- Use firmware information to configure more display layouts automatically.

### Fixed

- Avoid some startup panics caused by display hardware not being ready.
- Restore Safari graphics-driver access regardless of where macOS installs Safari updates.
- [WhateverXe Graphics 0.2.0](https://github.com/b00t0x/WhateverXe-Graphics/releases) fixes observed Chrome drawing failures and rendering errors on smaller integrated GPUs.

DisplayPort/USB-C reconnection can still freeze the computer. See the [README](https://github.com/b00t0x/WhateverXe#tested-features-and-known-issues) for tested configurations and other known issues.

## 0.4.0

Add experimental Tiger Lake laptop display support and automatic Display 13 tiling selection.

- Read connector routing from structurally valid firmware VBT tables even when their checksum is stale, while retaining bounds and connector checks.
- Add Tiger Lake internal eDP output with EDID-derived color depth, firmware-derived panel setup and brightness control with SSDT-PNLF.
- Add firmware-selected Tiger Lake USB-C DisplayPort Alt Mode output, including PHY, AUX and lane assignment handling.
- Keep eDP scrambler settings synchronized with the panel during link training to restore normal output after display sleep.
- Remove the `-wex-nopanel` boot argument: it is no longer needed because internal displays are detected automatically on laptops and mini PCs.
- Select Y-tiled scanout automatically on the supported Display 13 backend, removing the OpenCore `AAPL,GfxYTile` requirement.

Laptop display and brightness checks cover Big Sur through Tahoe. HDMI and both tested USB-C ports passed reconnection checks on Tahoe; Tiger Lake and Alder Lake-N mini PCs passed Big Sur/Tahoe regression checks. Automatic Display 13 Y tiling was verified on Alder Lake-N with Big Sur and Tahoe.

This update does not require updating or reinstalling the WhateverXe Graphics package. Fixed DisplayPort reconnection remains a known issue, and system sleep is not validated; see the [README](https://github.com/b00t0x/WhateverXe#tested-features-and-known-issues) for coverage and limitations.

## 0.3.0

Xe-LP graphics compatibility for the configurations described in the [README](https://github.com/b00t0x/WhateverXe#compatibility).

- One WEX binary supports Big Sur through Tahoe on the implemented Tiger Lake and Alder Lake-N / Twin Lake backends.
- Graphics installation uses the signed [WhateverXe Graphics pkg](https://github.com/b00t0x/WhateverXe-Graphics/releases), with no Xe System-volume patch or OCLP dependency.
- Includes cross-version OS/driver ABI adaptations, OpenCL compatibility and late semaphore mapping invalidation fixes.
- Supports signed Data graphics bundles with Mod AMFIPass, without `amfi=0x80` or `ipc_control_port_options=0`.
- Preserve debug information in the bundled dSYM before stripping the kext.
- Tiger Lake and Alder Lake-N have completed the six-OS functional checks described in the README. Known issues and hardware coverage limits still apply.

## 0.2.3

Fix DisplayPort startup and hotplug issues.

- Fix a kernel panic when booting with only DisplayPort connected.
- Fix DisplayPort detection when first connected after an HDMI-only boot.

The text-rendering fix is provided separately by the Xe root patch in [OpenCore Legacy Patcher 3.0.0-rc.3+m.2](https://github.com/b00t0x/OpenCore-Legacy-Patcher/releases/tag/3.0.0-rc.3%2Bm.2).

## 0.2.2

Xe-LP graphics compatibility for the configurations described in the [README](https://github.com/b00t0x/WhateverXe#compatibility).
