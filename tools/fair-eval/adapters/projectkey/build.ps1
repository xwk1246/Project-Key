# Builds projectkey.exe, the corpus-evaluator adapter (tools\corpus-evaluator\adapters\projectkey.cpp), from a Project Key
# checkout's core\engine with MSVC. McBopomofo's engine objects and headers come from -Windows (a platforms\windows folder
# where build.ps1 has run), which must have been built from the same MCBOPOMOFO_COMMIT as the checkout.
# Usage: build.ps1 -Checkout <Project Key checkout> -Out <directory> [-Windows <platforms\windows with build\>]
param([Parameter(Mandatory)][string]$Checkout, [Parameter(Mandatory)][string]$Out,
      [string]$Windows = (Resolve-Path "$PSScriptRoot\..\..\..\..\platforms\windows").Path)
$ErrorActionPreference = 'Stop'
$Checkout = (Resolve-Path $Checkout).Path
$pin = (Get-Content "$Checkout\MCBOPOMOFO_COMMIT").Trim()
$built = (Get-Content "$Windows\..\..\MCBOPOMOFO_COMMIT").Trim()
if ($pin -ne $built) { throw "McBopomofo $built in $Windows, checkout wants $pin" }
$vc = Get-ChildItem 'C:\Program Files\Microsoft Visual Studio\*\*\VC\Auxiliary\Build\vcvars64.bat' | Select-Object -Last 1
cmd /c "`"$($vc.FullName)`" >nul && set" | ForEach-Object { if ($_ -match '^([^=]+)=(.*)$') { Set-Item "env:$($Matches[1])" $Matches[2] } }
$obj = New-Item -ItemType Directory -Force "$Out\obj-projectkey"
$core = "$Checkout\core\engine"
$src = Get-ChildItem "$core\engines", "$core\model" -Recurse -Filter *.cpp | ForEach-Object FullName
$mcb = Get-ChildItem "$Windows\build\obj\mcbopomofo\*.obj" | ForEach-Object FullName
cl.exe /nologo /std:c++20 /utf-8 /EHsc /O2 /MT /permissive- /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN `
  "/I$Checkout\platforms\windows\compat" "/I$Windows\build\mcbopomofo\Source\Engine" "/I$core" `
  "$Checkout\tools\corpus-evaluator\adapters\projectkey.cpp" @src @mcb "/Fo$obj\" "/Fe$Out\projectkey.exe" | Select-Object -Last 15
if ($LASTEXITCODE) { throw 'cl.exe failed' }
"built $Out\projectkey.exe from $(git -C $Checkout rev-parse --short HEAD)"
