# 設定、隱私與本機資料

本頁列出桌面版的各項設定與預設值、設定和個人資料在各平台的存放位置、哪些檔案經過加密，以及學習何時暫停。解除安裝後要刪除剩餘檔案時，請看[解除安裝後移除本機資料](#解除安裝後移除本機資料)。

輸入規則見[輸入方式與組字規則](input-methods.md)，按鍵見[完整按鍵表](keybindings.md)。

## 開啟設定

設定視窗以側邊欄分頁，macOS、Windows 與 Linux 的頁面相同：

| 分類 | 頁面 |
|---|---|
| 語言 | 中文、英文、日文 |
| 共用設定 | 一般設定、遊戲模式（Alpha，僅 Windows）、快捷鍵、語音輸入、組字與選字、外觀與顯示 |
| 個人化 | 詞庫與學習、打字統計 |
| 系統 | 更新、關於 |

側邊欄頂端可搜尋設定名稱、說明與選項。變更立即儲存，多數項目從下一次組字開始生效。目前用不到的項目會停用或隱藏，例如日文輸入關閉時不顯示「日文隱私模式」。「語音輸入」頁只在支援語音的版本出現。

以下各表的預設值適用於三個桌面平台，平台不同時另外註明。

來源：[platforms/linux/Settings/Rows.h:1258-1272]() [platforms/linux/Settings/Rows.h:1472-1619]() [platforms/macos/Sources/SettingsForm.swift:526-531]() [platforms/windows/Settings/MainWindow.xaml:52-96]()

## 語言設定

### 中文

| 設定 | 預設 | 說明 |
|---|---|---|
| 繁體中文、簡體中文 | 繁體開啟、簡體關閉 | 兩者各有「輸入方式」。都開啟時預設輸出簡體，可用選單或快捷鍵切換 |
| 輸入方式 | 注音，大千 | 注音、拼音或雙拼，以及各自的鍵盤排列或方案 |
| ㄅ半模式 | 關閉 | 輸入聲調後逐字選字 |
| 省略聲調 | 關閉 | `ㄕㄉㄜ` 直接成「是的」 |
| 送出後重選注音詞（Shift+Backspace） | 關閉 | 送出後 10 秒內可重選句中的詞 |
| 數字鍵選字 | 關閉 | 拼音與雙拼用數字鍵選字，開啟後無法用數字標聲調 |
| 組字音節上限 | 不限 | 可設 2、4、8、16 或 32 個音節。超過時先送出前面的完整詞 |
| 雙拼顯示按鍵 | 開啟 | 組字區顯示按下的雙拼鍵，不展開為漢語拼音 |
| 簡拼 | 關閉 | `ㄨㄇ` 成「我們」 |
| 近似音 | 關閉 | 一併列出 ㄓ／ㄗ、ㄣ／ㄥ 等相近音的字 |
| 中英混打 | 開啟 | 中文模式直接輸入英文與中英混合詞，如 USB線、CP值、GitHub。關閉後不自動辨識英文 |
| 中英間加空格 | 關閉 | 送出「這台 iPhone」 |

### 英文與日文

| 設定 | 預設 | 說明 |
|---|---|---|
| 啟用（英文） | 開啟 | 關閉後，切換語言時略過英文 |
| Caps Lock 切換英文 | 關閉 | 關閉「單按 Shift 切換語言」時，可輪流切換所有語言 |
| 整段英文優先 | 關閉 | 開頭可當注音時，整段英文排在前面 |
| 日文輸入（Beta） | 關閉 | 可選羅馬字、注音或 JIS かな |
| 日文隱私模式 | 關閉 | 停用日文選字學習、打字統計和再變換 |
| 日文傳統變換 | 關閉 | 先顯示假名，按空白鍵才轉換漢字 |

來源：[platforms/linux/Settings/Rows.h:1472-1507]() [core/engine/common/Settings.cpp:7-86]() [core/engine/controller/Controller.cpp:97-99]() [platforms/linux/Sources/ProjectKey.cpp:176-291]() [platforms/linux/Sources/ProjectKey.cpp:296-393]()

## 共用設定

### 一般設定

| 設定 | 預設 | 說明 |
|---|---|---|
| 介面語言 | 跟隨系統 | 設定、選單和提示的語言，不影響輸入方式 |
| 記住各 App 的輸入狀態 | 關閉 | 切回 App 時恢復輸入語言、繁簡及全半形 |
| 聚焦時顯示輸入模式 | 開啟 | 切換視窗或點入輸入框時顯示 |
| 主體紀元 | 關閉 | 日期候選另列北韓紀年 |

### 遊戲模式（Alpha）

僅 Windows。用法見[遊戲模式](input-methods.md#遊戲模式-alpha)。

| 設定 | 預設 | 說明 |
|---|---|---|
| 遊戲模式（Alpha） | 關閉 | 在遊戲中停用輸入法，僅於聊天時恢復 |
| 遊戲 | 執行過的遊戲 | 每款遊戲可個別關閉、設定聊天鍵或移除，也可加入未自動列出的遊戲 |

### 快捷鍵

| 設定 | 預設 | 說明 |
|---|---|---|
| 單按 Shift 切換語言 | 開啟 | 「切換語言的 Shift」可限定左或右 Shift |
| 快捷鍵切換繁簡 | 關閉 | 繁體中文與簡體中文都啟用時可用，按鍵由「繁簡切換鍵」設定 |
| Shift+Space 切換全形 | 開啟 | 全形時英數與符號打成全形 |
| 標點組合鍵 | macOS 為 Shift，Windows 與 Linux 為 Ctrl | 中文模式下搭配標點鍵輸入中文標點；選 Ctrl 時，注音的 Shift+標點鍵輸入鍵面上的符號 |
| 標點寬度 | 全形 | 中文模式的標點打成全形或半形；選「自訂」可逐個指定 |
| \ 鍵輸入反斜線 | 關閉 | 中文模式的 `\` 鍵輸入 `\`，不輸入「、」 |
| 表情符號表 | 關閉 | 預設以 `~` 開啟，可用「表情符號表鍵」更改 |
| 英文轉中文或日文 | 開啟 | 在英文模式打 `ji3` 後按 Tab 成「我」 |
| 中文或日文轉英文 | 開啟 | 中文或日文模式打的英文按 Tab 還原 |
| 轉換後切換語言 | 開啟 | 按 Tab 轉換後，一併切換到該語言 |
| 防止 Electron 等 App 誤觸 ⇥ | 關閉 | 僅 macOS，需要「輔助使用」權限 |

### 組字與選字

| 設定 | 預設 | 說明 |
|---|---|---|
| 選字起點 | Windows 與 Linux 為游標後，macOS 為游標前 | 開啟選字時先選哪一側的詞 |
| 選完跳到下一個可疑處 | 開啟 | 選字後移到下一個可能選錯的字 |
| 選字鍵 | `123456789` | 另有 `asdfghjkl`、`asdfgzxcvb` 與自訂 |
| 數字鍵盤選字 | 關閉 | 打字時用數字鍵盤選候選列的字 |
| 滾輪捲動候選列 | 開啟 | 在候選視窗上捲動時逐列移動，Windows 不支援 |
| 空白鍵 | 選字 | 可改為輸入空白、送出整句或無動作 |
| Enter 鍵 | 原樣送出 | 可改為送出整句 |
| 加詞後游標 | 移到選取尾端 | 可改為移到句尾或停在原地 |

### 外觀與顯示

| 設定 | 預設 | 說明 |
|---|---|---|
| 輸入時顯示候選字 | 開啟 | 關閉後可按 `↓` 選字 |
| 候選字排列 | 橫式 | 直式一行一個候選字 |
| 每列欄數 | 6 | 6 至 9 |
| 候選列寬度 | 自動 | 固定時每格等寬 |
| 外觀 | 自動 | 跟隨系統深淺色，另有淺色與深色 |
| 主題色 | 青綠 | 藍、紫、粉、橘、綠、石墨、跟隨系統或自訂 |
| 顯示切換提示 | 開啟 | 切換語言、全半形或繁簡時，在游標旁顯示目前的模式 |
| 切換提示色 | 跟隨主題色 | 選項同主題色，另有白 |
| 顯示全半形底色 | 開啟 | 關閉後，浮動提示只顯示語言圖示 |
| 整句預覽：輸入時、選字時 | 關閉 | 可改為永遠或有可疑字時 |
| 獨立輸入視窗 | 關閉 | 整句只顯示在候選視窗，App 內先放一個空白 |
| 獨立輸入視窗縮放比例 | `100%` | 80% 至 200%，僅調整獨立輸入視窗大小，不影響候選字視窗 |

除了自動、淺色與深色，macOS 26 以上另有 Liquid Glass，Windows 另有系統材質，Linux 另有模糊，條件見[外觀、深淺色與模糊](linux-desktop-guide.md)。macOS 還可將候選視窗的「大小」改為自訂，在 70% 至 150% 之間調整比例。

來源：[platforms/linux/Settings/Rows.h:1508-1591]() [core/engine/common/Settings.cpp:7-86]() [platforms/macos/Sources/SettingsForm.swift:1255-1265]() [platforms/macos/Sources/SettingsForm.swift:1351-1430]() [platforms/macos/Sources/SettingsWindow.mm:672-674]() [platforms/linux/Settings/Gtk.cpp:973]()

## 語音輸入（選用）

在「語音輸入」頁開啟「語音輸入（Beta）」，並下載至少一個模型後即可使用。辨識在本機 CPU 執行，錄音不離開裝置。關閉語音輸入時，模型不會留在記憶體。

| 模型 | 大小 | 說明 |
|---|---|---|
| 台灣黑熊 BlackBear-ASR | 約 1.5 GB | OpenFormosa 開發，聽得懂臺灣國語 |
| Qwen3-ASR 0.6B | 約 1 GB | 自動選擇時用於英文與日文 |

只安裝一個模型時，所有模式都使用它。兩個都安裝後才顯示「依輸入模式自動選擇」（預設開啟）與中文、英文、日文的個別選擇。

- **按住說話**：按住語音輸入鍵，放開後輸入文字。預設為右 `Alt`，macOS 為右 `⌥`。
- **持續錄音**：連按兩下開始，再按一下結束並輸入。
- **時間上限**：每次最多 60 秒，最後 10 秒顯示倒數，時間到即開始辨識。
- **取消**：持續錄音時按 `Esc`。錄音超過 30 秒時，須再按一次確認。

辨識前會裁去前後靜音。辨識後會移除句首與分句處的「嗯、呃、欸」。自訂詞與最近自動學得的新詞會提供給本機模型作為提示，在自訂詞的讀音後加 `@nospeech` 可排除該詞。技術細節見[語音輸入](speech.md)。

來源：[platforms/linux/Settings/Rows.h:1540-1554]() [core/engine/controller/DictationController.cpp:12-141]() [core/engine/controller/DictationController.h:18-19]() [core/engine/speech/Dictation.h:37-114]() [core/engine/controller/Environment.cpp:231-252]() [platforms/macos/Sources/InputController.mm:189-215]()

## 詞庫與學習

請在設定的「詞庫與學習」編輯詞庫，不要直接修改資料夾中的檔案，因為檔案經過加密。

### 自訂詞與排除詞

每行寫一個詞，`#` 開頭的行會略過，儲存後於下一次組字生效。

| 寫法 | 效果 |
|---|---|
| `小鍵` | 由輸入法推算讀音 |
| `小鍵 ㄒㄧㄠˇ-ㄐㄧㄢˋ` | 指定注音 |
| `小鍵 xiao3-jian4` | 指定漢語拼音，所有中文輸入方式共用 |
| `小鍵 ㄒㄧㄠˇ-ㄐㄧㄢˋ @zhuyin` | 只用於注音，`@pinyin` 則只用於拼音與雙拼 |
| `小鍵 xiao3-jian4 @nospeech` | 不提供給語音輸入 |
| `東京 dong1-jing1 @ja=とうきょう` | 日文輸入也能以這個讀音找到 |
| `東京 dong1-jing1 @key=tokyo` | 可用縮寫 `tokyo` 查詢 |

音節以 `-` 連接，中間不留空格。注音一聲不標，輕聲 `˙` 放在音節最後。拼音聲調寫成 `1` 到 `5`，省略則不限聲調。標記須放在讀音之後，以空格分隔。

排除詞使用相同的詞與讀音寫法，列出的詞不再成為候選字。選字時按 `Delete` 也會加入排除詞。日文自訂詞與日文排除詞另外編輯，寫法為詞、空格、以 `-` 連接的平假名，例如 `漢字 か-ん-じ`。

### 選字學習

「記住選過的字」預設開啟，會保存下列紀錄：

- **選過的詞**：連同前文、讀音與日期。權重每 14 天減半，最多 4,096 筆。單字需要有上下文才會記錄。
- **自動學得的新詞**：連續逐字選出的二到四個字。
- **三字片段的次數**：來自送出的文字，不保存原句，但片段仍可能包含個人資料。每學習 100,000 組，次數減半。

選字時按 `Alt+Backspace`（macOS `⌥⌫`）可忘記反白的候選字。「學習紀錄」可查看、搜尋、刪除單筆或全部清除。關閉「記住選過的字」會停止使用與新增紀錄，不會刪除既有紀錄。計分方式見[個人化與學習紀錄](personalization.md)。

### 打字統計

「本機打字統計」預設關閉。開啟後保存各鍵累計次數，以及最近 7 個使用日的擊鍵數、送出字數與退格次數，不保存文字或按鍵順序。單鍵提醒預設為 5,000 萬次。「清除統計…」會刪除統計資料。

來源：[platforms/linux/Settings/Rows.h:134-146]() [platforms/linux/Settings/Rows.h:1592-1616]() [core/engine/common/SharedPhrases.h:11-54]() [core/engine/model/UserChoices.h:14-30]() [core/engine/model/PersonalModel.h:1-22]() [core/engine/controller/Controller.cpp:180-219]() [core/engine/common/TypingStats.h:17-56]()

## 更新、診斷與恢復原廠設定

「更新」頁顯示目前版本、選字模型日期與歷史更新紀錄。各平台的更新方式不同：

| 平台 | 程式更新 | 選字模型 |
|---|---|---|
| macOS | 下載 `.pkg`、核對 SHA-256 後開啟安裝程式。以 Homebrew 安裝時，也可複製 `brew` 指令 | 隨程式更新 |
| Windows | 下載 zip、核對 SHA-256 後安裝，需要系統管理員權限 | 可單獨下載 |
| Linux | 下載並核對 `install.sh` 後執行。以 Homebrew 安裝時，執行 `brew upgrade` 與 `projectkey-link` | 可單獨下載 |

「關於 → 自我診斷」產生版本、執行環境、輸入設定與語音模型安裝狀態的報告，不含輸入內容、詞庫、學習紀錄或檔案路徑。報告只在按下「複製診斷資訊」時放入剪貼簿，不會自動傳送。

「關於 → 恢復原廠設定」有兩個選項：

| 選項 | 設定 | 詞庫、學習紀錄與打字統計 | 下載的模型 |
|---|---|---|---|
| 恢復設定 | 改回預設值 | 保留 | 保留 |
| 一併刪除資料 | 改回預設值 | 刪除，無法復原 | 保留 |

來源：[platforms/macos/Sources/SettingsForm.swift:1609-1686]() [platforms/macos/Sources/SettingsForm.swift:1784-1807]() [platforms/macos/Sources/SettingsForm.swift:2561-2583]() [platforms/windows/Settings/MainWindow.Updates.cs:196-233]() [platforms/windows/Settings/MainWindow.xaml.cs:459-490]() [platforms/linux/Settings/Rows.h:404-410]() [platforms/linux/Settings/Rows.h:605-616]() [platforms/linux/Settings/Rows.h:1021-1038]() [platforms/linux/Settings/Diagnostics.h:10-59]() [platforms/macos/Sources/SettingsApp/main.mm:154-166]() [core/engine/controller/Environment.cpp:45-73]()

## 本機資料與檔案位置

「詞庫與學習 → 資料夾」可直接開啟資料夾。

| 平台 | 設定 | 資料夾 |
|---|---|---|
| macOS | 偏好設定網域 `org.projectkey.SharedSettings` | `~/Library/Application Support/ProjectKey/` |
| Windows | 登錄檔 `HKCU\Software\ProjectKey` | `%LOCALAPPDATA%\Project Key\` |
| Linux | `~/.config/fcitx5/conf/projectkey.conf`，介面語言在 `~/.config/projectkey/interface-language` | `~/.local/share/projectkey/` |
| iOS（開發中） | App Group 的偏好設定 | 鍵盤擴充容器的 `Library/Application Support/` |

macOS 與 Windows 可用環境變數 `PROJECTKEY_DATA_DIR` 指定其他資料夾，Linux 沒有這項設定。Linux 若設定了 `XDG_CONFIG_HOME` 或 `XDG_DATA_HOME`，則以其取代 `~/.config` 或 `~/.local/share`。

桌面版資料夾的內容如下。檔案在第一次需要時才建立：

| 名稱 | 內容 | 加密 |
|---|---|---|
| `phrases.txt`、`exclude-phrases.txt` | 中文自訂詞、排除詞 | 是 |
| `japanese-phrases.txt`、`japanese-exclude-phrases.txt` | 日文自訂詞、排除詞 | 是 |
| `choices.txt`、`pinyin-choices.txt` | 注音與日文、拼音的選字紀錄 | 是 |
| `personal.txt` | 三字片段的次數 | 是 |
| `typing-stats.txt` | 打字統計 | 是 |
| `models/` | 下載的選字模型。macOS 只會留下舊版的資料夾，不再載入 | 否 |
| `blackbear/`、`speech/` | 台灣黑熊與 Qwen3-ASR 語音模型 | 否 |
| `welcome-state.txt` | 僅 Linux，上次看過的更新摘要版本 | 否 |
| `.lock` 結尾的檔案 | 鎖定檔，沒有內容。Linux 在下載模型時使用，Windows 在寫入上述個人資料時使用 | 否 |

來源：[platforms/macos/Sources/SettingsWindow.mm:109-163]() [platforms/windows/Sources/Server/Server.cpp:87-95]() [platforms/windows/Settings/MainWindow.xaml.cs:492-497]() [platforms/linux/Settings/Rows.h:85-124]() [platforms/linux/Settings/Rows.h:292-305]() [platforms/linux/Settings/Rows.h:841-877]() [platforms/linux/Settings/Messages.h:11-37]() [core/engine/common/LearningFile.h:138-150]() [platforms/ios/Keyboard/KeyboardViewController.mm:131-145]() [platforms/macos/README.md:49]()

## 檔案加密

桌面版加密上表標示「是」的八個檔案，使用時在記憶體中解密：

| 平台 | 加密方式 | 金鑰 |
|---|---|---|
| Windows | DPAPI，綁定目前的 Windows 帳戶 | 由 Windows 管理 |
| macOS | AES-256-GCM | 登入鑰匙圈中的 `Project Key Local Storage` |
| Linux | AES-256-GCM | Secret Service 鑰匙圈中的 `Project Key`，例如 GNOME Keyring |

下列資料以明文保存：

- 所有設定，包括輸入方式、快捷鍵、麥克風名稱、自訂選字鍵，以及遊戲模式的程式名稱與聊天鍵。
- 下載的模型，以及 Linux 的 `interface-language` 與 `welcome-state.txt`。
- iOS 鍵盤的選字紀錄與三字片段。

輸入法啟動或首次讀取時，會將明文的舊檔轉為加密檔。轉換失敗時，原檔仍為明文。金鑰無法取得或檔案無法解密時，程式保留原檔，也不會以明文儲存新紀錄。macOS 可在「詞庫與學習」按「授權存取鑰匙圈…」重新授權。

加密檔不能只靠複製移到另一台電腦或另一個帳戶。刪除鑰匙圈中的金鑰後，既有的加密檔就無法讀取。加密也不防範以同一帳戶執行、且能取得金鑰的程式。

來源：[core/engine/common/LearningFile.h:23-150]() [platforms/macos/Sources/Storage.swift:49-74]() [platforms/macos/Sources/SettingsWindow.mm:284-341]() [platforms/linux/Sources/Storage.cpp:12-73]() [platforms/macos/Sources/SettingsForm.swift:1519-1527]() [platforms/ios/Keyboard/KeyboardViewController.mm:131-145]()

## 解除安裝後移除本機資料

更新或移除程式都會保留設定與個人資料。以下項目在解除安裝後才刪除；仍要使用 Project Key 時請勿刪除。如果只想清除個人資料，可在解除安裝前使用「一併刪除資料」。

自行指定過 `PROJECTKEY_DATA_DIR` 時，資料在該資料夾，不在下列預設位置。

### Windows

| 位置 | 內容 |
|---|---|
| `%LOCALAPPDATA%\Project Key\` | 詞庫、學習紀錄、統計與模型 |
| `HKCU\Software\ProjectKey` | 設定 |
| `%TEMP%\ProjectKey-update\` | 更新時下載的安裝檔 |
| `%TEMP%\ProjectKey-*.old` | 移除時仍被其他 App 使用的程式檔 |
| `%ProgramData%\Project Key\install.log` | 安裝失敗時的紀錄 |

在 PowerShell 執行：

```powershell
Remove-Item "$env:LOCALAPPDATA\Project Key" -Recurse
Remove-Item 'HKCU:\Software\ProjectKey' -Recurse
```

### macOS

| 位置 | 內容 |
|---|---|
| `~/Library/Application Support/ProjectKey/` | 詞庫、學習紀錄、統計與模型 |
| `org.projectkey.SharedSettings` | 設定 |
| 「鑰匙圈存取」登入鑰匙圈的 `Project Key Local Storage` | 加密金鑰 |
| `~/Library/Containers/org.projectkey.inputmethod.ProjectKey/` | 輸入法的沙盒容器 |
| `~/Library/Containers/org.projectkey.Settings/` | 設定 App 的沙盒容器，含更新時下載的 `.pkg` |
| `~/Library/Input Methods/ProjectKey.app`、`~/Applications/Project Key 設定.app` | 程式。以 Homebrew 移除時已刪除，以 `.pkg` 安裝時須手動刪除 |

在終端機執行，再到「鑰匙圈存取」刪除金鑰，並從 Finder 刪除兩個容器：

```sh
rm -rf ~/Library/Application\ Support/ProjectKey
defaults delete org.projectkey.SharedSettings
```

### Linux

| 位置 | 內容 |
|---|---|
| `~/.local/share/projectkey/` | 詞庫、學習紀錄、統計與模型 |
| `~/.config/fcitx5/conf/projectkey.conf` | 設定 |
| `~/.config/projectkey/` | 介面語言 |
| `~/.cache/projectkey-update.log` | 從設定視窗更新時的紀錄 |
| 桌面鑰匙圈的 `Project Key` | 加密金鑰 |

```sh
rm -rf ~/.local/share/projectkey ~/.config/projectkey
rm -f ~/.config/fcitx5/conf/projectkey.conf ~/.cache/projectkey-update.log
```

金鑰可用 `seahorse`（密碼和金鑰）或 KWalletManager 等鑰匙圈工具刪除。執行期間的鎖定檔與 GNOME 的候選視窗影像存放在 `$XDG_RUNTIME_DIR`，通常在登出後由系統清除。移除指令也會保留 Fcitx5 本身與輸入法框架設定，見 [Linux 桌面整合與進階安裝](linux-desktop-guide.md)。

### iOS（開發中）

刪除 App 時，系統一併刪除鍵盤容器中的紀錄。

來源：[platforms/windows/uninstall.ps1:11-42]() [platforms/windows/Settings/MainWindow.Updates.cs:196-218]() [platforms/windows/install.ps1:30-32]() [platforms/macos/Sources/SettingsWindow.mm:109-163]() [platforms/macos/Sources/Storage.swift:49-54]() [platforms/macos/Resources/SettingsApp/ProjectKeySettings.entitlements]() [platforms/macos/Resources/ProjectKey.entitlements:5-29]() [platforms/macos/Sources/SettingsForm.swift:2561-2573]() [.github/workflows/release.yml:426-446]() [platforms/linux/uninstall.sh:86-99]() [platforms/linux/Settings/Rows.h:379-384]() [platforms/linux/Settings/Messages.h:11-15]() [platforms/linux/Sources/Storage.cpp:14-46]() [platforms/ios/README.md:32]()

## 隱私保護與 App 用語設定

### 學習何時暫停

在下列情況，輸入法不使用、也不新增選字紀錄與三字片段，同時停止打字統計：

| 平台 | 條件 |
|---|---|
| macOS | 系統的安全輸入狀態、無法辨識的 App，以及 1Password、Bitwarden、KeePassXC、Apple 密碼、鑰匙圈存取、LastPass、Dashlane |
| Windows | 沙盒、低完整性或無法辨識的程式，Windows 認證視窗，以及 1Password、Bitwarden、KeePassXC、KeePass、LastPass、Dashlane、Enpass |
| Linux | App 標示為密碼或敏感內容的輸入欄。沒有依 App 名稱判斷的清單 |

在 AppContainer 沙盒中執行的 Windows 市集 App 因此不會使用或新增學習紀錄。Windows 的密碼欄位則由系統隔離，不會交給輸入法。判斷結果取決於系統與 App 提供的資訊，無法涵蓋所有敏感欄位。自訂詞與排除詞不受影響。

「日文隱私模式」在日文模式下停止選字學習、打字統計與再變換，見[英文與日文](#英文與日文)。

### 聊天 App 的用語

macOS 與 Windows 在下列 App 使用偏口語的候選字排序，Linux 沒有這項判斷：Discord、LINE、Slack、Telegram、WhatsApp、Signal、Messenger，macOS 另含「訊息」。輸入法只比對 App 的識別碼或檔名，不讀取對話內容。

來源：[platforms/macos/Sources/InputController.mm:1443-1478]() [platforms/windows/Sources/Server/Server.cpp:352-421]() [platforms/linux/Sources/ProjectKey.cpp:1280-1286]() [core/engine/controller/Controller.cpp:97-119]() [core/engine/controller/Controller.cpp:180-219]() [core/engine/controller/Controller.cpp:451-459]()

## 網路連線

桌面版的按鍵、輸入文字、詞庫、學習紀錄、統計與錄音都不會傳出裝置。程式只在下列情況以 HTTPS 連線到 GitHub 及其下載服務：

| 時機 | 連線內容 |
|---|---|
| 「自動檢查更新」開啟（預設） | 輸入法啟動後與之後每 24 小時，查詢最新版本 |
| 開啟設定視窗 | 查詢最新版本、更新紀錄與可下載的模型。關閉「自動檢查更新」後仍會查詢 |
| 按下更新或下載模型 | 下載檔案並核對 SHA-256 |

GitHub 會收到 IP 位址與請求時間等一般連線資訊。要避免連線，請關閉「自動檢查更新」，並且不開啟設定視窗，或以防火牆封鎖設定程式。

開發中的 iOS 鍵盤只在開啟 GIF 面板且已授予「完整取用」時連線到 GIPHY，傳送的是熱門請求或所選分類的預設關鍵字。完整的資料處理說明見 [PRIVACY.md](https://github.com/KoukeNeko/Project-Key/blob/main/PRIVACY.md)。

來源：[core/engine/common/Update.h:1-15]() [platforms/windows/Sources/Server/Server.cpp:146-161]() [platforms/windows/Settings/MainWindow.xaml.cs:45-50]() [platforms/macos/Sources/SettingsForm.swift:966-977]() [platforms/linux/Settings/Gtk.cpp:1171-1187]() [platforms/linux/Settings/Qt.cpp:1030-1042]() [platforms/linux/Sources/ProjectKey.cpp:902-932]() [platforms/linux/Sources/ProjectKey.cpp:1734-1742]() [platforms/ios/Keyboard/GIFPanel.mm:197-227]()
