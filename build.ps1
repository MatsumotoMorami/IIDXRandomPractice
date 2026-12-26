$ErrorActionPreference = 'Stop'

if (Test-Path -LiteralPath 'C:\msys64\mingw64\bin\g++.exe') {
    $env:Path = 'C:\msys64\mingw64\bin;' + $env:Path
}
$gcc = (Get-Command gcc.exe -ErrorAction Stop).Source
$gxx = (Get-Command g++.exe -ErrorAction Stop).Source
if ((& $gxx -dumpmachine) -ne 'x86_64-w64-mingw32') {
    throw 'A Windows x64 MinGW-w64 compiler is required.'
}

Push-Location $PSScriptRoot
try {
    New-Item -ItemType Directory -Path build, dist -Force | Out-Null
    $objects = foreach ($file in 'buffer.c', 'hook.c', 'trampoline.c', 'hde/hde64.c') {
        $object = 'build/' + [IO.Path]::GetFileNameWithoutExtension($file) + '.o'
        & $gcc -O2 -c "vendor/minhook/src/$file" -o $object
        if ($LASTEXITCODE -ne 0) { throw "MinHook compilation failed for $file" }
        $object
    }

    & $gxx -std=c++20 -DUNICODE -D_UNICODE -O2 -Wall -Wextra -shared -static -s `
        -Ivendor/minhook/include src/IIDXRandomPractice.cpp @objects `
        -o dist/IIDXRandomPractice.dll -luser32 -lgdi32 -ld3d9 -lwinhttp
    if ($LASTEXITCODE -ne 0) { throw 'Plugin compilation failed.' }
    Copy-Item -LiteralPath README.md, IIDXRandomPractice.ini, LICENSE -Destination dist
    Copy-Item -LiteralPath vendor/minhook/LICENSE.txt -Destination dist/LICENSE-Minhook.txt
} finally {
    Pop-Location
}

