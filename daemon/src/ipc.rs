//! The wire between the daemon and the ZeroDrop GUI: one JSON object per
//! line. Events go to stdout, commands come in on stdin. Everything else the
//! daemon prints goes to stderr, so stdout stays parseable.

use std::io::{BufRead, Write};

use serde::Deserialize;
use serde_json::{Value, json};
use tokio::sync::mpsc;

/// Writes one event line. stdout is locked for the whole line, so lines from
/// different tasks never interleave.
pub fn emit(event: Value) {
    let mut out = std::io::stdout().lock();
    let _ = serde_json::to_writer(&mut out, &event);
    let _ = out.write_all(b"\n");
    let _ = out.flush();
}

pub fn log(text: impl AsRef<str>) {
    emit(json!({"ev": "log", "text": text.as_ref()}));
}

/// A command from the GUI.
#[derive(Debug, Deserialize)]
#[serde(tag = "cmd", rename_all = "snake_case")]
pub enum Command {
    /// Look again now, for the GUI's refresh key; also retries the radio.
    Refresh,
    /// The Send tab is open (or not): look for receivers only then.
    Browse { on: bool },
    /// Send a link, or any other text as a .txt file.
    SendText { fp: String, text: String },
    /// Send files or directories.
    SendFiles { fp: String, paths: Vec<String> },
    /// Answer the pending incoming request.
    Answer { accept: bool },
    /// Cancel the pending request and any active transfer.
    Cancel,
    /// Accept every incoming request without asking.
    SetAutoAccept { on: bool },
    Quit,
}

/// Reads commands from stdin on a blocking thread. End of input (the GUI
/// exited, or closed its pipe) is delivered as [Command::Quit], so the daemon
/// can never outlive its GUI, nor hold the radio.
pub fn spawn_reader(tx: mpsc::Sender<Command>) {
    std::thread::spawn(move || {
        for line in std::io::stdin().lock().lines() {
            let Ok(line) = line else { break };
            let line = line.trim();
            if line.is_empty() {
                continue;
            }
            match serde_json::from_str::<Command>(line) {
                Ok(command) => {
                    if tx.blocking_send(command).is_err() {
                        return;
                    }
                }
                Err(err) => emit(json!({"ev": "error", "text": format!("Bad command: {err}")})),
            }
        }
        let _ = tx.blocking_send(Command::Quit);
    });
}
