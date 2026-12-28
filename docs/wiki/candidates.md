# 候選字、顯示與送出後重選

候選清單由組字引擎產生，排列、選取、分頁與顯示則由 `Controller` 負責，平台只畫出 `PanelContent` 的內容。

## 兩種候選列

同一個視窗有兩種狀態。打字中的候選列只是預測：它顯示目前音節或剛輸入的詞可能的字，按鍵仍用於輸入讀音，預設沒有數字標籤。選字中的候選則由使用者開啟，選取列帶有選字鍵標籤，方向鍵改為移動選取位置。

| 項目 | 打字中 | 選字中 |
|---|---|---|
| 內部狀態 | `rowSegment_` 指向一段 | `choosing_` 為真 |
| 顯示範圍 | 第一列 | 選取所在的一列，展開後最多五列 |
| 選字鍵 | 無；數字鍵盤或拼音數字列可依設定選字 | 預設 `1`–`9`，可改為字母或自訂 |
| 表情符號 | 不列入，除非是目前預測的字 | 照常列出 |
| 關閉設定 | `kTypingCandidates` | 無 |

打字中的候選列與展開後第一列使用同一套排列，因此同一個位置代表同一個字。iOS 的候選列一直開啟，走 `candidatesAlwaysOpen` 分支，第一個候選固定是目前顯示的文字。

來源：[core/engine/controller/Display.cpp:423-467]() [core/engine/controller/Display.cpp:134-153]() [core/engine/controller/ComposingKeys.cpp:429-436]() [core/engine/controller/CandidateGrid.cpp:500-520]()

## 開啟候選

`startChoosingAt` 先結算整句重排，確保清單對應最終的句子，再由 `openListAt` 取得候選、排列並標出目前的字。開啟哪一段由 `defaultSegment` 決定，依「候選位置」設定有兩種規則：

- 游標前（macOS 習慣）：選取在游標前結束，或包含游標前那個音節的詞。
- 游標後（Windows 習慣）：選取游標後的詞；游標在句尾且未移動過時，直接跳到第一個可疑的詞，沒有可疑處則選最後一個詞。

`↓` 與句尾的 `→` 在查詢這個位置之前也會先結算重排。組字中還沒有任何詞時（例如簡拼下只按了無法成字的鍵），不開啟清單。

游標落在詞的中間時，只對詞的一部分選字，例如「打字」中間的游標可以只換「打」。拼音沿用逐詞確認的習慣，從第一個尚未選定的詞開始。

```mermaid
flowchart TD
  A["空白鍵、↓ 或點選"] --> B["settleRefine()"]
  B --> C["openListAt()"]
  C --> D["choicesFor() 取得候選"]
  D --> E["預測的字移到最前"]
  E --> F["插入注音或英文候選"]
  F --> G["pack() 依欄數分列"]
  G --> H["refresh() 顯示"]
```

來源：[core/engine/controller/CandidateGrid.cpp:380-429]() [core/engine/controller/ComposingKeys.cpp:168-174]() [core/engine/controller/CandidateGrid.cpp:478-486]() [core/engine/controller/CandidateGrid.cpp:563-641]()

## 候選的排列

引擎回傳的順序大致是詞越長越前面，控制器再做三項調整。

1. 句子預測的字若不是第一個，移到最前，讓打字中的列、選字鍵與展開清單一致。
2. 有英文候選時插入在句首詞的清單中，位置依把握程度而定。
3. 其他情況加入該讀音本身的注音。第一列每欄恰好放一個候選，且注音只佔一欄時，放在第一列最後一格；其他情況接在第一列之後。選到注音會連同其他文字一起送出，因為格狀結構只能存放詞庫裡的詞。

`pack` 依欄數把候選分列。欄數可設為 6 到 9，每個候選佔幾欄由平台量測字寬後回報，長詞會佔多欄。直排時每個候選佔一行，一頁的數量等於欄數。

使用者選了第一列的第二個字後，若立刻重新排序，第一、二個字會對調。`pinnedRow_` 會保留該段原來的順序，只移動選取框；預測改變時才重新排列。

來源：[core/engine/controller/CandidateGrid.cpp:431-455]() [core/engine/controller/CandidateGrid.cpp:488-561]() [core/engine/controller/Controller.h:494-504]()

## 選字中的按鍵

| 按鍵 | 動作 |
|---|---|
| `←`、`→` | 前後移動一個候選 |
| `↓` | 展開清單並移到下一列 |
| `↑` | 上一列；在第一列先收合，再返回組字 |
| 空白鍵、`PageDown` | 收合時換下一列並循環，展開時往下五列 |
| `Enter`、選字鍵 | 選定；拼音的空白鍵也是選定 |
| `Tab`、`Shift+Tab` | 移到下一個或上一個可疑的詞 |
| `Esc` | 收合清單，再按一次關閉 |
| 其他輸入鍵 | 保留目前文字，關閉候選並繼續組字 |

直排時改由 `↑↓` 移動、`←→` 翻頁，且不展開。日文先由 `handleJapaneseConversion` 處理空白鍵、`Tab` 與 `Shift+←/→`，見[日文引擎](japanese.md)。

注音在選字中按 `Shift+Enter` 可修正讀音：引擎列出聲調、相鄰鍵、多打或漏打符號造成的其他讀音與例字，確認後取代該音節。

符號表（`` ` ``）與表情符號表（`~`）也使用同一個清單。開啟時先把清單當作一個符號插入組字，取消時再刪除，因此離開輸入欄位不會留下未選的符號。在符號表中再按標點鍵或大寫字母，會換成該鍵的符號：只有一個時（如 `,` 的「，」）直接輸入；有多個時列出清單，繼續打字會保留反白的符號。

來源：[core/engine/controller/CandidateGrid.cpp:228-376]() [core/engine/controller/CandidateGrid.cpp:165-226]() [core/engine/controller/CandidateGrid.cpp:654-667]() [core/engine/controller/CandidateGrid.cpp:974-978]()

## 選定之後

`pick` 先停止背景重排，因為接下來會寫入學習資料；然後呼叫引擎的 `choose`，若選字紀錄有變動就排定存檔。接著決定下一步：

- ㄅ半模式立即送出。
- 拼音移到下一個未確認的詞；開啟數字選字時，確認最後一個詞就送出整句。
- 其他情況在「選字後移到下一個可疑處」開啟時移到下一個可疑的詞，沒有則關閉候選。
- 日文選了比原範圍短的詞時，接著處理剩下的讀音。

滑鼠點選與觸控走相同的 `pick`。`clickCandidate` 會檢查列與索引範圍，因為 Windows 的點選經由具名管道送達，不能假設數值有效。

來源：[core/engine/controller/CandidateGrid.cpp:814-846]() [core/engine/controller/CandidateGrid.cpp:867-970]()

## 自訂詞、排除與忘記

選字中可以直接修改個人詞庫，資料格式見[個人化與學習紀錄](personalization.md)。

| 操作 | 按鍵 | 結果 |
|---|---|---|
| 加入自訂詞 | `+` | 把選取的候選加入自訂詞檔，並排到最前 |
| 排除候選 | `Delete` 或 `Shift+Backspace` 兩次 | 第一次詢問，第二次寫入排除檔 |
| 復原前兩項 | 緊接著按 `Backspace` | 從檔案移除剛加入的那一行 |
| 忘記學習 | `Alt+Backspace` | 刪除該候選的選字紀錄並立即存檔 |
| 從組字加入 | `Shift+←/→` 選取後按 `Enter` | 至少兩個音節才接受 |

未輸入聲調的讀音不能直接寫入檔案，所以會先由引擎的 `ownReading` 找出該詞的完整讀音；找不到時只發出提示音。近似音候選沒有對應輸入的讀音，也不能加入。

來源：[core/engine/controller/CandidateGrid.cpp:45-75]() [core/engine/controller/CandidateGrid.cpp:669-812]()

## 顯示流程

一般組字與選字的畫面由 `refresh` 更新。它以 `markText` 走訪所有 `Segment`，組出組字文字、游標與可疑標記，再依狀態呼叫 `typingRow`（打字中的列）、`conversionHint`（`Tab` 提示）與 `describeChoice`（選字中的清單）決定候選視窗的內容。`Enter` 使用的 `shownText` 也由 `markText` 產生，因此送出的文字與畫面一致。

- 尚未加聲調的音節在組字中顯示注音；若已能預測，預測的字只出現在候選列與整句預覽，因此 `Enter` 送出的是畫面上的內容。`Enter` 設為送出整句時，組字直接顯示預測的字。
- 拼音的組字顯示字母，整句預覽在未選字時一律顯示。其他輸入方式的預覽依設定為永遠、有可疑處才顯示或關閉。
- 「獨立輸入視窗」開啟時，應用程式只收到一個全形空格作為位置標記，文字只顯示在預覽列。
- `Tab` 可轉換語言時顯示提示，平台支援獨立提示視窗且已有候選列時，兩者並列。

`sameComposition_` 用於背景重排完成後的重繪：文字沒有改變時不再重設組字，候選視窗內容相同時也不重送。

來源：[core/engine/controller/Display.cpp:106-132]() [core/engine/controller/Display.cpp:288-379]() [core/engine/controller/Display.cpp:469-511]() [core/engine/controller/Display.cpp:513-647]() [core/engine/controller/Controller.cpp:555-561]()

## 送出後重選

「送出後重選注音詞」預設關閉。開啟後，注音以 `Enter` 或 `Tab` 送出整句的 10 秒內，按 `Shift+Backspace` 可重選其中的詞；iOS 點選候選字送出的整句也適用，並由候選列上的按鈕開啟重選。這項功能需要核對並取代已在文件中的文字，所以 `Controller` 只提供流程：呼叫端以 `handleReviewableCommit` 傳入一般按鍵，以 `reviewKey` 傳入重選的按鍵，最後用 `finishReview` 回報是否取代。

呼叫端有兩種：

- macOS、Linux 與 iOS 使用 `InPlaceReview`。它位於前端的按鍵、點選與 `Controller` 之間，每次先確認 `textBeforeCaret` 仍以剛送出的文字結尾，且文件沒有選取內容；不符就不處理。確認後只取代從該詞到游標的部分。
- Windows 由文字服務在文件中保留自己的定位點，經具名管道呼叫相同的 `Controller` 方法。

```mermaid
sequenceDiagram
  participant P as InPlaceReview
  participant C as Controller
  participant R as CommitReview
  participant A as Client
  P->>C: handleReviewableCommit(Enter)
  C->>R: 保存原文與各段讀音
  C->>A: insertText(文字)
  P->>C: reviewKey(Shift+Backspace)
  C->>R: 找出最後可重選的詞
  C->>A: showPanel(候選)
  P->>C: reviewKey(Enter)
  C-->>P: 取代後的全文
  P->>C: finishReview(true)
  C->>C: 以最終文字學習
  P->>A: 取代該詞到游標的文字
```

`InPlaceReview` 在取代之前就回報完成，因為應用程式可能在收到文字時結束工作階段，使修正遺失。

只有啟用個人化、不含簡體輸出、拼音、日文與ㄅ半的中文注音組字會被保存，且長度限制為 64 段、64 個讀音、文字 1,024 位元組。候選最多 60 個、每頁 6 個，以 `1` 到 `6` 選定，`PageUp` 與 `PageDown` 換頁（Windows 的文字服務不轉送這兩個鍵），`Ctrl+←/→`（macOS 為 `Option+←/→`）可換到其他詞。學習延後到重選結束才進行，使用者改過的字不會先以錯誤的版本寫入。重選期間若有其他一般按鍵進入 `handleKey`，或切換了模式與繁簡，重選就以未取代結束。

來源：[core/engine/controller/Controller.cpp:221-302]() [core/engine/controller/CommitReview.h:15-75]() [core/engine/controller/ReviewCandidates.h:30-90]() [core/engine/controller/InPlaceReview.h:13-94]() [core/engine/controller/ModeSwitch.cpp:143-161]() [core/engine/common/Settings.cpp:56-59]() [platforms/windows/Sources/Server/Session.cpp:66-77]() [platforms/windows/Sources/TextService/TextService.cpp:881-915]()
