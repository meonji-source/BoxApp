//! Reading systemd unit files (the subset that matters for running services).

use std::{collections::HashMap, fs, path::{Path, PathBuf}};

#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub enum SType {
    #[default]
    Simple,
    Forking,
    Oneshot,
}

#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub enum Restart {
    #[default]
    No,
    OnSuccess,
    OnFailure,
    OnAbnormal,
    OnAbort,
    Always,
}

#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub enum KillMode {
    #[default]
    ControlGroup,
    Process,
    Mixed,
    None,
}

/// One `ExecStart=`-style command.
#[derive(Debug, Clone, PartialEq)]
pub struct Exec {
    pub ignore_failure: bool,
    /// Words, before `$VAR` expansion.
    pub words: Vec<String>,
    /// `@` prefix: the second word is argv[0].
    pub argv0: bool,
    pub expand: bool,
}

#[derive(Debug, Clone, Default)]
pub struct Service {
    pub typ: SType,
    pub exec_start: Vec<Exec>,
    pub exec_start_pre: Vec<Exec>,
    pub exec_start_post: Vec<Exec>,
    pub exec_stop: Vec<Exec>,
    pub exec_stop_post: Vec<Exec>,
    pub exec_reload: Vec<Exec>,
    pub environment: Vec<(String, String)>,
    /// (path, optional)
    pub env_files: Vec<(String, bool)>,
    pub working_dir: Option<String>,
    pub restart: Restart,
    pub restart_sec: f64,
    pub timeout_start: f64,
    pub timeout_stop: f64,
    pub kill_signal: i32,
    pub kill_mode: KillMode,
    pub remain_after_exit: bool,
    pub pid_file: Option<String>,
    pub user: Option<String>,
    pub group: Option<String>,
    pub stdout_null: bool,
    pub start_limit_burst: u32,
    pub start_limit_interval: f64,
}

#[derive(Debug, Clone, Default)]
pub struct Unit {
    pub name: String,
    pub path: Option<PathBuf>,
    pub description: String,
    pub after: Vec<String>,
    pub before: Vec<String>,
    pub requires: Vec<String>,
    pub wants: Vec<String>,
    pub conflicts: Vec<String>,
    pub wanted_by: Vec<String>,
    pub required_by: Vec<String>,
    pub service: Service,
    /// Things in the file that this supervisor ignores, for `status`.
    pub ignored: Vec<String>,
}

impl Unit {
    pub fn kind(&self) -> &str {
        self.name.rsplit_once('.').map(|(_, k)| k).unwrap_or("")
    }
}

pub fn parse_time(s: &str) -> Option<f64> {
    let s = s.trim();
    if s == "infinity" {
        return Some(f64::INFINITY);
    }
    let mut total = 0.0;
    let mut any = false;
    for part in s.split_whitespace() {
        let split = part.find(|c: char| !(c.is_ascii_digit() || c == '.')).unwrap_or(part.len());
        let (num, unit) = part.split_at(split);
        let n: f64 = num.parse().ok()?;
        let mult = match unit {
            "" | "s" | "sec" | "second" | "seconds" => 1.0,
            "ms" | "msec" => 0.001,
            "us" | "usec" => 0.000001,
            "m" | "min" | "minute" | "minutes" => 60.0,
            "h" | "hr" | "hour" | "hours" => 3600.0,
            "d" | "day" | "days" => 86400.0,
            _ => return None,
        };
        total += n * mult;
        any = true;
    }
    any.then_some(total)
}

fn parse_bool(s: &str) -> bool {
    matches!(s.trim().to_ascii_lowercase().as_str(), "1" | "yes" | "true" | "on")
}

/// Splits like systemd does for command lines: whitespace separated, with '...' and "..." quoting and
/// backslash escapes.
pub fn split_words(s: &str) -> Vec<String> {
    let mut words = Vec::new();
    let mut cur = String::new();
    let mut have = false;
    let mut quote: Option<char> = None;
    let mut chars = s.chars().peekable();
    while let Some(c) = chars.next() {
        match (quote, c) {
            (None, c) if c.is_whitespace() => {
                if have {
                    words.push(std::mem::take(&mut cur));
                    have = false;
                }
            }
            (None, '\'') | (None, '"') => {
                quote = Some(c);
                have = true;
            }
            (Some(q), c) if c == q => quote = None,
            (_, '\\') => {
                have = true;
                match chars.next() {
                    Some('n') => cur.push('\n'),
                    Some('t') => cur.push('\t'),
                    Some('s') => cur.push(' '),
                    Some('\n') => {}
                    Some(o) => cur.push(o),
                    None => cur.push('\\'),
                }
            }
            (_, c) => {
                have = true;
                cur.push(c);
            }
        }
    }
    if have {
        words.push(cur);
    }
    words
}

/// `$VAR` and `${VAR}` expansion (and `$$`).
pub fn expand_env(word: &str, env: &HashMap<String, String>) -> String {
    let mut out = String::new();
    let chars: Vec<char> = word.chars().collect();
    let mut i = 0;
    while i < chars.len() {
        if chars[i] != '$' {
            out.push(chars[i]);
            i += 1;
            continue;
        }
        i += 1;
        match chars.get(i) {
            Some('$') => {
                out.push('$');
                i += 1;
            }
            Some('{') => {
                let end = chars[i..].iter().position(|&c| c == '}').map(|p| p + i);
                match end {
                    Some(end) => {
                        let name: String = chars[i + 1..end].iter().collect();
                        out.push_str(env.get(&name).map(String::as_str).unwrap_or(""));
                        i = end + 1;
                    }
                    None => out.push('$'),
                }
            }
            Some(c) if c.is_ascii_alphabetic() || *c == '_' => {
                let start = i;
                while i < chars.len() && (chars[i].is_ascii_alphanumeric() || chars[i] == '_') {
                    i += 1;
                }
                let name: String = chars[start..i].iter().collect();
                out.push_str(env.get(&name).map(String::as_str).unwrap_or(""));
            }
            _ => out.push('$'),
        }
    }
    out
}

fn parse_exec(line: &str) -> Option<Exec> {
    let mut rest = line.trim();
    let (mut ignore_failure, mut argv0, mut expand) = (false, false, true);
    loop {
        match rest.chars().next() {
            Some('-') => ignore_failure = true,
            Some('@') => argv0 = true,
            Some(':') => expand = false,
            Some('+') | Some('!') => {}
            _ => break,
        }
        rest = &rest[1..];
    }
    let words = split_words(rest);
    (!words.is_empty()).then_some(Exec { ignore_failure, words, argv0, expand })
}

/// Expands the `%` specifiers of a unit file value.
pub fn specifiers(value: &str, name: &str) -> String {
    let (stem, kind) = name.rsplit_once('.').unwrap_or((name, ""));
    let (prefix, instance) = match stem.split_once('@') {
        Some((p, i)) => (p, i),
        None => (stem, ""),
    };
    let mut out = String::new();
    let mut chars = value.chars();
    while let Some(c) = chars.next() {
        if c != '%' {
            out.push(c);
            continue;
        }
        match chars.next() {
            Some('%') => out.push('%'),
            Some('n') => out.push_str(name),
            Some('N') => out.push_str(stem),
            Some('p') | Some('P') => out.push_str(prefix),
            Some('i') | Some('I') => out.push_str(instance),
            Some('t') => out.push_str("/run"),
            Some('h') => out.push_str("/root"),
            Some('u') => out.push_str("root"),
            Some('U') => out.push('0'),
            Some('s') => out.push_str("/bin/sh"),
            Some('H') => out.push_str("box"),
            Some('j') => out.push_str(prefix.rsplit('-').next().unwrap_or(prefix)),
            Some(o) => {
                out.push('%');
                out.push(o);
            }
            None => out.push('%'),
        }
    }
    let _ = kind;
    out
}

/// (section, key, value) triples, with comments and `\` line continuations handled.
fn entries(text: &str) -> Vec<(String, String, String)> {
    let mut out = Vec::new();
    let mut section = String::new();
    let mut pending = String::new();
    for raw in text.lines() {
        let line = if pending.is_empty() { raw.trim().to_string() } else { format!("{} {}", pending, raw.trim()) };
        pending.clear();
        if line.ends_with('\\') {
            pending = line[..line.len() - 1].trim_end().to_string();
            continue;
        }
        if line.is_empty() || line.starts_with('#') || line.starts_with(';') {
            continue;
        }
        if line.starts_with('[') && line.ends_with(']') {
            section = line[1..line.len() - 1].to_string();
            continue;
        }
        if let Some((k, v)) = line.split_once('=') {
            out.push((section.clone(), k.trim().to_string(), v.trim().to_string()));
        }
    }
    out
}

pub fn parse(name: &str, text: &str) -> Result<Unit, String> {
    let mut u = Unit { name: name.to_string(), ..Default::default() };
    u.service.restart_sec = 0.1;
    u.service.timeout_start = 90.0;
    u.service.timeout_stop = 90.0;
    u.service.kill_signal = libc::SIGTERM;
    u.service.start_limit_burst = 5;
    u.service.start_limit_interval = 10.0;
    for (section, key, raw) in entries(text) {
        let value = specifiers(&raw, name);
        let list = |v: &str| v.split_whitespace().map(str::to_string).collect::<Vec<_>>();
        let svc = &mut u.service;
        match (section.as_str(), key.as_str()) {
            ("Unit", "Description") => u.description = value,
            ("Unit", "After") => u.after.extend(list(&value)),
            ("Unit", "Before") => u.before.extend(list(&value)),
            ("Unit", "Requires") | ("Unit", "BindsTo") | ("Unit", "Requisite") => u.requires.extend(list(&value)),
            ("Unit", "Wants") => u.wants.extend(list(&value)),
            ("Unit", "Conflicts") => u.conflicts.extend(list(&value)),
            ("Install", "WantedBy") => u.wanted_by.extend(list(&value)),
            ("Install", "RequiredBy") => u.required_by.extend(list(&value)),
            ("Service", "Type") => {
                svc.typ = match value.as_str() {
                    "forking" => SType::Forking,
                    "oneshot" => SType::Oneshot,
                    _ => SType::Simple, // simple, exec, notify, dbus, idle
                }
            }
            ("Service", "ExecStart") => match value.is_empty() {
                true => svc.exec_start.clear(),
                false => svc.exec_start.extend(parse_exec(&value)),
            },
            ("Service", "ExecStartPre") => svc.exec_start_pre.extend(parse_exec(&value)),
            ("Service", "ExecStartPost") => svc.exec_start_post.extend(parse_exec(&value)),
            ("Service", "ExecStop") => svc.exec_stop.extend(parse_exec(&value)),
            ("Service", "ExecStopPost") => svc.exec_stop_post.extend(parse_exec(&value)),
            ("Service", "ExecReload") => svc.exec_reload.extend(parse_exec(&value)),
            ("Service", "Environment") => {
                for w in split_words(&value) {
                    if let Some((k, v)) = w.split_once('=') {
                        svc.environment.push((k.to_string(), v.to_string()));
                    }
                }
            }
            ("Service", "EnvironmentFile") => {
                let (optional, path) = match value.strip_prefix('-') {
                    Some(p) => (true, p),
                    None => (false, value.as_str()),
                };
                svc.env_files.push((path.to_string(), optional));
            }
            ("Service", "WorkingDirectory") => svc.working_dir = Some(value.trim_start_matches('-').to_string()),
            ("Service", "Restart") => {
                svc.restart = match value.as_str() {
                    "always" => Restart::Always,
                    "on-success" => Restart::OnSuccess,
                    "on-failure" => Restart::OnFailure,
                    "on-abnormal" => Restart::OnAbnormal,
                    "on-abort" => Restart::OnAbort,
                    _ => Restart::No,
                }
            }
            ("Service", "RestartSec") => svc.restart_sec = parse_time(&value).unwrap_or(0.1),
            ("Service", "TimeoutStartSec") => svc.timeout_start = parse_time(&value).unwrap_or(90.0),
            ("Service", "TimeoutStopSec") => svc.timeout_stop = parse_time(&value).unwrap_or(90.0),
            ("Service", "TimeoutSec") => {
                let t = parse_time(&value).unwrap_or(90.0);
                svc.timeout_start = t;
                svc.timeout_stop = t;
            }
            ("Service", "KillSignal") => {
                svc.kill_signal = match value.trim_start_matches("SIG") {
                    "HUP" => libc::SIGHUP,
                    "INT" => libc::SIGINT,
                    "QUIT" => libc::SIGQUIT,
                    "KILL" => libc::SIGKILL,
                    "USR1" => libc::SIGUSR1,
                    "USR2" => libc::SIGUSR2,
                    _ => libc::SIGTERM,
                }
            }
            ("Service", "KillMode") => {
                svc.kill_mode = match value.as_str() {
                    "process" => KillMode::Process,
                    "mixed" => KillMode::Mixed,
                    "none" => KillMode::None,
                    _ => KillMode::ControlGroup,
                }
            }
            ("Service", "RemainAfterExit") => svc.remain_after_exit = parse_bool(&value),
            ("Service", "PIDFile") => svc.pid_file = Some(value),
            ("Service", "User") => svc.user = Some(value),
            ("Service", "Group") => svc.group = Some(value),
            ("Service", "StandardOutput") | ("Service", "StandardError") => {
                if value == "null" {
                    svc.stdout_null = true;
                }
            }
            ("Service", "StartLimitBurst") | ("Unit", "StartLimitBurst") => svc.start_limit_burst = value.parse().unwrap_or(5),
            ("Service", "StartLimitIntervalSec") | ("Unit", "StartLimitIntervalSec") => {
                svc.start_limit_interval = parse_time(&value).unwrap_or(10.0)
            }
            // Accepted and not needed for supervising.
            ("Unit", "Documentation") | ("Unit", "ConditionPathExists") | ("Service", "SyslogIdentifier") | ("Install", "Alias")
            | ("Install", "Also") | ("Unit", "PartOf") | ("Unit", "StopWhenUnneeded") | ("Unit", "DefaultDependencies")
            | ("Service", "LimitNOFILE") | ("Service", "NotifyAccess") | ("Service", "SuccessExitStatus") => {}
            (s, k) => u.ignored.push(format!("{s}.{k}")),
        }
    }
    if u.kind() == "service" && u.service.exec_start.is_empty() && u.service.typ != SType::Oneshot {
        return Err(format!("{name}: no ExecStart= (service has nothing to run)"));
    }
    Ok(u)
}

pub fn unit_dirs() -> Vec<PathBuf> {
    let var = std::env::var("BOXD_UNIT_DIRS")
        .unwrap_or_else(|_| "/etc/systemd/system:/run/systemd/system:/usr/local/lib/systemd/system:/usr/lib/systemd/system:/lib/systemd/system".into());
    var.split(':').filter(|s| !s.is_empty()).map(PathBuf::from).collect()
}

/// Where `enable` puts its symlinks.
pub fn enable_dir() -> PathBuf {
    PathBuf::from(std::env::var("BOXD_ENABLE_DIR").unwrap_or_else(|_| "/etc/systemd/system".into()))
}

/// Finds the file for `name`, trying the template (`foo@.service`) for instances.
pub fn find_file(name: &str) -> Option<PathBuf> {
    let template = name.split_once('@').and_then(|(p, rest)| {
        let kind = rest.rsplit_once('.').map(|(_, k)| k)?;
        Some(format!("{p}@.{kind}"))
    });
    for dir in unit_dirs() {
        for n in std::iter::once(name.to_string()).chain(template.clone()) {
            let p = dir.join(&n);
            if p.exists() {
                return Some(p);
            }
        }
    }
    None
}

pub fn is_masked(path: &Path) -> bool {
    fs::read_link(path).map(|t| t == Path::new("/dev/null")).unwrap_or(false)
}

/// Loads a unit by name. Targets and other kinds without a file get an empty definition.
pub fn load(name: &str) -> Result<Unit, String> {
    let kind = name.rsplit_once('.').map(|(_, k)| k).unwrap_or("");
    match find_file(name) {
        Some(path) => {
            if is_masked(&path) {
                return Err(format!("Unit {name} is masked."));
            }
            let text = fs::read_to_string(&path).map_err(|e| format!("{}: {e}", path.display()))?;
            let mut u = parse(name, &text)?;
            u.path = Some(path);
            Ok(u)
        }
        None if kind == "target" => Ok(Unit { name: name.to_string(), description: name.to_string(), ..Default::default() }),
        None => Err(format!("Unit {name} not found.")),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn splits_quotes() {
        assert_eq!(split_words(r#"/bin/echo "a b" 'c d' e\ f"#), vec!["/bin/echo", "a b", "c d", "e f"]);
        assert_eq!(split_words(r#"x "" y"#), vec!["x", "", "y"]);
    }

    #[test]
    fn expands_env() {
        let env: HashMap<_, _> = [("A".to_string(), "1".to_string())].into();
        assert_eq!(expand_env("x$A-${A}-$$-$B", &env), "x1-1-$-");
    }

    #[test]
    fn times() {
        assert_eq!(parse_time("5"), Some(5.0));
        assert_eq!(parse_time("100ms"), Some(0.1));
        assert_eq!(parse_time("1min 30s"), Some(90.0));
        assert_eq!(parse_time("infinity"), Some(f64::INFINITY));
        assert_eq!(parse_time("soon"), None);
    }

    #[test]
    fn specifier_expansion() {
        assert_eq!(specifiers("%n %p %i %%", "web@8080.service"), "web@8080.service web 8080 %");
    }

    #[test]
    fn parses_service() {
        let u = parse(
            "demo.service",
            "[Unit]\nDescription=Demo\nAfter=network.target a.service\n[Service]\nType=oneshot\nExecStart=-/bin/true --x\n\
             ExecStart=/bin/echo hi \\\n  there\nRestart=on-failure\nRestartSec=2s\nEnvironment=\"A=1 2\" B=3\n[Install]\nWantedBy=multi-user.target\n",
        )
        .unwrap();
        assert_eq!(u.description, "Demo");
        assert_eq!(u.after, vec!["network.target", "a.service"]);
        assert_eq!(u.service.typ, SType::Oneshot);
        assert_eq!(u.service.exec_start.len(), 2);
        assert!(u.service.exec_start[0].ignore_failure);
        assert_eq!(u.service.exec_start[1].words, vec!["/bin/echo", "hi", "there"]);
        assert_eq!(u.service.restart, Restart::OnFailure);
        assert_eq!(u.service.restart_sec, 2.0);
        assert_eq!(u.service.environment, vec![("A".into(), "1 2".into()), ("B".into(), "3".into())]);
        assert_eq!(u.wanted_by, vec!["multi-user.target"]);
    }

    #[test]
    fn service_without_command_is_an_error() {
        assert!(parse("x.service", "[Service]\nRestart=no\n").is_err());
    }
}
