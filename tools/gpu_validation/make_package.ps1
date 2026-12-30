# Builds the folder and zip that run.ps1 needs on another computer. See README.md.
param(
    [Parameter(Mandatory)][string]$Game,       # a packaged game with the benchmark scenes (HephaestusBuild --config Release)
    [Parameter(Mandatory)][string]$Output,     # new folder
    [string]$Tests = '',                       # by default build/windows-release/Release/tests of this engine
    [string]$Layers = (Join-Path $env:VULKAN_SDK 'Bin'),
    [switch]$NoZip                             # to record the reference first
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
if (-not $Tests) { $Tests = Join-Path $repo 'build/windows-release/Release/tests' }
if (Test-Path $Output) { throw "$Output exists already." }
New-Item -ItemType Directory $Output, "$Output/layers", "$Output/tests/repo/engine/Tests/Fixtures" | Out-Null
Copy-Item $Game "$Output/game" -Recurse
Copy-Item "$PSScriptRoot/run.ps1", "$PSScriptRoot/README.md" $Output
Get-ChildItem $Layers -File | Where-Object { $_.Name -match 'khronos_validation' -and $_.Extension -ne '.pdb' } | Copy-Item -Destination "$Output/layers"
if (-not (Get-ChildItem "$Output/layers")) { throw "No Vulkan validation layer in $Layers." }
Get-ChildItem $Tests -File | Where-Object { $_.Name -match '^(RenderRegressionTests|lua54)' -and $_.Extension -ne '.pdb' } | Copy-Item -Destination "$Output/tests"
Copy-Item "$repo/engine/Tests/Fixtures/RenderRegression" "$Output/tests/repo/engine/Tests/Fixtures" -Recurse
Copy-Item "$repo/shaders" "$Output/tests/repo" -Recurse
Copy-Item (Join-Path $Tests '../shaders') "$Output/tests/shaders" -Recurse
New-Item -ItemType Directory "$Output/tests/editor/assets" | Out-Null
Copy-Item (Join-Path $Tests '../editor/assets/billboards') "$Output/tests/editor/assets" -Recurse
New-Item -ItemType Directory "$Output/tests/repo/assets/textures/hdris" | Out-Null
Copy-Item "$repo/assets/textures/hdris/studio_garden_1k.hdr" "$Output/tests/repo/assets/textures/hdris"
$built = git -C $repo rev-parse HEAD
Set-Content "$Output/ENGINE_VERSION.txt" $built
if (-not $NoZip) { Compress-Archive -Path "$Output/*" -DestinationPath "$Output.zip" -Force }
Write-Host "Made $Output"
