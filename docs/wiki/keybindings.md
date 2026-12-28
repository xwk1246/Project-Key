# 完整按鍵表

本頁列出桌面版與 iOS 鍵盤的按鍵。桌面版以 Windows 與 Linux 的鍵名為主，macOS 不同時另外標示。設定名稱後的預設值適用於新安裝。

## 桌面版（macOS、Windows、Linux）

### 組字中

| 按鍵 | 動作 |
|---|---|
| 注音鍵、聲調鍵 | 輸入注音與聲調。大千的聲調鍵為 `3`、`4`、`6`、`7` |
| 數字鍵盤 `0–9`、`.`、`+ - * /` | 注音：加入組字區。拼音、日文與 ㄅ半模式：先送出組字再輸入 |
| 數字鍵盤 `1–9` | 開啟「數字鍵盤選字」（預設關閉）時，選取輸入時候選列的字並繼續打字 |
| `Space` | 注音：完成一聲音節，沒有未完成的注音時開啟候選。句尾為英文時輸入空格 |
| `Space` | 拼音：送出整句。日文：開啟候選 |
| `↓` | 開啟候選 |
| `→`（游標在句尾） | 開啟候選並移至下一個。句尾有未結束的數字時，先結束數字 |
| `←`、`→`、`Home`、`End` | 移動游標，新輸入的字插入游標處 |
| `Shift+←`、`Shift+→` | 選取音節。選取兩個以上後按 `Enter` 加入自訂詞 |
| `Tab` | 送出整句，未加聲調的音節採用推測的字。按鍵可轉為其他語言時，改為轉換 |
| `Shift+Tab` | `Tab` 用於轉換時送出整句。日文：開啟補全與更正 |
| `Enter` | 注音：送出組字區顯示的內容，最後未加聲調的音節以注音送出 |
| `Enter` | 拼音：送出所打的字母，選過字後送出組字區顯示的內容 |
| `Backspace` | 刪除一個注音、字母、數字或游標前的字 |
| `Delete`（macOS `⌦`） | 刪除游標後的字 |
| `Esc` | 注音：清除未完成的注音，再按一次清除整句。拼音：清除整句 |
| `Ctrl+Shift+P`（macOS `⌃⇧P`） | 開關整句預覽，不適用於拼音 |
| `Ctrl`、`Alt`、`Win`、`Cmd` 的其他組合鍵 | 先送出組字，再交由 App 處理 |

「空白鍵」可改為「輸入空白」「送出整句」或「無動作」，「Enter 鍵」可改為「送出整句」。空白鍵設定只影響注音在沒有未完成音節時的動作。

拼音選過字後，`Backspace` 先取消最近一次選字，其餘情況逐一刪除字母與聲調。

來源：[core/engine/controller/ComposingKeys.cpp:23-142]() [core/engine/controller/ComposingKeys.cpp:177-270]() [core/engine/controller/ComposingKeys.cpp:415-454]() [core/engine/controller/Controller.cpp:771-789]()

### 標點與符號

| 按鍵 | 動作 |
|---|---|
| `Shift` 或 `Ctrl` 加標點鍵 | 輸入中文標點，例如「，」。由「標點組合鍵」決定，macOS 預設 `Shift`，Windows 與 Linux 預設 `Ctrl` |
| `[`、`]` | 輸入 `「`、`」` |
| `\` | 輸入 `、`。開啟「\ 鍵輸入反斜線」（預設關閉）後輸入 `\` |
| `/`（拼音／雙拼） | 輸入 `、`，按 `↓` 可選 `/`、`／`、`÷`（注音維持原鍵位，數字鍵盤維持 `/`） |
| `<`、`>`、`"`（拼音／雙拼） | 輸入 `《`、`》`、配對的 `「` `」`，按 `↓` 可選其他書名號與引號 |
| `` ` `` | 開啟符號表 |
| `~` | 開啟「表情符號表」（預設關閉）時開啟表情符號，否則輸入～ |

各標點的按鍵對照見[輸入方式與組字規則](input-methods.md)。

來源：[core/engine/controller/ComposingKeys.cpp:302-347]() [core/engine/common/Settings.h:79-81]()

### 選字中

| 按鍵 | 動作 |
|---|---|
| `1–9` | 選取目前這一列的字。可用的鍵數依「每列欄數」（6 至 9，預設 6）而定，選字鍵可自訂 |
| `←`、`→` | 移動選取 |
| `↓` | 展開候選格線，並移至下一列的同一欄 |
| `↑` | 上一列。在第一列時收合格線，已收合則返回組字 |
| `Space`、`PageDown` | 下一列，展開時向下 5 列。拼音的 `Space` 為選定候選 |
| `PageUp` | 上一列，展開時向上 5 列 |
| `Enter` | 選定反白的候選 |
| `Tab`、`Shift+Tab` | 移至下一個或上一個可能選錯的詞，不適用於拼音 |
| `Shift+Enter` | 修正讀音，適用於注音 |
| `+` | 將反白的候選加入自訂詞，近似音的候選除外 |
| `Delete` 或 `Shift+Backspace`（macOS `⌦` 或 `⇧⌫`） | 按兩次排除反白的候選 |
| `Alt+Backspace`（macOS `⌥⌫`） | 刪除反白候選的學習紀錄 |
| `Backspace` | 加入或排除詞語後立即按下時復原。拼音取消最近一次選字。其餘情況關閉候選 |
| `Esc` | 收合格線，已收合則返回組字 |

- 注音本身也列在候選中，選取後連同整句送出。
- 「候選字排列」設為「直式」時，`↑`、`↓` 移動選取，`←`、`→` 翻頁，沒有展開的格線。
- 修正讀音時，`↑`、`↓` 切換音節，`←`、`→` 挑選讀音，按 `Enter` 或選字鍵套用，按 `Esc` 返回。直式排列時兩組方向鍵對調。
- 「選完跳到下一個可疑處」（預設開啟）會在選字後移至下一個可能選錯的詞。

來源：[core/engine/controller/CandidateGrid.cpp:165-376]() [core/engine/controller/CandidateGrid.cpp:431-440]() [core/engine/controller/CandidateGrid.cpp:521-546]() [core/engine/common/Settings.h:164-193]()

### 選字位置

「選字起點」決定開啟候選時從哪個詞開始：

- **游標前**（macOS 預設）　列出結尾在游標處的詞。較短的候選取代詞尾的字，例如「打字」之後列出 `ㄗˋ` 的字。
- **游標後**（Windows、Linux 預設）　列出游標後的詞。游標在句尾時，從第一個可能選錯的詞開始。以方向鍵移至句尾時，從最後一個字開始。

來源：[core/engine/controller/CandidateGrid.cpp:380-404]() [core/engine/controller/CandidateGrid.cpp:478-486]() [platforms/macos/Sources/SettingsWindow.mm:652-683]()

### 日文

| 狀態 | 按鍵 | 動作 |
|---|---|---|
| 組字中 | `Space` | 開啟候選 |
| 組字中 | `F6`、`F7`、`F8` | 轉為平假名、全形片假名、半形片假名 |
| 組字中 | `F9`、`F10` | 轉為全形英數、半形英數，適用於羅馬字 |
| 組字中 | `Shift+Tab` | 開啟補全與更正，補全需要至少兩個假名 |
| 選字中 | `Space`、`Shift+Space` | 下一個、上一個候選 |
| 選字中 | `Tab`、`Shift+Tab` | 下一個、上一個文節 |
| 選字中 | `Shift+←`、`Shift+→` | 縮短、延長文節 |
| 選字中 | `Esc` | 返回假名 |
| 送出後 | `Shift+Backspace` | 重新變換剛送出的日文 |

來源：[core/engine/controller/CandidateGrid.cpp:77-133]() [core/engine/engines/japanese/JapaneseComposer.cpp:373-425]() [core/engine/engines/japanese/JapaneseComposer.cpp:582-681]() [core/engine/controller/ModeSwitch.cpp:663-714]()

### 送出後重選

需要開啟「送出後重選注音詞（Shift+Backspace）」（預設關閉），送出後 10 秒內有效。

| 按鍵 | 動作 |
|---|---|
| `Shift+Backspace` | 開啟重選，從最後一個有其他候選的詞開始 |
| `Ctrl+←`、`Ctrl+→`（macOS `⌥←`、`⌥→`） | 切換詞語 |
| 方向鍵 | 移動選取 |
| `PageUp`、`PageDown` | 翻頁，Windows 不提供 |
| `Enter`、`1–6` | 確認替換 |
| `Esc` | 保留原文 |

來源：[core/engine/controller/CommitReview.h:15-107]() [core/engine/controller/ReviewCandidates.h:28-61]() [core/engine/controller/InPlaceReview.h:13-94]()

### 切換與其他功能

| 按鍵 | 動作 |
|---|---|
| 單按 `Shift` | 切換至上次使用的語言，連按時依序輪換已啟用的語言 |
| `Caps Lock` | 開啟「Caps Lock 切換英文」（預設關閉）時切換英文。未開啟時，大寫鎖定不影響中文輸入 |
| `Ctrl+Space` | Windows：切換中文與英文 |
| `Shift+Space` | 切換全形與半形 |
| 右 `Shift`（遊戲中，僅 Windows） | 開始或結束聊天，見[遊戲模式](input-methods.md#遊戲模式-alpha) |
| `Ctrl+Shift+F`（macOS `⌃⇧F`） | 開啟「快捷鍵切換繁簡」（預設關閉）並啟用繁體與簡體時切換繁簡，可自訂 |
| 按住右 `Alt`（macOS 右 `⌥`） | 開啟「語音輸入（Beta）」（預設關閉）並下載模型後錄音，放開後辨識，可自訂 |
| 連按兩下右 `Alt`（macOS 右 `⌥`） | 免持錄音，再按一次結束，按 `Esc` 取消。單次最長 60 秒 |
| `Ctrl+Shift+;` | 已有自訂詞、中文模式且未組字時，以倉頡碼、速成碼或縮寫查詢自訂詞 |
| `Tab`（英文模式） | 將剛輸入的注音或拼音轉回組字，可轉換時顯示預覽 |

錄音超過 30 秒後，按 `Esc` 需要再按一次才會取消。切換語言的 `Shift` 可在「快捷鍵」頁限定為左側或右側。

來源：[core/engine/controller/ModeSwitch.cpp:182-310]() [core/engine/controller/Controller.cpp:702-736]() [core/engine/controller/DictationController.cpp:12-141]() [core/engine/controller/DictationController.h:12-54]() [platforms/linux/Settings/Rows.h:1458-1621]()

### 滑鼠

| 操作 | 動作 |
|---|---|
| 點選候選字 | 選取該字。輸入時的候選列也可點選，選取後可以繼續打字 |
| 點選頁碼或箭頭 | 展開或收合候選格線 |
| 滾輪 | macOS、Linux：捲動候選列，可用「滾輪捲動候選列」關閉 |

來源：[core/engine/controller/CandidateGrid.cpp:830-865]() [platforms/linux/Settings/Rows.h:1458-1621]()

### 朗讀程式

macOS 的「旁白」與 Windows 的「朗讀程式」可以讀出反白的候選字及位置，例如「程式，1/6」。候選視窗開啟與反白改變時都會朗讀，輸入時顯示的候選列不朗讀。

來源：[platforms/macos/Sources/CandidatePanel.mm:1010-1028]() [platforms/windows/Sources/Server/CandidateWindow.cpp:701-727]()

## iOS 鍵盤

iOS 版仍在開發中，尚無可下載的版本。以下為開發版的按鍵行為。

| 狀態 | 按鍵 | 動作 |
|---|---|---|
| 組字中 | 候選列 | 可左右滑動，第一個為目前推測的字詞。點選後連同整句送出 |
| 組字中 | 空白鍵 | 有未加聲調的注音時輸入一聲，否則選定候選並送出整句 |
| 組字中 | 換行 | 送出整句，不換行。最後未加聲調的音節以注音送出 |
| 組字中 | 刪除 | 刪除一個注音、字母或游標前的字，按住可連續刪除 |
| 組字中 | `⌄`、`⌃` | 展開、收合候選格線 |
| 拼音 | 最上排 `1–5` | 輸入聲調 |
| 拼音 | `'`、`;` | `'` 結束音節，`;` 用於雙拼 |
| 沒有輸入時 | 工具列 | 表情符號、GIF、顏文字、快捷設定與隱藏鍵盤 |
| 送出後 | 「重選」 | 開啟「送出後重選注音詞」時重選，以 `‹`、`›` 切換詞語 |
| 任何時候 | 長按注音鍵 | 輸入鍵帽右上角的數字、字母或標點 |
| 任何時候 | 「，」 | 輸入「，」，長按輸入「。」 |
| 任何時候 | `?123` | 切換至數字與符號頁 |
| 任何時候 | `あ`、`ㄅㄆㄇ` | 開啟日文輸入時切換日文與中文 |

- GIF 需要允許「完整取用」。
- 按在按鍵空隙時，算作最近的鍵。較可能出現的下一個注音鍵，觸控範圍最多向外延伸四分之一鍵寬。

來源：[platforms/ios/Keyboard/KeyboardViewController.mm:236-298]() [platforms/ios/Keyboard/KeyboardViewController.mm:1036-1074]() [platforms/ios/Keyboard/KeyboardViewController.mm:1251-1325]() [platforms/ios/Keyboard/KeyboardViewController.mm:1449-1490]()
