param([string]$Site = 'dist', [string]$Output = 'target/c-launcher')
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath $Site).Path
if (!(Test-Path -LiteralPath (Join-Path $root 'index.html') -PathType Leaf)) {
    throw 'Missing index.html'
}
cmake -S . -B $Output -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=gcc "-DSITE_DIR=$root" -DBUILD_TESTING=OFF
if ($LASTEXITCODE) { throw 'Launcher configuration failed' }
cmake --build $Output --target www-explorer
if ($LASTEXITCODE) { throw 'Launcher build failed' }
