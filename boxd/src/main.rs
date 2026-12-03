//! boxd: a small service supervisor that understands systemd unit files.
//!
//!   boxd daemon              run the supervisor (stays in the foreground)
//!   boxd systemctl ...       talk to it
//!   boxd journalctl ...      read the logs
//!
//! Called as `systemctl` or `journalctl` (argv[0]) it behaves as that tool.

mod ctl;
mod daemon;
mod timefmt;
mod unit;

use std::path::Path;

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let tool = Path::new(&args[0]).file_name().map(|s| s.to_string_lossy().into_owned()).unwrap_or_default();
    let (mode, rest): (String, Vec<String>) = match tool.as_str() {
        "systemctl" | "journalctl" => (tool, args[1..].to_vec()),
        _ => (args.get(1).cloned().unwrap_or_default(), args.iter().skip(2).cloned().collect()),
    };
    let code = match mode.as_str() {
        "systemctl" => ctl::systemctl(&rest),
        "journalctl" => ctl::journalctl(&rest),
        "daemon" => run_daemon(),
        _ => {
            eprintln!("usage: boxd daemon | systemctl ... | journalctl ...");
            2
        }
    };
    std::process::exit(code);
}

fn run_daemon() -> i32 {
    // Children are reaped by their supervising threads; ignore SIGPIPE so a closed client can't kill us.
    // SAFETY: setting a signal disposition.
    unsafe {
        libc::signal(libc::SIGPIPE, libc::SIG_IGN);
    }
    let m = daemon::Manager::new(ctl::log_dir());
    let boot = m.clone();
    std::thread::spawn(move || {
        let target = std::env::var("BOXD_DEFAULT_TARGET").unwrap_or_else(|_| "multi-user.target".into());
        if let Err(e) = boot.start(&target) {
            eprintln!("boxd: {e}");
        }
    });
    match ctl::serve(m) {
        Ok(()) => 0,
        Err(e) => {
            eprintln!("boxd: {e}");
            1
        }
    }
}
