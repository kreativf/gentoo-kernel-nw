# Linux for the Sharp PC-Z1 NetWalker

This repo is a Linux 6.18 kernel for the **Sharp PC-Z1 NetWalker** (2009): a pocket computer with a Freescale i.MX515 (one Cortex-A8 at 800 MHz), 512 MB RAM, a 5" 1024×600 touchscreen and a keyboard.

It's gentoo-sources 6.18.54 plus about 45 patches: a board device tree, drivers for the NetWalker's own parts, fixes for the KS7010 Wi-Fi driver (revived from staging), and Sharp's NAND layout. It runs a current Gentoo userland as a daily-use system: an X desktop with GPU acceleration, hardware video decoding, Wi-Fi, suspend and battery reporting.

All work is on the **`netwalker`** branch. The first commit is the unchanged gentoo-sources tree, so `git log 0c41179cc..` shows every NetWalker change.

> This file lives in `.github/` so GitHub shows it in place of the kernel's own `README`, which is unchanged.

## Hardware support

| Area | State | Notes |
|---|---|---|
| Display | works | imx-drm parallel display, 1024×600, lvds666 |
| Backlight | works | PWM |
| Keyboard | works | USB HID (04dd:92e7). Fn keys come through hidraw and are handled in user space |
| Touch keys | works | CAP1014 on I2C1 (`drivers/input/keyboard/cap1014.c`): Home, WWW, Mail, Star (`KEY_F24`) |
| Optical pointer | works | OJ6SH-T25 on SPI with buttons (`drivers/input/mouse/oj6sh.c`). Optional wheel mode via sysfs `wheel_mode` |
| Touchscreen | works | 5" resistive panel on the MC13892 touch ADC (`mc13783_ts` extended for the MC13892). Sharp's calibration, 1024×600 absolute, about 30 samples/s, pen-down interrupt, idle when closed or inhibited |
| SD card | works | ESDHC1, card-detect active low. Uses SDMA rather than ADMA2 (ADMA errors hung the card). 50 MHz (41.56 MHz actual), about 15.7 MB/s |
| Wi-Fi | works | KS7010 SDIO on ESDHC2: staging driver re-added from v6.11 with about 12 fixes. WPA2 works. **PIO only** (ADMA on esdhc2 corrupts memory), about 4.5 MB/s |
| Bluetooth | works | ST Micro HCI on UART3 (no SDMA), rfkill-gpio. Needs `hciattach` from user space |
| Audio | works | SGTL5000 via simple-audio-card, speaker amp, headphone detect. Sound stops after deep suspend, see [Known issues](#known-issues) |
| USB | works | both ports. Port 2 = ULPI PHY + USB2514 hub; it needs an unbind and rebind across suspend |
| Battery / charger | works | `drivers/power/supply/netwalker_battery.c`: MC13892 ADC + bq24105 STAT, BAT_AC2 power path |
| Power-off | works | via the MC13892 power gates, as in Sharp's kernel |
| cpufreq | works | 160/400/800 MHz with core-voltage scaling as in the vendor DVFS (SW1 1.0/1.1 V) |
| Suspend | works | s2idle and deep. The KS7010 stays powered across suspend |
| Video decoding | works | `coda` VPU (CodaHx4): fixes so FFmpeg works, plus a frame layout for zero-copy import into the GPU. 360p at about 97 fps, 720p at about 42 fps, bit-exact |
| GPU | works | Adreno 200 (Z430) via `msm` a2xx, 166 MHz; Mesa (kmsro) and glamor on top |
| NAND | works | 4 GiB MLC, Sharp's two-chip page striping (`mxc_nand`). Reads anywhere; program/erase only inside a window set in the DT |
| RTC | works | MC13892. `RTC_HCTOSYS` is off in the config; user space sets the clock |
| Camera, HDMI | n/a | the PC-Z1 has neither |

## Building

You need an `armv7a` hard-float cross toolchain. The installed kernel is about 3.4 MB (zImage + DTB), with Wi-Fi, Bluetooth, VPU, GPU, UBI and zram as modules.

**Exact configuration of the installed kernel:** `netwalker/config-6.18.54-netwalker-nw4`. It's trimmed to this board, with full PREEMPT and HZ 250, and no BPF syscall, io_uring, ftrace or kprobes.

```sh
O=../build/kernel
mkdir -p $O && cp netwalker/config-6.18.54-netwalker-nw4 $O/.config
make O=$O ARCH=arm CROSS_COMPILE=armv7a-unknown-linux-gnueabihf- olddefconfig
make O=$O ARCH=arm CROSS_COMPILE=armv7a-unknown-linux-gnueabihf- -j$(nproc) \
     zImage modules nxp/imx/imx51-sharp-netwalker.dtb
cat $O/arch/arm/boot/zImage \
    $O/arch/arm/boot/dts/nxp/imx/imx51-sharp-netwalker.dtb > zImage-netwalker
```

**From the fragments:** if you'd rather start from the defaults, use `imx_v6_v7_defconfig` plus the two fragments in `arch/arm/configs/`:
- `netwalker.config`: the board;
- `netwalker-wlan.config`: KS7010 Wi-Fi.

Board files:
- Device tree: `arch/arm/boot/dts/nxp/imx/imx51-sharp-netwalker.dts`.
- Config fragments: `arch/arm/configs/netwalker.config` and `netwalker-wlan.config`.

### Firmware (not included)

| File | Used by | Source |
|---|---|---|
| `ks7010sd.rom` | Wi-Fi | the stock Sharp system (`/lib/firmware`) |
| `vpu/vpu_fw_imx51.bin` | video decoder | NXP `firmware-imx`. **Version 1.4.50 only**: Sharp's 15.2.1 crashes the system, and the driver refuses other versions |
| `qcom/yamato_pm4.fw`, `qcom/yamato_pfp.fw` | GPU | linux-firmware |

## Booting

**From the SD card:** RedBoot, the NetWalker's bootloader in NOR flash, boots from the SD card when **L+R are held at power-on**. It reads `/boot/boot.conf` on the card's first partition, which must be **ext2**:

```
/boot/zImage-netwalker root=/dev/mmcblk0p2 rootfstype=ext4 rootwait ro console=tty1 regulator_ignore_unused panic=20
```

RedBoot needs an appended DTB.

**From NAND:** a normal power-on boots the kernel in the NAND "kernel" partition: the first 6 MiB, of which RedBoot loads 5 MiB. RedBoot passes the stock Ubuntu command line there, so a NAND kernel needs:
- `CONFIG_CMDLINE_FORCE` with your own command line;
- an embedded initramfs if it has to pick the root itself;
- a size **under 5 MiB**.

**Testing a new kernel:** `kexec` works and is the easiest way. Under kexec the kernel shows about 30 MB less RAM than on a normal boot.

## NAND

- **Chips:** two Samsung K9GAG08U0M (MLC, 4-bit ECC). Sharp stripes them: logical 8 KiB page *P* = page *P* of chip 0 + page *P* of chip 1, and a 1 MiB block = block *B* of both chips.
- **Driver:** `fsl,sharp-page-striping` turns this mode on in `mxc_nand`.
- **Bad blocks:** Sharp's on-flash BBT (blocks 4091–4094) is parsed read-only.
- **Write window:** program and erase happen only inside `fsl,sharp-striping-writable`. The driver refuses blocks ≥ 4091 and blocks the BBT marks bad, whatever the partition flags say.
- **Partitions:** `kernel` 0x0+0x600000, `rootfs` 0x600000+0xff500000, `bbt` 0xffb00000+0x400000 (read-only).
- **UBI:** mainline refuses MLC, so the stock UBIFS root isn't usable.

**Make a full NAND dump (`nanddump`) before writing anything.** The stock Ubuntu system can't be restored without one.

## Known issues

- **Sound stops after deep suspend.** After `mem` (deep) suspend, the SGTL5000 doesn't answer on I2C until the next full power-off (`Unable to sync registers`). The likely cause: in deep suspend the MC13892 goes to standby, and the bootloader's PMIC settings switch the codec supplies off there (VDIG, VVIDEO). s2idle isn't affected.
- **Don't change the I2C2 SCL pad.** It must stay push-pull (`0x40000001`): there's no pull-up on the board.
- **Wi-Fi is PIO only.** ADMA on esdhc2 corrupts memory.
- **NEON is broken on this silicon.** The NetWalker has i.MX51 rev 2.0 (Cortex-A8 r2p1), and NEON code can hang the CPU. Mainline's `mx51_neon_fixup` hides HWCAP_NEON, so leave it in. ASEDIS isn't implemented, so a program that uses NEON without checking HWCAP still runs and can hit the defect.
- **Early s2idle resume:** one `mc13xxx` SPI error was seen once, when the PMIC interrupt came before SPI had resumed. It was harmless.

## Changes, by area

- **Board:** device tree, power latch, cpufreq with voltage scaling, ramoops region, audio, Bluetooth, NAND partitions, SD speed and SDMA, touchscreen.
- **Input:** CAP1014 touch keys, OJ6SH optical joystick (with wheel mode), MC13892 touchscreen.
- **MFD / power:** MC13892 power-off through the PMIC power gates, ADC input buffer, battery and charger driver.
- **MTD:** Sharp page striping in `mxc_nand` (read, then program/erase inside the DT window), fix for a program-completion race.
- **Wi-Fi:** KS7010 re-added from v6.11. Fixes for probe races, DMA-safe rx buffers, queue accounting, scan and IE reporting, BSS requests, EAPOL ordering, and suspend.
- **Media:** coda changes so the i.MX51 decoder works with FFmpeg, plus a zero-copy frame layout.
- **DRM:** imx parallel-display selects `DRM_DISPLAY_HELPER`.

Sharp's original kernel (2.6.28) was the reference for the board details; the drivers here are new code for mainline.

## License

GPL-2.0, as the Linux kernel (see `COPYING`).
