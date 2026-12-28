# 格狀解碼器與 n-gram

`LatticeDecoder` 在詞格中尋找總分最高的斷詞與選字。它以詞對、三詞組與字元序列提供上下文，合併個人化加分，並替每個段落排出候選詞。

## 輸入與輸出

`Lattice` 是一組節點。每個 `LatticeNode` 有起點、長度、讀音、候選詞，以及標點、扣分與使用者指定等屬性。日文引擎還可以提供標記與轉移函式，把詞類連接分數接進相同的搜尋。

解碼結果 `DecodeResult` 包含依序排列的 `Segment` 與每段的候選詞。段落另記錄是否由使用者選定、是否存疑；存疑的段落可以提供其他切法或寫法。

```mermaid
classDiagram
  class LatticeDecoder {
    -lexicon_ Lexicon
    -bigram_ Bigram
    -chars_ CharModel
    -sentences_ SentenceModel
    -personal_ PersonalModel
    -userChoices_ UserChoices
    +setTextBefore(text)
    +decode(lattice, cancel) DecodeResult
    +rankSegmentFollowing(index, words) bool
    +newRefiner() LatticeDecoder
  }
  class Lattice {
    <<struct>>
    +length size_t
    +unitReadings string[]
    +isRomanized bool
    +refining bool
  }
  class LatticeNode {
    <<struct>>
    +start size_t
    +length size_t
    +reading string
    +overridden bool
    +extraPenalty double
  }
  class DecodeResult {
    <<struct>>
    +segmentWords string[][]
    +refinePending bool
  }
  class Segment {
    <<struct>>
    +text string
    +reading string
    +doubtful bool
    +chosen bool
  }
  class SentenceAlternative {
    <<struct>>
    +text string
    +reading string
  }
  LatticeDecoder ..> Lattice : 輸入
  LatticeDecoder ..> DecodeResult : 輸出
  Lattice *-- "*" LatticeNode
  DecodeResult *-- "*" Segment
  DecodeResult *-- "*" SentenceAlternative
```

詞格由[注音](zhuyin.md)、[拼音](pinyin.md)與[日文](japanese.md)引擎各自建立，解碼器不處理按鍵。

來源：[core/engine/model/LatticeDecoder.h:30-95]() [core/engine/model/LatticeDecoder.h:144-163]() [core/engine/model/LatticeDecoder.h:201-214]()

## 解碼步驟

`LatticeDecoder::decode()` 依序執行各步驟，並持有模型、學習資料與跨次解碼的快取。單次解碼的狀態放在兩個內部類別：

| 檔案 | 類別 | 責任 |
|---|---|---|
| `LatticeDecoder.cpp` | `LatticeDecoder` | 串接步驟、保存前文、排出每段的候選順序 |
| `LatticeWalk.cpp` | `LatticeDecoder::Walk` | 補入詞、計算分數、還原 `Memo`、Viterbi 搜尋 |
| `SentenceRerank.cpp` | `LatticeDecoder::Rerank` | 以[整句模型](sentence-model.md)比較路徑並標記存疑處 |

```mermaid
flowchart TD
  A["讀取詞格與前文"] --> B["替節點取前 10 個詞"]
  B --> C["補入學過的詞與變調寫法"]
  C --> D{"前段是否與上次相同"}
  D -->|"是"| E["還原 Memo"]
  D -->|"否"| F["從句首開始"]
  E --> G["Viterbi 搜尋與剪枝"]
  F --> G
  G --> H["取出最佳路徑"]
  H --> I["整句模型重排"]
  I --> J["整理段落與候選順序"]
```

若所有詞都參與搜尋，狀態數會隨同音字增加，因此每個節點只取前 10 個詞。未標聲調的讀音合併了多個聲調，常用字可能排到 10 名之後，所以解碼器另外補上使用者學過的同音詞。需要變調寫法的單字也在此時補入。

搜尋狀態必須記住前面的詞，才能計算三詞組分數。落後同一位置最佳狀態超過 `kWalkBeam` 的狀態會被捨棄。每次按鍵通常只改動句尾，因此 `Memo` 保存前次的走訪狀態，讓相同的前段不必重算。

來源：[core/engine/model/LatticeDecoder.cpp:154-202]() [core/engine/model/LatticeWalk.h:17-20]() [core/engine/model/LatticeWalk.cpp:311-416]() [core/engine/model/LatticeWalk.cpp:435-592]() [core/engine/model/LatticeDecoder.h:101-127]() [core/engine/model/LatticeDecoder.h:169-190]()

## 分數組成

分數以 log10 表示。詞的分數由 `wordScore()` 計算：

- 有詞對資料時，將詞對機率與三詞組機率各取一半作為上下文機率，再以 0.3 的比重與 0.7 的單詞機率混合。
- 沒有對應的詞對時，使用單詞分數加上 `log10(0.7)`。

此外再加上下列項目：

| 項目 | 作用 |
|---|---|
| 字元分數 | 以 `CharModel` 評估相鄰字是否自然，權重 0.2 |
| 詞類連接 | 日文詞格提供的轉移分數 |
| 個人模型 | 依使用者常用的字元序列調整字元機率 |
| 使用者選字 | 對特定讀音、詞與前文加分 |
| 重複加分 | 詞內或詞間的相鄰兩字已在游標前的文字出現過時加分 |
| 讀音權重 | 降低罕用讀音的詞 |
| 變調扣分 | 降低不合一般變調的寫法 |

短期選字紀錄不是加分項目：前一詞與讀音都符合時，該選擇不扣分地通過，等同已確定。未標聲調的單字例外，只得到固定加分。

搜尋的起點也有上下文。`setTextBefore()` 收下游標前的文字，讓句首的詞能與已在文件中的詞計算詞對。

來源：[core/engine/model/LatticeDecoder.cpp:23-46]() [core/engine/model/LatticeDecoder.cpp:74-103]() [core/engine/model/LatticeDecoder.cpp:144-153]() [core/engine/model/LatticeWalk.cpp:154-292]() [core/engine/model/LatticeWalk.cpp:346-365]() [core/engine/model/LatticeWalk.cpp:498-535]()

## 詞的 n-gram 檔案

`Bigram` 讀取 `bigram.bin`，內容有詞表、詞對與三詞組。詞對紀錄固定為 16 位元組。三詞組的鍵把三個 21 位元的詞編號放進一個 64 位元整數，因此比較與排序不需處理字串。

詞轉編號使用雜湊桶。詞對與三詞組則依鍵排序，每 4 KiB 為一組，記憶體中只留各組的第一個鍵。查詢先找到所在的組，再於組內二分搜尋。每次查詢只讀一組，適合用[檔案讀取快取](lexicon.md)處理，不必把整個檔案留在記憶體。

解碼器先把候選詞轉成編號並快取，走訪時只以編號查詢。

來源：[core/engine/model/Bigram.h:19-73]() [core/engine/model/Bigram.cpp:141-175]() [core/engine/model/LatticeWalk.cpp:121-128]()

## 字元 n-gram

`CharModel` 讀取 `chars.bin`，保存單字、雙字與三字序列。詞模型只能評估詞表內的組合，字元模型則能跨越詞界，對新詞與不同斷詞提供訊號。

模型採插值式絕對折扣：長上下文保留的機率，加上退避權重乘以較短上下文的機率。模型沒看過某個上下文時，直接使用較短的上下文。完全未見的字使用很小的固定機率，避免分數成為負無限大。

來源：[core/engine/model/CharModel.h:19-51]() [core/engine/model/CharModel.cpp:21]() [core/engine/model/CharModel.cpp:67-172]()

## 候選順序

最佳路徑決定句子，候選視窗還需要每段的其他詞。解碼器依詞分數、前後文與整句模型的下一字機率排序，並維持兩項規則：使用者詞彙排在最前，其次是解碼路徑採用的詞。

把後文納入排序需要替每個候選詞各跑一次模型，成本較高，因此延後到使用者要求該段的候選時，才由 `rankSegmentFollowing()` 處理。它計算每個候選詞與後一個字接續的分數，只重排前 18 個詞。

候選視窗如何取用這份順序，見[候選字、顯示與送出後重選](candidates.md)。

來源：[core/engine/model/LatticeDecoder.cpp:18-24]() [core/engine/model/LatticeDecoder.cpp:48-56]() [core/engine/model/LatticeDecoder.cpp:242-326]() [core/engine/model/LatticeDecoder.cpp:328-391]()

## 快取與取消

解碼器保存詞編號、字元分數、走訪狀態與整句模型的前綴快取。個人模型更新時，字元分數與走訪狀態失效；選字紀錄更新時，走訪狀態失效；更換整句模型時則清除前綴快取。組字結束時，`clearMemory()` 清除全部快取與前文。`GridComposer::releaseMemory()` 同時釋放模型頁面與執行緒的讀取快取，但 macOS 桌面版把模型頁面留到閒置時才釋放。

注音引擎用 `newRefiner()` 另建一個解碼器執行重排，設定與模型相同，前文與快取各自獨立。按鍵時的走訪因此不需取得鎖；`refineMutex_` 只由重排中的解碼與其他設定操作持有。重排途中會檢查 `CancelToken`，過期時丟出 `Cancelled` 並清除走訪狀態。

來源：[core/engine/model/LatticeDecoder.cpp:105-142]() [core/engine/model/LatticeDecoder.cpp:154-167]() [core/engine/model/LatticeWalk.cpp:100-109]() [core/engine/model/LatticeDecoder.h:238-240]() [core/engine/engines/GridComposer.cpp:188-200]()
