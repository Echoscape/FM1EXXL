# FM1EXXL

FM1 has a VCV Rack 2 emulator that is open source. Now FM-1 firmwares run inside the Force.

FM1EXXL is an instrument plugin for the Akai Force and the MPC standalones, both generations (32-bit ARMv7 and 64-bit
aarch64, MPC OS 3.x). It runs **four FM-1
firmwares at once** (machines A, B, C and D), each one the firmware's own program compiled from its author's open source
and running natively on the Force, not emulated. The Force's pads play the selected machine. Each machine has its own page
(A, B, C, D) with the FM-1's controls on the Q-Links, and the screens are drawn on the plugin page.

![FM1EXXL](docs/media/FM1EXXL_1.jpg)

| SCREENS | Machine page (C) |
|---|---|
| ![SCREENS](docs/media/page_screens_main.png) | ![Machine C](docs/media/page_c_main_screen.png) |
| **KEYS** | **MIXER** |
| ![KEYS](docs/media/page_a_keys.png) | ![MIXER](docs/media/page_mixer_main.png) |
| **LOADER** | **SCREENS, no firmwares loaded** |
| ![LOADER](docs/media/page_loader_main.png) | ![SCREENS empty](docs/media/page_screens_empty.png) |

Built from [EFM Rack](https://github.com/slimtome-svg/efm-rack) (FM-1 firmware player for VCV Rack 2, GPL-3.0-or-later),
which plays two firmwares at a time; FM1EXXL plays four.

**Status: 0.1.13, for both generations of MPC:** a 32-bit ARMv7 build (the Force and the Gen1 MPCs), a 64-bit aarch64 build
(MPC Live III, XL, One G2, Key 37 G2) and an SDK zip for MPC OS 3.10.1 and later.
- **0.1.13 tested on a Gen2 MPC (aarch64) with MPC OS 3.11 beta** (2026-12-07, by a tester): engines load, the four screens
  and the machine pages' screen stay up and draw correctly, MPC's 4-Q-Link panel pops up on top of the screens, and level
  and pan turn without clicks. On newer MPC OS the screens are painted into MPC's own picture (MPC there keeps clearing the
  overlay plane), so anything MPC draws over the page stays on top.
- **0.1.7 tested on an Akai Force with MPC OS 3.9.1** by the author (sound, the four screens, the machine pages, LOAD / SAVE,
  the loader's COVERS view, favourites and its Q-Link). The ARMv7 build of 0.1.8-0.1.13 hasn't been run on a Force yet;
  the last one tested there is 0.1.7 (0.1.9 released). See `docs/CHECKLIST.md`.

## What it does

- **4 machines, any firmware in each.** 190 firmwares come in the engines pack 0.2.1 (`docs/ENGINES.md`), with a cover for each, each with its
  author, licence and source. Load one into a machine the way you load a preset.
- **The Force's pads play the selected machine.** The plugin track's notes go to the machine you select (tap its
  tile under the screen on SCREENS, its name on MIXER, or its tile on its own page). A held note ends on the machine it started on. The Force's
  tempo and transport drive the firmwares' own sequencers (MIDI clock, start and stop) on all four.
- **One page per machine, its own parameters.** Pages A, B, C and D are alike: the machine's own firmware screen, big and
  always shown, the eight Q-Links in the FM-1's order (KNOB 1-4 with the firmware's own names, SELECT, MASTER, PRESET,
  ALGO), the 14 FM-1 buttons, HOLD (keeps a button or key pressed, for held presses and two-button combinations), the
  machine tile, LEVEL, LOAD / SAVE and KEYS. Every machine has its own parameters, so automation and MIDI learn stay on it.
- **KEYS.** The FM-1's keyboard for that machine: the touch row (OP1 OP2 OP3, OP4 OP5, OP6 PIT GLO, MONO POLY, the long bar)
  and the 16 keys as big pads. Firmwares that read the FM-1's keys respond (X0X does; FMini, Golana and others play from MIDI only).
- **MIXER.** One channel per machine: name (tap to select), PAN, level fader with a live meter, MUTE, SOLO, level readout.
- **The screens.** All four firmware screens (colour, about 20 pictures a second) are drawn over the SCREENS page; each
  machine's page shows its own screen big. Their place is yours to set (`fm1exxl/screens.txt`).
- **LOAD / SAVE from any page.** Browse any folder on the Force, a USB drive or an SD card. Load a firmware into A, B, C, D or
  all four; save and load one machine (`.fm1m`) or all four as a setup (`.fm1s`), with each firmware's own memory (its sounds
  and patterns) saved by firmware name. No limit on saves. **190 factory setups** built in (`docs/FACTORY_SETUPS.md`).
- **Projects keep everything**: firmwares, levels, pans, mutes, solos, Q-Links, and each firmware's own memory (kept in the plugin's
  `fm1exxl/user/projects/` folder, named by the project).

## Pages

The Force's own page change goes through them in this order:

1. **SCREENS**: the four screens, the four machine tiles (tap one to select it), LOAD / SAVE. Q-Links, page 1: the four
   levels and the four pans; page 2, **SEL ENGINE**: the selected machine's eight controls (KNOB 1-4, SELECT, MASTER,
   PRESET, ALGO), following the selection, for playing live.
2. **A**, 3. **B**, 4. **C**, 5. **D**: each machine's own page (its screen, Q-Links, 14 buttons, HOLD, machine tile, LEVEL, LOAD / SAVE, KEYS).
6. **MIXER**: the four channels. Q-Links: the four levels and the four pans.
7. **LOADER** (also opened by LOAD / SAVE over SCREENS or a machine page; it closes once something is loaded): the folder list, A / B / C / D / ALL,
   FIRMWARES / SETUPS, PLACES, UP, LOAD, SAVE, BACK, NEW FOLDER. **COVERS / LIST** shows the firmwares as covers (their
   own start-up screens, with name, version, author and licence) or as the list; **FAV** shows only the starred ones,
   **FAVOURITE** stars the highlighted one. Q-Link 1 scrolls the list (the LOADER page's only Q-Link); the data wheel
   scrolls it once the bar has been touched.

Full guide: [docs/USER_GUIDE.md](docs/USER_GUIDE.md).

## Install

**Which zips:**

| Device | Plugin | Firmwares |
|---|---|---|
| Force, Gen1 MPCs (32-bit) | `FM1EXXL-0.1.13-mpc-armv7.zip` | `FM1EXXL-engines-0.2.1-mpc-armv7.zip` |
| Gen2 MPCs: Live III, XL, One G2, Key 37 G2 (64-bit) | `FM1EXXL-0.1.13-mpc-aarch64.zip` | `FM1EXXL-engines-0.2.1-mpc-aarch64.zip` |
| Any MPC on MPC OS 3.10.1 and later, copied by hand | `FM1EXXL-0.1.13-mpc-sdk.zip` (both builds in one folder) | the pack for your MPC's generation |

1. **The plugin**: the armv7 or aarch64 zip from the release. Unzip, copy the folder to the device and run its `install.sh`
   as root (the zip's `INSTALL.md` has the steps; it asks nothing about your network, use your device's own address). On MPC
   OS 3.10.1 and later the SDK zip's folder can instead be copied as it is into a `VST2 Plugins` (Synths) folder, no script.
2. **The firmwares and their covers:** they go in **one folder holding two folders, `engines` and `covers`**, side by side:

   ```
   FM1EXXL/
     engines/   <- the .fm1x files (190 firmwares)
     covers/    <- a .png and a .txt per firmware (picture, name, version, author, licence)
   ```

   The pack unzips exactly like that: unzip it to the top of a USB drive, SD card or SSD that stays in the device, or to the
   internal drive (`/nvme` on a Live III / XL, `/storage` on a One G2 / Key 37 G2). FM1EXXL finds `FM1EXXL/engines` there by
   itself, and the covers in the `covers` folder next to it. Keep the two folders together: `covers` inside `engines`, or
   pictures without their `.txt`, still load but lose the name / version / author / licence. You can also copy both folders
   into the plugin's own `fm1exxl/` folder instead. The engines are programs for one CPU: take the pack for your device's
   generation (armv7 for the Force and Gen1, aarch64 for Gen2).

   Drives that don't allow programs to run from them (`noexec`, the default for USB, SD and SSD drives on the Gen2 MPCs and
   newer MPC OS) are fine from 0.1.8 on: FM1EXXL copies the engine to a place that can run it. If an engine still won't load,
   `fm1exxl/load.log` in the plugin's folder says why.

## Adding your own firmwares

Found an open-source FM-1 firmware that isn't in the pack? Convert its host build (`.rfm1`, the format EFM Rack runs) into an
engine file with `tools/make_engines.py` (for the Force / Gen1, and with `ENGINE_ARCH=aarch64` for Gen2), then copy the
`.fm1x` into the `FM1EXXL/engines/` folder next to the others. The loader lists it with the rest. Step by step, including
what can't be converted (`.fwsc` FM-1 flash files, closed-source and MIDI-only firmwares): [docs/ADD_FIRMWARES.md](docs/ADD_FIRMWARES.md).

**Or skip the conversion**: copy the `.rfm1` file itself (from [RemoteFM1FW's releases](https://github.com/Quixotic7/RemoteFM1FW/releases/latest),
or any `.rfm1` EFM Rack or remotefm1.com plays) into `FM1EXXL/engines/`. The loader lists it with "(RFM1)" after its name,
and FM1EXXL runs it under the [wasm3](https://github.com/wasm3/wasm3) WebAssembly interpreter. That costs several times the
CPU of the same firmware as a `.fm1x` (on a computer, wasm3 takes 5 to 25 % of one core per firmware), so on the MPC keep
it to one or two such machines, and prefer the `.fm1x` when there is one: when a setup or project names a firmware, an `.fm1x`
of that name is used before an `.rfm1`. Untested on an MPC.

## Not included

- **Closed source**: Baud Girl FM-1+VA (and any firmware whose source isn't public) can't be built to run natively, so it is
  not in FM1EXXL.
- **Not built yet**: 59 of EFM Rack's firmware packages have no native host build in EFM Rack (it runs them by emulating the
  FM-1's chip, too slow for the Force). They are listed in `CHANGELOG.md`. Each needs its own source adapted.

## Build

`./build.sh` (the ARMv7 plugin), `ARCH=aarch64 ./build.sh` (the Gen2 plugin), `./build.sh engines` (also the engine files;
`ENGINE_ARCH=aarch64 python3 tools/make_engines.py ...` for the Gen2 ones), then `python3 tools/package.py 0.1.13` (the armv7,
aarch64 and sdk zips, made with the catalog's packaging tools in `third_party/mpc-release-tools`).
Placement lives in one file, `art/layout.json`; edit it with the panel editor (`panel_editor/FM1EXXL-panel-editor.html`, or
`FM1EXXL-machine-page-editor.html` for the machine page: A is edited, B-D are copied from it), and
see `docs/overlay/` for every control's id. How the engines are made: `engines_src/SOURCE.md`.

## Licence and credits

FM1EXXL is **GPL-3.0-or-later** (`LICENSE`). It includes or builds on:

- **The FM-1 firmwares**: each keeps its own licence (pack 0.2.1: 144 GPL, 37 MPL-2.0, 8 MIT, 1 mixed) and belongs to its author:
  `docs/ENGINES.md`, full texts in the engines pack's `LICENSES/`.
- **EFM Rack** by slimtome-svg (GPL-3.0-or-later): the firmwares' host builds and patches, and how a host drives them.
- **Pseudo X/Y pad for akai mpc community plugins, by L'Cronx (https://github.com/sunskiefer/Pseudo-X-Y-pad)**: the overlay
  code that draws the screens (MIT with credit, `third_party/Pseudo-X-Y-pad-LICENSE.txt`).
- **mpc-vst-plugins** by sd88me (MIT): the VST2 wrapper and skin tools (`third_party/mpc-vst-plugins/`).
- **open-mpc/mpc-vst-plugins** packaging tools (MIT): `release.py`, `sdk_zip.py`, `catalog_check.py` (`third_party/mpc-release-tools/`).
- **wasm3** by Volodymyr Shymanskyy and Steven Massey (MIT): runs `.rfm1` files directly (`third_party/wasm3/`, its `source/`
  at commit 28ecb9af, unchanged, with its `LICENSE`).
- **w2c2** by Bastian Mueller (MIT): turns each firmware into C for the Force (`third_party/w2c2-LICENSE.txt`).
- **Titillium Web** (SIL Open Font License 1.1, `third_party/TitilliumWeb-OFL.txt`).

By L'Cronx, Croydon, UK. Tips: [ko-fi.com/lcronx](https://ko-fi.com/lcronx)
