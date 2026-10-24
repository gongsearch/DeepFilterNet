#!/bin/sh
# Usage: ./compile.sh [dev|release-ladspa]  (default: release-ladspa)
# dev:            target/debug/libdeep_filter_ladspa.so
# release-ladspa: target/release-ladspa/libdeep_filter_ladspa.so
# Built for this machine's CPU (target-cpu=native); the result may not run on other CPUs.
RUSTFLAGS="${RUSTFLAGS:+$RUSTFLAGS }-C target-cpu=native" \
  cargo build --profile "${1:-release-ladspa}" -p deep-filter-ladspa --features dbus
