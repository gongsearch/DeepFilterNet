//! Minimal LADSPA C interface (see ladspa.h), replacing the unmaintained `ladspa` crate.
//!
//! The host loads the library, calls `ladspa_descriptor(index)` and then uses the function
//! pointers of the returned descriptor. Every entry point catches panics, since unwinding into
//! the C host would abort it.

use std::ffi::{c_char, c_int, c_ulong, c_void, CStr};
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::ptr;
use std::sync::OnceLock;

use crate::{new_df_plugin, DfPlugin, PLUGINS};

pub type Data = f32;

pub const PORT_INPUT: c_int = 0x1;
pub const PORT_OUTPUT: c_int = 0x2;
pub const PORT_CONTROL: c_int = 0x4;
pub const PORT_AUDIO: c_int = 0x8;

pub const HINT_BOUNDED_BELOW: c_int = 0x1;
pub const HINT_BOUNDED_ABOVE: c_int = 0x2;
pub const HINT_DEFAULT_MINIMUM: c_int = 0x40;
pub const HINT_DEFAULT_MAXIMUM: c_int = 0x140;
pub const HINT_DEFAULT_1: c_int = 0x240;

#[repr(C)]
struct PortRangeHint {
    hint_descriptor: c_int,
    lower_bound: Data,
    upper_bound: Data,
}

type Handle = *mut c_void;

/// `LADSPA_Descriptor` from ladspa.h.
#[repr(C)]
pub struct Descriptor {
    unique_id: c_ulong,
    label: *const c_char,
    properties: c_int,
    name: *const c_char,
    maker: *const c_char,
    copyright: *const c_char,
    port_count: c_ulong,
    port_descriptors: *const c_int,
    port_names: *const *const c_char,
    port_range_hints: *const PortRangeHint,
    implementation_data: *mut c_void,
    instantiate: extern "C" fn(*const Descriptor, c_ulong) -> Handle,
    connect_port: extern "C" fn(Handle, c_ulong, *mut Data),
    activate: Option<extern "C" fn(Handle)>,
    run: extern "C" fn(Handle, c_ulong),
    run_adding: Option<extern "C" fn(Handle, c_ulong)>,
    set_run_adding_gain: Option<extern "C" fn(Handle, Data)>,
    deactivate: Option<extern "C" fn(Handle)>,
    cleanup: extern "C" fn(Handle),
}

#[derive(Clone, Copy, PartialEq)]
pub enum PortKind {
    AudioIn,
    AudioOut,
    ControlIn,
}

/// Rust-side description of a port, turned into the C tables by `ladspa_descriptor`.
pub struct PortInfo {
    pub name: &'static CStr,
    pub kind: PortKind,
    pub default: c_int, // HINT_DEFAULT_* or 0
    pub bounds: Option<(f32, f32)>,
}

pub struct PluginInfo {
    pub unique_id: c_ulong,
    pub label: &'static CStr,
    pub name: &'static CStr,
    pub maker: &'static CStr,
    pub copyright: &'static CStr,
    pub channels: usize,
    pub ports: &'static [PortInfo],
}

/// A descriptor together with the tables it points into. Built once and never moved or freed,
/// so the pointers stay valid as long as the library is loaded.
struct DescriptorData {
    descriptor: Descriptor,
    _port_descriptors: Vec<c_int>,
    _port_names: Vec<*const c_char>,
    _port_range_hints: Vec<PortRangeHint>,
}
// Only immutable data and pointers to 'static data or to the Vecs above.
unsafe impl Send for DescriptorData {}
unsafe impl Sync for DescriptorData {}

fn build_descriptor(info: &'static PluginInfo) -> DescriptorData {
    let port_descriptors: Vec<c_int> = info
        .ports
        .iter()
        .map(|p| match p.kind {
            PortKind::AudioIn => PORT_INPUT | PORT_AUDIO,
            PortKind::AudioOut => PORT_OUTPUT | PORT_AUDIO,
            PortKind::ControlIn => PORT_INPUT | PORT_CONTROL,
        })
        .collect();
    let port_names: Vec<*const c_char> = info.ports.iter().map(|p| p.name.as_ptr()).collect();
    let port_range_hints: Vec<PortRangeHint> = info
        .ports
        .iter()
        .map(|p| {
            let (lower_bound, upper_bound) = p.bounds.unwrap_or((0., 0.));
            let bounded = if p.bounds.is_some() {
                HINT_BOUNDED_BELOW | HINT_BOUNDED_ABOVE
            } else {
                0
            };
            PortRangeHint {
                hint_descriptor: p.default | bounded,
                lower_bound,
                upper_bound,
            }
        })
        .collect();
    DescriptorData {
        descriptor: Descriptor {
            unique_id: info.unique_id,
            label: info.label.as_ptr(),
            properties: 0,
            name: info.name.as_ptr(),
            maker: info.maker.as_ptr(),
            copyright: info.copyright.as_ptr(),
            port_count: info.ports.len() as c_ulong,
            port_descriptors: port_descriptors.as_ptr(),
            port_names: port_names.as_ptr(),
            port_range_hints: port_range_hints.as_ptr(),
            implementation_data: info as *const PluginInfo as *mut c_void,
            instantiate,
            connect_port,
            activate: Some(activate),
            run,
            run_adding: None,
            set_run_adding_gain: None,
            deactivate: Some(deactivate),
            cleanup,
        },
        _port_descriptors: port_descriptors,
        _port_names: port_names,
        _port_range_hints: port_range_hints,
    }
}

static DESCRIPTORS: OnceLock<Vec<DescriptorData>> = OnceLock::new();

/// Entry point looked up by LADSPA hosts.
#[no_mangle]
pub extern "C" fn ladspa_descriptor(index: c_ulong) -> *const Descriptor {
    let descriptors = DESCRIPTORS.get_or_init(|| PLUGINS.iter().map(build_descriptor).collect());
    match descriptors.get(index as usize) {
        Some(d) => &d.descriptor,
        None => ptr::null(),
    }
}

struct Instance {
    plugin: DfPlugin,
    info: &'static PluginInfo,
    ports: Vec<*mut Data>, // Set by connect_port, indexed like info.ports
    failed: bool,          // A call panicked; only pass audio through from now on
}

impl Instance {
    /// Copies input to output, e.g. after the plugin panicked.
    unsafe fn passthrough(&self, sample_count: usize) {
        let ch = self.info.channels;
        for c in 0..ch {
            let (i, o) = (self.ports[c], self.ports[ch + c]);
            if !i.is_null() && !o.is_null() {
                ptr::copy(i, o, sample_count); // Buffers may be the same (in-place processing)
            }
        }
    }
}

fn log_panic(what: &str) {
    log::error!(
        "DF | Panic in LADSPA {}, passing audio through from now on",
        what
    );
}

extern "C" fn instantiate(descriptor: *const Descriptor, sample_rate: c_ulong) -> Handle {
    let result = catch_unwind(|| {
        let info = unsafe { &*((*descriptor).implementation_data as *const PluginInfo) };
        #[allow(clippy::unnecessary_cast)] // c_ulong is 32 bit on Windows
        let plugin = new_df_plugin(info.channels, sample_rate as u64);
        Box::into_raw(Box::new(Instance {
            plugin,
            info,
            ports: vec![ptr::null_mut(); info.ports.len()],
            failed: false,
        }))
    });
    match result {
        Ok(instance) => instance as Handle,
        Err(_) => {
            log::error!("DF | Panic in LADSPA instantiate");
            ptr::null_mut()
        }
    }
}

extern "C" fn connect_port(handle: Handle, port: c_ulong, data: *mut Data) {
    let instance = unsafe { &mut *(handle as *mut Instance) };
    if let Some(p) = instance.ports.get_mut(port as usize) {
        *p = data;
    }
}

extern "C" fn activate(handle: Handle) {
    let instance = unsafe { &mut *(handle as *mut Instance) };
    if !instance.failed && catch_unwind(AssertUnwindSafe(|| instance.plugin.activate())).is_err() {
        log_panic("activate");
        instance.failed = true;
    }
}

extern "C" fn run(handle: Handle, sample_count: c_ulong) {
    let instance = unsafe { &mut *(handle as *mut Instance) };
    let n = sample_count as usize;
    if instance.ports.iter().any(|p| p.is_null()) {
        return; // Host did not connect all ports
    }
    if !instance.failed {
        let ports = &instance.ports;
        let plugin = &mut instance.plugin;
        if catch_unwind(AssertUnwindSafe(|| unsafe { plugin.run(n, ports) })).is_ok() {
            return;
        }
        log_panic("run");
        instance.failed = true;
    }
    unsafe { instance.passthrough(n) };
}

extern "C" fn deactivate(handle: Handle) {
    let instance = unsafe { &mut *(handle as *mut Instance) };
    if !instance.failed && catch_unwind(AssertUnwindSafe(|| instance.plugin.deactivate())).is_err()
    {
        log_panic("deactivate");
        instance.failed = true;
    }
}

extern "C" fn cleanup(handle: Handle) {
    let instance = unsafe { Box::from_raw(handle as *mut Instance) };
    if catch_unwind(AssertUnwindSafe(move || drop(instance))).is_err() {
        log::error!("DF | Panic in LADSPA cleanup");
    }
}

#[cfg(test)]
mod tests {
    use std::time::Duration;

    use super::*;
    use crate::tests::{serial, test_signal};

    fn c_str(p: *const c_char) -> &'static str {
        unsafe { CStr::from_ptr(p) }.to_str().unwrap()
    }

    #[test]
    fn descriptors() {
        let d = unsafe { &*ladspa_descriptor(1) };
        assert_eq!(d.unique_id, 7843796);
        assert_eq!(c_str(d.label), "deep_filter_stereo");
        assert_eq!(c_str(d.maker), "Hendrik Schröter");
        assert_eq!(d.port_count, 10);
        let names: Vec<_> = (0..10).map(|i| c_str(unsafe { *d.port_names.add(i) })).collect();
        assert_eq!(
            &names[..5],
            [
                "Audio In L",
                "Audio In R",
                "Audio Out L",
                "Audio Out R",
                "Attenuation Limit (dB)"
            ]
        );
        let kinds: Vec<_> = (0..10).map(|i| unsafe { *d.port_descriptors.add(i) }).collect();
        assert_eq!(&kinds[..5], [9, 9, 10, 10, 5]);
        let h = unsafe { &*d.port_range_hints.add(4) };
        assert_eq!(
            h.hint_descriptor,
            HINT_DEFAULT_MAXIMUM | HINT_BOUNDED_BELOW | HINT_BOUNDED_ABOVE
        );
        assert_eq!((h.lower_bound, h.upper_bound), (0., 100.));
        assert!(ladspa_descriptor(2).is_null());
        assert_eq!(
            ladspa_descriptor(0),
            ladspa_descriptor(0),
            "descriptor must be cached"
        );
    }

    /// Drives the mono plugin through the C entry points, like a host does.
    fn run_host(sample_rate: c_ulong, in_place: bool) -> (Vec<f32>, Vec<f32>) {
        let block = 480;
        let d = unsafe { &*ladspa_descriptor(0) };
        let h = (d.instantiate)(d, sample_rate);
        assert!(!h.is_null());
        let input = test_signal(block);
        let mut buf = input.clone();
        let mut out = vec![0f32; block];
        // Attenuation limit 0 dB: the worker returns its input unchanged.
        let mut controls = [0f32, -15., 35., 35., 0., 0.];
        (d.connect_port)(h, 0, buf.as_mut_ptr());
        (d.connect_port)(
            h,
            1,
            if in_place {
                buf.as_mut_ptr()
            } else {
                out.as_mut_ptr()
            },
        );
        for (i, c) in controls.iter_mut().enumerate() {
            (d.connect_port)(h, 2 + i as c_ulong, c);
        }
        (d.activate.unwrap())(h);
        for _ in 0..50 {
            buf.copy_from_slice(&input);
            (d.run)(h, block as c_ulong);
            std::thread::sleep(Duration::from_millis(10));
        }
        (d.deactivate.unwrap())(h);
        (d.cleanup)(h);
        (input, if in_place { buf } else { out })
    }

    #[test]
    fn host_processes_audio() {
        let _serial = serial();
        let (_, out) = run_host(48000, false);
        assert!(out.iter().any(|&x| x != 0.), "no processed audio came back");
    }

    #[test]
    fn host_in_place_passthrough() {
        let _serial = serial();
        // Unsupported rate: audio is passed through, also with input == output buffer.
        let (input, out) = run_host(44100, true);
        assert_eq!(out, input);
    }
}
