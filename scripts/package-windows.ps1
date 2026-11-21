param(
    [Parameter(Mandatory)][string]$BuildDirectory,
    [Parameter(Mandatory)][string]$Archive
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = (Resolve-Path -LiteralPath $BuildDirectory).Path
$staging = New-Item -ItemType Directory -Path (Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString()))

try {
    $binaries = 'slidal.exe', 'slint_cpp.dll'
    foreach ($binary in $binaries) {
        Copy-Item -LiteralPath (Join-Path $build $binary) -Destination $staging.FullName
    }

    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $dumpbin = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find 'VC\Tools\MSVC\**\bin\Hostx64\x64\dumpbin.exe' | Select-Object -First 1
    if (-not $dumpbin) {
        throw 'Could not locate the x64 Visual Studio dumpbin tool.'
    }

    foreach ($binary in $binaries) {
        $imports = & $dumpbin /dependents (Join-Path $staging.FullName $binary)
        if ($LASTEXITCODE -ne 0) {
            throw "Could not inspect imports for $binary."
        }
        foreach ($line in $imports) {
            if ($line -notmatch '^\s+([\w.-]+\.dll)\s*$') {
                continue
            }
            $dll = $Matches[1]
            if ($dll -in $binaries -or $dll -eq 'mfplat.dll' -or $dll -match '^(api|ext)-ms-win-(?!crt-)') {
                continue
            }
            if ($dll -match '^(vcruntime|msvcp\d|msvcr\d|concrt|vcomp|ucrtbase[d.]|api-ms-win-crt)' -or
                -not (Test-Path -LiteralPath (Join-Path "$env:SystemRoot\System32" $dll) -PathType Leaf)) {
                throw "$binary imports an unpackaged DLL: $dll"
            }
        }
    }

    Copy-Item -LiteralPath (Join-Path $root 'LICENSE') -Destination $staging.FullName
    $licenses = New-Item -ItemType Directory -Path (Join-Path $staging.FullName 'licenses')
    Copy-Item -Path "$root/resources/fonts/OFL-*.txt" -Destination $licenses.FullName
    Copy-Item -LiteralPath "$root/third_party/faad/COPYING" -Destination "$licenses/FAAD.txt"
    Copy-Item -LiteralPath "$build/_deps/bento4-src/Documents/LICENSE.txt" -Destination "$licenses/Bento4.txt"
    Copy-Item -LiteralPath "$build/_deps/slint-src/LICENSES" -Destination "$licenses/Slint" -Recurse
    foreach ($dependency in Get-ChildItem -Path "$build/_deps/*-src" -Directory) {
        foreach ($notice in Get-ChildItem -LiteralPath $dependency.FullName -File | Where-Object Name -Match '^(LICENSE|COPYING|NOTICE|COPYRIGHT)([.-]|$)') {
            Copy-Item -LiteralPath $notice.FullName -Destination (Join-Path $licenses.FullName "$($dependency.BaseName -replace '-src$')-$($notice.Name)")
        }
    }

    Compress-Archive -Path "$($staging.FullName)/*" -DestinationPath $Archive -Force
} finally {
    Remove-Item -LiteralPath $staging.FullName -Recurse -Force
}
