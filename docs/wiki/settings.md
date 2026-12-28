# 設定與儲存

設定的名稱與預設值由引擎定義，各平台負責保存與顯示；個人詞庫與學習紀錄則使用另一套共用的檔案格式。

## 共用設定定義

`Setting` 列舉所有共用設定，`Settings` 類別提供讀寫介面。平台實作 `stored()` 與 `set()`，讀不到值時由 `get()` 補上 `DefaultValue()`。因此「未設定」與「設為預設值」是不同狀態，部分設定會利用這個差異。

```mermaid
flowchart TD
  A["Settings::get"] --> B["平台的 stored"]
  B --> C{"是否有保存值"}
  C -->|"有"| D["保存值"]
  C -->|"沒有"| E["Settings::DefaultValue"]
  D --> F["Controller"]
  E --> F
```

設定值都是整數，開關以 0 與 1 表示。自訂選字鍵是文字，因此另有 `customSelectionKeys()`；內容必須是九個不重複的英文字母或數字，不符合時改用數字鍵。

一項設定的定義與使用分開。以 `BackslashKey`（「\ 鍵輸入反斜線」）為例，名稱與預設值 0 在 `Settings.cpp`，按鍵行為在 `ComposingKeys.cpp`：中文模式下，關閉時 `\` 鍵輸入「、」，開啟時輸入反斜線。各桌面設定介面只負責顯示開關，並在沒有啟用中文時停用它；iOS 的設定表單沒有這一項。

少數預設值依平台慣例而不同：

| 設定 | Windows | macOS | Linux |
| --- | --- | --- | --- |
| `ControlPunctuation` | 1 | 0 | 1 |
| `WheelScroll` | 0 | 1 | 1 |
| `Appearance`（自動） | 5 | 3 | 3 |

macOS 另將 `CandidatePosition` 的預設值改為 1；iOS 固定使用 1，並預設開啟 `Abbreviated`。

來源：[core/engine/common/Settings.h:118-193]() [core/engine/common/Settings.cpp:7-86]() [platforms/macos/Sources/SettingsWindow.mm:652-683]() [core/engine/controller/ComposingKeys.cpp:302-317]() [platforms/ios/Keyboard/KeyboardViewController.mm:66-77]()

## 設定介面的一致性

各平台使用自己的介面技術，但下列四類內容由工具產生，避免分別維護：

| 工具 | 來源 | 產出 |
| --- | --- | --- |
| `tools/settings-rules.py` | `RULES` | 設定之間的顯示條件，寫入 macOS、Linux 與兩套 Windows 設定介面 |
| `tools/settings-search.py` | `SettingsForm.swift` 的設定列 | macOS 設定搜尋所用的清單 |
| `tools/ui/generate.py` | `messages.txt` | 繁體中文、簡體中文、英文與日文介面文字 |
| `tools/licenses.py` | `THIRD_PARTY_NOTICES.md` 與 `LICENSE` | 「關於」頁的授權內容，寫入 `core/data/licenses.json` |

例如 `canOmitTones` 表示有注音整句輸入且未開啟簡拼，四個介面取得相同的判斷式。CI 執行 `settings-rules.py --check`，除了確認產出內容，也比對 Windows 與 iOS 介面的預設值是否與 `Settings.cpp` 一致；`settings-search.py --check` 確認 macOS 清單沒有過期。

授權頁的內容隨程式安裝，不需連線。修改 `THIRD_PARTY_NOTICES.md` 後執行 `tools/licenses.py`；遇到不支援的 Markdown 寫法、缺漏的欄位，或版本與 `MCBOPOMOFO_COMMIT` 等版本檔不一致時，工具會指出行號並停止。CI 以 `licenses.py --check` 確認 `licenses.json` 沒有過期。

簡體中文由 `uconv` 轉換後再依序套用用語對照。產生器會拒絕空白譯文與 `%s` 數量不一致的項目。

來源：[tools/settings-rules.py:9-48]() [tools/settings-rules.py:90-131]() [tools/ui/generate.py:1-10]() [tools/ui/generate.py:38-72]() [tools/settings-search.py:1-20]() [.github/workflows/ci.yml:120-121]()

## 設定搜尋

macOS、兩套 Windows 與兩套 Linux 設定視窗都可搜尋設定。視窗把每項設定寫成一行，依序是標題、頁面、群組、說明與選項，以 tab 分隔，內容使用繁體中文原文；`FindSettings()` 傳回符合的行號，最相符的在前。視窗再略去目前隱藏的設定並顯示結果。

```mermaid
flowchart TD
  A["設定視窗的設定清單"] --> C["FindSettings()"]
  B["查詢文字"] --> C
  D["介面文字的四種語言"] --> C
  E["SettingsSearchTerms.h 的各地說法"] --> C
  C --> F{"有逐字符合的設定"}
  F -->|"有"| G["只列逐字符合"]
  F -->|"沒有"| H["列出近似符合"]
```

比對規則集中在 `SettingsSearch.h`：

- 先統一全形與半形、大小寫、平假名與片假名及常見異體字，並略去空白與標點。
- 每段文字都以繁體中文、簡體中文、英文與日文比對，與目前的介面語言無關。
- 查詢依空白、標點、「的」與「の」拆詞，每個詞都必須出現在同一項設定中。
- 標題的分數高於各地說法，各地說法高於頁面、群組、說明與選項。
- 近似符合以編輯距離計算，容許的差異依詞長增加，純數字不容許差異。

GTK、Qt 與 WinUI 3 視窗在翻譯介面前走訪元件取得清單，Windows 10 視窗在建立設定時登記，macOS 使用產生的清單。`SettingsSearchTerms.h` 以標題中的一段文字對應設定，說法只供搜尋，不顯示在介面；`RowsTest` 會檢查每一列都對得到現有的介面文字。

來源：[core/engine/common/SettingsSearch.h:26-58]() [core/engine/common/SettingsSearch.h:72-137]() [core/engine/common/SettingsSearch.h:149-252]() [core/engine/common/SettingsSearchTerms.h:1-15]() [platforms/linux/Settings/GtkSearch.cpp:22-85]() [platforms/macos/Sources/SettingsForm.swift:554-571]() [platforms/linux/Settings/RowsTest.cpp:477-485]()

## 偏好設定的位置

| 平台 | 位置 | 格式 |
| --- | --- | --- |
| Windows | `HKEY_CURRENT_USER\Software\ProjectKey` | `DWORD`，自訂選字鍵為文字 |
| macOS | `org.projectkey.SharedSettings` | `NSUserDefaults` 網域 |
| Linux | Fcitx5 設定目錄的 `conf/projectkey.conf` | INI |
| iOS | `group.org.projectkey.ios` App Group | `UserDefaults` |

macOS 的輸入法與設定 App 位於不同沙盒，因此使用共用網域。輸入法第一次啟動新版時，會複製舊容器中的設定，但不覆寫新網域已有的值。

Linux 的介面語言獨立保存在 `$XDG_CONFIG_HOME/projectkey/interface-language`。寫入時先建立暫存檔再改名，其他視窗不會讀到一半的內容。

來源：[platforms/windows/Sources/Server/RegistrySettings.h:22-119]() [platforms/macos/Sources/SettingsWindow.mm:109-131]() [platforms/linux/Sources/ProjectKey.cpp:382-394]() [platforms/linux/Settings/Messages.h:11-37]() [platforms/ios/project.yml:13-14]()

## 設定變更的生效方式

設定介面寫入後，各平台以不同方式讓引擎看到新值：

- **Windows**：伺服器快取登錄值，並以 `RegNotifyChangeKeyValue` 在變更時清除快取，按鍵期間不必重複開啟登錄機碼。
- **macOS**：每次讀取都查詢共用的 `NSUserDefaults`。
- **Linux**：設定視窗透過 Fcitx5 的 `SetConfig` 一次傳送一個設定，附加元件合併後寫入檔案。
- **iOS**：從 App Group 讀取，鍵盤出現時更新版面相關設定。

引擎在 `makeComposer()` 將影響組字的設定整理成 `ComposerSpec`。規格改變時才重建組字物件；相同時保留原物件。選字與顯示相關的設定則在使用時直接讀取。

需要立即處理的動作另有通知。Windows 使用具名管道，macOS 使用分散式通知，Linux 使用 `/projectkey` D-Bus 物件的 `ClearChoices`、`ResetSettings`、`ReloadModels` 與 `RefreshLanguage`。

來源：[platforms/windows/Sources/Server/RegistrySettings.h:52-119]() [platforms/macos/Sources/InputController.mm:144-162]() [platforms/windows/Sources/Server/Server.cpp:510-520]() [platforms/macos/Sources/SettingsWindow.h:96-107]() [platforms/linux/Settings/QtShared.cpp:18-32]() [platforms/linux/Sources/ProjectKey.cpp:1215-1246]() [platforms/linux/Sources/ProjectKey.cpp:1447-1457]() [core/engine/controller/Controller.cpp:126-168]()

## 個人資料檔案

| 平台 | 預設資料夾 |
| --- | --- |
| Windows | `%LOCALAPPDATA%\Project Key` |
| macOS | `~/Library/Application Support/ProjectKey` |
| Linux | `$XDG_DATA_HOME/projectkey`，未設定時為 `~/.local/share/projectkey` |
| iOS | 鍵盤擴充容器的 Application Support |

Windows 與 macOS 可用 `PROJECTKEY_DATA_DIR` 改變資料夾。

| 檔案 | 內容 |
| --- | --- |
| `phrases.txt`、`exclude-phrases.txt` | 中文自訂詞與排除詞 |
| `japanese-phrases.txt`、`japanese-exclude-phrases.txt` | 日文自訂詞與排除詞 |
| `choices.txt`、`pinyin-choices.txt` | 注音與日文、拼音的選字紀錄 |
| `personal.txt` | 已送出文字的連續三字統計 |
| `typing-stats.txt` | 各鍵次數與最近七天的彙總數字 |

打字統計預設關閉，介面只接受實體鍵位置與字數，不保存文字或按鍵順序。學習方式見[個人化與學習紀錄](personalization.md)。

來源：[platforms/windows/Sources/Server/Server.cpp:87-95]() [platforms/macos/Sources/SettingsWindow.mm:157-163]() [platforms/linux/Settings/Rows.h:85-90]() [core/engine/common/LearningFile.h:139-150]() [core/engine/common/TypingStats.h:17-56]()

## 加密與金鑰

| 平台 | 加密方式 | 金鑰 | 檔案開頭 |
| --- | --- | --- | --- |
| Windows | DPAPI | 由 Windows 帳戶保護 | `PK-DPAPI-1` |
| macOS | AES-256-GCM | 登入鑰匙圈 | `PK-AESGCM-1` |
| Linux | AES-256-GCM | Secret Service | `PK-AESGCM-1` |
| iOS | 未加密 | 無 | 無 |

共用層在 macOS 與 Linux 透過 `codec` 函式指標加解密，由輸入法與設定程式在存取檔案前設定。iOS 沒有設定此指標，因此保存明文。`PRIVACY.md` 的加密說明只涵蓋桌面版，與程式碼相符，但沒有列出 iOS 的明文儲存。

macOS 的檔案讀寫不會呼叫鑰匙圈或等待授權視窗；金鑰由背景工作預先取得，打字不會因密碼提示停住。若資料夾中已有加密檔但找不到金鑰，程式不會建立新金鑰，以免舊檔永久無法讀取。

來源：[core/engine/common/LearningFile.h:24-35]() [core/engine/common/LearningFile.h:69-87]() [platforms/macos/Sources/Storage.swift:31-98]() [platforms/macos/Sources/SettingsWindow.mm:316-341]() [platforms/linux/Sources/Storage.cpp:12-76]() [PRIVACY.md:40-54]()

## 寫入、遷移與衝突

```mermaid
flowchart TD
  A["讀取檔案"] --> B{"檔案開頭"}
  B -->|"目前格式"| C["解密"]
  B -->|"舊版明文"| D["檢查格式並加密"]
  B -->|"其他加密格式"| E["回報錯誤，保留原檔"]
  C -->|"失敗"| E
  D -->|"失敗"| E
  C -->|"成功"| F["交給引擎"]
  D -->|"成功"| F
```

桌面版儲存學習紀錄前會再次讀取目的檔案，無法解密時停止寫入，避免覆蓋其他帳戶或遺失金鑰的資料。`SavePrivateFile()` 在同一個檔案系統建立隨機名稱的暫存資料夾，寫入成功後才改名取代原檔。macOS、Linux 與 iOS 的暫存資料夾和檔案分別限制為 `0700` 與 `0600`。

詞彙編輯視窗可能與輸入法同時修改檔案。`UpdatePhrases()` 在跨行程鎖定下比較開啟時的內容，檔案已改變時回報衝突，不直接覆寫。

來源：[core/engine/common/LearningFile.h:91-136]() [core/engine/common/LearningFile.h:152-184]() [core/engine/common/LearningFile.h:195-209]() [core/engine/common/PrivateFile.h:18-75]()

## 檔案變更的偵測

`FileStamp()` 以修改時間、大小與檔案識別碼判斷版本。`makeComposer()` 在建立或檢查組字物件時重新比對詞彙與學習檔案，只有版本改變才載入。詞彙更新會增加 `userPhrasesVersion`，使組字物件重建並重新查詢。

學習紀錄的連續寫入至少間隔五秒，停用輸入或明確刪除時會立即寫入。若寫入前發現檔案已由其他程式變更，引擎改為載入新內容，不以記憶體中的舊資料覆蓋。

來源：[core/engine/controller/Environment.cpp:151-183]() [core/engine/controller/Environment.cpp:206-229]() [core/engine/controller/LearningStore.h:7-56]() [core/engine/controller/Controller.cpp:141-149]()
