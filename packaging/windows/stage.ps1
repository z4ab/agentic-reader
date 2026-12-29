# Collects the built app and pdftoppm, with every DLL they need, in build-windows.
# Run it after the CMake build, in an x64 Visual Studio developer prompt.
#   build-windows\app                     agentic-reader.exe and its DLLs
#   build-windows\reader-sidecar\tools    pdftoppm.exe and its DLLs
$ErrorActionPreference = 'Stop'

$root = Resolve-Path "$PSScriptRoot\..\.."
$stage = "$root\build-windows"
$app = "$stage\app"
$tools = "$stage\reader-sidecar\tools"
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item $app, $tools -ItemType Directory | Out-Null

# vcpkg has put the DLLs beside each program.
Copy-Item "$root\build\app\agentic-reader.exe", "$root\build\app\*.dll" $app
$poppler = "$root\build\vcpkg_installed\x64-windows\tools\poppler"
Copy-Item "$poppler\pdftoppm.exe", "$poppler\*.dll" $tools

# The Visual C++ runtime. A clean Windows has none, and its own installer needs admin rights.
if (-not $env:VCToolsRedistDir) { throw 'VCToolsRedistDir is not set. Use a developer prompt.' }
$runtime = @(Get-Item (Join-Path $env:VCToolsRedistDir 'x64\Microsoft.VC*.CRT'))
if ($runtime.Count -ne 1) { throw "expected one runtime folder in $env:VCToolsRedistDir, found $($runtime.Count)" }
foreach ($folder in $app, $tools) { Copy-Item "$($runtime[0].FullName)\*.dll" $folder }

$missing = foreach ($folder in $app, $tools) {
    foreach ($file in Get-ChildItem $folder -File) {
        $lines = dumpbin /nologo /dependents $file.FullName
        if ($LASTEXITCODE -ne 0) { throw "dumpbin failed on $file" }
        foreach ($line in $lines) {
            if ($line -notmatch '^\s+(\S+\.(dll|drv))\s*$') { continue }
            $name = $Matches[1]
            if ($name -match '^(api|ext)-ms-' -or (Test-Path "$folder\$name")) { continue }
            # The build machine has the Visual C++ runtime in System32 too, but users may not.
            $isRuntime = $name -match '^(concrt|msvcp|vccorlib|vcomp|vcruntime)\d|^ucrtbased'
            if ($isRuntime -or -not (Test-Path "$env:SystemRoot\System32\$name")) { "$($file.Name) needs $name" }
        }
    }
}
if ($missing) { throw "DLLs are missing:`n$($missing -join "`n")" }

Get-ChildItem $stage -Recurse -File | ForEach-Object { $_.FullName.Substring($stage.Length + 1) }
