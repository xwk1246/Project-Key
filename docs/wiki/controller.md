# 控制器與按鍵處理

`Controller` 是平台與組字引擎之間的狀態機：每個按鍵都從 `handleKey` 進入，由它決定交給引擎、操作候選視窗、切換模式，或放行給應用程式。

## 職責與檔案

類別宣告集中在 `Controller.h`，實作依主題分成六個檔案。

| 檔案 | 內容 |
|---|---|
| `Controller.cpp` | 建立引擎、按鍵分派、重排的等待與捨棄、送出 |
| `ComposingKeys.cpp` | 候選尚未開啟時的按鍵：空白鍵、`Enter`、游標移動，以及各種字元 |
| `ModeSwitch.cpp` | 中英日模式、英文模式的按鍵、`Tab` 轉換、全半形與繁簡切換 |
| `GameMode.cpp` | 遊戲模式的狀態與聊天鍵，由 `Controller` 持有 |
| `CandidateGrid.cpp` | 候選視窗的操作、選字、自訂詞與排除詞 |
| `Display.cpp` | 把引擎狀態轉成 `Composition` 與 `PanelContent` |

macOS、Linux 與 iOS 的按鍵先經過 `InPlaceReview`，由它決定交給送出後重選或 `handleKey`，見[候選字、顯示與送出後重選](candidates.md)。平台除了 `handleKey`，還會呼叫幾個專用入口：`handleShift`、`handleCapsLock` 與 `setOpen` 處理模式鍵，`clickCandidate`、`toggleGrid` 與 `scrollCandidates` 處理滑鼠，`deactivate` 與 `reset` 處理焦點離開，`setPersonalEnabled` 讓敏感欄位停用學習。

來源：[core/engine/controller/Controller.h:1-56]() [core/engine/controller/Controller.h:98-134]() [core/engine/controller/Controller.h:178-192]() [core/engine/controller/InPlaceReview.h:13-29]()

## 類別關係

`Controller` 擁有自己的組字引擎、語音輸入狀態機與送出後重選的紀錄；`Environment` 與 `Client` 由平台建立，它只保存參考。實心菱形表示擁有，空心菱形表示共用。

```mermaid
classDiagram
  class Controller {
    +handleKey(event) bool
    +handleShift(down, key)
    +refine()
    -makeMandarin() IComposer
    -refresh()
  }
  class Client {
    <<interface>>
    +insertText(text)*
    +setComposition(composition)*
    +showPanel(content)*
    +textBeforeCaret()* string
  }
  class Environment {
    <<struct>>
    +lm Lexicon
    +sentences SentenceModel
    +userChoices UserChoices
    +personal PersonalModel
    +settings Settings
    +englishMode bool
  }
  class IComposer {
    <<interface>>
  }
  class RefineCoordinator {
    +setPost(post)
    +submit(job, ready) uint64
    +cancelAndWait()
    +deliver()
  }
  class InPlaceReview {
    -controller_ Controller
    -client_ Client
  }
  class DictationController {
    -state_ DictationState
  }
  class CommitReview {
    -targets_ ReviewTarget[]
  }
  InPlaceReview --> Controller
  InPlaceReview --> Client
  Controller *-- IComposer
  Controller *-- DictationController
  Controller *-- "0..1" CommitReview
  Controller --> Client
  Controller --> Environment
  Environment o-- RefineCoordinator
```

來源：[core/engine/controller/Controller.h:32-48]() [core/engine/controller/Controller.h:454-464]() [core/engine/controller/Environment.h:65-165]() [core/engine/controller/RefineCoordinator.h:26-97]() [core/engine/controller/GameMode.h:17-64]() [core/engine/controller/InPlaceReview.h:96-98]() [core/engine/controller/DictationController.h:51-52]() [core/engine/controller/CommitReview.h:109-115]()

## 建立組字引擎

組字為空時，下一個按鍵會先呼叫 `makeComposer`。它讀取鍵盤配置與各項開關，重新檢查自訂詞與學習檔案是否變更，然後把影響引擎行為的條件收進 `ComposerSpec`。若規格與上次相同就沿用原引擎，否則丟棄並重建。因此影響引擎的設定變更只在組字為空時生效，正在輸入的句子不會中途換規則。

幾項開關互斥：ㄅ半模式會關閉簡拼、省略聲調與中英混打，簡拼開啟時省略聲調無效。編號 0 到 4 的鍵盤配置使用注音引擎，5 以上使用拼音引擎；日文模式則優先於兩者。各引擎取得的學習資料也不同：拼音使用自己的選字紀錄，日文不使用中文的個人字元模型。

```mermaid
flowchart TD
  K["組字為空時的按鍵"] --> M["makeComposer()"]
  M --> R["重新載入變更過的自訂詞與學習檔"]
  R --> S{"ComposerSpec 是否相同"}
  S -->|"相同"| U["沿用現有引擎"]
  S -->|"不同"| D["捨棄本控制器的重排"]
  D --> J{"日文模式"}
  J -->|"是"| JC["JapaneseComposer"]
  J -->|"否"| L{"鍵盤配置"}
  L -->|"0 到 4"| Z["ZhuyinComposer"]
  L -->|"5 以上"| P["PinyinComposer"]
```

來源：[core/engine/controller/Controller.cpp:126-168]() [core/engine/controller/Controller.cpp:180-211]() [core/engine/controller/Controller.h:506-523]() [core/engine/controller/Environment.h:254-264]()

## 按鍵分派順序

`handleKey` 是外層：結束上一次的送出後重選、累計打字統計、結束 Shift 連按的輪替，並設定這個鍵可以等待重排的期限，然後呼叫 `handleKeyEvent`。[遊戲模式](input-methods.md#遊戲模式-alpha)停用輸入法時，`handleKey` 只看該鍵是否為聊天鍵，隨即放行。`handleKeyEvent` 把較長的步驟交給 `settleBeforeKey`、`prepareComposer`、`normalizeKey` 與 `typeEnglish`，並依固定順序檢查，前面的條件成立就不再往下。

1. 沒有詞庫時直接回傳未處理，按鍵交給應用程式。
2. 詞庫查詢列（`Ctrl+Shift+;`）開啟時由它接手。
3. 決定上一次重排要捨棄、同步執行或等待結算。
4. 讀音修正清單開啟時由它接手。
5. 組字為空時同步模式並重建引擎。
6. 無聲鍵、大寫鎖定與非美式配置的 Shift 正規化。
7. 帶 `Ctrl`、`Alt` 或 Win 鍵的快捷鍵先送出組字再放行，讓快捷鍵作用在已送出的文字；`Ctrl+Shift+P` 與 Ctrl 標點例外。
8. `Shift+Space` 切換全半形。
9. 英文模式的處理，見[中英混打與模式切換](mixed-input.md)。
10. `Tab` 的語言轉換與日文假名形式。
11. 選字中交給 `handleChoosing`，否則交給 `handleComposing`。

第 6 步的正規化有明確目的：大寫鎖定留著不會讓中文模式打出英文，而 AZERTY 這類需要按 Shift 才能打出數字的配置，Shift 會視為字元的一部分。

來源：[core/engine/controller/Controller.cpp:482-520]() [core/engine/controller/Controller.cpp:662-807]()

## 組字中的按鍵

`handleComposing` 處理沒有開啟候選時的按鍵，再依鍵種交給 `composingSpace`、`composingReturn`、`moveCursor` 或 `typeCharacter` 等函式。同一個鍵的作用會隨讀音是否完成與引擎種類而變。

| 按鍵 | 注音 | 拼音 |
|---|---|---|
| 空白鍵 | 有未完成讀音時補一聲；否則依設定開啟候選、輸入空白、送出整句或不動作 | 首選為英文時送出英文；否則送出整句，或確認編號列中反白的詞 |
| `Tab` | 可轉換語言時轉換，否則送出整句 | 接受英文候選或送出整句 |
| `Enter` | 依畫面送出，未加聲調的音節送出注音；可改設為送出整句 | 送出原始字母；選過字後依畫面送出 |
| `Backspace` | 刪除一個符號或一個音節 | 先還原上一次選字，否則刪除一個字母或已選詞的最後音節 |
| `Esc` | 清除未完成讀音，沒有時清除整個組字 | 清除整個組字 |
| 句尾的 `→`、`↓` | 開啟候選；`→` 會先把尚未結束的數字收尾 | 開啟候選 |
| 數字鍵盤的數字與 `. + - * /` | 直接放進組字，前面的文字仍可修改（ㄅ半除外）；沒有組字時交給應用程式 | 送出組字後輸入該字元 |
| `Shift+←`、`Shift+→` | 選取音節，再按 `Enter` 加入自訂詞 | 相同 |

日文的空白鍵開始變換並開啟候選，細節見[日文引擎](japanese.md)。組字中按到的 `↑`、`PageUp` 與 `PageDown` 會被吃掉，避免應用程式的游標移動。「數字鍵盤選字」開啟時，數字鍵盤的數字改為從打字中的候選列選字。

`Enter` 依畫面送出時，先以 `shownText` 取得目前顯示的文字，再收尾未完成的音節，因為收尾會重新選字，可能改變前面的詞。

一般字元依序嘗試：從打字中的候選列選字、數字鍵盤的字元放進組字、當作讀音鍵、延續數字、開啟符號或表情清單、插入標點；都不適用時才由 `typeItself` 收尾未完成的音節或數字、送出目前組字，再讓該字元自行輸入。ASCII 以外的字元（例如德文鍵盤的 ü）則直接放進組字。

中文模式的 `\` 鍵預設在各種鍵盤配置都輸入「、」；「\ 鍵輸入反斜線」開啟時改為輸入 `\` 本身。組字的第一個讀音鍵會先向平台取得游標前文字，提供給引擎作為解碼前文。

來源：[core/engine/controller/ComposingKeys.cpp:23-64]() [core/engine/controller/ComposingKeys.cpp:84-270]() [core/engine/controller/ComposingKeys.cpp:272-347]() [core/engine/controller/ComposingKeys.cpp:388-454]()

## 送出

送出文字的路徑主要有三條，都會視設定加上中英間空格，並完成學習與清除組字。

- `commit()` 送出引擎目前的文字，用於快捷鍵、切換模式與焦點離開。尚未結束的數字先收尾；只有未完成讀音時不送出任何文字，但仍結束組字。
- `commitSentence()` 先收尾未加聲調的音節並結算重排，再送出整句，未能成字的讀音會附在最後。
- `commitText()` 送出指定文字，並在條件符合時改走可重選的送出流程。

三者都先清除組字，才呼叫平台的 `insertText`。平台可能在該呼叫中同步重設或停用控制器，先清除可避免同一段文字送出兩次。

拼音可設定組字音節上限。超過時 `commitOverflow` 只送出最前面的完整詞，後面的音節繼續組字；這段文字要等整句確認後才用於學習。

學習由 `learn` 更新個人字元模型，日文、未啟用記憶選字或敏感欄位都會略過。簡體輸出不在這一層處理：`Controller` 內部一律使用繁體，`SimplifiedClient` 包在平台的 `Client` 外，只在輸出時轉換。

來源：[core/engine/controller/Controller.cpp:213-219]() [core/engine/controller/Controller.cpp:905-986]() [core/engine/controller/Environment.h:319-345]()

## 重排與按鍵延遲

整句模型的重排比一次按鍵慢，控制器依按鍵種類決定是否等待。繼續輸入讀音、刪除與移動游標的鍵不需要重排結果，直接丟棄舊工作；會送出文字或開啟候選的鍵則會先呼叫 `settleRefine` 等待結果。`↓` 與 `→` 在決定要列出哪個詞之前就先等待，因為重排可能改變詞的起點。

```mermaid
stateDiagram-v2
  state "已顯示解碼結果" as Shown
  state "背景重排中" as Running
  state "已套用重排" as Applied
  [*] --> Shown: 讀音鍵
  Shown --> Running: refine
  Running --> Shown: 新的讀音鍵或刪除，捨棄工作
  Running --> Applied: deliver 或 settleRefine
  Running --> Shown: 逾時，維持原文字
  Applied --> Shown: 新的讀音鍵
```

等待上限是每個鍵合計 30 毫秒，逾時就照目前畫面送出，之後也不再顯示遲到的結果。前端若呼叫 `requireSettledRefine`，會在這之後再等最多 500 毫秒，讓送出的文字盡量是重排後的結果。候選視窗開啟時不套用重排，避免清單在使用者眼前改變。

前端若在呼叫 `setDeferredRerank` 之前設定了背景重排的 `post`，注音未完成的音節也會納入重排，前面的詞不會因為開始輸入下一個音節而退回未重排的結果。背景執行緒本身的規則見[核心引擎架構](engine.md)。

來源：[core/engine/controller/Controller.cpp:32-59]() [core/engine/controller/Controller.cpp:542-604]() [core/engine/controller/Controller.cpp:650-678]() [core/engine/controller/ComposingKeys.cpp:168-174]() [core/engine/controller/ComposingKeys.cpp:247-252]() [core/engine/controller/Controller.h:135-168]()

## 讓應用程式保持一致

控制器有幾個處理是為了不假設應用程式的狀態。`recentText_` 記住最近送出的文字，在平台無法讀取游標前內容時充當前文；放行給應用程式的鍵會清除它，因為游標可能已經移動；平台讀不到前文且開啟中英間加空格時，只另外記下最後一個字元，供判斷是否需要空格。`handleKey` 的回傳值為假時，平台必須讓應用程式處理該鍵；在應用程式收不到退回按鍵的平台（`appTypesUnhandledKeys` 為假），組字中的這類字元由控制器自己插入。

焦點離開時，`deactivate` 送出組字並寫入統計與學習資料；`reset` 則放棄目前狀態。

來源：[core/engine/controller/Controller.cpp:314-401]() [core/engine/controller/Controller.cpp:801-807]() [core/engine/controller/ComposingKeys.cpp:272-284]() [core/engine/controller/ComposingKeys.cpp:406-412]()
