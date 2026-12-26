[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$ProjectDir,

    [string]$OutputDir = "",

    [string]$RuntimeDir = "",

    [string]$BuildRoot = "",

    [string]$SdkRoot = ""
)

$ErrorActionPreference = "Stop"

if (-not $SdkRoot) {
    $SdkRoot = Split-Path -Parent $PSScriptRoot
}
$ProjectDir = (Resolve-Path -LiteralPath $ProjectDir).Path.TrimEnd('\')
$SdkRoot = (Resolve-Path -LiteralPath $SdkRoot).Path.TrimEnd('\')
$ProjectName = Split-Path -Leaf $ProjectDir
$SourceRoot = Join-Path $ProjectDir "src"
$ManifestPath = Join-Path $ProjectDir "manifest.json"

if (-not (Test-Path -LiteralPath $ManifestPath -PathType Leaf)) {
    throw "Missing manifest: $ManifestPath"
}
if (-not (Test-Path -LiteralPath $SourceRoot -PathType Container)) {
    throw "Missing source directory: $SourceRoot"
}

$Manifest = Get-Content -Raw -LiteralPath $ManifestPath | ConvertFrom-Json
if ($Manifest.name -ne $ProjectName) {
    throw "Manifest name '$($Manifest.name)' must match project folder '$ProjectName'."
}
if ($Manifest.type -ne "native") {
    throw "Manifest type must be 'native', got '$($Manifest.type)'."
}
if ($Manifest.platform -and $Manifest.platform -notin @("server", "universal")) {
    throw "Manifest platform '$($Manifest.platform)' is not loadable by a server mod."
}
if (-not $Manifest.entry -or [IO.Path]::GetFileName($Manifest.entry) -ne $Manifest.entry -or
    [IO.Path]::GetExtension($Manifest.entry) -ne ".dll") {
    throw "Manifest entry must be a plain DLL filename."
}

$IncludeRoot = Join-Path $SdkRoot "sdk\include"
$ImportLib = Join-Path $SdkRoot "sdk\LeviLamina.lib"
$LlRoot = Join-Path $SdkRoot "LeviLamina-src\LeviLamina-26.51.9"
$Prelink = Join-Path $SdkRoot "tools\prelink-v0.8.7\prelink.exe"
$BdsRuntimeData = Join-Path $SdkRoot "tools\bedrock-runtime-data-v26.51.1-server.12\bedrock_runtime_data"
foreach ($required in @($IncludeRoot, $ImportLib, $LlRoot, $Prelink, $BdsRuntimeData)) {
    if (-not (Test-Path -LiteralPath $required)) {
        throw "SDK component is missing: $required"
    }
}

if (-not $OutputDir) {
    $OutputDir = Join-Path $SdkRoot "smoke\bin\$ProjectName"
}
if (-not $BuildRoot) {
    $BuildRoot = Join-Path $SdkRoot "build"
}
$OutputDir = [IO.Path]::GetFullPath($OutputDir)
$BuildDir = Join-Path ([IO.Path]::GetFullPath($BuildRoot)) $ProjectName
New-Item -ItemType Directory -Force -Path $OutputDir, $BuildDir | Out-Null

# Load the Visual Studio x64 developer environment into this process only.
$VsWhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path -LiteralPath $VsWhere)) {
    throw "vswhere.exe was not found. Install Visual Studio Build Tools with Desktop development with C++."
}
$VsRoot = (& $VsWhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1)
if (-not $VsRoot) {
    throw "No Visual Studio C++ build tools installation was found."
}
$VcVars = Join-Path $VsRoot.Trim() "VC\Auxiliary\Build\vcvars64.bat"
if (-not (Test-Path -LiteralPath $VcVars)) {
    throw "vcvars64.bat was not found at $VcVars"
}
$EnvScript = Join-Path $BuildDir "load-vs-env.cmd"
@(
    "@echo off",
    "call `"$VcVars`" >nul",
    "if errorlevel 1 exit /b %errorlevel%",
    "set"
) | Set-Content -LiteralPath $EnvScript -Encoding Ascii
$VsEnv = & $env:ComSpec /d /c $EnvScript
if ($LASTEXITCODE -ne 0) {
    throw "Failed to initialize the Visual Studio x64 environment."
}
foreach ($line in $VsEnv) {
    if ($line -match '^([^=]+)=(.*)$') {
        Set-Item -Path ("Env:" + $Matches[1]) -Value $Matches[2]
    }
}

$Sources = @(Get-ChildItem -LiteralPath $SourceRoot -Recurse -Filter "*.cpp" -File)
if ($Sources.Count -eq 0) {
    throw "No .cpp sources found under $SourceRoot"
}

# These defines mirror the official xmake-repo levilamina package for server mods.
$CommonFlags = @(
    "/nologo", "/c", "/std:c++20", "/EHa", "/utf-8", "/MD", "/O2", "/Z7", "/DNDEBUG",
    "/D_HAS_CXX23=1", "/DNOMINMAX", "/DUNICODE", "/DLL_PLAT_S",
    "/DENTT_PACKED_PAGE=128", "/DENTT_SPARSE_PAGE=4096", "/DENTT_NO_MIXIN",
    "/I$SourceRoot", "/I$IncludeRoot",
    "/I$(Join-Path $LlRoot 'src')", "/I$(Join-Path $LlRoot 'src-server')"
)
$ProjectInclude = Join-Path $ProjectDir "include"
if (Test-Path -LiteralPath $ProjectInclude -PathType Container) {
    $CommonFlags += "/I$ProjectInclude"
}

$Objects = @()
foreach ($Source in $Sources) {
    $Relative = $Source.FullName.Substring($SourceRoot.Length).TrimStart('\')
    $ObjectName = ($Relative -replace '[\\/]', '_') + ".obj"
    $ObjectPath = Join-Path $BuildDir $ObjectName
    Write-Host "Compiling $Relative"
    & cl @CommonFlags "/Fo$ObjectPath" $Source.FullName
    if ($LASTEXITCODE -ne 0) {
        throw "Compilation failed for $($Source.FullName)"
    }
    $Objects += $ObjectPath
}

$DllPath = Join-Path $OutputDir $Manifest.entry
$PdbPath = [IO.Path]::ChangeExtension($DllPath, ".pdb")
$ImplibPath = [IO.Path]::ChangeExtension($DllPath, ".lib")

# Mirror the official LeviBuildScript linkrule: ask prelink to emit the BDS
# runtime API import library from our objects plus the LeviLamina import lib.
$PrelinkOut = Join-Path $BuildDir ".prelink"
$PrelinkLib = Join-Path $PrelinkOut "lib"
New-Item -ItemType Directory -Force -Path $PrelinkLib | Out-Null
Write-Host "Pre-linking with bedrock_runtime_data"
& $Prelink "server-windows-x64" $PrelinkOut $BdsRuntimeData @Objects $ImportLib
if ($LASTEXITCODE -ne 0) {
    throw "Prelink failed for $ProjectName"
}

Write-Host "Linking $($Manifest.entry)"
& link /nologo /DLL /MACHINE:X64 /DEBUG /DELAYLOAD:bedrock_runtime.dll /OPT:REF /OPT:ICF `
    "/OUT:$DllPath" "/IMPLIB:$ImplibPath" "/PDB:$PdbPath" "/LIBPATH:$PrelinkLib" `
    bedrock_runtime_api.lib delayimp.lib @Objects $ImportLib
if ($LASTEXITCODE -ne 0) {
    throw "Link failed for $ProjectName"
}
Copy-Item -LiteralPath $ManifestPath -Destination (Join-Path $OutputDir "manifest.json") -Force

if ($RuntimeDir) {
    $RuntimeDir = (Resolve-Path -LiteralPath $RuntimeDir).Path.TrimEnd('\')
    $PluginDir = Join-Path $RuntimeDir "plugins\$ProjectName"
    New-Item -ItemType Directory -Force -Path $PluginDir | Out-Null
    Copy-Item -LiteralPath $DllPath -Destination $PluginDir -Force
    Copy-Item -LiteralPath $ManifestPath -Destination $PluginDir -Force
    Write-Host "Staged $ProjectName into $PluginDir"
}

Write-Host "Built $DllPath"
