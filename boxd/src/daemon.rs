//! The supervisor itself: starts and stops units, restarts them, orders them by their dependencies and
//! keeps their output in log files.

use crate::{timefmt, unit::*};
use std::{
    collections::{HashMap, VecDeque},
    fs::{self, OpenOptions},
    io::{BufRead, BufReader, Write},
    os::unix::process::{CommandExt, ExitStatusExt},
    path::{Path, PathBuf},
    process::{Child, Command, ExitStatus, Stdio},
    sync::{
        atomic::{AtomicBool, Ordering},
        Arc, Condvar, Mutex,
    },
    thread,
    time::{Duration, Instant, SystemTime},
};

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Active {
    Inactive,
    Activating,
    Active,
    Deactivating,
    Failed,
}

impl Active {
    pub fn name(self) -> &'static str {
        match self {
            Active::Inactive => "inactive",
            Active::Activating => "activating",
            Active::Active => "active",
            Active::Deactivating => "deactivating",
            Active::Failed => "failed",
        }
    }
}

#[derive(Clone)]
pub struct Rt {
    pub active: Active,
    pub sub: String,
    pub pid: Option<i32>,
    pub since: SystemTime,
    pub result: String,
}

pub struct Us {
    pub name: String,
    pub unit: Mutex<Unit>,
    pub rt: Mutex<Rt>,
    cv: Condvar,
    stop: AtomicBool,
}

pub struct Manager {
    units: Mutex<HashMap<String, Arc<Us>>>,
    pub log_dir: PathBuf,
}

pub fn normalize(name: &str) -> String {
    if name.contains('.') { name.to_string() } else { format!("{name}.service") }
}

impl Us {
    fn set(&self, active: Active, sub: &str, pid: Option<i32>) {
        let mut rt = self.rt.lock().unwrap();
        if rt.active != active {
            rt.since = SystemTime::now();
        }
        rt.active = active;
        rt.sub = sub.to_string();
        rt.pid = pid;
        self.cv.notify_all();
    }

    fn fail(&self, result: &str) {
        let mut rt = self.rt.lock().unwrap();
        rt.active = Active::Failed;
        rt.sub = "failed".into();
        rt.pid = None;
        rt.result = result.to_string();
        rt.since = SystemTime::now();
        self.cv.notify_all();
    }

    pub fn state(&self) -> Rt {
        self.rt.lock().unwrap().clone()
    }

    /// Waits until `done` holds for the state, or `timeout` passes.
    fn wait(&self, timeout: Duration, done: impl Fn(&Rt) -> bool) -> Rt {
        let guard = self.rt.lock().unwrap();
        let (guard, _) = self.cv.wait_timeout_while(guard, timeout, |rt| !done(rt)).unwrap();
        guard.clone()
    }
}

fn base_env(unit: &Unit) -> HashMap<String, String> {
    let mut env: HashMap<String, String> = HashMap::new();
    env.insert("PATH".into(), "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin".into());
    env.insert("HOME".into(), "/root".into());
    env.insert("USER".into(), "root".into());
    env.insert("LOGNAME".into(), "root".into());
    env.insert("SHELL".into(), "/bin/sh".into());
    env.insert("LANG".into(), "C.UTF-8".into());
    env.insert("INVOCATION_ID".into(), format!("{:032x}", std::process::id() as u128 * 7919));
    for (path, optional) in &unit.service.env_files {
        match fs::read_to_string(path) {
            Ok(text) => {
                for line in text.lines() {
                    let line = line.trim();
                    if line.is_empty() || line.starts_with('#') || line.starts_with(';') {
                        continue;
                    }
                    if let Some((k, v)) = line.split_once('=') {
                        let v = v.trim();
                        let v = v.strip_prefix('"').and_then(|x| x.strip_suffix('"')).or_else(|| v.strip_prefix('\'').and_then(|x| x.strip_suffix('\''))).unwrap_or(v);
                        env.insert(k.trim().to_string(), v.to_string());
                    }
                }
            }
            Err(e) if !*optional => eprintln!("boxd: {}: {e}", path),
            Err(_) => {}
        }
    }
    for (k, v) in &unit.service.environment {
        env.insert(k.clone(), v.clone());
    }
    env
}

/// (uid, gid, home) for a user name or number.
fn lookup_user(name: &str) -> Option<(u32, u32)> {
    if let Ok(n) = name.parse() {
        return Some((n, n));
    }
    let text = fs::read_to_string("/etc/passwd").ok()?;
    text.lines().find_map(|l| {
        let f: Vec<&str> = l.split(':').collect();
        (f.len() > 3 && f[0] == name).then(|| Some((f[2].parse().ok()?, f[3].parse().ok()?)))?
    })
}

fn lookup_group(name: &str) -> Option<u32> {
    if let Ok(n) = name.parse() {
        return Some(n);
    }
    let text = fs::read_to_string("/etc/group").ok()?;
    text.lines().find_map(|l| {
        let f: Vec<&str> = l.split(':').collect();
        (f.len() > 2 && f[0] == name).then(|| f[2].parse().ok())?
    })
}

fn find_in_path(exe: &str, env: &HashMap<String, String>) -> String {
    if exe.contains('/') {
        return exe.to_string();
    }
    for dir in env.get("PATH").map(String::as_str).unwrap_or("/usr/bin:/bin").split(':') {
        let p = Path::new(dir).join(exe);
        if p.exists() {
            return p.to_string_lossy().into_owned();
        }
    }
    exe.to_string()
}

fn log_path(log_dir: &Path, unit: &str) -> PathBuf {
    log_dir.join(format!("{unit}.log"))
}

pub fn now_ms() -> u128 {
    SystemTime::now().duration_since(SystemTime::UNIX_EPOCH).map(|d| d.as_millis()).unwrap_or(0)
}

/// Copies a pipe into the unit's log file, one line at a time.
fn pump(log_dir: PathBuf, unit: String, pid: u32, pipe: impl std::io::Read + Send + 'static) {
    thread::spawn(move || {
        let path = log_path(&log_dir, &unit);
        let mut file = OpenOptions::new().create(true).append(true).open(&path).ok();
        let mut count = 0u32;
        for line in BufReader::new(pipe).split(b'\n').map_while(Result::ok) {
            let text = String::from_utf8_lossy(&line);
            if let Some(f) = file.as_mut() {
                let _ = writeln!(f, "{}\t{}\t{}", now_ms(), pid, text);
            }
            count += 1;
            if count % 200 == 0 && fs::metadata(&path).map(|m| m.len() > 2_000_000).unwrap_or(false) {
                let _ = fs::rename(&path, path.with_extension("log.1"));
                file = OpenOptions::new().create(true).append(true).open(&path).ok();
            }
        }
    });
}

fn system_message(log_dir: &Path, unit: &str, text: &str) {
    if let Ok(mut f) = OpenOptions::new().create(true).append(true).open(log_path(log_dir, unit)) {
        let _ = writeln!(f, "{}\t0\t{}", now_ms(), text);
    }
}

fn spawn_cmd(m: &Manager, unit: &Unit, exec: &Exec, env: &HashMap<String, String>) -> std::io::Result<Child> {
    let mut words: Vec<String> = exec.words.iter().map(|w| specifiers(w, &unit.name)).collect();
    if exec.expand {
        words = words.iter().map(|w| expand_env(w, env)).collect();
    }
    if words.is_empty() {
        return Err(std::io::Error::other("empty command"));
    }
    let exe = find_in_path(&words[0], env);
    let mut cmd = Command::new(&exe);
    if exec.argv0 && words.len() > 1 {
        cmd.arg0(&words[1]);
        cmd.args(&words[2..]);
    } else {
        cmd.args(&words[1..]);
    }
    cmd.env_clear().envs(env);
    if let Some(dir) = &unit.service.working_dir {
        cmd.current_dir(dir);
    }
    cmd.stdin(Stdio::null());
    if unit.service.stdout_null {
        cmd.stdout(Stdio::null()).stderr(Stdio::null());
    } else {
        cmd.stdout(Stdio::piped()).stderr(Stdio::piped());
    }
    let ids = match &unit.service.user {
        Some(u) => {
            let (uid, gid) = lookup_user(u).ok_or_else(|| std::io::Error::other(format!("unknown user {u}")))?;
            let gid = match &unit.service.group {
                Some(g) => lookup_group(g).ok_or_else(|| std::io::Error::other(format!("unknown group {g}")))?,
                None => gid,
            };
            Some((uid, gid))
        }
        None => None,
    };
    // SAFETY: only async-signal-safe calls between fork and exec.
    unsafe {
        cmd.pre_exec(move || {
            libc::setsid();
            if let Some((uid, gid)) = ids {
                if libc::setgid(gid) != 0 || libc::setuid(uid) != 0 {
                    return Err(std::io::Error::last_os_error());
                }
            }
            Ok(())
        });
    }
    let mut child = cmd.spawn().map_err(|e| std::io::Error::new(e.kind(), format!("{exe}: {e}")))?;
    if let Some(o) = child.stdout.take() {
        pump(m.log_dir.clone(), unit.name.clone(), child.id(), o);
    }
    if let Some(e) = child.stderr.take() {
        pump(m.log_dir.clone(), unit.name.clone(), child.id(), e);
    }
    Ok(child)
}

fn killpg(pid: i32, sig: i32) {
    // SAFETY: plain signal delivery.
    unsafe {
        libc::kill(-pid, sig);
    }
}

fn describe(status: &ExitStatus) -> String {
    match (status.code(), status.signal()) {
        (Some(c), _) => format!("exit-code ({c})"),
        (_, Some(s)) => format!("signal ({s})"),
        _ => "unknown".into(),
    }
}

/// Runs a command to the end. Ok(true) on exit status 0.
fn run_sync(m: &Manager, us: &Us, unit: &Unit, exec: &Exec, env: &HashMap<String, String>, timeout: f64) -> Result<bool, String> {
    let mut child = spawn_cmd(m, unit, exec, env).map_err(|e| e.to_string())?;
    let start = Instant::now();
    loop {
        match child.try_wait() {
            Ok(Some(status)) => return Ok(status.success()),
            Ok(None) => {}
            Err(e) => return Err(e.to_string()),
        }
        if start.elapsed().as_secs_f64() > timeout || us.stop.load(Ordering::Relaxed) {
            killpg(child.id() as i32, libc::SIGKILL);
            let _ = child.wait();
            return Err(if us.stop.load(Ordering::Relaxed) { "stopped".into() } else { "timeout".into() });
        }
        thread::sleep(Duration::from_millis(20));
    }
}

fn restart_wanted(policy: Restart, status: &Result<ExitStatus, String>) -> bool {
    let (success, by_signal) = match status {
        Ok(s) => (s.success(), s.signal().is_some()),
        Err(_) => (false, false), // could not start / timed out
    };
    match policy {
        Restart::No => false,
        Restart::Always => true,
        Restart::OnSuccess => success,
        Restart::OnFailure => !success,
        Restart::OnAbnormal => !success && (by_signal || status.is_err()),
        Restart::OnAbort => by_signal,
    }
}

/// Stops the main process: ExecStop, then the kill signal, then SIGKILL after the timeout.
fn stop_main(m: &Manager, us: &Us, unit: &Unit, env: &HashMap<String, String>, child: &mut Option<Child>, pid: Option<i32>) {
    us.set(Active::Deactivating, "stop", pid);
    let mut stop_env = env.clone();
    if let Some(p) = pid {
        stop_env.insert("MAINPID".into(), p.to_string());
    }
    us.stop.store(false, Ordering::Relaxed); // so the ExecStop commands themselves are not cut short
    for e in &unit.service.exec_stop {
        let _ = run_sync(m, us, unit, e, &stop_env, unit.service.timeout_stop);
    }
    let svc = &unit.service;
    let alive = |child: &mut Option<Child>| match child {
        Some(c) => matches!(c.try_wait(), Ok(None)),
        // forked daemons: no child handle, look at the pid
        None => pid.map(|p| unsafe { libc::kill(p, 0) } == 0).unwrap_or(false),
    };
    if let Some(p) = pid {
        match svc.kill_mode {
            KillMode::ControlGroup => killpg(p, svc.kill_signal),
            KillMode::Process | KillMode::Mixed => unsafe {
                libc::kill(p, svc.kill_signal);
            },
            KillMode::None => {}
        }
        us.set(Active::Deactivating, "stop-sigterm", pid);
        let start = Instant::now();
        while alive(child) && start.elapsed().as_secs_f64() < svc.timeout_stop {
            thread::sleep(Duration::from_millis(50));
        }
        if alive(child) {
            us.set(Active::Deactivating, "stop-sigkill", pid);
            killpg(p, libc::SIGKILL);
            unsafe {
                libc::kill(p, libc::SIGKILL);
            }
        } else if svc.kill_mode == KillMode::Mixed || svc.kill_mode == KillMode::ControlGroup {
            killpg(p, libc::SIGKILL); // stragglers of the same group
        }
    }
    if let Some(c) = child {
        let _ = c.wait();
    }
    for e in &unit.service.exec_stop_post {
        let _ = run_sync(m, us, unit, e, &stop_env, unit.service.timeout_stop);
    }
}

fn read_pid_file(path: &str) -> Option<i32> {
    fs::read_to_string(path).ok()?.trim().parse().ok()
}

fn supervise(m: Arc<Manager>, us: Arc<Us>) {
    let unit = us.unit.lock().unwrap().clone();
    us.stop.store(false, Ordering::Relaxed);
    if unit.kind() != "service" {
        us.set(Active::Active, if unit.kind() == "target" { "active" } else { "running" }, None);
        while !us.stop.load(Ordering::Relaxed) {
            thread::sleep(Duration::from_millis(50));
        }
        us.set(Active::Inactive, "dead", None);
        return;
    }
    let svc = unit.service.clone();
    let env = base_env(&unit);
    let mut starts: VecDeque<Instant> = VecDeque::new();
    'run: loop {
        starts.push_back(Instant::now());
        while starts.front().map(|t| t.elapsed().as_secs_f64() > svc.start_limit_interval).unwrap_or(false) {
            starts.pop_front();
        }
        if starts.len() as u32 > svc.start_limit_burst {
            system_message(&m.log_dir, &unit.name, "Start request repeated too quickly.");
            us.fail("start-limit-hit");
            return;
        }
        us.set(Active::Activating, "start-pre", None);
        for e in &svc.exec_start_pre {
            match run_sync(&m, &us, &unit, e, &env, svc.timeout_start) {
                Ok(true) => {}
                Ok(false) if e.ignore_failure => {}
                Err(ref s) if s == "stopped" => {
                    us.set(Active::Inactive, "dead", None);
                    return;
                }
                other => {
                    system_message(&m.log_dir, &unit.name, &format!("ExecStartPre failed: {other:?}"));
                    us.fail("exit-code");
                    return;
                }
            }
        }

        let outcome: Result<ExitStatus, String>;
        let mut stopped_by_request = false;
        match svc.typ {
            SType::Oneshot => {
                let mut result: Result<ExitStatus, String> = Ok(ExitStatus::from_raw(0));
                us.set(Active::Activating, "start", None);
                for e in &svc.exec_start {
                    match spawn_cmd(&m, &unit, e, &env) {
                        Ok(mut child) => {
                            let begin = Instant::now();
                            let status = loop {
                                if let Ok(Some(s)) = child.try_wait() {
                                    break Ok(s);
                                }
                                if us.stop.load(Ordering::Relaxed) {
                                    stopped_by_request = true;
                                    killpg(child.id() as i32, libc::SIGKILL);
                                    let _ = child.wait();
                                    break Err("stopped".to_string());
                                }
                                if begin.elapsed().as_secs_f64() > svc.timeout_start {
                                    killpg(child.id() as i32, libc::SIGKILL);
                                    let _ = child.wait();
                                    break Err("timeout".to_string());
                                }
                                thread::sleep(Duration::from_millis(20));
                            };
                            match &status {
                                Ok(s) if !s.success() && e.ignore_failure => {}
                                Ok(s) if s.success() => {}
                                _ => {
                                    result = status;
                                    break;
                                }
                            }
                        }
                        Err(err) => {
                            system_message(&m.log_dir, &unit.name, &format!("Failed to start: {err}"));
                            result = Err(err.to_string());
                            break;
                        }
                    }
                }
                if stopped_by_request {
                    us.set(Active::Inactive, "dead", None);
                    return;
                }
                if result.as_ref().map(|s| s.success()).unwrap_or(false) && svc.remain_after_exit {
                    us.set(Active::Active, "exited", None);
                    while !us.stop.load(Ordering::Relaxed) {
                        thread::sleep(Duration::from_millis(50));
                    }
                    let mut none = None;
                    stop_main(&m, &us, &unit, &env, &mut none, None);
                    us.set(Active::Inactive, "dead", None);
                    return;
                }
                outcome = result;
            }
            SType::Simple | SType::Forking => {
                us.set(Active::Activating, "start", None);
                let exec = match svc.exec_start.first() {
                    Some(e) => e.clone(),
                    None => {
                        us.fail("exit-code");
                        return;
                    }
                };
                let mut child = match spawn_cmd(&m, &unit, &exec, &env) {
                    Ok(c) => Some(c),
                    Err(e) => {
                        system_message(&m.log_dir, &unit.name, &format!("Failed to start: {e}"));
                        None
                    }
                };
                let Some(mut c) = child.take() else {
                    let failed: Result<ExitStatus, String> = Err("spawn".into());
                    if restart_wanted(svc.restart, &failed) {
                        us.set(Active::Activating, "auto-restart", None);
                        if sleep_unless_stopped(&us, svc.restart_sec) {
                            us.set(Active::Inactive, "dead", None);
                            return;
                        }
                        continue 'run;
                    }
                    us.fail("exit-code");
                    return;
                };
                let mut pid = c.id() as i32;
                let mut handle: Option<Child> = None;
                if svc.typ == SType::Forking {
                    // The start command forks and exits; the daemon is then found through PIDFile.
                    let begin = Instant::now();
                    let status = loop {
                        if let Ok(Some(s)) = c.try_wait() {
                            break Ok(s);
                        }
                        if begin.elapsed().as_secs_f64() > svc.timeout_start {
                            killpg(pid, libc::SIGKILL);
                            let _ = c.wait();
                            break Err("timeout".to_string());
                        }
                        thread::sleep(Duration::from_millis(20));
                    };
                    match status {
                        Ok(s) if s.success() => {
                            let daemon = svc.pid_file.as_deref().and_then(|p| {
                                (0..50).find_map(|_| {
                                    read_pid_file(p).or_else(|| {
                                        thread::sleep(Duration::from_millis(100));
                                        None
                                    })
                                })
                            });
                            pid = daemon.unwrap_or(pid);
                        }
                        other => {
                            outcome_fail(&us, &unit, &m, other.as_ref().map(|s| describe(s)).unwrap_or_else(|e| e.clone()));
                            return;
                        }
                    }
                } else {
                    handle = Some(c);
                }
                us.set(Active::Active, "running", Some(pid));
                let mut post_env = env.clone();
                post_env.insert("MAINPID".into(), pid.to_string());
                for e in &svc.exec_start_post {
                    let _ = run_sync(&m, &us, &unit, e, &post_env, svc.timeout_start);
                }
                // Watch it.
                let status: Result<ExitStatus, String> = loop {
                    if us.stop.load(Ordering::Relaxed) {
                        stopped_by_request = true;
                        break Err("stopped".into());
                    }
                    match &mut handle {
                        Some(c) => {
                            if let Ok(Some(s)) = c.try_wait() {
                                break Ok(s);
                            }
                        }
                        None => {
                            // SAFETY: signal 0 only checks that the process exists.
                            if unsafe { libc::kill(pid, 0) } != 0 {
                                break Ok(ExitStatus::from_raw(0));
                            }
                        }
                    }
                    thread::sleep(Duration::from_millis(50));
                };
                if stopped_by_request {
                    stop_main(&m, &us, &unit, &env, &mut handle, Some(pid));
                    us.set(Active::Inactive, "dead", None);
                    return;
                }
                // It ended by itself: clean up what it left behind, then decide about restarting.
                if svc.kill_mode == KillMode::ControlGroup {
                    killpg(pid, libc::SIGKILL);
                }
                for e in &svc.exec_stop_post {
                    let _ = run_sync(&m, &us, &unit, e, &env, svc.timeout_stop);
                }
                outcome = status;
            }
        }
        // The process ended on its own (or never worked).
        let success = outcome.as_ref().map(|s| s.success()).unwrap_or(false);
        if let Ok(s) = &outcome {
            system_message(&m.log_dir, &unit.name, &format!("Main process exited, {}", describe(s)));
        }
        if restart_wanted(svc.restart, &outcome) {
            us.set(Active::Activating, "auto-restart", None);
            if sleep_unless_stopped(&us, svc.restart_sec) {
                us.set(Active::Inactive, "dead", None);
                return;
            }
            continue 'run;
        }
        if success {
            for e in &svc.exec_start_post {
                let _ = e;
            }
            us.set(Active::Inactive, "dead", None);
        } else {
            us.fail(&outcome.map(|s| describe(&s)).unwrap_or_else(|e| e));
        }
        return;
    }
}

fn outcome_fail(us: &Us, unit: &Unit, m: &Manager, result: String) {
    system_message(&m.log_dir, &unit.name, &format!("Start failed: {result}"));
    us.fail(&result);
}

/// Sleeps `secs`; returns true if a stop was requested meanwhile.
fn sleep_unless_stopped(us: &Us, secs: f64) -> bool {
    let end = Instant::now() + Duration::from_secs_f64(secs.min(3600.0));
    while Instant::now() < end {
        if us.stop.load(Ordering::Relaxed) {
            return true;
        }
        thread::sleep(Duration::from_millis(20));
    }
    us.stop.load(Ordering::Relaxed)
}

impl Manager {
    pub fn new(log_dir: PathBuf) -> Arc<Manager> {
        let _ = fs::create_dir_all(&log_dir);
        Arc::new(Manager { units: Mutex::new(HashMap::new()), log_dir })
    }

    pub fn get(&self, name: &str) -> Result<Arc<Us>, String> {
        let name = normalize(name);
        let mut map = self.units.lock().unwrap();
        if let Some(us) = map.get(&name) {
            return Ok(us.clone());
        }
        let unit = load(&name)?;
        let us = Arc::new(Us {
            name: name.clone(),
            unit: Mutex::new(unit),
            rt: Mutex::new(Rt { active: Active::Inactive, sub: "dead".into(), pid: None, since: SystemTime::now(), result: "success".into() }),
            cv: Condvar::new(),
            stop: AtomicBool::new(false),
        });
        map.insert(name, us.clone());
        Ok(us)
    }

    pub fn loaded(&self) -> Vec<Arc<Us>> {
        let mut v: Vec<_> = self.units.lock().unwrap().values().cloned().collect();
        v.sort_by(|a, b| a.name.cmp(&b.name));
        v
    }

    /// Names listed in `<unit>.wants/` and `<unit>.requires/` directories.
    fn wants_dir_entries(name: &str) -> Vec<String> {
        let mut out = Vec::new();
        let mut dirs = unit_dirs();
        dirs.push(enable_dir());
        for dir in dirs {
            for suffix in ["wants", "requires"] {
                if let Ok(rd) = fs::read_dir(dir.join(format!("{name}.{suffix}"))) {
                    out.extend(rd.flatten().map(|e| e.file_name().to_string_lossy().into_owned()));
                }
            }
        }
        out.sort();
        out.dedup();
        out
    }

    pub fn start(self: &Arc<Self>, name: &str) -> Result<(), String> {
        self.start_inner(name, &mut Vec::new())
    }

    fn start_inner(self: &Arc<Self>, name: &str, chain: &mut Vec<String>) -> Result<(), String> {
        let us = self.get(name)?;
        if chain.contains(&us.name) {
            return Ok(()); // dependency loop: the other end is already being started
        }
        chain.push(us.name.clone());
        let unit = us.unit.lock().unwrap().clone();
        for c in &unit.conflicts {
            let _ = self.stop(c);
        }
        for dep in &unit.requires {
            self.start_inner(dep, chain).map_err(|e| format!("Dependency failed for {}: {e}", us.name))?;
        }
        for dep in unit.wants.iter().cloned().chain(Self::wants_dir_entries(&us.name)) {
            let _ = self.start_inner(&dep, chain);
        }
        for after in &unit.after {
            if let Ok(other) = self.get(after) {
                if other.state().active == Active::Activating {
                    other.wait(Duration::from_secs(120), |r| r.active != Active::Activating);
                }
            }
        }
        chain.pop();

        // Claim the unit; if it is already on its way up or running, just wait for it.
        {
            let mut rt = us.rt.lock().unwrap();
            match rt.active {
                Active::Inactive | Active::Failed => {
                    rt.active = Active::Activating;
                    rt.sub = "start-pre".into();
                    rt.since = SystemTime::now();
                    rt.result = "success".into();
                    rt.pid = None;
                    drop(rt);
                    let (m, u) = (self.clone(), us.clone());
                    thread::spawn(move || supervise(m, u));
                }
                Active::Deactivating => {
                    drop(rt);
                    us.wait(Duration::from_secs(120), |r| matches!(r.active, Active::Inactive | Active::Failed));
                    return self.start_inner(name, chain);
                }
                _ => {}
            }
        }
        let limit = Duration::from_secs_f64(unit.service.timeout_start.min(600.0) + 5.0);
        let state = us.wait(limit, |r| r.active != Active::Activating || r.sub == "auto-restart");
        match state.active {
            Active::Active => Ok(()),
            Active::Inactive => Ok(()), // oneshot that finished
            Active::Failed => Err(format!("Job for {} failed ({}). See `journalctl -u {}`.", us.name, state.result, us.name)),
            _ => Ok(()),
        }
    }

    pub fn stop(self: &Arc<Self>, name: &str) -> Result<(), String> {
        let us = self.get(name)?;
        let state = us.state();
        if matches!(state.active, Active::Inactive | Active::Failed) {
            if state.active == Active::Failed {
                us.set(Active::Inactive, "dead", None);
            }
            return Ok(());
        }
        // Units that need this one stop first.
        for other in self.loaded() {
            if other.name != us.name && other.unit.lock().unwrap().requires.contains(&us.name) {
                let _ = self.stop(&other.name);
            }
        }
        us.stop.store(true, Ordering::Relaxed);
        let timeout = us.unit.lock().unwrap().service.timeout_stop.min(600.0) + 10.0;
        let state = us.wait(Duration::from_secs_f64(timeout), |r| matches!(r.active, Active::Inactive | Active::Failed));
        if matches!(state.active, Active::Inactive | Active::Failed) {
            Ok(())
        } else {
            Err(format!("Timed out stopping {}", us.name))
        }
    }

    pub fn restart(self: &Arc<Self>, name: &str) -> Result<(), String> {
        self.stop(name)?;
        self.start(name)
    }

    pub fn reload(self: &Arc<Self>, name: &str) -> Result<(), String> {
        let us = self.get(name)?;
        let st = us.state();
        if st.active != Active::Active {
            return Err(format!("Unit {} is not active.", us.name));
        }
        let unit = us.unit.lock().unwrap().clone();
        if unit.service.exec_reload.is_empty() {
            return Err(format!("Job type reload is not applicable for unit {}.", us.name));
        }
        let mut env = base_env(&unit);
        if let Some(p) = st.pid {
            env.insert("MAINPID".into(), p.to_string());
        }
        for e in &unit.service.exec_reload {
            run_sync(self, &us, &unit, e, &env, unit.service.timeout_start).map_err(|e| e.to_string())?;
        }
        Ok(())
    }

    /// Re-reads unit files for every unit that is not running.
    pub fn daemon_reload(&self) {
        for us in self.loaded() {
            if matches!(us.state().active, Active::Inactive | Active::Failed) {
                if let Ok(unit) = load(&us.name) {
                    *us.unit.lock().unwrap() = unit;
                }
            }
        }
    }

    pub fn stop_all(self: &Arc<Self>) {
        // Stop everything that is up, in parallel; dependencies are respected inside `stop`.
        let handles: Vec<_> = self
            .loaded()
            .into_iter()
            .filter(|u| !matches!(u.state().active, Active::Inactive | Active::Failed))
            .map(|u| {
                let m = self.clone();
                thread::spawn(move || {
                    let _ = m.stop(&u.name);
                })
            })
            .collect();
        for h in handles {
            let _ = h.join();
        }
    }

    // ---- text for systemctl ----

    pub fn enabled_state(unit: &Unit) -> &'static str {
        if unit.path.as_deref().map(is_masked).unwrap_or(false) {
            return "masked";
        }
        if unit.wanted_by.is_empty() && unit.required_by.is_empty() {
            return if unit.path.is_some() { "static" } else { "" };
        }
        let dir = enable_dir();
        let enabled = unit.wanted_by.iter().map(|t| (t, "wants")).chain(unit.required_by.iter().map(|t| (t, "requires"))).any(|(t, kind)| dir.join(format!("{t}.{kind}")).join(&unit.name).exists());
        if enabled { "enabled" } else { "disabled" }
    }

    pub fn status_text(&self, name: &str) -> (i32, String) {
        let us = match self.get(name) {
            Ok(u) => u,
            Err(e) => return (4, format!("{e}\n")),
        };
        let unit = us.unit.lock().unwrap().clone();
        let st = us.state();
        let dot = match st.active {
            Active::Active => "●",
            Active::Failed => "×",
            Active::Activating | Active::Deactivating => "●",
            Active::Inactive => "○",
        };
        let mut out = format!("{dot} {}{}\n", us.name, if unit.description.is_empty() { String::new() } else { format!(" - {}", unit.description) });
        let path = unit.path.as_ref().map(|p| p.display().to_string()).unwrap_or_else(|| "built-in".into());
        out += &format!("     Loaded: loaded ({path}; {})\n", Self::enabled_state(&unit));
        let ago = SystemTime::now().duration_since(st.since).map(|d| d.as_secs()).unwrap_or(0);
        let mut sub = format!("{} ({})", st.active.name(), st.sub);
        if st.active == Active::Failed {
            sub = format!("failed (Result: {})", st.result);
        }
        if st.active == Active::Inactive || st.active == Active::Failed && ago == 0 {
            out += &format!("     Active: {sub}\n");
        } else {
            out += &format!("     Active: {sub} since {}; {}\n", timefmt::long(st.since), timefmt::ago(ago));
        }
        if let Some(p) = st.pid {
            out += &format!("   Main PID: {p}\n");
        }
        if !unit.ignored.is_empty() {
            out += &format!("    Ignored: {}\n", unit.ignored.join(", "));
        }
        out += "\n";
        out += &crate::ctl::journal_text(&self.log_dir, &[us.name.clone()], 10, false);
        let code = match st.active {
            Active::Active | Active::Activating => 0,
            Active::Failed => 3,
            _ => 3,
        };
        (code, out)
    }

    pub fn list_units(&self, all: bool) -> String {
        let mut out = format!("{:<34} {:<8} {:<10} {:<10} {}\n", "UNIT", "LOAD", "ACTIVE", "SUB", "DESCRIPTION");
        let mut n = 0;
        for us in self.loaded() {
            let st = us.state();
            if !all && matches!(st.active, Active::Inactive) {
                continue;
            }
            let unit = us.unit.lock().unwrap();
            let mark = if st.active == Active::Failed { "●" } else { " " };
            out += &format!("{mark} {:<32} {:<8} {:<10} {:<10} {}\n", us.name, "loaded", st.active.name(), st.sub, unit.description);
            n += 1;
        }
        out += &format!("\n{n} loaded units listed.\n");
        out
    }

    /// One line per installed service: name, active state, sub state, description (tab separated). For the app.
    pub fn list_plain(&self) -> String {
        let mut names = std::collections::BTreeSet::new();
        for d in unit_dirs() {
            if let Ok(rd) = fs::read_dir(d) {
                for e in rd.flatten() {
                    let n = e.file_name().to_string_lossy().into_owned();
                    if n.ends_with(".service") && !n.contains("@.") && !is_masked(&e.path()) {
                        names.insert(n);
                    }
                }
            }
        }
        let mut out = String::new();
        for n in names {
            if let Ok(us) = self.get(&n) {
                let st = us.state();
                let desc = us.unit.lock().unwrap().description.replace('\t', " ");
                out += &format!("{}\t{}\t{}\t{}\n", n, st.active.name(), st.sub, desc);
            }
        }
        out
    }

    pub fn show_text(&self, name: &str, props: &[String], value_only: bool) -> (i32, String) {
        let us = match self.get(name) {
            Ok(u) => u,
            Err(e) => return (1, format!("{e}\n")),
        };
        let unit = us.unit.lock().unwrap().clone();
        let st = us.state();
        let all: Vec<(&str, String)> = vec![
            ("Id", us.name.clone()),
            ("Description", unit.description.clone()),
            ("LoadState", "loaded".into()),
            ("ActiveState", st.active.name().into()),
            ("SubState", st.sub.clone()),
            ("MainPID", st.pid.unwrap_or(0).to_string()),
            ("Result", st.result.clone()),
            ("FragmentPath", unit.path.as_ref().map(|p| p.display().to_string()).unwrap_or_default()),
            ("UnitFileState", Self::enabled_state(&unit).into()),
            ("Restart", format!("{:?}", unit.service.restart).to_lowercase()),
        ];
        let mut out = String::new();
        for (k, v) in all {
            if props.is_empty() || props.iter().any(|p| p == k) {
                out += &if value_only { format!("{v}\n") } else { format!("{k}={v}\n") };
            }
        }
        (0, out)
    }
}

pub fn read_log(log_dir: &Path, unit: &str) -> Vec<(u128, i32, String)> {
    let mut out = Vec::new();
    for path in [log_path(log_dir, unit).with_extension("log.1"), log_path(log_dir, unit)] {
        if let Ok(text) = fs::read_to_string(path) {
            for line in text.lines() {
                let mut f = line.splitn(3, '\t');
                if let (Some(t), Some(p), Some(msg)) = (f.next(), f.next(), f.next()) {
                    if let (Ok(t), Ok(p)) = (t.parse(), p.parse()) {
                        out.push((t, p, msg.to_string()));
                    }
                }
            }
        }
    }
    out
}
