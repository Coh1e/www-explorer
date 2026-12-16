param([string]$Site = 'dist', [string]$Output = 'target/c-launcher')
$ErrorActionPreference = 'Stop'
$exe = (Resolve-Path "$Output/www-explorer.exe").Path
$work = Join-Path (Resolve-Path $Output).Path ("fixture 空格 " + [guid]::NewGuid())
$chrome = Join-Path $work 'Google/Chrome/Application'
$edge = Join-Path $work 'Microsoft/Edge/Application'
New-Item -ItemType Directory -Force $chrome,$edge | Out-Null
gcc -std=c17 -Wall -Wextra -Werror -static -municode c/launcher/fixture.c -lws2_32 -o "$Output/fixture.exe"
if ($LASTEXITCODE) { throw 'Fixture build failed' }
Copy-Item -LiteralPath "$Output/fixture.exe" -Destination "$chrome/chrome.exe"
Copy-Item -LiteralPath "$chrome/chrome.exe" -Destination "$edge/msedge.exe"
function Start-ExplorerTest([string]$arguments, [bool]$failChrome = $false) {
    $info = [Diagnostics.ProcessStartInfo]::new($exe,$arguments)
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.WorkingDirectory = $work
    $info.RedirectStandardOutput = $true
    foreach ($key in 'WWW_EXPLORER_FIXTURE_ROOT','TMP','TEMP') {
        [void]$info.Environment.Remove($key)
        $info.Environment[$key] = $work
    }
    [void]$info.Environment.Remove('FAIL_CHROME')
    if ($failChrome) { $info.Environment['FAIL_CHROME'] = '1' }
    [Diagnostics.Process]::Start($info)
}
function Invoke-ExplorerRequest($raw) {
    $socket = [Net.Sockets.TcpClient]::new('127.0.0.1',$url.Port)
    try {
        $socket.ReceiveTimeout = 5000
        $stream = $socket.GetStream()
        $stream.Write([Text.Encoding]::ASCII.GetBytes($raw))
        $reader = [IO.StreamReader]::new($stream)
        return $reader.ReadToEnd()
    } finally { $socket.Dispose() }
}
gcc -std=c17 -Wall -Wextra -Werror -municode c/launcher/profile_test.c c/launcher/profile.c -lbcrypt -o "$Output/profile_test.exe"
if ($LASTEXITCODE) { throw 'Profile fixture build failed' }
& "$Output/profile_test.exe"
if ($LASTEXITCODE) { throw "Profile isolation and retry test failed ($LASTEXITCODE)" }
$proc = Start-ExplorerTest '--serve'
try {
    $url = [uri]$proc.StandardOutput.ReadLineAsync().WaitAsync([timespan]::FromSeconds(5)).Result
    if ($url.Host -ne '127.0.0.1' -or !$url.Port) { throw 'Expected loopback URL' }
    $authority = $url.Authority
    $slow = [Net.Sockets.TcpClient]::new('127.0.0.1',$url.Port)
    $client = [Net.Http.HttpClient]::new()
    try {
        foreach ($file in Get-ChildItem -LiteralPath $Site -Recurse -File) {
            $name = [IO.Path]::GetRelativePath((Resolve-Path $Site).Path,$file.FullName).Replace('\','/')
            $bytes = $client.GetByteArrayAsync([uri]::new($url,$name)).GetAwaiter().GetResult()
            $hash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes))
            if ($hash -ne (Get-FileHash -LiteralPath $file.FullName).Hash) { throw "Mismatch $name" }
        }
    } finally { $client.Dispose(); $slow.Dispose() }
    foreach ($case in @(
        @('GET /','localhost',400), @('GET /',"$authority`r`nHost: $authority",400),
        @('POST /',$authority,405), @('GET /../LICENSE',$authority,404),
        @('GET /.www-explorer/state.db',$authority,404), @('HEAD /?v=1',$authority,200))) {
        $reply = Invoke-ExplorerRequest "$($case[0]) HTTP/1.1`r`nHost: $($case[1])`r`n`r`n"
        if (!$reply.StartsWith("HTTP/1.1 $($case[2]) ") -or !$reply.EndsWith("`r`n`r`n")) {
            throw "Unexpected response for $case"
        }
    }
    Write-Output 'All embedded assets, concurrency and HTTP checks passed'
} finally {
    if (!$proc.HasExited) { $proc.Kill(); $proc.WaitForExit() }
    $proc.Dispose()
}
foreach ($fail in $false,$true) {
    $proc = Start-ExplorerTest -arguments '--check-launch' -failChrome $fail
    try {
        $trace = $proc.StandardOutput.ReadToEndAsync()
        if (!$proc.WaitForExit(45000)) {
            Get-CimInstance Win32_Process -Filter "ParentProcessId = $($proc.Id)" | Select-Object Name,ExecutablePath | Out-Host
            $proc.Kill($true)
            $proc.WaitForExit()
            throw "Launcher timed out. $($trace.Result)"
        }
        if ($proc.ExitCode -or $trace.Result.Contains("browser path matches 0")) { throw "Launcher failed ($($proc.ExitCode)). $($trace.Result)" }
    } finally {
        if (!$proc.HasExited) { $proc.Kill() }
        $proc.Dispose()
    }
}
$rows = Get-Content -LiteralPath "$work/runs.txt"
if (($rows.ForEach({$_.Split('|')[0]}) -join ',') -ne 'chrome,chrome,edge') { throw 'Browser order' }
$profiles = @()
foreach ($row in $rows) {
    $kind,$path,$port = $row.Split('|')
    if ($profiles -contains $path -or (Test-Path -LiteralPath $path)) { throw "Profile $path" }
    $profiles += $path
    $probe = [Net.Sockets.TcpClient]::new()
    try { $probe.Connect('127.0.0.1',[int]$port); throw 'Server still running' }
    catch [Net.Sockets.SocketException] { }
    finally { $probe.Dispose() }
}
Write-Output 'Chrome priority, Edge fallback, isolated profiles, cleanup and service shutdown passed'
