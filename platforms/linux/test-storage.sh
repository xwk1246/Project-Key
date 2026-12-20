#!/bin/sh
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
c++ -std=c++20 -I../../core/engine Sources/Storage.cpp Settings/StorageTest.cpp $(pkg-config --cflags --libs libcrypto libsecret-1) -o "$tmp/test"
cd "$tmp"
export PROJECTKEY_ISOLATED_STORAGE_TEST=1 HOME="$tmp" XDG_RUNTIME_DIR="$tmp" XDG_DATA_HOME="$tmp/data" XDG_CONFIG_HOME="$tmp/config"
unset GNOME_KEYRING_CONTROL DBUS_SESSION_BUS_ADDRESS
dbus-run-session -- sh -ec '
  printf test | gnome-keyring-daemon --unlock --components=secrets
  ./test create
  DBUS_SESSION_BUS_ADDRESS=unix:path="$HOME/nonexistent" ./test unavailable
  ./test read
'
