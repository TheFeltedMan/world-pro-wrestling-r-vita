# Building the Vita port from source

The repository holds the port's own code. The part translated from the game's program is not included: you make it from
your own copy of the game.

## What you need

- Linux or WSL (Windows Subsystem for Linux), with Python 3.8+, CMake 3.16+ and `make`.
- [VitaSDK](https://vitasdk.org), with `$VITASDK` set and `$VITASDK/bin` on the `PATH`.
- vitaShaRK and SceShaccCgExt installed into VitaSDK (the versions are listed in `THIRD_PARTY_NOTICES.md`).
- The `wpr` folder made by the extractor (see the README).

## Steps

```sh
# 1. translate the game's program (a minute or so); writes src/gen/
python3 recompiler/regen.py wpr

# 2. build (the first time takes 10 to 15 minutes)
cmake -S vita -B vita/build
make -C vita/build -j6
```

The result is `vita/build/wpr.vpk`.

If you change which functions are hand-written (`LEAN(address)` in `src/native.cpp`, `src/rt.cpp` or `src/save.cpp`), run
`regen.py` again. To translate everything again, for example after changing `lean.py`, delete `src/gen/` first.

## LiveArea pictures

None are included. To add your own, put them in `vita/sce_sys/` (see the note there) before building.

## The recompiler's data files

`recompiler/functions.csv` lists where each of the game's functions starts and ends, and `library.txt` the library
functions that the runtime answers itself. They hold addresses and names, not game code.

`src/gen/` is listed in `.gitignore`. Never commit it, and run `python3 tools/check_repo.py` before you push.
