//! Live metrics for monitoring tools such as DeepFilter Tray.
//!
//! The worker thread collects them only while a client is watching (`Watch(seconds)` over
//! D-Bus extends a lease), so an unwatched plugin does no extra work. Every `METRICS_FRAMES`
//! frames the worker hands a summary to the D-Bus thread through a bounded channel (`try_send`,
//! never blocks), which emits it as the `Metrics` signal.

use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;
use std::time::Instant;

use df::tract::Stage;
use ndarray::ArrayView2;

/// Frames per summary: 10 frames of 10 ms = 100 ms.
pub const METRICS_FRAMES: u32 = 10;
/// Longest lease a client can request.
const MAX_WATCH_SECS: u64 = 60;

fn epoch() -> Instant {
    static EPOCH: OnceLock<Instant> = OnceLock::new();
    *EPOCH.get_or_init(Instant::now)
}

/// Milliseconds since the first call in this process (monotonic).
pub fn now_ms() -> u64 {
    epoch().elapsed().as_millis() as u64
}

/// Lease set by clients: metrics are collected until this point in time.
#[derive(Default)]
pub struct Watch(AtomicU64);

impl Watch {
    /// Collect metrics for the next `secs` seconds (at most 60; a shorter lease does not cut an
    /// existing longer one).
    pub fn extend(&self, secs: u32) {
        let until = now_ms() + (secs as u64).min(MAX_WATCH_SECS) * 1000;
        self.0.fetch_max(until, Ordering::Relaxed);
    }

    pub fn active(&self, now_ms: u64) -> bool {
        now_ms < self.0.load(Ordering::Relaxed)
    }
}

/// Summary of `frames` processed frames.
#[derive(Clone, Copy, Debug, Default)]
pub struct Metrics {
    pub frames: u32,
    pub stage_counts: [u32; Stage::COUNT],
    lsnr_sum: f32,
    lsnr_frames: u32, // Frames in which the network ran (not silence / bypass)
    in_peak: f32,
    in_sq: f64,
    out_peak: f32,
    out_sq: f64,
    samples: u64,
    proc_ms_sum: f32,
    pub proc_ms_max: f32,
    pub underrun_samples: u32,
    pub dropped_frames: u32,
}

fn db(amplitude: f64) -> f64 {
    if amplitude > 0. {
        (20. * amplitude.log10()).max(-120.)
    } else {
        -120.
    }
}

// The getters are used by the D-Bus thread (feature "dbus") and the tests.
#[cfg_attr(not(feature = "dbus"), allow(dead_code))]
impl Metrics {
    pub fn add_frame(
        &mut self,
        input: ArrayView2<f32>,
        output: ArrayView2<f32>,
        stage: Stage,
        lsnr: f32,
        proc_ms: f32,
    ) {
        self.frames += 1;
        self.stage_counts[stage as usize] += 1;
        if !matches!(stage, Stage::Silence | Stage::Bypass) {
            self.lsnr_sum += lsnr;
            self.lsnr_frames += 1;
        }
        for &x in input.iter() {
            self.in_peak = self.in_peak.max(x.abs());
            self.in_sq += (x as f64) * (x as f64);
        }
        for &x in output.iter() {
            self.out_peak = self.out_peak.max(x.abs());
            self.out_sq += (x as f64) * (x as f64);
        }
        self.samples += input.len() as u64;
        self.proc_ms_sum += proc_ms;
        self.proc_ms_max = self.proc_ms_max.max(proc_ms);
    }

    /// Mean estimated SNR of the frames in which the network ran; NaN if it did not run.
    pub fn lsnr_db(&self) -> f64 {
        if self.lsnr_frames == 0 {
            f64::NAN
        } else {
            (self.lsnr_sum / self.lsnr_frames as f32) as f64
        }
    }
    pub fn in_peak_db(&self) -> f64 {
        db(self.in_peak as f64)
    }
    pub fn out_peak_db(&self) -> f64 {
        db(self.out_peak as f64)
    }
    pub fn in_rms_db(&self) -> f64 {
        db((self.in_sq / self.samples.max(1) as f64).sqrt())
    }
    pub fn out_rms_db(&self) -> f64 {
        db((self.out_sq / self.samples.max(1) as f64).sqrt())
    }
    pub fn proc_ms_avg(&self) -> f64 {
        (self.proc_ms_sum / self.frames.max(1) as f32) as f64
    }
}

#[cfg(test)]
mod tests {
    use ndarray::Array2;

    use super::*;

    /// The worker does this once per 10 ms frame while watched: it must stay negligible next to
    /// the model (about 1-2.5 ms per frame).
    #[test]
    fn add_frame_is_cheap() {
        let input = Array2::from_shape_fn((2, 480), |(c, i)| ((i * 7 + c) % 13) as f32 / 13. - 0.5);
        let output = input.clone();
        let mut m = Metrics::default();
        let n = 10_000;
        let t0 = Instant::now();
        for i in 0..n {
            m.add_frame(
                input.view(),
                output.view(),
                Stage::ErbDf,
                i as f32 % 30.,
                1.,
            );
            if m.frames == METRICS_FRAMES {
                m = Metrics::default();
            }
        }
        let per_frame_us = t0.elapsed().as_secs_f64() * 1e6 / n as f64;
        eprintln!("Metrics::add_frame (stereo): {per_frame_us:.2} us per 10 ms frame");
        // Generous bound for slow / debug builds; typically a few microseconds.
        assert!(per_frame_us < 100., "{per_frame_us} us");
    }

    #[test]
    fn watch_lease() {
        let w = Watch::default();
        assert!(!w.active(now_ms()));
        w.extend(1);
        assert!(w.active(now_ms()));
        assert!(!w.active(now_ms() + 1001));
        w.extend(1000); // capped at 60 s
        assert!(!w.active(now_ms() + 60_001));
    }
}
