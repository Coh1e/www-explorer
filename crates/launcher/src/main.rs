#![cfg_attr(
    all(windows, feature = "embed", not(debug_assertions)),
    windows_subsystem = "windows"
)]

#[cfg(windows)]
mod browser;
#[cfg(any(not(feature = "embed"), test))]
mod bundle;
mod server;

use std::{env, ffi::OsString, io, process::ExitCode};

enum Mode {
    App,
    Serve(u16),
    #[cfg(all(debug_assertions, not(feature = "embed")))]
    ServeSmoke(u16),
}

fn parse(mut args: impl Iterator<Item = OsString>) -> io::Result<Mode> {
    let invalid = || io::Error::other("Usage: www-explorer [--serve [PORT]]");
    let serve: fn(u16) -> Mode = match args.next() {
        None => return Ok(Mode::App),
        Some(arg) if arg == "--serve" => Mode::Serve,
        #[cfg(all(debug_assertions, not(feature = "embed")))]
        Some(arg) if arg == "--serve-smoke" => Mode::ServeSmoke,
        _ => return Err(invalid()),
    };
    let port = match args.next() {
        None => 0,
        Some(p) => p
            .to_str()
            .and_then(|s| s.parse().ok())
            .ok_or_else(invalid)?,
    };
    if args.next().is_some() {
        return Err(invalid());
    }
    Ok(serve(port))
}

fn run(mode: Mode) -> io::Result<()> {
    let server = match mode {
        Mode::Serve(port) => server::Server::start(port)?,
        #[cfg(all(debug_assertions, not(feature = "embed")))]
        Mode::ServeSmoke(port) => server::Server::start_smoke(port)?,
        #[cfg(windows)]
        Mode::App => return browser::run(),
        #[cfg(not(windows))]
        Mode::App => return Err(io::Error::other("Use --serve outside Windows.")),
    };
    println!("http://{}/", server.address);
    server.wait()
}

fn main() -> ExitCode {
    match parse(env::args_os().skip(1)).and_then(run) {
        Ok(()) => ExitCode::SUCCESS,
        Err(error) => {
            eprintln!("www-explorer: {error}");
            #[cfg(all(windows, feature = "embed", not(debug_assertions)))]
            if env::args_os().len() == 1 {
                browser::error_dialog(&error);
            }
            ExitCode::FAILURE
        }
    }
}

#[cfg(test)]
#[test]
fn serve_only_accepts_a_port_number() {
    let parse_args = |args: &[&str]| parse(args.iter().copied().map(OsString::from));
    assert!(matches!(parse_args(&[]), Ok(Mode::App)));
    assert!(matches!(parse_args(&["--serve"]), Ok(Mode::Serve(0))));
    assert!(matches!(
        parse_args(&["--serve", "8787"]),
        Ok(Mode::Serve(8787))
    ));
    assert!(parse_args(&["--serve", "0.0.0.0:9000"]).is_err());
    assert!(parse_args(&["--serve", "4000", "data"]).is_err());
    #[cfg(all(debug_assertions, not(feature = "embed")))]
    {
        assert!(matches!(
            parse_args(&["--serve-smoke"]),
            Ok(Mode::ServeSmoke(0))
        ));
        assert!(matches!(
            parse_args(&["--serve-smoke", "8787"]),
            Ok(Mode::ServeSmoke(8787))
        ));
        assert!(parse_args(&["--serve-smoke", ".."]).is_err());
        assert!(parse_args(&["--serve-smoke", "8787", "data"]).is_err());
    }
    #[cfg(any(not(debug_assertions), feature = "embed"))]
    assert!(parse_args(&["--serve-smoke"]).is_err());
}
