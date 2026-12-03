//! Dates without any dependency (UTC).

use std::time::{SystemTime, UNIX_EPOCH};

fn civil(days: i64) -> (i64, u32, u32) {
    let z = days + 719468;
    let era = z.div_euclid(146097);
    let doe = z.rem_euclid(146097);
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let y = yoe + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = (doy - (153 * mp + 2) / 5 + 1) as u32;
    let m = if mp < 10 { mp + 3 } else { mp - 9 } as u32;
    (if m <= 2 { y + 1 } else { y }, m, d)
}

const MONTHS: [&str; 12] = ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"];
const DAYS: [&str; 7] = ["Thu", "Fri", "Sat", "Sun", "Mon", "Tue", "Wed"];

/// "Dec 03 12:00:00"
pub fn short_ms(ms: u128) -> String {
    let secs = (ms / 1000) as i64;
    let (_, m, d) = civil(secs.div_euclid(86400));
    let t = secs.rem_euclid(86400);
    format!("{} {:02} {:02}:{:02}:{:02}", MONTHS[m as usize - 1], d, t / 3600, t % 3600 / 60, t % 60)
}

/// "Thu 2026-12-03 12:00:00 UTC"
pub fn long(t: SystemTime) -> String {
    let secs = t.duration_since(UNIX_EPOCH).map(|d| d.as_secs() as i64).unwrap_or(0);
    let days = secs.div_euclid(86400);
    let (y, m, d) = civil(days);
    let s = secs.rem_euclid(86400);
    format!("{} {y}-{m:02}-{d:02} {:02}:{:02}:{:02} UTC", DAYS[days.rem_euclid(7) as usize], s / 3600, s % 3600 / 60, s % 60)
}

pub fn ago(secs: u64) -> String {
    match secs {
        0..=59 => format!("{secs}s ago"),
        60..=3599 => format!("{}min {}s ago", secs / 60, secs % 60),
        3600..=86399 => format!("{}h {}min ago", secs / 3600, secs % 3600 / 60),
        _ => format!("{}d {}h ago", secs / 86400, secs % 86400 / 3600),
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn dates() {
        // 2026-12-03 12:00:00 UTC
        assert_eq!(super::short_ms(1_796_299_200_000), "Dec 03 12:00:00");
        assert_eq!(super::ago(75), "1min 15s ago");
    }
}
