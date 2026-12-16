$ErrorActionPreference = 'Stop'
$site = 'target/c-site'
$output = 'target/c-launcher'
$release = 'target/c-release'
$files = 'index.html','app.js','app.wasm','icon-192.png','icon-512.png','manifest.webmanifest','sw.js','LICENSE','source.zip','THIRD-PARTY.txt'
$assets = Get-ChildItem -LiteralPath $site -Force
if (Compare-Object $files $assets.Name) { throw 'Unexpected site inventory' }
$worker = Get-Content "$site/sw.js" -Raw
foreach ($file in $assets) {
    if ($file.Attributes -band [IO.FileAttributes]::ReparsePoint -or $file.PSIsContainer -or
        $file.Length -gt 25MB -or !$file.Length) { throw "Invalid asset $file" }
    if ($file.Name -ne 'sw.js' -and !$worker.Contains($file.Name)) { throw "Missing precache entry $file" }
}
& ./c/launcher/build.ps1 -Site $site -Output $output
& ./c/launcher/test.ps1 -Site $site -Output $output
New-Item -ItemType Directory -Force $release | Out-Null
Copy-Item -LiteralPath "$output/www-explorer.exe" -Destination $release -Force
$zip = Join-Path (Resolve-Path $release) 'www-explorer-web.zip'
$stream = [IO.File]::Open($zip,'Create','Write','None')
try {
    $archive = [IO.Compression.ZipArchive]::new($stream,'Create')
    try {
        foreach ($file in $files) {
            [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive,(Resolve-Path "$site/$file").Path,$file) | Out-Null
        }
    } finally { $archive.Dispose() }
} finally { $stream.Dispose() }
$lines = foreach ($file in 'www-explorer.exe','www-explorer-web.zip') {
    $hash = (Get-FileHash "$release/$file" -Algorithm SHA256).Hash.ToLowerInvariant()
    "$hash  $file"
}
[IO.File]::WriteAllText((Join-Path (Resolve-Path $release) 'SHA256SUMS'), ($lines -join "`n") + "`n")
Get-ChildItem -LiteralPath $release | Select-Object Name,Length
