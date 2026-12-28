# 發行與更新

推送版本標籤後，GitHub Actions 會建置所有桌面平台、建立 GitHub Release，再更新各套件管理來源。安裝後的輸入法會定期檢查新版本，模型則有獨立的發行與更新方式。

## 發行流程

```mermaid
flowchart TD
  TAG["標籤 vX.Y.Z"]
  VER["version<br/>核對版本號"]
  MAC["macos"]
  WIN["windows<br/>x64、arm64"]
  ARCH["arch 與 openSUSE"]
  DEB["linux-deb 與 linux-rpm"]
  REL["release<br/>建立 GitHub Release"]
  REPO["linux-repos<br/>apt 與 dnf"]
  PKG["packages<br/>Homebrew 與 Scoop"]
  TAG --> VER
  VER --> MAC
  VER --> WIN
  VER --> ARCH
  VER --> DEB
  MAC --> REL
  WIN --> REL
  ARCH --> REL
  REL --> REPO
  DEB --> REPO
  REL --> PKG
```

`version` 工作先檢查標籤格式，再比對 macOS 的 `Info.plist`、Windows 的 `ProjectKey.rc` 與 Linux 的 `CMakeLists.txt`。任何一處版本不同就停止。

帶後綴的標籤，例如 `v1.2.3-beta.1`，是 1.2.3 的測試版。GitHub 會標為 pre-release，套件庫、Homebrew 與 Scoop 都不會更新。

工作流程也能以既有標籤手動執行，重新建置並取代該版本的檔案。發行工作使用同一個並行群組，且不會取消正在執行的工作，避免發行到一半中斷。iOS 目前不在發行流程內。

來源：[.github/workflows/release.yml:1-60]() [.github/workflows/release.yml:279-341]() [.github/workflows/release.yml:387-395]()

## 平台成品

| 平台 | 成品 | 處理 |
|---|---|---|
| macOS | `.pkg`、`.zip` | 執行測試、簽章、公證，產生簽章過的 `appcast.xml` |
| Windows | `-setup.exe`、`.zip`，各有 x64 與 ARM64 | 支援 Windows 10 1809 以上，安裝程式是執行檔後方接上同一份 zip |
| Arch Linux | `.pkg.tar.zst` | 以 `makepkg` 建置 |
| openSUSE Leap 16.0 | `.rpm` | 直接附在 Release |
| Debian 13、Ubuntu 24.04、22.04 | `.deb` | 程式套件進入 apt 套件庫 |
| Fedora 43 | `.rpm` | 程式套件進入 dnf 套件庫 |

macOS 以 `--require-models` 建置，缺少模型就會失敗。應用程式會先公證，有安裝套件簽章憑證時再公證 `.pkg`。安裝套件只為目前使用者安裝，不需要管理員密碼，路徑也與應用程式內更新及 Homebrew 使用的相同。

`release` 工作產生 `SHA256SUMS`，並在發行說明後方附上安裝檔與雜湊的表格。`distribution/release-notes/<標籤>.md` 存在時使用該檔案，否則由 GitHub 依 commit 產生。

設定程式顯示的貢獻者名單在各建置工作中產生，不在標籤的原始碼內。所以 openSUSE 工作會另外打包 `contributors.tar.gz` 附在 Release，供 `install.sh` 與 Homebrew formula 從原始碼建置時使用。它列入 `SHA256SUMS`，但不出現在發行說明的表格。

來源：[.github/workflows/release.yml:62-277]() [.github/workflows/release.yml:334-385]() [platforms/macos/package.sh:1-44]()

## 套件管理來源

**apt 與 dnf**　`publish-repos.sh` 以 `reprepro` 與 `createrepo_c` 更新 `gh-pages` 分支上的套件庫，簽章後只保留最新的程式套件。詞庫與模型套件超過 GitHub 對單一檔案的 100 MB 限制，因此附在 Release，並各有一個 `.asc` 簽章。`install.sh` 下載資料套件後，會用套件庫的公開金鑰驗證。簽章不符時停止安裝，沒有簽章檔時改從原始碼建置。

**Homebrew 與 Scoop**　`packages` 工作從 `SHA256SUMS` 取得雜湊，更新 macOS cask、Linux formula 與 Windows manifest。Linux formula 從標籤的原始碼建置，並以個別雜湊取得 McBopomofo、llama.cpp、貢獻者名單與模型。

資料套件的版本由模型日期與 McBopomofo commit 決定，與程式版本分開。只更新程式時，使用者不必重新下載詞庫與模型。

來源：[.github/workflows/release.yml:279-333]() [.github/workflows/release.yml:387-622]() [platforms/linux/publish-repos.sh:1-42]() [platforms/linux/install.sh:86-132]() [platforms/linux/package-rpm.sh:21]()

## 更新日誌與下載資訊

`build-releases-json.py` 讀取 `distribution/release-notes` 內的發行說明，擷取繁體中文段落，並以 git 標籤的日期作為發行日期。最多保留 20 個版本，不包含測試版。`core/data/changelog.json` 即為這種格式。這個檔案隨桌面版一起安裝，用來顯示更新內容。

`downloads-badge.yml` 每天與每次發行後統計下載次數，寫入 `gh-pages`。正式發行時，`update-site-downloads.py` 會更新網站首頁的下載連結與版本標示，連結找不到對應檔案或頁面沒有版本標示時停止。

來源：[tools/build-releases-json.py:76-276]() [platforms/macos/build.sh:96]() [platforms/windows/build.ps1:284-298]() [.github/workflows/downloads-badge.yml:3-90]() [tools/update-site-downloads.py:1-58]()

## 程式更新檢查

更新檢查可在設定中關閉。引擎的 `Update.h` 定義 24 小時的檢查間隔、GitHub 最新版本的網址，以及逐段比較數字的 `NewerRelease`。帶後綴或格式不符的版本一律不視為更新。

| 平台 | 檢查方式 | 安裝方式 |
|---|---|---|
| macOS | 啟動時與每 24 小時，由 XPC 服務讀取簽章過的 appcast | 下載 `.pkg`，核對 SHA-256 後開啟「安裝程式」 |
| Windows | 伺服器啟動時與每 24 小時，以 WinHTTP 查詢；失敗時一小時後重試 | 設定程式下載 zip，由 `install.ps1` 再次驗證後安裝 |
| Linux | Fcitx5 啟動一分鐘後與每 24 小時，在獨立執行緒執行 `curl` | 設定視窗核對 SHA-256 後執行 `install.sh`，以 Homebrew 安裝者除外 |

```mermaid
sequenceDiagram
  participant S as 設定程式
  participant G as GitHub Release
  participant I as install.ps1
  participant P as Program Files
  S->>G: 下載 zip
  G-->>S: 檔案與預期的 SHA-256
  S->>I: 傳入 zip 與雜湊，要求提高權限
  I->>P: 複製 zip 到受保護的資料夾
  I->>I: 重新核對 SHA-256
  I->>P: 安裝 DLL 與資料，最後放入伺服器
  I-->>S: 重新啟動伺服器並顯示更新內容
```

Windows 在提高權限後才做最後一次雜湊核對。使用者的暫存資料夾可由其他程式修改，因此 zip 要先複製到只有管理員能寫入的位置，核對的內容才等於實際安裝的內容。

macOS 使用 Sparkle 檢查更新，但關閉自動檢查與自動安裝。更新來源必須經過簽章，服務還會確認下載網址、版本與雜湊格式，任何一項不符就視為檢查失敗。

來源：[core/engine/common/Update.h:12-65]() [platforms/macos/Sources/InputController.mm:427-435]() [platforms/macos/Sources/InputController.mm:2176-2180]() [platforms/macos/Sources/Updater/main.m:19-67]() [platforms/macos/Sources/Updater/Info.plist:10-16]() [platforms/macos/Sources/SettingsForm.swift:2529-2583]() [platforms/windows/Sources/Server/Server.cpp:116-161]() [platforms/windows/Settings10/MainUpdates.cpp:465-506]() [platforms/windows/install.ps1:30-121]() [platforms/linux/Sources/ProjectKey.cpp:902-938]() [platforms/linux/Sources/ProjectKey.cpp:1580-1587]() [platforms/linux/Settings/Rows.h:590-616]()

## 模型發行

中文模型以 `modelsv2-YYYY-MM-DD` 標籤單獨發行（前一代 `PKSM0001`/`PKSM0002` 格式為 `models-YYYY-MM-DD`），並設為 pre-release。這樣 GitHub 的「最新版本」不會指向模型，也不會影響程式更新檢查。更換程式內附模型時，要同時修改 `fetch-models.sh` 的標籤與 `models.sha256`。

Windows 與 Linux 的設定程式可以下載較新的模型，不必更新程式。下載內容先放進 `<日期>.partial`，核對後最後寫入 `models-version.txt`，再改名為日期。引擎只接受資料夾名稱與版本檔相同的內容，未完成的下載不會被載入。

`ModelsDirectory` 只在下載版本比內附版本新時使用它。啟動時下載的詞庫損壞，會退回內附版本。macOS 的輸入法只使用內附模型。模型檔案格式必須能由已發行的程式讀取，格式不相容時要改用新的標籤前綴。

來源：[tools/bigram-trainer/fetch-models.sh:1-47]() [core/engine/model/Models.h:13-44]() [core/engine/controller/Environment.cpp:75-111]() [platforms/macos/Sources/InputController.mm:423-425]() [platforms/linux/Settings/Rows.h:245-248]() [platforms/windows/Settings10/Releases.cpp:215-223]()
