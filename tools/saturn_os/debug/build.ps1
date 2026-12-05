# Builds the game debugger (mon.bin) and the header the kernel embeds it from
# (../kernel/dbgmon.h). Run it before building the kernel when the debugger
# changes. Usage: build.ps1 [-Compiler <jo engine Compiler\WINDOWS>]
param([string]$Compiler = 'C:\Users\charl\Desktop\joengine-2026.8\Compiler\WINDOWS')
$ErrorActionPreference = 'Stop'
$env:PATH = "$Compiler\bin;$Compiler\sh-elf\bin;$env:PATH"
$src = $PSScriptRoot
Push-Location $src
try {
    New-Item -ItemType Directory -Force obj | Out-Null
    $flags = @('-m2', '-Os', '-Wall', '-Wextra', '-std=gnu99', '-ffreestanding', '-fno-builtin', '-fomit-frame-pointer')
    foreach ($o in 'crt.S', 'mon.c') {
        & sh-elf-gcc -c $o -o "obj/$([IO.Path]::GetFileNameWithoutExtension($o)).o" @flags
        if ($LASTEXITCODE -ne 0) { throw "compile $o failed" }
    }
    & sh-elf-gcc -nostdlib -nostartfiles -T mon.ld obj/crt.o obj/mon.o -lgcc -o obj/mon.elf '-Wl,-Map=obj/mon.map'
    if ($LASTEXITCODE -ne 0) { throw 'link failed' }
    & sh-elf-objcopy -O binary obj/mon.elf mon.bin
    if ($LASTEXITCODE -ne 0) { throw 'objcopy failed' }

    $map = Get-Content obj/mon.map
    $end = $map | Select-String '^\s+0x([0-9a-f]{8})\s+_mon_bss_end' | Select-Object -First 1
    $endAddr = [Convert]::ToUInt32($end.Matches[0].Groups[1].Value, 16)
    if ($endAddr -gt 0x023B0000) { throw ('the debugger ends at 0x{0:X8}, past the state buffer at 0x023B0000' -f $endAddr) }

    $bin = [IO.File]::ReadAllBytes("$src\mon.bin")
    $sb = New-Object Text.StringBuilder
    [void]$sb.Append("/* The game debugger (tools/saturn_os/debug, built by build.ps1): copied to CS0 0x22360000 */`n")
    [void]$sb.Append("#define DBGMON_SIZE $($bin.Length)`n")
    [void]$sb.Append("static const unsigned char dbgmon_bin[DBGMON_SIZE] __attribute__((aligned(4))) =`n{`n")
    for ($i = 0; $i -lt $bin.Length; $i += 16) {
        $n = [Math]::Min(16, $bin.Length - $i)
        $line = ($bin[$i..($i + $n - 1)] | ForEach-Object { '0x{0:X2}' -f $_ }) -join ', '
        [void]$sb.Append("    $line,`n")
    }
    [void]$sb.Append("};`n")
    [IO.File]::WriteAllText((Join-Path $src '..\kernel\dbgmon.h'), $sb.ToString())
    'debugger: {0} bytes, ends at 0x{1:X8} with its BSS' -f $bin.Length, $endAddr
} finally { Pop-Location }
