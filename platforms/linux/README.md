# Linux 輸入法

以 Fcitx5 實作的注音與拼音輸入法，與其他平台共用 `../../core/engine`。已測試環境涵蓋 Ubuntu 24.04／22.04（GNOME 與 KDE Plasma，X11 與 Wayland）、Debian 13（GNOME Wayland）、openSUSE Leap 16.0（GNOME Wayland）與 Pop!_OS 24.04（COSMIC）。

## 本機資料加密

自訂詞、排除詞、學習紀錄及打字統計使用 AES-256-GCM 加密。桌面環境須提供 Secret Service（例如 GNOME Keyring 或支援 Secret Service 的 KWallet）。請先解鎖鑰匙圈，並透過設定編輯詞庫。若無法取得金鑰，程式會保留原檔，新增的變更可能無法儲存。請勿直接編輯加密檔，或在未備份金鑰的情況下清除鑰匙圈。

## 安裝與移除

以一般使用者執行（毋須加 `sudo`；需要管理員權限時由 `sudo` 或 `pkexec` 要求密碼）：

```sh
curl -fsSL https://github.com/KoukeNeko/Project-Key/releases/latest/download/install.sh | sh
```

再次執行即更新並修復設定；自套件庫安裝者亦可隨系統更新（`apt upgrade`、`dnf upgrade`）。移除：

```sh
curl -fsSL https://raw.githubusercontent.com/KoukeNeko/Project-Key/main/platforms/linux/uninstall.sh | sh
```

Gentoo 請參閱 [Portage 安裝與 USE 設定](../../docs/installation.md#gentooportage)。

手動 apt／dnf 套件庫、Arch `PKGBUILD`、Homebrew（Linux）與 `install.sh` 完整步驟，見 [Wiki：Linux 桌面整合與進階安裝](https://koukeneko.github.io/Project-Key/wiki/linux-desktop-guide.html)。

## 從原始碼建置

須具備 CMake、Ninja、C++20 編譯器、Python 3，以及 Fcitx5、Cairo、Pango、Wayland（含 `wayland-scanner`）與 Qt（Plasma 6 用 Qt 6，Plasma 5 用 `qtbase5-dev`）開發檔；GNOME 版設定視窗另須 `libadwaita`（1.5+）、`libsoup 3` 與 `json-glib`。

Debian／Ubuntu 範例：

```sh
sudo apt install cmake ninja-build g++ python3 git libfcitx5core-dev libfcitx5config-dev libfcitx5utils-dev fcitx5-modules-dev libxcb1-dev libxcb-xkb-dev libcairo2-dev libpango1.0-dev libwayland-dev qt6-base-dev libadwaita-1-dev libsoup-3.0-dev libsecret-1-dev libssl-dev libjson-glib-dev fonts-noto-cjk
platforms/linux/build.sh                       # 編譯引擎與附加元件、產生詞庫
platforms/linux/test.sh                        # 執行 build.sh 後跑測試
sudo cmake --install platforms/linux/build     # 安裝到 /usr
```

- 納入語音輸入：`tools/fetch-llama.sh <資料夾>`，再執行 `PROJECTKEY_LLAMA=<資料夾> platforms/linux/build.sh`。
- 手動安裝後重新啟動 Fcitx5（`fcitx5 -r`），並執行 `projectkey-settings --welcome` 加入輸入法；GNOME 上須啟用「Project Key」擴充功能並重新登入。
- 移除 `cmake --install` 安裝的檔案：`sudo xargs rm < platforms/linux/build/install_manifest.txt`。

## 已知平台技術限制

- **Wayland 候選視窗跟隨注音移動**：Wayland 的 `text-input-v3`／`input-method-unstable-v2` 協定只提供單一組游標矩形（`set_cursor_rectangle`），應用程式的閃爍游標位置與 compositor 擺放候選視窗的錨點互相綁定，無法像 macOS（IMK）、Windows（TSF）或 Linux X11／GNOME 那樣分開指定。為避免肉眼看到的游標停在注音符號前面影響打字體驗，Linux 版將 `preedit` 游標維持在輸入中注音的**後方**（與一般注音輸入法一致）；X11 與 GNOME 會獨立凍結候選視窗於注音開頭不抖動，而純 Wayland 桌面下候選視窗會隨注音輸入左右移動（若介意可於設定啟用「獨立輸入視窗」）。

## 文件與詳細說明

- **X11／Wayland／GNOME／KDE／COSMIC 整合、模糊特效、Fcitx5 主題與手動安裝**：見 [Wiki：Linux 桌面整合與進階安裝](https://koukeneko.github.io/Project-Key/wiki/linux-desktop-guide.html)
- **完整按鍵表**：見 [Wiki：完整按鍵表](https://koukeneko.github.io/Project-Key/wiki/keybindings.html)
- **設定、自訂詞與本機資料**：見 [Wiki：設定、隱私與本機資料](https://koukeneko.github.io/Project-Key/wiki/settings-and-privacy.html)
- **架構與上下文模型**：見 [Wiki：架構與上下文模型](https://koukeneko.github.io/Project-Key/wiki/engine.html)

### 前綴重排實驗（預設關閉）

在啟動 Fcitx5 的環境設定 `PK_REFINE_PREFIX=1`，重啟後生效。移除環境變數並重啟即可還原。實體鍵盤的延後回呼最多等 3.5 ms 讓背景模型保留一批前綴，可能延後下一鍵。Enter 會等完整重排結果。
