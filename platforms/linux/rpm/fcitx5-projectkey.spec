Name:           fcitx5-projectkey
Version:        %{pk_version}
Release:        1%{?dist}
Summary:        Zhuyin input method for Fcitx5
License:        LicenseRef-MITNC-1.0 AND Unicode-3.0 AND Apache-2.0 AND LicenseRef-SCOWL
URL:            https://github.com/KoukeNeko/Project-Key
# Made by package-rpm.sh, which also puts McBopomofo, llama.cpp and the models in it.
Source0:        pk.tar.gz

# Fedora and openSUSE: where their package names differ (ninja-build and ninja, qt6-qtbase-devel and
# qt6-base-devel, libsoup3-devel and libsoup-devel), what both packages provide.
BuildRequires:  cmake, /usr/bin/ninja, gcc-c++, python3, git, curl, pkgconf-pkg-config
BuildRequires:  fcitx5-devel, libxcb-devel, cairo-devel, pango-devel, wayland-devel
BuildRequires:  cmake(Qt6Widgets), cmake(Qt6DBus), cmake(Qt6Network)
BuildRequires:  pkgconfig(libsecret-1), pkgconfig(libcrypto), libadwaita-devel, pkgconfig(libsoup-3.0), json-glib-devel
Requires:       fcitx5, fcitx5-projectkey-data = %{data_version}-3
Recommends:     google-noto-sans-cjk-fonts, /usr/bin/notify-send
%if 0%{?suse_version}
# openSUSE's fcitx5 brings none of its toolkits' modules, which apps on GNOME need (install.sh).
Recommends:     fcitx5-gtk3, fcitx5-gtk4, fcitx5-qt6
%endif

%global debug_package %{nil}

%description
Project Key, a Zhuyin (Bopomofo) input method with sentence prediction,
for Fcitx5 on GNOME, KDE and other desktops.

# The dictionary and models change far less often than the program: a package of their own,
# versioned by the models' date and the McBopomofo commit (package-rpm.sh).
%package data
Summary:        Dictionary and context models for Project Key
Version:        %{data_version}
# 3: the release that gave OpenCC's table to the program package, as 2 did the emoji; rpm has no
# Replaces, so a data package that still holds them is updated in the same transaction.
Release:        3
License:        CC-BY-SA-4.0 AND LGPL-2.1-or-later
BuildArch:      noarch

%description data
The McBopomofo dictionary and the trained sentence models.

%prep
%setup -q -n pk

%build
cmake -S platforms/linux -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr \
  -DMCBOPOMOFO=$PWD/platforms/linux/build/mcbopomofo -DREQUIRE_MODELS=ON \
  -DPROJECTKEY_LLAMA=$PWD/platforms/linux/build/llama.cpp
cmake --build build

%check
for t in ComposerTest ControllerTest; do build/$t platforms/linux/build/mcbopomofo/Source/Data/data.txt; done

%install
DESTDIR=%{buildroot} cmake --install build
rm -f %{buildroot}/usr/share/icons/hicolor/icon-theme.cache

%files
/usr/bin/projectkey-settings*
%{_libdir}/fcitx5/projectkey.so
%{_libdir}/fcitx5/projectkey-speech
/usr/share/applications/projectkey-settings.desktop
/usr/share/fcitx5/addon/projectkey.conf
/usr/share/fcitx5/inputmethod/projectkey.conf
/usr/share/fcitx5/themes/projectkey
/usr/share/gnome-shell/extensions/project-key@koukeneko.github.io
/usr/share/icons/hicolor/scalable/apps/fcitx-projectkey*.svg
/usr/share/fcitx5/projectkey/contributors
/usr/share/fcitx5/projectkey/mixed-words
/usr/share/fcitx5/projectkey/emoji.txt
/usr/share/fcitx5/projectkey/EMOJI-NOTICE.txt
/usr/share/fcitx5/projectkey/TSCharacters.txt
/usr/share/fcitx5/projectkey/OPENCC-LICENSE.txt
/usr/share/fcitx5/projectkey/english-words.txt
/usr/share/fcitx5/projectkey/SCOWL-LICENSE.txt
/usr/share/fcitx5/projectkey/licenses.json
/usr/share/fcitx5/projectkey/THIRD_PARTY_NOTICES.md

%files data
/usr/share/fcitx5/projectkey
# The emoji, OpenCC's table and the English words change with the program, not with the models and
# McBopomofo that version this package.
%exclude /usr/share/fcitx5/projectkey/contributors
%exclude /usr/share/fcitx5/projectkey/mixed-words
%exclude /usr/share/fcitx5/projectkey/emoji.txt
%exclude /usr/share/fcitx5/projectkey/EMOJI-NOTICE.txt
%exclude /usr/share/fcitx5/projectkey/TSCharacters.txt
%exclude /usr/share/fcitx5/projectkey/OPENCC-LICENSE.txt
%exclude /usr/share/fcitx5/projectkey/english-words.txt
%exclude /usr/share/fcitx5/projectkey/SCOWL-LICENSE.txt
%exclude /usr/share/fcitx5/projectkey/licenses.json
%exclude /usr/share/fcitx5/projectkey/THIRD_PARTY_NOTICES.md
