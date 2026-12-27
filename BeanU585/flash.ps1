param([switch]$CheckOnly, [string]$OpenOcd)
$ErrorActionPreference="Stop"
Set-Location $PSScriptRoot
if (!$OpenOcd) {
    $cmd=Get-Command openocd.exe -ErrorAction SilentlyContinue
    if ($cmd) { $OpenOcd=$cmd.Source }
    else {
        $OpenOcd=(Get-ChildItem "C:\Espressif\tools\openocd-esp32" -Recurse -Filter openocd.exe |
                  Select-Object -First 1).FullName
    }
}
if (!$OpenOcd) { throw "Set -OpenOcd to the path of openocd.exe" }
$action="program Objects/BeanU585.hex verify reset exit"
if ($CheckOnly) { $action="shutdown" }
elseif (!(Test-Path Objects/BeanU585.hex)) { throw "Build BeanU585.uvprojx or run build.ps1 first" }
& $OpenOcd -f interface/cmsis-dap.cfg -c "transport select swd" -f target/stm32u5x.cfg -c "adapter speed 1000" -c $action
if ($LASTEXITCODE) { throw "OpenOCD failed" }
