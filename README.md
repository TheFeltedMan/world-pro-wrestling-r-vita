# Fire Pro Wrestling Returns for PS Vita

A native PlayStation Vita port of **Fire Pro Wrestling Returns** (Spike, PlayStation 2, 2005; US release
2007). The game's MIPS program is statically recompiled to C++ and runs natively on the Vita's ARM CPU. Its
graphics are redrawn with the Vita's own graphics library (sceGxm), and its sound and movies run on native code
and the Vita's video hardware. This is not a PS2 emulator.

**No game data is included, and none of the code translated from the game.** You need your own copy of the
game, and the tools here turn it into what the port needs.

> **Status: v0.1.1-beta, a proof of concept.** It is playable at 60 fps on a stock 444 MHz Vita, but it
> has only been tested on one console (PCH-1104, firmware 3.65). Expect bugs. This version is **source only**:
> you build the VPK yourself.

## What works

Seen working on a real Vita:

- Exhibition matches from one against one up to eight wrestlers, team matches, title matches, a league, a tournament and
  Match Maker.
- Cage, Barbed Wire and Landmine Deathmatch, including the explosions.
- Entrances, music, sound effects, the intro and the menu movies.
- Saving, including an edited wrestler, an edited referee and an edited title belt.

Measured at the stock 444 MHz CPU / 222 MHz GPU, with no overclock:

| | |
|---|---|
| Matches | 59.9 fps, also a normal match with eight wrestlers; the busiest ones can drop (see below) |
| Entrances and menus | 60 fps |
| Changing screens | stands still for up to about 0.4 s |
| Sound | up to 1.1 ms per picture, with about 20 sounds at once |

## Known issues

- **The busiest special matches can drop below 60 fps.** One ran at 44-51 fps for about 25 seconds: the game's own
  calculations take too long there.
- The game runs in 4:3 with black bars, like the original.
- The PS2 controller's L2, R2, L3 and R3 have no button on the Vita. Matches and menus don't need them; the game's code
  only uses L3 and R2 as small shortcuts in some edit screens (reset the view, move faster).
- **Not confirmed yet:** the rest of the edit modes.

## What you need

- A PS Vita running HENkaku/Ensō, with "unsafe homebrew" allowed in the HENkaku settings.
- **libshacccg.suprx** at `ur0:data/libshacccg.suprx`. The port compiles its shaders on the Vita. If you don't
  have it, extract it with [ShaRKBR33D](https://github.com/Rinnegatamante/ShaRKBR33D).
- About **900 MB** free on `ux0:`.
- Your own disc image (`.iso`) of **Fire Pro Wrestling Returns (USA)**, SLUS-21702, v1.01. Other versions won't
  work, because the port is made from this one. The tools check this.
- A PC with Python 3.8 or newer, and `ffmpeg` with libx264. To build the VPK, also Linux or WSL with
  [VitaSDK](https://vitasdk.org).

## Installing

1. **Run the extractor** on your disc image:

   ```
   python extractor/wpr_extract.py "path/to/Fire Pro Wrestling Returns (USA).iso"
   ```

   It checks the disc and writes a folder called `wpr` (about 900 MB): the game's program, its data file, and
   its movies converted once for the Vita's video hardware. Your disc image is never changed.
2. **Copy the `wpr` folder to your Vita** as `ux0:data/wpr/`.
3. **Build the VPK** from the same files. See [docs/BUILDING.md](docs/BUILDING.md).
4. **Install `wpr.vpk`** with VitaShell.

Saves go to `ux0:data/wpr/save/`.

## Controls

| Vita | PlayStation 2 |
|---|---|
| Cross / Circle / Square / Triangle | the same |
| L / R | L1 / R1 |
| D-pad, left and right stick | the same |
| START / SELECT | the same |

## Reporting problems

Please open an issue that says what you were doing, and attach `ux0:data/wpr/log.txt` (the last session) or
`log-1.txt` (the one before it).

## How it works

- **CPU:** `recompiler/lean.py` turns the game's MIPS R5900 code into C++, one function for each of the game's
  functions. The vector unit code that the game uses for its maths becomes NEON.
- **System:** the PS2's threads, interrupts, disc, controller and memory card functions are answered by a small
  runtime (`src/rt.cpp`, `src/save.cpp`).
- **Graphics:** the game's drawing lists for the PS2's Graphics Synthesizer are decoded on a second core and drawn
  with sceGxm (`src/gs.cpp`, `src/be_gxm.cpp`).
- **Sound:** a NEON mixer stands in for the PS2's sound chip (`src/spu.cpp`).
- **Movies:** played by the Vita's H.264 hardware (`src/video_vita.cpp`).

## Credits

- **[PS2Recomp](https://github.com/ran-j/PS2Recomp)**: its analyzer gave the first map of the game's functions, and
  its runtime on the PC was the reference that this port's own code was checked against. No code from it is included.
- **Rinnegatamante** and contributors: [vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK).
- The [VitaSDK](https://vitasdk.org) team and the Vita homebrew community.

## AI disclosure

The port was developed with the help of Claude (Anthropic): the recompiler, runtime, renderer, sound and tools,
under my direction and with testing on real Vita hardware.

## Legal

A non-commercial fan project, not affiliated with or endorsed by Spike, Spike Chunsoft, Agetec or any other owner of
Fire Pro Wrestling Returns. The game and its contents belong to their respective owners. This repository contains no disc
image, no game files and no code generated from the game. You need your own copy of the game. Please don't share VPKs you
build: they contain code translated from the game's program.

The port's own code is released under the GNU Lesser General Public License v3.0 (see `LICENSE` and `COPYING`). See
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for the libraries it links.
