#!/bin/sh
# Installs Project Key on Linux, set up and ready to type with:
#   curl -fsSL https://github.com/KoukeNeko/Project-Key/releases/latest/download/install.sh | sh
# 1. The program, as a package the package manager can remove again: from the apt or dnf
#    repository where one is built for the system (Debian 13, Ubuntu 24.04 and 22.04, Fedora 43 on
#    x86_64); anywhere else built here from the latest release's source (apt, dnf, zypper, pacman or Portage).
# 2. What a package cannot do for the user: Fcitx5 as the input method and started at login,
#    Project Key in Fcitx5's input methods, and on GNOME the extension turned on.
# Run it as yourself, not with sudo: it asks for the password where it needs one, through sudo
# in a terminal and through pkexec's dialog without one. Running it again updates Project Key and
# repairs the setup.
# PROJECTKEY_SOURCE=<checkout> builds from that checkout instead of the latest release.
set -eu

# Run as `curl ... | sh`, the script is read from standard input, which a command it runs (apt's
# debconf, for one) may read from too and cut the script short. The shell reads a function whole
# before running it, so all of it is in main, called at the end.
main() {

REPO=KoukeNeko/Project-Key
PAGES=https://koukeneko.github.io/Project-Key
UUID=project-key@koukeneko.github.io

if [ -t 1 ]; then bold=$(printf '\033[1m'); dim=$(printf '\033[2m'); plain=$(printf '\033[0m'); else bold= dim= plain=; fi
step() { printf '%s==> %s%s\n' "$bold" "$*" "$plain"; }
note() { printf '    %s\n' "$*"; }
die() { printf '錯誤：%s\n' "$*" >&2; died=true; exit 1; }

[ "$(id -u)" != 0 ] || die "請以一般使用者身分執行，毋須加上 sudo；需要管理員權限時將提示輸入密碼。"
[ "$(uname -s)" = Linux ] || die "這個指令只適用於 Linux；macOS 與 Windows 的安裝方式見 https://github.com/$REPO#安裝"
# Commands that need root go through as_root: sudo in a terminal; without one (started from the
# desktop), pkexec, which asks for the password in a dialog of the desktop's. pkexec asks on every
# call, so each step runs its root commands as one script, $1, given the rest as its arguments.
if (: </dev/tty) 2>/dev/null; then terminal=true; else terminal=false; fi
if [ "$terminal" = true ]; then
  command -v sudo >/dev/null || die "需要 sudo 才能安裝套件。"
else
  command -v pkexec >/dev/null || die "沒有終端機時需要 pkexec 詢問密碼；請在終端機執行這個指令。"
fi
as_root() {
  # needrestart (Ubuntu 22.04) would stop apt to ask which services to restart, gdm3 among them,
  # which would end the session the user is in: it only lists them.
  script="export NEEDRESTART_MODE=l
$1"
  shift
  if [ "$terminal" = true ]; then
    sudo /bin/sh -ec "$script" sh "$@"
  else
    pkexec /bin/sh -ec "$script" sh "$@"
  fi
}
command -v curl >/dev/null || die "需要 curl。"
[ -r /etc/os-release ] || die "讀不到 /etc/os-release，無法判斷發行版。"
# shellcheck disable=SC1091
. /etc/os-release
arch=$(uname -m)
case " ${ID:-} ${ID_LIKE:-} " in *suse*) suse=true ;; *) suse=false ;; esac  # Leap and Tumbleweed
work=$(mktemp -d "${TMPDIR:-/tmp}/projectkey.XXXXXX")
chmod 755 "$work"  # apt reads the downloaded package as its own user
# A command that fails stops the script (set -e) without a word of its own: say so, not end silently.
trap 'status=$?; rm -rf "$work"; [ "$status" = 0 ] || [ "${died:-}" = true ] || printf "錯誤：安裝沒有完成；原因見上方最後的訊息。\n" >&2' EXIT

step "安裝 Project Key（需要系統管理員密碼）"
# In a terminal, asks once for the password, before the long steps, rather than in the middle of them.
[ "$terminal" = false ] || sudo -v

# ---- 1. The program ----

# The latest release's description from GitHub's API, asked for once. The API allows 60 requests
# an hour from an address without a token; past that (403), the same fields come from github.com:
# the tag from where releases/latest leads, and the files' URLs from the release's list of them.
latest_release() {
  if [ ! -s "$work/release.json" ] && ! curl -fsSL "https://api.github.com/repos/$REPO/releases/latest" >"$work/release.json" 2>/dev/null; then
    latest=$(curl -fsSLI -o /dev/null -w '%{url_effective}' "https://github.com/$REPO/releases/latest") || latest=
    tag=${latest##*/tag/}
    case "$latest" in */tag/*) ;; *) tag= ;; esac
    {
      printf '"tag_name": "%s"\n' "$tag"
      [ -z "$tag" ] || curl -fsSL "https://github.com/$REPO/releases/expanded_assets/$tag" |
        grep -o 'href="/[^"]*/releases/download/[^"]*"' | sed 's|^href="|"https://github.com|'
    } >"$work/release.json"
  fi
  cat "$work/release.json"
}

# The data package (dictionary and models, over 100 MB) is attached to each release rather than
# kept in the repository, signed with the repository's key: downloaded and checked here. Without
# its signature on the release, the package is built from source instead of installed unchecked.
signed_data_package() {  # $1: deb or rpm
  latest_release | grep -q "projectkey-data[^\"]*\\.$1\\.asc\""
}

fetch_data_package() {  # $1: the key file, $2: deb or rpm
  url=$(latest_release | grep -o "https://[^\"]*projectkey-data[^\"]*\\.$2\"" | tr -d '"' | head -1)
  [ -n "$url" ] || die "最新的發行版本沒有資料套件。"
  file="$work/$(basename "$url")"
  curl -fsSL --retry 3 -o "$file" "$url"
  curl -fsSL --retry 3 -o "$file.asc" "$url.asc"
  gnupg=$(mktemp -d "$work/gnupg.XXXXXX")
  GNUPGHOME=$gnupg gpg --batch --quiet --import "$1" 2>/dev/null
  GNUPGHOME=$gnupg gpg --batch --quiet --verify "$file.asc" "$file" 2>/dev/null || die "資料套件的簽章不符，沒有安裝。"
  data_package=$file
}

# Another repository the system lists failing (one whose key is missing, issue #4) fails all of
# apt-get update; what is needed from the rest is then still there, and apt-get install says if not.
apt_update='apt-get update || echo "注意：apt-get update 回報錯誤（見上方），仍繼續安裝。" >&2'

install_from_apt_repository() {
  command -v gpg >/dev/null || as_root 'apt-get install -y gpg'
  curl -fsSL "$PAGES/apt/key.asc" -o "$work/key.asc"
  step "下載並驗證詞庫與選字模型（約 100 MB）"
  fetch_data_package "$work/key.asc" deb
  step "加入 Project Key 的 apt 套件庫（$suite）並安裝套件"
  as_root '
    install -D -m 644 "$1" /etc/apt/keyrings/projectkey.asc
    echo "deb [signed-by=/etc/apt/keyrings/projectkey.asc] $2/apt $3 main" >/etc/apt/sources.list.d/projectkey.list
    '"$apt_update"'
    apt-get install -y "$4" fcitx5-projectkey' "$work/key.asc" "$PAGES" "$suite" "$data_package"
}

install_from_dnf_repository() {
  command -v gpg >/dev/null || as_root 'dnf install -y gnupg2'
  curl -fsSL "$PAGES/rpm/key.asc" -o "$work/key.asc"
  step "下載並驗證詞庫與選字模型（約 100 MB）"
  fetch_data_package "$work/key.asc" rpm
  step "加入 Project Key 的 dnf 套件庫並安裝套件"
  as_root '
    printf "%s\n" "[projectkey]" "name=Project Key" "baseurl=$1/rpm" "enabled=1" "gpgcheck=0" "repo_gpgcheck=1" \
      "gpgkey=$1/rpm/key.asc" >/etc/yum.repos.d/projectkey.repo
    dnf install -y "$2" fcitx5-projectkey' "$PAGES" "$data_package"
}

# The source to build: the latest release, or PROJECTKEY_SOURCE.
fetch_source() {
  src=$work/source
  if [ -n "${PROJECTKEY_SOURCE:-}" ]; then
    step "從 $PROJECTKEY_SOURCE 建置"
    # A copy, so the build leaves the checkout as it was.
    mkdir "$src"
    tar -C "$PROJECTKEY_SOURCE" --exclude=./.git --exclude=./platforms/linux/build --exclude=./platforms/linux/dist \
      --exclude=./platforms/linux/arch/src --exclude=./platforms/linux/arch/pkg -cf - . | tar -C "$src" -xf -
    return
  fi
  tag=$(latest_release | sed -n 's/.*"tag_name": *"\([^"]*\)".*/\1/p' | head -1)
  [ -n "$tag" ] || die "找不到最新的發行版本。"
  step "下載 Project Key $tag 的原始碼"
  mkdir "$src"
  curl -fsSL --retry 3 "https://github.com/$REPO/archive/refs/tags/$tag.tar.gz" | tar -xz -C "$src" --strip-components=1
  # The settings window's contributor list, which the source leaves out; nothing else needs it.
  if ! curl -fsSL --retry 3 -o "$work/contributors.tar.gz" "https://github.com/$REPO/releases/download/$tag/contributors.tar.gz" ||
     ! tar -xzf "$work/contributors.tar.gz" -C "$src/core/data"; then
    note "無法取得貢獻者名單，「關於」頁面將不顯示名單。"
  fi
}

# The build's own errors, which debhelper follows with pages of CMake's compiler checks.
build_failed() {
  # dh_install prints the failing cp command after cp's own diagnostic.
  grep -m5 -B5 -A8 -e '^cp:' -e 'CMake Error' -e 'error:' "$work/build.log" >&2 || tail -30 "$work/build.log" >&2
  die "建置失敗。"
}

# The build-dependency lists are release.yml's, which builds the published packages the same way.
build_deb() {
  step "安裝建置所需的套件"
  # On Plasma 5 (Kubuntu 22.04 and 24.04) the KDE settings window is built with Qt 5, KDE's look's (CMakeLists.txt).
  qt5=
  if ls /usr/lib/*/qt5/plugins/platformthemes/KDEPlasmaPlatformTheme.so >/dev/null 2>&1; then qt5=qtbase5-dev; fi
  as_root '
    '"$apt_update"'
    apt-get install -y --no-install-recommends ca-certificates git curl make build-essential dpkg-dev debhelper \
      fakeroot cmake ninja-build g++ python3 pkg-config libfcitx5core-dev libfcitx5config-dev libfcitx5utils-dev \
      fcitx5-modules-dev libxcb1-dev libxcb-xkb-dev libcairo2-dev libpango1.0-dev libwayland-dev qt6-base-dev \
      libadwaita-1-dev libsoup-3.0-dev libsecret-1-dev libssl-dev libjson-glib-dev '"$qt5"
  fetch_source
  step "建置套件（下載詞庫與模型，需要數分鐘）"
  # Ubuntu builds with debug symbols and LTO can exceed 5 GiB during dh_install.
  # Respect an explicit TMPDIR and avoid noexec mounts (the build runs tests).
  build_tmp=${TMPDIR:-/var/tmp}
  if [ -z "${TMPDIR:-}" ] && [ "$(df -Pk /var/tmp | awk 'END {print $4+0}')" -lt 6291456 ] &&
     [ "$(df -Pk "$work" | awk 'END {print $4+0}')" -ge 6291456 ] &&
     printf '#!/bin/sh\nexit 0\n' > "$work/exec-test" && chmod +x "$work/exec-test" && "$work/exec-test" 2>/dev/null; then
    step "暫存空間不足，改用 $work 建置套件"
    build_tmp=$work
  fi
  TMPDIR="$build_tmp" sh "$src/platforms/linux/package-deb.sh" >"$work/build.log" 2>&1 || build_failed
  step "安裝套件"
  as_root 'apt-get install -y --reinstall "$@"' "$src"/platforms/linux/dist/*.deb
}

build_rpm() {  # $1: dnf or zypper
  step "安裝建置所需的套件"
  if [ "$1" = zypper ]; then
    as_root '
      zypper -n install rpm-build make tar gzip findutils git curl cmake ninja gcc-c++ python3 pkgconf-pkg-config \
        fcitx5-devel libxcb-devel cairo-devel pango-devel wayland-devel qt6-base-devel libsecret-devel openssl-devel libadwaita-devel \
        libsoup-devel json-glib-devel'
  else
    as_root '
      dnf install -y rpm-build make tar gzip findutils git curl cmake ninja-build gcc-c++ python3 pkgconf-pkg-config \
        fcitx5-devel libxcb-devel cairo-devel pango-devel wayland-devel qt6-qtbase-devel libsecret-devel openssl-devel libadwaita-devel \
        libsoup3-devel json-glib-devel'
  fi
  fetch_source
  step "建置套件（下載詞庫與模型，需要數分鐘）"
  sh "$src/platforms/linux/package-rpm.sh" >"$work/build.log" 2>&1 || build_failed
  step "安裝套件"
  if [ "$1" = zypper ]; then
    # Built here, so signed by no one. The recommended toolkit modules (rpm/fcitx5-projectkey.spec)
    # even where zypper is set to install only what is required.
    as_root 'zypper -n install --allow-unsigned-rpm --recommends "$@"' "$src"/platforms/linux/dist/*.rpm
  else
    as_root 'dnf install -y "$@"' "$src"/platforms/linux/dist/*.rpm
  fi
}

build_gentoo() {
  step "透過 Portage 安裝下載工具"
  as_root 'emerge --ask=n --oneshot --noreplace dev-vcs/git dev-lang/python'
  fetch_source
  # Fetch as the user before Portage enters its network sandbox.
  "$src/tools/bigram-trainer/fetch-models.sh"
  "$src/tools/fetch-mcbopomofo.sh" "$src/vendor/mcbopomofo"
  "$src/tools/fetch-llama.sh" "$src/vendor/llama.cpp"

  gentoo_version=$(sed -n 's/^project(fcitx5-projectkey VERSION \([0-9.]*\) .*/\1/p' "$src/platforms/linux/CMakeLists.txt")
  printf '%s\n' "$gentoo_version" | grep -Eq '^[0-9]+(\.[0-9]+)+$' || die "無法辨識 Project Key 版本。"
  overlay=$work/projectkey
  pkg=$overlay/app-i18n/fcitx5-projectkey
  mkdir -p "$overlay/profiles" "$overlay/metadata" "$pkg/files"
  echo projectkey >"$overlay/profiles/repo_name"
  printf 'masters = gentoo\nthin-manifests = true\n' >"$overlay/metadata/layout.conf"
  tar -C "$src" --exclude=.git -cf "$pkg/files/source.tar" .
  # Not in the Gentoo tree, so the overlay ships it and the emerge below accepts it.
  mkdir -p "$overlay/licenses" && cp "$src/LICENSE" "$overlay/licenses/MITNC-1.0"
  cat >"$pkg/fcitx5-projectkey-$gentoo_version.ebuild" <<'EBUILD'
EAPI=8
inherit cmake xdg

DESCRIPTION="Project Key Zhuyin input method for Fcitx 5"
HOMEPAGE="https://github.com/KoukeNeko/Project-Key"
LICENSE="MITNC-1.0 CC-BY-SA-4.0 LGPL-2.1+ Unicode-3.0 Apache-2.0"
SLOT="0"
KEYWORDS="amd64 arm64"

RDEPEND="app-i18n/fcitx:5[server,wayland]
  x11-libs/libxcb x11-libs/cairo[X] x11-libs/pango dev-libs/wayland
  dev-qt/qtbase:6[dbus,gui,network,widgets] app-crypt/libsecret
  dev-libs/openssl x11-libs/libnotify >=gui-libs/libadwaita-1.5
  net-libs/libsoup:3.0 dev-libs/json-glib"
DEPEND="${RDEPEND}"
BDEPEND="virtual/pkgconfig dev-util/wayland-scanner dev-lang/python"

CMAKE_USE_DIR="${S}/platforms/linux"
src_unpack() {
  mkdir -p "${S}" || die
  tar -C "${S}" -xf "${FILESDIR}/source.tar" || die
}

src_configure() {
  # McBopomofo is EXCLUDE_FROM_ALL and its shared libraries are never installed.
  local mycmakeargs=(
    -DBUILD_SHARED_LIBS=OFF -DPROJECTKEY_QT=6 -DREQUIRE_MODELS=ON
    -DMCBOPOMOFO="${S}/vendor/mcbopomofo"
    -DPROJECTKEY_LLAMA="${S}/vendor/llama.cpp"
  )
  cmake_src_configure
}

src_install() {
  cmake_src_install
  rm -f "${ED}/usr/share/icons/hicolor/icon-theme.cache" || die
}
EBUILD
  chmod -R a+rX "$overlay"
  step "透過 Portage 建置並安裝 Project Key"
  as_root 'PORTDIR_OVERLAY="$1" ACCEPT_LICENSE=MITNC-1.0 emerge --ask=n --usepkg-exclude=app-i18n/fcitx5-projectkey "$2"' "$overlay" "=app-i18n/fcitx5-projectkey-$gentoo_version"
}

build_arch() {
  step "安裝建置所需的套件"
  as_root '
    pacman -S --noconfirm --needed base-devel git cmake ninja python curl fcitx5 libxcb cairo \
      pango wayland qt6-base libsecret openssl libnotify libadwaita libsoup3 json-glib'
  fetch_source
  step "建置套件（下載詞庫與模型，需要數分鐘）"
  # Built without -s and -i, which would run sudo themselves: the dependencies are in place, and
  # the package is installed through as_root.
  (cd "$src/platforms/linux/arch" && makepkg --noconfirm -f) >"$work/build.log" 2>&1 || build_failed
  step "安裝套件"
  as_root 'pacman -U --noconfirm "$@"' "$src"/platforms/linux/arch/*.pkg.tar.zst
}

# The repositories have x86_64 packages for these releases; Ubuntu's derivatives (Pop!_OS, Mint)
# name the Ubuntu release they are built on in UBUNTU_CODENAME.
suite=${UBUNTU_CODENAME:-${VERSION_CODENAME:-}}
repository=false
[ "$arch" = x86_64 ] && [ -z "${PROJECTKEY_SOURCE:-}" ] && repository=true
unsigned() { note "最新發行版本的資料套件缺少簽章，改自原始碼建置。"; }
# Plain if/else throughout: in `a && f || g`, set -e does not apply inside f.
if command -v emerge >/dev/null; then
  build_gentoo
elif command -v apt-get >/dev/null; then
  if [ "$repository" = true ] && { [ "$suite" = trixie ] || [ "$suite" = noble ] || [ "$suite" = jammy ]; }; then
    if signed_data_package deb; then
      install_from_apt_repository
    else
      unsigned
      build_deb
    fi
  else
    build_deb
  fi
# Before dnf: openSUSE can have dnf too, but its packages go by openSUSE's names, not build_rpm's Fedora ones.
elif command -v zypper >/dev/null; then
  build_rpm zypper
elif command -v dnf >/dev/null; then
  if [ "$repository" = true ] && [ "${ID:-}" = fedora ] && [ "${VERSION_ID:-}" = 43 ]; then
    if signed_data_package rpm; then
      install_from_dnf_repository
    else
      unsigned
      build_rpm dnf
    fi
  else
    build_rpm dnf
  fi
elif command -v pacman >/dev/null; then
  build_arch
else
  die "不支援這個發行版（需要 apt、dnf、zypper、pacman 或 emerge）。可依 https://github.com/$REPO/tree/main/platforms/linux 自行建置。"
fi

# ---- 2. The user's setup ----

data=${XDG_DATA_HOME:-$HOME/.local/share}
config=${XDG_CONFIG_HOME:-$HOME/.config}
desktop=${XDG_CURRENT_DESKTOP:-$(systemctl --user show-environment 2>/dev/null | sed -n 's/^XDG_CURRENT_DESKTOP=//p')}
graphical=false
[ -n "${WAYLAND_DISPLAY:-}${DISPLAY:-}" ] && graphical=true

# Homebrew's projectkey-link puts links in the user's data folder, which Fcitx5 and GNOME read
# before /usr: they would keep loading that copy instead of this one.
for file in fcitx5/addon/projectkey.conf fcitx5/inputmethod/projectkey.conf fcitx5/themes/projectkey \
            gnome-shell/extensions/$UUID applications/projectkey-settings.desktop \
            icons/hicolor/scalable/apps/fcitx-projectkey.svg icons/hicolor/scalable/apps/fcitx-projectkey-symbolic.svg; do
  if [ -L "$data/$file" ]; then
    rm -f "$data/$file"
    linked=true
  fi
done
if [ "${linked:-false}" = true ]; then
  note "已移除 Homebrew 版建立於 $data 的連結；可執行 brew uninstall fcitx5-projectkey 移除 Homebrew 版。"
fi

step "將 Fcitx5 設為輸入法框架"
if command -v im-config >/dev/null; then
  # Debian and Ubuntu: ~/.xinputrc, read as the next session starts. im-config 1.x writes it with
  # -w; older ones (Ubuntu 24.04) with -n, which refuses to run without a display (over SSH)
  # although it does not use one.
  if im-config -h 2>&1 | grep -q -- '-w '; then
    im-config -w fcitx5 || note "im-config 沒有完成；可於登入後執行 im-config -w fcitx5。"
  else
    DISPLAY=${DISPLAY:-:0} im-config -n fcitx5 || note "im-config 沒有完成；可於登入後執行 im-config -n fcitx5。"
  fi
elif command -v imsettings-switch >/dev/null; then
  imsettings-switch -q fcitx5 || true  # Fedora
elif [ "$suse" = true ]; then
  # openSUSE: Fcitx5's autostart entry starts it only for INPUT_METHOD=fcitx5, which ~/.i18n sets
  # (read by the login shell the session starts from). On GNOME the toolkits' variables too: apps
  # left to GNOME's IBus reach Fcitx5's IBus frontend, whose preedit crashes GNOME Shell on Leap 16.0
  # (fcitx5 5.1.13, libibus 1.5.33).
  i18n=$HOME/.i18n
  {
    if [ -f "$i18n" ]; then grep -Ev '^(export +)?(INPUT_METHOD|GTK_IM_MODULE|QT_IM_MODULE|XMODIFIERS)=' "$i18n" || true; fi
    echo 'export INPUT_METHOD=fcitx5'
    case ":$desktop:" in
      *:GNOME:*) printf '%s\n' 'export GTK_IM_MODULE=fcitx' 'export QT_IM_MODULE=fcitx' 'export XMODIFIERS=@im=fcitx' ;;
    esac
  } >"$i18n.new"
  mv "$i18n.new" "$i18n"
  case ":$desktop:" in
    *:GNOME:*)
      # And GNOME Shell's own fields, which use IBus whatever the variables say: with the frontend off,
      # they have no input method instead of crashing the session.
      fcitx_config=$config/fcitx5/config
      # Fcitx5 drops an addon in DisabledAddons even when EnabledAddons lists it too.
      if ! awk '/^\[/ { section = $0 } section == "[Behavior/DisabledAddons]" && /^[0-9]+=ibusfrontend$/ { found = 1 }
                END { exit !found }' "$fcitx_config" 2>/dev/null; then
        mkdir -p "$config/fcitx5"
        touch "$fcitx_config"
        awk '
          /^\[/ { if (section == "[Behavior/DisabledAddons]") { print n + 0 "=ibusfrontend"; added = 1 } section = $0 }
          # The index after the largest: indices can skip (1=foo alone).
          section == "[Behavior/DisabledAddons]" && /^[0-9]+=/ { i = substr($0, 1, index($0, "=") - 1) + 0; if (i >= n) n = i + 1 }
          { print }
          END {
            if (section == "[Behavior/DisabledAddons]") print n + 0 "=ibusfrontend"
            else if (!added) printf "\n[Behavior/DisabledAddons]\n0=ibusfrontend\n"
          }
        ' "$fcitx_config" >"$fcitx_config.new"
        mv "$fcitx_config.new" "$fcitx_config"
      fi
      ;;
  esac
fi
kwin_starts_it=false
case ":$desktop:" in
  *:KDE:*)
    # Plasma on Wayland starts Fcitx5 itself once it is the virtual keyboard (input-method-v1); on X11
    # im-config or imsettings start it. An autostart entry made from an X11 session would start a
    # second one beside KWin's at the next Wayland login (Kubuntu 22.04).
    kwrite=$(command -v kwriteconfig6 || command -v kwriteconfig5 || true)
    if [ -n "$kwrite" ]; then
      if "$kwrite" --file kwinrc --group Wayland --key InputMethod /usr/share/applications/org.fcitx.Fcitx5.desktop &&
         { [ "${XDG_SESSION_TYPE:-}" = wayland ] || command -v im-config >/dev/null || command -v imsettings-switch >/dev/null; }; then
        kwin_starts_it=true
      fi
    fi
    ;;
esac
# Started at login: some distributions' Fcitx5 has no autostart entry of its own (Ubuntu 26.10's
# has none), and without one it starts only when an app first calls it over D-Bus. Not where
# KWin starts it: a second Fcitx5 would only compete with that one.
if [ "$kwin_starts_it" = false ] && ! ls /etc/xdg/autostart/*[Ff]citx* >/dev/null 2>&1 &&
   [ ! -e "$config/autostart/org.fcitx.Fcitx5.desktop" ]; then
  mkdir -p "$config/autostart"
  cp /usr/share/applications/org.fcitx.Fcitx5.desktop "$config/autostart/"
elif [ "$kwin_starts_it" = true ] && cmp -s /usr/share/applications/org.fcitx.Fcitx5.desktop "$config/autostart/org.fcitx.Fcitx5.desktop"; then
  rm -f "$config/autostart/org.fcitx.Fcitx5.desktop"  # the copy an earlier run made from an X11 session
fi

step "將 Project Key 加入 Fcitx5 的輸入法"
profile=$config/fcitx5/profile
was_running=false
already_added=false
pgrep -u "$(id -u)" -x fcitx5 >/dev/null && was_running=true
if [ -f "$profile" ] && grep -qx 'Name=projectkey' "$profile"; then
  already_added=true
  note "已加入。"
else
  # Fcitx5 writes the profile as it exits, so it is stopped before the profile changes.
  if [ "$was_running" = true ]; then
    fcitx5-remote -e 2>/dev/null || true
    for _ in 1 2 3 4 5 6 7 8 9 10; do pgrep -u "$(id -u)" -x fcitx5 >/dev/null || break; sleep 0.5; done
    pkill -u "$(id -u)" -x fcitx5 2>/dev/null || true
  fi
  mkdir -p "$config/fcitx5"
  if [ -f "$profile" ]; then
    # After the group's other input methods, and the one Ctrl+Space switches to.
    items=$(grep -c '^\[Groups/0/Items/[0-9]*\]$' "$profile" || true)
    awk -v items="$items" '
      /^\[/ { section = $0 }
      section == "[Groups/0]" && /^DefaultIM=/ { print "DefaultIM=projectkey"; next }
      { print }
      END { printf "\n[Groups/0/Items/%d]\nName=projectkey\nLayout=\n", items }
    ' "$profile" >"$profile.new"
    mv "$profile.new" "$profile"
  else
    # The keyboard layout GNOME has first, else US; Fcitx5 names it keyboard-<layout>[-<variant>].
    layout=$(gsettings get org.gnome.desktop.input-sources sources 2>/dev/null |
      sed -n "s/^[^(]*('xkb', '\\([^']*\\)').*/\\1/p" | tr + -)
    layout=${layout:-us}
    cat >"$profile" <<EOF
[Groups/0]
Name=Default
Default Layout=$layout
DefaultIM=projectkey

[Groups/0/Items/0]
Name=keyboard-$layout
Layout=

[Groups/0/Items/1]
Name=projectkey
Layout=

[GroupOrder]
0=Default
EOF
  fi
fi
# Started anew in the desktop, so it loads this version; outside one (over SSH), at the next login.
if [ "$graphical" = true ]; then
  # Through D-Bus, so Fcitx5 restarts where it runs: started from here, it joins this shell's
  # systemd scope and is stopped with the terminal or agent that ran this script. D-Bus starts one not running.
  gdbus call --session --dest org.fcitx.Fcitx5 --object-path /controller --method org.fcitx.Fcitx.Controller1.Restart >/dev/null 2>&1 ||
    fcitx5 -r -d >/dev/null 2>&1 || true
fi

relogin=false
gnome_shell=false
gsettings list-keys org.gnome.shell >/dev/null 2>&1 && gnome_shell=true
case ":$desktop:$gnome_shell" in
  *:GNOME:*true)
    step "開啟 GNOME Shell 擴充功能「Project Key」"
    # GNOME loads extensions as the session starts: one installed now is unknown to the running
    # Shell, so gnome-extensions cannot turn it on. In the setting the next login reads, it is on.
    enabled=$(gsettings get org.gnome.shell enabled-extensions 2>/dev/null || echo '@as []')
    case "$enabled" in
      *"'$UUID'"*) ;;
      *'[]'*) gsettings set org.gnome.shell enabled-extensions "['$UUID']" ;;
      *) gsettings set org.gnome.shell enabled-extensions "$(printf '%s' "$enabled" | sed "s/]\$/, '$UUID']/")" ;;
    esac
    if [ "$(gsettings get org.gnome.shell disable-user-extensions 2>/dev/null)" = true ]; then
      note "注意：GNOME 的擴充功能目前全部停用；在「擴充功能」App 開啟後才會使用 Project Key 的候選字窗。"
    fi
    relogin=true
    ;;
esac

# The summary: what is left to do, then where the rest is. Bordered on the left only, so the
# double-width Han characters cannot misalign a right edge.
version=$(dpkg-query -W -f '${Version}' fcitx5-projectkey 2>/dev/null || rpm -q --qf '%{VERSION}' fcitx5-projectkey 2>/dev/null ||
  pacman -Q fcitx5-projectkey 2>/dev/null | cut -d' ' -f2) || version=
version=${gentoo_version:-${version%%-*}}  # without the package revision
line() { printf '  %s│%s %s\n' "$dim" "$plain" "$*"; }
row() { printf '  %s│%s   %s%s%s  %s\n' "$dim" "$plain" "$dim" "$1" "$plain" "$2"; }
printf '\n  %s╭─%s %sProject Key%s%s 已安裝\n' "$dim" "$plain" "$bold" "${version:+ $version}" "$plain"
line
line "${bold}接下來${plain}"
n=1
if [ "$relogin" = true ]; then
  row "$n." "登出再登入，GNOME 才會載入擴充功能（每次更新後都需要）"
  n=$((n + 1))
fi
row "$n." "在輸入欄位按 Ctrl+Space 切換到 Project Key（ㄅ）"
line
row "設定" "應用程式選單的「Project Key 設定」，或執行 projectkey-settings"
row "更新" "curl -fsSL https://github.com/$REPO/releases/latest/download/install.sh | sh"
row "移除" "curl -fsSL https://raw.githubusercontent.com/$REPO/main/platforms/linux/uninstall.sh | sh"
printf '  %s╰─%s\n\n' "$dim" "$plain"
if [ "$graphical" = true ] && command -v projectkey-settings >/dev/null; then
  # Fresh install opens the 2-step welcome window; upgrades open the independent post-update summary once.
  if [ "$already_added" = true ]; then
    nohup projectkey-settings --whats-new-auto >/dev/null 2>&1 &
  else
    nohup projectkey-settings --welcome >/dev/null 2>&1 &
  fi
fi
}

main "$@"
