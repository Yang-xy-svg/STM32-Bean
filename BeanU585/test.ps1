param([string]$Pcm)
$ErrorActionPreference="Stop"
Set-Location $PSScriptRoot
New-Item -ItemType Directory -Force build | Out-Null
$src=(Get-ChildItem vendor/libfvad/src -Recurse -Filter *.c).FullName
& gcc -std=c11 -O2 -Wall -Wextra -Werror -fwrapv -Isrc -I../Common -Ivendor/libfvad/include tests/test.c src/detector.c src/recorder.c src/power.c src/ima.c tests/ramdisk.c vendor/fatfs/ff.c vendor/fatfs/ffunicode.c -Ivendor/fatfs -DBEAN_TEST_DISK ../Common/protocol.c @src -lm -o build/test.exe
if ($LASTEXITCODE) { throw "Compilation failed" }
if ($Pcm) { & ./build/test.exe $Pcm } else { & ./build/test.exe }
if ($LASTEXITCODE) { throw "Tests failed" }
