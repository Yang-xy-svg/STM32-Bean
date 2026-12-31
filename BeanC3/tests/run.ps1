param([switch]$App, [switch]$Sync, [string]$AndroidJar, [string]$Java = 'C:\Program Files\Java\jdk-22\bin')
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    gcc -std=c11 -Wall -Wextra -Werror -O2 -I../../Common -I../../BeanU585/src test.c test_a4.c test_spi.c ../main/a4.c ../main/a4_sync.c ../../Common/protocol.c ../../BeanU585/src/recorder.c ../../BeanU585/src/power.c ../../BeanU585/src/ima.c ../../BeanU585/tests/ramdisk.c -DBEAN_TEST_DISK -I../../BeanU585/vendor/fatfs ../../BeanU585/vendor/fatfs/ff.c ../../BeanU585/vendor/fatfs/ffunicode.c -o test.exe
    if ($LASTEXITCODE) { throw 'gcc failed' }
    .\test.exe
    if ($LASTEXITCODE) { throw 'Protocol test failed' }
    gcc -std=c11 -Wall -Wextra -Werror -O2 -I../../Common -I../../BeanU585/src test_ble_open.c test_a4.c test_spi.c ../main/a4.c ../main/a4_sync.c ../../Common/protocol.c ../../BeanU585/src/recorder.c ../../BeanU585/src/power.c ../../BeanU585/src/ima.c ../../BeanU585/tests/ramdisk.c -DBEAN_TEST_DISK -DCONFIG_BEAN_BLE_TEST=1 -I../../BeanU585/vendor/fatfs ../../BeanU585/vendor/fatfs/ff.c ../../BeanU585/vendor/fatfs/ffunicode.c -o test_ble_open.exe
    if ($LASTEXITCODE) { throw 'BLE test profile compilation failed' }
    .\test_ble_open.exe
    if ($LASTEXITCODE) { throw 'BLE test profile failed' }
    if ($Sync) {
        $classes = Join-Path $PSScriptRoot '..\build\sync-tests'
        $sources = @('..\android\BeanReceiver.java','SyncInterop.java')
        if ($AndroidJar) {
            $sources += @('-classpath',$AndroidJar,'..\android\BeanWifiSync.java')
        }
        & "$Java\javac.exe" -encoding UTF-8 -d $classes @sources
        if ($LASTEXITCODE) { throw 'Sync client compile failed' }
        & "$Java\java.exe" -cp $classes SyncInterop "$PSScriptRoot\test.exe"
        if ($LASTEXITCODE) { throw 'Sync client interoperability failed' }
    }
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
