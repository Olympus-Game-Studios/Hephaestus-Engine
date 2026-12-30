# Checks the renderers on this computer and writes results\<name>\results.json, report.md and pictures. See README.md.
# Works with Windows PowerShell 5.1 and with pwsh on Linux and macOS (there without the picture comparison).
param(
    [string]$Name = '',          # folder under results, by default the GPU's name
    [string]$Gpu = '',           # number of the GPU to use, when the computer has several (Capabilities > adapters)
    [switch]$Quick,              # a few minutes instead of 12 or more
    [switch]$Reference           # keep the pictures and times as what other computers are compared with
)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$onWindows = $env:OS -eq 'Windows_NT'
$game = Get-ChildItem (Join-Path $root 'game') -File | Where-Object { $_.Extension -in '.exe', '' } | Select-Object -First 1
if (-not $game) { throw 'The game is missing from the folder "game".' }
$work = Join-Path $root 'work'                        # settings, caches and logs of the game; never the user's own
$run = Join-Path $root ('results/run-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
New-Item -ItemType Directory -Force $work, $run | Out-Null
$results = [ordered]@{ format = 1; started = (Get-Date).ToString('s'); complete = $false; capabilities = $null; system = $null; runs = @(); failures = @() }
$knownMessage = 'rw_luma_history'                      # inside AMD's FSR 3.1 library: an image declared with the wrong format
$inv = [Globalization.CultureInfo]::InvariantCulture

function Median($values) { $s = @($values | Sort-Object); if ($s.Count) { $s[[int][Math]::Floor(($s.Count - 1) / 2)] } }
function Percentile($values, $p) { $s = @($values | Sort-Object); if ($s.Count) { $s[[Math]::Min($s.Count - 1, [int][Math]::Floor($s.Count * $p))] } }

# One start of the game. $Environment and $Arguments are what differs; the result is added to results.json at once, so
# that a crash of the computer keeps what was measured before it.
function Invoke-Game([string]$Kind, [string]$Scene, [string]$Look, [string]$Quality, [double]$Seconds, [string[]]$Arguments = @(), [hashtable]$Environment = @{}, [switch]$Validate, [switch]$Picture, [string]$Tag = '') {
    $id = (@($Kind, $Scene, $Look, $Quality, $Tag) | Where-Object { $_ }) -join '-'
    Write-Host ("{0,-60}" -f $id) -NoNewline
    $csv = Join-Path $run "$id.csv"; $log = Join-Path $run "$id.log"; $png = Join-Path $run "$id.png"; $messages = Join-Path $run "$id.validation.txt"
    $all = @('--user-data', $work, '--scene', "assets/scenes/$Scene.hpscene", '--renderer', "standard.$Look", '--quality', $Quality, '--windowed', '--no-vsync', '--width', '1920', '--height', '1080', '--benchmark', $csv, '--benchmark-seconds', $Seconds.ToString($inv))
    if ($Picture) { $all += @('--benchmark-fixed-step', '0.0166667', '--capture', '1.008', $png) }
    $all += $Arguments
    $set = @{ HEPHAESTUS_PIPELINE_CACHE = '0' }
    foreach ($k in $Environment.Keys) { $set[$k] = $Environment[$k] }
    if ($Gpu) { $set.HEPHAESTUS_GPU = $Gpu }
    if ($Validate) {
        $set += @{ VK_INSTANCE_LAYERS = 'VK_LAYER_KHRONOS_validation'; VK_LAYER_PATH = (Join-Path $root 'layers'); VK_LAYER_LOG_FILENAME = $messages
                   VK_LAYER_DEBUG_ACTION = 'VK_DBG_LAYER_ACTION_LOG_MSG'; VK_LAYER_VALIDATE_SYNC = '1' }
    }
    $before = @{}
    foreach ($k in $set.Keys) { $before[$k] = [Environment]::GetEnvironmentVariable($k); [Environment]::SetEnvironmentVariable($k, $set[$k]) }
    $watch = [Diagnostics.Stopwatch]::StartNew()
    try {
        $quoted = $all | ForEach-Object { if ($_ -match '\s') { '"' + $_ + '"' } else { $_ } }
        $p = Start-Process -FilePath $game.FullName -ArgumentList $quoted -WorkingDirectory $game.DirectoryName -RedirectStandardOutput $log -RedirectStandardError "$log.err" -PassThru
        $null = $p.Handle # or ExitCode stays empty in Windows PowerShell
        $timedOut = -not $p.WaitForExit([int](($Seconds + 240) * 1000))
        if ($timedOut) { $p.Kill(); $p.WaitForExit() }
    } finally { foreach ($k in $set.Keys) { [Environment]::SetEnvironmentVariable($k, $before[$k]) } }
    $r = [ordered]@{ id = $id; kind = $Kind; scene = $Scene; renderer = $Look; quality = $Quality; tag = $Tag; seconds = [Math]::Round($watch.Elapsed.TotalSeconds, 1); exitCode = $p.ExitCode }
    $text = if (Test-Path $log) { [IO.File]::ReadAllText($log) } else { '' }
    if ($text -match '\[RenderDiagnostics\] Capabilities (\{.*\})') { if (-not $results.capabilities) { $results.capabilities = $Matches[1] | ConvertFrom-Json } }
    if ($text -match 'Scene ready after ([\d.]+) s') { $r.sceneReadyMs = [Math]::Round(1000 * [double]::Parse($Matches[1], $inv), 1) }
    $rows = @(if (Test-Path $csv) { Import-Csv $csv })
    if ($rows.Count -gt 20) {
        $n = { param($c) @($rows | Select-Object -Skip ([int]($rows.Count / 10)) | Where-Object { $_.$c } | ForEach-Object { [double]::Parse($_.$c, $inv) }) }
        $interval = & $n 'frameIntervalMs'
        $r.frames = $rows.Count
        $r.frameMs = Median $interval; $r.frameP99Ms = Percentile $interval 0.99; $r.frameMaxMs = Percentile $interval 1
        $r.cpuRenderMs = Median (& $n 'cpuRenderMs'); $r.sceneSyncMs = Median (& $n 'sceneSyncMs'); $r.gpuMs = Median (& $n 'gpuTotalMs')
        $r.mainPassMs = Median (& $n 'mainSceneMs'); $r.shadowMs = Median (& $n 'directionalShadowMs')
        $memory = & $n 'gpuMemoryMB'
        if ($memory.Count) { $r.gpuMemoryMB = Percentile $memory 1; $r.gpuMemoryGrowthMB = [Math]::Round($memory[-1] - $memory[0], 2) }
    }
    $why = @()
    if ($timedOut) { $why += 'did not end in time' } elseif ($p.ExitCode -ne 0) { $why += "ended with code $($p.ExitCode)" }
    if (-not $rows.Count) { $why += 'no frames were recorded' }
    if ($Validate) {
        # The layer creates the file when it loads. Without it nothing was validated.
        if (Test-Path $messages) { $r.validationMessages = @(Get-Content $messages -Raw | ForEach-Object { $_ -split '(?=Validation (?:Error|Warning): )' } | Where-Object { $_ -match '^Validation (Error|Warning)' -and $_ -notmatch $knownMessage }).Count } else { $r.validationMessages = $null; $why += 'the validation layer did not load' }
        if ($r.validationMessages) { $why += "$($r.validationMessages) validation messages" }
    }
    if ($Picture) {
        $r.picture = Test-Path $png
        if (-not $r.picture) { $why += 'no picture' }
        $golden = Join-Path $root "reference/$id.png"
        if ($Reference -and $r.picture) { New-Item -ItemType Directory -Force (Join-Path $root 'reference') | Out-Null; Copy-Item $png $golden -Force }
        elseif ($r.picture -and $onWindows -and (Test-Path $golden)) {
            $d = [PictureDifference]::Compare($golden, $png)
            $r.differentPercent = [Math]::Round($d[0], 3); $r.meanDifference = [Math]::Round($d[1], 3); $r.largestDifference = $d[2]
            # Other drivers round differently; a missing light, shadow or object is far above this.
            if ($d[1] -gt 1.0 -or $d[0] -gt 2.0) { $why += "the picture differs: $($r.differentPercent)% of the pixels by more than 8 of 255, $($r.meanDifference) on average" }
        }
    }
    $r.problems = $why
    $results.runs += $r
    if ($why.Count) { $results.failures += "${id}: " + ($why -join '; '); Write-Host ('LOOK AT IT: ' + ($why -join '; ')) -ForegroundColor Yellow } else { Write-Host 'ok' }
    Save-Results
    if (-not $why.Count -and $Kind -ne 'soak') { Remove-Item "$log", "$log.err", $csv -ErrorAction SilentlyContinue }
}
function Save-Results { $results | ConvertTo-Json -Depth 30 | Set-Content -Encoding UTF8 (Join-Path $run 'results.json') }

if ($onWindows) {
    Add-Type -ReferencedAssemblies System.Drawing -ErrorAction SilentlyContinue -TypeDefinition @'
using System; using System.Drawing; using System.Drawing.Imaging; using System.Runtime.InteropServices;
public static class PictureDifference {
    static byte[] Read(string path, out Size size) {
        using (var b = new Bitmap(path)) {
            size = b.Size; var data = b.LockBits(new Rectangle(0, 0, b.Width, b.Height), ImageLockMode.ReadOnly, PixelFormat.Format24bppRgb);
            var bytes = new byte[data.Stride * b.Height]; Marshal.Copy(data.Scan0, bytes, 0, bytes.Length); b.UnlockBits(data); return bytes;
        }
    }
    // percent of pixels with a channel more than 8 apart, mean difference of all channels, largest difference
    public static double[] Compare(string a, string b) {
        Size sa, sb; var x = Read(a, out sa); var y = Read(b, out sb); if (sa != sb) return new double[] { 100, 255, 255 };
        int stride = x.Length / sa.Height, largest = 0; long sum = 0, over = 0;
        for (int row = 0; row < sa.Height; ++row) for (int px = 0; px < sa.Width; ++px) {
            int most = 0; for (int c = 0; c < 3; ++c) { int i = row * stride + px * 3 + c, d = Math.Abs(x[i] - y[i]); sum += d; if (d > most) most = d; }
            if (most > 8) ++over; if (most > largest) largest = most;
        }
        double n = (double)sa.Width * sa.Height; return new double[] { 100 * over / n, sum / (n * 3), largest };
    }
}
'@
    $os = Get-CimInstance Win32_OperatingSystem; $cpu = Get-CimInstance Win32_Processor | Select-Object -First 1
    $results.system = [ordered]@{ os = $os.Caption; build = $os.BuildNumber; cpu = $cpu.Name.Trim(); ramGB = [Math]::Round($os.TotalVisibleMemorySize / 1MB, 1)
        displays = @(Get-CimInstance Win32_VideoController | ForEach-Object { [ordered]@{ name = $_.Name; driver = $_.DriverVersion } }) } # no user or computer name
} else {
    $results.system = [ordered]@{ os = (uname -srm); ramGB = $null }
}

$looks = 'fidelity', 'performance'
$scenes = if ($Quick) { 'Bench_Static', 'Bench_Animated', 'Bench_Mix' } else {
    'Bench_Static', 'Bench_Animated', 'Bench_Lighting', 'Bench_L100', 'Bench_Transparent', 'Bench_ShadowTowers', 'Bench_Mix', 'Bench_Complex', 'Bench_Mixed_5000', 'Bench_Outdoor_10000' }
$time = if ($Quick) { 4 } else { 12 }

Write-Host "`n1. Pictures and Vulkan validation"
foreach ($s in $scenes) { foreach ($l in $looks) { Invoke-Game 'picture' $s $l $(if ($l -eq 'fidelity') { 'ultra' } else { 'high' }) 1.5 -Validate -Picture } }
Write-Host "`n2. As on a GPU without ray tracing"
foreach ($s in @($scenes | Select-Object -First $(if ($Quick) { 1 } else { 4 }))) { Invoke-Game 'noRayTracing' $s 'fidelity' 'ultra' 1.5 -Validate -Picture -Environment @{ HEPHAESTUS_DISABLE_RAY_TRACING = '1' } }
Write-Host "`n3. Every quality profile"
foreach ($q in 'low', 'medium', 'high', 'ultra') { foreach ($l in $looks) { Invoke-Game 'quality' 'Bench_Lighting' $l $q 1.5 -Validate -Picture } }
Write-Host "`n4. Upscaling"
foreach ($u in 'Engine', 'FSR1', 'FSR3') { Invoke-Game 'upscaling' 'Bench_Animated' 'fidelity' 'high' 1.5 @('--upscaling', 'Quality', '--upscaler', $u) -Validate -Picture -Tag $u }
Write-Host "`n5. Speed and memory"
foreach ($s in $scenes) { foreach ($l in $looks) { Invoke-Game 'speed' $s $l 'high' $time } }
Write-Host "`n6. Start with an empty and a filled pipeline cache"
$cache = Join-Path $work 'pipelines'; Remove-Item $cache -Recurse -Force -ErrorAction SilentlyContinue; New-Item -ItemType Directory $cache | Out-Null
foreach ($t in 'empty', 'filled') { Invoke-Game 'start' 'Bench_Mix' 'fidelity' 'high' 1 -Environment @{ HEPHAESTUS_PIPELINE_CACHE = '1'; HEPHAESTUS_PIPELINE_CACHE_DIR = $cache } -Tag $t }
Write-Host "`n7. Longer run"
Invoke-Game 'soak' 'Move_Mixed_5000' 'fidelity' 'ultra' $(if ($Quick) { 20 } else { 180 })
$soak = $results.runs[-1]
if ($soak.gpuMemoryGrowthMB -gt 8) { $results.failures += "soak: GPU memory grew by $($soak.gpuMemoryGrowthMB) MB" }

$tests = Get-ChildItem (Join-Path $root 'tests') -Filter 'RenderRegressionTests*' -File -ErrorAction SilentlyContinue | Select-Object -First 1
if ($tests) {
    Write-Host "`n8. The engine's own picture tests"
    $env:HEPHAESTUS_USER_DATA_ROOT = $work; $env:HEPHAESTUS_PIPELINE_CACHE = '0'; if ($Gpu) { $env:HEPHAESTUS_GPU = $Gpu }
    $ErrorActionPreference = 'Continue'
    Push-Location (Join-Path $root 'tests')
    & $tests.FullName (Join-Path $root 'tests/repo') --out (Join-Path $run 'regression') 2>&1 | ForEach-Object { "$_" } | Set-Content -Encoding UTF8 (Join-Path $run 'regression.log')
    $code = $LASTEXITCODE
    Pop-Location
    $ErrorActionPreference = 'Stop'
    $last = "$(Get-Content (Join-Path $run 'regression.log') | Where-Object { $_ -match '\d+ passed' } | Select-Object -Last 1)" # a plain string; Get-Content's own cannot be written as JSON
    $warned = @(Select-String -Path (Join-Path $run 'regression.log') -Pattern '^\[(WARN|FAIL)\]').Count
    $results.regression = [ordered]@{ exitCode = $code; summary = $last; picturesPastTolerance = $warned }
    if ($code -notin 0, 77) { $results.failures += "engine picture tests: $last" }
    Write-Host $last
}

$results.complete = $true
$results.finished = (Get-Date).ToString('s')
Save-Results

$c = $results.capabilities; $gpuName = if ($c) { $c.selected.name } else { 'unknown GPU' }
$md = @("# $gpuName", '', "- Driver: $($c.selected.driverName) $($c.selected.driverInfo), Vulkan $($c.selected.apiVersion)", "- Ray queries: $($c.rayTracing.rayQueryEnabled)",
    "- GPU memory: $([Math]::Round((@($c.memory.heaps | Where-Object deviceLocal | ForEach-Object sizeBytes) | Measure-Object -Maximum).Maximum / 1GB, 1)) GB",
    "- System: $($results.system.os), $($results.system.cpu), $($results.system.ramGB) GB RAM", "- Engine picture tests: $($results.regression.summary)", '', '## To look at', '')
$md += if ($results.failures.Count) { $results.failures | ForEach-Object { "- $_" } } else { 'Nothing.' }
$referenceResults = Join-Path $root 'reference/results.json'
$old = @{}; if ((Test-Path $referenceResults) -and -not $Reference) { (Get-Content -Raw -Encoding UTF8 $referenceResults | ConvertFrom-Json).runs | ForEach-Object { $old[$_.id] = $_ } }
$md += '', '## Speed and memory at 1920 x 1080', '', '| Run | Frame ms | p99 | CPU ms | GPU ms | GPU memory MB | Reference GPU ms | Reference memory MB |', '|---|---|---|---|---|---|---|---|'
foreach ($r in $results.runs | Where-Object { $_.kind -in 'speed', 'soak' }) {
    $o = $old[$r.id]; $f = { param($v, $d) if ($null -ne $v) { ([double]$v).ToString("F$d", $inv) } else { '-' } }
    $md += "| $($r.id) | $(& $f $r.frameMs 2) | $(& $f $r.frameP99Ms 2) | $(& $f $r.cpuRenderMs 3) | $(& $f $r.gpuMs 3) | $(& $f $r.gpuMemoryMB 0) | $(& $f $o.gpuMs 3) | $(& $f $o.gpuMemoryMB 0) |"
}
$md | Set-Content -Encoding UTF8 (Join-Path $run 'report.md')
if ($Reference) { New-Item -ItemType Directory -Force (Join-Path $root 'reference') | Out-Null; Copy-Item (Join-Path $run 'results.json') $referenceResults -Force }
if (-not $Name) { $Name = $gpuName -replace '[^\w]+', '-' }
$final = Join-Path $root "results/$Name"; $i = 2
while (Test-Path $final) { $final = Join-Path $root "results/$Name-$i"; ++$i }
Move-Item $run $final
Compress-Archive -Path "$final/*" -DestinationPath "$final.zip"
Write-Host "`n$($results.failures.Count) things to look at. Send this file back: $final.zip"
exit $(if ($results.failures.Count) { 1 } else { 0 })
