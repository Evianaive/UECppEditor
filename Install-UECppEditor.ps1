# Copyright 2026 Evianaive
# SPDX-License-Identifier: Apache-2.0
# Run from <Project>/Plugins/UECppEditor with this project's Editor closed.
[CmdletBinding()]
param(
    [string]$EngineRoot,
    [string]$EditorTarget,
    [switch]$WithClice,
    [string]$CliceZip,
    [switch]$CliceOnly
)
$ErrorActionPreference = 'Stop'
$base = Get-Item -LiteralPath $PSScriptRoot
if ($base.Name -ne 'UECppEditor' -or $base.Parent.Name -ne 'Plugins' -or
    !(Test-Path -LiteralPath (Join-Path $base.FullName 'UECppEditor.uplugin') -PathType Leaf)) {
    throw 'Extract the UECppEditor folder under <project>\Plugins first.'
}
$root = $base.Parent.Parent.FullName
$projects = @(Get-ChildItem -LiteralPath $root -Filter '*.uproject' -File)
if ($projects.Count -ne 1) { throw 'Expected one .uproject next to the Plugins folder.' }
$project = $projects[0]
$details = Get-Content -LiteralPath $project.FullName -Raw -Encoding UTF8 | ConvertFrom-Json
if ($details.Plugins | Where-Object { $_.Name -eq 'UECppEditor' -and $_.Enabled -eq $false }) {
    throw 'This project explicitly disables UECppEditor. Enable the plugin in the project first.'
}
if (!$CliceOnly) {
    if (!$EngineRoot) {
        $association = [string]$details.EngineAssociation
        if ($association -match '^\d+\.\d+$') {
            $entry = Get-ItemProperty -LiteralPath "HKLM:\SOFTWARE\EpicGames\Unreal Engine\$association" -ErrorAction SilentlyContinue
            $EngineRoot = $entry.InstalledDirectory
        }
    }
    if (!$EngineRoot) { throw 'Specify -EngineRoot pointing at the folder containing Engine.' }
    $engine = Join-Path $EngineRoot 'Engine'
    $build = Join-Path $engine 'Build\BatchFiles\Build.bat'
    $version = Get-Content -LiteralPath (Join-Path $engine 'Build\Build.version') -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($version.MajorVersion -ne 5 -or $version.MinorVersion -ne 9 -or !(Test-Path -LiteralPath $build -PathType Leaf)) {
        throw 'This package targets UE 5.9 Win64.'
    }
    if (!$EditorTarget) { $EditorTarget = $project.BaseName + 'Editor' }
    if ($EditorTarget -notmatch '^[a-zA-Z_][a-zA-Z_0-9]*$') { throw 'Invalid editor target name.' }
    if (!(Test-Path -LiteralPath (Join-Path $root "Source\$EditorTarget.Target.cs") -PathType Leaf)) {
        throw 'Select your C++ editor target with -EditorTarget (without .Target.cs).'
    }
    & $build $EditorTarget Win64 Development "-Project=$($project.FullName)" -MaxParallelActions=4 -WaitMutex -NoHotReloadFromIDE
    if ($LASTEXITCODE -ne 0) { throw "UnrealBuildTool failed with exit code $LASTEXITCODE. Check its build log." }
    $bin = Join-Path $base.FullName 'Binaries\Win64'
    foreach ($part in 'Core', 'Slate', 'Editor') {
        if (!(Test-Path -LiteralPath (Join-Path $bin "UnrealEditor-CppEditor$part.dll") -PathType Leaf)) {
            throw 'The target did not build UECppEditor. Check your project and target plugin settings.'
        }
    }
}
if ($WithClice -or $CliceOnly -or $CliceZip) {
    $expected = '4c236c9aa107f52ecfe958a141690364bb225feb23c9b9d967cfa1911b47dedb'
    $url = 'https://github.com/clice-io/clice/releases/download/v1.0.0/clice-1.0.0.x86_64-w64-mingw32.zip'
    $thirdParty = Join-Path $base.FullName 'Binaries\ThirdParty'
    $install = Join-Path $thirdParty 'clice'
    if (Test-Path -LiteralPath $install) {
        if (!(Test-Path -LiteralPath (Join-Path $install 'bin\clice.exe') -PathType Leaf)) {
            throw "Incomplete clice installation at $install. Move it aside before retrying."
        }
        Write-Output "Keeping the existing clice installation at $install"
    } else {
        $stage = Join-Path $thirdParty ('.install-' + [guid]::NewGuid().ToString('N'))
        [void][System.IO.Directory]::CreateDirectory($stage)
        if (!$CliceZip) {
            $CliceZip = Join-Path $stage 'clice.zip'
            Write-Output "Downloading clice from $url"
            Invoke-WebRequest -Uri $url -OutFile $CliceZip -UseBasicParsing
        }
        if ((Get-FileHash -LiteralPath $CliceZip -Algorithm SHA256).Hash -ne $expected) {
            throw 'The archive does not match the upstream clice 1.0.0 x86_64 Win64 SHA-256. Nothing was installed from it.'
        }
        Expand-Archive -LiteralPath $CliceZip -DestinationPath $stage
        $content = Join-Path $stage 'clice'
        foreach ($part in 'bin\clice.exe', 'lib\clang', 'LICENSE') {
            if (!(Test-Path -LiteralPath (Join-Path $content $part))) { throw "Incomplete upstream archive: missing $part" }
        }
        if ((Get-Item -LiteralPath $content).FullName -ne [IO.Path]::GetFullPath($content) -or
            [IO.Path]::GetDirectoryName([IO.Path]::GetFullPath($install)) -ne $thirdParty) { throw 'Invalid destination.' }
        [IO.Directory]::Move($content, $install)
        $download = Join-Path $stage 'clice.zip'
        if ($CliceZip -eq $download) { Remove-Item -LiteralPath $download }
        [IO.Directory]::Delete($stage, $false)
        Write-Output "Installed clice in $install"
    }
}
Write-Output 'Restart the Editor. Open Window > C++ Editor or a compatible UECling script asset.'
