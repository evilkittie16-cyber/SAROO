# [USB_LINK] Builds mcuusb.bin (USB serial for the SAROO STM32) with Keil's armclang.
# Output: Firm_MCU\USB\out\mcuusb.bin (+ .axf, .map). Run from anywhere.
$ErrorActionPreference = 'Stop'
$here  = $PSScriptRoot
$keil  = "$env:LOCALAPPDATA\Keil_v5\ARM\ARMCLANG\bin"
$packs = "$env:LOCALAPPDATA\Arm\Packs"
$inc   = @(
    "-I$here\..\inc",
    "-I$here\..\FatFS",
    "-I$packs\ARM\CMSIS\5.9.0\CMSIS\RTOS2\Include",
    "-I$packs\Keil\STM32H7xx_DFP\2.3.1\Drivers\CMSIS\Device\ST\STM32H7xx\Include",
    "-I$packs\ARM\CMSIS\5.9.0\CMSIS\Core\Include"
)
$out = "$here\out"
New-Item -ItemType Directory -Force $out | Out-Null

& "$keil\armclang.exe" --target=arm-arm-none-eabi -mcpu=cortex-m7 -mfpu=fpv5-d16 -mfloat-abi=hard -mthumb `
    -Oz -std=gnu11 -ffunction-sections -fno-zero-initialized-in-bss -Wall `
    -DSTM32H750xx @inc -c "$here\usb_cdc.c" -o "$out\usb_cdc.o"
if ($LASTEXITCODE) { throw "armclang failed" }

& "$keil\armlink.exe" --cpu=Cortex-M7.fp.dp --scatter="$here\usb.sct" --keep=usb_header `
    --no_startup --map --list="$out\mcuusb.map" --info=sizes,totals -o "$out\mcuusb.axf" "$out\usb_cdc.o"
if ($LASTEXITCODE) { throw "armlink failed" }

& "$keil\fromelf.exe" --bin -o "$out\mcuusb.bin" "$out\mcuusb.axf"
if ($LASTEXITCODE) { throw "fromelf failed" }
Get-Item "$out\mcuusb.bin" | Select-Object Name, Length
