# Linux 桌面整合與進階安裝

Linux 版是 Fcitx5 的附加元件，可在 X11 與 Wayland 使用。

一般安裝只需要一行指令，以一般使用者執行，不加 `sudo`：

```sh
curl -fsSL https://github.com/KoukeNeko/Project-Key/releases/latest/download/install.sh | sh
```

程式架構見 [Linux（Fcitx5）](linux.md)。

## 視窗顯示與各桌面支援

候選視窗、中／英標記與提示由 Project Key 自行繪製，可用滑鼠點選。無法把視窗放到游標旁時，候選字改用 Fcitx5 的面板顯示。

| 桌面或合成器 | 顯示方式 | 模糊外觀 |
|---|---|---|
| X11 桌面 | X11 視窗 | KDE Plasma 啟用 KWin 模糊特效時可用 |
| KDE Plasma（Wayland） | KWin 輸入面板 | KWin 6.7 以上 |
| GNOME（Wayland） | GNOME Shell 擴充功能「Project Key」 | 可用 |
| niri | 輸入法 popup | niri 26.04 以上 |
| Hyprland | 輸入法 popup | 須開啟輸入法模糊 |
| sway、COSMIC 等其他 Wayland 合成器 | 輸入法 popup | 取決於合成器是否支援，否則不透明 |

GNOME 以外的 Wayland 桌面執行 X11 App 時，使用 X11 視窗顯示候選字。

需要讀取游標前文字的功能，例如英文轉中文與送出後重選，取決於 App 是否向 Fcitx5 提供周圍文字。App 沒有提供時，`Tab` 照常交給 App。

純 Wayland 的協定只有一個游標位置，因此輸入注音時，候選視窗會跟著未完成的注音移動。開啟「獨立輸入視窗」可避免移動。

來源：[platforms/linux/Sources/Panel.cpp:258-270]() [platforms/linux/Sources/X11Screen.cpp:261-269]() [platforms/linux/Sources/WaylandScreen.cpp:93-95]() [platforms/linux/Sources/WaylandScreen.cpp:108-145]() [platforms/linux/Sources/GnomeScreen.cpp:86-113]() [platforms/linux/Sources/ProjectKey.cpp:764-777]() [platforms/linux/README.md:44-46]()

### 外觀、深淺色與模糊

「外觀與顯示 → 外觀」有自動、淺色、深色與模糊。自動與模糊依桌面的深淺色設定顯示。深淺色與「跟隨系統」主題色取自 XDG Desktop Portal。沒有 portal 提供深淺色時，改讀 GNOME 的 `color-scheme` 設定。

Hyprland 須在設定檔開啟下列兩項，模糊外觀才會生效：

```ini
decoration {
  blur {
    enabled = true
    input_methods = true
  }
}
```

合成器不支援模糊時，視窗以不透明底色顯示。

來源：[platforms/linux/Settings/Rows.h:1581-1582]() [platforms/linux/Sources/Panel.cpp:59-111]() [platforms/linux/Sources/Panel.cpp:375-416]() [platforms/linux/Sources/WaylandScreen.cpp:108-145]()

### GNOME 擴充功能

Mutter 不讓輸入法自行放置視窗，因此 GNOME 需要「Project Key」擴充功能。安裝指令會啟用它，但 GNOME 在登入時才載入擴充功能，所以首次安裝與每次更新後都要重新登入。

擴充功能支援 GNOME 42 至 51。沒有執行時，候選字會出現在 Fcitx5 的面板。可在「擴充功能」App 開啟，或執行下列指令後重新登入：

```sh
gnome-extensions enable project-key@koukeneko.github.io
```

從原始碼建置時，擴充功能的格式依系統的 GLib 版本決定：早於 2.78 時產生 GNOME 42 至 44 的版本。

來源：[platforms/linux/Sources/GnomeScreen.cpp:86-113]() [platforms/linux/gnome-shell/project-key@koukeneko.github.io/metadata.json]() [platforms/linux/CMakeLists.txt:177-199]() [platforms/linux/install.sh:492-511]()

### Fcitx5 主題與切換提示

安裝內容包含 Fcitx5 主題「Project Key」，讓 Fcitx5 面板與其他輸入法使用相近的外觀。在 Fcitx5 設定的「附加元件 → 經典使用者介面 → 主題」選取。

切換到 Project Key 時，游標旁顯示中／英標記。從 Project Key 切換到其他輸入法時，標記顯示該輸入法的名稱。COSMIC 的系統匣使用單色圖示，因為它會把彩色圖示染成單一顏色。

來源：[platforms/linux/CMakeLists.txt:200-201]() [platforms/linux/theme/theme.conf:1-12]() [platforms/linux/Sources/ProjectKey.cpp:1624-1653]() [platforms/linux/Sources/ProjectKey.cpp:1433-1438]()

### 左 Shift 與 Caps Lock

Fcitx5 預設以左 Shift 切換輸入法。使用 Project Key 時，左右 Shift 都由 Project Key 處理，不會觸發 Fcitx5 的切換。關閉「單按 Shift 切換語言」後，單按 Shift 沒有作用，也不會交回 Fcitx5。切換到其他輸入法後，Fcitx5 恢復原本的行為。

開啟「Caps Lock 切換英文」時，鍵盤的 Caps Lock 燈只在 X11 工作階段反映中／英狀態。

來源：[platforms/linux/Sources/ProjectKey.cpp:1590-1616]() [platforms/linux/Sources/ProjectKey.cpp:430-435]()

## 設定視窗與診斷

從應用程式選單開啟「Project Key 設定」，或執行：

```sh
projectkey-settings
```

KDE 與 LXQt 開啟 Qt 版視窗，其他桌面開啟 GTK 版。未建置 GTK 版時使用 Qt 版。設定透過 Fcitx5 讀寫，Fcitx5 沒有回應時無法變更。設定檔位於 `~/.config/fcitx5/conf/projectkey.conf`，各項說明見[設定、隱私與本機資料](settings-and-privacy.md)。

加上 `--welcome` 可開啟歡迎視窗，將 Project Key 加入輸入法並試打：

```sh
projectkey-settings --welcome
```

候選字沒有正常顯示時，在 Fcitx5 的 Project Key 選單執行「檢查 Project Key 安裝」。它以通知回報下列問題：

- 詞庫或英文詞表沒有載入。
- 找不到設定程式。
- 無法連線到顯示環境，或 GNOME 擴充功能沒有執行。
- 缺少候選視窗使用的 Noto CJK 字型。Debian 與 Ubuntu 的套件為 `fonts-noto-cjk`。
- 目前的 App 使用 Fcitx5 面板，但 Fcitx5 主題不是 Project Key。

詞庫與學習紀錄以鑰匙圈中的金鑰加密，因此桌面必須提供 Secret Service，例如 GNOME Keyring。鑰匙圈無法使用時，會出現通知，新紀錄也可能無法儲存。

來源：[platforms/linux/projectkey-settings]() [platforms/linux/Settings/Rows.h:1-50]() [platforms/linux/Sources/ProjectKey.cpp:1478-1487]() [platforms/linux/Sources/ProjectKey.cpp:1819-1851]() [platforms/linux/Sources/Panel.cpp:318-334]() [platforms/linux/README.md:5-7]()

## 一行指令安裝的完整流程

再次執行安裝指令會更新程式並修復設定。`install.sh` 依序執行：

1. **安裝套件**。依發行版選擇來源，見下表。
2. **移除舊連結**。先前使用 Homebrew 版時，刪除 `projectkey-link` 在 `~/.local/share` 建立的連結。
3. **設定輸入法框架**。使用 `im-config`、`imsettings-switch` 或 openSUSE 的 `~/.i18n` 選擇 Fcitx5。KDE 另將 Fcitx5 設為 KWin 的虛擬鍵盤。
4. **設定自動啟動**。系統沒有 Fcitx5 的自動啟動項目，且不是由 KWin 啟動時，在 `~/.config/autostart` 建立一份。
5. **加入輸入法**。將 Project Key 寫入 `~/.config/fcitx5/profile` 並設為預設，再重新啟動 Fcitx5。
6. **啟用 GNOME 擴充功能**。僅在 GNOME 執行。
7. **開啟視窗**。首次安裝開啟歡迎視窗，更新時開啟更新摘要。

| 系統 | 套件來源 |
|---|---|
| Debian 13、Ubuntu 24.04 與 22.04（x86_64），含 Pop!_OS、Linux Mint 等以這些 Ubuntu 為基礎的系統 | apt 套件庫 |
| Fedora 43（x86_64） | dnf 套件庫 |
| 其他使用 apt、dnf 或 zypper 的系統與架構 | 從最新發行版的原始碼建置套件 |
| Arch Linux 及其衍生版 | 以 `makepkg` 從原始碼建置 |
| Gentoo | 透過 Portage 從原始碼建置 |

openSUSE 的 GNOME 另會寫入 `GTK_IM_MODULE` 等變數，並停用 Fcitx5 的 `ibusfrontend`，以避免 Leap 16.0 的 GNOME Shell 當掉。因此 GNOME Shell 自己的輸入欄無法使用輸入法。

要從本機的原始碼安裝，設定 `PROJECTKEY_SOURCE`：

```sh
PROJECTKEY_SOURCE=/path/to/Project-Key sh /path/to/Project-Key/platforms/linux/install.sh
```

來源：[platforms/linux/install.sh:1-65]() [platforms/linux/install.sh:134-155]() [platforms/linux/install.sh:295-333]() [platforms/linux/install.sh:343-511]() [platforms/linux/install.sh:533-541]()

## 手動安裝套件

套件分成程式 `fcitx5-projectkey` 與資料 `fcitx5-projectkey-data`。資料套件包含詞庫與模型，約 150 MB，因此只附在 GitHub 發行版，不在套件庫中。

| 檔案 | 驗證方式 |
|---|---|
| apt 與 dnf 套件庫 | 索引以專案的 GPG 金鑰簽章，套件管理員自動驗證 |
| 資料套件 `.deb` 與 Fedora 的 `.rpm` | 發行版附有同名的 `.asc` 簽章，使用同一把金鑰，須自行驗證 |

下列指令會在簽章不符時停止，不安裝套件。金鑰匯入暫時的資料夾，不影響使用者的 GPG 鑰匙圈。請在空的資料夾執行，避免指令選到舊的下載檔。

來源：[platforms/linux/publish-repos.sh:1-42]() [.github/workflows/release.yml:306-318]() [platforms/linux/install.sh:86-132]()

### Debian 與 Ubuntu（x86_64）

第二行的 `suite` 依系統設定：Debian 13 為 `trixie`，Ubuntu 24.04 為 `noble`，Ubuntu 22.04 為 `jammy`。

```sh
sudo apt install curl gpg
suite=trixie
sudo mkdir -p /etc/apt/keyrings
curl -fsSL https://koukeneko.github.io/Project-Key/apt/key.asc | sudo tee /etc/apt/keyrings/projectkey.asc >/dev/null
echo "deb [signed-by=/etc/apt/keyrings/projectkey.asc] https://koukeneko.github.io/Project-Key/apt $suite main" | sudo tee /etc/apt/sources.list.d/projectkey.list
sudo apt update

url=$(curl -fsSL https://api.github.com/repos/KoukeNeko/Project-Key/releases/latest | grep -o 'https://[^"]*projectkey-data[^"]*\.deb"' | tr -d '"')
curl -fsSLO "$url" -O "$url.asc"
(export GNUPGHOME=$(mktemp -d) && gpg --import /etc/apt/keyrings/projectkey.asc &&
  gpg --verify fcitx5-projectkey-data_*.deb.asc fcitx5-projectkey-data_*.deb) &&
  sudo apt install ./fcitx5-projectkey-data_*.deb fcitx5-projectkey
```

來源：[platforms/linux/install.sh:93-120]() [platforms/linux/publish-repos.sh:16-35]()

### Fedora 43（x86_64）

`repo_gpgcheck=1` 驗證套件庫索引的簽章。個別的程式套件沒有另外簽章，所以 `gpgcheck` 為 0。

```sh
sudo tee /etc/yum.repos.d/projectkey.repo <<'REPO'
[projectkey]
name=Project Key
baseurl=https://koukeneko.github.io/Project-Key/rpm
enabled=1
gpgcheck=0
repo_gpgcheck=1
gpgkey=https://koukeneko.github.io/Project-Key/rpm/key.asc
REPO

url=$(curl -fsSL https://api.github.com/repos/KoukeNeko/Project-Key/releases/latest | grep -o 'https://[^"]*projectkey-data[^"]*\.rpm"' | tr -d '"')
curl -fsSLO "$url" -O "$url.asc"
(export GNUPGHOME=$(mktemp -d) && curl -fsSL https://koukeneko.github.io/Project-Key/rpm/key.asc | gpg --import &&
  gpg --verify fcitx5-projectkey-data-*.rpm.asc fcitx5-projectkey-data-*.rpm) &&
  sudo dnf install ./fcitx5-projectkey-data-*.rpm fcitx5-projectkey
```

來源：[platforms/linux/install.sh:93-103]() [platforms/linux/install.sh:122-132]() [platforms/linux/publish-repos.sh:37-42]()

### 其他發行版

Arch Linux 可從[最新發行版](https://github.com/KoukeNeko/Project-Key/releases/latest)下載 `.pkg.tar.zst`，以 `sudo pacman -U` 安裝。openSUSE Leap 16.0 須同時下載 `opensuse` 與 `fcitx5-projectkey-data` 的 `.rpm`，以 `sudo zypper install --allow-unsigned-rpm --recommends` 安裝。openSUSE 的環境設定與 Gentoo 的 USE 旗標見[安裝說明](https://github.com/KoukeNeko/Project-Key/blob/main/docs/installation.md#linuxfcitx5)。

來源：[docs/installation.md:32-53]()

### 安裝套件後的設定

手動安裝套件不會設定輸入法框架。安裝後：

1. 將 Fcitx5 設為輸入法框架。Debian 與 Ubuntu 執行 `im-config -n fcitx5`（im-config 1.x 為 `-w`），KDE 的 Wayland 工作階段在「系統設定」將虛擬鍵盤設為 Fcitx 5。
2. 登出再登入，讓 Fcitx5 載入附加元件。
3. 執行 `projectkey-settings --welcome` 加入 Project Key。
4. GNOME 啟用擴充功能，再重新登入一次。

也可改為執行一行安裝指令，由它完成這些設定。

來源：[platforms/linux/install.sh:357-432]() [platforms/linux/install.sh:492-511]() [platforms/linux/README.md:40-42]()

## Homebrew（Linux）

Homebrew 版從原始碼建置，使用系統的編譯器、Fcitx5 與 Qt，因此須先安裝系統的開發套件。Debian 與 Ubuntu 的套件清單由 `brew info koukeneko/tap/fcitx5-projectkey` 顯示。

```sh
brew install koukeneko/tap/fcitx5-projectkey
projectkey-link
fcitx5 -r -d
projectkey-settings --welcome
```

`projectkey-link` 將 Fcitx5 與 GNOME 讀取的檔案連結到 `~/.local/share`。GNOME 還須重新登入並啟用擴充功能。

這些連結優先於 `/usr` 中的套件。從 Homebrew 改用套件時，請執行一行安裝指令，它會先移除連結，再以 `brew uninstall fcitx5-projectkey` 移除 Homebrew 版。

來源：[.github/workflows/release.yml:514-565]() [platforms/linux/install.sh:343-355]()

## 更新與移除

「更新」頁按「更新到」時，依安裝方式執行：

| 安裝方式 | 更新動作 |
|---|---|
| 套件或原始碼 | 下載發行版的 `install.sh`，核對 SHA-256 後執行。需要權限時以 `pkexec` 詢問密碼 |
| Homebrew | `brew upgrade fcitx5-projectkey`，再執行 `projectkey-link` |

輸出記錄在 `~/.cache/projectkey-update.log`。使用套件庫的系統也可透過 `apt upgrade` 或 `dnf upgrade` 更新程式。程式套件要求特定版本的資料套件，而資料套件不在套件庫中，因此新版更換詞庫或模型時，套件管理員無法單獨更新，須改執行安裝指令。

移除以安裝指令或套件管理員安裝的版本：

```sh
curl -fsSL https://raw.githubusercontent.com/KoukeNeko/Project-Key/main/platforms/linux/uninstall.sh | sh
```

它移除套件、套件庫設定與 GNOME 擴充功能的啟用項目，保留 Fcitx5、個人資料與設定。要刪除剩餘檔案，見[解除安裝後移除本機資料](settings-and-privacy.md#解除安裝後移除本機資料)。

要改回 IBus，執行 `im-config -n ibus`（im-config 1.x 為 `-w`），並刪除 `~/.config/autostart/org.fcitx.Fcitx5.desktop`（若有）。

來源：[platforms/linux/Settings/Rows.h:379-410]() [platforms/linux/Settings/Rows.h:605-616]() [platforms/linux/Settings/GtkUpdates.cpp:390-416]() [platforms/linux/debian/control:10-23]() [platforms/linux/rpm/fcitx5-projectkey.spec:16]() [platforms/linux/uninstall.sh:1-99]()

## 從原始碼建置與語音輸入支援

所需套件與步驟見[從原始碼建置](build.md)。發行版已包含語音輸入。自行建置時須指定 llama.cpp 的位置，否則設定中不會出現「語音輸入」頁：

```sh
tools/fetch-llama.sh /path/to/llama.cpp
PROJECTKEY_LLAMA=/path/to/llama.cpp platforms/linux/build.sh
sudo cmake --install platforms/linux/build
```

移除以這個方式安裝的檔案：

```sh
sudo xargs rm < platforms/linux/build/install_manifest.txt
```

來源：[tools/fetch-llama.sh:1-15]() [platforms/linux/build.sh:1-38]() [platforms/linux/CMakeLists.txt:78-83]() [platforms/linux/README.md:27-42]()
