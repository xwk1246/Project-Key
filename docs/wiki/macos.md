# macOS

macOS 版是以 InputMethodKit 實作的沙盒化輸入法 App，另有獨立的設定 App 與數個輔助程式。

## 程式組成

| 程式 | 位置 | 職責 | 沙盒 |
| --- | --- | --- | --- |
| `ProjectKey` | 輸入法套件主程式 | 引擎、組字、候選字視窗、錄音 | 有 |
| Project Key 設定 | `~/Applications` 與輸入法的 `Contents/Helpers` | 設定、詞彙編輯、歡迎畫面 | 有 |
| `ProjectKeySpeech` | `Contents/Helpers` | 語音辨識 | 繼承輸入法 |
| `ProjectKeyRegister` | `Contents/Helpers` | 向系統註冊輸入來源 | 無 |
| `org.projectkey.Updater` | XPC 服務 | 檢查新版本 | 有 |

輸入法最低支援 macOS 13，以 `LSUIElement` 執行，不出現在 Dock。只有設定 App 連結 SwiftUI，常駐的輸入法不必載入它。語音辨識程式只在建置時提供 `PROJECTKEY_LLAMA` 才會產生。

來源：[platforms/macos/build.sh:43-80]() [platforms/macos/build.sh:112-158]() [platforms/macos/Resources/Info.plist:64-82]() [platforms/macos/Sources/Updater/Client.h:3-25]()

### 設定視窗的頁面與搜尋

`SettingsForm.swift` 以側邊欄列出頁面，每一頁有自己的檢視屬性，例如 `inputsPage` 與 `voicePage`，由 `pageContent` 依選取的頁面顯示。

側邊欄頂端的搜尋由 `PKFindSettings` 呼叫共用的 `FindSettings` 比對。SwiftUI 無法走訪未顯示的頁面，因此可搜尋的設定清單由 `tools/settings-search.py` 從同一個檔案產生，標題以 `SettingTitle` 標示。清單也記錄各設定的顯示條件，目前不顯示的設定不會出現在結果中。CI 以 `--check` 檢查清單是否過期。

來源：[platforms/macos/Sources/SettingsForm.swift:526-679]() [platforms/macos/Sources/SettingsForm.swift:1067-1083]() [platforms/macos/Sources/SettingsWindow.mm:543-547]() [tools/settings-search.py:1-16]()

## 啟動與記憶體

`main.mm` 先處理 `--selftest`、`--preview` 等命令列模式，再啟用檔案加密、建立 `IMKServer` 並註冊預設值。從輸入法資料夾以外開啟時，程式只提供下載安裝檔，不啟動輸入服務。輸入來源尚未啟用時會開啟設定 App 的歡迎畫面。

`ProjectKey --preview <資料夾>` 把候選視窗的多種狀態繪製成 PNG，供檢查外觀，並讓套件內的設定 App 以相同參數執行一次。

共用的 `Environment` 由 `SharedEnvironment()` 在首次使用時建立，內容包括套件內的詞庫與模型。個人資料由 `PrepareLearning()` 另外接上：取得鑰匙圈金鑰之前，引擎沒有檔案路徑，學習結果只留在記憶體。金鑰可用後，`AttachLearning()` 載入檔案並合併先前累積的紀錄。

macOS 的組字物件在兩次組字之間保留讀過的模型頁面。最後一次按鍵後 60 秒，或系統回報記憶體不足時，`ReleaseModelPages()` 會釋放這些頁面。

來源：[platforms/macos/Sources/main.mm:32-71]() [platforms/macos/Sources/main.mm:140-222]() [platforms/macos/Sources/main.mm:223-246]() [platforms/macos/Sources/InputController.mm:703-736]() [platforms/macos/Sources/InputController.mm:778-784]() [core/engine/controller/Environment.cpp:185-204]()

## 按鍵處理

每個 IMK 工作階段有一個 `PKInputController`，持有各自的 `ClientAdapter`、`Controller` 與 `InPlaceReview`。

```mermaid
flowchart TD
  A["handleEvent:client:"] --> B["syncContextPolicy：隱私與應用程式類型"]
  B --> C{"事件類型"}
  C -->|"修飾鍵"| D["handleFlagsChanged"]
  C -->|"語音或繁簡快捷鍵"| E["對應的 Controller 方法"]
  C -->|"一般按鍵"| F["handleReadingKey"]
  F --> R["InPlaceReview::handleKey"]
  R --> G["Controller"]
  G --> H["ClientAdapter 更新文字與候選字"]
  F --> I["refineAfterKey：下一輪主佇列"]
```

按鍵與候選字點選都經過 `InPlaceReview`。它處理送出後重選注音詞，其餘交給 `Controller`，見[候選字](candidates.md)。

`syncContextPolicy` 每次都檢查安全輸入狀態。應用程式識別碼需要同步的跨行程呼叫，因此依用戶端快取，並在啟用輸入時更新。聊天軟體使用對話用的排序設定，其他應用程式使用一般文字設定。

`handleReadingKey` 處理瀏覽器在網頁更換輸入欄位時留下第一個注音符號的情況。它比對時間、游標位置與欄位內容，確認符合後才接續原本的音節，無法確認時照一般按鍵處理。

切換焦點時，`deactivateServer` 先重新檢查隱私條件，再讓引擎送出組字內容，避免在敏感欄位學習。

來源：[platforms/macos/Sources/InputController.mm:1536-1580]() [platforms/macos/Sources/InputController.mm:1617-1629]() [platforms/macos/Sources/InputController.mm:1956-2044]() [platforms/macos/Sources/InputController.mm:2046-2124]() [core/engine/controller/InPlaceReview.h:13-94]()

## 寫入文字的相容處理

`ClientAdapter` 將引擎的 `Composition` 轉成標記文字，並標示正在選字的區段。部分操作需要取代游標前已送出的字，例如把誤打的英文還原成注音，此時以取代範圍交給 `setMarkedText:`。

終端機無法收回已送給 shell 的文字，所以清單中的終端機不提供這類操作。iTerm2 是例外：它忽略取代範圍，但會把插入的文字原樣送到終端機，所以改送對應數量的 `DEL` 字元。送出後重選需要可靠的游標前文字，而且不能有選取範圍，因此這些終端機與 iTerm2 都不提供。

來源：[platforms/macos/Sources/InputController.mm:946-1014]() [platforms/macos/Sources/InputController.mm:1164-1206]()

## 候選字視窗與定位

候選字、組字預覽與 Tab 提示各有一個 `PKCandidatePanel`，由所有工作階段共用。視窗使用不搶焦點的 `NSPanel`，層級高於彈出式選單。外觀可以是深色、淺色、跟隨系統，在 macOS 26 以上還可選擇 Liquid Glass。尺寸設為自動時依輸入欄位的文字大小縮放，限制在 0.8 至 1.25 倍；開啟「獨立輸入視窗」時，預覽視窗改依「獨立輸入視窗縮放比例」獨立縮放，不受候選視窗大小影響。

定位依序嘗試以下來源：

1. `firstRectForCharacterRange:` 回報的游標位置，或前一個字的右緣。
2. 行內字元的位置資訊。
3. 往前尋找有位置資訊的字，再依字寬推算。

Electron、Qt 等應用程式可能在按鍵事件結束後才完成版面配置。所以 `scheduleAnchorRefresh` 會在 24 毫秒後重新查詢，並以修訂編號捨棄過期結果，避免移動其他輸入欄位的視窗。

VS Code 的終端機、Teams 與 LINE 等應用程式在選字時可能回報錯誤的位置。因此插入點在組字開頭時，更新候選字會讓視窗留在上次確認的位置，再查詢兩次，第二次才移動。連續按住方向鍵時，只要連續兩個按鍵查到相同的位置就移動。

來源：[platforms/macos/Sources/CandidatePanel.mm:90-122]() [platforms/macos/Sources/CandidatePanel.mm:791-802]() [platforms/macos/Sources/InputController.mm:1016-1114]() [platforms/macos/Sources/InputController.mm:1212-1342]()

## Tab 事件攔截

Chromium 類應用程式即使在輸入法處理 Tab 後，仍可能收到同一個按鍵。`TabEventTap` 以系統層級的事件攔截處理這個問題，預設關閉，且需要輔助使用權限。

攔截函式只檢查記憶體中的狀態，並把實際工作排到主佇列，避免阻塞系統的按鍵傳遞。引擎最後沒有使用該次 Tab 時，程式會送出帶有標記的合成按鍵，讓應用程式照常收到。

來源：[platforms/macos/Sources/InputController.mm:460-489]() [platforms/macos/Sources/InputController.mm:608-684]() [platforms/macos/Sources/SettingsWindow.mm:672-677]()

## 沙盒與行程間通訊

輸入法沒有網路權限，權限檔只開放共用偏好設定、個人資料資料夾、讀取設定 App、註冊 IMK 連線名稱與麥克風。

```mermaid
flowchart TD
  S["Project Key 設定"] -->|"寫入"| P["共用偏好設定"]
  S -->|"寫入"| D["個人資料資料夾"]
  S -->|"分散式通知"| I["ProjectKey 輸入法"]
  P -->|"讀取"| I
  D -->|"讀寫"| I
  I -->|"XPC"| U["更新檢查服務"]
  I -->|"標準輸入輸出管道"| V["ProjectKeySpeech"]
```

任何程式都能發送分散式通知，所以通知本身不視為授權。收到清除紀錄的通知時，輸入法先確認 `personal.txt` 已不存在；收到儲存空間可用的通知時，也只以不顯示提示的方式重試鑰匙圈。

來源：[platforms/macos/Resources/ProjectKey.entitlements:5-29]() [platforms/macos/Sources/InputController.mm:737-758]() [platforms/macos/Sources/InputController.mm:327-362]() [platforms/macos/Sources/SettingsWindow.h:96-109]()

## 建置、安裝與更新

`build.sh` 收錄引擎資料夾內的所有 `.cpp`，編譯引擎與兩個 App，將可用的模型放入套件，並由內而外簽章。`install.sh` 先把新版本複製到目的地旁的暫存位置，再替換舊版，避免系統啟動只複製到一半的套件。`package.sh` 產生安裝到使用者家目錄的 `.pkg`，不需要管理員密碼。

輸入法在沙盒內無法更新系統的輸入來源快取，所以註冊交給 `ProjectKeyRegister`。它依序處理：

1. 註冊後檢查全域的 `IntlDataCache` 是否已列出 Project Key。沒有就間隔 150 毫秒重新註冊，最多檢查三次。
2. 清除各沙盒 App 內尚未列出 Project Key 的舊快取。
3. 檢查系統保存的輸入法選單清單。Project Key 已啟用卻不在清單中時，清除清單並重建，再通知系統重新讀取。

第 3 步處理升級時輸入法從選單消失的情況：舊套件移除、新套件就位之前，系統可能剛好重建清單。系統也可能在輔助程式結束後才重建，因此輸入法啟動後的 12 秒內，`PKUIOrderPasteboardGuard` 會監看通知並定時檢查，最多修復四次。輸入法在沙盒內執行，只清除清單並通知系統，不自行重建。

相依套件與模型的準備方式見[從原始碼建置](build.md)。

輸入法啟動時與之後每 24 小時檢查一次新版本，可在設定中關閉。更新服務的介面不接受呼叫端提供的網址或路徑，並驗證版本格式、下載網址、SHA-256 與檔案大小欄位。結果用於輸入法選單中的更新項目。實際更新由設定 App 進行：它把 `.pkg` 下載到自己的快取資料夾，核對 SHA-256 後交給系統的安裝程式。發行流程見[發行與更新](release.md)。

來源：[platforms/macos/build.sh:31-41]() [platforms/macos/build.sh:75-110]() [platforms/macos/install.sh:10-35]() [platforms/macos/package.sh:1-5]() [platforms/macos/Sources/InputSourceRegistration.h:261-319]() [platforms/macos/Sources/InputSourceRegistration.h:379-443]() [platforms/macos/Sources/UIOrderPasteboardGuard.h:1-70]() [platforms/macos/Sources/UIOrderPasteboardGuard.h:266-320]() [platforms/macos/Sources/main.mm:55-67]() [platforms/macos/Sources/InputController.mm:427-435]() [platforms/macos/Sources/InputController.mm:2176-2180]() [platforms/macos/Sources/Updater/main.m:45-56]() [platforms/macos/Sources/SettingsForm.swift:2561-2583]()
