<p align="center"><img src="docs/icon.png" width="128" alt=""></p>

# GOD EATER 3 port (Android)

By **[klark231](https://github.com/klark231)**.

A native Android port of the console version of **GOD EATER 3**, from **your own copy** of the game. The game's own
ARM64 code runs directly on the device's CPU, while this project reimplements the parts of the console it talks to
(the NN SDK, NVN graphics on Vulkan, audio, input, file system). It is built on the same runtime as my
MH Stories 2 port ([klark231/mhs2-recomp](https://github.com/klark231/mhs2-recomp)), set up for GOD EATER 3.

> **Free, unofficial fan project.** Not affiliated with, endorsed or sponsored by the console maker or Bandai Namco.
> All trademarks belong to their owners. This repository contains **no game code and no game assets**. To use it you
> need a copy of the game that you bought, with its files extracted on your own console.

## Status

**Version 0.1 — first boot.** Every function the game's `main` imports from the SDK is implemented (659 of 659). It
has not run on a device yet: the first launches will show what still has to be done.

## What you need

- The game's **ExeFS** (`main`, `main.npdm`, `subsdk0`, `sdk`) with the update applied.
- The game's **RomFS** (the folder with `resource/` in it).

Pick both on the start screen; the app finds them in the folder you choose.

## Language and translation mods

The game has no language option: it follows the system's. **Settings → Display → Game language** picks one (System
follows your phone's); the game restarts to apply it.

Translation mods made of loose files (a `romfs/resource/...` or `resource/...` tree, such as Indonesian packs over the
English text, `resource/common/database/text/us/`) go in through **Settings → Mods → Import** as a .zip, .rar or .7z; the
game takes those files over the ones in its archives. Set Game language to the one the mod replaces (English for
`text/us/`).

Text mods made for the PC version (`resource/common/database/text/us/*_us.u16`, such as the Indonesian packs) name
files the Switch game doesn't ask for. Importing one converts it: each of its tables is matched to the Switch game's
table of that language by TextId and written into the game's archives (the import message says how many, and which
Game language to set). `tools/ge3_textmod.py` does the same on a PC or in Termux, to share a converted zip.

### Simplified Chinese

The game has no Simplified Chinese. `tools/ge3_simplified.py` makes a mod of it from the game's own Traditional
Chinese text (converted with OpenCC) and adds the Simplified characters its Traditional Chinese fonts lack, drawn from
Simplified Chinese fonts you give it (`--font`, matched by weight: the DFYuan GB fonts match the game's DFYuan B5
ones) or from Noto Sans SC (`--fallback`, or the phone's own). In Termux:

    pip install opencc-python-reimplemented fonttools
    python ge3_simplified.py "<romfs folder>" GE3_SimplifiedChinese.zip --font <W3> --font <W5> --font <W7> --fallback NotoSansSC-Regular.otf

Import the zip in Settings → Mods and set Game language to Traditional Chinese.

: `resource/pkhash/<8 hex digits>[.ext]` in a mod
takes the place of the entry with that key in the `.pkh` index (CRC-32/BZIP2 of the path the game asks for). The port
puts those files into the archive itself (a copy of its index pointing past the end of the `.pk`, read from
`<data>/pkhash/`), since the game looks some files up by hash alone.

## Reporting a problem

Settings → Debug → Bug report makes `ge3-report.zip` (log, settings and the shader cache list). Send that.

## Building

Pushes to `main` and `test` are built by GitHub Actions (`.github/workflows/build.yml`), signed with the
`RELEASE_KEYSTORE_B64` and `RELEASE_KS_PASS` secrets. Locally: `bash tools/setup.sh` then `bash tools/build_apk.sh`.

## License

See [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
