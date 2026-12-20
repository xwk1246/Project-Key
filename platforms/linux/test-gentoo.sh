#!/bin/sh
# Exercise the standalone installer without network, root or a Gentoo host.
set -eu
cd "$(dirname "$0")"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
sed -n '/^fetch_source() {/,/^}/p; /^build_gentoo() {/,/^build_arch() {/ { /^build_arch() {/!p; }' install.sh >"$work/functions"
. "$work/functions"
PROJECTKEY_SOURCE=$work/checkout
mkdir -p "$PROJECTKEY_SOURCE/platforms/linux" "$PROJECTKEY_SOURCE/tools/bigram-trainer"
cp CMakeLists.txt "$PROJECTKEY_SOURCE/platforms/linux/"
cd "$PROJECTKEY_SOURCE"
printf '#!/bin/sh\ntouch "$(dirname "$0")/models"\n' >tools/bigram-trainer/fetch-models.sh
for name in mcbopomofo llama; do
  printf '#!/bin/sh\nmkdir -p "$1/.git"\ntouch "$1/source"\n' >"tools/fetch-$name.sh"
done
chmod +x tools/*.sh tools/bigram-trainer/*.sh
step() { :; }
die() { exit 1; }
as_root() {
  command_text=$1
  shift
  (eval "$command_text")
}
emerge() {
  case "$*" in
    *--oneshot*) return ;;
  esac
  repo=$PORTDIR_OVERLAY
  [ "$(cat "$repo/profiles/repo_name")" = projectkey ]
  package=$repo/app-i18n/fcitx5-projectkey
  file=$package/fcitx5-projectkey-$gentoo_version.ebuild
  [ "$3" = "=app-i18n/fcitx5-projectkey-$gentoo_version" ]
  bash -n "$file"
  S=$work/unpacked FILESDIR=$package/files bash -ec '
    inherit() { :; }
    source "$1"
    # Gentoo defaults to shared libraries, but the bundled McBopomofo
    # targets are excluded from installation.
    cmake_src_configure() {
      [[ " ${mycmakeargs[*]} " == *" -DBUILD_SHARED_LIBS=OFF "* ]]
    }
    src_configure
    src_unpack
    test -f "$S/vendor/llama.cpp/source"
    test -f "$S/vendor/mcbopomofo/source"
    test ! -d "$S/vendor/llama.cpp/.git"
    test -f "$S/tools/bigram-trainer/models"
    test -f "$CMAKE_USE_DIR/CMakeLists.txt"
  ' bash "$file"
}
build_gentoo
test -d "$work/unpacked"
