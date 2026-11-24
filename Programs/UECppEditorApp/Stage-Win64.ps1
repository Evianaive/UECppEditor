[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string]$EngineRoot,
    [Parameter(Mandatory)] [string]$ReceiptPath,
    [Parameter(Mandatory)] [string]$Destination
)

$ErrorActionPreference = 'Stop'
$engine = (Resolve-Path -LiteralPath (Join-Path $EngineRoot 'Engine')).Path
$project = $PSScriptRoot
$projectFile = Join-Path $project 'UECppEditorProgram.uproject'
$plugin = (Resolve-Path -LiteralPath (Join-Path $project '../..')).Path
$pluginFile = Join-Path $plugin 'UECppEditor.uplugin'
$output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Destination)
if (Test-Path -LiteralPath $output) {
    throw "Use a new staging directory: $output"
}

$receipt = Get-Content -LiteralPath $ReceiptPath -Raw | ConvertFrom-Json
if ($receipt.TargetName -ne 'UECppEditorApp' -or $receipt.TargetType -ne 'Program' -or $receipt.Platform -ne 'Win64' -or !$receipt.Launch) {
    throw 'Expected the Win64 UECppEditorApp Program build receipt.'
}

$engineVersion = Get-Content -LiteralPath (Join-Path $engine 'Build/Build.version') -Raw | ConvertFrom-Json
foreach ($field in 'MajorVersion', 'MinorVersion', 'PatchVersion', 'Changelist') {
    if ($receipt.Version.$field -ne $engineVersion.$field) {
        throw "The engine $field does not match the Program receipt."
    }
}

$projectFolder = 'UECppEditorProgram'
$stagedPlugin = "$projectFolder/Plugins/UECppEditor"
$copies = [System.Collections.Generic.Dictionary[string, string]]::new([System.StringComparer]::OrdinalIgnoreCase)

function Get-SourcePath([string]$Path) {
    return [IO.Path]::GetFullPath($Path.Replace('$(EngineDir)', $engine).Replace('$(ProjectDir)', $project))
}

function Get-RelativeFile([string]$Root, [string]$Source) {
    $prefix = $Root.TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
    if ($Source.StartsWith($prefix, [System.StringComparison]::OrdinalIgnoreCase)) {
        return $Source.Substring($prefix.Length)
    }
}

function Add-PackageFile([string]$Path) {
    $source = Get-SourcePath $Path
    if ($source -eq $projectFile) {
        return
    }
    if ($source -eq $pluginFile) {
        $relative = "$stagedPlugin/UECppEditor.uplugin"
    }
    elseif ($engineRelative = Get-RelativeFile $engine $source) {
        $relative = Join-Path 'Engine' $engineRelative
    }
    elseif ($projectRelative = Get-RelativeFile $project $source) {
        $relative = Join-Path $projectFolder $projectRelative
    }
    else {
        throw "Receipt file lies outside the engine, program, and plugin descriptor: $source"
    }
    if (!(Test-Path -LiteralPath $source -PathType Leaf)) {
        throw "Receipt file is missing: $source"
    }

    $target = [IO.Path]::GetFullPath((Join-Path $output $relative))
    if ($copies.ContainsKey($target) -and $copies[$target] -ne $source) {
        throw "Several receipt files would stage to the same path: $target"
    }
    $copies[$target] = $source
}

$launchRelative = Get-RelativeFile $project (Get-SourcePath $receipt.Launch)
if (!$launchRelative -or $launchRelative -notmatch '^Binaries[\\/]Win64[\\/].+\.exe$') {
    throw 'The receipt launch executable must be under the Program Binaries/Win64 directory.'
}
Add-PackageFile $receipt.Launch
foreach ($product in $receipt.BuildProducts) {
    if ($product.Type -in 'Executable', 'DynamicLibrary', 'RequiredResource') {
        Add-PackageFile $product.Path
    }
}
foreach ($dependency in $receipt.RuntimeDependencies) {
    if ($dependency.Type -ne 'DebugNonUFS') {
        Add-PackageFile $dependency.Path
    }
}
Add-PackageFile $pluginFile

# The monolithic Program uses the project plugin descriptor for discovery.
$stagedProject = Get-Content -LiteralPath $projectFile -Raw | ConvertFrom-Json
$stagedProject.PSObject.Properties.Remove('AdditionalPluginDirectories')

[IO.Directory]::CreateDirectory((Join-Path $output 'Engine/Binaries')) | Out-Null
foreach ($entry in $copies.GetEnumerator()) {
    [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($entry.Key)) | Out-Null
    [IO.File]::Copy($entry.Value, $entry.Key)
}
$packagedProjectFile = Join-Path $output "$projectFolder/UECppEditorProgram.uproject"
[IO.File]::WriteAllText($packagedProjectFile, ($stagedProject | ConvertTo-Json -Depth 10) + [Environment]::NewLine)

Join-Path (Join-Path $output $projectFolder) $launchRelative
