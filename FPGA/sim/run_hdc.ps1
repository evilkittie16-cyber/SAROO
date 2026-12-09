# [HDC] Top-level hard disk controller test (tb_hdc.sv) in ModelSim ASE.
# SSMaster.v is copied with its declarations moved first (declfirst.py):
# ModelSim doesn't take the forward references Quartus allows.
$ms = 'C:\intelFPGA\20.1\modelsim_ase\win32aloem'
$env:PATH = "$ms;$env:PATH"
$sim = $PSScriptRoot
$rtl = Split-Path $sim
Push-Location $sim
try {
    $lib = 'work_hdc'
    if (-not (Test-Path $lib)) { & vlib $lib | Out-Null }
    New-Item -ItemType Directory -Force "$sim\hdc_src" | Out-Null
    python -I "$sim\declfirst.py" "$rtl\SSMaster.v" "$sim\hdc_src\SSMaster.v"
    if ($LASTEXITCODE -ne 0) { throw 'declfirst failed' }
    $files = 'tsdram.v', 'cacheblk.v', 'cachebus.v', 'memhub.v', 'abusmon.v', 'hdcram.v', 'cdcfifo.v', 'mainpll.v' | ForEach-Object { Join-Path $rtl $_ }
    $files += "$sim\hdc_src\SSMaster.v"
    $out = & vlog -work $lib -timescale 1ns/1ps @files 2>&1
    if ($LASTEXITCODE -ne 0) { $out; throw 'vlog RTL failed' }
    $out = & vlog -work $lib -sv "$sim\tb_hdc.sv" 2>&1
    if ($LASTEXITCODE -ne 0) { $out; throw 'vlog TB failed' }
    $log = & vsim -c -quiet -lib $lib -L altera_mf_ver tb -do 'run 200us; quit -f' 2>&1
    $log | Select-String 'ok |FAIL|RESULT|Error|Fatal' | ForEach-Object { $_.Line -replace '^# ', '' }
} finally { Pop-Location }
