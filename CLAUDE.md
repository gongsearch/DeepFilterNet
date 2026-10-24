# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Overview

DeepFilterNet is a speech enhancement (noise suppression) framework for full-band 48 kHz audio. It is a mixed Rust/Python repo: a Cargo workspace (`libDF`, `pyDF`, `pyDF-data`, `ladspa`, `demo`) plus the PyTorch training/inference package in `DeepFilterNet/`.

## Build / lint / test

Rust (workspace root):
```bash
cargo build -p deep_filter                                    # core lib (default features only)
cargo build --profile release-ladspa -p deep-filter-ladspa    # LADSPA plugin, release-lto but panic=unwind (what ./compile.sh does)
cargo build --release -p deep-filter-ladspa                   # -> target/release/libdeep_filter_ladspa.so
cargo run -p deep_filter --release --features=tract,bin,wav-utils,transforms --bin deep-filter -- \
    ./assets/noisy_snr0.wav -m ./models/DeepFilterNet3_onnx.tar.gz -o out -vvvv
cargo test --all-features -p deep_filter                      # needs HDF5 headers (dataset feature)
# libDF unit tests need at least these features; hdf5-static builds a bundled HDF5, needed when
# the system HDF5 is too new for the pinned hdf5-sys (e.g. 2.x). Append <test_name> for one test.
cargo test -p deep_filter --features transforms,wav-utils,dataset,logging,hdf5-static
cargo test -p deep-filter-ladspa                              # plugin tests (threads, no allocation in run())
cargo +nightly fmt --all -- --check
cargo +nightly clippy -p deep_filter --tests --all-features -- -D warnings
cargo +nightly run -p df-demo --features ui --bin df-demo --release   # Linux demo UI
```
Most libDF code is feature-gated (`tract`, `transforms`, `dataset`, `bin`, `wav-utils`, `capi`, `wasm`, …; see `libDF/Cargo.toml`), so pass the features a module needs or it won't compile/test. MSRV is 1.70 (`clippy.toml`); rustfmt uses max width 100 and `group_imports = "StdExternalCrate"`.

Python (see README for full setup):
```bash
poetry -C DeepFilterNet install -E train -E eval --no-root && export PYTHONPATH=$PWD/DeepFilterNet
maturin develop --release -m pyDF/Cargo.toml          # builds `libdf` python module
maturin develop --release -m pyDF-data/Cargo.toml     # builds `libdfdata` (needs libhdf5-dev; or --features hdf5-static)
python DeepFilterNet/df/scripts/test_df.py            # CI integration test
python DeepFilterNet/df/enhance.py -m DeepFilterNet3 assets/noisy_snr0.wav
```
Python style: black + isort (line length 100), flake8 config in `.flake8`.

## Architecture

- **libDF** (crate `deep_filter`, lib name `df`): Rust core.
  - `lib.rs`: `DFState` — STFT/ISTFT analysis/synthesis, ERB band features, normalization. Shared by Python (via pyDF) and Rust inference so features match training exactly.
  - `tract.rs`: Rust inference engine `DfTract` using `tract` to run the exported ONNX models (encoder / ERB decoder / DF decoder) from a `.tar.gz` in `models/`. `DfParams` loads the model (default DFN3 model is embedded via `default-model` / `default-model-ll` features); `RuntimeParams` holds channels, post-filter beta, attenuation limit, and the LSNR thresholds (`min_db_thresh`, `max_db_erb_thresh`, `max_db_df_thresh`) that decide which decoder stages run per frame. `process()` consumes/produces one hop (`hop_size` samples × channels).
  - `dataset.rs`, `dataloader.rs`, `augmentations.rs`, `hdf5_key_cache.rs`: HDF5-based training data pipeline (feature `dataset`), exposed to Python via pyDF-data.
  - `capi.rs` (C API, `cbindgen.toml`), `wasm.rs`, `bin/enhance_wav.rs` (`deep-filter` CLI).
- **pyDF** → Python module `libdf` (STFT/feature wrapper, stubs in `libdf.pyi`). **pyDF-data** → `libdfdata` (PyTorch data loader over libDF datasets).
- **DeepFilterNet/df**: PyTorch models (`deepfilternet{,2,3}.py`, `multiframe.py`), `train.py`, `enhance.py` (the `deepFilter` CLI), `config.py` (ini-based model config), `checkpoint.py` (downloads/loads pretrained models).
- **ladspa** (`ladspa/src/lib.rs`): real-time LADSPA plugin (mono + stereo descriptors) for PipeWire filter-chain (configs in `ladspa/filter-chain-configs/`). `run()` is called on the host's audio thread: it buffers input into hop-sized frames and hands them to a per-instance worker thread over bounded `sync_channel`s; the worker owns the `DfTract` and sends enhanced frames back. Control-port changes are forwarded to the worker via a separate channel. Optional `dbus` feature exposes controls over D-Bus. Anything on the `run()` path must not block or panic (a panic aborts the host process). Logging uses `RUST_LOG` (`RUST_LOG_STYLE=SYSTEMD` switches to syslog-style output).

## Local notes

The `deepfilternet-0.5.6-*.patch` files in the repo root are patches against the upstream 0.5.6 release (ladspa latency/worker-thread fixes, `time` crate lockfile bump). They target the 0.5.6 version of `ladspa/src/lib.rs`, which differs from the channel-based implementation in this tree, so they do not apply directly here.
