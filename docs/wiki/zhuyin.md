# 注音引擎

`ZhuyinComposer` 把注音按鍵組成音節，放進 `ReadingGrid`，再解碼成詞。行內英文的判斷見[中英混打與模式切換](mixed-input.md)。

## 資料結構

程式依責任分成三個檔案：`ZhuyinComposer.cpp` 管理組字，`MixedInput.cpp` 判讀夾在注音中的英文、網域與數字，`ZhuyinModel.h` 是讀音格查詞用的包裝層。

引擎同時保存幾份平行的資料。`grid_` 是 McBopomofo 的讀音格，`meta_` 為每一格記錄原始按鍵與狀態，`typed_` 記錄輸入時的字母，`segments_` 是最近一次解碼的結果。正在輸入的音節放在 `reading_`，按下的鍵則累積在 `pendingKeys_`。

`meta_` 的 `SlotMeta` 是容錯與中英混打的基礎：

| 欄位 | 意義 |
|---|---|
| `rawKeys` | 產生這個音節的按鍵；標點與文字為空，成為重新判讀的邊界 |
| `toned` | 是否已輸入聲調 |
| `overwritten` | 組音過程中是否有符號被後來的鍵取代；在數字格上表示這個數字已確定，不再拼成注音 |
| `locked` | 使用者已選字，不再自動改變 |
| `isMixed`、`mixed` | 這一格是英文或中英混合詞；數字另以每位一格的文字格儲存 |

插入與刪除都經過 `insertReading`、`deleteReadingBeforeCursor` 等函式，讓幾份資料的索引保持一致。鍵盤排列由 `BopomofoKeyboardLayout` 決定，支援大千、倚天、許氏、倚天 26 鍵與 IBM。

來源：[core/engine/engines/zhuyin/ZhuyinComposer.h:1-4]() [core/engine/engines/zhuyin/ZhuyinComposer.h:124-147]() [core/engine/engines/zhuyin/ZhuyinComposer.h:214-226]() [core/engine/controller/Controller.cpp:61-71]() [core/engine/engines/GridComposer.h:74-83]()

## 輸入一個音節

`typeReadingKey` 收到讀音鍵後，把它併入 `reading_`。加上聲調時嘗試把音節插入讀音格；尚未加聲調時則視情況先顯示預測。

```mermaid
flowchart TD
  K["讀音鍵"] --> S{"是否開始新音節"}
  S -->|"是"| E["收尾目前音節"]
  S -->|"否"| M["併入 reading_"]
  E --> M
  M --> T{"已有聲調"}
  T -->|"否"| P["保留為未完成音節"]
  T -->|"是"| I["insertPendingSyllable()"]
  I --> J{"可與前面未加聲調<br/>的音節合併"}
  J -->|"是"| W["取代該音節並解碼"]
  J -->|"否"| G{"詞庫有此讀音"}
  G -->|"有"| W2["插入讀音格並解碼"]
  G -->|"沒有"| F["還原未完成音節，回報無效"]
```

中英混打開啟時，按鍵處理後還會由 `reparseActiveRun` 重新判讀上一個邊界之後的所有按鍵，因此查無讀音的按鍵仍可能成為英文、混合詞或數字的一部分，而不是回報無效。

幾種常見的輸入誤差在這裡吸收：

- 二聲查無讀音時改試三聲；輕聲查無讀音時，若前面已有音節，則以不限聲調的方式插入。
- 前面一、二個音節尚未加聲調時，若能與目前的符號合成有效讀音，`joinPrevious` 會把它們合併成一格，處理打字順序顛倒的情況。簡拼開啟時不合併。
- 空白鍵等於一聲，由 `completeWithFirstTone` 處理。

`backspace` 在音節未完成時刪除一個符號，完成後則刪除整個音節。尚未選定的英文與混合詞一次刪除一個按鍵，數字一次刪除一位。

來源：[core/engine/engines/zhuyin/ZhuyinComposer.cpp:50-161]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:163-203]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:222-298]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:653-730]()

## 簡拼、省略聲調與近似音

三個開關放寬音節的要求，都以「讀音的萬用形式」表示，不另外建立詞庫。

- **簡拼**：單一符號就能代表一個音節。不能延續目前音節的鍵會開始下一個音節。
- **省略聲調**：沒有聲調的音節也能結束。落在已填位置的符號開始新音節，而不是取代原符號。
- **近似音**：同時查詢 ㄓ／ㄗ、ㄔ／ㄘ、ㄕ／ㄙ、ㄣ／ㄥ、ㄢ／ㄤ 互換後的讀音，並扣分以排在原讀音之後。一個讀音的組合超過 16 種時不查變化。

沒有聲調的讀音以結尾的 `*` 儲存，查詢時符合任何聲調。`startsSyllable` 判斷一個鍵是否開始新音節，它會先看併入後的符號是否仍是詞庫有的讀音，避免把一個合法音節拆成兩個。

來源：[core/engine/engines/zhuyin/ZhuyinModel.h:50-109]() [core/engine/engines/zhuyin/ZhuyinModel.h:257-287]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:300-327]() [core/engine/common/Settings.h:18-20]()

## 數字與小數

大千等排列的數字列同時是注音鍵，所以中英混打開啟時，數字與注音一起參加判讀。`addNumberEdges` 為連續的數字與其中的小數點建立數字的邊，再由 `bestPath` 與注音、英文比較分數。這樣 `2026`、`3.14` 與 `192.168.1.1` 都可以直接輸入。

| 按鍵 | 判讀 |
|---|---|
| 兩位以上的數字，拼不成帶聲調的詞 | 數字 |
| 連同聲調拼成一個詞，例如 `284` | 注音「大」，數字列在候選最後 |
| 整段組字都是數字，例如 `5678` | 一個數字，不拆成「值」加 78 |
| 數字後接帶聲調的音節，例如 12 點、125 萬 | 數字留住自己的位數，後面的按鍵拼成字 |
| 簡拼或省略聲調開啟，且數字拼得出音節 | 注音 |

數字的每一位各占一格，讀音是 `_literal_` 加上該位，可以逐位編輯。使用者選了數字、在數字中間插入或刪除，或刪短四位以上的數字後，`keepNumber` 會標記剩下的位數，之後不再改讀成注音。

結尾的 `20` 也可能是還沒加聲調的 ㄉㄢ。Enter、方向鍵、標點與送出都先呼叫 `finishNumber`；簡拼與省略聲調都關閉時，它把這類按鍵定為數字。單獨一個數字鍵後接符號時也視為數字，例如 `8:30`；但該鍵本身能成為字，而後面是逗號、句號、問號等結束子句的標點，或開啟了簡拼、省略聲調時，仍讀成注音。空白鍵先試著與前面的數字鍵拼成一聲音節，不成立才依[中英混打](mixed-input.md)的規則處理。

`10u4` 既是符號順序顛倒的「變」，也是 10 加「億」。`numberOffer` 對這種音節在候選最後列出「數字加後面的字」，選取後拆回數字格與一個音節。

各鍵盤排列的差異另外處理：

- 倚天的 `5` 與 `6` 不是注音鍵。`startsNumber` 讓它們開始一段組字，`continueNumber` 讓它們接在前面的數字之後；接上後若不成數字，就還原原本的內容。
- 許氏與倚天 26 鍵的小數點鍵輸入「。」。前後都是數字時，控制器把它換成小數點。
- 數字鍵盤的數字與運算符號在注音組字期間直接加入組字，不當成注音。

來源：[core/engine/engines/zhuyin/MixedInput.cpp:560-639]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:377-411]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:413-430]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:432-497]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:163-177]() [core/engine/controller/ComposingKeys.cpp:327-332]() [core/engine/controller/ComposingKeys.cpp:437-451]()

## 詞庫包裝層 ZhuyinModel

`ReadingGrid` 透過 `LanguageModel` 介面查詞，引擎在詞庫外包了一層 `ZhuyinModel`。它把不限聲調、簡拼、近似音、使用者學到的新詞與中英混合詞的顯示文字，都轉成讀音格能理解的 unigram，因此讀音格與解碼器不需要知道這些功能。不限聲調與近似音的查詢結果有快取，在組字清空或更換選字紀錄時清除。

學到的新詞以固定分數 -1.0 加入。混合詞使用以 `_mixed_` 開頭的特殊讀音，只對應一個顯示字串，不會進入詞庫。詞庫本身的格式與查詢見[詞庫](lexicon.md)。

來源：[core/engine/engines/zhuyin/ZhuyinModel.h:111-228]() [core/engine/engines/zhuyin/ZhuyinModel.h:230-251]()

## 解碼與背景重排

每次讀音改變後，`walk` 把讀音格轉成 `Lattice` 並交給 `decoder_`，結果更新 `segments_` 與可疑標記。連續輸入多個鍵的 `typeKeys` 會延後到最後才解碼一次，結果相同但較快。

簡拼會把未完成的音節以 `ㄓ*` 這類讀音放進讀音格，句子裡就多了一個猜測的字。重排在背景執行時，`setRerankOpen` 讓這一格也參加重排，前面的詞在輸入下一個音節期間維持整句模型的結果。重排與按鍵在同一執行緒的前端則等音節結束才重排，避免每按一鍵就計算一次。未開簡拼時，未完成的音節通常不在讀音格內，不影響前面各詞的重排。

整句模型的重排使用另一個解碼器 `refiner_`。`refineJob` 先複製一份 `Lattice` 快照，並持有讀音格節點的擁有權，使背景工作不受之後的編輯影響。工作完成後比對 `revision_`，組字已經改變就捨棄結果。

```mermaid
flowchart TD
  A["讀音改變"] --> B["walk() 用 decoder_ 即時解碼"]
  B --> C["顯示結果"]
  C --> D["refineJob() 複製 Lattice"]
  D --> E["背景執行緒用 refiner_ 解碼"]
  E --> F{"revision_ 相同"}
  F -->|"相同"| G["show() 套用重排"]
  F -->|"不同"| H["捨棄"]
```

`refiner_` 由引擎與工作以 `shared_ptr` 共享，所以工作可以比引擎活得更久。分數的組成見[格狀解碼器與 n-gram](decoder.md)與[整句模型與背景重排](sentence-model.md)。

來源：[core/engine/engines/zhuyin/ZhuyinComposer.cpp:205-213]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:759-798]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:845-879]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:319-327]() [core/engine/model/LatticeDecoder.cpp:180-185]() [core/engine/controller/Controller.cpp:522-526]() [core/engine/engines/zhuyin/ZhuyinComposer.h:216-220]()

## 候選與選字

候選以某一段為中心，依跨度由長到短列出；`fromEnd` 為真時改列在該段結尾結束的詞，用於「候選在游標前」的設定。引擎預測的字不會因較長的詞而被擠到後面，整句模型認為接近的其他寫法緊接在它之後。

標點先查該鍵盤排列專用的讀音，沒有才用共用的讀音。大千的 `:`、`<`、`>`、`?` 有自己的候選順序，由 `standard-punctuation.txt` 在建立詞庫時排到最前。

`applyChoice` 執行選字：

1. 若候選的讀音與輸入不同（省略聲調、近似音），先把讀音格改成該詞的讀音。
2. 覆寫讀音格的選擇，並鎖定對應的格子，之後的重新判讀不會動到它。
3. 重新解碼整句，讓前後的詞依新選擇調整。
4. 更新短期的覆寫模型與長期的選字紀錄。確認原本就預測的字不算修正，不會學習。

連續對相鄰位置各選一個單字時，引擎會把二到四個字合起來學成新詞；詞庫已有高分詞的讀音會另外標示給學習模組判斷。詳見[個人化與學習紀錄](personalization.md)。

來源：[core/engine/engines/zhuyin/ZhuyinComposer.cpp:894-954]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:998-1032]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:1409-1480]() [core/engine/engines/GridComposer.cpp:112-143]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:546-560]() [tools/bigram-trainer/standard-punctuation.txt:1-24]()

## 讀音修正

讀音打錯時不必刪除重打。`corrections` 以該音節的按鍵為基礎，產生幾類變化並查詢詞庫：更換聲調、把一個鍵換成鄰近鍵、刪除一個鍵、插入一個鍵。它最多檢查 32 種讀音、回傳 48 筆結果，每種讀音最多三個例字。已選字的音節、英文、混合詞與數字不提供修正。

每筆結果都記下產生時的組字版本與游標，`correct` 套用前先核對，組字已變就不執行。套用後走 `applyChoice` 的同一條路徑，但會保留原來的讀音與按鍵，供失敗時還原。

來源：[core/engine/engines/zhuyin/ZhuyinComposer.h:47-56]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:1138-1245]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:1422-1430]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:1473-1479]()
