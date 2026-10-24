#!/bin/sh
# Usage: ./compile.sh [dev|release-lto]  (default: release-lto)
# dev:         target/debug/libdeep_filter_ladspa.so
# release-lto: target/release-lto/libdeep_filter_ladspa.so
cargo build --profile "${1:-release-lto}" -p deep-filter-ladspa --features dbus
