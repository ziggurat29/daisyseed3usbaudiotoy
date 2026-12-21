#!/usr/bin/env bash
# Put build/ds3usbaudiotoy.bin where the Daisy bootloader looks for it: QSPI flash at
# 0x90040000. Runs on the HOST (STM32CubeProgrammer owns the USB devices).
#
#   ./flash.sh          over SWD (ST-LINK), through the Seed 3 external loader.
#                       Works whatever the board is doing; resets afterwards.
#   ./flash.sh dfu      over USB-C, through the Daisy bootloader's DFU, with
#                       dfu-util (local/bin/dfu-util). The bootloader only
#                       listens for ~2 s after reset, so this resets the board
#                       through the ST-LINK first and catches the window.
#   ./flash.sh dfu noreset   the same without an ST-LINK: reset the board by
#                       hand just before (or just after) starting this.
#   ./flash.sh boot     (re)write the Daisy bootloader itself to internal flash,
#                       from 3rdpty/bootloader (see its README): daisyboot2, a
#                       reimplementation meant to behave the same.
#   ./flash.sh boot v6_4     the stock bootloader (with fixes) instead: fewer
#                       variables when debugging.
#
# The no-bootloader image (`./build.sh nobl`, needs daisypack) goes to internal
# flash at 0x08000000 instead, and REPLACES the Daisy bootloader there. Put the
# bootloader back with `./flash.sh boot`. With no bootloader, the two routes
# above no longer start anything.
#
#   ./flash.sh nobl     over SWD (ST-LINK). No external loader needed.
#   ./flash.sh nobl dfu over USB-C, through the STM32's own ROM DFU bootloader,
#                       with dfu-util. Enter it by hand first: hold BOOT, tap
#                       RESET, release BOOT. No ST-LINK needed.
set -euo pipefail

root="$(cd "$(dirname "$0")" && pwd -W 2>/dev/null || pwd)"
cube="${CUBEPROG_DIR:-C:/Program Files/STMicroelectronics/STM32Cube/STM32CubeProgrammer/bin}"
cli="$cube/STM32_Programmer_CLI.exe"
loader="$cube/ExternalLoader/IS25LP064A_DaisySeed3.stldr"
dfu="${DFU_UTIL:-$root/local/bin/dfu-util/dfu-util-0.11-binaries/win64/dfu-util.exe}"
bin="$root/build/ds3usbaudiotoy.bin"
boot_daisyboot2="$root/3rdpty/bootloader/daisyboot2-intdfu-2000ms.hex"
boot_v6_4="$root/3rdpty/bootloader/dsy_bootloader_v6_4-intdfu-2000ms.hex"
nobl="$root/build/ds3usbaudiotoy-nobl.bin"
app_addr=0x90040000
int_addr=0x08000000

case "${1:-swd}" in
swd)  "$cli" -c port=SWD mode=UR reset=HWrst -el "$loader" -w "$bin" $app_addr -v -rst ;;
dfu)
	# STM32CubeProgrammer's own DFU cannot erase through the Daisy bootloader
	# ("failed to erase memory", measured 2026-12-07); dfu-util can.
	[ "${2:-}" = noreset ] || "$cli" -c port=SWD mode=HOTPLUG -rst >/dev/null 2>&1 &
	for _ in $(seq 25); do
		"$dfu" -l 2>/dev/null | grep -q 'df11' && break
		sleep 0.2
	done
	"$dfu" -a 0 -s $app_addr:leave -D "$bin" -d ,0483:df11
	;;
# An Intel HEX file carries its own addresses (0x08000000 on), so none is given.
boot)
	case "${2:-daisyboot2}" in
	daisyboot2) boot="$boot_daisyboot2" ;;
	v6_4)       boot="$boot_v6_4" ;;
	*) echo "usage: $0 boot [daisyboot2|v6_4]" >&2; exit 2 ;;
	esac
	# Under reset, as swd above: with the no-bootloader image running, a
	# hot-plug connection could not erase (measured 2026-12-20).
	"$cli" -c port=SWD mode=UR reset=HWrst -w "$boot" -v -rst
	;;
nobl)
	[ -f "$nobl" ] || { echo "no $nobl: build it with ./build.sh nobl" >&2; exit 1; }
	case "${2:-swd}" in
	swd) "$cli" -c port=SWD mode=UR reset=HWrst -w "$nobl" $int_addr -v -rst ;;
	dfu)
		# The ROM DFU and the Daisy bootloader are both 0483:df11. Only the ROM
		# offers an "Option Bytes" alt setting: insist on it, so this never
		# aims a write at 0x08000000 through the Daisy bootloader.
		echo "waiting for the STM32 ROM DFU (hold BOOT, tap RESET, release BOOT)..."
		for _ in $(seq 150); do
			"$dfu" -l 2>/dev/null | grep -q 'Option Bytes' && break
			sleep 0.2
		done
		"$dfu" -l 2>/dev/null | grep -q 'Option Bytes' || {
			echo "no STM32 ROM DFU found. dfu-util sees:" >&2
			"$dfu" -l >&2 || true
			exit 1
		}
		# On the leave request the ROM starts the app before it answers
		# dfu-util's last status poll, so dfu-util ends with "Error during
		# download get_status" (exit 74) after a good download (measured
		# 2026-12-20; the app came up). Judge by the download, not the exit.
		log="$(mktemp)"
		"$dfu" -a 0 -s $int_addr:leave -D "$nobl" -d ,0483:df11 2>&1 | tee "$log" || true
		grep -q 'File downloaded successfully' "$log" || { rm -f "$log"; exit 1; }
		rm -f "$log"
		;;
	*) echo "usage: $0 nobl [swd|dfu]" >&2; exit 2 ;;
	esac
	;;
*)    echo "usage: $0 [swd|dfu|boot [daisyboot2|v6_4]|nobl [swd|dfu]]" >&2; exit 2 ;;
esac
