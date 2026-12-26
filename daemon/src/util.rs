//! Small text and file helpers.

use std::path::Path;
use std::time::Instant;

use unicode_normalization::UnicodeNormalization;

/// Makes a peer's text safe to show: control characters and the invisible
/// marks that reorder text are dropped, and the length is bounded.
pub fn clean(text: &str, max_chars: usize) -> String {
    text.chars()
        .filter(|c| {
            !c.is_control()
                && !matches!(c, '\u{200e}' | '\u{200f}' | '\u{202a}'..='\u{202e}' | '\u{2066}'..='\u{2069}' | '\u{feff}')
        })
        .take(max_chars)
        .collect::<String>()
        .trim()
        .to_string()
}

/// A file's name, to show. A Mac sends accents as characters of their own,
/// which the screen would draw beside their letters, so they are joined.
pub fn clean_name(name: &str, max_chars: usize) -> String {
    clean(&name.nfc().collect::<String>(), max_chars)
}

pub fn or_unknown(name: String) -> String {
    if name.is_empty() { "Unknown device".into() } else { name }
}

/// Decimal units, as Apple devices show sizes.
pub fn human_bytes(bytes: u64) -> String {
    const UNITS: [&str; 5] = ["B", "KB", "MB", "GB", "TB"];
    let mut value = bytes as f64;
    let mut unit = 0;
    while value >= 1000.0 && unit < UNITS.len() - 1 {
        value /= 1000.0;
        unit += 1;
    }
    match unit {
        0 => format!("{bytes} B"),
        _ if value < 10.0 => format!("{value:.1} {}", UNITS[unit]),
        _ => format!("{value:.0} {}", UNITS[unit]),
    }
}

pub fn plural(count: usize, noun: &str) -> String {
    format!("{count} {noun}{}", if count == 1 { "" } else { "s" })
}

/// The link a text is, if that's all it is. AirDrop has no plain text, but a
/// link opens on the other side at once.
pub fn as_link(text: &str) -> Option<String> {
    let text = text.trim();
    if text.is_empty() || text.chars().any(|c| c.is_whitespace() || c.is_control()) {
        return None;
    }
    let lower = text.to_ascii_lowercase();
    for scheme in ["http://", "https://"] {
        if let Some(rest) = lower.strip_prefix(scheme) {
            return (!rest.is_empty()).then(|| text.to_string());
        }
    }
    // "example.com/page" as typed on a small keyboard; not "file.txt" or "3.14".
    let (host, rest) = match text.find(['/', '?', '#']) {
        Some(at) => text.split_at(at),
        None => (text, ""),
    };
    let labels: Vec<&str> = host.split('.').collect();
    let plain = labels.len() >= 2
        && labels.iter().all(|l| {
            !l.is_empty() && l.chars().all(|c| c.is_ascii_alphanumeric() || c == '-')
        });
    let tld = labels.last().copied().unwrap_or_default().to_ascii_lowercase();
    let known = ["com", "org", "net", "io", "dev", "app", "tw", "vn", "jp", "me", "co", "ai", "edu", "gov", "be"];
    (plain && (known.contains(&tld.as_str()) || (lower.starts_with("www.") || !rest.is_empty() && tld.len() >= 2 && tld.chars().all(|c| c.is_ascii_alphabetic()))))
        .then(|| format!("https://{text}"))
}

/// Bytes in the files under `path`, without following symlinks.
pub fn tree_size(path: &Path) -> u64 {
    let Ok(meta) = std::fs::symlink_metadata(path) else { return 0 };
    if meta.is_file() {
        return meta.len();
    }
    if !meta.is_dir() {
        return 0;
    }
    std::fs::read_dir(path)
        .map(|entries| entries.flatten().map(|e| tree_size(&e.path())).sum())
        .unwrap_or(0)
}

/// A transfer's speed, smoothed so the number is readable.
pub struct Speed {
    at: Instant,
    bytes: u64,
    rate: f64,
}

impl Speed {
    pub fn new() -> Self {
        Speed { at: Instant::now(), bytes: 0, rate: 0.0 }
    }

    pub fn update(&mut self, bytes: u64) -> u64 {
        let elapsed = self.at.elapsed().as_secs_f64();
        if elapsed >= 0.2 {
            let now = bytes.saturating_sub(self.bytes) as f64 / elapsed;
            self.rate = if self.rate == 0.0 { now } else { self.rate * 0.7 + now * 0.3 };
            self.at = Instant::now();
            self.bytes = bytes;
        }
        self.rate as u64
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn links_are_told_from_text() {
        assert_eq!(as_link(" https://example.com/a?b=c "), Some("https://example.com/a?b=c".into()));
        assert_eq!(as_link("HTTP://EXAMPLE.COM"), Some("HTTP://EXAMPLE.COM".into()));
        assert_eq!(as_link("youtu.be/abc"), Some("https://youtu.be/abc".into()));
        assert_eq!(as_link("github.com"), Some("https://github.com".into()));
        for text in ["", "hello", "hello there", "see https://example.com now", "3.14", "file.txt", "https://", "a..com", "one\ntwo.com"] {
            assert_eq!(as_link(text), None, "{text:?}");
        }
    }

    #[test]
    fn peer_text_is_cleaned() {
        assert_eq!(clean("a\u{202e}b\nc\u{1b}[31m", 99), "abc[31m");
        assert_eq!(clean("Đà Lạt 📷", 6), "Đà Lạt");
        assert_eq!(or_unknown(clean("\n", 9)), "Unknown device");
        assert_eq!(clean_name("te\u{323}\u{302}p\u{202e}.txt", 99), "t\u{1ec7}p.txt");
    }

    #[test]
    fn sizes_and_counts_read_well() {
        assert_eq!(human_bytes(999), "999 B");
        assert_eq!(human_bytes(1_500), "1.5 KB");
        assert_eq!(human_bytes(15_000_000), "15 MB");
        assert_eq!(plural(1, "file"), "1 file");
        assert_eq!(plural(2, "file"), "2 files");
    }

    #[test]
    fn tree_size_counts_nested_files() {
        let dir = tempfile::tempdir().unwrap();
        std::fs::create_dir(dir.path().join("in")).unwrap();
        std::fs::write(dir.path().join("a"), [0; 10]).unwrap();
        std::fs::write(dir.path().join("in/b"), [0; 5]).unwrap();
        assert_eq!(tree_size(dir.path()), 15);
        assert_eq!(tree_size(&dir.path().join("missing")), 0);
    }
}
