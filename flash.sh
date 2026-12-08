#!/usr/bin/env bash
# Put build/ds3opl3.bin where the Daisy bootloader looks for it: QSPI flash at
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
#   ./flash.sh boot     (re)write the Daisy bootloader itself to internal flash.
set -euo pipefail

root="$(cd "$(dirname "$0")" && pwd -W 2>/dev/null || pwd)"
cube="${CUBEPROG_DIR:-C:/Program Files/STMicroelectronics/STM32Cube/STM32CubeProgrammer/bin}"
cli="$cube/STM32_Programmer_CLI.exe"
loader="$cube/ExternalLoader/IS25LP064A_DaisySeed3.stldr"
dfu="${DFU_UTIL:-$root/local/bin/dfu-util/dfu-util-0.11-binaries/win64/dfu-util.exe}"
bin="$root/build/ds3opl3.bin"
boot="$root/3rdpty/libDaisy/core/dsy_bootloader_v6_4-intdfu-2000ms.bin"
app_addr=0x90040000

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
boot) "$cli" -c port=SWD mode=HOTPLUG -w "$boot" 0x08000000 -v -rst ;;
*)    echo "usage: $0 [swd|dfu|boot]" >&2; exit 2 ;;
esac
