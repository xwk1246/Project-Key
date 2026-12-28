# 安裝、更新與建置

[返回 Project Key 首頁](../README.md)

## 安裝

### macOS 13 以上（Apple 晶片）

可下載[最新發行版](https://github.com/KoukeNeko/Project-Key/releases/latest)的 `.pkg`，或使用 Homebrew 安裝。

```sh
brew install --cask koukeneko/tap/project-key
```

### Windows 10 1809 以上（x64 或 ARM64）

執行[最新發行版](https://github.com/KoukeNeko/Project-Key/releases/latest)的 `ProjectKey-<版本>-windows-x64-setup.exe`（ARM64 電腦用 `arm64` 版），或以 Scoop 安裝：

```sh
scoop bucket add koukeneko https://github.com/KoukeNeko/scoop-bucket
scoop install koukeneko/project-key
```

安裝時需要管理員權限。完成後按 `Win`＋`空白鍵` 切換到 Project Key。

#### Windows 安全性警告

Windows 安裝檔目前沒有數位簽章，下載或執行時可能出現警告。請只從本專案的[發行頁](https://github.com/KoukeNeko/Project-Key/releases/latest)下載，並先核對檔案：

```powershell
Get-FileHash "$HOME\Downloads\ProjectKey-*-setup*.exe" | Format-List Path, Hash
```

找到你準備執行的檔案，將它的 `Hash` 與發行頁「Files · 檔案」表格的 SHA-256 比對，英文大小寫不影響結果。資料夾裡有多個安裝檔時會全部列出，請確認核對與執行的是同一個。兩者不同時，請勿執行，刪除檔案並重新下載。

- **SmartScreen（Windows 已保護您的電腦）**　核對無誤後，按「其他資訊」，再按「仍要執行」。按鈕文字可能因 Windows 版本略有不同；公司或學校管理的電腦可能不提供這個選項。
- **智慧型應用程式控制（Smart App Control，Windows 11）**　此功能可能直接封鎖未簽章的程式，而且[無法為單一程式設定例外](https://support.microsoft.com/zh-tw/windows/smart-app-control-faq-285ea03d-fa88-4d56-882e-6698afdb7003)。改用 Scoop 安裝也可能遭到封鎖。不建議為了安裝 Project Key 關閉這項保護。

### Linux（Fcitx5）

```sh
curl -fsSL https://github.com/KoukeNeko/Project-Key/releases/latest/download/install.sh | sh
```

以一般使用者執行，不加 `sudo`；需要管理員權限時，以 `sudo`（終端機）或 `pkexec`（無終端機）要求密碼。GNOME 須重新登入後生效。

| 發行版 | 安裝方式 | 已測試的桌面 |
|---|---|---|
| Ubuntu 24.04、Kubuntu 24.04 | 套件庫 | GNOME、KDE Plasma（X11 與 Wayland） |
| Ubuntu 22.04、Kubuntu 22.04 | 套件庫* | GNOME 42、KDE Plasma 5.24（X11 與 Wayland） |
| Debian 13 | 套件庫 | GNOME（Wayland） |
| Pop!_OS 24.04 | 套件庫 | COSMIC |
| Fedora 43 | 套件庫 | — |
| openSUSE Leap 16.0 | 自原始碼建置（數分鐘） | GNOME（Wayland） |
| Gentoo（amd64、arm64） | Portage 自原始碼建置 | — |
| Arch 及其衍生版、其他 Debian／Ubuntu／Fedora 版本 | 自原始碼建置（數分鐘） | — |

\* 0.12.2 起；更早的版本須自原始碼建置。sway、Hyprland、niri 等其他 Wayland 合成器與 X11 視窗管理員亦可使用，尚未逐一測試。

Arch Linux 亦可下載[最新發行版](https://github.com/KoukeNeko/Project-Key/releases/latest)的 `.pkg.tar.zst`，openSUSE Leap 16.0 亦可下載其中的 `opensuse` `.rpm` 與 `fcitx5-projectkey-data` `.rpm`，以 `sudo zypper install --allow-unsigned-rpm --recommends` 一併安裝；此方式不設定輸入法框架，須另於 `~/.i18n` 加入 `export INPUT_METHOD=fcitx5`，GNOME 另加 `export GTK_IM_MODULE=fcitx`、`export QT_IM_MODULE=fcitx`、`export XMODIFIERS=@im=fcitx`，並在 `~/.config/fcitx5/config` 加入 `[Behavior/DisabledAddons]` 與 `0=ibusfrontend`（Leap 16.0 的 GNOME Shell 經 IBus 收到組字即當掉），再重新登入。手動設定 apt、dnf 或 Homebrew 請參閱 [Linux 進階安裝](https://koukeneko.github.io/Project-Key/wiki/linux-desktop-guide.html)。

#### Gentoo（Portage）

已在 Docker 的 Gentoo amd64 桌面版 Stage 3（systemd）使用 Portage 3.0.83 和 Fcitx 5.1.21 驗證安裝、載入模組與移除。尚未測試 arm64 或圖形桌面輸入。

請以一般使用者執行安裝腳本。Fcitx 5 需要 `app-i18n/fcitx:5[server,wayland]`，即使使用 X11 也需要 Wayland 模組。若 emerge 提示 USE 旗標衝突，請依提示調整 `/etc/portage/package.use` 後重試。腳本不會修改 Portage 設定。

腳本先下載模型與相依原始碼，再建立臨時 overlay，交由 emerge 編譯並安裝 `app-i18n/fcitx5-projectkey`。安裝結束後會刪除 overlay，更新或重建時請重新執行安裝腳本。可用下方移除指令，或直接執行 `sudo emerge --unmerge app-i18n/fcitx5-projectkey` 移除套件。

### iOS（開發中）

iOS 版尚無可用版本。[原始碼建置說明](../platforms/ios/README.md)僅供開發測試。

### 桌面版初次設定

安裝後開啟歡迎視窗，按「加入」即可加入系統輸入法（Linux 安裝指令與 Windows 安裝程式已自動加入）。

## 更新與移除

| | 更新 | 移除 |
|---|---|---|
| macOS | `brew upgrade --cask project-key` | `brew uninstall --cask project-key` |
| Windows | 執行新版安裝程式，或 `scoop update project-key` | 「設定 > 應用程式」移除 Project Key，或 `scoop uninstall project-key` |
| Linux | 再執行一次安裝指令（或 `apt`／`dnf upgrade`） | `curl -fsSL https://raw.githubusercontent.com/KoukeNeko/Project-Key/main/platforms/linux/uninstall.sh \| sh` |

有新版本時輸入法選單會提示更新。macOS 選字模型隨程式更新，語音模型可獨立下載。其他平台的選字模型可於設定的「關於 > 選字模型」直接更新。自訂詞、排除詞、選字紀錄與設定於更新與移除後皆保留。

## 相容性與從原始碼建置

| 平台 | 系統需求 | 建置指令 | 需要工具 |
|---|---|---|---|
| **macOS** | macOS 13+（Apple 晶片） | `platforms/macos/build.sh`，再 `platforms/macos/install.sh` | Xcode / Command Line Tools、CMake |
| **Windows** | Windows 10 1809 以上（x64 / ARM64） | `platforms\windows\build.ps1`，再 `platforms\windows\install.ps1` | Visual Studio 2026、.NET 10 SDK、uv |
| **Linux** | Fcitx5（見上方表格） | `platforms/linux/build.sh`，再 `sudo cmake --install platforms/linux/build` | CMake、Ninja、Fcitx5／Qt／GTK 開發檔 |
| **iOS（開發中）** | iOS 17+（大千與拼音） | `platforms/ios/build.sh` | Xcode、XcodeGen |

建置腳本會下載 [MCBOPOMOFO_COMMIT](../MCBOPOMOFO_COMMIT) 指定的 McBopomofo、產生詞庫並執行引擎測試。下載發行版同款模型可執行 `tools/bigram-trainer/fetch-models.sh`。

## 專案結構與 Wiki

```text
core/engine/        組字、選字與按鍵邏輯（C++20，各平台共用）；測試在 Tests/
platforms/macos/    InputMethodKit 輸入法與設定 App
platforms/windows/  TSF 文字服務（ProjectKey.dll）與引擎伺服器（ProjectKeyServer.exe）
platforms/linux/    Fcitx5 附加元件、候選視窗、Qt/GTK 設定視窗與 GNOME Shell 擴充功能
platforms/ios/      iOS 鍵盤擴充
tools/              上下文模型訓練、選字評測與圖示產生
tests/corpus/       評測語料
distribution/       發行說明
```

更多技術細節請見 **[Project Key Wiki](https://koukeneko.github.io/Project-Key/wiki/)**：
- [輸入方式與組字規則](https://koukeneko.github.io/Project-Key/wiki/input-methods.html)
- [完整按鍵表](https://koukeneko.github.io/Project-Key/wiki/keybindings.html)
- [設定、隱私與本機資料](https://koukeneko.github.io/Project-Key/wiki/settings-and-privacy.html)
- [架構與上下文模型](https://koukeneko.github.io/Project-Key/wiki/engine.html)
- [Linux 桌面整合與進階安裝](https://koukeneko.github.io/Project-Key/wiki/linux-desktop-guide.html)
- [macOS 與 Windows 平台細節](https://koukeneko.github.io/Project-Key/wiki/platforms.html)
