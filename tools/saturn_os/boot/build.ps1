# Builds BOOT@200000.BIN (jo engine's sh-elf GCC)
param([string]$Compiler = 'C:\Users\charl\Desktop\joengine-2026.1\Compiler\WINDOWS')
$env:PATH = "$Compiler\bin;$env:PATH"
Push-Location $PSScriptRoot
try {
    sh-elf-gcc -m2 -O2 -ffreestanding -fno-builtin -nostdlib -Wall -Wextra -I..\..\saroo_dev -c boot.c -o boot.o
    if ($LASTEXITCODE) { throw 'compile failed' }
    sh-elf-gcc -m2 -nostdlib -T boot.ld boot.o -lgcc -o boot.elf '-Wl,-Map=boot.map'
    if ($LASTEXITCODE) { throw 'link failed' }
    sh-elf-objcopy -O binary boot.elf 'BOOT@200000.BIN'
    if ($LASTEXITCODE) { throw 'objcopy failed' }
    "built BOOT@200000.BIN ({0} bytes)" -f (Get-Item 'BOOT@200000.BIN').Length
} finally { Pop-Location }
