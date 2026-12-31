# BOTWRecompAndroid

**English** | [Português](README.pt-BR.md)

[![Listed on PlayPorted](https://playported.com/badge.svg)](https://playported.com/ports/754-the-legend-of-zelda-breath-of-the-wild/) [![Discord](https://img.shields.io/badge/Discord-Mamcjr%20Ports-5865F2?logo=discord&logoColor=white)](https://discord.gg/XvfThEkx8S)

A port of *The Legend of Zelda: Breath of the Wild* (Nintendo Switch, versions **1.0.0, 1.6.0, 1.8.2 and 1.9.0**) for
Android. This is **not Switch emulation**: the game code can be recompiled into C for the phone or, in the experimental
Native Mode, run directly on its ARM64 CPU. The game's graphics API (NVN) is translated to Vulkan.

It is built on the engine of **[LAS Recomp](https://github.com/peiikai/LASRecomp)** by peiikai (a recompilation of
*Link's Awakening*) and its Android port, **[LASRecompAndroid](https://github.com/mamcjr/LASRecompAndroid)**.

> [!WARNING]
> **Beta.** Tested primarily on one phone (POCO F7 Ultra, Adreno 830, Mesa Turnip driver). Performance and compatibility
> vary by device; expect bugs, especially on GPUs that have not been tested on physical hardware. See the
> [0.9.6-beta release notes](https://github.com/mamcjr/BOTWRecompAndroid/releases/tag/v0.9.6-beta) and the
> [development notes](docs/BOTW-PORT.md) (in Portuguese).

## Supported platform

Android is the only application target. Desktop ports and packaging were discontinued on 2026-10-22.
Windows, Linux or macOS may still be used as development hosts with the Android SDK/NDK.

## Status

- **Playable** from the title screen into the world, with saves, on the tested POCO F7 Ultra. All four listed game
  versions are supported in Recompiled Mode. Native Mode has been tested with 1.0.0 and 1.9.0; 1.6.0 and 1.8.2 still
  need testing in that mode.
- **Game code:** choose Recompiled Mode (build the code once on the phone) or experimental Native Mode (skip that
  build). You can switch a Recompiled setup to Native Mode later.
- **Game files:** copy the extracted files into app storage or, since **0.2.3-beta**, use them in place without an
  additional copy of about 16 GB. In-place use requires Android all-files access and the source folder must remain
  available.
- **DLC, saves and mods:** install your own extracted Expansion Pass data; import and export saves as ZIP or import an
  emulator save folder; use mods, including mods that add files and DLC mod folders. In-place mod use needs more testing.
- **Video and controls:** optional 60 fps on supported game versions and experimental 60 fps in-engine cutscenes,
  unlocked aspect ratio, internal/output resolution, FSR 1 or Snapdragon GSR 1 upscaling, FXAA/SMAA, touch controls,
  physical controllers and gyro. The app offers a Vulkan driver selector and compatibility settings.
- **Frame generation (LSFG), optional:** Lossless Scaling's frame generation with your own `Lossless.dll` (Lossless
  Scaling for Windows, not included; put it in `Download/`, `LSFG/` or `Documents/Emulation/bios/`), 2x-4x, in Video. The
  frame generation code is GPL-3.0-or-later, so **an APK built with it is GPL-3.0-or-later as a whole**: see
  [NOTICE.md](NOTICE.md).
- **S2NFG and S2NSR, optional and experimental (0.9.0):** frame generation from the game's own depth and camera, which
  needs no `Lossless.dll`, and an upscaler that runs a small network on the phone's NPU (Snapdragon 8 Gen 2, 8 Gen 3,
  8 Elite and 8 Elite Gen 5 only). Both come from Swap2-Native and are off by default. The release APKs carry Qualcomm's
  proprietary QNN runtime for the NPU: see [NOTICE.md](NOTICE.md).
- **0.3.0:** crashes and freezes after 30+ minutes on Mali GPUs, the fast travel's dissolve, stray leaves on the
  ground, the stable's windows and the loading screens in unlocked aspect, a 40 / 45 fps frame rate, even 30 fps on
  60 Hz screens, touch buttons for the arrows and the album, and two Driver compatibility options: the driver's own
  variables, and game memory through a shared file for Mali and Xclipse (experimental).
- **0.3.2:** fewer crashes with the Slate's camera, the red shadows on the Adreno 840 fixed, the unlocked-aspect HUD
  without jumps after a pause, the scope with bars and the inventory without flicker, an option to keep the minimap
  at the bottom with touch controls, and the aim steady when the phone turns round.
- **0.3.3:** fewer crashes after long sessions on Mali, the black grass on Mali fixed, and less memory used on phones
  with under 6 GB of RAM.
- **0.3.4:** the low-RAM profile now activates automatically only on devices with up to 4 GB of RAM. Devices with 6 GB
  return to the normal texture, buffer and cache settings; the manual override remains available.
- **0.4.0:** optional frame generation (LSFG, with your own `Lossless.dll`), a new overlay (compact / detailed, with
  charts), the frame rate no longer stuck lower after a menu or a save, and the pipeline limit on Xclipse and every
  other non-Adreno GPU.
- **0.4.1:** a faster low-RAM mode on 4 GB devices (Galaxy Tab A9+: ~5 to 11-15 fps in the world, without the
  missing ground or the flickering menu letters), vibration on a controller's motors or the phone's, 30 fps while
  the phone overheats, the game paused in the background, and 4:3 / 16:10 screens with bars instead of a squeezed
  image.
- **0.4.2:** faster on Turnip phones where the GPU waited on the CPU (Galaxy Tab A9+: ~15 to ~19 fps in the world),
  RAM saving chosen in Video (Automatic / On / Off), and Auto output at 720p when RAM saving is on.
- **0.4.3:** frame generation asks Android for the refresh rate its frames need (60 fps x 2: 120 Hz), so it works
  on fast screens Android kept at 60 Hz; the menu says when no generated frame fits.
- **0.4.4:** back at full speed right after a menu (~12 s slower after each one before), no long stays at 20 fps
  after a hitch, frame generation on GPUs without null descriptors (Mali), and an Import Lossless.dll button.
- **0.4.5:** shaders freed when the game restarts and, on Mali and other non-Adreno GPUs, after minutes unused
  (#450); a lighter FXAA and FSR 1; Native Mode's clock right on MediaTek phones; the game's auxiliary audio and 3D
  reverb (ports from TOTKDroid).
- **0.4.6:** water that lost its collision after a while (#296), back at full speed 1 s after a load instead of
  10 (#465), touch controls a fingerprint sensor hid (#477), no crash with the movies or the DLC's file missing or
  damaged, safer locks in Native Mode on 1.0.0 / 1.6.0, bilinear filtering on Mali GPUs that lack it for some
  formats, and optional pipeline prewarming.
- **0.4.7:** the dark map and minimap with RAM saving on (#471 #478), a Video > Shadows option, Frame rate 40 / 45
  from the screen's highest refresh rate, fewer shader stalls (urgent builds first, a translation cache), Mali
  texture slots without stalls, and a freeze report in the log (#401).
- **0.4.8:** fixes for game threads that could wait forever (timed waits survive a clock change, a cancelled wait
  no longer looks like a taken lock), a freeze report that shows where the game's main thread is (#401), texture
  slots without stalls on every GPU, and Mali compute work chained without extra barriers.
- **0.4.9:** Settings > Switch-style core turns (experimental, off), for the freeze after a few minutes (#401);
  a fuller freeze report; Unlocked aspect on screens squarer than 16:9 (#474); and Mali shader constants copied
  only where they change.
- **0.4.10:** a fix for the freeze after a few minutes on Mali and Qualcomm's stock driver (#401): what
  shaders write goes back into the game's memory word by word, without undoing the game's own writes.
- **0.4.11:** on an Adreno 6xx with 8 GB of RAM or less, Automatic leaves the game's memory off the GPU, so the
  game no longer closes after a few minutes for lack of GPU memory (#520); a pipeline that fails for lack of memory
  is created again instead of being lost.
- **0.4.12:** Settings > Controls > **Controller gyro axes** for controllers whose gyroscope reports its axes in
  another order (#511, #521); **Wait for the screen (FIFO)** on the start screen, on by default for Adreno 7xx, where
  the picture froze while the game went on (#367); the minimap-at-top group no longer jumps up and down in shrines
  (#261); Mali: less memory-mapping growth from write tracking and 16 / 8-bit integer targets drawn right; PRs #507,
  #537 and #480.
- **0.4.13:** a fix for the freeze after a few minutes of fights on Mali (#401): what shaders write goes back into the
  game's memory word by word without undoing the game's own writes, now also on Malis without the global-memory
  arena; Mali: draw-target reads in place on Automatic (#549), classic render passes on r49+ drivers (PR #534) and
  compressed textures decoded on 4 threads (PR #531).
- **0.5.0:** amiibo (#181): a virtual reader - with the amiibo rune out, tap the rune button again (or open the menu)
  and pick a figure in Settings > Controls > amiibo; each figure gives its items once a day, and Wolf Link's data is
  kept. Menus: lists scroll with a finger, and the overlay's settings fold away.
- **0.5.1:** a crash with the Sheikah Slate's targets (Magnesis, camera) on an actor that was already gone (#415, #596;
  SavageWindRecomp's fix); Nintendo controllers' motion on Android (axes, clock, gyro bias; PR #545); an optional
  centered 16:9 world map on narrow screens (PR #574); Mali: the GPU-progress waiter thread on by default (PR #466).
  Game code must be built again once.
- **0.5.2:** code mods (#390): mods with an `exefs` folder (IPS patches for the game's code and extra modules like
  `subsdk6`) now work, in Recompiled and Native mode - the Arabic translation that shapes its own text, for one; another
  crash with the Sheikah Slate's targets covered (#401). Game code must be built again once.
- **0.5.3:** Driver compatibility > **16-bit depth (shadows)**: D16, D32 or D24. Huawei Maleoon's Automatic is now D24
  instead of D32, which left whole scenes dark (#516; the 920C of #240 rejects D16 and D32).
- **0.5.4:** a mod's own code (`exefs/subsdkN` modules) loads only when you turn on its new row on the Mods page -
  Switch-only modules like BOTW Optimizer's stopped the game after Play (#602); the stale-actor crash guarded at nine
  places, in Native mode too (#611, #401); Huawei Maleoon no longer takes Mali's paths (#240); ADPF fix (#544). Game
  code must be built again once.
- **0.6.0:** **co-op (experimental, game 1.9.0 only)**: up to 4 phones in one Hyrule, on the same Wi-Fi or over the
  internet (invite and reply codes, IPv6, Tailscale); guests can enter the host's world and bring back what their Link
  earned; shared enemies, chests, time and weather, Divine Beasts, lightning and more (a port of SavageWind-Coop). New
  menus and start screen; touch controls' direct camera and a map button (#623, #629); Mali: warm cache hits resolved
  inline on r49+ (PR #529). Game code must be built again once.
- **0.6.1:** co-op with a PC: **Play with PC (Savage Wind Co-op 0.3.0)** joins or hosts a room for Savage Wind
  Co-op 0.3.0 on the same Wi-Fi (two players, each in their own world); the co-op step by step is in this README.
- **0.6.2:** mixed Android and PC rooms for up to four players with game version 1.9.0. Encrypted Android voice chat
  with hold-to-talk and open mic, host moderation, and separate music and sound effects volume. Samsung One UI 9
  overlay corruption fixed for Turnip on Adreno 740.
- **0.6.3:** a mod whose own code hangs the game at start has that code turned off at the next start, and the
  start screen says which mod it was (#656). The game stays in memory while the app is in the background (a
  foreground service, from BananaNative). BC3 and BC5 textures as ASTC on GPUs without BC (PR #579), a draw-target
  read after a clear in the same pass takes the feedback path (from PR #612), and two opt-in Mali options
  (PRs #652, #653).
- **0.6.4:** importing saves keeps the last three copies of the saves from before, and **Restore previous saves**
  brings them back (#600). **Search for controller** in Settings > Controls says whether Android sees the controller
  and whether the game uses it (#642). **Center world map at 16:9** works on screens wider than 16:9 too (#620).
  Huawei Maleoon GPUs use classic render passes on Automatic, for the crash on entering the world (#240, #301).
  A co-op invite pasted with the phone's keyboard comes in whole, not 31 characters at a time (#666).
  Co-op: playing with a PC now uses Savage Wind Co-op 0.3.5. The other players show as arrows on the minimap and
  the map (Options > Co-op > Players on the map). A chest locked open for another player is freed after about
  20 s when their item never arrives, and a shrine's iron chest no longer floats up when it is freed.
- **0.6.5:** BCML mods (.bnp, Switch) are imported from the Mods page and merged with your game files at each start
  (#695, #708). Wii U (Cemu) files in a mod are left out, with a notice (#693). Each mod shows its place in the order
  and up / down arrows (#699, #709). A Cheats page with 7 built-in cheats for 1.9.0 and Atmosphere cheat files (#692).
  Video > Color (saturation, contrast, brightness) (#694). Saves survive a crash in the middle of saving (#697).
  Stick anti dead zone, and controllers SDL doesn't map (#698, #370). 1.6.0 fills wide screens with Free aspect
  (#702). The overlay names a driver you chose (#710). Each release also ships an AnTuTu-named APK (#696, #684).
- **0.7.0:** Video > Frame rate 120 on 120 Hz screens (1.8.2 / 1.9.0); too hot, it steps to 60 first. Co-op with a
  PC uses Savage Wind Co-op 0.6 (#726), and co-op no longer crashes with a BCML mod on. The game's data folder shows
  up in Android's Files app (#711, #600, #589). The pipeline cache is one file per driver, shaders are compiled in the
  system's floating-point mode, and Qualcomm 891.x driver packages load on Android 15. Mali: 32 learned memory
  windows (#674, #607) and screen-linear varyings on the G1-Ultra (#706); Maleoon: vertex bindings without gaps
  (#643, #636). Overlay styles (frame rate only, background, colors), keyboard bindings for controllers in keyboard
  mode (#675), the log written on HarmonyOS (#634). Cutscenes and talks keep one frame interval to the end (#678).
- **0.7.1:** co-op enemies get more life the more players are in the room (**Settings > Multiplayer > Enemy life**,
  +50% per extra player by default, the host's choice; same rule as Savage Wind Co-op 0.6, so a PC host's setting now
  applies on the phone too) (#733). Phones in a room need 0.7.1: a 0.7.0 phone can't join a 0.7.1 room.
- **0.8.0:** Video > Scaling filter for the final image (Nearest neighbor, Bilinear, Bicubic, AMD FSR 1) and Video >
  Effects (bloom, depth of field, ambient occlusion, lamp and torch light, light shafts, each one on or off); 1% Low in
  the performance overlay. SavageWind's game-logic fixes for high frame rates (1.8.2 / 1.9.0) and its Yaz0 decoder,
  fewer CPU hitches (Zora's Domain). Mali: MaliSX2's stretched geometry, and a black scene after shrines (#607).
  Co-op: Savage Wind Co-op 0.6.3 / 0.6.4 with a PC (hit kind, enemy weapons), the Divine Beast catch-up and avatar
  fixes of 0.6.4. **Import cheat file** in the Cheats tab (#735), folder mods with bigger files (#725), a game folder
  without System/Version.txt (#712), a Discord button. Recompiled mode builds the game code again once.
- **0.8.1:** Android 11 custom-driver startup crash fixed (#790, #786); Mali-G720 bicubic scaling flicker fixed (#784);
  portable Switch AAMP-only `.sbactorpack` mods accepted again (#793). Ported stability, memory and Mali/display
  optimizations from TOTKDroid 0.5.6-beta: `mmap` NSO loader, 1 MB RomFS path arena + binary-search overlay & icon
  index, LRU touch icon cache, fast BC1→ASTC 4×4 encoder, `stage_set_fast` on by default, Mali swapchain pre-rotation,
  MHGU shader translator switches (`IPA+VSTRIM`), Arm r42–r47 erratum 3787671 workaround, `VK_KHR_vertex_attribute_divisor`
  fallback, 540p output + Display compositor scaling, and Mesa Android shader cache in app cache (#783) plus #752/#789/#782.
  Updating from 0.8.0-beta does not rebuild the game code.
- **0.8.2:** Fixed milky white lakes/oceans on Mali and other GPUs without host heap import (PanVK, Arm Mali, Xclipse,
  Maleoon) by keeping Sync lag settled for 300 frames after each load while keeping 30 frames on Turnip/Adreno.
  Versioned `cache/panvk_cs_hangs.txt` by PanVK driver string so upgrading to newer PanVK (e.g. FristOneRR v4.0.1 /
  Mesa 27.0) automatically clears stale compute-shader blocks instead of skipping working dispatches. Updating from
  0.8.0-beta / 0.8.1-beta does not rebuild the game code.
- **0.9.0:** S2NFG (Video > Frame generation > Generator) and S2NSR (Video > Upscaler), both new and experimental.
  Rain and other particles move at full speed again on Turnip (#272, #740). New touch options, all off by
  default: tap to keep the shield up or keep sprinting, run with the stick, D-pad always shown, a riding layout,
  controls hidden in cutscenes (#721). Video: grass off, output at 1440p / 810p / 630p, bicubic upscalers, a lowest
  dynamic resolution, power draw on the overlay. Turnip's extra image copies of 0.8.1 are off by default, about 1.5 ms
  of GPU a frame less on an Adreno 830 (#805). Mali: safer memory write-backs (#731), fewer lighting windows left out
  (#607), and a hung driver compile no longer freezes the game. Co-op with a PC on Savage Wind Co-op 0.6.9.1, with chest
  rupees and small keys shared. Cheat names in Chinese, Japanese, Korean and Russian (#791). Updating from 0.8.x does
  not rebuild the game code.
- **0.9.1:** Rain and the Remote Bomb flash move at normal speed on Adreno 750 with Turnip too (#824, #687). The map's
  opening flash no longer comes back at random moments (#788). Touch: with the D-pad always shown, a finger on the right
  half of the screen turns the rune wheel. Updating from 0.8.x or 0.9.0-beta does not rebuild the game code.
- **0.9.2:** Fixes a crash that came with 0.9.0-beta on some phones, mostly when the inventory or the arrow picker opened
  (#831). Updating from 0.8.x or 0.9.x does not rebuild the game code.
- **0.9.3:** The start screen prepares the game's shaders before you play, and they take less storage (#852, #861). The
  shader cache is saved past 64 MB too: before, long games compiled the same shaders at every start (#858). Cheats that
  change the game's code work in Native mode (#846). On 1.6.0, no more half-screen shadow when looking down at 16:10
  (#839). At 20 and 30 fps the GPU clock floor no longer spends extra power (#860). Menus in Indonesian (#843).
  On Adreno, PanVK and Arm's own Mali driver up to r32, parts of Link no longer vanish when he takes a hit.
  **In Recompiled mode the app asks to build the game code again once**; Native mode doesn't need it.
- **0.9.4:** The start screen is whole again with **Scaling to the screen** on **Display**: its buttons were outside the
  screen (#873). Updating from 0.9.3 doesn't build the game code or prepare the shaders again.
- **0.9.5:** A **Benchmark** in Video measures your phone with your own settings and shows a report (#880). Xclipse GPUs
  run faster with the RADV driver and have soft sun shadows (#751, #863, by @brLFC). Co-op works with Savage Wind Co-op
  0.6.0 to 0.7.9 on a PC, not tested with a real PC on 0.7.x yet (#828, #883). Fixed: the gyroscope that stopped while
  aiming the bow (#877), the picture that froze on Adreno 8xx (#878) and the minimap that moved when you picked a rune
  (#879). The shaders are prepared again once; the game code isn't built again when you come from 0.9.3 or 0.9.4.
- **0.9.6:** The settings and the touch layout can be exported to a file and imported again, on the same phone or another
  (#888). The menus are fully translated in the 12 other languages, and Russian, Japanese, Korean and Chinese letters are
  no longer too small (#892, Italian mostly by @sempakf139-eng). The Cheats page appears on every version of the game, and
  a cheat file made for another version is refused (#887). With Shadows off, it no longer rains inside stables and houses
  (#893). Updating from 0.9.5 doesn't build the game code or prepare the shaders again.
- **Known issues:** short grass appears only up close; water reflections can move with the camera; the pause menu
  background can be black on Qualcomm's stock driver; on Arm's own Mali driver newer than r32 and on Xclipse, parts of
  Link may vanish for a few seconds the first time he takes a hit.

> [!IMPORTANT]
> Like LAS Recomp, this project is made almost entirely with AI (Claude, by Anthropic, through Claude Code), directed,
> tested and reviewed by a human.

> [!NOTE]
> **No game files or DLC are included.** You need your own legally obtained, extracted game files (`exefs` and
> `romfs`). The app does not open NSP/XCI files or use `prod.keys`. Instructions on obtaining game files are not
> provided.

## Touch Controls Overhaul

Since **0.2.12-beta**, the touch controls show what each button does while you play in the world, with the game's own
icons read from your game files. The game's menus keep the classic buttons.

![Touch controls in the world](docs/images/touch-controls-overhaul.jpg)

- **Your gear on the buttons:** attack, the bow and the shield show what you have equipped, and power shows the selected
  rune (1.6.0, 1.8.2 and 1.9.0).
- **Rune fan:** tap power to use the rune; hold it to open a fan of your runes and let go over the one you want.
- **Gestures:**
  - **Bow and throw:** hold and drag the same finger to aim (with motion controls on, move the phone; a quick swipe of the finger aims too, until it rests); its sensitivity is in Controls.
    While you hold them, a ✕ cancels the shot or the throw; with the bow drawn, an arrow button picks the arrows.
  - **Parry:** slide the finger on the held shield.
  - **Magnesis and the camera:** with Magnesis selected, a d-pad cross moves the object; with the camera rune, a − button
    opens the album.
  - **Camera:** drag anywhere on the right half.
  - **Weapon and shield pickers:** hold, then choose with a second finger.
  - **Shield surfing:** double-tap the shield and hold.
- **Minimap at the top:** while the touch controls are on screen, the minimap, time, temperature and sensor move to the
  top right corner. With a controller they stay in their usual place. Double-tap the minimap to open the map; the Sheikah Slate
  button opens the scope.
- **Your own layout:** in **Controls**, edit the action layout or the classic one. Drag the buttons, and select one to
  make it bigger or smaller with **−** and **+**.
- **Keep or share it:** **Files > Settings** exports your settings, button bindings and touch layout as a file, and imports
  one: everything, or only the touch layout. **Controls > Import touch layout** does it during the game too.

![Rune fan](docs/images/touch-controls-overhaul-runes.jpg)

## Installing (beta)

1. Download the APK from [Releases](https://github.com/mamcjr/BOTWRecompAndroid/releases) and install it (Android 11+,
   ARM64 and Vulkan). You need your own extracted game folder containing `exefs` and `romfs`.
   Each release also has a `-antutu` APK: the same app under AnTuTu's package name (`com.antutu.ABenchMark`), since
   some systems keep a benchmark's GPU clocks higher (45 -> 60 fps on a POCO X8 Pro with HyperOS,
   [#684](https://github.com/mamcjr/BOTWRecompAndroid/issues/684)). It installs as a separate app, with its own game
   files, saves and settings, and can't be installed while the real AnTuTu is.
2. In **Game Files**, choose **Game code**: **Native (experimental)** skips the on-phone code build; **Recompiled**
   builds it once. Under **Game files**, choose **Copy them** or **Use them in place**, then select the extracted folder.
   In-place use asks for Android all-files access; keep that folder where it is. Copying needs roughly 16 GB more
   storage for the game data, while Recompiled Mode also needs space for generated code.
3. If you own the Expansion Pass, install its extracted DLC `romfs` through **Settings > DLC > Install DLC**. To bring
   over saves, use **Settings > Saves** to import a ZIP or emulator save folder.
4. On Adreno phones, a Mesa Turnip driver can perform better than the system driver. Select it under **Settings >
   Files > Vulkan driver**. If the app reports that the Vulkan driver is too old at startup, long-press the app icon
   and choose **Choose driver** before launching the game.

If you update from a version before 0.6.0-beta, the start screen asks you to build the game code again once.
Updating to 0.8.0-beta or to 0.9.3-beta in Recompiled mode asks to build the game code again once (new game-logic
fixes). Native mode doesn't need it. Coming from 0.6.5-beta, shaders compile again once (the cache is now one per driver), so the first minutes may stutter. To report a problem, open an [issue](https://github.com/mamcjr/BOTWRecompAndroid/issues) with
your phone, GPU, driver, game version and a log from **Settings > Files > Save a log file**.

## Co-op (experimental)

Up to 4 phones in one Hyrule, with no server of ours: the phones talk to each other directly. **Game version 1.9.0
only**, and every phone in a room needs app version 0.7.1-beta or newer. It's a port of the game side of
[SavageWind-Coop](https://github.com/Jaumjvrs/SavageWind-Coop). Expect some desyncs.

**On every phone, once:**

1. Open **Settings > Multiplayer**, turn on **Enable co-op** and restart the game.
2. In the same page, pick a **Nickname** and a **Marker colour**.

**Same Wi-Fi:**

1. The host loads their save, opens **Settings > Multiplayer** and, under **Create a room**, presses **Create room**
   (leave **Room code** blank to generate a code). The button stays off until a save is loaded.
2. The others load a save too, open the same page, find the room under **Rooms on this network** and press **Join**.
   If the list stays empty, type the host's address in **Join a room > Address or link** and press **Join room**.

**Over the internet:**

1. The host creates the room **with a Room code**.
2. In the room, under **Play over the internet**, the host presses **Get invite code**, then **Copy invite code**, and
   sends the code to the friends. The code contains the host's IP address: send it only to people you know.
3. Each friend copies the code, presses **Paste invite** in **Join a room**, and then **Join room**.
4. If it doesn't connect, the friend presses **Copy reply code** and sends that code back; the host presses **Paste
   reply code**. If the app says a direct connection probably won't work on the network, use
   [Tailscale](https://tailscale.com/) on every phone (the room shows the **VPN address (Tailscale)** to join) or the
   same Wi-Fi. IPv6 addresses work too.
5. Mobile data use is roughly 0.3 to 1 GB per hour on each phone.

**Whose world:** once connected, a guest chooses **Enter the host's world** (play in the host's world with their own
Link: hearts, stamina, items and armor; what their Link earns goes back to their own save when they leave, and the
world's progress stays with the host) or **Just connect** (everyone in their own world, seeing the others). The
guest's save is never changed while they are in the host's world.

**Shared:** the other Links with their gear and animations, enemies (exact damage), chests, items and progress, time
and weather, blood moon, horses, runes, arrows, fire and grass, townspeople, the Divine Beasts and the castle, gyro
mazes and lightning.

**Enemy life:** shared enemies get more life for each player after the first. The host picks how much in **Settings >
Multiplayer > Enemy life** (Off, +25% to +200%; +50% by default: 2 players 1.5x, 4 players 2.5x), and it applies to
everyone in the room, PCs included. It goes up when someone joins, keeping the damage already done, and doesn't go
back down until the room ends.

**With a PC:** up to four players on the same Wi-Fi, using game version 1.9.0 on every device. On PC, use
[Savage Wind](https://github.com/Revivedx/SavageWindRecomp) 0.7.3-beta.1 with
[SavageWind-Coop](https://github.com/Jaumjvrs/SavageWind-Coop) 0.7.9 (0.6.0 to 0.7.8 also connect, each with the Savage Wind version it asks for; 0.5.8.2 and older no longer do).

1. **Phone hosts:** load a save, go to **Settings > Multiplayer > Create room**, then enter the displayed address and
   room code in the PC's Co-op menu. Leave the field blank to generate a code. Phones can join from the room list or
   by address. An Android host needs this update to accept PCs and phones in the same room.
2. **PC hosts:** on each phone, go to **Play with a PC**, enter the IPv4 address and room code shown on the PC and
   press **Join PC room**.

When the room has a PC, everyone stays in their own world. Co-op synchronizes players and supported events,
including enemy damage. PC connections use a manually entered IPv4 address and room code.

If something goes wrong, open an [issue](https://github.com/mamcjr/BOTWRecompAndroid/issues) with the log of **every**
phone (**Settings > Files > Save a log file**).

### Room voice on Android (experimental)

Under **Audio → Voice chat**, choose whether to listen automatically when joining and set the volume of other players. The microphone starts off. In **Players**, use the microphone icon by your ping to enable your mic. In **Audio → Microphone mode**, choose **Hold to talk** or **Open microphone**. The touch mic sits beside the movement stick. Hold it in the first mode or tap it to mute and unmute in open mode. The speaker icon changes what you hear. The host can mute a guest for the room or remove them with **X**.

In Android rooms with a code, the encrypted channel is negotiated automatically using the code already used to join. The host can turn off room voice while the game continues. PCs can still play in mixed rooms, and voice stays between supported Android clients. Builds need Opus from `android/deps/build_deps.sh`.

The app enables Android microphone noise suppression where available. Under **Audio**, the **Music** and
**Sound effects** sliders apply when the game restarts.

## Testing on Android (developers)

With the Android SDK / NDK, a phone on adb and your dump in `Dump/`:

```bash
cd android/botwrecompandroid && ./gradlew assembleStandardDebug    # the app
android/build_gamelib.sh Dump/01007EF00011E000/exefs  # the game code (about an hour)
android/push_game.sh Dump/01007EF00011E000           # game files and game code onto the phone
android/run_boot.sh 120                               # start the game, log to android/out/boot.log
```

The app has two flavors: `standard` (`com.botwrecomp.android`) and `antutu` (`com.antutu.ABenchMark`, version name
`-antutu`, #684). The `android/*.sh` scripts take `BOTW_PKG=com.antutu.ABenchMark` for the second one.

**Releases** ship both APKs. `./gradlew assembleRelease` builds both, signed with the key from
`~/.botwrecompandroid/keystore.properties`: `app/build/outputs/apk/standard/release/app-standard-release.apk` as
`BOTWRecompAndroid-<version>.apk` and `app/build/outputs/apk/antutu/release/app-antutu-release.apk` as
`BOTWRecompAndroid-<version>-antutu.apk`. The notes say the `-antutu` one can't be installed next to the real AnTuTu.
S2NSR needs two things that are never in this repository: `-PbotwQnn=<Qualcomm AI Engine Direct SDK folder>` puts Qualcomm's
runtime and the NPU helper in the APK, and `-PbotwS2nsr=<s2nsr.ndsw>` the network trained on the game. Without them the app
builds and runs the same, without S2NSR.

## Support the project

BOTWRecompAndroid is a free, independent project. If you enjoy it and would like to support its development, you can
sponsor me on GitHub, Ko-fi, Buy Me a Coffee or via **Pix**. Your support helps me dedicate time to fixing bugs, improving performance and compatibility, and
working on future releases. Sponsorship is entirely optional: it does not unlock features or guarantee specific fixes.
Bug reports, device tests, and contributions are also greatly appreciated.

Current goal: buy a **POCO X7 Pro ($455)**, a test device equipped with a MediaTek Dimensity SoC and Mali GPU to improve testing and optimize performance across all our ports (BOTWRecompAndroid, TOTKDroid, LASRecompAndroid, and Swap2-Native). The badge below shows total donations received across all platforms; I update it by hand.

[![POCO X7 Pro goal](https://img.shields.io/badge/dynamic/json?url=https%3A%2F%2Fraw.githubusercontent.com%2Fmamcjr%2FBOTWRecompAndroid%2Fmain%2F.github%2Fdonation-goal.json&query=%24.raised&prefix=%24&color=2EA043&logo=xiaomi&logoColor=white&label=POCO%20X7%20Pro%20goal&suffix=%20%2F%20%24455)](https://github.com/mamcjr/BOTWRecompAndroid/blob/main/.github/donation-goal.json)

[![Sponsor on GitHub](https://img.shields.io/badge/Sponsor-on%20GitHub-EA4AAA?logo=githubsponsors&logoColor=white)](https://github.com/sponsors/mamcjr)
[![Ko-fi](https://img.shields.io/badge/Ko--fi-mamcjr-FF5E5B?logo=kofi&logoColor=white)](https://ko-fi.com/mamcjr)
[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-mamcjr-FFDD00?logo=buymeacoffee&logoColor=black)](https://buymeacoffee.com/mamcjr)
[![Pix](https://img.shields.io/badge/Pix-Random%20Key-32BCAD?logo=pix&logoColor=white)](#support-the-project)

> **Pix (Brazil only — random key):** `6c326b56-6caf-4c3a-bcf7-1fa8ad2abd16`

## Credits

- [peiikai](https://github.com/peiikai) for [LAS Recomp](https://github.com/peiikai/LASRecomp), the recompiler and
  runtime this project starts from (MIT, see [LICENSE](LICENSE)). The original README is kept in [docs/las/](docs/las/).
- [LASRecompAndroid](https://github.com/mamcjr/LASRecompAndroid), its Android port: the app, the phone-side game code
  build, touch controls, mods, driver compatibility and the Portuguese menus.
- [Revivedx](https://github.com/Revivedx) for [SavageWindRecomp](https://github.com/Revivedx/SavageWindRecomp) (MIT),
  the reference for 1.8.2: frame pacing, internal resolution, the SDK 20 kernel fixes, setjmp.
- [Jaumjvrs](https://github.com/Jaumjvrs) for [SavageWind-Coop](https://github.com/Jaumjvrs/SavageWind-Coop) (MIT),
  the PC co-op mod whose game side the co-op here is a port of.
- [Nycolazs](https://github.com/Nycolazs) for LASRecomp-Android-Plus (MIT): Vulkan driver compatibility.
- [ly05010419](https://github.com/ly05010419) for [MacNativeGames](https://github.com/ly05010419/MacNativeGames) (MIT),
  whose fixes and notes for BOTW and TOTK pointed the way for several here: the sync lag (its PR #680), GPU results
  the CPU reads back (PR #239), the terrain's height map texture (PR #511), texture layout, and the gyroscope's drift;
  and for showing that the game's own ARM64 code can run directly (Native game code).
- [OJZen](https://github.com/OJZen) for [totk-mobile](https://github.com/OJZen/totk-mobile), and
  [jhaizhou-ops](https://github.com/jhaizhou-ops) for [d2r-mobile](https://github.com/jhaizhou-ops/d2r-mobile), the
  core it builds on: what the native mode rewrites in the game's code (`svc`, the thread registers, the counter) and
  how - the idea behind ours (no code taken).
- The [zeldaret/botw](https://github.com/zeldaret/botw) decompilation and [open-ead/sead](https://github.com/open-ead/sead),
  for what is known about the game's code.
- Dusklight's launcher, the start screen's style.
- Upscaling and anti-aliasing: [AMD FidelityFX FSR 1](https://github.com/GPUOpen-Effects/FidelityFX-FSR) (MIT),
  [Qualcomm Snapdragon GSR](https://github.com/SnapdragonStudios/snapdragon-gsr) (BSD-3-Clause),
  [SMAA](https://github.com/iryoku/smaa) (MIT).
- Libraries: [SDL](https://libsdl.org) (zlib), [Dear ImGui](https://github.com/ocornut/imgui) (MIT),
  [libadrenotools](https://github.com/bylaws/libadrenotools) (BSD-2-Clause), [volk](https://github.com/zeux/volk) (MIT),
  [Vulkan Memory Allocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator) (MIT),
  [shaderc](https://github.com/google/shaderc) (Apache 2.0), [FFmpeg](https://ffmpeg.org) (LGPL),
  [LZ4](https://github.com/lz4/lz4) (BSD-2-Clause), [Capstone](https://www.capstone-engine.org) (BSD-3-Clause),
  [Unicorn](https://www.unicorn-engine.org) (GPLv2, built from its source by `android/deps/build_unicorn.sh`),
  [Python](https://www.python.org) (PSF) and [Zig](https://ziglang.org) (MIT) for the phone-side build.
- [Mesa](https://www.mesa3d.org)'s Turnip driver (MIT), which players load themselves.
- Fonts: [Baloo 2](https://github.com/EkType/Baloo2) (OFL), DejaVu Sans (Bitstream Vera license). The Android robot
  is reproduced or modified from work created and shared by Google (CC BY 3.0).
- Contributions through pull requests:
  - [3122380113](https://github.com/3122380113): builds without FFmpeg again
    ([#97](https://github.com/mamcjr/BOTWRecompAndroid/pull/97)); sound that came back silent after the app sat in the
    background ([#96](https://github.com/mamcjr/BOTWRecompAndroid/pull/96)).
  - [todwang96](https://github.com/todwang96): the GPU heap kept on for Adreno 7xx under Turnip, blank text otherwise
    ([#103](https://github.com/mamcjr/BOTWRecompAndroid/pull/103)).
  - [Ureta93](https://github.com/Ureta93): settings files saved with Windows line endings
    ([#187](https://github.com/mamcjr/BOTWRecompAndroid/pull/187)).
  - [Propinbo](https://github.com/Propinbo): Link breaking up into light again on a fast travel, instead of turning flat
    blue and vanishing ([#210](https://github.com/mamcjr/BOTWRecompAndroid/pull/210)); 30 fps frames shown evenly on
    60 Hz screens, no more 50 / 16.7 ms judder ([#183](https://github.com/mamcjr/BOTWRecompAndroid/pull/183)); no
    validation errors from points and empty copies ([#255](https://github.com/mamcjr/BOTWRecompAndroid/pull/255)); a
    built-in benchmark ([#278](https://github.com/mamcjr/BOTWRecompAndroid/pull/278)).
  - [ilovz73ai-sketch](https://github.com/ilovz73ai-sketch): phone motion on a foldable's inner screen
    ([#284](https://github.com/mamcjr/BOTWRecompAndroid/pull/284)).
  - [3122380113](https://github.com/3122380113): the debug frame's three-finger tap with the touch controls hidden
    ([#252](https://github.com/mamcjr/BOTWRecompAndroid/pull/252)).
- Made with [Claude Code](https://claude.com/claude-code) (Anthropic).

*The Legend of Zelda* and *Breath of the Wild* are trademarks of Nintendo. This project is not affiliated with or
endorsed by Nintendo.
