# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

sd2snes / FXPAK (Pro) is an SD card based SNES flash cartridge. The repo holds everything on the cartridge: MCU firmware (C), FPGA cores (Verilog), the SNES menu ROM (65816 assembly), CIC/PIC code and PCBs.

## Build

There is no linter or CI, and only the SNESAMP player has host tests (`src/mad/test`, `verilog/sd2snes_snesamp/sim`). Everything else is checked by building and by running on hardware.

```sh
make -C utils            # host tools (bin2c, sneschksum, genbsxpage, ...), needed by snes/ and src/
make -C src/utils        # genhdr and lpcchksum, needed by src/

make -C snes             # menu ROM -> menu.bin and m3nu.bin (identical copies)
make -C src CONFIG=config-mk2         # -> src/obj-mk2/firmware.img
make -C src CONFIG=config-mk3         # -> src/obj-mk3/firmware.im3
make -C src CONFIG=config-mk3-stm32   # -> src/obj-mk3-stm32/firmware.stm

make -C verilog/sd2snes_<core> mk2    # Xilinx ISE 14.7 -> fpga_<core>.bit
make -C verilog/sd2snes_<core> mk3    # Intel Quartus   -> fpga_<core>.bi3

make                     # everything (all FPGA cores included), then release/v<version>/ and its zip
make build               # mini cores, menu and the three firmwares
make release             # only packages what is already built
```

- `src/` needs `arm-none-eabi-gcc`, `gawk`, `exomizer` and the built `verilog/sd2snes_mini` bitstream (`CONFIG_CFGWARE`), which is embedded in the firmware. So the FPGA tools, or an existing mini bitstream, are needed even for a firmware-only build.
- `snes/` needs `64tass` >= 1.60.3243. `snes/boot`, `snes/tests` and `snes/msu1` are separate ROMs built with `snescom`/`sneslink`. The snescom, RLE and `sd2snes.xise` parts of `src/README` are outdated.
- `V=1` shows the compiler commands. The version is `RELEASE_VERSION` in `src/VERSION`; override it with `VERSION=...` (`VERSION=*` uses a timestamp).
- Firmware is compiled with `-Wall -Werror`. A change to shared code should build for all three configs.
- `make -C src CONFIG=... program INTERFACE=...` flashes over JTAG with OpenOCD (`INTERFACE=bmp`: Black Magic Probe). Normally the files are copied to `/sd2snes/` on the SD card and the bootloader (`src/bootldr`) flashes the firmware from there.
- FPGA tool paths go in the untracked `verilog/settings.local.mk` (see `settings.local.mk.sample`). A build aborts if timing isn't met; `IGNORE_TIMING=1` overrides that.
- `src/tests` is a standalone hardware diagnostic firmware with its own copies of the sources and its own `VERSION`, not a test suite for `src/`. It uses the `sd2snes_test` core. `snes/tests` is a SNES ROM.

## Hardware variants

| | Mk.II | Mk.III / Pro Rev.A-C | Pro Rev.D |
| --- | --- | --- | --- |
| Config | `config-mk2` | `config-mk3` | `config-mk3-stm32` |
| MCU | LPC1754 | LPC1756 | STM32F401 |
| FPGA | Xilinx (`.bit`) | Intel (`.bi3`) | Intel (`.bi3`) |

`src/config-*` files are both make includes and the source of `autoconf.h` (through `conf2h.awk`): pin assignments, GPIO macros, clocks and the `DEBUG_*` switches are there. MCU specific drivers are in `src/lpc175x` and `src/stm32f4xx`, with the same file names and interfaces; everything else in `src/` is shared. Mk.II has only 128 KB of flash and the smaller FPGA, so size matters there.

In Verilog, the project files define the macro `MK2` or `MK3`. Each core's `config.vh` switches features by it, since some don't fit on the Mk.II.

## How the parts work together

The MCU has no direct access to the SNES bus. The FPGA sits between the SNES, the cartridge memory and the MCU:

- **MCU to FPGA:** SPI commands, `FPGA_CMD_*` in `src/fpga_spi.h`, decoded in each core's own `mcu_cmd.v`. ROM data can go from the SD card straight to cartridge memory without passing through the MCU (SD DMA: `sd_offload` in the firmware, `verilog/common/sd_dma.v`).
- **MCU to SNES:** a small block RAM at SNES `$2A00-$2DFF` (`snescmd_buf`) holds the command and parameter mailbox and the in-game hook code. Larger data (directory listings, config, cheats, skins, savestates) goes through cartridge memory at fixed `SRAM_*` addresses.
- **FPGA cores:** one core per special chip, loaded at runtime from the SD card. `smc_id()` in `src/smc.c` picks the core from the ROM header (`romprops.fpga_conf`; NULL means `base`), and `load_rom()` in `src/memory.c` reconfigures the FPGA. `mini` is the boot core embedded in the firmware, enough to show boot messages before the SD card is read. `snesamp` (Mk.III only) plays samples that the MCU sends, for the music player in `src/snesamp.c`. `sgb_msu` is a Mk.II-only variant of `sgb`, built from the same sources, for SGB games with MSU-1.

`main()` in `src/main.c` is the overall flow: load the base core and the menu, serve menu commands (`menu_main_loop()` and the `SNES_CMD_*` switch) until a game is loaded, then run the game loop, or `msu1_loop()` for MSU-1 games, until a reset to the menu. USB is polled from these loops by `usbint_handler()` (`src/usbinterface.c`), so anything slow in them delays USB commands.

The menu is one assembly unit: `snes/rom.asm` includes all other sources and checks section sizes with `.cerror`.

### Definitions kept in step by hand

Nothing checks these at build time; change both sides together:

- Command numbers, mailbox addresses and status values: `src/snes.h` and `snes/memmap.inc`
- Cartridge memory layout: `SRAM_*` in `src/memory.h` and `snes/memmap.inc`
- `cfg_t` in `src/cfg.h` (packed, copied to the menu as is) and the `CFG_*` offsets in `snes/memmap.inc`. Append new fields at the end. Same for `mcu_status_t`/`snes_status_t` and `ST_*`.
- Cheat records: `cheat_record_t` in `src/cheat.h` and `CHEAT_REC_*` in `snes/memmap.inc`
- SNESAMP: the addresses in `src/snesamp.h` and the player ROM, `bin/snesamp.bin`. The ROM's source is in its own repository (snesamp, `rom/src/data_msu.s`); the file here is a copy of its `build/msu64.sfc`.
- SPI commands: `src/fpga_spi.h` and `mcu_cmd.v` of every core that has the command
- Conversion of old menus and themes to skins: `src/skinconv.c` and `www/themes/skinconv.js` must make the same skin

Many Verilog files (`main.v`, `address.v`, `cheat.v`, `msu.v`, ...) exist as a separate copy in each core, so a fix in one core often has to be ported to the others. Only `verilog/common` is shared.

## Generated files that are committed

- `src/snesboot.h`: the boot screen ROM. After changing `snes/boot`, run `make -C snes/boot snesboot` and commit it. `EXO_WINDOW` must match in both Makefiles.
- `skins/*.skin`: made by `python3 skins/mkskins.py [name...]`
- `www/themes/skineditor/defaultskin.js` and `screens.js`: made from a menu build with `utils/mkdefaultskin.js` and `utils/mkskinscreens.js` when the built-in skin or the menu's screens change (see `www/themes/skineditor/README.md`)
- `snes/skin/*.chr` and `buttons.asm`: `font.py` makes the font and button files

The skin format is documented in `snes/skin-format.md`. The skin editor is plain JavaScript without a build step.

## FPGA changes

Any RTL change moves the fit, so the placement seed is picked again and committed, usually as its own commit: `SEED` in `main.qsf` (Mk.III), "Starting Placer Cost Table" (Map and Par) in the `.xise` (Mk.II). `make mk2s` runs SmartXplorer over many cost tables and writes the winner to the `.xise`.

## Conventions

- `.gitignore` covers many common extensions (`*.txt`, `*.html`, `*.png`, `*.pdf`, `*.bin`, ... and `docs/`; `www/` is exempt). New files of these types need `git add -f`.
- Commit titles start with the area: `Firmware:`, `Menu:`, `FPGA: <core>:`, `USB:`, `Skin editor:`, `Diag:`, `Build:`.
- User-visible changes go in `CHANGELOG` under "Unreleased", tagged `[All]`, `[Mk2]` or `[Pro]`, with fixes under `fixes:`.
- `mk1-src` is the old Mk.I (AVR) firmware. The menu's savestate handler is `snes/savestate.asm`; the `.asm` files in `savestate/` are an older version, and only the `.yml` files there are released.
