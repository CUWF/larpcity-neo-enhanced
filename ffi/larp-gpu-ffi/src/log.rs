//! The Rust layer's `tracing` lines, forwarded to the C++ log
//! (`larp::log_text`), so one `play.log` holds both sides.
//!
//! A subscriber of our own, not `tracing-subscriber`: one line per event,
//! `message key=value ...` as the Rust front end prints them, handed to the
//! sink with the event's level and target. Spans are not shown (the layer
//! logs with events).

use std::fmt::Write as _;
use std::sync::OnceLock;

use tracing::field::{Field, Visit};
use tracing::span;
use tracing::{Event, Level, Metadata, Subscriber};

/// `level`: 0 error, 1 warn, 2 info, 3 debug, 4 trace (`larp::Level`).
/// Neither text is terminated; both are valid for the call only.
pub type Sink =
    extern "C" fn(level: u8, target: *const u8, target_len: usize, text: *const u8, text_len: usize);

static SINK: OnceLock<Sink> = OnceLock::new();

fn level_number(level: &Level) -> u8 {
    match *level {
        Level::ERROR => 0,
        Level::WARN => 1,
        Level::INFO => 2,
        Level::DEBUG => 3,
        Level::TRACE => 4,
    }
}

fn send(level: u8, target: &str, text: &str) {
    if let Some(sink) = SINK.get() {
        sink(level, target.as_ptr(), target.len(), text.as_ptr(), text.len());
    }
}

struct Forward {
    most: Level,
}

#[derive(Default)]
struct Line {
    message: String,
    fields: String,
}

impl Visit for Line {
    fn record_debug(&mut self, field: &Field, value: &dyn std::fmt::Debug) {
        if field.name() == "message" {
            let _ = write!(self.message, "{value:?}");
        } else {
            let _ = write!(self.fields, " {}={value:?}", field.name());
        }
    }
}

impl Subscriber for Forward {
    fn enabled(&self, metadata: &Metadata<'_>) -> bool {
        // More verbose is greater.
        *metadata.level() <= self.most
    }
    fn max_level_hint(&self) -> Option<tracing::level_filters::LevelFilter> {
        Some(self.most.into())
    }
    fn new_span(&self, _: &span::Attributes<'_>) -> span::Id {
        span::Id::from_u64(1)
    }
    fn record(&self, _: &span::Id, _: &span::Record<'_>) {}
    fn record_follows_from(&self, _: &span::Id, _: &span::Id) {}
    fn enter(&self, _: &span::Id) {}
    fn exit(&self, _: &span::Id) {}
    fn event(&self, event: &Event<'_>) {
        let mut line = Line::default();
        event.record(&mut line);
        line.message.push_str(&line.fields);
        let metadata = event.metadata();
        send(level_number(metadata.level()), metadata.target(), &line.message);
    }
}

/// Sends the layer's log lines of `most` and above (0 error to 4 trace) to
/// `sink`, and a panic's message as an error before the process ends.
/// Once, before anything else of the layer is called.
#[unsafe(no_mangle)]
pub extern "C" fn larp_rs_log_init(sink: Sink, most: u8) -> bool {
    if SINK.set(sink).is_err() {
        return false;
    }
    let most = match most {
        0 => Level::ERROR,
        1 => Level::WARN,
        2 => Level::INFO,
        3 => Level::DEBUG,
        _ => Level::TRACE,
    };
    let before = std::panic::take_hook();
    std::panic::set_hook(Box::new(move |info| {
        send(0, "larp_gpu_ffi", &format!("panic in the Rust GPU layer: {info}"));
        before(info);
    }));
    tracing::subscriber::set_global_default(Forward { most }).is_ok()
}

/// One line through the sink, as the layer's own: for checking the path.
#[unsafe(no_mangle)]
pub extern "C" fn larp_rs_log_hello() {
    tracing::info!(
        console = larp_gpu::console::current().name(),
        "rust gpu: larp-gpu linked behind the C ABI"
    );
}
