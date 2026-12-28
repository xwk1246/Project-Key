# 整句選字流程

使用者輸入的音節要經過詞庫查詢、詞格建構、統計解碼與整句模型重排，才會成為畫面上的句子。各階段的細節寫在各自的頁面。

## 從音節到句子

按鍵先由各引擎組成讀音，讀音放進詞格（reading grid）。詞格的每個節點是「從某個位置開始、涵蓋幾個音節」的一個讀音，節點內有詞庫給的候選詞與分數。`LatticeDecoder` 從節點中找出總分最高的一條路徑，再由整句模型比較幾條相近的路徑。

```mermaid
flowchart TD
  A["按鍵"] --> B["引擎組成讀音"]
  B --> C["詞格節點"]
  L["Lexicon<br/>詞、分數、使用者詞彙"] --> C
  C --> D["LatticeDecoder<br/>Viterbi 搜尋"]
  N["bigram.bin、chars.bin"] --> D
  P["個人模型與使用者選字"] --> D
  D --> E["初步句子"]
  E --> F["整句模型重排"]
  F --> G["最後的句子與候選順序"]
  G -->|"使用者改選"| P
```

`GridComposer::gridLattice()` 把詞格轉成解碼器的輸入 `Lattice`。它保留每個節點的起點、長度、讀音、是否為標點，以及使用者是否已指定該節點的詞。解碼器只認得 `Lattice`，因此不需要知道讀音來自哪一種輸入法。

來源：[core/engine/engines/GridComposer.cpp:145-177]() [core/engine/model/LatticeDecoder.h:48-88]()

## 各階段的責任

| 階段 | 主要程式 | 輸入 | 輸出 |
|---|---|---|---|
| 詞庫 | `Lexicon` | 讀音 | 候選詞與 log10 分數 |
| 解碼 | `LatticeDecoder`、`Walk` | 詞格、前文、個人紀錄 | 分段、每段的詞 |
| 重排 | `Rerank`、`SentenceModel` | 幾條完整的候選句 | 每句的模型分數 |
| 排程 | `RefineCoordinator` | 一次重排工作 | 完成後送回的結果 |
| 學習 | `UserChoices`、`PersonalModel` | 使用者的選字與送出的文字 | 下次解碼的加分 |

解碼器的入口是 `LatticeDecoder::decode()`。它把 Viterbi 搜尋交給內部類別 `Walk`（`LatticeWalk.cpp`），整句模型的路徑比較交給 `Rerank`（`SentenceRerank.cpp`）。

詞庫回答「這個讀音有哪些詞」，不看前後文。上下文由 n-gram、個人模型與整句模型處理，並且都在解碼器內合成一個分數；日文另外在引擎內重排。這個分界讓詞庫查詢可以依讀音快取，也讓不支援整句模型的環境仍有完整的選字結果。

相關頁面：[詞庫](lexicon.md)、[格狀解碼器與 n-gram](decoder.md)、[整句模型與背景重排](sentence-model.md)、[個人化與學習紀錄](personalization.md)。

來源：[core/engine/model/Lexicon.cpp:858-954]() [core/engine/model/LatticeDecoder.h:138-167]() [core/engine/model/LatticeDecoder.cpp:154-202]() [core/engine/controller/RefineCoordinator.h:43-65]()

## 先顯示，再重排

整句模型的運算比 Viterbi 搜尋重，所以引擎把兩者分開。支援延後重排的前端先顯示統計解碼的結果，再呼叫 `Controller::refine()`。前端若替 `RefineCoordinator` 設定 `post`，重排就排入背景執行緒，完成後由前端的主迴圈交回並更新畫面。

```mermaid
sequenceDiagram
  participant F as 平台前端
  participant C as Controller
  participant D as LatticeDecoder
  participant R as RefineCoordinator
  F->>C: 按鍵
  C->>D: 解碼
  D-->>C: 初步句子
  C-->>F: 更新組字
  F->>C: refine()
  C->>R: 提交重排
  R-->>F: post 通知完成
  F->>R: deliver()
  R-->>C: 結果仍是最新才套用
  C-->>F: 句子有變才更新
```

只打字、刪除或移動游標的按鍵不等候背景重排。會送出文字的按鍵則短暫等候，避免送出的句子與重排後的結果不同；用 `↓` 或句尾的 `→` 開啟候選時也先等候，讓清單對應重排後的分段。等待上限與平台差異見[整句模型與背景重排](sentence-model.md)。

注音簡拼的最後一個音節還沒打完時，讀音格中已有一個猜測的字。前端在呼叫 `setDeferredRerank()` 之前設定好 `post`，重排便包含這個音節；在按鍵執行緒上重排的前端則等音節結束。

組字中的數字不在整句模型的字表內。`UnreadToken()` 把一串數字換成句子結束與開始的記號，與訓練文字的斷句方式一致；夾在兩個數字之間的小數點算在同一串。其他不認得的字仍是未知字元。

來源：[core/engine/controller/Controller.h:135-155]() [core/engine/controller/Controller.cpp:522-604]() [core/engine/controller/ComposingKeys.cpp:168-175]() [core/engine/controller/ComposingKeys.cpp:245-252]() [core/engine/model/SentenceRerank.cpp:43-52]()

## 三種引擎的差異

### 注音

`ZhuyinComposer` 透過 `ZhuyinModel` 查詞，建立節點時就加入近似音、未標聲調的讀音，以及從使用者選字學到的新詞。中英混打的英文與數字也是詞格中的節點。解碼與重排都交給 `LatticeDecoder`，而重排可以包成工作在背景執行。

### 拼音

拼音字串可能有多種音節切法，因此 `PinyinComposer` 自行建立詞格，再交給相同的解碼器。它的重排由 `refine()` 重新走訪一次詞格，沒有提供背景工作；即使前端有 `RefineCoordinator`，控制器也會同步執行。

### 日文

日文詞格加入人名、整詞比對的加分與詞類連接分數。`LatticeDecoder` 解碼後，`JapanesePaths()` 產生多條路徑，由 `JapaneseRerank` 搭配日文整句模型選擇。使用者已選的段落、使用者詞彙與學過的選字會先固定，不受重排影響。

各引擎的按鍵規則見[注音引擎](zhuyin.md)、[拼音引擎](pinyin.md)與[日文引擎](japanese.md)。

來源：[core/engine/engines/zhuyin/ZhuyinModel.h:111-210]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:779-798]() [core/engine/engines/pinyin/PinyinComposer.cpp:615-622]() [core/engine/engines/japanese/JapaneseComposer.cpp:966-1050]() [core/engine/controller/Controller.cpp:528-540]()

## 使用者選字的優先權

使用者指定的詞比任何模型分數都優先。被指定的節點在 `Lattice` 中標為 `overridden`，並帶著固定的詞與分數，之後的解碼與重排都會保留它。

手動選字有兩個後續作用：

- 短期選字紀錄以前一詞與目前讀音為鍵，之後遇到相同組合時直接採用該詞；未標聲調的單字只加分，不強制採用。這份紀錄只在記憶體中，隨時間衰減。
- `UserChoices` 記下讀音、詞與前文，供之後的組字加分，並存成檔案。

使用者詞彙檔中的詞不靠學習取得優先權，而是由詞庫直接加入候選，並在解碼器的排序中排在一般詞之前。

來源：[core/engine/engines/GridComposer.cpp:154-173]() [core/engine/model/LatticeWalk.cpp:235-270]() [core/engine/model/LatticeWalk.cpp:498-517]() [core/engine/controller/Environment.h:54-58]() [core/engine/model/SentenceRerank.cpp:291-317]() [core/engine/model/LatticeDecoder.cpp:48-56]()

## 缺少模型時的行為

模型檔各自獨立載入。沒有整句模型時，重排階段不執行，初步句子就是最後結果。沒有某個詞對時，`wordScore()` 改用單詞分數並扣去固定的混合比重；字元模型遇到未見的上下文時，也退到較短的上下文。

因此選字錯誤可以依階段排查：

1. 正確的詞不在候選中，問題在詞庫或讀音。
2. 詞在候選中但初步句子選錯，問題在解碼器的分數。
3. 初步句子正確、更新後才變錯，問題在重排。
4. 清除學習紀錄後恢復正常，問題在個人化。

選字品質的量測方式見[選字評測](benchmark.md)。

來源：[core/engine/model/LatticeDecoder.cpp:144-153]() [core/engine/model/LatticeDecoder.cpp:180-192]() [core/engine/model/CharModel.cpp:152-172]()
