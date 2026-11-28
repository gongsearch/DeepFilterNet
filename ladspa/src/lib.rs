mod ffi;
mod metrics;

use std::collections::VecDeque;
use std::ffi::c_int;
use std::fmt;
use std::io::{self, Write};
use std::sync::{
    atomic::{AtomicUsize, Ordering},
    mpsc::{sync_channel, Receiver, SyncSender, TrySendError},
    Arc, Once,
};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

use df::tract::*;
use ffi::{
    PluginInfo, PortInfo, PortKind, HINT_DEFAULT_1, HINT_DEFAULT_MAXIMUM, HINT_DEFAULT_MINIMUM,
};
use metrics::{Metrics, Watch, METRICS_FRAMES};
use ndarray::{prelude::*, OwnedRepr};
use uuid::Uuid;

static INIT_LOGGER: Once = Once::new();

type AudioFrame = ArrayBase<OwnedRepr<f32>, Dim<[usize; 2]>>;
// Bounded, so sending from run() never allocates (an unbounded channel allocates a new block
// every few messages).
type ControlProd = SyncSender<(DfControl, f32)>;
type ControlRecv = Receiver<(DfControl, f32)>;
#[cfg(feature = "dbus")]
use ::{
    event_listener::{Event, Listener},
    std::thread::sleep,
    zbus::interface,
};
#[cfg(feature = "dbus")]
const DBUS_NAME: &str = "org.deepfilter.DeepFilterLadspa";
#[cfg(feature = "dbus")]
const DBUS_PATH: &str = "/org/deepfilter/DeepFilterLadspa";

const ATTEN_LIM_DEF: c_int = HINT_DEFAULT_MAXIMUM;
const ATTEN_LIM_MIN: f32 = 0.;
const ATTEN_LIM_MAX: f32 = 100.;
const PF_BETA_DEF: c_int = HINT_DEFAULT_MINIMUM;
const PF_BETA_MIN: f32 = 0.;
const PF_BETA_MAX: f32 = 0.05;
const MIN_PROC_THRESH_DEF: c_int = HINT_DEFAULT_MINIMUM;
const MIN_PROC_THRESH_MIN: f32 = -15.;
const MIN_PROC_THRESH_MAX: f32 = 35.;
const MAX_ERB_BUF_DEF: c_int = HINT_DEFAULT_MAXIMUM;
const MAX_ERB_BUF_MIN: f32 = -15.;
const MAX_ERB_BUF_MAX: f32 = 35.;
const MAX_DF_BUF_DEF: c_int = HINT_DEFAULT_MAXIMUM;
const MAX_DF_BUF_MIN: f32 = -15.;
const MAX_DF_BUF_MAX: f32 = 35.;
const MIN_PROC_BUF_DEF: c_int = HINT_DEFAULT_1;
const MIN_PROC_BUF_MIN: f32 = 0.;
const MIN_PROC_BUF_MAX: f32 = 10.;
// SCHED_FIFO priority of the worker thread, below PipeWire's data loop (83-88).
// Override with DF_RT_PRIO; 0 keeps normal scheduling.
const RT_PRIO_DEF: i32 = 80;

struct DfPlugin {
    raw_audio_queue: Vec<VecDeque<f32>>,
    raw_audio_sender: SyncSender<AudioFrame>,
    cleaned_audio_queue: Vec<VecDeque<f32>>,
    cleaned_audio_receiver: Receiver<AudioFrame>,
    control_tx: ControlProd,
    id: String,
    channel_count: usize,
    hop_size: usize,
    control_hist: DfControlHistory,
    frame_pool: Vec<AudioFrame>, // Recycled frames, so run() does not allocate
    counters: Arc<Counters>,     // Counted in run(), logged by the worker
    buffer_frames: usize,        // Reserve frames in the output queue ('Min Processing Buffer')
    worker: Option<JoinHandle<()>>, // Joined on drop, before the host may unload the library
    passthrough: bool,           // No worker (unsupported sample rate or it died): copy input
    watch: Arc<Watch>,           // Metrics lease, extended by clients over D-Bus
    metrics_rx: Option<Receiver<Metrics>>, // Taken by the D-Bus instance thread
    #[cfg(feature = "dbus")]
    metrics_dbus: Option<JoinHandle<()>>, // D-Bus instance thread (Watch method, Metrics signal)
    #[cfg(feature = "dbus")]
    _dbus: Option<(JoinHandle<()>, Arc<Event>)>, // dbus thread handle
}

/// Problems counted in run() (which must not log) and logged by the worker thread.
#[derive(Default)]
struct Counters {
    dropped_frames: AtomicUsize, // Input frames dropped because the worker was behind
    underruns: AtomicUsize,      // Output samples that were not ready in time
}

// Default reserve frames in the output queue. With a host block size of one hop, the output lags
// the input by (1 + buffer frames) hops: one for processing, the rest absorb worker jitter.
const BUFFER_FRAMES_DEF: usize = 1;
// Capacity of the channels between run() and the worker, in frames.
const CHANNEL_FRAMES: usize = 128;
// Capacity of the control channel; run() sends at most one message per control and block.
const CONTROL_CHANNEL: usize = 32;
// Frames allocated up front; enough for host blocks of up to 8192 samples.
const POOL_INIT_FRAMES: usize = 32;
// Samples per channel reserved for the audio queues (PipeWire's max. quantum is 8192).
const QUEUE_CAPACITY: usize = 16384;

fn log_format(buf: &mut env_logger::fmt::Formatter, record: &log::Record) -> io::Result<()> {
    let ts = buf.timestamp_millis();
    let module = if let Some(m) = record.module_path() {
        format!(" {} |", m.replace("::reexport_dataset_modules:", ""))
    } else {
        "".to_string()
    };
    let level_style = buf.default_level_style(log::Level::Info);

    writeln!(
        buf,
        "{} | {level_style}{}{level_style:#} | {} {}",
        ts,
        record.level(),
        module,
        record.args()
    )
}

fn syslog_format(buf: &mut env_logger::fmt::Formatter, record: &log::Record) -> io::Result<()> {
    writeln!(
        buf,
        "<{}>{}: {}",
        match record.level() {
            log::Level::Error => 3,
            log::Level::Warn => 4,
            log::Level::Info => 6,
            log::Level::Debug => 7,
            log::Level::Trace => 7,
        },
        record.target(),
        record.args()
    )
}

fn new_df_frame(df: &DfTract) -> AudioFrame {
    Array2::zeros((df.ch, df.hop_size))
}

fn get_worker_fn(
    raw_receiver: Receiver<AudioFrame>,
    clean_sender: SyncSender<AudioFrame>,
    channels: usize,
    init_sender: SyncSender<(usize, usize)>,
    controls: ControlRecv,
    counters: Arc<Counters>,
    id: String,
    watch: Arc<Watch>,
    metrics_tx: SyncSender<Metrics>,
) -> impl FnMut() + Send {
    move || {
        set_realtime_priority(&id);
        // The model lives on this thread (DfTract is not Send); report its parameters back.
        let (mut df, sr, hop_size) = init_df(channels);
        if init_sender.send((sr, hop_size)).is_err() {
            return;
        }

        let mut outframe = new_df_frame(&df);

        let t_audio_ms = df.hop_size as f32 / df.sr as f32 * 1000.;
        let (mut dropped, mut missing) = (0, 0);
        let mut t_drop_log: Option<Instant> = None;
        let mut metrics = Metrics::default();

        while let Ok(inframe) = raw_receiver.recv() {
            while let Ok((c, v)) = controls.try_recv() {
                log::info!("DF {} | Setting '{}' to {:.1}", id, c, v);
                match c {
                    DfControl::AttenLim => df.set_atten_lim(v),
                    DfControl::PfBeta => df.set_pf_beta(v),
                    DfControl::MinThreshDb => df.min_db_thresh = v,
                    DfControl::MaxErbThreshDb => df.max_db_erb_thresh = v,
                    DfControl::MaxDfThreshDb => df.max_db_df_thresh = v,
                    DfControl::MinBufferFrames => (), // Handled in run(), never sent here
                }
            }

            let t0 = Instant::now();

            let lsnr = df
                .process(inframe.view(), outframe.view_mut())
                .expect("Error during df::process");

            let td_ms = t0.elapsed().as_secs_f32() * 1000.;
            log::debug!(
                "DF {} | Enhanced {:.1}ms frame. SNR: {:>5.1}, Processing time: {:>4.1}ms, RTF: {:.2}",
                id,
                t_audio_ms,
                lsnr,
                td_ms,
                td_ms / t_audio_ms
            );

            let watched = watch.active(metrics::now_ms());
            if watched {
                metrics.add_frame(inframe.view(), outframe.view(), df.last_stage, lsnr, td_ms);
            }

            if clean_sender.send(outframe).is_err() {
                break;
            }

            // Logged here instead of in run(), at most once per second.
            let (d, m) = (
                counters.dropped_frames.swap(0, Ordering::Relaxed),
                counters.underruns.swap(0, Ordering::Relaxed),
            );
            dropped += d;
            missing += m;
            if watched {
                metrics.dropped_frames += d as u32;
                metrics.underrun_samples += m as u32;
                if metrics.frames >= METRICS_FRAMES {
                    // Never blocks; a summary is dropped if nobody takes them.
                    let _ = metrics_tx.try_send(metrics);
                    metrics = Metrics::default();
                }
            } else if metrics.frames > 0 {
                metrics = Metrics::default();
            }
            if (dropped > 0 || missing > 0)
                && t_drop_log.is_none_or(|t| t.elapsed() >= Duration::from_secs(1))
            {
                if dropped > 0 {
                    log::warn!(
                        "DF {} | Processing thread is overloaded! Dropped {} frames",
                        id,
                        dropped
                    );
                }
                if missing > 0 {
                    log::warn!(
                        "DF {} | Output underrun: {} samples were not ready in time \
                         (consider raising 'Min Processing Buffer (frames)')",
                        id,
                        missing
                    );
                }
                (dropped, missing) = (0, 0);
                t_drop_log = Some(Instant::now());
            }

            outframe = inframe;
        }

        log::debug!("DF {} | Worker thread exiting", id);
    }
}

/// Switch the calling thread to SCHED_FIFO so it is not preempted by normal desktop load.
#[cfg(target_os = "linux")]
fn set_realtime_priority(id: &str) {
    let prio = match std::env::var("DF_RT_PRIO") {
        Ok(s) => match s.parse::<i32>() {
            Ok(p) => p,
            Err(_) => {
                log::warn!(
                    "DF {} | Invalid DF_RT_PRIO '{}', using {}",
                    id,
                    s,
                    RT_PRIO_DEF
                );
                RT_PRIO_DEF
            }
        },
        Err(_) => RT_PRIO_DEF,
    };
    if prio <= 0 {
        log::info!("DF {} | Realtime scheduling disabled", id);
        return;
    }
    let param = libc::sched_param {
        sched_priority: prio,
    };
    let ret =
        unsafe { libc::pthread_setschedparam(libc::pthread_self(), libc::SCHED_FIFO, &param) };
    if ret == 0 {
        log::info!(
            "DF {} | Worker thread running with SCHED_FIFO priority {}",
            id,
            prio
        );
        return;
    }
    let err = io::Error::from_raw_os_error(ret);
    #[cfg(feature = "rtkit")]
    {
        log::info!(
            "DF {} | Could not set SCHED_FIFO directly ({}), trying RTKit",
            id,
            err
        );
        match rtkit_make_realtime(id, prio) {
            Ok(p) => log::info!(
                "DF {} | Worker thread running with SCHED_FIFO priority {} via RTKit",
                id,
                p
            ),
            Err(e) => log::warn!(
                "DF {} | Could not get realtime priority for worker thread: {}; RTKit: {}",
                id,
                err,
                e
            ),
        }
    }
    #[cfg(not(feature = "rtkit"))]
    log::warn!(
        "DF {} | Could not set SCHED_FIFO priority {} for worker thread: {}",
        id,
        prio,
        err
    );
}

/// Ask RTKit to make the calling thread SCHED_FIFO. Returns the granted priority.
///
/// RTKit only serves processes whose RLIMIT_RTTIME hard limit is at most its RTTimeUSecMax, so the
/// limit is lowered for the whole host process if needed (as PipeWire's module-rt does). The
/// priority is capped one below RTKit's maximum to stay below the host's audio thread.
#[cfg(all(target_os = "linux", feature = "rtkit"))]
fn rtkit_make_realtime(id: &str, prio: i32) -> Result<i32, Box<dyn std::error::Error>> {
    let con = zbus::block_on(zbus::Connection::system())?;
    let rtkit = zbus::block_on(zbus::Proxy::new(
        &con,
        "org.freedesktop.RealtimeKit1",
        "/org/freedesktop/RealtimeKit1",
        "org.freedesktop.RealtimeKit1",
    ))?;
    let max_prio: i32 = zbus::block_on(rtkit.get_property("MaxRealtimePriority"))?;
    let rttime_max: i64 = zbus::block_on(rtkit.get_property("RTTimeUSecMax"))?;
    let prio = prio.min(max_prio - 1).max(1);

    let mut rl = libc::rlimit {
        rlim_cur: 0,
        rlim_max: 0,
    };
    if unsafe { libc::getrlimit(libc::RLIMIT_RTTIME, &mut rl) } != 0 {
        return Err(io::Error::last_os_error().into());
    }
    let rttime_max = rttime_max as libc::rlim_t;
    if rl.rlim_max > rttime_max {
        rl.rlim_max = rttime_max;
        rl.rlim_cur = rl.rlim_cur.min(rttime_max);
        if unsafe { libc::setrlimit(libc::RLIMIT_RTTIME, &rl) } != 0 {
            return Err(io::Error::last_os_error().into());
        }
        log::info!(
            "DF {} | Lowered RLIMIT_RTTIME to {} us for RTKit",
            id,
            rttime_max
        );
    }

    let tid = unsafe { libc::syscall(libc::SYS_gettid) } as u64;
    zbus::block_on(rtkit.call::<_, _, ()>("MakeThreadRealtime", &(tid, prio as u32)))?;
    Ok(prio)
}

#[cfg(not(target_os = "linux"))]
fn set_realtime_priority(_id: &str) {}

/// Initialize DF model and returns sample rate and frame size
fn init_df(channels: usize) -> (DfTract, usize, usize) {
    let df_params = DfParams::default();
    let r_params = RuntimeParams::default_with_ch(channels);
    let df = DfTract::new(df_params, &r_params).expect("Could not initialize DeepFilter runtime");
    let (sr, frame_size) = (df.sr, df.hop_size);
    (df, sr, frame_size)
}

fn new_df_plugin(channels: usize, sample_rate: u64) -> DfPlugin {
    {
        let t0 = Instant::now();
        let f = match std::env::var("RUST_LOG_STYLE") {
            Ok(s) if s == "SYSTEMD" => syslog_format,
            _ => log_format,
        };
        INIT_LOGGER.call_once(|| {
            env_logger::Builder::from_env(env_logger::Env::default().default_filter_or("warn"))
                .filter_module("polling", log::LevelFilter::Error)
                .filter_module("async_io", log::LevelFilter::Error)
                .filter_module("tract_onnx", log::LevelFilter::Error)
                .filter_module("tract_core", log::LevelFilter::Error)
                .filter_module("tract_hir", log::LevelFilter::Error)
                .filter_module("tract_linalg", log::LevelFilter::Error)
                .format(f)
                .init();
        });

        let id = Uuid::new_v4().as_urn().to_string().split_at(33).1.to_string();

        let (control_tx, control_rx) = sync_channel(CONTROL_CHANNEL);

        let (raw_tx, raw_rx) = sync_channel(CHANNEL_FRAMES);
        let (clean_tx, clean_rx) = sync_channel(CHANNEL_FRAMES);
        let (init_tx, init_rx) = sync_channel(1);
        let counters = Arc::new(Counters::default());
        let watch = Arc::new(Watch::default());
        let (metrics_tx, metrics_rx) = sync_channel(8);

        let worker = thread::Builder::new()
            .name("df-worker".into())
            .spawn(get_worker_fn(
                raw_rx,
                clean_tx,
                channels,
                init_tx,
                control_rx,
                counters.clone(),
                id.clone(),
                watch.clone(),
                metrics_tx,
            ))
            .expect("Failed to spawn DF worker thread");
        let (m_sr, hop_size) = init_rx
            .recv()
            .expect("Could not initialize DeepFilter runtime in worker thread");
        let hist = DfControlHistory::default();
        log::info!(
            "DF {} | Initialized plugin in {:.1}ms",
            id,
            t0.elapsed().as_secs_f32() * 1000.
        );
        //        dbg!(&channels);
        let mut cleaned_audio_queue = VecDeque::with_capacity(QUEUE_CAPACITY);
        cleaned_audio_queue.resize(hop_size * (1 + BUFFER_FRAMES_DEF), 0.);
        let mut frame_pool = Vec::with_capacity(2 * CHANNEL_FRAMES + POOL_INIT_FRAMES);
        for _ in 0..POOL_INIT_FRAMES {
            frame_pool.push(Array2::zeros((channels, hop_size)));
        }
        let mut plugin = DfPlugin {
            raw_audio_queue: vec![VecDeque::with_capacity(QUEUE_CAPACITY); channels],
            cleaned_audio_queue: vec![cleaned_audio_queue; channels],
            raw_audio_sender: raw_tx,
            cleaned_audio_receiver: clean_rx,
            control_tx,
            channel_count: channels,
            hop_size,
            id,
            control_hist: hist,
            frame_pool,
            counters,
            buffer_frames: BUFFER_FRAMES_DEF,
            worker: Some(worker),
            passthrough: false,
            watch,
            metrics_rx: Some(metrics_rx),
            #[cfg(feature = "dbus")]
            metrics_dbus: None,
            #[cfg(feature = "dbus")]
            _dbus: None,
        };
        if m_sr as u64 != sample_rate {
            log::error!(
                "DF {} | Unsupported sample rate {} Hz (model needs {} Hz), passing audio through",
                plugin.id,
                sample_rate,
                m_sr
            );
            plugin.stop_worker();
            plugin.passthrough = true;
        }
        // Unit tests read the metrics directly from metrics_rx instead (the D-Bus side was
        // checked against a real filter chain).
        #[cfg(feature = "dbus")]
        if !plugin.passthrough && !cfg!(test) {
            if let Some(rx) = plugin.metrics_rx.take() {
                plugin.metrics_dbus = Some(spawn_instance_dbus(
                    rx,
                    plugin.watch.clone(),
                    channels as u32,
                    plugin.id.clone(),
                ));
            }
        }
        plugin
    }
}

#[derive(Clone, Copy, PartialEq)]
enum DfControl {
    AttenLim,
    PfBeta,
    MinThreshDb,
    MaxErbThreshDb,
    MaxDfThreshDb,
    MinBufferFrames,
}
/// Control ports in port order (after the audio ports); must match CONTROL_PORTS.
const CONTROLS: [DfControl; 6] = [
    DfControl::AttenLim,
    DfControl::MinThreshDb,
    DfControl::MaxErbThreshDb,
    DfControl::MaxDfThreshDb,
    DfControl::MinBufferFrames,
    DfControl::PfBeta,
];
impl fmt::Display for DfControl {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            DfControl::AttenLim => write!(f, "Attenuation Limit (dB)"),
            DfControl::PfBeta => write!(f, "Post Filter Beta"),
            DfControl::MinThreshDb => write!(f, "Min processing threshold (dB)"),
            DfControl::MaxErbThreshDb => write!(f, "Max ERB processing threshold (dB)"),
            DfControl::MaxDfThreshDb => write!(f, "Max DF processing threshold (dB)"),
            DfControl::MinBufferFrames => write!(f, "Min Processing Buffer (frames)"),
        }
    }
}

struct DfControlHistory {
    atten_lim: f32,
    pf_beta: f32,
    min_thresh_db: f32,
    max_erb_thresh_db: f32,
    max_df_thresh_db: f32,
    min_buffer_frames: f32,
}
impl Default for DfControlHistory {
    fn default() -> Self {
        Self {
            atten_lim: 100.,
            pf_beta: 0.0,
            min_thresh_db: -10.,
            max_erb_thresh_db: 30.,
            max_df_thresh_db: 20.,
            min_buffer_frames: BUFFER_FRAMES_DEF as f32,
        }
    }
}
impl DfControlHistory {
    fn get(&self, c: &DfControl) -> f32 {
        match c {
            DfControl::AttenLim => self.atten_lim,
            DfControl::PfBeta => self.pf_beta,
            DfControl::MinThreshDb => self.min_thresh_db,
            DfControl::MaxErbThreshDb => self.max_erb_thresh_db,
            DfControl::MaxDfThreshDb => self.max_df_thresh_db,
            DfControl::MinBufferFrames => self.min_buffer_frames,
        }
    }
    fn set(&mut self, c: &DfControl, v: f32) {
        match c {
            DfControl::AttenLim => self.atten_lim = v,
            DfControl::PfBeta => self.pf_beta = v,
            DfControl::MinThreshDb => self.min_thresh_db = v,
            DfControl::MaxErbThreshDb => self.max_erb_thresh_db = v,
            DfControl::MaxDfThreshDb => self.max_df_thresh_db = v,
            DfControl::MinBufferFrames => self.min_buffer_frames = v,
        }
    }
}

impl DfPlugin {
    fn activate(&mut self) {
        log::info!("DF {} | activate", self.id);
        // Drop audio left over from before a deactivate() so it is not played after resuming.
        for q in self.raw_audio_queue.iter_mut() {
            q.clear();
        }
        while self.cleaned_audio_receiver.try_recv().is_ok() {}
        for q in self.cleaned_audio_queue.iter_mut() {
            q.clear();
            q.resize(self.hop_size * (1 + self.buffer_frames), 0.);
        }
        #[cfg(feature = "dbus")]
        {
            if !test_dbus_name_avail() {
                return;
            }
            let init = Arc::new(Event::new());
            let done = Arc::new(Event::new());
            let init_listen = init.listen();
            self._dbus = Some((
                thread::spawn(get_dbus_worker(
                    self.control_tx.clone(),
                    init,
                    done.clone(),
                    self.id.clone(),
                )),
                done,
            ));
            init_listen.wait(); // Wait for dbus server init
            log::debug!("dbus thread spawned")
        }
    }

    fn deactivate(&mut self) {
        log::info!("DF {} | deactivate", self.id);
        #[cfg(feature = "dbus")]
        {
            if let Some((handle, done)) = self._dbus.take() {
                done.notify(1);
                for _ in 0..20 {
                    if handle.is_finished() {
                        break;
                    }
                    sleep(Duration::from_millis(5));
                }
                if handle.is_finished() {
                    match handle.join() {
                        Ok(_) => log::debug!("{} | dbus thread joined", self.id),
                        Err(e) => log::error!("{} | dbus thread error: {:?}", self.id, e),
                    }
                } else {
                    log::error!("{} | Joining dbus thread timed out.", self.id);
                }
            }
        }
    }

    /// Processes one block. Runs on the host's audio thread: no allocation, blocking or logging
    /// in the normal path.
    ///
    /// # Safety
    /// `ports` holds one valid pointer per port (audio inputs, audio outputs, controls, in
    /// descriptor order); audio buffers hold `sample_count` samples. Input and output buffers
    /// may be the same memory, so all input is read before any output is written.
    unsafe fn run(&mut self, sample_count: usize, ports: &[*mut f32]) {
        let ch = self.channel_count;
        for (&p, c) in ports[2 * ch..].iter().zip(CONTROLS) {
            let v = *p;
            if v == self.control_hist.get(&c) {
                continue;
            }
            if c == DfControl::MinBufferFrames {
                // Only affects the output queue here; the worker does not need it.
                self.control_hist.set(&c, v);
                self.set_buffer_frames(v);
                continue;
            }
            match self.control_tx.try_send((c, v)) {
                // Keep the old value in the history, so the change is sent again next block.
                Err(TrySendError::Full(_)) => (),
                // Sent, or the worker is gone (handled below).
                _ => self.control_hist.set(&c, v),
            }
        }

        if self.passthrough {
            for c in 0..ch {
                std::ptr::copy(ports[c], ports[ch + c], sample_count);
            }
            return;
        }

        for (&port, queue) in ports[..ch].iter().zip(self.raw_audio_queue.iter_mut()) {
            queue.extend(std::slice::from_raw_parts(port, sample_count));
        }

        while self.raw_audio_queue[0].len() >= self.hop_size {
            let mut frame =
                self.frame_pool.pop().unwrap_or_else(|| Array2::zeros((ch, self.hop_size)));
            for (mut frame_channel, queue_channel) in
                frame.outer_iter_mut().zip(self.raw_audio_queue.iter_mut())
            {
                for (i, s) in frame_channel.iter_mut().zip(queue_channel.drain(..self.hop_size)) {
                    *i = s;
                }
            }
            match self.raw_audio_sender.try_send(frame) {
                Ok(()) => (),
                Err(TrySendError::Full(frame)) => {
                    self.counters.dropped_frames.fetch_add(1, Ordering::Relaxed);
                    self.recycle_frame(frame);
                }
                Err(TrySendError::Disconnected(_)) => {
                    log::error!("DF {} | Worker thread died, passing audio through", self.id);
                    self.passthrough = true;
                    return;
                }
            }
        }

        while let Ok(frame) = self.cleaned_audio_receiver.try_recv() {
            for (frame_channel, queue_channel) in
                frame.outer_iter().zip(self.cleaned_audio_queue.iter_mut())
            {
                queue_channel.extend(frame_channel.iter());
            }
            self.recycle_frame(frame);
        }

        let missing = sample_count.saturating_sub(self.cleaned_audio_queue[0].len());
        if missing > 0 {
            self.counters.underruns.fetch_add(missing, Ordering::Relaxed);
        }
        for (&port, queue_channel) in
            ports[ch..2 * ch].iter().zip(self.cleaned_audio_queue.iter_mut())
        {
            for o in std::slice::from_raw_parts_mut(port, sample_count).iter_mut() {
                *o = queue_channel.pop_front().unwrap_or_default();
            }
        }

        // Drop output that piled up beyond the next block plus the reserve (e.g. after the worker
        // caught up on a backlog), so the latency does not grow. One extra frame is kept since
        // output arrives in whole frames; trimming below that would discard the reserve that
        // absorbs a late frame, especially when the host block is smaller than a frame.
        let max_len = sample_count + (self.buffer_frames + 1) * self.hop_size;
        for queue_channel in self.cleaned_audio_queue.iter_mut() {
            if queue_channel.len() > max_len {
                queue_channel.drain(..queue_channel.len() - max_len);
            }
        }
    }
}

impl DfPlugin {
    /// Changes the number of reserve frames in the output queue by adding silence or dropping
    /// queued output. Called from run(); stays within the reserved queue capacity.
    fn set_buffer_frames(&mut self, v: f32) {
        let new = v.round().clamp(MIN_PROC_BUF_MIN, MIN_PROC_BUF_MAX) as usize;
        let old = self.buffer_frames;
        for q in self.cleaned_audio_queue.iter_mut() {
            if new > old {
                q.resize(q.len() + (new - old) * self.hop_size, 0.);
            } else {
                q.drain(..q.len().min((old - new) * self.hop_size));
            }
        }
        self.buffer_frames = new;
    }

    fn recycle_frame(&mut self, frame: AudioFrame) {
        // Never grow the pool here; dropping a surplus frame frees, but that only happens after
        // the pool already took up a full backlog.
        if self.frame_pool.len() < self.frame_pool.capacity() {
            self.frame_pool.push(frame);
        }
    }

    /// Disconnect both channels so the worker leaves its loop (also if it is blocked sending a
    /// frame), then wait for it: its code must not run anymore once the host unloads us.
    fn stop_worker(&mut self) {
        drop(std::mem::replace(
            &mut self.raw_audio_sender,
            sync_channel(0).0,
        ));
        drop(std::mem::replace(
            &mut self.cleaned_audio_receiver,
            sync_channel(0).1,
        ));
        if let Some(h) = self.worker.take() {
            if h.join().is_err() {
                log::error!("DF {} | Worker thread panicked", self.id);
            }
        }
        // The worker held the metrics sender: the instance thread sees the channel close.
        #[cfg(feature = "dbus")]
        if let Some(h) = self.metrics_dbus.take() {
            if h.join().is_err() {
                log::error!("DF {} | D-Bus instance thread panicked", self.id);
            }
        }
    }
}

impl Drop for DfPlugin {
    fn drop(&mut self) {
        self.stop_worker();
    }
}

#[cfg(feature = "dbus")]
fn build_dbus_session<I>(control: I) -> Result<zbus::Connection, zbus::Error>
where
    I: zbus::object_server::Interface,
{
    // zbus serves the interface on its own helper thread once the connection is built.
    zbus::block_on(
        zbus::connection::Builder::session()
            .name(DBUS_NAME)
            .serve_at(DBUS_PATH, control)
            .build(),
    )
}
#[cfg(feature = "dbus")]
fn test_dbus_name_avail() -> bool {
    let control = DfDbusControlDummy {};
    match build_dbus_session(control) {
        Ok(con) => {
            zbus::block_on(con.release_name(DBUS_NAME)).expect("Failed to release dbus name");
            true
        }
        Err(e) => {
            log::error!("Failed to init dbus session {}", e);
            false
        }
    }
}

#[cfg(feature = "dbus")]
fn get_dbus_worker(
    tx: ControlProd,
    init: Arc<Event>,
    done: Arc<Event>,
    id: String,
) -> impl FnMut() {
    move || {
        log::debug!("{id} | Initializing dbus server");
        let done_listener = done.clone().listen();
        let control = DfDbusControl { tx: tx.clone() };
        let con = build_dbus_session(control);
        init.notify(1); // Notify caller that dbus server init is done, also on error.
        let con = match con {
            Ok(con) => con,
            Err(e) => {
                log::error!("{id} | Failed to init dbus session: {e}");
                return;
            }
        };
        done_listener.wait();
        zbus::block_on(con.release_name(DBUS_NAME)).expect("Failed to release dbus name");
        log::debug!("{id} | Got done notification. Releasing dbus name");
    }
}

#[cfg(feature = "dbus")]
const INSTANCE_PATH: &str = "/org/deepfilter/DeepFilterLadspa/Instance";
#[cfg(feature = "dbus")]
const INSTANCE_IFACE: &str = "org.deepfilter.DeepFilterLadspa.Instance";

/// Per plugin instance on D-Bus, under its own name
/// `org.deepfilter.DeepFilterLadspa.Instance.I<pid>_<id>`: properties to identify it, `Watch`
/// to start (or extend) live metrics, and the `Metrics` signal.
#[cfg(feature = "dbus")]
struct DfDbusInstance {
    watch: Arc<Watch>,
    channels: u32,
    id: String,
}

#[cfg(feature = "dbus")]
#[interface(name = "org.deepfilter.DeepFilterLadspa.Instance")]
impl DfDbusInstance {
    /// Collect and emit metrics for the next `seconds` seconds (at most 60); call it again to
    /// keep them coming.
    fn watch(&self, seconds: u32) {
        self.watch.extend(seconds);
    }
    #[zbus(property)]
    fn pid(&self) -> u32 {
        std::process::id()
    }
    #[zbus(property)]
    fn channels(&self) -> u32 {
        self.channels
    }
    #[zbus(property)]
    fn id(&self) -> String {
        self.id.clone()
    }
    /// Frames the model looks ahead (adds 10 ms of latency each).
    #[zbus(property)]
    fn model(&self) -> String {
        if cfg!(feature = "default-model-ll") {
            "DeepFilterNet3 low latency".into()
        } else {
            "DeepFilterNet3".into()
        }
    }
}

/// Serves `DfDbusInstance` and emits the worker's metrics as the `Metrics` signal:
/// (u frames, au frames per stage [silence, bypass, noise only, clean, ERB, ERB+DF],
///  d mean SNR dB (NaN if the network did not run), d input peak dBFS, d input RMS dBFS,
///  d output peak dBFS, d output RMS dBFS, d mean / d max processing time ms,
///  u output underrun samples, u dropped input frames).
/// Ends when the worker drops its sender.
#[cfg(feature = "dbus")]
fn spawn_instance_dbus(
    rx: Receiver<Metrics>,
    watch: Arc<Watch>,
    channels: u32,
    id: String,
) -> JoinHandle<()> {
    thread::Builder::new()
        .name("df-dbus-metrics".into())
        .spawn(move || {
            let name = format!(
                "org.deepfilter.DeepFilterLadspa.Instance.I{}_{}",
                std::process::id(),
                id
            );
            let iface = DfDbusInstance {
                watch,
                channels,
                id: id.clone(),
            };
            let con = zbus::block_on(
                zbus::connection::Builder::session()
                    .name(name.as_str())
                    .serve_at(INSTANCE_PATH, iface)
                    .build(),
            );
            let con = match con {
                Ok(con) => Some(con),
                Err(e) => {
                    log::warn!("DF {id} | No live metrics over D-Bus: {e}");
                    None
                }
            };
            // Without a connection the lease is never extended, so nothing arrives here; the
            // loop still ends when the worker exits.
            while let Ok(m) = rx.recv() {
                let Some(con) = con.as_ref() else { continue };
                let body = (
                    m.frames,
                    m.stage_counts.to_vec(),
                    m.lsnr_db(),
                    m.in_peak_db(),
                    m.in_rms_db(),
                    m.out_peak_db(),
                    m.out_rms_db(),
                    m.proc_ms_avg(),
                    m.proc_ms_max as f64,
                    m.underrun_samples,
                    m.dropped_frames,
                );
                if let Err(e) = zbus::block_on(con.emit_signal(
                    None::<&str>,
                    INSTANCE_PATH,
                    INSTANCE_IFACE,
                    "Metrics",
                    &body,
                )) {
                    log::debug!("DF {id} | Emitting metrics failed: {e}");
                }
            }
            log::debug!("DF {id} | D-Bus instance thread exiting");
        })
        .expect("Failed to spawn D-Bus instance thread")
}

#[cfg(feature = "dbus")]
struct DfDbusControlDummy {}
#[cfg(feature = "dbus")]
#[interface(name = "org.deepfilter.DeepFilterLadspa")]
impl DfDbusControlDummy {}

#[cfg(feature = "dbus")]
struct DfDbusControl {
    tx: ControlProd,
}

#[cfg(feature = "dbus")]
#[interface(name = "org.deepfilter.DeepFilterLadspa")]
impl DfDbusControl {
    fn atten_lim(&self, lim: u32) {
        self.tx
            .send((DfControl::AttenLim, lim as f32))
            .expect("Failed to send DfControl");
    }
    fn pf_beta(&self, beta: f32) {
        self.tx.send((DfControl::PfBeta, beta)).expect("Failed to send DfControl");
    }
    fn min_processing_thresh(&self, thresh: i32) {
        self.tx
            .send((DfControl::MinThreshDb, thresh as f32))
            .expect("Failed to send DfControl")
    }
    fn max_erb_thresh(&self, thresh: i32) {
        self.tx
            .send((DfControl::MaxErbThreshDb, thresh as f32))
            .expect("Failed to send DfControl")
    }
    fn max_df_thresh(&self, thresh: i32) {
        self.tx
            .send((DfControl::MaxDfThreshDb, thresh as f32))
            .expect("Failed to send DfControl")
    }
}

const fn audio_port(name: &'static std::ffi::CStr, kind: PortKind) -> PortInfo {
    PortInfo {
        name,
        kind,
        default: 0,
        bounds: None,
    }
}

const fn control_port(
    name: &'static std::ffi::CStr,
    default: c_int,
    min: f32,
    max: f32,
) -> PortInfo {
    PortInfo {
        name,
        kind: PortKind::ControlIn,
        default,
        bounds: Some((min, max)),
    }
}

/// Control ports, in the order of CONTROLS.
const CONTROL_PORTS: [PortInfo; 6] = [
    control_port(
        c"Attenuation Limit (dB)",
        ATTEN_LIM_DEF,
        ATTEN_LIM_MIN,
        ATTEN_LIM_MAX,
    ),
    control_port(
        c"Min processing threshold (dB)",
        MIN_PROC_THRESH_DEF,
        MIN_PROC_THRESH_MIN,
        MIN_PROC_THRESH_MAX,
    ),
    control_port(
        c"Max ERB processing threshold (dB)",
        MAX_ERB_BUF_DEF,
        MAX_ERB_BUF_MIN,
        MAX_ERB_BUF_MAX,
    ),
    control_port(
        c"Max DF processing threshold (dB)",
        MAX_DF_BUF_DEF,
        MAX_DF_BUF_MIN,
        MAX_DF_BUF_MAX,
    ),
    control_port(
        c"Min Processing Buffer (frames)",
        MIN_PROC_BUF_DEF,
        MIN_PROC_BUF_MIN,
        MIN_PROC_BUF_MAX,
    ),
    control_port(c"Post Filter Beta", PF_BETA_DEF, PF_BETA_MIN, PF_BETA_MAX),
];

static MONO_PORTS: [PortInfo; 8] = {
    let [c0, c1, c2, c3, c4, c5] = CONTROL_PORTS;
    [
        audio_port(c"Audio In", PortKind::AudioIn),
        audio_port(c"Audio Out", PortKind::AudioOut),
        c0,
        c1,
        c2,
        c3,
        c4,
        c5,
    ]
};

static STEREO_PORTS: [PortInfo; 10] = {
    let [c0, c1, c2, c3, c4, c5] = CONTROL_PORTS;
    [
        audio_port(c"Audio In L", PortKind::AudioIn),
        audio_port(c"Audio In R", PortKind::AudioIn),
        audio_port(c"Audio Out L", PortKind::AudioOut),
        audio_port(c"Audio Out R", PortKind::AudioOut),
        c0,
        c1,
        c2,
        c3,
        c4,
        c5,
    ]
};

/// Plugins exported by `ladspa_descriptor`, by index.
static PLUGINS: [PluginInfo; 2] = [
    PluginInfo {
        unique_id: 7843795,
        label: c"deep_filter_mono",
        name: c"DeepFilter Mono",
        maker: c"Hendrik Schröter",
        copyright: c"MIT/Apache",
        channels: 1,
        ports: &MONO_PORTS,
    },
    PluginInfo {
        unique_id: 7843796,
        label: c"deep_filter_stereo",
        name: c"DeepFilter Stereo",
        maker: c"Hendrik Schröter",
        copyright: c"MIT/Apache",
        channels: 2,
        ports: &STEREO_PORTS,
    },
];

#[cfg(test)]
mod tests {
    use std::alloc::{GlobalAlloc, Layout, System};
    use std::cell::Cell;
    use std::sync::{Mutex, MutexGuard};

    use super::*;

    /// Counts allocations per thread, to check that run() does not allocate.
    struct CountingAlloc;
    thread_local! {
        static ALLOCS: Cell<usize> = const { Cell::new(0) };
    }
    fn count_alloc() {
        let _ = ALLOCS.try_with(|c| c.set(c.get() + 1));
    }
    unsafe impl GlobalAlloc for CountingAlloc {
        unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
            count_alloc();
            System.alloc(layout)
        }
        unsafe fn dealloc(&self, ptr: *mut u8, layout: Layout) {
            System.dealloc(ptr, layout)
        }
        unsafe fn realloc(&self, ptr: *mut u8, layout: Layout, new_size: usize) -> *mut u8 {
            count_alloc();
            System.realloc(ptr, layout, new_size)
        }
    }
    #[global_allocator]
    static ALLOC: CountingAlloc = CountingAlloc;

    /// Deterministic noise in [-0.5, 0.5).
    pub(crate) fn test_signal(n: usize) -> Vec<f32> {
        let mut seed = 1u32;
        (0..n)
            .map(|_| {
                seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
                (seed >> 8) as f32 / (1 << 24) as f32 - 0.5
            })
            .collect()
    }

    /// Connects mono ports like a host would and calls run() `cycles` times with `block`
    /// samples, at real-time pace. Returns the allocations during the last `measure` cycles and
    /// the last output block.
    fn run_mono(
        plugin: &mut DfPlugin,
        block: usize,
        cycles: usize,
        measure: usize,
    ) -> (usize, Vec<f32>) {
        let mut input = test_signal(block);
        let mut output = vec![0f32; block];
        // Attenuation limit 0 dB: the worker returns its input unchanged.
        let mut controls = [0f32, -15., 35., 35., 0., 0.];
        let mut ports = vec![input.as_mut_ptr(), output.as_mut_ptr()];
        ports.extend(controls.iter_mut().map(|c| c as *mut f32));
        let t_block = Duration::from_secs_f64(block as f64 / 48000.);
        let mut allocs = 0;
        for i in 0..cycles {
            let before = ALLOCS.with(|c| c.get());
            unsafe { plugin.run(block, &ports) };
            if i >= cycles - measure {
                allocs += ALLOCS.with(|c| c.get()) - before;
            }
            thread::sleep(t_block);
        }
        (allocs, output)
    }

    /// Tests count the process's threads, so they must not run concurrently.
    pub(crate) fn serial() -> MutexGuard<'static, ()> {
        static SERIAL: Mutex<()> = Mutex::new(());
        SERIAL.lock().unwrap_or_else(|e| e.into_inner())
    }

    /// Number of live DF worker threads in this process.
    fn thread_count() -> usize {
        std::fs::read_dir("/proc/self/task")
            .unwrap()
            .filter_map(|t| std::fs::read_to_string(t.ok()?.path().join("comm")).ok())
            .filter(|comm| comm.trim_end() == "df-worker")
            .count()
    }

    #[test]
    fn drop_joins_worker_thread() {
        let _serial = serial();
        let before = thread_count();
        for channels in [1, 2, 1, 2] {
            let mut plugin = new_df_plugin(channels, 48000);
            plugin.activate();
            plugin.deactivate();
            drop(plugin);
            assert_eq!(
                thread_count(),
                before,
                "worker thread still running after drop"
            );
        }
    }

    #[test]
    fn run_does_not_allocate() {
        let _serial = serial();
        let mut plugin = new_df_plugin(1, 48000);
        plugin.activate();
        let (allocs, out) = run_mono(&mut plugin, 1024, 100, 50);
        assert_eq!(allocs, 0, "run() allocated memory");
        assert!(out.iter().any(|&x| x != 0.), "no processed audio came back");
        assert!(!plugin.passthrough);
    }

    /// Control changes are forwarded to the worker from run(): that must not allocate either
    /// (an unbounded channel allocates a new block every few messages).
    #[test]
    fn control_changes_do_not_allocate() {
        let _serial = serial();
        let mut plugin = new_df_plugin(1, 48000);
        plugin.activate();
        let block = 480;
        let mut input = test_signal(block);
        let mut output = vec![0f32; block];
        let mut controls = [0f32, -15., 35., 35., 0., 0.];
        let mut ports = vec![input.as_mut_ptr(), output.as_mut_ptr()];
        ports.extend(controls.iter_mut().map(|c| c as *mut f32));
        let t_block = Duration::from_secs_f64(block as f64 / 48000.);
        let (cycles, measure) = (150, 100);
        let mut allocs = 0;
        for i in 0..cycles {
            // Change three controls on every block, incl. the buffer frames handled in run().
            unsafe {
                *ports[2 + 1] = -15. + (i % 10) as f32; // Min processing threshold
                *ports[2 + 4] = (i % 3) as f32; // Min Processing Buffer (frames)
                *ports[2 + 5] = if i % 2 == 0 { 0. } else { 0.01 }; // Post Filter Beta
            }
            let before = ALLOCS.with(|c| c.get());
            unsafe { plugin.run(block, &ports) };
            if i >= cycles - measure {
                allocs += ALLOCS.with(|c| c.get()) - before;
            }
            thread::sleep(t_block);
        }
        assert_eq!(allocs, 0, "run() allocated memory while controls changed");
        assert!(!plugin.passthrough);
        assert_eq!(plugin.control_hist.get(&DfControl::MinThreshDb), -15. + 9.);
    }

    /// Sends an impulse through the plugin in host blocks of one hop and returns after how many
    /// samples it comes out.
    fn impulse_latency(buffer_frames: f32) -> usize {
        let mut plugin = new_df_plugin(1, 48000);
        plugin.activate();
        let hop = plugin.hop_size;
        let mut input = vec![0f32; hop];
        let mut output = vec![0f32; hop];
        // Attenuation limit 0 dB: the worker returns its input unchanged, without delay.
        let mut controls = [0f32, -15., 35., 35., buffer_frames, 0.];
        let mut ports = vec![input.as_mut_ptr(), output.as_mut_ptr()];
        ports.extend(controls.iter_mut().map(|c| c as *mut f32));
        let (impulse_block, impulse_pos) = (5, 100);
        let mut out_stream = Vec::new();
        for i in 0..20 {
            input.fill(0.);
            if i == impulse_block {
                input[impulse_pos] = 1.;
            }
            unsafe { plugin.run(hop, &ports) };
            out_stream.extend_from_slice(&output);
            thread::sleep(Duration::from_secs_f64(hop as f64 / 48000.));
        }
        let peak = out_stream.iter().position(|&x| x == 1.).expect("impulse did not come out");
        peak - (impulse_block * hop + impulse_pos)
    }

    #[test]
    fn latency_follows_buffer_frames() {
        let _serial = serial();
        for frames in [0, 1, 2] {
            assert_eq!(
                impulse_latency(frames as f32),
                (1 + frames) * 480,
                "buffer frames {frames}"
            );
        }
    }

    /// While watched, the worker reports a summary every 10 frames; without a lease nothing.
    #[test]
    fn metrics_only_while_watched() {
        let _serial = serial();
        let mut plugin = new_df_plugin(1, 48000);
        plugin.activate();
        let rx = plugin.metrics_rx.take().expect("metrics receiver");
        let (_, _) = run_mono(&mut plugin, 480, 30, 30);
        assert!(rx.try_recv().is_err(), "metrics without a lease");

        plugin.watch.extend(5);
        let (allocs, _) = run_mono(&mut plugin, 480, 50, 50);
        assert_eq!(allocs, 0, "run() allocated memory while watched");
        thread::sleep(Duration::from_millis(100));
        let all: Vec<Metrics> = rx.try_iter().collect();
        assert!(all.len() >= 3, "only {} summaries", all.len());
        for m in &all {
            assert_eq!(m.frames, METRICS_FRAMES);
            assert_eq!(m.stage_counts.iter().sum::<u32>(), METRICS_FRAMES);
            // Test signal: noise in [-0.5, 0.5) -> peak about -6 dBFS
            assert!(
                m.in_peak_db() > -7. && m.in_peak_db() <= 0.,
                "{:?}",
                m.in_peak_db()
            );
            assert!(m.out_rms_db().is_finite() && m.proc_ms_avg() > 0.);
        }
    }

    #[test]
    fn unsupported_sample_rate_passes_audio_through() {
        let _serial = serial();
        let before = thread_count();
        let mut plugin = new_df_plugin(1, 44100);
        assert!(plugin.passthrough);
        assert_eq!(thread_count(), before, "worker thread still running");
        plugin.activate();
        let (allocs, out) = run_mono(&mut plugin, 256, 3, 3);
        assert_eq!(allocs, 0);
        assert_eq!(out, test_signal(256), "input was not passed through");
    }
}
