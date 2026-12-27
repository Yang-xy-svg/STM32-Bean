param([switch]$App, [string]$Java = 'C:\Program Files\Java\jdk-22\bin')
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    gcc -std=c11 -Wall -Wextra -Werror -O2 -I../../Common -I../../BeanU585/src test.c test_a4.c ../main/a4.c ../../Common/protocol.c ../../BeanU585/src/recorder.c ../../BeanU585/src/ima.c ../../BeanU585/tests/ramdisk.c -DBEAN_TEST_DISK -I../../BeanU585/vendor/fatfs ../../BeanU585/vendor/fatfs/ff.c ../../BeanU585/vendor/fatfs/ffunicode.c -o test.exe
    if ($LASTEXITCODE) { throw 'gcc failed' }
    .\test.exe
    if ($LASTEXITCODE) { throw 'Protocol test failed' }
    if ($App) {
        $classes = (Resolve-Path '..\..\..\AudioAPP\app\build\intermediates\built_in_kotlinc\debug\compileDebugKotlin\classes').Path
        $stdlib = Get-ChildItem "$env:USERPROFILE\.gradle\caches\modules-2\files-2.1\org.jetbrains.kotlin\kotlin-stdlib" -Recurse -Filter '*.jar' |
            Where-Object Name -Match '^kotlin-stdlib-[\d.]+\.jar$' | Sort-Object Name -Descending | Select-Object -First 1
        if (!$stdlib) { throw 'Kotlin stdlib not found' }
        & "$Java\java.exe" -cp "$classes;$($stdlib.FullName)" AppInterop.java "$PSScriptRoot\test.exe"
        if ($LASTEXITCODE) { throw 'AudioAPP compatibility test failed' }
    }
} finally {
    Pop-Location
}
