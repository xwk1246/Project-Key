# 拼音引擎

`PinyinComposer` 支援 19 種羅馬字與雙拼方案，直接切分字母序列，不經過注音按鍵。

## 支援的方案

方案列在 `Romanization` 列舉中，順序對應鍵盤配置設定的第 5 項之後。前 11 種的音節長度不固定，後 8 種是雙拼，每個音節兩個鍵。

| 類別 | 方案 |
|---|---|
| 不定長度 | 漢語拼音、注音二式、耶魯、華羅、通用、威妥瑪、國語羅馬字、拉丁化新文字、郵政式、法式、德式 |
| 雙拼 | 微軟、搜狗、小鶴、自然碼、紫光、智能 ABC、拼音加加、國標 |

拼寫與注音的對應集中在 `RomanizationTable.inc`，由 `tools/romanization/generate.py` 產生。`Reading` 類別載入這張表，提供查整個音節、查前綴、列出可能的聲母與補全等靜態函式。國語羅馬字的拼法本身帶有聲調，郵政式的一個拼法可能對應多個音節，因此查詢結果是清單而不是單一讀音。

來源：[core/engine/model/Reading.h:14-87]() [core/engine/model/Reading.cpp:28-66]() [core/engine/model/RomanizationTable.inc:1-3]() [core/engine/common/Settings.h:34-35]()

## 從字母到句子

拼音的難處在於音節邊界不明確：`xian` 可以是「先」，也可以是「西安」。引擎不預先決定切分，而是把所有可能的音節建成有向無環圖，查出每條路徑上的詞，再由解碼器一起選出詞與切分。

```mermaid
flowchart TD
  A["atoms_：字母、聲調數字、隔音符號"] --> B["BuildSyllableDAG()"]
  B --> C["SyllableDAG<br/>所有可能的音節"]
  C --> D["TonelessIndex::harvestFrom()"]
  D --> E["HarvestedSpan<br/>每段的候選詞"]
  F["locks_：已選定的詞"] --> G["Lattice"]
  E --> G
  G --> H["LatticeDecoder"]
  H --> I["Segment 與音節位置"]
```

`Lattice` 的座標是字母位置，解碼後再換算成音節座標，讓 `Controller` 與其他引擎一樣以音節為單位操作游標與候選。

來源：[core/engine/engines/pinyin/PinyinComposer.cpp:797-900]() [core/engine/model/PinyinIndex.h:55-99]()

## 音節圖的規則

`BuildSyllableDAG` 為每個位置加入可能的音節邊。邊有三種：完整音節、只有聲母（簡拼），以及尚未打完的前綴補全。後兩種會扣分，使完整音節在其他條件相同時優先。不定長度方案的扣分如下：

| 情況 | 處理 |
|---|---|
| 完整音節 | 不扣分 |
| 簡拼聲母 | 扣 1.5 |
| 前綴補全，位於游標或結尾 | 扣 0.5 |
| 前綴補全，位於中間 | 扣 2.0 |

聲調數字與隔音符號會綁定到它前面最長的完整音節。例如 `yue4` 的 4 屬於 `yue`，不會被切成 `yu` 加 `e4`；`fang'an` 的隔音符號屬於 `fang`。雙拼則由左至右嚴格兩鍵一組，只有結尾或隔音符號前可以出現單獨一鍵。

來源：[core/engine/model/PinyinIndex.cpp:213-255]() [core/engine/model/PinyinIndex.cpp:297-358]() [core/engine/model/PinyinIndex.cpp:360-442]()

## 無聲調索引

一般詞庫以帶聲調的注音查詢，拼音則通常沒有聲調。`TonelessIndex` 把詞庫的每個讀音去掉聲調，建成以音節編號為邊的字典樹；詞的聲調保存在條目上，有輸入聲調時才用來過濾。詞最長 8 個音節。

索引在第一次使用拼音時才由 `Lexicon::tonelessIndex()` 建立，自訂詞重新載入後會失效並重建。除了詞庫，它也收入自訂詞與表情符號，前者給最高分，後者給低分。

查詢時 `harvestFrom` 沿音節圖與字典樹同步深度優先搜尋：

- 每一層限制同時展開的狀態數，避免簡拼造成組合爆炸。
- 近似音開啟時，同時走訪近似的聲母與韻母，並標記結果為近似音。
- 使用者學到的新詞在這一步加入。
- 每一段只保留排序最前的詞；句子解碼用 60 個，列候選時用 200 個。

來源：[core/engine/model/PinyinIndex.h:101-172]() [core/engine/model/PinyinIndex.cpp:446-629]() [core/engine/model/PinyinIndex.cpp:857-969]() [core/engine/model/Lexicon.cpp:655-658]() [core/engine/engines/pinyin/PinyinComposer.cpp:29-30]()

## 組字狀態

真正的狀態只有兩項：`atoms_` 是依序輸入的字母與符號，`locks_` 是使用者已選定的範圍。音節、段落與候選都由 `walk` 重新推導，不另外修改。

`typeReadingKey` 採取先試後留的方式：把字母插入後檢查所在的連續字母能否切成音節，不能就還原並回報無效。其他按鍵的規則如下：

- 數字 `1` 等於一聲；`2` 到 `5` 是其他聲調。二聲查無讀音時改用三聲，輕聲查無讀音時只結束該音節。
- 隔音符號只在前面能完整切分時接受，除非它是該方案拼法的一部分。
- 可另外設定數字列在候選列顯示時改為選字，此時不能用來標聲調。
- `Backspace` 一次刪除一個字母；游標前是已選定的詞時，刪除該詞的最後一個音節，並解除其餘音節的鎖定。

已選定的詞在 `Lattice` 中成為固定節點，把字母切成幾個獨立的自由區段，之後輸入的字母不會改變它。

來源：[core/engine/engines/pinyin/PinyinComposer.h:98-140]() [core/engine/engines/pinyin/PinyinComposer.h:173-177]() [core/engine/engines/pinyin/PinyinComposer.cpp:248-365]() [core/engine/engines/pinyin/PinyinComposer.cpp:437-484]() [core/engine/engines/pinyin/PinyinComposer.cpp:748-773]()

## 候選順序

`gatherCandidates` 收集從目前這一段開始的詞；候選設定在游標前時，改收集在這一段結尾結束的詞。兩種方向都依下列順序排列，前面出現過的字不再重複：

1. 句子預測的詞。
2. 更長的詞，涵蓋較多字母的在前。
3. 同一段字母的其他切法，例如 `xian` 的「西安」。
4. 預測切法的其他詞。
5. 較短的詞，選定後再處理剩下的字母。

扣分比預測切法更重的切法，會排到第 4 項之後，避免憑猜測補全的詞擋在常用字前面。整句模型認為接近的其他寫法若已在清單中，會移到第一個候選之後。

選定後 `choose` 加入一個鎖定範圍，重疊的舊鎖定會移除，並記下還原資訊，讓 `Backspace` 可以退回上一次選字。未輸入聲調時，選字紀錄以無聲調的讀音學習，下次同樣不打聲調也能套用。拼音有自己的選字檔，見[個人化與學習紀錄](personalization.md)。

來源：[core/engine/engines/pinyin/PinyinComposer.cpp:951-1126]() [core/engine/engines/pinyin/PinyinComposer.cpp:1128-1135]() [core/engine/engines/pinyin/PinyinComposer.cpp:1223-1307]() [core/engine/engines/pinyin/PinyinComposer.cpp:589-600]()

## 與控制器的配合

拼音在使用方式上和注音有幾處不同，由 `Controller` 判斷 `romanized()` 處理：

- 組字顯示字母並以空格分隔音節，已選定的詞顯示文字。雙拼可設定顯示原始按鍵或對應的漢語拼音。
- 標點會連同整句一起送出。
- 句子可設定音節上限，超過時先送出前面的完整詞。
- 重排在 `refine()` 內同步執行，沒有背景工作。詞的邊界改變可能影響空白鍵與 `Tab` 送出中文或英文的判斷，因此控制器會在重排後重新檢查英文候選。

整串字母也可能是英文，判斷方式見[中英混打與模式切換](mixed-input.md)。

來源：[core/engine/controller/Display.cpp:166-286]() [core/engine/controller/Controller.cpp:528-540]() [core/engine/controller/ComposingKeys.cpp:333-344]() [core/engine/controller/Controller.cpp:905-922]() [core/engine/engines/pinyin/PinyinComposer.cpp:615-622]()
