# Input in three layers: physical → rules → logical — plan

**Status (2026-12-06): phases 0–4 built, host-checked, NOT hw-tested.** Q1 = (b), owner
2026-12-06. What was built and how it differs from the plan below: `docs/notes/ui.md`,
"Input layers". In short:
- L3 is `InputLogic` (held-entry table, 24 entries). Its outputs are still `m_VKMap`
  (`Keyboard::setVKState`) and `gamepad2_bits`: no separate `joyState`; the Kempston /
  Fuller loops and JoyTest read `VK_JOY_*` / `VK_DPAD_*` state as before. The event ring
  is notification only (`Keyboard::postEvent`).
- L1 has no `PhysEvent` struct: the sources call `InputPhys::key(usage, down)` and
  `InputPhys::pad(dev, ctl, down)` (`padEx` for the NESPAD's extras).
- `joyTwin`, `joyMap`, the dropped-release replay, `kbdExtraMapping`, `map_key`, `JPAD`,
  `back2joy2`, `pressed_key`, `handleScancode` are gone; `padSlot` / `joyPadSlot` /
  `joyZxKey` stay (Setup mode and the profile use them).
- Q1 grew into "Keyboard joystick" (game mode + overlays, owner 2026-12-06): the keyboard is
  a pad only in game mode, then only a pad; `docs/notes/ui.md`.
- Phase 0 step 1 (the core-number assert) was not built: every source is called from
  `repeat_me_for_input` on core0 (read, not measured).

Owner's request (2026-12-06): *"First, the physical events of keyboards and joysticks.
Then a layer that applies the rules (joystick profiles, WASD, cursor keys and so on).
Then the last layer: the logical keyboard and joystick events, which is what they became
once the rules ran. Only those go to the emulated machine."* Also: get this logic **out
of `main.cpp` into its own files**.

## Why: what is wrong today (facts on main)

1. **There is no logical layer.** Every rule writes straight into `fabgl::Keyboard::m_VKMap`.
   That is one bit per VK, and the ZX matrix (`ESPectrum::processKeyboard`) and the menus
   (`isVKDown`) read the same bits. So:
   - **One bit, two owners.** "8 from the pad's Down" (`joyMap` → `vkSetState(VK_8)`) and
     "8 from the real 8 key" share a bit, and either release clears both.
   - **Two update times.** A real key's bit is set by `injectVirtualKey` (when the event
     is QUEUED). A pad control's ZX key is set by `joyMap` inside `getNextVirtualKey` (when
     it is DEQUEUED). Anything that drops events (`emptyVirtualKeyQueue`, a full ring) is
     asymmetric. Patched 2026-12-06.
2. **Press and release are decided separately.** Each rule re-reads its option
   (`CursorAsJoy`, `wasd`, `TABasfire1`, `secondJoy`, `joydef`, `joystick`) on the release
   too. Changing an option mid-press loses the release. Patched for the keyboard twins by
   `joyTwin`, not for the pads. `joyMap` still reads `joydef` / `joyLive()` at release
   time, so editing the map while a pad button is held (Setup mode learn) can strand
   a key.
3. **Pads share VKs.** Every pad decoder pushes the same `VK_DPAD_*` and `VK_MENU_*`
   codes. Two pads (or a pad + cursor-as-joy + numpad) holding Down: the first release
   clears Down for all. `PadPrev` per caller keeps edges per pad, but the state behind
   them is shared.
4. **No conflict resolution.** With Keyboard mapping Down = 8 and cursor-as-joy on, the
   Down arrow puts CS+6 (the arrow) *and* 8 (its pad twin) into the matrix at once: three
   keys, which `KEY-SCAN` rejects, so Down is dead in 128 BASIC. Nothing in the code can
   say "this ZX key comes from that rule, and that rule loses".
5. **Rules are copied by every source.** The MENU+DPAD twin pair and the `secondJoy != 1`
   gate are written out in `pad_apply`, `joy_hid.cpp` and about 8 decoders in `hid_app.cpp`
   (`process_hid_gamepad`, `_ds4_`, `_ds5_`, `_f710_`, `_gp_*`), plus xinput and NESPAD.
   Cursor-as-joy and the numpad are written out twice in `main.cpp`: `handleScancode`
   (PS/2 set 1) and `kbdExtraMapping` (HID).
6. **Dead code in `main.cpp`.** `set(KBDUSB ON)` is unconditional (CMakeLists.txt:27). PS/2
   goes through `ps2kbd_mrmltr` → `process_kbd_report`, the same path as USB. The legacy
   `src/drivers/ps2` (its `ps2poll` is the only caller of `handleScancode`) is only in
   the `ELSE()` branch. So `handleScancode`, about 250 lines with its own copy of every
   rule, never runs.
7. **The host bench copies `main.cpp` by string slicing.** `host/CMakeLists.txt` extracts
   `isInReport` … `Ps2Kbd_Mrmltr ps2kbd(` and needs `host_kbd_prelude.h` to re-declare
   `JPAD`, `back2joy2` and `input_bits_t`. A real source file ends that.

Threading, which the design relies on (**verify in phase 0**): every source runs on core0
in the main loop. That covers `tuh_task` (USB keyboards, pads, xinput), `ps2kbd.tick()`
(PS/2 via HID reports), the NESPAD ticks and the BT callbacks, all reached from
`repeat_me_for_input()`. The consumers (`processKeyboard`, the nm:: UI) also run on core0.
If that holds, the layers need no locks.

## The three layers

```
 L1 physical        L2 rules                         L3 logical
 ───────────        ────────                         ──────────
 keyboard HID  ─┐   per held physical control:       ZX keys (bitmap, derived)
 (USB, PS/2,    ├─► what it produced on PRESS  ───►  joystick ports 1/2 (action bits)
  BT)           │   (≤ N logical outputs); the       UI events (queue: VK + MENU_*)
 pads 1..n     ─┘   release takes back exactly       hotkeys (VK edges)
 (USB, BT,          those, whatever the options
  xinput, NES)      say by then
```

### L1: physical events (`src/app/input/InputPhys.{h,cpp}`)

`struct PhysEvent { uint8_t dev; uint8_t kind; uint16_t code; bool down; };`
- `dev` is the physical device slot: keyboard (all keyboards merge into one, as now), pad
  0..3 (a USB/BT/xinput/NES pad gets a slot when it mounts; NESPAD 1/2 are fixed slots).
- `kind` is KEY (`code` = HID usage, modifiers as usages 0xE0..0xE7) or PAD (`code` =
  a pad control: Up Down Left Right A B C X Y Z L2 R2 Start Select, the `joydef` slot
  order).
- The decoders only report edges: `process_kbd_report` (already a diff of two reports),
  `pad_apply` and the other pad decoders (already have `PadPrev`). They lose all VK
  knowledge: no `joyPushData`, no `secondJoy`, no MENU twins.
- **Not** in L1: the typematic. Auto-repeat is a logical-key thing (L3), see below.

### L2: rules (`src/app/input/InputRules.{h,cpp}`)

One entry point, `InputRules::feed(const PhysEvent&)`.

- **Press:** run the rules in a fixed order. Each rule appends logical outputs to the
  control's **held entry**: `{dev, kind, code, n, out[4]}`, where an output is
  `{target: ZXKEY | VK | JOY(port, action) | MENU, value}`. Then hand the outputs to L3
  as "+1".
- **Release:** find the held entry, hand its outputs to L3 as "−1", free it. **No option
  is read on release.** This is the general form of `joyTwin`, and it removes bug class 2
  for every source at once.
- **Typematic make codes** (a press of a control already held) are ignored. A release of
  a control not held (lost press) is ignored.
- **Size:** 16 held entries × 12 bytes ≈ 200 bytes of `.bss`. A 17th simultaneous press
  is dropped with a once-per-session log line. Measure RAM per the CLAUDE.md rule.
- **Rules,** in order (each is a small function, each one owner-visible option):
  1. **UI focus.** While the nm:: UI owns input (`OSD` open), pad controls and cursor
     keys produce MENU outputs only, and no ZX / joystick outputs. Releases still go
     through their held entry, so a press made in the game and released in the menu
     cleans up correctly (bug 1 of 2026-12-06 by construction).
  2. **Keyboard base map:** HID usage → VK (today's `map_key`, moved, unchanged), and the
     VK's MENU twin where it has one (arrows, Enter, Space outside text entry, Backspace,
     Home).
  3. **Cursor-as-joystick:** arrows, LCtrl/RCtrl/RWin → `JOY(port, action)`.
  4. **WASD (+K/L):** → `JOY(port, action)`.
  5. **Tab as fire, numpad joystick:** → `JOY(port, action)`, port from `secondJoy`
     (today's `JPAD`), fixed at press.
  6. **Pad profile:** pad control → its `joydef` slot target. That is a ZX/PC key
     (`joyKeyTarget`), a joystick action (aliasing A→Fire, Select → bit 6 …), or None.
     It also covers today's `joyMap` and `joyZxKey`: for Sinclair 1/2 / Cursor joysticks
     the action becomes a ZX digit **here**, not in the dequeue path.
  7. **Conflict rule (owner decision Q1):** when one press would yield both a ZX key from
     the keyboard rule and a ZX key from a joystick rule, decide who wins.
- **Joystick > Setup mode** (`joyLearnFeed` / `joySetupShow`) hooks into L2: it sees the
  `PhysEvent` itself (dev + control), not a VK it has to map back with `joyPadSlot`.

### L3: logical state (`src/app/input/InputLogic.{h,cpp}`)

- **ZX / PC keys:** a key is down iff some held entry has it as an output. The state is
  derived by recount: on each ±, rescan the ≤16 held entries for that one key. No
  refcount array (that would be ~300 bytes for every VK). The result is written into the
  existing bitmap that `isVKDown` reads, so the 158 `isVKDown` calls in
  `processKeyboard` and the machine key maps (`nextExtKeys`, `samKeys`, `quorumKeys`,
  `hobbitKeys`, `epKeys`, Profi, Elm, ZxEvoAvr) do **not** change in this plan.
- **Joysticks:** `joyState[2]` (port 1 / port 2), one bit per action (R L D U Fire Fire2
  Select Start + extras), derived the same way. The port writers in `processKeyboard`
  (Kempston #1F / Next `kempPortLive`, Fuller #7F, `nes_pad2_for_alf`, `gamepad2_bits`
  for pad 2) read `joyState`, and the `VK_JOY_*` / `VK_DPAD_*` pseudo-keys stop existing
  as key state. Kempston and Fuller no longer need `!joyKeyTarget(slot)`: a key-target
  control never produced a `JOY` output.
- **Events:** L3 still queues `VirtualKeyItem`s (VK and MENU twins, with the ASCII) for
  the UI and the hotkey path. The queue becomes a notification only. Dropping it
  (`emptyVirtualKeyQueue`) or overflowing it can no longer change any state, which
  removes bug class 1. `processKeyboard` keeps its event-gated recompute: L3 sets a
  "dirty" flag on any state change, and the matrix is rebuilt when it is set, not once
  per queued event.
- **Typematic:** `repeat_handler` repeats the newest logical VK that has a MENU twin or an
  ASCII. It reads L3 (`last_key_pressed` moves there), unchanged otherwise.

## Files

- **New:** `src/app/input/InputPhys.{h,cpp}`, `InputRules.{h,cpp}`, `InputLogic.{h,cpp}`,
  and `src/app/input/KbdHid.cpp` for `map_key`, `mod2key`, `process_kbd_report`, moved
  from `main.cpp`. The basenames are unique in the tree (checked 2026-12-06: no
  `Input*.c*` / `KbdHid*` anywhere). The linker rules match by basename, so keep them
  unique.
- **Out of `main.cpp`:** `handleScancode` (deleted, see fact 6), `map_key`,
  `kbdExtraMapping`, `process_kbd_report`, `mod2key`, `back2joy2` /
  `gamepad1_bits` / `gamepad2_bits` (become `joyState` users), the NESPAD ticks →
  `src/app/input/NesPadSrc.cpp` (they are an L1 source). About 700 lines leave `main.cpp`.
- **`hid_app.cpp` / `joy_hid.cpp` / `xinput`:** the decoders stay (they are drivers), and
  their tails become `InputPhys::pad(dev, control, down)` calls.
- **Host:** `host/CMakeLists.txt` stops slicing `main.cpp` and compiles
  `src/app/input/*.cpp` like the rest of `src/`. `host_kbd_prelude.h` goes.
- **Placement:** flash, as `process_kbd_report` is today (main loop only, never from an
  ISR or during a flash write). Nothing here is on the HDMI ISR path. Check that no `bl`
  from the RAM hot loop (`CPU::loop`, `EndFrame`) lands in these files.

## Order of work: each phase builds, runs on the host bench, and goes to DVp2w

**Phase 0: move only, no behaviour change.**
1. Confirm the threading assumption (every source on core0). Put a one-shot
   `get_core_num()` assert in `process_kbd_report`, `pad_apply` and the NESPAD tick on a
   test build.
2. Delete `handleScancode` (dead, fact 6). Grep that nothing references it, and that the
   firmware link map has no symbol for it before and after.
3. Move `map_key` / `kbdExtraMapping` / `process_kbd_report` / `mod2key` to
   `src/app/input/KbdHid.cpp`, and the NESPAD ticks to `NesPadSrc.cpp`. Switch the host to
   compile the file instead of slicing `main.cpp`.
4. **Check:** the host key sequences of 2026-12-06 (s2/s3/s4 in the notes) give
   pixel-identical screens. RAM: `nm -S` `.data` / `.bss` per symbol, before vs after.

**Phase 1: L3 under the existing API.** Add `InputLogic` with the held-entry table and
`joyState`. Keep `m_VKMap` as its output bitmap. Route `kbdPushData` / `joyPushData`
through it as a "legacy source" (one held entry per (VK, source) for now). The port
writers read `joyState`. **Check:** two pads holding Down, release one, Down stays (fails
on main today: fact 3).

**Phase 2: keyboard into L1/L2.** `process_kbd_report` emits `PhysEvent`s. Rules 1–5 move
into `InputRules`, and `joyTwin` goes. **Check:** the 2026-12-06 scenarios, WASD typing in
the nm:: text fields (the "ma" → "am" story, `docs/notes/ui.md`), the menu cursor with
cursor-as-joy on, and Ctrl+J / ScrollLock mid-press.

**Phase 3: pads into L1/L2.** One decoder family at a time: `pad_apply` (BT + generic
USB), then DS4/DS5, F710, the `gp_*` ones, xinput, joy_hid, NESPAD. Rule 6 replaces
`joyMap` / `joyZxKey`. Setup mode moves to the `PhysEvent` hook. **Check per family:**
JoyTest page, Setup-mode learn, Kempston / Sinclair 1 / Cursor in a game, and the menu
driven by the pad (`PICOSPECCY_PAD` on the host; DS4 on DVp2w for Setup mode, which was
hw-confirmed there 2026-11-30).

**Phase 4: conflicts and clean-up.** Rule 7 per owner decision Q1. Remove `VK_DPAD_*`
and `VK_JOY_*` from key state (they may stay as UI/test codes). Remove
`padSlot` / `joyPadSlot` and the `joyMap` call in `getNextVirtualKey`.

Every phase: notes entry in `docs/notes/ui.md` with host-checked / hw-confirmed status,
and a `debug/DVp2w-input-pN-<ver>.elf` for the owner.

## Owner decisions needed

- **Q1: arrow vs its pad twin on a ZX key.** Keyboard mapping Down = 8 + cursor-as-joy +
  the Down arrow. Options: (a) the arrow wins while the guest is in a "keyboard" context,
  which we cannot detect reliably; (b) **cursor-as-joy suppresses the arrow's own CS+6
  when the joystick type or mapping turns the arrow into a ZX key** (the arrow is then
  purely a joystick, as on a real Kempston + Cursor setup); (c) leave both (today: dead
  Down in BASIC). Proposal: (b), with ScrollLock still the switch between "arrows are
  arrows" and "arrows are the joystick".
- **Q2: two physical keyboards.** One `dev` for all keyboards (as today), or per keyboard?
  Proposal: one. A ZX matrix has one keyboard.
- **Q3: pad → port routing.** Today pad 2 is reached only via `secondJoy` / NESPAD 2 /
  `back2joy2`. With `dev` slots, should the joystick page be able to put any pad on port
  1 or 2? Proposal: not in this plan, but the `JOY(port, action)` output makes it a
  one-line rule later.
