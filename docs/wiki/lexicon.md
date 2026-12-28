# 詞庫

`Lexicon` 依讀音提供候選詞與分數，是所有整句選字的起點。它在 McBopomofo 的語言模型之上，加入扁平化索引、罕用讀音校正、使用者詞彙、表情符號與日文資料。

## 資料來源與載入

主詞庫是 `data.txt`，每列有讀音、詞與 log10 分數。載入時，`Lexicon` 先開啟文字檔，再嘗試同一路徑加上 `.pklx` 的二進位版本，並重設由詞庫推導的索引。二進位檔不能使用時，查詢仍可走文字檔。

```mermaid
flowchart TD
  A["data.txt"] --> B["compile-lexicon.py"]
  B --> C["data.txt.pklx"]
  C --> D["FlatLexicon"]
  A -->|"無法使用 PKLX"| E["McBopomofoLM"]
  D --> F["Lexicon::getUnigrams()"]
  E --> F
  U["使用者詞彙與排除詞"] --> F
  J["日文詞與人名"] --> F
  M["表情符號"] --> F
  F --> G["候選詞與分數"]
```

`data.txt` 與 n-gram 模型不在原始碼倉庫中，由 `tools/bigram-trainer/fetch-models.sh` 下載。日文人名、詞類連接、表情符號等較小或另行產生的資料放在 `core/data`。

來源：[core/engine/model/Lexicon.cpp:384-446]() [tools/bigram-trainer/fetch-models.sh:33-47]() [core/data]()

## PKLX 格式

`FlatLexicon` 把文字詞庫改成排序後的讀音鍵與固定長度的項目。每個項目占 6 位元組：4 位元組的詞編號與 2 位元組的分數編號，分數本身存在共用的表中。這種排列讓一次查詢只需二分搜尋與少量讀取，不必建立記憶體中的字串表。

`tools/compile-lexicon.py` 負責產生檔案，並以暫存檔加改名的方式寫入，避免留下寫到一半的詞庫。載入端檢查格式與區段，並以 Adler-32 確認內容完整，而且對應目前這份 `data.txt`；檢查不過就不採用該檔。

模型檔以唯讀方式映射。Linux、iOS 與 Windows 的隨機查詢另以檔案讀取配合每個執行緒的 4 KiB 區塊快取，減少映射頁面留在行程中的數量。macOS 桌面版直接讀取映射，閒置後再釋放頁面。

來源：[core/engine/model/FlatLexicon.h:32-76]() [core/engine/model/FlatLexicon.h:172-240]() [tools/compile-lexicon.py:11-71]() [core/engine/common/FileReads.h:1-15]() [core/engine/common/FileReads.h:96-145]()

## 查詢候選詞

`getUnigrams()` 是引擎取得候選詞的入口，處理順序如下：

1. 表情符號與字面輸入等特殊鍵直接產生結果。
2. 讀音有使用者詞彙或排除詞時，由 McBopomofo 的疊加邏輯處理；其餘讀音查扁平詞庫。
3. 移除只有簡體中文才寫的單字（个、国），Big5 範圍外的其他單字扣 8 分，使用者詞彙與日文除外。
4. 日文模式加入假名與單漢字。
5. 最後附加表情符號。

只有簡體中文才寫的字取自《簡化字總表》（1986 年），由 `tools/simplified/generate.py` 產生；多字詞不受影響。讀音只剩這類字時會保留，因為 `hasUnigrams()` 已保證有候選。其他字的扣分只影響排序，異體字（烟）、日文漢字（坂）與罕用字（㝍）仍可選取。輸出簡體中文時，由繁體候選逐字轉換，不需要這些字。

日文的單漢字使用接近下限的手動分數，供使用者逐字挑選，但日文引擎不讓它們參與自動選句。

來源：[core/engine/model/Lexicon.cpp:858-954]() [core/engine/model/Big5.h:13-45]() [tools/simplified/generate.py]() [core/engine/model/SingleKanji.h:10-12]() [core/engine/engines/japanese/JapaneseComposer.cpp:971-975]()

## 罕用讀音校正

詞庫的單字分數可能沒有反映多音字各讀音的使用程度。`Lexicon` 第一次需要時掃描詞庫，替多音字推算每個讀音的權重。

判斷的材料有兩種：該讀音與同字最佳讀音的分數差，以及含有該讀音的多字詞占多少分量。落差過大或分數過低的讀音會被扣分，部分還標為罕用，供解碼器在重排時保守處理。計算後再依音節正規化，結果存成排序過的緊湊陣列。

`getUnigrams()` 不套用這項扣分，而是由[解碼器](decoder.md)以 `readingPenalty()` 查出後加進路徑分數。

兩類字有例外：

- `的`、`得`、`地` 不標為罕用讀音。
- `一`、`不` 的變調讀音不受校正，因為變調由上下文決定。

來源：[core/engine/model/Lexicon.cpp:35-51]() [core/engine/model/Lexicon.cpp:448-609]() [core/engine/model/Lexicon.cpp:660-703]()

## 使用者詞彙

使用者詞彙檔的每列包含詞、讀音與選用的標籤。讀音可以是注音，也可以是羅馬拼音；未標聲調的拼音會展開成詞庫中存在的聲調組合，並限制展開數量。

| 標籤 | 作用 |
|---|---|
| `@zhuyin` | 只用於注音，也不供語音輸入使用 |
| `@pinyin` | 只用於拼音，也不供語音輸入使用 |
| `@nospeech` | 不提供給語音輸入作提示 |
| `@key=` | 自訂短語的按鍵 |
| `@ja=` | 日文讀音 |

只有詞、沒有讀音的列，由 `ResolveWordOnlyFiles` 以詞庫中較短的詞推斷讀音。解析遇到錯誤時回報第一個有問題的列，讓設定介面能指出位置。

`PhraseIndex` 另為短語建立按鍵索引，查詢時依自訂按鍵、完整倉頡碼、速成碼的順序取用。

來源：[core/engine/model/Lexicon.cpp:162-376]() [core/engine/model/Lexicon.cpp:705-799]() [core/engine/common/SharedPhrases.h:11-75]() [core/engine/controller/PhraseIndex.h:15-55]()

## 日文資料

日文使用另一個 `Lexicon` 物件。`setJapanese()` 載入人名、詞類連接資料與日文的讀音扣分表。`JapaneseContext` 以讀音與詞查出左右詞類編號，再查兩個編號之間的連接分數。人名資料以排序文字檔保存，由 `SortedLines` 查詢，不需要全部放進記憶體。

來源：[core/engine/model/Lexicon.cpp:611-646]() [core/engine/model/JapaneseContext.h:17-57]() [core/engine/model/JapaneseContext.h:124-130]() [core/engine/model/SortedLines.h:14-96]()

## 其他詞表

| 檔案 | 產生方式 | 用途 |
|---|---|---|
| `emoji.txt` | `tools/emoji/build-emoji.py` | 依讀音或詞附加表情符號 |
| `english-words.txt` | `tools/english-words/build-english-words.py` | 判斷英文單字 |
| `mixed-words/*.txt` | 倉庫內維護 | 縮寫、品牌與中英混合詞 |
| `cangjie5.inc` | `tools/compile-cangjie.py` | 倉頡與速成查詢 |

英文詞表如何影響按鍵判斷，見[中英混打與模式切換](mixed-input.md)。詞庫的製作流程見[模型與詞庫訓練](training.md)。

來源：[core/engine/model/Lexicon.cpp:801-849]() [tools/emoji/build-emoji.py:5-38]() [tools/compile-cangjie.py]() [core/data/mixed-words]()
