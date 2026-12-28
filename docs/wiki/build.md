# 從原始碼建置

各平台有自己的建置指令碼，但外部原始碼、詞庫與模型的取得方式相同。

## 建置流程

```mermaid
flowchart TD
  MODELS["fetch-models.sh"]
  CACHE["tools/bigram-trainer/.cache<br/>詞庫與模型"]
  MCB["fetch-mcbopomofo.sh<br/>固定的 commit"]
  LLAMA["fetch-llama.sh<br/>固定的發行版本"]
  BUILD["平台的 build 指令碼"]
  LEX["compile-lexicon.py<br/>data.txt.pklx"]
  OUT["應用程式或附加元件"]
  INST["install 指令碼"]
  MODELS --> CACHE
  CACHE -->|"選用"| BUILD
  MCB --> BUILD
  LLAMA -->|"PROJECTKEY_LLAMA，選用"| BUILD
  BUILD --> LEX
  LEX --> OUT
  OUT --> INST
```

McBopomofo 是必要相依元件，由 macOS、Linux 與 iOS 的建置指令碼自動下載。Windows 的 `build.ps1` 以 PowerShell 做同樣的事。模型與 llama.cpp 則要事先自行下載，缺少時仍可建置，只是功能較少。

| 缺少的項目 | 結果 |
|---|---|
| `.cache/data.txt` | 改用 McBopomofo 的原始詞典 |
| `bigram.bin` | 沒有上下文排序，退回單詞分數 |
| `sentence.bin` | 沒有整句重排 |
| `bidir.bin` | 只用單向 `sentence.bin` 重排，沒有雙向聯合重排 |
| `japanese.txt` 等日文檔案 | 日文模式無法使用 |
| `PROJECTKEY_LLAMA` | 沒有語音輸入 |
| `core/data/contributors` | 「關於」頁面沒有貢獻者名單 |

各平台不逐一列出引擎的原始檔，而是收錄 `core/engine` 的 `common`、`controller`、`engines` 與 `model` 內所有 `.cpp`。新增引擎檔案時不必修改建置指令碼。`speech` 只在提供 llama.cpp 時編譯。

來源：[tools/fetch-mcbopomofo.sh:1-17]() [platforms/macos/build.sh:31-66]() [platforms/macos/build.sh:90-106]() [platforms/linux/CMakeLists.txt:51-83]() [platforms/windows/build.ps1:122-130]() [platforms/ios/project.yml:35-44]() [core/engine/controller/Environment.cpp:101-111]()

## 下載的相依內容

**McBopomofo** 的 commit 記在根目錄的 `MCBOPOMOFO_COMMIT`。`fetch-mcbopomofo.sh` 只抓該 commit，深度為 1。版本變動時會先刪除舊的 `data.txt`，再用上游的 Makefile 重新產生，避免新程式配到舊詞典。

**llama.cpp** 的標籤記在 `LLAMA_RELEASE`，下載位置由參數指定，再以環境變數 `PROJECTKEY_LLAMA` 交給建置指令碼。

**模型**由 `fetch-models.sh` 下載到 `tools/bigram-trainer/.cache`。中文與日文各有一個發行標籤：

| 標籤 | 檔案 |
|---|---|
| `models-2026-12-27` | `data.txt`、`bigram.bin`、`chars.bin`、`sentence.bin`、`bidir.bin` |
| `japanese-2026-12-07` | `japanese.txt`、`japanese-bigram.bin`、`japanese-readings.tsv`、`JAPANESE-NOTICE.txt` |

下載後以 `models.sha256` 與 `japanese.sha256` 核對，不符就停止。最後把標籤日期寫入 `models-version.txt`，供引擎判斷模型新舊。

來源：[tools/fetch-mcbopomofo.sh:5-17]() [tools/fetch-llama.sh:1-15]() [tools/bigram-trainer/fetch-models.sh:31-47]()

## 建置時產生的資料

`compile-lexicon.py` 把文字格式的 `data.txt` 轉成二進位的 `data.txt.pklx`。重複的音節、詞與分數只存一份。表頭記錄來源長度及來源與內容的 Adler-32，讓引擎能發現二進位檔與文字檔不相符。輸出先寫入暫存檔再取代目的檔，中斷時不會留下不完整的檔案。

`fetch-contributors.py` 產生設定視窗顯示的貢獻者清單，需要連線到 GitHub。取得的名單比 GitHub 顯示的人數少時，指令碼會失敗，避免產生不完整的清單；名單中的機器人帳號會略過。CI 與發行流程會執行它。本機建置沒有這份資料也能完成，macOS 與 Linux 會顯示提示。

`settings-rules.py` 將設定項目之間的規則產生到各平台的設定程式碼。產生結果已提交到儲存庫，一般建置不會執行，CI 以 `--check` 檢查是否過期。`settings-search.py` 以同樣方式產生 macOS 設定視窗的搜尋清單，`licenses.py` 則從 `THIRD_PARTY_NOTICES.md` 產生設定視窗的授權內容。

來源：[tools/compile-lexicon.py:11-71]() [tools/fetch-contributors.py:101-169]() [platforms/macos/build.sh:90-94]() [platforms/linux/CMakeLists.txt:222-226]() [tools/settings-rules.py:9-48]() [tools/settings-search.py:1-16]()

## macOS

需要 Xcode 命令列工具與 CMake，最低支援 macOS 13。

```sh
tools/bigram-trainer/fetch-models.sh
platforms/macos/build.sh
platforms/macos/install.sh
```

`build.sh` 產生 `ProjectKey.app` 與「Project Key 設定.app」，設定程式另有一份放進輸入法套件的 `Helpers`。套件內還有註冊輸入來源的 `ProjectKeyRegister`，以及提供 llama.cpp 時才有的 `ProjectKeySpeech`。內層程式先簽章，最後才簽外層套件。

簽章身分依 `PROJECTKEY_SIGN_IDENTITY` 決定：`-` 為 ad hoc，指定憑證則用於公證，未設定時自動尋找本機憑證，找不到才使用 ad hoc。加上 `--require-models` 時，缺少必要模型會直接失敗，發行建置使用這個選項。

`install.sh` 先把新套件複製到目的地旁的暫存位置，再結束舊行程並換上新版。系統可能立即重新啟動被結束的輸入法，這個順序可避免啟動到只複製一半的套件。

來源：[platforms/macos/build.sh:1-41]() [platforms/macos/build.sh:112-159]() [platforms/macos/install.sh:1-35]()

## Windows

在 PowerShell 執行 `platforms\windows\build.ps1`。目標架構等於建置機器的架構，不做交叉編譯。指令碼會依序：

1. 載入 MSVC 環境，下載 McBopomofo 並產生詞典。
2. 提供 llama.cpp 時先編譯它，再編譯共用引擎。
3. 編譯測試、伺服器、文字服務 DLL 與安裝程式的執行檔。
4. 建置 WinUI 3 與 Windows 10 兩套設定程式。
5. 複製資料檔，最後執行測試。

三個桌面平台的建置指令碼中，只有 Windows 會在建置時執行測試。智慧型應用程式控制擋下測試執行檔時，指令碼會顯示警告並略過其餘測試。連結時使用 `/Brepro`，讓相同輸入產生相同的執行檔。

`install.ps1` 分成提高權限與一般權限兩段。提高權限的部分把檔案放進 Program Files、註冊 DLL，最後才放入伺服器，失敗時還原原本的伺服器執行檔。一般權限的部分設定登入啟動並啟動伺服器。已載入的 DLL 以改名方式移開，不必先關閉使用它的應用程式。

來源：[platforms/windows/build.ps1:8-40]() [platforms/windows/build.ps1:47-146]() [platforms/windows/build.ps1:194-338]() [platforms/windows/install.ps1:30-147]()

## Linux

需要 Fcitx5 的開發套件、CMake、Ninja、Qt、libsecret 等，清單見 `platforms/linux/README.md`。

```sh
tools/bigram-trainer/fetch-models.sh
platforms/linux/build.sh
sudo cmake --install platforms/linux/build
```

`build.sh` 先用 `readelf` 檢查系統的 Fcitx5 連結 libc++ 還是 libstdc++，再選用相同的 C++ 標準函式庫。兩者不同時 Fcitx5 無法載入附加元件，因此建置後會再比對一次，不符就顯示警告。

CMake 專案產生 `projectkey.so`、Qt 設定程式，以及條件符合時的 GTK 設定程式與 `projectkey-speech`。Qt 版本依系統上 KDE 佈景主題所用的版本選擇，也可用 `PROJECTKEY_QT` 指定。

`platforms/linux/install.sh` 是給使用者的一鍵安裝指令碼，會依發行版選擇方式：

| 系統 | 方式 |
|---|---|
| Debian 13、Ubuntu 24.04、22.04、Fedora 43 的 x86_64 | 加入專案的套件庫並安裝 |
| 其他使用 apt、dnf 或 zypper 的系統 | 下載原始碼，建出套件後安裝 |
| Arch | 以 `makepkg` 建置 |
| Gentoo | 建立暫時的 overlay，交給 Portage |

設定 `PROJECTKEY_SOURCE` 時改為建置指定的原始碼資料夾，不使用套件庫。

來源：[platforms/linux/build.sh:1-38]() [platforms/linux/CMakeLists.txt:22-36]() [platforms/linux/CMakeLists.txt:116-149]() [platforms/linux/README.md:29-38]() [platforms/linux/install.sh:109-155]() [platforms/linux/install.sh:165-333]()

## iOS

`platforms/ios/build.sh` 以 XcodeGen 從 `project.yml` 產生 Xcode 專案，再建置模擬器版本。找不到 `xcodegen` 時會以 Homebrew 安裝。引擎固定以 Release 組態建置，因為未最佳化的引擎載入詞典過慢，系統會放棄這個鍵盤並改用內建鍵盤。

中文整句模型 `sentence.bin` 不會複製到 iOS 套件。其他模型以記憶體對映方式讀取，以符合鍵盤擴充功能的記憶體限制。詳見 [iOS 鍵盤](ios.md)。

來源：[platforms/ios/build.sh:1-31]() [platforms/ios/project.yml:1-91]()
