param([string]$Site = 'target/dom-smoke', [string]$Expected = 'PASS', [switch]$Probe, [switch]$Offline, [switch]$Large)
$ErrorActionPreference = 'Stop'
$out = "target/smoke-$([guid]::NewGuid())"
& ./c/launcher/build.ps1 -Site $Site -Output $out
$chrome = $env:EXPLORER_BROWSER
if (!$chrome) { $chrome = (Get-ChildItem target/chrome-for-testing-* -Recurse -Filter chrome.exe | Select-Object -First 1).FullName }
if (!$chrome) { throw 'Set EXPLORER_BROWSER to Chrome for Testing' }
$info = [Diagnostics.ProcessStartInfo]::new((Resolve-Path "$out/www-explorer.exe").Path, '--serve')
$info.UseShellExecute = $false
$info.RedirectStandardOutput = $true
$info.CreateNoWindow = $true
$server = [Diagnostics.Process]::Start($info)
try {
    $url = $server.StandardOutput.ReadLineAsync().WaitAsync([timespan]::FromSeconds(5)).Result
    if ($url -notmatch '^http://127\.0\.0\.1:\d+/$') { throw 'Invalid loopback URL' }
    if ($Large) { $url += '?large'; $Expected='LARGE PASS' }
    $dir = (Resolve-Path $out).Path
    $argsList = @('--headless','--disable-background-networking','--disable-sync','--no-first-run',
        '--disable-extensions','--no-default-browser-check','--disable-gpu','--enable-logging=stderr',
        '"--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.1"',
        '--disable-component-update','--disable-default-apps','--disable-background-mode','--enable-precise-memory-info',
        "--user-data-dir=`"$dir/profile`"", '--remote-debugging-port=0','about:blank')
    $proc = Start-Process -FilePath $chrome -ArgumentList $argsList -PassThru -WindowStyle Hidden -RedirectStandardOutput "$out/dom.txt" -RedirectStandardError "$out/log.txt"
    $deadline = [DateTime]::UtcNow.AddSeconds($(if ($Large -or ($Probe -and $Site -eq 'target/c2-probe')) { 900 } else { 30 }))
    $started = $false
    $disconnected = $false
    if ($Offline) { $Expected = 'OFFLINE PASS' }
    Write-Output "Browser evidence: $out"
    $active = "$dir/profile/DevToolsActivePort"
    $html = ''
    try {
        while (!$proc.HasExited -and [DateTime]::UtcNow -lt $deadline) {
            Start-Sleep -Milliseconds $(if ($Probe -and $started) { 1000 } else { 150 })
            if (!(Test-Path -LiteralPath $active)) { continue }
            $port = Get-Content -LiteralPath $active -TotalCount 1
            if (!$port) { continue }
            $tabs = Invoke-RestMethod "http://127.0.0.1:$port/json/list" -NoProxy
            $tab = $tabs | Where-Object { $_.type -eq 'page' } | Select-Object -First 1
            if (!$tab) { continue }
            $socket = [Net.WebSockets.ClientWebSocket]::new()
            $cancel = [Threading.CancellationTokenSource]::new(5000)
            try {
                $socket.ConnectAsync([uri]$tab.webSocketDebuggerUrl,$cancel.Token).GetAwaiter().GetResult() | Out-Null
                function Invoke-ExplorerDOM($id,$method,$parameters) {
                    $request = @{id=$id;method=$method;params=$parameters} | ConvertTo-Json -Compress
                    $bytes = [ArraySegment[byte]]::new([Text.Encoding]::UTF8.GetBytes($request))
                    $socket.SendAsync($bytes,'Text',$true,$cancel.Token).GetAwaiter().GetResult() | Out-Null
                    $buf = [ArraySegment[byte]]::new([byte[]]::new(65536))
                    do {
                        $reply = [IO.MemoryStream]::new()
                        do {
                            $result = $socket.ReceiveAsync($buf,$cancel.Token).GetAwaiter().GetResult()
                            $reply.Write($buf.Array,0,$result.Count)
                        } until ($result.EndOfMessage)
                        $obj = [Text.Encoding]::UTF8.GetString($reply.ToArray()) | ConvertFrom-Json -Depth 64
                        $reply.Dispose()
                    } until ($obj.id -eq $id)
                    return $obj.result
                }
                if ($tab.url -eq 'about:blank' -and !$started) {
                    $started = $true
                    $nav = Invoke-ExplorerDOM 3 'Page.navigate' @{url=$url}
                    if ($nav.errorText -eq 'net::ERR_ABORTED') { $started = $false; continue }
                    if ($nav.errorText) { throw $nav.errorText }
                    continue
                }
                $doc = Invoke-ExplorerDOM 1 'DOM.getDocument' @{depth=0}
                if ($Offline) {
                    $result = Invoke-ExplorerDOM 2 'Runtime.evaluate' @{expression='document.querySelector("main h1") && document.body.innerText.includes("离线缓存就绪") && (navigator.serviceWorker.controller ? "controlled" : "ready")';returnByValue=$true}
                    if (!$disconnected -and $result.result.value) {
                        $server.Kill()
                        $server.WaitForExit()
                        $disconnected = $true
                        Invoke-ExplorerDOM 4 'Page.reload' @{} | Out-Null
                    } elseif ($disconnected -and $result.result.value -eq 'controlled') {
                        $html = 'OFFLINE PASS'
                    }
                } elseif ($Probe) {
                    $html = (Invoke-ExplorerDOM 2 'DOM.getOuterHTML' @{nodeId=$doc.root.nodeId}).outerHTML
                } else {
                    $html = (Invoke-ExplorerDOM 2 'Runtime.evaluate' @{expression='document.querySelector("output")?.textContent || ""';returnByValue=$true}).result.value
                }
                if ($Probe -and $html -and $html.Contains('showDirectoryPicker') -and !$html.Contains('DOM KEY PASS')) {
                    Invoke-ExplorerDOM 4 'Input.dispatchKeyEvent' @{type='keyDown';key='j';code='KeyJ'} | Out-Null
                    Invoke-ExplorerDOM 5 'Input.dispatchKeyEvent' @{type='keyUp';key='j';code='KeyJ'} | Out-Null
                }
                if ($html -and ($html.Contains($Expected) -or (!$Probe -and $html.Contains('FAILED')))) { break }
            } finally { $socket.Dispose(); $cancel.Dispose() }
        }
    } finally {
        if (!$proc.HasExited) { $proc.Kill($true); $proc.WaitForExit() }
        $html | Set-Content "$out/dom.txt" -Encoding utf8NoBOM
    }
    if (!$html -or !$html.Contains($Expected)) {
        Get-Content "$out/log.txt" | Select-String 'CONSOLE|Uncaught|wasm' | Select-Object -Last 10
        throw "Browser check failed in $out"
    }
    if ($Probe -and $Site -eq 'target/c2-probe') {
        foreach ($needle in 'DOM KEY PASS','color: rgb(24, 60, 119)','showDirectoryPicker without activation: SecurityError',
            'READ PASS','write after close: TypeError','OFFICIAL WORKER PASS','pass=1 n=100000','pass=2 n=100000') {
            if (!$html.Contains($needle)) { throw "Missing observation $needle" }
        }
        if (!(Select-String -LiteralPath "$out/log.txt" -SimpleMatch 'window is not defined' -Quiet)) {
            throw 'C2Wasm worker behavior changed. Re-evaluate the binding choice.'
        }
    }
    Write-Output "Browser passed $Site ($out)"
} finally {
    if (!$server.HasExited) { $server.Kill(); $server.WaitForExit() }
    $server.Dispose()
}
