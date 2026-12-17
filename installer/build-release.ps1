# Builds a release from the current build into installer\dist:
#   GT4-ReGPU-Setup-<name>.exe  the installer (first installs)
#   GT4-<version>-patch.zip     the update the launcher's Updates tab downloads and unpacks over an install
#   GT4-SpecII-<version>.zip   gt4pc-specii.exe, which the launcher's Spec II tab downloads
#   GT4-ReGPU-Linux-<version>.tar.gz  the same game for Linux (Proton), with the launcher built for Linux (tools/make_linux.py)
#   SHA256SUMS.txt
# Usage: installer\build-release.ps1 [-Name 0.1.0-beta] [-Exe32 <32-bit gt4pc.exe>]
# gt4pc.exe is the 64-bit game (build64.cmd); the 32-bit build of the same commit goes beside it as gt4pc-x86.exe, the
# launcher's fallback (Graphics, 32-bit game): build it in a second tree with GT4_ARCH=x86 and pass it as -Exe32.
# The OpenXR loaders: third_party\openxr\bin\openxr_loader.dll (32-bit) goes in as openxr_loader32.dll, and
# third_party\openxr\bin64\openxr_loader.dll (64-bit) as openxr_loader.dll when it is there (without it VR runs start
# the 32-bit game).
# The version is gt4pc.exe's (project(gt4pc VERSION ...) in CMakeLists.txt): raise it there for each release, rebuild,
# then run this. The launcher updates when a release's version is newer than the installed gt4pc.exe's.
# Nothing from the game goes in: the port's own files only (the installer asks for the user's disc image).
param([string]$Name = "", [string]$Exe32 = "", [string]$SpecII = "")
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root "build\Release\gt4pc.exe"
if (-not (Test-Path $exe)) { throw "No build\Release\gt4pc.exe: build it first (build.cmd Release)." }
$Version = (Get-Item $exe).VersionInfo.ProductVersion.Trim()
if (-not $Name) { $Name = $Version }
if (-not $Name.StartsWith($Version)) { throw "-Name $Name doesn't start with gt4pc.exe's version $Version." }
function Get-Machine($file) { $b = [IO.File]::ReadAllBytes($file); [BitConverter]::ToUInt16($b, [BitConverter]::ToInt32($b, 0x3C) + 4) }
if ((Get-Machine $exe) -ne 0x8664) { throw "build\Release\gt4pc.exe is not the 64-bit game: build it with build64.cmd." }
if (-not $Exe32 -or -not (Test-Path $Exe32)) { throw "No 32-bit game: pass -Exe32 (the same commit built with GT4_ARCH=x86)." }
if ((Get-Machine $Exe32) -ne 0x14C) { throw "$Exe32 is not a 32-bit build." }
$v32 = (Get-Item $Exe32).VersionInfo.ProductVersion.Trim()
if ($v32 -ne $Version) { throw "$Exe32 is version $v32, gt4pc.exe ${Version}: build both from the same commit." }
$xr64 = Join-Path $root "third_party\openxr\bin64\openxr_loader.dll"

$payload = Join-Path $PSScriptRoot "payload"
$dist = Join-Path $PSScriptRoot "dist"
Remove-Item -Recurse -Force $payload -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force "$payload\fonts", "$payload\docs", $dist | Out-Null

Copy-Item $exe $payload
Copy-Item $Exe32 "$payload\gt4pc-x86.exe"
Copy-Item "$root\third_party\openxr\bin\openxr_loader.dll" "$payload\openxr_loader32.dll" # VR: the 32-bit game's loader
if (Test-Path $xr64) { Copy-Item $xr64 "$payload\openxr_loader.dll" } # the 64-bit game's (src/host/xr.cpp)
else { Write-Warning "No 64-bit OpenXR loader (third_party\openxr\bin64): VR runs will start the 32-bit game." }
Copy-Item "$root\assets\fonts\*" "$payload\fonts" -Recurse
Copy-Item "$root\README.md", "$root\LICENSE", "$root\gt4.ini.example", "$root\cameras.ini.example", "$root\docs\MODS.md" "$payload\docs"
Copy-Item "$root\third_party\silent-cheats\LICENSE" "$payload\docs\LICENSE-silent-cheats.txt" # the GT3 camera (MIT: the notice goes along)
Copy-Item "$root\src\hal\gt4r\LICENSE" "$payload\docs\LICENSE-gt4-revisited.txt" # mods that add cars (MIT: the notice goes along)
Copy-Item "$root\third_party\libchdr\NOTICE.txt" "$payload\docs\LICENSE-libchdr.txt" # CHD images (BSD: the notice goes along)
Copy-Item "$root\third_party\openxr\LICENSE" "$payload\docs\LICENSE-openxr.txt" # the OpenXR loader (Apache 2.0: the licence goes along)

# The launcher, self-contained (no .NET to install). A framework-dependent publish beside it says which of its files are
# the launcher's own: only those go in the patch (the .NET runtime files stay as the installer put them).
$proj = "$root\launcher\GT4Launcher\GT4Launcher.csproj"
dotnet publish $proj -c Release -o "$payload\launcher" -p:SelfContained=true --nologo -v q
if ($LASTEXITCODE -ne 0) { throw "dotnet publish (self-contained) failed with $LASTEXITCODE" }
$fd = Join-Path $env:TEMP "gt4-launcher-fd"
Remove-Item -Recurse -Force $fd -ErrorAction SilentlyContinue
dotnet publish $proj -c Release -o $fd -p:SelfContained=false --nologo -v q
if ($LASTEXITCODE -ne 0) { throw "dotnet publish (framework-dependent) failed with $LASTEXITCODE" }
Get-ChildItem "$payload\launcher" -Recurse -Filter *.pdb | Remove-Item
$own = Get-ChildItem $fd -Recurse -File | Where-Object Extension -ne ".pdb" | ForEach-Object { $_.FullName.Substring($fd.Length + 1) }
Remove-Item -Recurse -Force $fd

# The installer
$iscc = "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe"
& $iscc /Q "/DAppVersion=$Version" "/DAppVersionName=$Name" (Join-Path $PSScriptRoot "gt4.iss")
if ($LASTEXITCODE -ne 0) { throw "ISCC failed with $LASTEXITCODE" }
$setup = Join-Path $dist "GT4-ReGPU-Setup-$Name.exe"

# The patch: paths relative to the install folder (Updater.Apply unpacks it there)
$patch = Join-Path $dist "GT4-$Version-patch.zip"
Remove-Item $patch -ErrorAction SilentlyContinue
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$zip = [System.IO.Compression.ZipFile]::Open($patch, "Create")
try {
    $add = { param($file, $entry) [void][System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $file, $entry.Replace('\', '/'), "Optimal") }
    & $add "$payload\gt4pc.exe" "gt4pc.exe"
    & $add "$payload\gt4pc-x86.exe" "gt4pc-x86.exe"
    & $add "$payload\openxr_loader32.dll" "openxr_loader32.dll"
    if (Test-Path "$payload\openxr_loader.dll") { & $add "$payload\openxr_loader.dll" "openxr_loader.dll" }
    Get-ChildItem "$payload\fonts" -File | ForEach-Object { & $add $_.FullName "fonts/$($_.Name)" }
    Get-ChildItem "$payload\docs" -File | ForEach-Object { & $add $_.FullName $_.Name }
    foreach ($rel in $own) {
        $file = Join-Path "$payload\launcher" $rel
        if (Test-Path $file) { & $add $file "launcher/$rel" }
    }
}
finally { $zip.Dispose() }

# Spec II's game: gt4pc-specii.exe alone (the launcher's Spec II tab downloads it; the player's own disc supplies
# Spec II's code). Built with build\specii\build_specii.cmd, or -SpecII: an earlier release's build, carried unchanged.
# The zip is named by its own version, which the launcher (0.8.0 on) compares with the installed one.
$specExe = if ($SpecII) { $SpecII } else { Join-Path $root "build\Release\gt4pc-specii.exe" }
if (-not (Test-Path $specExe)) { throw "No ${specExe}: build it first (build\specii\build_specii.cmd) or pass -SpecII." }
$specVersion = (Get-Item $specExe).VersionInfo.ProductVersion.Trim()
if ($specVersion -ne $Version) { Write-Warning "gt4pc-specii.exe is version $specVersion (gt4pc.exe $Version): it goes in as GT4-SpecII-$specVersion.zip." }
$spec = Join-Path $dist "GT4-SpecII-$specVersion.zip"
Remove-Item $spec -ErrorAction SilentlyContinue
$zip = [System.IO.Compression.ZipFile]::Open($spec, "Create")
try { [void][System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $specExe, "gt4pc-specii.exe", "Optimal") }
finally { $zip.Dispose() }

# Linux: the 64-bit game from the payload, the launcher published for linux-x64, play.sh (tools/make_linux.py)
$linux = Join-Path $dist "GT4-ReGPU-Linux-$Version.tar.gz"
& py -3 (Join-Path $root "tools\make_linux.py") $Version
if ($LASTEXITCODE -ne 0 -or -not (Test-Path $linux)) { throw "The Linux package failed (tools\make_linux.py)." }

$sums = foreach ($f in $setup, $patch, $spec, $linux) { "{0}  {1}" -f (Get-FileHash $f -Algorithm SHA256).Hash.ToLower(), (Split-Path $f -Leaf) }
Set-Content -Path (Join-Path $dist "SHA256SUMS.txt") -Value $sums -Encoding ascii
Write-Host "Built $Name (version $Version):"
Get-ChildItem $setup, $patch, $spec, $linux | ForEach-Object { Write-Host ("  {0}  {1:N1} MB" -f $_.Name, ($_.Length / 1MB)) }
