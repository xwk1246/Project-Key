# 測試與 CI

測試分為共用引擎、平台前端，以及工具與資料三類。每個桌面平台都編譯同一份引擎測試，再加上自己的整合測試。

## 執行方式

| 平台 | 指令 | 說明 |
|---|---|---|
| macOS | `platforms/macos/test.sh` | 先執行 `build.sh`，再編譯並執行測試 |
| Linux | `platforms/linux/test.sh` | 先執行 `build.sh`，再執行 CMake 已建出的測試 |
| Windows | `platforms\windows\build.ps1` | 建置的最後一步就是測試 |
| iOS | 無 | CI 只確認可以建置 |

`ComposerTest` 與 `ControllerTest` 以 McBopomofo 固定版本的 `data.txt` 執行，不使用訓練後的詞典。所以更換模型不會改變這些測試的預期結果。`.cache` 內有 `japanese.txt` 時才會測試日文模式，否則指令碼會顯示略過訊息，其餘測試照常執行。macOS 與 Linux 由共用的 `link-test-data.sh` 把日文資料連結到測試詞典旁，Windows 則直接複製。

來源：[platforms/macos/test.sh:1-26]() [platforms/linux/test.sh:1-19]() [tools/link-test-data.sh:1-14]() [platforms/windows/build.ps1:323-338]() [.github/workflows/ci.yml:59-64]()

## 引擎測試

| 檔案 | 範圍 |
|---|---|
| `ComposerTest.cpp` | 讀音解析、詞庫查詢、容錯、疑似錯字標示與記憶體釋放 |
| `ControllerTest.cpp` | 按鍵、候選視窗、模式、學習紀錄、設定與更新版本比較 |
| `FlatLexiconTest.cpp` | 二進位詞庫的每筆紀錄與文字詞典相同，損壞時退回文字詞典 |
| `PoolStressTest.cpp` | 整句模型執行緒池在長時間並行下的正確性 |
| `UpgradesTest.cpp` | 多項引擎功能，以及 iOS 按鍵機率與 WebAssembly 介面 |
| `BlackBearTest.cpp` | 語音模型，需要手動提供模型檔 |

這些檔案直接定義 `main`。除手動執行的 `BlackBearTest` 外，都會取消 `NDEBUG`，讓 Release 組態仍會執行 `assert`。`UpgradesTest` 目前只有 Windows 的 `build.ps1` 會編譯，macOS 與 Linux 的測試指令碼不包含它。`PoolStressTest` 則由 Linux 的 `test.sh` 執行 5 秒。

`ControllerTest` 以記憶體內的設定與 `FakeClient` 取代平台。測試送入 `KeyEvent`，再檢查送出的文字、組字區與候選視窗內容。

來源：[core/engine/Tests/ComposerTest.cpp:1-238]() [core/engine/Tests/ControllerTest.cpp:1-148]() [core/engine/Tests/FlatLexiconTest.cpp:13-70]() [core/engine/Tests/PoolStressTest.cpp:1-10]() [core/engine/Tests/UpgradesTest.cpp:844-865]() [platforms/windows/build.ps1:132-146]()

## 測試資料與隔離

`MixedInput.tsv` 與 `ZhuyinOrder.tsv` 將中英混打與注音順序容錯的案例寫成表格，每列包含按鍵與預期文字。新增案例通常只需加一列，不必修改測試程式。

需要寫檔的測試使用 `TestDirectory.h` 建立的私有暫存資料夾。資料夾名稱帶亂數，並以建立成功與否確認沒有衝突，所以同一個測試可以同時執行多份。程式結束時會自動刪除。

`SentenceModelFile.h` 寫出極小的整句模型，讓重排邏輯不必下載正式模型就能測試。

來源：[core/engine/Tests/MixedInput.tsv:1-10]() [core/engine/Tests/ZhuyinOrder.tsv:1-10]() [core/engine/Tests/TestDirectory.h:7-26]() [core/engine/Tests/SentenceModelFile.h:10-39]()

## 平台測試

**macOS**

- `StorageTest.swift` 以替身取代鑰匙圈呼叫，檢查金鑰無法讀取時的處理。
- `IMKControllerTest.mm` 以真實的按鍵事件與假的文字用戶端驅動輸入控制器，並以獨立的剪貼簿測試輸入法選單清單的修復。
- `RegisterHelperTest.py` 檢查註冊輔助程式的簽章、權限與輸入來源快取處理。
- `UpdateServiceTest.py` 在本機架設簽章過的更新來源，確認能找到新版、同版不提示，且拒絕遭竄改的來源。
- `ProjectKey --selftest` 由建置完成的應用程式執行，確認套件內的詞庫、讀音排序、混合詞與診斷紀錄的隱私處理。

**Windows**

- `ProtocolTest` 檢查管線訊息的編碼，並拒絕截斷的內容。
- `EngineClientTest` 測試伺服器延遲或中斷時文字服務的行為。文字服務只信任同資料夾的 `ProjectKeyServer.exe`，因此測試也以該名稱連結。
- `LearningFileTest` 與 `LayerStreamTest` 檢查學習檔案與候選視窗圖層串流。
- `Imm32Test` 以真實的文字服務，在比照 SDL 3 經由 IMM32 收字的視窗輸入，確認送出的文字只出現一次。需要桌面與已註冊的輸入法，因此 `build.ps1` 只建置，由 CI 執行；手動執行前須先結束 `ProjectKeyServer`。
- 下列 PowerShell 測試由開發者手動執行。除 `ServerTest.ps1` 外，都需要已安裝的輸入法與未鎖定的桌面：

| 指令碼 | 內容 |
|---|---|
| `ServerTest.ps1` | 直接透過管道對執行中的伺服器輸入句子並檢查回覆。應使用剛啟動的伺服器，避免先前的學習影響結果 |
| `TypingTest.ps1` | 在 WPF 文字框輸入並檢查送出的文字，截圖存於 `build\shots`。`-Kind winforms` 改用傳統文字框，`-Flip` 只檢查視窗在螢幕底部時向上展開 |
| `BrowserTest.ps1` | 在 Edge 測試 Chromium 略過 TSF 測試階段的路徑。`-Review` 與 `-WordReview` 測試送出後重選 |
| `RestoreKeyboard.ps1` | 測試後把工作階段的鍵盤切回英文（美國） |

**Linux**

- `RowsTest` 檢查設定視窗共用的資料邏輯，並以實際查詢測試五個桌面設定視窗共用的搜尋比對；`DictationShortcutTest` 檢查語音快捷鍵；`CommitBatchTest` 檢查同一次處理的多次送出會合併。
- `test-profile.sh` 取出安裝指令碼中修改 Fcitx5 設定檔的程式段並測試。
- `test-storage.sh` 在隔離的 D-Bus 與 GNOME 金鑰圈中，檢查金鑰的建立、服務無法使用與再次讀取。
- `test-gentoo.sh` 離線檢查 ebuild，不在 CI 內。

來源：[platforms/macos/test.sh:7-26]() [platforms/macos/Tests/UpdateServiceTest.py:22-60]() [platforms/macos/Sources/main.mm:68-139]() [platforms/windows/build.ps1:132-199]() [platforms/windows/Tests/ServerTest.ps1:1-10]() [platforms/windows/Tests/TypingTest.ps1:1-10]() [platforms/windows/Tests/BrowserTest.ps1:1-18]() [platforms/windows/Tests/RestoreKeyboard.ps1]() [platforms/linux/test.sh:5-19]() [platforms/linux/Settings/RowsTest.cpp:420-491]() [platforms/linux/test-storage.sh:1-15]() [platforms/linux/test-gentoo.sh:1-53]()

## 詞典與安全性測試

| 工具 | 內容 | CI |
|---|---|---|
| `tools/check-dictionary.py` | 發行詞典的排序、單字讀音、常用字、常用詞與標點順序 | 是 |
| `tools/settings-rules.py --check` | 產生的設定規則與各平台預設值 | 是 |
| `tools/settings-search.py --check` | macOS 設定視窗的搜尋清單是否過期 | 是 |
| `tools/licenses.py --check` | 授權頁的內容是否過期，以及 `THIRD_PARTY_NOTICES.md` 的格式與版本 | 是 |
| `tools/test-contributors.py` | 貢獻者名單的完整性判斷與機器人帳號處理 | 否 |
| `tools/test-dictionary-pipeline.py` | 詞典合併、分數調整與回報詞處理的步驟 | 否 |
| `tools/test-security.py` | 下載工具的安全限制 | 否 |

`test-security.py` 確認模型來源必須指定完整的 commit SHA，下載只接受 HTTPS，轉向其他主機時移除 `Authorization` 標頭，並且不讀取 XML 外部實體。修改 `tools/https_download.py` 或下載工具時，要手動執行這組測試。

來源：[tools/check-dictionary.py:104-166]() [tools/settings-search.py:1-22]() [tools/test-contributors.py:15-39]() [tools/test-dictionary-pipeline.py:46-227]() [tools/test-security.py:17-50]() [tools/https_download.py:1-23]()

## CI 工作

`ci.yml` 在每次 push、pull request 與手動觸發時執行。同一個分支有新的執行時，舊的執行會取消。工作流程只有讀取權限，第三方 action 以完整的 commit SHA 固定。

```mermaid
flowchart TD
  T["push 或 pull request"]
  MAC["macos<br/>test.sh、更新服務、selftest"]
  IOS["ios<br/>只建置"]
  WIN["windows<br/>x64 與 arm64"]
  LIN["linux<br/>Ubuntu 24.04"]
  JAM["linux-jammy<br/>Ubuntu 22.04"]
  ART["建置成品<br/>保留 14 天"]
  T --> MAC
  T --> IOS
  T --> WIN
  T --> LIN
  T --> JAM
  MAC --> ART
  WIN --> ART
  LIN --> ART
  JAM --> ART
```

| 工作 | 額外檢查 |
|---|---|
| `macos` | `UpdateServiceTest.py`、`--selftest` |
| `ios` | 無，不下載訓練模型 |
| `windows` | 兩種架構各用原生的執行器；重排回放只在特定實驗分支執行 |
| `linux` | 設定規則、設定搜尋清單、金鑰儲存、詞典檢查 |
| `linux-jammy` | 確認較舊的 Fcitx5、Wayland 與 GNOME 仍可建置 |

各工作都會下載固定版本的模型與 llama.cpp，只有 `ios` 例外。`linux-jammy` 沒有合適的 libadwaita 版本，因此只建置 Qt 設定視窗。

`macos` 與 `ios` 預設使用 GitHub 的 `macos-26` 執行器。儲存庫變數 `MACOS_RUNNER` 有值時改用指定的自架執行器，來自 fork 的 pull request 仍使用 `macos-26`。這項條件不是安全邊界，因為 fork 可以修改工作流程檔案，實際的防護是外部貢獻者的執行須經核准。`macos` 工作一律採用 ad hoc 簽章，不使用自架機器鑰匙圈內的憑證；在自架執行器上，結束時會取消註冊並刪除建出的 App，避免與該機器安裝的版本共用相同的識別碼。

來源：[.github/workflows/ci.yml:1-64]() [.github/workflows/ci.yml:66-113]() [.github/workflows/ci.yml:115-176]()

## CI 未涵蓋的範圍

- 選字正確率評測與日文評測，因為需要較長時間或實際安裝的輸入法。
- `test-security.py`、`test-contributors.py`、`test-dictionary-pipeline.py` 與 `test-gentoo.sh`。
- Windows 的打字與瀏覽器測試，以及 Linux 各桌面環境的候選視窗顯示。
- iOS 鍵盤的執行行為。

修改這些範圍時，需要手動執行對應的測試或在實機上確認。評測方法見 [選字評測](benchmark.md)。

來源：[.github/workflows/ci.yml:18-176]() [platforms/windows/Tests]() [tools/test-security.py:17-50]()
