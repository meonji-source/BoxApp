//! The command-line side (systemctl, journalctl) and the socket server the daemon answers on.

use crate::daemon::{normalize, read_log, Manager};
use crate::{timefmt, unit::*};
use std::{
    env, fs,
    io::{BufRead, BufReader, Read, Write},
    os::unix::{fs::symlink, net::{UnixListener, UnixStream}},
    path::{Path, PathBuf},
    sync::{atomic::{AtomicBool, Ordering}, Arc},
    thread,
    time::Duration,
};

pub fn run_dir() -> PathBuf {
    PathBuf::from(env::var("BOXD_RUN_DIR").unwrap_or_else(|_| "/run/boxd".into()))
}
pub fn log_dir() -> PathBuf {
    PathBuf::from(env::var("BOXD_LOG_DIR").unwrap_or_else(|_| "/var/log/boxd".into()))
}
fn sock_path() -> PathBuf {
    run_dir().join("boxd.sock")
}

fn hostname() -> String {
    fs::read_to_string("/etc/hostname").map(|s| s.trim().to_string()).ok().filter(|s| !s.is_empty()).unwrap_or_else(|| "box".into())
}

/// Journal lines for the given units, oldest first, the last `n` of them.
pub fn journal_text(dir: &Path, units: &[String], n: usize, cat: bool) -> String {
    let mut all: Vec<(u128, String)> = Vec::new();
    let host = hostname();
    for u in units {
        for (t, pid, msg) in read_log(dir, u) {
            let line = if cat {
                msg
            } else {
                let id = u.strip_suffix(".service").unwrap_or(u);
                let tag = if pid == 0 { id.to_string() } else { format!("{id}[{pid}]") };
                format!("{} {host} {tag}: {msg}", timefmt::short_ms(t))
            };
            all.push((t, line));
        }
    }
    all.sort_by_key(|(t, _)| *t);
    let start = all.len().saturating_sub(n);
    let mut out = String::new();
    for (_, l) in &all[start..] {
        out += l;
        out.push('\n');
    }
    out
}

// ---------------- server ----------------

pub fn serve(m: Arc<Manager>) -> std::io::Result<()> {
    fs::create_dir_all(run_dir())?;
    let path = sock_path();
    if UnixStream::connect(&path).is_ok() {
        return Err(std::io::Error::other("boxd is already running"));
    }
    let _ = fs::remove_file(&path);
    let listener = UnixListener::bind(&path)?;
    let quit = Arc::new(AtomicBool::new(false));
    for conn in listener.incoming() {
        let Ok(stream) = conn else { continue };
        let (m2, quit2) = (m.clone(), quit.clone());
        thread::spawn(move || {
            handle(&m2, stream, &quit2);
        });
        if quit.load(Ordering::Relaxed) {
            break;
        }
    }
    Ok(())
}

fn handle(m: &Arc<Manager>, stream: UnixStream, quit: &AtomicBool) {
    let mut line = String::new();
    if BufReader::new(&stream).read_line(&mut line).is_err() {
        return;
    }
    let parts: Vec<&str> = line.trim_end_matches('\n').split('\t').collect();
    let (code, body) = dispatch(m, &parts, quit);
    let mut s = &stream;
    let _ = write!(s, "{code}\n{body}");
}

fn result(r: Result<(), String>) -> (i32, String) {
    match r {
        Ok(()) => (0, String::new()),
        Err(e) => (1, format!("{e}\n")),
    }
}

fn dispatch(m: &Arc<Manager>, p: &[&str], quit: &AtomicBool) -> (i32, String) {
    let cmd = p.first().copied().unwrap_or("");
    let args = &p[1.min(p.len())..];
    let first = args.first().copied().unwrap_or("");
    match cmd {
        "start" => result(args.iter().try_for_each(|u| m.start(u))),
        "stop" => result(args.iter().try_for_each(|u| m.stop(u))),
        "restart" => result(args.iter().try_for_each(|u| m.restart(u))),
        "try-restart" => result(args.iter().try_for_each(|u| match m.get(u) {
            Ok(us) if us.state().active == crate::daemon::Active::Active => m.restart(u),
            _ => Ok(()),
        })),
        "reload" => result(args.iter().try_for_each(|u| m.reload(u))),
        "status" => m.status_text(first),
        "is-active" => {
            let st = m.get(first).map(|u| u.state().active.name()).unwrap_or("inactive");
            (if st == "active" { 0 } else { 3 }, format!("{st}\n"))
        }
        "is-failed" => {
            let st = m.get(first).map(|u| u.state().active.name()).unwrap_or("inactive");
            (if st == "failed" { 0 } else { 1 }, format!("{st}\n"))
        }
        "list-plain" => (0, m.list_plain()),
        "list-units" => (0, m.list_units(args.first() == Some(&"all"))),
        "show" => {
            let value = args.first() == Some(&"value");
            let unit = args.get(1).copied().unwrap_or("");
            let props: Vec<String> = args[2.min(args.len())..].iter().map(|s| s.to_string()).collect();
            m.show_text(unit, &props, value)
        }
        "daemon-reload" => {
            m.daemon_reload();
            (0, String::new())
        }
        "shutdown" => {
            m.stop_all();
            quit.store(true, Ordering::Relaxed);
            let _ = fs::remove_file(sock_path());
            // wake the accept loop, then leave
            thread::spawn(|| {
                thread::sleep(Duration::from_millis(100));
                std::process::exit(0);
            });
            (0, String::new())
        }
        "ping" => (0, "pong\n".into()),
        _ => (2, format!("Unknown command {cmd}\n")),
    }
}

fn ask(parts: &[&str]) -> Result<(i32, String), String> {
    let mut s = UnixStream::connect(sock_path()).map_err(|_| "System has not been booted with boxd (daemon is not running).".to_string())?;
    writeln!(s, "{}", parts.join("\t")).map_err(|e| e.to_string())?;
    let mut text = String::new();
    s.read_to_string(&mut text).map_err(|e| e.to_string())?;
    let (code, body) = text.split_once('\n').unwrap_or(("1", ""));
    Ok((code.trim().parse().unwrap_or(1), body.to_string()))
}

// ---------------- systemctl ----------------

fn emit(code: i32, body: &str) -> i32 {
    print!("{body}");
    code
}

pub fn systemctl(args: &[String]) -> i32 {
    let mut flags: Vec<&str> = Vec::new();
    let mut rest: Vec<String> = Vec::new();
    let mut joined: Vec<String> = Vec::new();
    let mut it = args.iter();
    while let Some(a) = it.next() {
        if a == "-p" || a == "--property" {
            joined.push(format!("--property={}", it.next().cloned().unwrap_or_default()));
        } else {
            joined.push(a.clone());
        }
    }
    for a in &joined {
        if a.starts_with('-') && a.len() > 1 {
            flags.push(a);
        } else {
            rest.push(a.clone());
        }
    }
    let now = flags.contains(&"--now");
    let all = flags.iter().any(|f| *f == "-a" || *f == "--all");
    let quiet = flags.iter().any(|f| *f == "-q" || *f == "--quiet");
    let Some(cmd) = rest.first().cloned() else {
        return emit(0, &ask(&["list-units", ""]).map(|r| r.1).unwrap_or_else(|e| format!("{e}\n")));
    };
    let units: Vec<String> = rest[1..].iter().map(|u| normalize(u)).collect();
    let need = |n: usize| units.len() >= n;
    if !need(1) && !matches!(cmd.as_str(), "list-units" | "list-plain" | "list-unit-files" | "daemon-reload" | "daemon-reexec" | "poweroff" | "reboot" | "halt" | "list-jobs" | "is-system-running" | "get-default") {
        eprintln!("Too few arguments.");
        return 1;
    }
    match cmd.as_str() {
        "enable" | "disable" | "mask" | "unmask" | "is-enabled" | "cat" | "list-unit-files" | "get-default" => offline(&cmd, &units, now, quiet),
        "start" | "stop" | "restart" | "reload" | "try-restart" | "reload-or-restart" | "condrestart" => {
            let c = match cmd.as_str() {
                "reload-or-restart" => "restart",
                "condrestart" => "try-restart",
                c => c,
            };
            let mut parts = vec![c];
            parts.extend(units.iter().map(String::as_str));
            match ask(&parts) {
                Ok((code, body)) => emit(code, &body),
                Err(e) => {
                    eprintln!("{e}");
                    1
                }
            }
        }
        "status" | "is-active" | "is-failed" => {
            let mut worst = 0;
            for u in &units {
                match ask(&[&cmd, u]) {
                    Ok((code, body)) => {
                        if !quiet {
                            print!("{body}");
                        }
                        worst = worst.max(code);
                    }
                    Err(e) => {
                        eprintln!("{e}");
                        return 1;
                    }
                }
            }
            worst
        }
        "show" => {
            let mut parts = vec!["show", if flags.contains(&"--value") { "value" } else { "" }, units[0].as_str()];
            let props: Vec<String> = flags.iter().filter_map(|f| f.strip_prefix("--property=").or_else(|| f.strip_prefix("-p")).map(|s| s.to_string())).flat_map(|s| s.split(',').map(String::from).collect::<Vec<_>>()).collect();
            parts.extend(props.iter().map(String::as_str));
            ask(&parts).map(|(c, b)| emit(c, &b)).unwrap_or_else(|e| {
                eprintln!("{e}");
                1
            })
        }
        "list-plain" => ask(&["list-plain"]).map(|(c, b)| emit(c, &b)).unwrap_or_else(|e| {
            eprintln!("{e}");
            1
        }),
        "list-units" => ask(&["list-units", if all { "all" } else { "" }]).map(|(c, b)| emit(c, &b)).unwrap_or_else(|e| {
            eprintln!("{e}");
            1
        }),
        "daemon-reload" | "daemon-reexec" => ask(&["daemon-reload"]).map(|(c, _)| c).unwrap_or(1),
        "poweroff" | "reboot" | "halt" => ask(&["shutdown"]).map(|(c, _)| c).unwrap_or(1),
        "is-system-running" => {
            println!("running");
            0
        }
        "list-jobs" => {
            println!("No jobs running.");
            0
        }
        other => {
            eprintln!("Unknown command verb {other}.");
            1
        }
    }
}

fn target_wants(unit: &Unit) -> Vec<(String, &'static str)> {
    let mut v: Vec<(String, &'static str)> = unit.wanted_by.iter().map(|t| (t.clone(), "wants")).collect();
    v.extend(unit.required_by.iter().map(|t| (t.clone(), "requires")));
    v
}

/// Commands that only touch files and so work without a running daemon.
fn offline(cmd: &str, units: &[String], now: bool, quiet: bool) -> i32 {
    let dir = enable_dir();
    let mut status = 0;
    if cmd == "get-default" {
        println!("multi-user.target");
        return 0;
    }
    if cmd == "list-unit-files" {
        let mut seen = std::collections::BTreeMap::new();
        for d in unit_dirs() {
            if let Ok(rd) = fs::read_dir(&d) {
                for e in rd.flatten() {
                    let n = e.file_name().to_string_lossy().into_owned();
                    if (n.ends_with(".service") || n.ends_with(".target") || n.ends_with(".timer") || n.ends_with(".socket")) && !n.contains("@.") {
                        seen.entry(n).or_insert(e.path());
                    }
                }
            }
        }
        println!("{:<40} {}", "UNIT FILE", "STATE");
        for (n, p) in &seen {
            let state = if is_masked(p) { "masked".to_string() } else { load(n).map(|u| Manager::enabled_state(&u).to_string()).unwrap_or_default() };
            println!("{n:<40} {state}");
        }
        println!("\n{} unit files listed.", seen.len());
        return 0;
    }
    for name in units {
        match cmd {
            "cat" => match find_file(name).and_then(|p| fs::read_to_string(&p).ok().map(|t| (p, t))) {
                Some((p, t)) => println!("# {}\n{t}", p.display()),
                None => {
                    eprintln!("No files found for {name}.");
                    status = 1;
                }
            },
            "is-enabled" => match load(name) {
                Ok(u) => {
                    let s = Manager::enabled_state(&u);
                    if !quiet {
                        println!("{s}");
                    }
                    if !matches!(s, "enabled" | "static") {
                        status = 1;
                    }
                }
                Err(_) => {
                    eprintln!("Failed to get unit file state for {name}: No such file or directory");
                    status = 1;
                }
            },
            "mask" => {
                let p = dir.join(name);
                let _ = fs::create_dir_all(&dir);
                let _ = fs::remove_file(&p);
                match symlink("/dev/null", &p) {
                    Ok(()) => println!("Created symlink {} -> /dev/null.", p.display()),
                    Err(e) => {
                        eprintln!("Failed to mask {name}: {e}");
                        status = 1;
                    }
                }
            }
            "unmask" => {
                let p = dir.join(name);
                if is_masked(&p) {
                    let _ = fs::remove_file(&p);
                    println!("Removed {}.", p.display());
                }
            }
            "enable" | "disable" => {
                let unit = match load(name) {
                    Ok(u) if u.path.is_some() => u,
                    _ => {
                        eprintln!("Failed to {cmd} unit: Unit file {name} does not exist.");
                        status = 1;
                        continue;
                    }
                };
                let targets = {
                    let t = target_wants(&unit);
                    if t.is_empty() { vec![] } else { t }
                };
                if targets.is_empty() && cmd == "enable" {
                    eprintln!("The unit files have no installation config (WantedBy=, RequiredBy=); {name} is static.");
                }
                for (t, kind) in targets {
                    let d = dir.join(format!("{t}.{kind}"));
                    let link = d.join(name);
                    if cmd == "enable" {
                        let _ = fs::create_dir_all(&d);
                        if !link.exists() && fs::symlink_metadata(&link).is_err() {
                            match symlink(unit.path.as_ref().unwrap(), &link) {
                                Ok(()) => println!("Created symlink {} -> {}.", link.display(), unit.path.as_ref().unwrap().display()),
                                Err(e) => {
                                    eprintln!("Failed to enable {name}: {e}");
                                    status = 1;
                                }
                            }
                        }
                    } else if fs::symlink_metadata(&link).is_ok() {
                        let _ = fs::remove_file(&link);
                        println!("Removed {}.", link.display());
                    }
                }
                if now {
                    let verb = if cmd == "enable" { "start" } else { "stop" };
                    match ask(&[verb, name]) {
                        Ok((c, b)) => {
                            eprint!("{b}");
                            status = status.max(c);
                        }
                        Err(e) => {
                            eprintln!("{e}");
                            status = 1;
                        }
                    }
                }
            }
            _ => {}
        }
    }
    status
}

// ---------------- journalctl ----------------

pub fn journalctl(args: &[String]) -> i32 {
    let mut units: Vec<String> = Vec::new();
    let mut n: Option<usize> = None;
    let mut follow = false;
    let mut cat = false;
    let mut i = 0;
    while i < args.len() {
        let a = args[i].as_str();
        let mut next = || {
            i += 1;
            args.get(i).cloned().unwrap_or_default()
        };
        match a {
            "-u" | "--unit" => units.push(normalize(&next())),
            "-n" | "--lines" => n = next().parse().ok(),
            "-f" | "--follow" => follow = true,
            "-o" | "--output" => cat = next() == "cat",
            "--no-pager" | "-q" | "--quiet" | "-e" | "--system" | "-x" => {}
            _ => {
                if let Some(v) = a.strip_prefix("--unit=") {
                    units.push(normalize(v));
                } else if let Some(v) = a.strip_prefix("--lines=") {
                    n = v.parse().ok();
                } else if let Some(v) = a.strip_prefix("-n").filter(|v| !v.is_empty()) {
                    n = v.parse().ok();
                } else if let Some(v) = a.strip_prefix("-u").filter(|v| !v.is_empty()) {
                    units.push(normalize(v));
                } else if a == "--output=cat" {
                    cat = true;
                }
            }
        }
        i += 1;
    }
    let dir = log_dir();
    if units.is_empty() {
        units = fs::read_dir(&dir)
            .map(|rd| rd.flatten().filter_map(|e| e.file_name().to_string_lossy().strip_suffix(".log").map(String::from)).collect())
            .unwrap_or_default();
    }
    let limit = n.unwrap_or(if follow { 10 } else { usize::MAX });
    let text = journal_text(&dir, &units, limit, cat);
    print!("{text}");
    let _ = std::io::stdout().flush();
    if follow {
        let mut shown = read_total(&dir, &units);
        loop {
            thread::sleep(Duration::from_millis(300));
            let total = read_total(&dir, &units);
            if total > shown {
                let all = journal_text(&dir, &units, usize::MAX, cat);
                let lines: Vec<&str> = all.lines().collect();
                for l in lines.iter().skip(shown) {
                    println!("{l}");
                }
                shown = lines.len();
                let _ = std::io::stdout().flush();
            }
        }
    }
    0
}

fn read_total(dir: &Path, units: &[String]) -> usize {
    units.iter().map(|u| read_log(dir, u).len()).sum()
}
