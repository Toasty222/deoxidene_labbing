#!/usr/bin/env pwsh
param(
    [Parameter(Position = 0)] [string]$Command,
    [Parameter(Position = 1, ValueFromRemainingArguments = $true)] [string[]]$Rest
)

$RepoRoot = Split-Path -Parent $PSScriptRoot

function Show-Usage {
    @"
deoxidene - cargo-equivalent wrapper over CMakePresets

Usage:
  deoxidene.ps1 new <name>          Scaffold a new consumer project from this template
  deoxidene.ps1 build [preset]      Configure + build (default preset: release)
  deoxidene.ps1 run [preset] [args] Build then run the hello example
  deoxidene.ps1 host [--frames N]   Run the debug host and watch plugins/counter.cpp
  deoxidene.ps1 host-js [--frames N] Run the host with QuickJS-NG and scripts/js/counter.js
  deoxidene.ps1 host-gpu [--frames N] Open the WebGPU triangle window
  deoxidene.ps1 host-gpu-js [--frames N] Open the WebGPU window with QuickJS-NG
  deoxidene.ps1 studio [--no-editor] Open the WebGPU+JS window alongside editable files in Vim
    --timings                        Print the frame timing summary on exit
    --js-budget-us N                 Script budget in microseconds (JavaScript hosts, 1..16667)
  deoxidene.ps1 test [preset]       Build then run the CTest suite (default preset: debug)
  deoxidene.ps1 test-sanitize       Run CTest and hello under the asan-ubsan preset
  deoxidene.ps1 tidy                Run clang-tidy over include/
  deoxidene.ps1 bench               Build native-perf (LTO, host CPU tuning) and run the benchmark
  deoxidene.ps1 pgo                 Profile-guided build of native-perf, trained on the benchmark (GCC only)
"@
}

function Invoke-New {
    param([string]$Name)
    if (-not $Name) { throw "usage: deoxidene.ps1 new <name>" }
    New-Item -ItemType Directory -Force -Path $Name | Out-Null
    foreach ($item in @('CMakeLists.txt','CMakePresets.json','.clang-tidy','include','third_party','tests',
                         'cmake','host','plugins','examples','scripts','shaders','bench')) {
        Copy-Item -Recurse -Force (Join-Path $RepoRoot $item) $Name
    }
    New-Item -ItemType Directory -Force -Path (Join-Path $Name 'src') | Out-Null
    Write-Host "Scaffolded $Name from deoxidene template."
}

function Invoke-Build {
    param([string]$Preset = 'release')
    cmake --preset $Preset -S $RepoRoot -B (Join-Path $RepoRoot "build/$Preset")
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    cmake --build (Join-Path $RepoRoot "build/$Preset")
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

function Invoke-Run {
    param([string]$Preset = 'release', [string[]]$Args)
    Invoke-Build -Preset $Preset
    & (Join-Path $RepoRoot "build/$Preset/examples/hello/deoxidene_hello") @Args
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

function Invoke-Test {
    param([string]$Preset = 'debug')
    Invoke-Build -Preset $Preset
    ctest --test-dir (Join-Path $RepoRoot "build/$Preset") --output-on-failure
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

function Invoke-TestSanitize {
    Invoke-Test -Preset 'asan-ubsan'
    & (Join-Path $RepoRoot "build/asan-ubsan/examples/hello/deoxidene_hello")
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

function Invoke-Tidy {
    Invoke-Build -Preset 'debug'
    $Headers = @(Get-ChildItem -Path (Join-Path $RepoRoot 'include/deoxidene') -Filter '*.hpp' | ForEach-Object { $_.FullName })
    clang-tidy -p (Join-Path $RepoRoot 'build/debug') @Headers '--warnings-as-errors=*'
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

function Invoke-Bench {
    Invoke-Build -Preset 'native-perf'
    & (Join-Path $RepoRoot "build/native-perf/bench/deoxidene_bench")
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

function Invoke-Pgo {
    $ProfileDir = Join-Path $RepoRoot 'build/pgo-profile'
    $BuildDir = Join-Path $RepoRoot 'build/pgo'
    Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $ProfileDir, $BuildDir
    cmake --preset native-perf -S $RepoRoot -B $BuildDir "-DCMAKE_CXX_FLAGS=-fprofile-generate=$ProfileDir"
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    cmake --build $BuildDir --target deoxidene_bench
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    & (Join-Path $BuildDir 'bench/deoxidene_bench') | Out-Null
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    cmake --preset native-perf -S $RepoRoot -B $BuildDir "-DCMAKE_CXX_FLAGS=-fprofile-use=$ProfileDir -fprofile-partial-training -Wno-missing-profile"
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    cmake --build $BuildDir --target deoxidene_bench
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    & (Join-Path $BuildDir 'bench/deoxidene_bench')
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

function Get-Preset {
    param([string]$Default)
    if ($FirstArg) { return $FirstArg }
    return $Default
}

$FirstArg = if ($Rest -and $Rest.Length -gt 0) { $Rest[0] } else { $null }
$RunArgs = if ($Rest -and $Rest.Length -gt 1) { $Rest[1..($Rest.Length - 1)] } else { @() }

function Invoke-Studio {
    param([string[]]$StudioArgs)
    $OpenEditor = $true
    $HostArgs = @()
    foreach ($arg in $StudioArgs) {
        if ($arg -eq '--no-editor') { $OpenEditor = $false }
        else { $HostArgs += $arg }
    }
    Invoke-Build -Preset 'webgpu-js'
    $HostExe = Join-Path $RepoRoot 'build/webgpu-js/host/deoxidene_host'
    if (-not $OpenEditor) {
        & $HostExe --window --timings @HostArgs
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        return
    }
    $TriangleFile = Join-Path $RepoRoot 'shaders/triangle.wgsl'
    $ComputeFile = Join-Path $RepoRoot 'shaders/compute.wgsl'
    $ScriptFile = Join-Path $RepoRoot 'scripts/js/counter.js'
    $PluginFile = Join-Path $RepoRoot 'plugins/counter.cpp'
    $Files = @($TriangleFile, $ComputeFile, $ScriptFile, $PluginFile)
    $LogFile = Join-Path $RepoRoot 'build/studio.log'
    $ErrFile = Join-Path $RepoRoot 'build/studio.err.log'
    $Proc = Start-Process -FilePath $HostExe -ArgumentList (@('--window', '--timings') + $HostArgs) `
        -RedirectStandardOutput $LogFile -RedirectStandardError $ErrFile -PassThru
    try {
        $Editor = if ($env:VISUAL) { $env:VISUAL } elseif ($env:EDITOR) { $env:EDITOR }
                  elseif (Get-Command vim -ErrorAction SilentlyContinue) { 'vim' }
                  elseif (Get-Command gvim -ErrorAction SilentlyContinue) { 'gvim' }
                  else { 'notepad' }
        $EditorName = [System.IO.Path]::GetFileNameWithoutExtension($Editor).ToLowerInvariant()
        Write-Host "Deoxidene Studio running (pid $($Proc.Id)). Logs: $LogFile"
        if ($EditorName -in @('vim', 'nvim', 'gvim')) {
            & $Editor -O $TriangleFile $PluginFile `
                -c "split $ComputeFile" `
                -c 'wincmd l' `
                -c "split $ScriptFile" `
                -c 'wincmd h' `
                -c 'wincmd k'
        } else {
            & $Editor @Files
        }
    } finally {
        if ($Proc -and -not $Proc.HasExited) {
            Stop-Process -Id $Proc.Id -Force -ErrorAction SilentlyContinue
        }
    }
}

switch ($Command) {
    'new'           { Invoke-New -Name $FirstArg }
    'build'         { Invoke-Build -Preset (Get-Preset 'release') }
    'run'           { Invoke-Run -Preset (Get-Preset 'release') -Args $RunArgs }
    'host'          {
        Invoke-Build -Preset 'debug'
        & (Join-Path $RepoRoot 'build/debug/host/deoxidene_host') @Rest
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    }
    'host-js'       {
        Invoke-Build -Preset 'quickjs'
        & (Join-Path $RepoRoot 'build/quickjs/host/deoxidene_host') @Rest
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    }
    'host-gpu'      {
        Invoke-Build -Preset 'webgpu'
        & (Join-Path $RepoRoot 'build/webgpu/host/deoxidene_host') --window @Rest
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    }
    'host-gpu-js'   {
        Invoke-Build -Preset 'webgpu-js'
        & (Join-Path $RepoRoot 'build/webgpu-js/host/deoxidene_host') --window @Rest
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    }
    'studio'        { Invoke-Studio -StudioArgs $Rest }
    'test'          { Invoke-Test -Preset (Get-Preset 'debug') }
    'test-sanitize' { Invoke-TestSanitize }
    'tidy'          { Invoke-Tidy }
    'bench'         { Invoke-Bench }
    'pgo'           { Invoke-Pgo }
    default         { Show-Usage; exit 1 }
}
