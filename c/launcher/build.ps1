param([string]$Site = 'dist', [string]$Output = 'target/c-launcher')
$ErrorActionPreference = 'Stop'
$types = @{
    html='text/html; charset=utf-8'; js='text/javascript; charset=utf-8'
    mjs='text/javascript; charset=utf-8'; wasm='application/wasm'
    webmanifest='application/manifest+json'; json='application/json'
    css='text/css; charset=utf-8'; txt='text/plain; charset=utf-8'
    svg='image/svg+xml'; ico='image/x-icon'; png='image/png'
    jpg='image/jpeg'; jpeg='image/jpeg'; webp='image/webp'; avif='image/avif'
    woff='font/woff'; woff2='font/woff2'; ttf='font/ttf'; otf='font/otf'
    data='application/octet-stream'; bin='application/octet-stream'
}
$root = Get-Item -LiteralPath $Site
if (!(Test-Path -LiteralPath (Join-Path $root.FullName 'index.html') -PathType Leaf)) {
    throw 'Missing index.html'
}
$rc = [Collections.Generic.List[string]]::new()
$table = [Collections.Generic.List[string]]::new()
function Add-ExplorerAsset($entry, $url) {
    if ($entry.Attributes -band [IO.FileAttributes]::ReparsePoint) {
        throw "Refusing linked asset $url"
    }
    if ($entry.PSIsContainer) {
        foreach ($item in (Get-ChildItem -Force -LiteralPath $entry.FullName | Sort-Object Name)) {
            if (!$item.Name.StartsWith('.')) {
                Add-ExplorerAsset $item ($url + '/' + [Uri]::EscapeDataString($item.Name))
            }
        }
        return
    }
    $mime = $types[$entry.Extension.TrimStart('.')]
    if ($entry.Name -ceq 'LICENSE') { $mime = $types.txt }
    if ($entry.Name -ceq 'source.zip') { $mime = 'application/zip' }
    if (!$mime) { return }
    $id = 100 + $rc.Count
    if ($id -gt 65535) { throw 'Too many resources' }
    $path = $entry.FullName.Replace('\','/')
    $rc.Add(('{0} RCDATA "{1}"' -f $id,$path))
    $table.Add(('{{"{0}", "{1}", {2}}},' -f $url,$mime,$id))
}
Add-ExplorerAsset $root ''
New-Item -ItemType Directory -Force $Output | Out-Null
$rc | Set-Content "$Output/site.rc" -Encoding utf8NoBOM
$table | Set-Content "$Output/assets.inc" -Encoding ascii
windres -c 65001 -i "$Output/site.rc" -o "$Output/site.o" -O coff
if ($LASTEXITCODE) { throw 'Resource compilation failed' }
gcc -std=c17 -O2 -Wall -Wextra -Werror -municode -mwindows -s "-I$Output" c/launcher/launcher.c c/launcher/server.c c/launcher/profile.c "$Output/site.o" -lws2_32 -lbcrypt -o "$Output/www-explorer.exe"
if ($LASTEXITCODE) { throw 'Launcher compilation failed' }
