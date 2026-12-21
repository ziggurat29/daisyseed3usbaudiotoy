This is functionally equivalent to the stock DaisyBootloader, it just contains
some stability fixes for which there are PRs not yet merged.  It is not
critical to use relative to the stock DaisyBootloader, it just avoids some
occasional flash failures.

dsy_bootloader_v6_4-intdfu-2000ms.hex

Built from https://github.com/ziggurat29/DaisyBootloader at commit
9ff7783df67c6b234a81d2052a47a4c772ef270c. `./flash.sh boot v6_4` writes it to
the MCU's internal flash.

daisyboot2-intdfu-2000ms.hex

A reimplementation of the Daisy bootloader, meant to behave the same as the one
above. `./flash.sh boot` writes it (the default). When debugging, the one above
may be less confounding.
