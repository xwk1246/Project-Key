#!/bin/sh
# Builds and installs Project Key on Ubuntu or Debian from this checkout, set up and ready to type with:
#   platforms/linux/install.sh
# 1. The program, as packages apt can remove again. Only apt's own repositories are used (a mirror
#    will do): McBopomofo and the models are in vendor/ (tools/vendor.sh).
# 2. What a package cannot do for the user: Fcitx5 as the input method and started at login,
#    Project Key in Fcitx5's input methods, and on GNOME the extension turned on.
# Run it as yourself, not with sudo: it asks for the password where it needs one, through sudo
# in a terminal and through pkexec's dialog without one. Running it again updates Project Key and
# repairs the setup.
set -eu

# In a function, which the shell reads whole before running: the script may change while it runs (git pull).
main() {

here=$(cd "$(dirname "$0")" && pwd)
UUID=project-key@koukeneko.github.io

if [ -t 1 ]; then bold=$(printf '\033[1m'); dim=$(printf '\033[2m'); plain=$(printf '\033[0m'); else bold= dim= plain=; fi
step() { printf '%s==> %s%s\n' "$bold" "$*" "$plain"; }
note() { printf '    %s\n' "$*"; }
die() { printf '錯誤：%s\n' "$*" >&2; died=true; exit 1; }

[ "$(id -u)" != 0 ] || die "請以一般使用者身分執行，毋須加上 sudo；需要管理員權限時將提示輸入密碼。"
[ "$(uname -s)" = Linux ] || die "這個指令只適用於 Linux。"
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
command -v apt-get >/dev/null || die "這個離線版只支援使用 apt 的發行版（Ubuntu、Debian）。"
[ -d "$here/../../vendor/models" ] || die "找不到 vendor/，請確認取得的是完整的離線版原始碼。"
work=$(mktemp -d "${TMPDIR:-/tmp}/projectkey.XXXXXX")
chmod 755 "$work"  # apt reads the built packages as its own user
# A command that fails stops the script (set -e) without a word of its own: say so, not end silently.
trap 'status=$?; rm -rf "$work"; [ "$status" = 0 ] || [ "${died:-}" = true ] || printf "錯誤：安裝沒有完成；原因見上方最後的訊息。\n" >&2' EXIT

step "安裝 Project Key（需要系統管理員密碼）"
# In a terminal, asks once for the password, before the long steps, rather than in the middle of them.
[ "$terminal" = false ] || sudo -v

# ---- 1. The program ----

# Another repository the system lists failing (one whose key is missing, issue #4) fails all of
# apt-get update; what is needed from the rest is then still there, and apt-get install says if not.
apt_update='apt-get update || echo "注意：apt-get update 回報錯誤（見上方），仍繼續安裝。" >&2'

# The build's own errors, which debhelper follows with pages of CMake's compiler checks.
build_failed() {
  # dh_install prints the failing cp command after cp's own diagnostic.
  grep -m5 -B5 -A8 -e '^cp:' -e 'CMake Error' -e 'error:' "$work/build.log" >&2 || tail -30 "$work/build.log" >&2
  die "建置失敗。"
}

build_deb() {
  step "安裝建置所需的套件"
  # On Plasma 5 (Kubuntu 22.04 and 24.04) the KDE settings window is built with Qt 5, KDE's look's (CMakeLists.txt).
  qt5=
  if ls /usr/lib/*/qt5/plugins/platformthemes/KDEPlasmaPlatformTheme.so >/dev/null 2>&1; then qt5=qtbase5-dev; fi
  as_root '
    '"$apt_update"'
    apt-get install -y --no-install-recommends xz-utils make build-essential dpkg-dev debhelper \
      fakeroot cmake ninja-build g++ python3 pkg-config libfcitx5core-dev libfcitx5config-dev libfcitx5utils-dev \
      fcitx5-modules-dev libxcb1-dev libxcb-xkb-dev libcairo2-dev libpango1.0-dev libwayland-dev qt6-base-dev \
      libadwaita-1-dev libsoup-3.0-dev libsecret-1-dev libssl-dev libjson-glib-dev '"$qt5"
  step "建置套件（需要數分鐘）"
  # Ubuntu builds with debug symbols and LTO can exceed 5 GiB during dh_install.
  # Respect an explicit TMPDIR and avoid noexec mounts (the build runs tests).
  build_tmp=${TMPDIR:-/var/tmp}
  if [ -z "${TMPDIR:-}" ] && [ "$(df -Pk /var/tmp | awk 'END {print $4+0}')" -lt 6291456 ] &&
     [ "$(df -Pk "$work" | awk 'END {print $4+0}')" -ge 6291456 ] &&
     printf '#!/bin/sh\nexit 0\n' > "$work/exec-test" && chmod +x "$work/exec-test" && "$work/exec-test" 2>/dev/null; then
    step "暫存空間不足，改用 $work 建置套件"
    build_tmp=$work
  fi
  rm -rf "$here/dist"  # packages of an earlier version
  TMPDIR="$build_tmp" sh "$here/package-deb.sh" >"$work/build.log" 2>&1 || build_failed
  step "安裝套件"
  cp "$here"/dist/*.deb "$work/"  # where apt's own user can read them, unlike a home folder
  as_root 'apt-get install -y --reinstall "$@"' "$work"/*.deb
}

build_deb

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
version=$(dpkg-query -W -f '${Version}' fcitx5-projectkey 2>/dev/null) || version=
version=${version%%-*}  # without the package revision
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
row "更新" "取得新的原始碼後，再執行一次 platforms/linux/install.sh"
row "移除" "platforms/linux/uninstall.sh"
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
