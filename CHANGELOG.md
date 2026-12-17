# Changelog

## 0.1.14 (unreleased): .rfm1 files load directly. Not yet tested on a device

- A firmware's `.rfm1` file (its WebAssembly host build, as RemoteFM1FW releases it) can go into `FM1EXXL/engines/` as it
  is: the loader lists it with "(RFM1)" and runs it under the wasm3 interpreter (MIT, `third_party/wasm3/`), behind the same
  engine table as an `.fm1x` (`src/rfm1_wasm.c`). Slower than a native engine (several times the CPU), so for firmwares
  without an `.fm1x`. A setup or project that names a firmware still takes its `.fm1x` first, then its `.rfm1`.
- Which optional exports a firmware has (labels, rack sync) is now kept per firmware, since an `.rfm1` says it per file.
- Checked on a computer: Felucca 1.8.4, ChoralRoot 0.46 and Chipbox 1.5.5 boot, draw their screens and give their flash
  for saving; ChoralRoot and Chipbox sound from a key. Felucca only sounds while the key's held bit is set: `Fw::key()` sets
  the tap bit (layout entry 3) only, which ChoralRoot and Chipbox take but Felucca does not. Not changed here. Both packages
  build.

## 0.1.13 (2026-12-07): MPC 3: tapping a screen no longer hides it; no clicks from level and pan. Tested on a Gen2 MPC (aarch64) with MPC OS 3.11 beta, 2026-12-07

- The 4 screens on the SCREENS page were also buttons (tap a screen to select its machine). On an MPC 3 the tap drew the
  button's highlight into the screen's hole, so 0.1.12 left that screen out. The screens are no longer buttons: a machine is
  selected with the name tile under its screen, as before. Checked offline: no control of the plugin's page sits over a
  screen hole in any view.
- A-D level, pan, mute and solo now glide across each 128-sample block instead of jumping once per block: turning a level or
  pan Q-Link clicked on every step.

(2026-12-07): MPC 3 screens, Q-Link panel fix. Not yet tested on a device

- 0.1.11 showed the screens on an MPC 3 (MPC OS 3.11 beta), but they went black while a Q-Link was turned: MPC slides its
  4-Q-Link panel in from the left into the same picture the screens are painted into, over the page's top-left marker, and
  the plugin took that as the page being gone. The page now counts as still there while either corner marker shows (the
  bottom-right one alone keeps the page already known); both gone means MPC is on another page, and the screens stop at once.
- MPC's Q-Link panel (and anything else MPC draws over the page) now stays on top of the screens: the page art gives the
  screens' holes a near-black key colour (6, 14, 4) that no grey MPC draws comes near, and the plugin paints only pixels that
  show that colour or what it painted there itself the last time. The screens show around the panel and come back whole
  when it slides away.
- LOADER tab: Q-Link 1 stays the list's scroll while it is being turned (and 2 s after), even when a panel covers the tab's
  top-right marker, so it never turns into A LEVEL in the middle of a scroll.
- Checked offline with fake MPC 3 pictures (800x1280 turned; the real page art of SCREENS, A-D, MIXER and COVERS): panel from
  the left and from the right, MPC redrawing only the panel or the whole page, another MPC page, meters without build-up.

## 0.1.11 (2026-12-07): MPC 3 screens, second try. Not yet tested on a device

- 0.1.10 on an MPC 3 (MPC OS 3.11 beta) caught all of MPC's pictures but could not write into them: their shared-buffer
  export is read-only there ("Permission denied"), so the screens stayed black. 0.1.11 opens MPC's pictures for writing
  through MPC's own display connection instead (the way the plugin's own buffer is made, which works there), with the
  shared buffer as the fallback.
- Switches to painting into MPC's picture after 3 take-backs of the plane instead of 12 (about half a second of flicker
  at the start instead of 3 s).
- Fix: an unused slot of the picture cache closed file 0 of MPC's process when the mode started.

## 0.1.10 (2026-12-07): test build for the MPC 3 / newer MPC OS screen flicker. Not yet tested on a device

- **Firmware screens flickering on the MPC 3 / newer MPC OS** (0.1.9): there MPC clears the spare overlay plane on its
  updates, so screens on a plane flicker however fast they are put back. When the plane keeps being cleared, FM1EXXL now
  paints the screens into MPC's own picture instead, the way open-mpc's draw-handler addin does on the MPC Sample: MPC's
  calls that put a new picture on the display are caught inside MPC, the screens go into that picture just before it is
  shown, and changes are painted into the picture on the display. Nothing is taken from MPC, so nothing should flicker.
- Where MPC leaves the plane alone (the Force with MPC OS 3.9.1) nothing changes: the plane is used as before.

## 0.1.9 (2026-12-06): Gen2 / newer MPC OS fixes. Not yet tested on a device

- **Firmware screens that only flashed up when A / B / C / D was touched** (reported on a Live III with MPC OS 3.11 beta):
  newer MPC OS can take the overlay plane back or put it under its own picture; the plugin now checks every 10 ms and puts
  its screens straight back on top.
- Everything in 0.1.8 below (engines from `noexec` drives).

## 0.1.8 (2026-12-06): engines load from noexec drives (Gen2, newer MPC OS). Not released

- **Engines that showed in the list but would not load** (Gen2 MPCs and newer MPC OS: USB, SD and SSD drives are mounted
  `noexec`, so no program may run from them): the engine is now copied to a place that can run it, tried in order: the
  plugin's own folder (`fm1exxl/cache`), `/tmp`, then an in-memory file. 0.1.7 tried only `/tmp`.
- An engine from the other generation's pack (armv7 on a Gen2 MPC, aarch64 on the Force) is named as such instead of failing
  silently; every load failure is written to `fm1exxl/load.log` with the reason.
- Docs: the engines and their covers go in one `FM1EXXL` folder holding two folders, `engines` and `covers` (README, user
  guide, engines pack README).

## 0.1.7 (2026-12-06): LOADER Q-Link, FAV, covers. Tested on the Akai Force (MPC OS 3.9.1)

- **LOADER page Q-Links:** the Q-Link pages are listed in tab order with SCREENS' second Q-Link page (SEL ENGINE) last, so
  the LOADER page gets its own Q-Link 1 on the list (it was getting the first page's). Page order unchanged.
- **FAV and FAVOURITE switch off** with a tap on the lit button; with FAV on, folders and BACK still show.
- The `covers` folder no longer shows in the list. Covers replaced on the drive are read again without a restart.

## 0.1.6 (2026-12-06): COVERS in the loader, favourites. Tested on the Akai Force (MPC OS 3.9.1)

- **LIST and COVERS show the same entry:** switching between them keeps the highlighted firmware highlighted in both.
- **Info beside the cover:** the name (now shown, just above FAVOURITE), version, author and licence. The notes are also
  found when the covers sit inside the engines folder or only in the plugin's own `covers/`.
- **Cover colours** fixed (engines pack 0.2.1, `covers/`): the captures had their colour bytes swapped.
- **COVERS view** in the loader (on every page it opens on): the highlighted firmware's cover big, the ones before and
  after it above and below, smaller, darker and tilted away; the data wheel and the scroll bar slide the flow (right =
  down). Beside it: name, version, author, licence and the position. **COVERS / LIST** at the top switches between covers
  and the list, and is remembered.
- **Covers** are each firmware's own start-up or title screen, captured from the firmware (engines pack 0.2.1, `covers/`).
  Your own picture for an engine: `<engine name>.png` or `.jpg` next to its `.fm1x`. Folders, setups and engines without a
  picture get a card with their name.
- **Favourites:** FAVOURITE stars the highlighted firmware or file; **FAV** shows only the starred ones. Starred files
  show `*` in the list. Both are kept between sessions (`user/favourites.txt`, `user/loader_view.txt`).
- The folder path at the top is shorter (the last two folders) to make room for COVERS / FAV.

## 0.1.5 (2026-12-05): the loader scroll, and builds for every MPC

- **Data wheel:** turned right goes down the list, turned left goes up (0.1.4 ran the other way). It also works from the top
  row: the end of the parameter's range no longer stops the first click there.
- **Scroll bar:** follows the finger over the whole list (the top of the bar is the first entry, the bottom the last; in 0.1.4
  a list of 190 used only the top part of the bar). The plugin no longer pushes the bar back while you drag it, and the list
  only redraws when the row under the finger changes, so dragging is smooth.
- **For the new MPC OS and the next generation of MPC:** a 64-bit aarch64 build for the Gen2 MPCs (MPC Live III, XL, One G2,
  Key 37 G2) beside the 32-bit ARMv7 one (`FM1EXXL-0.1.5-mpc-armv7.zip`, `FM1EXXL-0.1.5-mpc-aarch64.zip`), and
  `FM1EXXL-0.1.5-mpc-sdk.zip` for MPC OS 3.10.1 and later: one plugin folder with both builds in it, copied by hand. The
  engines pack comes for both too: `FM1EXXL-engines-0.2.0-mpc-armv7.zip` (Force, Gen1) and `FM1EXXL-engines-0.2.0-mpc-aarch64.zip`
  (Gen2), the same 190 firmwares. Tested on an Akai Force with MPC OS 3.9.1; the Gen2 builds are compiled, not yet run on a device.
- The loader also looks for the `FM1EXXL` engines folder on the Gen2 internal drives (`/nvme`, `/storage`).

## 0.1.4 (2026-12-05), not yet tested on a Force

- **SCREENS has a second Q-Link page, SEL ENGINE**: the eight Q-Links play the selected machine's own controls (KNOB 1-4,
  SELECT, MASTER, PRESET, ALGO) and follow when you select another machine. The strip on top shows their names and values; the
  Q-Link screens show the name with the machine's letter (A CUTOFF ...). The first page stays levels and pans. Turn one there and the machine page moves with it.
- **UNLOAD** on each machine page (the gap above OCT +): unloads that machine's firmware (EMPTY).
- The loader **remembers the folder** you were last in, also after the Force is switched off.
- The loader list scrolls the right way round with the data wheel and with the bar (0.1.3 ran upside down).
- Engines pack 0.2.0: 190 engines (41 of 0.1.0's 42, the FM-KICK rack copy dropped as a repeat, plus 149 more from the FM-1 community's open-source firmwares, only
  ones that make their own sound, no repeats), all in one folder `FM1EXXL/engines/`, so one list scrolls with the wheel.
- Parameter order changed from 0.1.3 (UNLOAD sits in each machine's block): automation recorded with 0.1.3 test builds may
  land on other controls; record it again.

## 0.1.3 (2026-12-05), not yet tested on a Force

- **New machine page (A, B, C, D), your layout** (from the machine page editor): the machine's own firmware screen, big
  (518 x 488) and always shown on its page; the 14 FM-1 buttons, HOLD, the machine tile, LEVEL, LOAD / SAVE and KEYS to
  its right; the eight Q-Links in a slimmer strip on top. The SCREEN tile is gone (the screen has its own place now).
- The screen disappears completely as soon as you leave the page (or open KEYS or LOAD / SAVE): the overlay checks 30 times
  a second while it is shown.
- **HOLD**: tap HOLD, then a button or key: it stays pressed (a held press, or held while you tap another: SEL + REC,
  HOME + a key ...). Tap it or HOLD again to let go. On the machine page and on KEYS.
- Button taps last 100 ms and key taps 120 ms, so every firmware sees them.
- Long firmware names are cut to fit the machine tile, with the version underneath (the "PADS PLAY IT" text is gone: the
  lit tile shows which machine the pads play); LOAD / SAVE is written on two lines in its tile.
- Machine page editor (`panel_editor/FM1EXXL-machine-page-editor.html`): size several at once to the same size, Same size,
  Space across / Space down (even gaps or an exact gap), Delete.

## 0.1.2 (2026-12-05), from the 0.1.1 test on the Force

- **MUTE and SOLO stay on.** A tap on a tile reaches the plugin as two quick writes (on, then straight back off), so in 0.1.1
  they only flashed. The plugin now keeps their state itself: a tap turns them on, the next tap off; automation still works.
- **The loader no longer stays on every page.** LOAD / SAVE opens the loader only over the page it was pressed on (SCREENS,
  A, B, C or D), and it closes by itself once something is loaded (or with BACK).

## 0.1.1 (2026-12-05), tested on a Force: LOAD / SAVE, the pages and the pads work; MUTE / SOLO didn't stay on, the loader stayed open

From the 0.1.0 test on the Force (sound and all four screens worked):
- **LOAD / SAVE now opens the loader** (0.1.0: nothing happened). LOAD / SAVE, KEYS, SCREEN are taps that switch the view.
- **The data wheel scrolls the loader list**: the list is one row per wheel click, and the loader's buttons no longer take
  the wheel's focus away from it.
- **The Force's pads play the selected machine.** The MIDI page and the per-machine MIDI channels are gone (the Force sends a
  plugin track's notes on one channel, so all notes reached the same machine). A held note ends on the machine it began on.
- **One page per machine (A, B, C, D), each with its own parameters**, so automation and MIDI learn stay on that machine:
  the FM-1's eight controls on the Q-Links in the FM-1's order (KNOB 1-4, SELECT, MASTER, PRESET, ALGO), the 14 buttons laid
  out as on the FM-1, a machine tile (tap: the pads play it), LEVEL, KEYS, LOAD / SAVE, SCREEN.
- **KEYS view**: the FM-1's touch row (OP1 OP2 OP3 | OP4 OP5 | OP6 PIT GLO | MONO POLY | bar) and 16 keys as big pads.
- **MIXER page**: per machine name (select), PAN, level fader, live meter (drawn by the screens overlay, so it is never
  recorded as automation), MUTE, SOLO, level readout.
- SCREENS: the Q-Links are the four levels and pans; the lit machine tile is the one the pads play.
- Pages: SCREENS, A, B, C, D, MIXER, LOADER.
- Projects, setups and machine files also keep pan, mute and solo (0.1.0 files still load).
- Engines pack unchanged (0.1.0). All 42 firmwares make their own sound; none is MIDI-only, so none was removed.

## 0.1.0 (2026-12-05), first build, tested on a Force: sound and screens work

- Four FM-1 firmwares at once (machines A-D), each running natively on the Force from an engine file (`.fm1x`).
- 42 engines (the engines pack): every FM-1 firmware that EFM Rack has as a native host build, translated for ARMv7.
- Pages SCREENS, PARAMETERS, MIDI, LOADER (VARIANT look, purple accent); LOAD / SAVE from every page.
- Q-Links 1-7 = the firmware's seven knobs (names live from the firmware), 8 = level; MIDI channel per machine (1-16);
  the Force's tempo and transport as MIDI clock, start, stop.
- The four firmware screens drawn over the SCREENS page (and the selected one over PARAMETERS with SCREEN on).
- Loader for any folder on the Force, USB drives and SD cards; machine files, setups, 190 factory setups; no save limit.
- Projects keep each firmware's own memory (sounds, patterns).
- Panel editor (`panel_editor/`), one placement file (`art/layout.json`), numbered overlays (`docs/overlay/`).

### Not included in 0.1.0

Closed source (cannot be built natively): Baud Girl FM-1+VA 102.

Open source, but EFM Rack has no native host build of them (it runs them by emulating the FM-1's chip), so there is no
engine yet; each needs its source adapted to run outside the FM-1 hardware:
April OS Beta 1.1, Felucca 1.8.3, JIANT FM V10.8.42, Jangada 1.0.1, Nebula 0.5, OberVave 3.5.4, Prism 0.5, Protector 0.3.5,
Skiff 2.7.1, Wave Eight 0.6, adrift 0.4.0, aisling 1.7, arctic 2.2.0, artihive 2.0.7, atek303 1.4, bgirl-fm1 0.0.2,
bigorna 2026.11.26, blop 1.1.0, bubba-machine 0.10.0-beta, chipbox 1.7.0, choppah 1.6, chord 0.3, clatter-pocket 1.0.0,
coqui 1.1.2, cord 1.0.3, cs1 2026.10.22, dark1 1.0.7, demake 0.4.25, echofield 0.2.15, fm1-amy 0.1.0, fm106, frodhes 0.9.16,
fumi 1.1.1, grainpiano 1.4, hera 1.1, hyp1 1.5.70, jamtrack 0.2.3, kawa 0.9, kitten 2.8, kwasub 1.2.8b, loafbreaker 0.9.104,
maku 1.0, manifold 1.0.7, mini-grain, mini-ju08 1.00, monk 0.10, noizdemons 666, opn1 2.0.1, orbit 1.0.1B, penumbra 1.14,
satie1 0.1.3-beta, shineon 3.5.2, sloopDX 4.0.2, smileyface 1.3.0, tonitor 2026.11.10, tribe 0.3-beta, tuna 1.2, zp12 3.0.
