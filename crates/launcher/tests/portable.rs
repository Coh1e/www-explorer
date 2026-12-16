//! Run a standalone copy of the binary with a synthetic browser in a temporary
//! installation. No actual browser, daily profile or network service is used.

#[cfg(not(windows))]
fn main() {}

#[cfg(windows)]
fn main() -> Result<(), Box<dyn std::error::Error>> {
    use std::{env, fs, path::Path, process::Command};

    if env::args_os().any(|a| a.to_string_lossy().starts_with("--app=")) {
        return browser_fixture();
    }

    let sandbox = tempfile::tempdir()?;
    let installation = sandbox.path().join("mock programs");
    let portable = sandbox.path().join("portable");
    let profiles = sandbox.path().join("profiles");
    let witness = sandbox.path().join("observed.txt");
    let executable = portable.join("www-explorer.exe");
    fs::create_dir(&profiles)?;
    fs::create_dir(&portable)?;
    fs::copy(env!("CARGO_BIN_EXE_www-explorer"), &executable)?;
    let chrome = installation.join("Google/Chrome/Application/chrome.exe");
    let edge = installation.join("Microsoft/Edge/Application/msedge.exe");
    for fixture in [&chrome, &edge] {
        fs::create_dir_all(fixture.parent().ok_or("no mock program directory")?)?;
        fs::copy(env::current_exe()?, fixture)?;
    }

    let mut previous = None;
    for browser in ["chrome.exe", "msedge.exe"] {
        let mut child = Command::new(&executable)
            .current_dir(&portable)
            .env("ProgramFiles", &installation)
            .env("ProgramFiles(x86)", &installation)
            .env("LOCALAPPDATA", &installation)
            .env("TMP", &profiles)
            .env("TEMP", &profiles)
            .env("EXPLORER_TEST_WITNESS", &witness)
            .spawn()?;
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(20);
        loop {
            if let Some(exit) = child.try_wait()? {
                assert!(exit.success(), "launcher exited with {exit}");
                break;
            }
            if std::time::Instant::now() >= deadline {
                child.kill()?;
                child.wait()?;
                return Err("launcher did not shut down after fixture exit".into());
            }
            std::thread::sleep(std::time::Duration::from_millis(100));
        }
        let observation = fs::read_to_string(&witness)?;
        let mut lines = observation.lines();
        assert_eq!(lines.next(), Some(browser));
        let profile = Path::new(lines.next().ok_or("missing profile")?);
        assert!(profile.starts_with(&profiles));
        assert!(!profile.exists());
        assert_ne!(previous.as_deref(), Some(profile));
        previous = Some(profile.to_owned());
        let address = lines.next().ok_or("missing address")?.parse()?;
        assert!(
            std::net::TcpStream::connect_timeout(&address, std::time::Duration::from_millis(100),)
                .is_err()
        );
        assert_eq!(fs::read_dir(&portable)?.count(), 1);
        if browser == "chrome.exe" {
            fs::rename(&chrome, installation.join("inactive"))?;
        }
    }
    println!("Portable launch, isolated profile, browser fallback and teardown verified.");
    Ok(())
}

#[cfg(windows)]
fn browser_fixture() -> Result<(), Box<dyn std::error::Error>> {
    use std::{
        env, fs,
        io::{Read, Write},
        net::{Ipv4Addr, SocketAddr, TcpStream},
        path::Path,
    };

    let flag = |prefix: &str| env::args().find_map(|a| a.strip_prefix(prefix).map(str::to_owned));
    let profile = flag("--user-data-dir=").ok_or("missing temporary profile")?;
    assert!(Path::new(&profile).starts_with(env::temp_dir()));
    fs::write(Path::new(&profile).join("fake-cache"), b"synthetic")?;
    let url = flag("--app=http://").ok_or("missing application URL")?;
    let addr: SocketAddr = url.trim_end_matches('/').parse()?;
    assert_eq!(addr.ip(), Ipv4Addr::LOCALHOST);
    let mut stream = TcpStream::connect(addr)?;
    stream.set_read_timeout(Some(std::time::Duration::from_secs(5)))?;
    write!(stream, "GET / HTTP/1.1\r\nHost: {addr}\r\n\r\n")?;
    let mut response = Vec::new();
    stream.read_to_end(&mut response)?;
    assert!(response.starts_with(b"HTTP/1.1 200 OK\r\n"));
    assert!(!response.ends_with(b"\r\n\r\n"));
    let exe = env::current_exe()?;
    let filename = exe.file_name().ok_or("no browser name")?.to_string_lossy();
    fs::write(
        env::var("EXPLORER_TEST_WITNESS")?,
        format!("{filename}\n{profile}\n{addr}"),
    )?;
    Ok(())
}
