# 日文引擎

`JapaneseComposer` 讓使用者以羅馬字、注音或 JIS かな輸入假名，再依日文詞庫變換成漢字。

## 啟用與資料

日文由 `kJapanese` 設定開啟，數值同時決定輸入方式。日文的資料檔與中文分開，第一次切換到日文時才由 `Controller::loadJapanese` 讀取；中文也關閉、只剩日文時則提前載入。切換語言會先結束開啟中的送出後重選。

| 檔案 | 用途 | 缺少時 |
|---|---|---|
| `japanese.txt` | 詞庫 | 無法切換到日文 |
| `japanese-readings.tsv` | 各讀音的扣分 | 不扣分 |
| `japanese-context.bin` | 詞性與詞彙成本 | 不做路徑重排 |
| `jmnedict.tsv` | 專名索引 | 沒有專名候選 |
| `japanese-bigram.bin` | 詞對機率 | 詞各自排序 |
| `japanese-sentence.bin` | 日文整句模型 | 只取成本最低的路徑 |

引擎繼承 `GridComposer`，每個假名是讀音格中的一格。它不使用中文的個人字元模型；短期的覆寫模型與中文共用，因為兩者的讀音文字不同，不會互相影響。

來源：[core/engine/controller/ModeSwitch.cpp:122-153]() [core/engine/model/Lexicon.cpp:626-646]() [core/engine/controller/Environment.h:115-127]() [core/engine/controller/Controller.cpp:138-165]() [core/engine/common/Settings.h:51-52]()

## 假名輸入

三種輸入方式共用同一個查表程序，差別只在對照表的內容。

| `kJapanese` | 方式 | 對照表來源 |
|---|---|---|
| 1 | 羅馬字 | 中文詞庫內 McBopomofo 的 `_kana_` 資料列 |
| 2 | 注音 | 由羅馬字表換算出對應的注音，例如 `shi` 是 ㄒㄧ |
| 3 | JIS かな | 美式鍵盤位置對應假名，另有濁點與半濁點的組合 |

`SpellKanaWithTable` 以最長相符為原則：目前的按鍵仍是某個拼寫的開頭時就先等待，無法延長時才取出已確定的假名；連續兩個相同單位而沒有對應假名時，產生促音。尚未形成假名的字母以文字格的形式留在讀音格中，後續按鍵再把它換成假名。單獨的 `n` 在空白鍵、方向鍵等非輸入鍵之前由 `flushPendingInput` 收尾成「ん」。

```mermaid
flowchart TD
  K["按鍵"] --> U["kanaUnit()<br/>依輸入方式取得單位"]
  U --> L{"對照表中仍可延長"}
  L -->|"可以"| O["留在 romaji_ 等待"]
  L -->|"不行"| G["寫入假名到讀音格"]
  O --> W["walk()"]
  G --> W
  W --> S["顯示變換結果"]
```

來源：[core/engine/engines/japanese/JapaneseComposer.cpp:41-123]() [core/engine/engines/japanese/JapaneseComposer.cpp:130-156]() [core/engine/engines/japanese/JapaneseComposer.cpp:279-299]() [core/engine/engines/japanese/JapaneseComposer.cpp:328-371]()

## 變換與重排

`walk` 在每次讀音改變時重新變換整句，分成兩個階段，兩者都在按鍵的執行緒上完成。

第一階段使用共用的 `LatticeDecoder`。引擎在節點上標註詞性編號，並提供詞性連接成本作為轉移分數；很長的專名超過讀音格的跨度上限，由 `addNames` 另外加入節點。

第二階段由 `JapanesePaths` 在同一個 `Lattice` 上計算詞彙成本與連接成本，取出成本最低的路徑。演算法先做一次前向 Viterbi，再以反向 A* 依序取出後續路徑。有整句模型時取 12 條，`JapaneseRerank` 把模型的對數機率與路徑成本換算到同一單位後相加，選出最佳者；沒有整句模型時只取第一條。

```mermaid
flowchart TD
  A["假名讀音格"] --> B["Lattice 加入詞性與專名"]
  B --> C["LatticeDecoder 解碼"]
  C --> D{"需要重排"}
  D -->|"短詞或全部已固定"| H["採用解碼結果"]
  D -->|"需要"| E["JapanesePaths 取最多 12 條"]
  E --> F["JapaneseRerank 以整句模型評分"]
  F --> G["保留已選與可疑標記"]
```

使用者選定的詞、自訂詞、符合使用者習慣的詞與沒有成本資料的長專名會固定，重排的路徑必須經過它們。三個假名以內且只有一段的輸入不重排，因為單獨的短讀音受句首用法影響太大。

來源：[core/engine/engines/japanese/JapaneseComposer.cpp:966-1050]() [core/engine/engines/japanese/JapaneseComposer.cpp:885-933]() [core/engine/engines/japanese/JapanesePath.h:20-26]() [core/engine/engines/japanese/JapanesePath.h:94-136]() [core/engine/engines/japanese/JapaneseRerank.h:13-54]()

## 變換操作

預設為即時變換，輸入時就顯示漢字。開啟「日文傳統變換」後，未選定的部分先顯示假名，按空白鍵呼叫 `beginConversion` 才顯示漢字；`Esc` 可退回假名。

按空白鍵時，`initialConversion` 從最後一個已選定的位置之後，找出能一直延伸到句尾的最長範圍。這樣解碼器把「はし」切成助詞加另一個字時，使用者仍能直接看到「橋」「箸」等整個讀音的候選。

| 按鍵 | 變換中的作用 |
|---|---|
| 空白鍵、`Shift`+空白鍵 | 下一個、上一個候選 |
| `↓` | 展開清單並移到下一個候選 |
| `Tab`、`Shift+Tab` | 下一個、上一個文節 |
| `Shift+→`、`Shift+←` | 延長或縮短目前文節的讀音範圍 |
| `Enter`、選字鍵 | 選定候選 |

每個候選清單只取代反白的讀音範圍。候選先列該範圍的詞，再列專名與日期時間，最後列同一起點的較短詞；選了較短的詞後會接著處理剩下的部分。鄰近文節的詞性已知時，`rankByContext` 以連接成本微調前 12 個候選，遇到自訂詞就停止，避免改變使用者指定的順序。

來源：[core/engine/controller/CandidateGrid.cpp:77-133]() [core/engine/controller/ComposingKeys.cpp:118-127]() [core/engine/engines/japanese/JapaneseComposer.cpp:683-818]() [core/engine/engines/japanese/JapaneseComposer.cpp:1052-1058]()

## 字形轉換與補全

`F6` 到 `F10` 轉換整段組字：平假名、片假名、半形片假名、全形英數與半形英數。英數形式取自輸入時保存的字母，所以只有羅馬字輸入支援 `F9` 與 `F10`。轉換結果暫存在控制器的 `kanaForm_`，`Enter` 送出，`Esc` 還原，其他按鍵則回到原來的詞再執行。

`Shift+Tab` 預覽訂正或補全，依序嘗試：

1. 訂正表中的常見錯誤；仍有字母未形成假名時，也嘗試對調羅馬字的相鄰字母。
2. 日期與時間，例如「きょう」「いま」。
3. 只有數字時，查詢郵遞區號對應的地址，並提供漢字數字與千分位格式。
4. 以目前讀音開頭的詞，至少需要兩個假名，且游標在句尾。

預覽不會寫入讀音格，取消時可以完整回到原本的輸入。連續按下會輪流顯示下一個結果。

來源：[core/engine/controller/ModeSwitch.cpp:682-714]() [core/engine/engines/japanese/JapaneseComposer.cpp:373-425]() [core/engine/engines/japanese/JapaneseComposer.cpp:582-615]() [core/engine/engines/japanese/JapaneseComposer.cpp:625-681]()

## 選字、學習與再變換

`choose` 覆寫讀音格的選擇後重新變換。若候選長度超過讀音格的跨度，或是日期等不在詞庫中的文字，就把該段改成逐字的文字格。選字與中文一樣更新覆寫模型與選字紀錄，確認原本的預測不會學習。重新啟動後，選字紀錄仍會套用，見[個人化與學習紀錄](personalization.md#記錄選字)。

剛送出日文後按 `Shift+Backspace` 可重新變換。控制器保留最後送出的文字與假名，並要求平台能讀取游標前文字，且內容必須以該段文字結尾，才會把它換回組字。送出後再按其他鍵就會清除這份紀錄。

「日文隱私模式」停用選字學習、打字統計與再變換。敏感欄位停用個人化時，再變換也不可用。

來源：[core/engine/engines/japanese/JapaneseComposer.cpp:845-883]() [core/engine/engines/GridComposer.cpp:90-110]() [core/engine/controller/ModeSwitch.cpp:663-680]() [core/engine/controller/Controller.cpp:314-326]() [core/engine/controller/Controller.cpp:751-754]() [core/engine/common/Settings.h:91-92]()
