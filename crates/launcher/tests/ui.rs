//! Run explicitly after xtask browser-smoke. The browser has a fresh profile,
//! no external DNS, no granted host directories and no access to any real vault.
#![cfg(all(debug_assertions, not(feature = "embed")))]
use base64::Engine;
use serde_json::{Value, json};
use std::{
    env, fs,
    io::{BufRead, BufReader},
    net::TcpStream,
    path::Path,
    process::{Child, Command, Stdio},
    thread::sleep,
    time::Duration,
};
use tungstenite::{Message, WebSocket};

type Result<T = ()> = std::result::Result<T, Box<dyn std::error::Error>>;
struct Process(Child);
impl Drop for Process {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

struct Browser(WebSocket<TcpStream>);
impl Browser {
    fn connect(profile: &Path) -> Result<Self> {
        let file = profile.join("DevToolsActivePort");
        for _ in 0..150 {
            sleep(Duration::from_millis(100));
            let Ok(text) = fs::read_to_string(&file) else {
                continue;
            };
            let mut lines = text.lines();
            if let (Some(port), Some(path)) = (lines.next(), lines.next()) {
                let stream = TcpStream::connect(("127.0.0.1", port.parse()?))?;
                stream.set_read_timeout(Some(Duration::from_secs(10)))?;
                let (socket, _) =
                    tungstenite::client(format!("ws://127.0.0.1:{port}{path}"), stream)?;
                return Ok(Self(socket));
            }
        }
        Err("Chromium startup timed out".into())
    }
    fn call(&mut self, method: &str, params: Value, session: Option<&str>) -> Result<Value> {
        let mut request = json!({"id":1,"method":method,"params":params});
        if let Some(id) = session {
            request["sessionId"] = id.into();
        }
        self.0.send(Message::text(request.to_string()))?;
        loop {
            let msg = self.0.read()?;
            let response: Value = serde_json::from_str(msg.to_text()?)?;
            if response["id"] == 1 {
                if !response["error"].is_null() {
                    return Err(format!("{method} failed").into());
                }
                return Ok(response["result"].clone());
            }
        }
    }
    fn drag_text(&mut self, tab: &Value, session: Option<&str>) -> Result {
        let doc = self.call("DOM.getDocument", json!({"depth":0}), session)?;
        let text = self.call(
            "DOM.querySelector",
            json!({"nodeId":doc["root"]["nodeId"],"selector":"#page-text span"}),
            session,
        )?;
        let bounds = self.call("DOM.getBoxModel", text, session)?;
        let b = &bounds["model"]["border"];
        let left = b[0].as_f64().ok_or("line start")? + 1.;
        let right = b[4].as_f64().ok_or("line end")? - 1.;
        let y = (b[1].as_f64().ok_or("line top")? + b[5].as_f64().ok_or("line bottom")?) / 2.;
        for (event, x, buttons) in [
            ("mousePressed", left, 1),
            ("mouseMoved", (left + right) / 2., 1),
            ("mouseMoved", right, 1),
            ("mouseReleased", right, 0),
        ] {
            self.call(
                "Input.dispatchMouseEvent",
                json!({"type":event,"x":x,"y":y,"button":"left","buttons":buttons,"clickCount":1}),
                session,
            )?;
        }
        for _ in 0..30 {
            sleep(Duration::from_millis(50));
            let result = self.call("Target.getTargetInfo", tab.clone(), None)?;
            if result["targetInfo"]["title"] == "SELECTED_OK" {
                return Ok(());
            }
        }
        Err("failed to drag-select the PDF heading".into())
    }

    fn run(&mut self, url: &str, mode: &str, expected: &str) -> Result {
        let tab = self.call(
            "Target.createTarget",
            json!({"url":format!("{url}#{mode}")}),
            None,
        )?;
        let id = json!({"targetId":tab["targetId"]});
        let mut last = String::new();
        for _ in 0..if mode == "large" { 12000 } else { 400 } {
            sleep(Duration::from_millis(100));
            let result = self.call("Target.getTargetInfo", id.clone(), None)?;
            let title = result["targetInfo"]["title"].as_str().unwrap_or_default();
            if title.starts_with("LIBRARY_FAILED") || title.starts_with("VAULT_FAILED") {
                return Err(title.to_owned().into());
            }
            if mode == "large"
                && title != last
                && (title.starts_with("Timing")
                    || title.starts_with("Seeding")
                    || title.starts_with("Waiting")
                    || title.starts_with("List "))
            {
                last = title.to_owned();
                if !title.starts_with("List ") || title.contains("索引已完成") {
                    println!("{title}");
                }
            }
            if !title.starts_with(expected) {
                continue;
            }
            if expected == "PREVIEW_OK" {
                let page = self.call(
                    "Target.attachToTarget",
                    json!({"targetId":id["targetId"],"flatten":true}),
                    None,
                )?;
                let session = page["sessionId"].as_str();
                let png = self.call("Page.captureScreenshot", json!({}), session)?;
                let bytes = base64::engine::general_purpose::STANDARD
                    .decode(png["data"].as_str().ok_or("missing image")?)?;
                let dir = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../target");
                fs::write(dir.join(format!("smoke-{mode}.png")), bytes)?;
                if mode == "reader" {
                    self.drag_text(&id, session)?;
                }
            }
            self.call("Target.closeTarget", id, None)?;
            println!("{mode}: {title}");
            return Ok(());
        }
        Err(format!("browser timeout in {mode}").into())
    }
}

#[test]
#[ignore = "requires xtask browser-smoke and EXPLORER_BROWSER (Chrome or Edge executable)"]
fn browser_smoke() -> Result {
    let mut server = Process(
        Command::new(env!("CARGO_BIN_EXE_www-explorer"))
            .arg("--serve-smoke")
            .stdout(Stdio::piped())
            .spawn()?,
    );
    let mut addr = String::new();
    BufReader::new(server.0.stdout.take().ok_or("missing address")?).read_line(&mut addr)?;
    let url = addr.trim();
    if !url.starts_with("http://127.0.0.1:") {
        return Err("invalid test server".into());
    }
    let dir = tempfile::tempdir()?;
    let mut process = Process(
        Command::new(env::var_os("EXPLORER_BROWSER").ok_or("set EXPLORER_BROWSER")?)
            .arg(format!("--user-data-dir={}", dir.path().display()))
            .args([
                "--headless=new",
                "--no-first-run",
                "--no-default-browser-check",
                "--disable-background-networking",
                "--no-pings",
                "--disable-sync",
                "--disable-extensions",
                "--disable-background-mode",
                "--disable-component-update",
                "--disable-default-apps",
                "--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.1",
                "--remote-debugging-port=0",
                "--window-size=1150,890",
                "about:blank",
            ])
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .spawn()?,
    );
    let mut browser = Browser::connect(dir.path())?;
    let result = if env::var_os("EXPLORER_LARGE").is_some() {
        browser.run(url, "large", "LIBRARY_OK")
    } else {
        [
            ("library", "LIBRARY_OK"),
            ("vault", "VAULT_OK"),
            ("scale", "LIBRARY_OK"),
            ("list", "PREVIEW_OK"),
            ("reader", "PREVIEW_OK"),
        ]
        .into_iter()
        .try_for_each(|(mode, status)| browser.run(url, mode, status))
    };
    let _ = browser.call("Browser.close", json!({}), None);
    for _ in 0..50 {
        if process.0.try_wait()?.is_some() {
            break;
        }
        sleep(Duration::from_millis(100));
    }
    result
}
