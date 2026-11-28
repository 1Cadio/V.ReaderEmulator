# V.Reader Emulator

An emulator for the **VTech V.Reader** animated e-book system, for Windows.

It emulates the console's hardware (Nuvoton W55VA91 SoC with an ARM926EJ-S CPU)
and runs VTech's **original, unmodified firmware**: the Linux 2.6.17 kernel, the
GNAND flash driver, the Flash Lite player (`saplayer`) and the V.Reader system
menu, plus books from **cartridges**.

The repository includes the V.Reader firmware files from VTech's public GPL
source release in `firmware/`, so it works out of the box. No cartridges are
included.

## Features

- ARMv5TE CPU core (ARM + Thumb + DSP instructions), CP15, MMU with software TLB
- W55VA91 peripherals: interrupt controller, timers, GPIO keypad matrix,
  ADC (touch screen and battery), LCD controller + GDMA, audio DAC, NAND controller
- Internal 128 MB NAND, automatically "flashed" from the official SD-card
  update image on first run (GNAND flash translation layer + FAT16 partitions)
- Cartridge support (raw ROM dumps with 528-byte pages, or plain FAT images)
- Sound, keyboard and mouse (touch screen) input, saved state of the console's memory
- Runs at full speed on modern PCs (idle detection skips the kernel's busy-wait loop)
- A single small `.exe` with no dependencies, built without the Windows SDK

## Getting started

1. Download `VReaderEmu-*-win64.zip` from the [Releases](https://github.com/1Cadio/v.reader/releases)
   page and extract it.
2. Run `VReaderEmu.exe`. On first start it installs the bundled `firmware\` folder
   into `vreader_data\nand.bin` (takes under a second) and boots.

Keep `VReaderEmu.exe` next to the `firmware` folder. Without that folder it falls
back to looking for VTech's `vreader_sd.tar.gz` / `vreader_sd.bin` SD update image,
and asks you to pick it if it can't find one. **Console > Reinstall firmware**
starts over with a fresh internal NAND.

### Cartridges

Use **Console > Insert cartridge...** (Ctrl+O), or drag a cartridge `.bin` onto
the window. The last cartridge is re-inserted automatically next time. Click a
book on the main menu to open it.

Accepted formats:
- raw ROM dumps: 512-byte sectors each followed by 16 spare bytes (e.g. 69,206,016 bytes)
- plain FAT16 images of the cartridge contents

## Controls

| PC key | V.Reader |
|---|---|
| Arrow keys | D-pad |
| Enter | OK |
| Esc | Exit |
| Home | Home |
| F1 | Help |
| + / - | Volume |
| Page Up / Page Down | Previous / Next |
| F5 / F6 | Play-pause / Repeat |
| End | Power button |
| A-Z, 0-9, Space, Backspace | Keyboard |
| Mouse | Touch screen |
| F11 | Pause emulation |
| Hold Tab | Fast forward |
| Alt+Enter | Fullscreen on/off |

### Window size

The window opens at 1x (480×272) the first time and has a fixed size, so the
picture always fills it with no black bars. Pick 1x–4x under **View > Size**. The
choice is remembered (`vreader_data\view.txt`). **View > Fullscreen** (Alt+Enter)
fills the monitor while keeping the V.Reader's aspect ratio.

## Building

Everything is cross-compiled with LLVM. No Visual Studio and no Windows SDK are
needed. The few Win32/msvcrt functions used are declared in `src/win32.h` and
`src/common.h`, and import libraries are generated from `winlib/*.def`.

```sh
./build_win.sh      # -> build/VReaderEmu.exe  (needs clang, lld-link, llvm-dlltool)
make                # -> build/vrhead          (headless Linux test harness)
```

On Windows, install LLVM (`winget install LLVM.LLVM`) and run:

```powershell
powershell -ExecutionPolicy Bypass -File build_win.ps1   # -> build\VReaderEmu.exe
```

Pushing a tag like `v1.1` makes GitHub Actions build the exe and publish
`VReaderEmu-<tag>-win64.zip` (exe + `firmware\` + README) as a release.

The headless harness boots the firmware and writes screenshots (`screenNN.ppm`).
Useful environment variables: `SYS=1` (syscall trace), `EXC=1` (exception trace),
`CART=path` (insert a cartridge), `KEYS="55:61,60:0d,62:T200/120"` (timed key presses
or touches), `RESET=1` (test a console reset).

```sh
build/vrhead firmware 60                 # emulate 60 seconds from the bundled firmware
build/vrhead path/to/vreader_sd.bin 60   # or from the SD update image
```

## How it works

| File | Purpose |
|---|---|
| `src/arm.c` | ARM926EJ-S interpreter, CP15, MMU, exceptions |
| `src/soc.c` | W55VA91 bus and peripherals |
| `src/fmi.c` | NAND controller, on-board NAND and cartridge chips |
| `src/apu.c` | Audio DAC with DMA ring buffer and resampling |
| `src/install.c` | Builds the GNAND-formatted internal NAND from `firmware/` or the SD image |
| `firmware/` | VTech firmware files, packaged next to the exe in releases (`nand1-1`, `nand1-2`, `Loader/UniqueKey.bin`) |
| `src/cart.c` | Repacks cartridge contents into a GNAND-formatted NAND card |
| `src/fatfs.c` | FAT reader/writer used by the installers |
| `src/machine.c` | High-level boot (replaces the boot ROM and loaders) |
| `src/plat_win.c` | Win32 front end (GDI video, waveOut audio, menus) |
| `tools/gnand_dump.py` | Inspects the GNAND structures in a `nand.bin` |

Notes on the boot process:

- The boot ROM and the NAND/FAT loaders are not emulated. `linux_kernel.bin` is
  loaded at physical address 0 and started with machine ID 1860.
- The bootloader normally copies the device key block (`UniqueKey.bin`) into
  internal SRAM at `0xFFE76000`, where `lmaid` reads the AES keys for the
  encrypted system menu and books. The emulator does the same.
- The PLL is preset to 192 MHz like the real loader does. The audio driver
  derives its sample rate from it.
- The firmware only mounts writable NAND cards (Macronix mask-ROM IDs are
  write-protected and fail to mount read-write). So a cartridge is presented as
  a 64 MB small-page NAND whose contents are laid out in GNAND format at insert time.

## Disclaimer

This project is not affiliated with or endorsed by VTech. V.Reader is a trademark
of VTech. The firmware in `firmware/` comes from VTech's public GPL source release.
Cartridge images are not included; use dumps of cartridges you own.
