# Opt-in live smoke test. One visit to the public site, no directory or vault.
$ErrorActionPreference = 'Stop'
$origin = 'https://explorer.coh1e.com'
$chrome = $env:EXPLORER_BROWSER
if (!$chrome) { throw 'Set EXPLORER_BROWSER to Chrome for Testing' }
$profile = New-Item -ItemType Directory -Path "target/analytics-$([guid]::NewGuid())"
$argsList = @('--headless', '--no-first-run', '--disable-background-networking',
    '--disable-sync', '--disable-extensions', '--no-default-browser-check',
    '--remote-debugging-port=0', "--user-data-dir=`"$($profile.FullName)`"", 'about:blank')
$proc = Start-Process -FilePath $chrome -ArgumentList $argsList -WindowStyle Hidden -PassThru
$socket = [Net.WebSockets.ClientWebSocket]::new()
$timeout = [Threading.CancellationTokenSource]::new(60000)
try {
    $active = Join-Path $profile.FullName 'DevToolsActivePort'
    while (!(Test-Path -LiteralPath $active)) {
        $timeout.Token.ThrowIfCancellationRequested()
        if ($proc.HasExited) { throw 'Test browser exited' }
        Start-Sleep -Milliseconds 100
    }
    $port = Get-Content -LiteralPath $active -TotalCount 1
    $tabs = Invoke-RestMethod "http://127.0.0.1:$port/json/list" -NoProxy -TimeoutSec 5
    $tab = $tabs | Where-Object { $_.type -eq 'page' -and $_.url -eq 'about:blank' } | Select-Object -First 1
    if (!$tab) { throw 'Missing isolated test tab' }
    $socket.ConnectAsync([uri]$tab.webSocketDebuggerUrl, $timeout.Token).GetAwaiter().GetResult() | Out-Null
    function Send-ExplorerTestCommand($id, $method, $parameters) {
        $json = @{id=$id; method=$method; params=$parameters} | ConvertTo-Json -Compress
        $bytes = [ArraySegment[byte]]::new([Text.Encoding]::UTF8.GetBytes($json))
        $socket.SendAsync($bytes, 'Text', $true, $timeout.Token).GetAwaiter().GetResult() | Out-Null
    }
    Send-ExplorerTestCommand 1 'Network.enable' @{maxPostDataSize=0}
    Send-ExplorerTestCommand 2 'Page.navigate' @{url="$origin/"}
    $buf = [ArraySegment[byte]]::new([byte[]]::new(65536))
    $reported = $scriptLoaded = $appLoaded = $false
    $posts = @{}
    while (!$reported -or !$scriptLoaded -or !$appLoaded) {
        $message = [IO.MemoryStream]::new()
        try {
            do {
                $read = $socket.ReceiveAsync($buf, $timeout.Token).GetAwaiter().GetResult()
                if ($read.MessageType -eq 'Close') { throw 'Test browser closed' }
                $message.Write($buf.Array, 0, $read.Count)
            } until ($read.EndOfMessage)
            $event = [Text.Encoding]::UTF8.GetString($message.ToArray()) | ConvertFrom-Json -AsHashtable -Depth 64
        } finally { $message.Dispose() }
        if ($event.error -or $event.result.errorText) { throw "Navigation failed $($event.result.errorText)" }
        $p = $event.params
        if ($event.method -eq 'Network.requestWillBeSent' -and $p.request.method -eq 'POST') {
            if ($p.request.url.Split('?')[0].TrimEnd('/') -cne "$origin/cdn-cgi/rum") { throw 'Unexpected POST destination' }
            $posts[$p.requestId] = $true
        }
        if ($event.method -eq 'Network.loadingFailed') {
            Write-Output "Failed $($p.type) $($p.errorText) $($p.blockedReason)"
        }
        if ($event.method -ne 'Network.responseReceived') { continue }
        $url = $p.response.url.Split('?')[0]
        $status = $p.response.status
        if ($url -cmatch '^https://static\.cloudflareinsights\.com/beacon\.min\.js(/[^/]*)?$') {
            Write-Output "Cloudflare beacon HTTP $status"
            $scriptLoaded = $status -eq 200
        } elseif ($url -ceq "$origin/app.wasm") {
            Write-Output "Application WASM HTTP $status"
            $appLoaded = $status -eq 200
        } elseif ($posts.ContainsKey($p.requestId) -and $url.TrimEnd('/') -ceq "$origin/cdn-cgi/rum") {
            Write-Output "Same-origin RUM POST HTTP $status"
            $reported = $status -ge 200 -and $status -lt 300
        }
    }
} finally {
    $socket.Dispose()
    $timeout.Dispose()
    if (!$proc.HasExited) { $proc.Kill($true); $proc.WaitForExit() }
    $proc.Dispose()
}
