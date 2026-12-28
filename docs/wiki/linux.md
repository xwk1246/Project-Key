# Linux（Fcitx5）

Linux 版是 Fcitx5 的附加元件 `projectkey.so`，在 Fcitx5 行程內執行共用引擎，並自行繪製候選視窗。視窗如何放到游標旁取決於桌面環境，因此 X11、Wayland 與 GNOME 各有一個後端；設定則由 GTK 與 Qt 兩個獨立程式提供。

## 組成

```mermaid
flowchart TD
  A["應用程式"] --> B["Fcitx5"]
  B --> C["Engine 與 Session（projectkey.so）"]
  C --> D["Controller 與共用引擎"]
  C --> E["Panel"]
  E --> F["X11Screen"]
  E --> G["WaylandScreen"]
  E --> H["GnomeScreen"]
  H -->|"D-Bus"| I["GNOME Shell 擴充功能"]
  J["GTK 或 Qt 設定程式"] -->|"D-Bus"| B
  C -->|"管線"| K["projectkey-speech"]
```

| 位置 | 內容 |
|---|---|
| `Sources/ProjectKey.cpp` | Fcitx5 介面、設定、選單、語音輸入與更新檢查 |
| `Sources/Panel.cpp` | 候選視窗、模式標記、提示與螢幕鍵盤的繪製 |
| `Sources/*Screen.cpp` | 三種顯示環境的視窗後端 |
| `Sources/Storage.cpp` | 學習資料的加密 |
| `gnome-shell` | 在 GNOME 顯示視窗的擴充功能 |
| `Settings` | 兩個設定程式與共用的設定列定義 |

`CMakeLists.txt` 建置附加元件、設定程式、測試與扁平詞庫。提供 llama.cpp 原始碼時才建置語音支援；系統具備 libadwaita 1.5、libsoup 3 與 json-glib 時才建置 GTK 視窗。

來源：[platforms/linux/Sources/ProjectKey.cpp:2-7]() [platforms/linux/CMakeLists.txt:45-149]() [platforms/linux/projectkey-addon.conf.in]()

## 附加元件

`Engine` 是 Fcitx5 建立的輸入法物件，持有各輸入欄共用的模型、設定與候選視窗。每個輸入欄有一個 `Session`，內含自己的 `Controller`，並把控制器要求的動作轉成 Fcitx5 的提交、組字區與面板操作。按鍵與點選先經過 `InPlaceReview`，它處理送出後重選注音詞，其餘交給 `Controller`。按鍵邏輯與其他平台相同，見 [按鍵控制器](controller.md) 與 [候選字](candidates.md)。

重選需要應用程式提供游標前的文字（Fcitx5 的 `SurroundingText`）。引擎以 UTF-16 單位表示要取代的長度，Fcitx5 以字元計算，`Session` 在刪除前換算，避免 BMP 以外的字多刪。

Wayland 的 `text-input-v3` 在同一輪更新內只保留最後一次送出的文字。`CommitBatch` 因此把控制器在一次處理中多次送出的文字合併，再清除組字區並一次送出，避免前面的文字遺失。

`keyEvent` 先判斷輸入欄是否為密碼或敏感欄位；這些欄位停用個人化學習。之後處理語音鍵與修飾鍵，再把按鍵交給 `InPlaceReview`。句子模型的重排延後執行：按鍵先完成，背景結果透過 Fcitx5 的主迴圈送回。

Fcitx5 會在輸入法之前處理左 Shift 等切換鍵，因此附加元件在更早的事件階段監看 Shift 與設定為語音鍵的 Alt。Project Key 使用中時，Shift 只用於它自己的模式切換或語音輸入。

語音輸入在獨立的 `projectkey-speech` 行程執行，錄音留在 Fcitx5，兩者以管線溝通。約 1 GB 的語音模型不會進入 Fcitx5 的記憶體，關閉語音輸入後也能完整歸還系統。詳見 [語音輸入](speech.md)。

來源：[platforms/linux/Sources/CommitBatch.h:9-44]() [platforms/linux/Sources/ProjectKey.cpp:487-892]() [platforms/linux/Sources/ProjectKey.cpp:940-1213]() [platforms/linux/Sources/ProjectKey.cpp:1248-1396]() [platforms/linux/Sources/ProjectKey.cpp:1502-1524]() [platforms/linux/Sources/ProjectKey.cpp:1590-1622]() [core/engine/controller/InPlaceReview.h:13-94]() [platforms/linux/CMakeLists.txt:78-83]()

## 候選視窗與顯示後端

`Panel` 以 Cairo 與 Pango 繪製，尺寸與色彩和 Windows 版一致，內容規則見 [候選視窗](candidates.md)。它只依賴 `Screen` 與 `Window` 兩個介面，由後端決定視窗如何建立、定位與模糊背景。

```mermaid
classDiagram
  class Panel {
    -screens_ Screen[]
    -screenFor(ic) Screen
  }
  class Screen {
    <<interface>>
    +reaches(ic)* bool
    +createWindow(exposed, moved)* Window
    +caret(ic, anchor)* Rect
    +compositorPlaces() bool
  }
  class Window {
    <<abstract>>
    +place(frame)*
    +map(ic)*
    +unmap()*
    +setBlur(on)*
    +beginPaint()* cairo_t
  }
  Panel *-- "*" Screen
  Panel *-- "*" Window
  Screen ..> Window : 建立
  Screen <|-- X11Screen
  Screen <|-- WaylandScreen
  Screen <|-- GnomeScreen
  Window <|-- X11Window
  Window <|-- WaylandWindow
  Window <|-- GnomeWindow
```

啟動時依環境變數建立後端清單，顯示時選用第一個能到達該輸入欄的後端：

```mermaid
flowchart TD
  A["Panel 啟動"] --> B{"有 WAYLAND_DISPLAY"}
  B -->|"否"| C["X11Screen"]
  B -->|"是"| D{"桌面為 GNOME"}
  D -->|"是"| E["GnomeScreen"]
  D -->|"否"| F["WaylandScreen"]
  F --> G{"有 DISPLAY"}
  G -->|"是"| H["另加 X11Screen，供 XWayland 應用程式使用"]
```

| 後端 | 視窗 | 定位 |
|---|---|---|
| X11 | 不取得焦點的 override-redirect 視窗 | `Panel` 依游標的螢幕座標計算 |
| Wayland | `input-method-unstable-v2` 的 popup | 合成器放在游標旁 |
| Plasma（輸入法 v1） | KWin 的 overlay 輸入面板 | KWin 放在游標旁 |
| GNOME | 擴充功能建立的 Shell 元件 | `Panel` 依擴充功能回報的座標計算 |

沒有後端可用時，例如應用程式經 `GTK_IM_MODULE=fcitx` 連線的 Wayland 工作階段，候選字改顯示在 Fcitx5 自己的面板。使用螢幕鍵盤時，候選字放在鍵盤內。

Wayland 後端沿用 Fcitx5 的連線，因為 popup 必須屬於 Fcitx5 綁定的輸入法物件。各合成器的行為不同：部分 Smithay 合成器只讓最新的 popup 跟著游標，KWin 則只保留最新的輸入面板，所以視窗在顯示時會重新建立對應的物件。模糊背景由合成器決定，後端查詢其支援情況，不支援時以一般底色顯示。

來源：[platforms/linux/Sources/Screen.h:1-136]() [platforms/linux/Sources/Panel.h:169-179]() [platforms/linux/Sources/GnomeScreen.cpp:75]() [platforms/linux/Sources/GnomeScreen.cpp:161]() [platforms/linux/Sources/Panel.cpp:258-373]() [platforms/linux/Sources/X11Screen.cpp:91-157]() [platforms/linux/Sources/WaylandScreen.cpp:1-8]() [platforms/linux/Sources/WaylandScreen.cpp:149-240]() [platforms/linux/Sources/WaylandScreen.cpp:626-682]() [platforms/linux/Sources/ProjectKey.cpp:589-707]()

### 取得焦點時的模式標記

輸入欄取得焦點時，模式標記顯示在游標旁。X11 上的 Chromium 只在按鍵時回報游標位置，取得焦點時可能重複送出先前的位置。因此 `Screen::repeatsOldCaret()` 為真時，`Session` 會比較游標位置與焦點離開該欄位時記下的位置：

- 位置不同，表示應用程式已回報新位置，立即顯示標記。
- 位置相同或尚無位置，先隱藏前一個欄位的標記，等待新位置。300 毫秒內收到就顯示，逾時則不顯示。

X11 後端一律視為可能重複，GNOME 後端只在焦點視窗為 X11 視窗時如此。切換模式等其他時機不等待，標記直接顯示。

來源：[platforms/linux/Sources/ProjectKey.cpp:497-516]() [platforms/linux/Sources/ProjectKey.cpp:722-738]() [platforms/linux/Sources/ProjectKey.cpp:802-804]() [platforms/linux/Sources/Screen.h:113-118]() [platforms/linux/Sources/X11Screen.cpp:103-106]() [platforms/linux/Sources/GnomeScreen.cpp:103]()

## GNOME Shell 擴充功能

GNOME 的 Mutter 不提供輸入法 popup，Wayland 用戶端也無法自行決定位置，因此由 Shell 內的擴充功能代為顯示。`GnomeScreen` 負責繪製，擴充功能負責把影像放到畫面上，兩者以 D-Bus 介面 `org.projectkey.Panel3` 與 `org.projectkey.PanelHost3` 溝通。

影像以原始像素檔傳遞，檔案位於 `$XDG_RUNTIME_DIR`，權限為 0600，每個視窗輪流使用兩個檔案，寫入時不會改到正在顯示的內容。擴充功能在讀取前檢查路徑、大小與符號連結，不接受任意檔案。

擴充功能回傳焦點視窗的位置、螢幕工作區與縮放比例，附加元件據此換算游標座標；點擊、捲動與指標移動也由它送回。收到這份資料前，候選字使用 Fcitx5 的面板。介面名稱帶有版本號，更新後若 Shell 仍執行舊版擴充功能，兩者不會互通，重新登入後才恢復。

GNOME 42 至 44 無法載入 ES 模組，CMake 依建置環境的 GLib 版本改寫成舊式擴充功能。

來源：[platforms/linux/Sources/GnomeScreen.cpp:33-113]() [platforms/linux/Sources/GnomeScreen.cpp:161-283]() [platforms/linux/gnome-shell/project-key@koukeneko.github.io/extension.js:22-199]() [platforms/linux/gnome-shell/project-key@koukeneko.github.io/extension.js:262-296]() [platforms/linux/CMakeLists.txt:177-199]()

## 設定程式

設定存於 Fcitx5 的 `conf/projectkey.conf`，由附加元件擁有。兩個設定程式都透過 Fcitx5 控制器的 `GetConfig` 與 `SetConfig` 讀寫，每次只送出變更的項目，不直接改寫檔案；Fcitx5 沒有回應時，控制項恢復原值並顯示錯誤。

`projectkey-settings` 指令碼依 `XDG_CURRENT_DESKTOP` 選擇程式：KDE 與 LXQt 使用 Qt，其他桌面優先使用 GTK（libadwaita），未建置時改用 Qt。設定列、選項與說明集中定義於 `Rows.h`，兩個視窗只負責以各自的元件呈現；`RowsTest` 檢查這份定義。整體設定模型見 [設定](settings.md)。

兩個程式以相同方式分檔，CMake 收錄所有 `Gtk*.cpp` 與 `Qt*.cpp`：

| 檔案 | 內容 |
|---|---|
| `Gtk.cpp`、`Qt.cpp` | 設定頁面與 `main` |
| `GtkShared.cpp`、`QtShared.cpp` | 透過 D-Bus 讀寫設定、介面翻譯 |
| `GtkSearch.cpp`、`QtSearch.cpp` | 設定搜尋 |
| `GtkLearning.cpp`、`QtLearning.cpp` | 學習紀錄的檢視與刪除 |
| `GtkUpdates.cpp`、`QtUpdates.cpp` | 程式更新、選字模型與語音模型下載 |
| `GtkWelcome.cpp`、`QtWelcome.cpp` | 歡迎視窗與更新後的新功能視窗 |
| `GtkLicenses.cpp`、`QtLicenses.cpp` | 「關於」的授權頁 |

側邊欄頂端的搜尋在介面翻譯之前走訪現有元件，列出每項設定的標題、頁面、群組、說明與選項，再由共用的 `FindSettings` 決定結果與順序。目前隱藏的設定不列入結果。選取結果後切換到該頁、捲動至該設定並短暫標示。

不屬於設定值的操作經由附加元件的 D-Bus 物件 `/projectkey` 執行：

| 方法 | 作用 |
|---|---|
| `RefreshLanguage` | 重新讀取介面語言 |
| `ClearChoices` | 清除記憶中的選字紀錄 |
| `ResetSettings` | 恢復預設設定 |
| `ReloadModels` | 重新載入下載的模型 |

設定程式也提供模型下載、歡迎視窗、新功能與學習紀錄的檢視。模型下載到使用者資料目錄的 `models`，引擎使用其中與隨附模型裡最新的一份。

來源：[platforms/linux/projectkey-settings]() [platforms/linux/Settings/Rows.h:1-50]() [platforms/linux/Settings/Rows.h:85-114]() [platforms/linux/Settings/GtkShared.cpp:11-60]() [platforms/linux/Settings/QtShared.cpp:13-37]() [platforms/linux/Settings/Gtk.h:18-90]() [platforms/linux/Settings/GtkSearch.cpp:21-141]() [platforms/linux/Settings/QtSearch.cpp:24-56]() [platforms/linux/CMakeLists.txt:130-149]() [platforms/linux/Sources/ProjectKey.cpp:1215-1246]()

## 學習資料的加密

附加元件與設定程式啟動時都呼叫 `EnableStorage`，為學習檔設定 AES-256-GCM 編解碼。金鑰共用一把，保存在 Secret Service（例如 GNOME Keyring），首次加密時建立。建立過程以檔案鎖避免多個行程同時產生金鑰；解密時若找不到金鑰，操作直接失敗，不建立替代的金鑰，以免舊資料再也無法讀取。

金鑰服務無法使用時，附加元件以桌面通知告知。學習資料的內容與保存規則見 [個人化學習](personalization.md)。

來源：[platforms/linux/Sources/Storage.cpp:12-76]() [platforms/linux/Sources/ProjectKey.cpp:1479-1499]() [platforms/linux/test-storage.sh]()

## 安裝與套件

`install.sh` 可直接以管線執行。內容包在 `main` 函式內，整份下載完成後才開始執行。它依發行版選擇來源：

| 發行版 | 方式 |
|---|---|
| Debian 13、Ubuntu 24.04 與 22.04（x86_64） | 專案的 apt 套件庫 |
| Fedora 43（x86_64） | 專案的 dnf 套件庫 |
| 其他 apt、dnf 與 openSUSE 系統 | 從原始碼建置 deb 或 rpm |
| Arch Linux、Gentoo | 建置各自格式的套件 |

程式與資料分成兩個套件。詞庫與模型超過 100 MB 且較少變動，因此附在 GitHub 發行版，不放進套件庫；安裝前核對 GPG 簽章，發行版沒有簽章時改從原始碼建置。原始碼不含貢獻者名單，從原始碼建置時會另外下載發行版附的 `contributors.tar.gz`；下載失敗只略過名單，不中斷安裝。

套件安裝後，指令碼設定使用者環境：把 Fcitx5 設為輸入法框架、在 KDE 設定虛擬鍵盤、建立自動啟動項目、將 Project Key 加入 Fcitx5 的輸入法清單，最後透過 D-Bus 重新啟動 Fcitx5，並在 GNOME 啟用擴充功能。使用 D-Bus 重新啟動可讓 Fcitx5 留在原本的工作階段，不隨終端機一起結束。

`uninstall.sh` 移除套件、套件庫設定與 GNOME 的啟用項目，保留使用者詞彙、選字紀錄、設定，以及 Fcitx5 作為輸入法框架的設定。套件的產生與發布見 [發行流程](release.md)。

來源：[platforms/linux/install.sh:86-155]() [platforms/linux/install.sh:295-333]() [platforms/linux/install.sh:358-511]() [platforms/linux/uninstall.sh:1-99]() [platforms/linux/debian/control]() [platforms/linux/publish-repos.sh:1-42]()

## 建置與測試

`build.sh` 取得固定版本的 McBopomofo 後以 CMake 與 Ninja 建置，並配合 Fcitx5 所用的 C++ 標準函式庫，因為兩者不同時 Fcitx5 無法載入附加元件。`test.sh` 先建置，再執行引擎、控制器、扁平詞庫、設定列與設定搜尋、語音鍵、送出合併與執行緒池測試，最後以範例檔檢查安裝指令碼對 Fcitx5 設定檔的修改。加密與 Gentoo 安裝各有獨立的測試指令碼，不包含在 `test.sh` 中。

已安裝的環境可從 Fcitx5 選單執行「檢查 Project Key 安裝」，由 `checkInstall` 以通知回報詞庫、字型、設定程式與候選視窗後端的問題。

來源：[platforms/linux/build.sh]() [platforms/linux/test.sh]() [platforms/linux/test-gentoo.sh:1-11]() [platforms/linux/Sources/ProjectKey.cpp:1819-1851]() [platforms/linux/Sources/Panel.cpp:318-334]()
