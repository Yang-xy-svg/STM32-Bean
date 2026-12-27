param([string]$Keil="C:\Keil_v5\ARM\ARMCLANG\bin",
      [string]$Cmsis="$PSScriptRoot\vendor\CMSIS")
$ErrorActionPreference="Stop"
Set-Location $PSScriptRoot
New-Item -ItemType Directory -Force build,Objects | Out-Null
function Invoke-ArmTool($Tool, $Options) {
    & (Join-Path $Keil "$Tool.exe") @Options
    if ($LASTEXITCODE) { throw "$Tool failed" }
}
$flags=@("--target=arm-arm-none-eabi","-mcpu=cortex-m33","-mfpu=fpv5-sp-d16","-mfloat-abi=hard","-std=gnu11","-O2","-g","-DNDEBUG","-fwrapv","-ffunction-sections","-Ivendor/fatfs","-Ivendor","-Ivendor/libfvad/include","-I$Cmsis","-Isrc","-I../Common")
$objects = @()
foreach ($src in (Get-ChildItem src,vendor/libfvad/src,vendor/fatfs,../Common/protocol.c -Recurse -Filter *.c -File)) {
    $obj="build/$($src.BaseName).o"
    Invoke-ArmTool armclang ($flags + @("-c",$src.FullName,"-o",$obj))
    $objects += $obj
}
Invoke-ArmTool armlink (@("--scatter=u585.sct","--entry=Reset_Handler","--map","--list=build/bean.map","--info=sizes","-o","build/bean.axf") + $objects)
Invoke-ArmTool fromelf @("--i32combined","--output=Objects/BeanU585.hex","build/bean.axf")
Get-Item Objects/BeanU585.hex
