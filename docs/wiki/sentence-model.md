# 整句模型與背景重排

整句模型是一個字元級 GPT-2，用來比較整句讀起來是否通順。它不自行產生文字，只替[解碼器](decoder.md)找出的候選句評分；運算可以排在背景，結果過期就捨棄。

## 模型的角色

n-gram 只看前面一兩個詞，難以處理距離較遠的線索。`SentenceModel` 對每個候選句計算所有字與句尾的條件機率，補上這項資訊。每個字是一個符號，句子前後加上起始與結束符號。

解碼器將兩種分數相加：

`總分 = 走訪分數 + 3 × 整句模型的 log10 機率`

走訪分數仍包含詞庫、n-gram 與個人化結果，因此模型不能單獨決定句子。沒有載入 `sentence.bin` 時，重排階段不執行。

模型的詞表不含數字，訓練文字也在數字處斷句。因此 `UnreadToken()` 把一串數字換成句尾符號，數字後還有文字時，最後一個數字改用句首符號；夾在兩個數字之間的小數點視為同一串。其他不在詞表內的字使用未知符號。每個字仍對應一個符號，所以字的位置與符號位置相同。

來源：[core/engine/model/SentenceModel.h:1-6]() [core/engine/model/LatticeDecoder.h:105-106]() [core/engine/model/LatticeDecoder.cpp:180-192]() [core/engine/model/SentenceRerank.cpp:43-52]() [core/engine/model/SentenceRerank.cpp:385-393]() [core/engine/model/SentenceModel.cpp:1116-1158]()

## 重排步驟

```mermaid
flowchart TD
  A["Viterbi 詞格"] --> B["取出最多 24 條相近路徑"]
  B --> C["合併相同文字並剪枝"]
  C --> D["整句模型評分"]
  D --> E["合併多處改動"]
  E --> F["提出單詞替換"]
  F --> G["再次評分"]
  G --> H{"改動證據是否足夠"}
  H -->|"是"| I["採用新句子"]
  H -->|"否"| J["保留走訪結果"]
```

重排由 `SentenceRerank.cpp` 的 `Rerank` 執行。它替詞格中的每個候選詞找出一條經過它的最佳路徑，再依分數取前 24 條。與最佳分數差距過大的路徑不送進模型；若原句已領先第二名 3 分以上，也不再比較其他路徑，只保留虛詞等檢查。若較好的句子之間改動了不同位置，`Rerank` 嘗試把改動合併。接著再依模型的下一字機率，從詞格中提出單詞替換；此階段也能取用排在前 10 名以外的詞。

替換只做一輪，且新增的前綴須放進一個批次，讓最慢的按鍵也有固定上限。`的`、`得`、`地` 以及 `在`、`再` 的互換不受下一字增益的門檻限制，因為正確與否常要看後文。

使用者選定或學過的詞，以及含有模型不認識的字的詞，在所有候選路徑中都必須保留。

最後檢查改動處的局部證據。總分領先太少，或流暢的後文掩蓋了不自然的替換時，解碼器保留原來的句子。

來源：[core/engine/model/LatticeDecoder.h:101-127]() [core/engine/model/SentenceRerank.cpp:75-89]() [core/engine/model/SentenceRerank.cpp:162-193]() [core/engine/model/SentenceRerank.cpp:291-394]() [core/engine/model/SentenceRerank.cpp:469-523]() [core/engine/model/SentenceRerank.cpp:525-581]() [core/engine/model/SentenceRerank.cpp:623-666]() [core/engine/model/SentenceRerank.cpp:668-732]()

## 模型檔與運算

`sentence.bin` 有三種格式：

| 標頭 | 權重 | 載入函式 |
|---|---|---|
| `PKSM0001` | FP16（單向 GPT-2） | `loadFp16()` |
| `PKSM0002` | 每列對稱量化 INT8（單向 GPT-2） | `loadQuantized()` |
| `PKSM0003` | Group-32 對稱量化 INT4 搭配逐列 INT8 詞嵌入（單向 GPT-2） | `loadQuantized()` |
| `PKBM0001` / `PKBM0002` | INT8 / Group-32 INT4（可選雙向遮罩語言模型 `bidir.bin`） | `loadPkbm()` |

權重留在唯讀映射中，標頭、偏差值與縮放係數則複製到記憶體。若模型目錄同時存在 `bidir.bin`，重排器在單向模型找出相近候選（分數差在門檻內且輸入含左文達 3 字以上）後，會再對差異字位以雙向語境評分並加權融合；最後一層僅針對遮罩列執行投影與前饋層，僅單一差異字位時更直接省略全詞表 Softmax。Apple 平台使用 Accelerate，其他平台使用 `ThreadPool.h` 的執行緒池，以及 `SentenceKernels.h` 中依 CPU 指令集選擇的矩陣核心（AVX2、AVX-512、NEON 或一般 C++）。

Linux 執行模型時逐層讀入頁面，跑完一層就釋放，常駐記憶體不必容納整個檔案。Apple 晶片的 macOS 桌面版在組字期間保留可回收的唯讀權重頁，停止打字（60 秒閒置）或記憶體不足時才呼叫 `ReleaseModelPages()` 釋放；Windows 桌面版於精簡雙 Q4 模型（`modelsv2-2026-12-29`：12 層單向 `25.01 MiB` + 16 層雙向 `68.37 MiB`，合計 `93.38 MiB`）下亦預設將兩顆模型的唯讀權重頁保留至閒置 60 秒才歸還（以第三批 300 句在 Ryzen 9 9900X 回放，總工作集峰值約 127–136 MiB、私有提交量約 28–36 MiB），另保留 `PROJECTKEY_LAYER_STREAM=1` 開關可將雙模型切換為逐層串流。

來源：[core/engine/model/SentenceModel.cpp:32-48]() [core/engine/model/SentenceModel.cpp:131-212]() [core/engine/model/SentenceModel.cpp:214-336]() [core/engine/model/SentenceKernels.h:1-49]() [core/engine/model/ThreadPool.h:1-38]() [core/engine/model/SentenceModel.cpp:664-701]() [core/engine/model/SentenceModel.cpp:836-864]() [platforms/macos/Sources/InputController.mm:778-784]()

## 前綴快取

候選句多半有相同開頭，連續兩次按鍵的句子也相近。`SentenceModel::Cache` 以前綴為鍵，保存每個位置的鍵值、輸出與正規化總和，只計算沒有出現過的前綴。

一次評分先將句子排序，使共同前綴相鄰，再把缺少的節點組成批次。快取超過限制時，先刪除單詞替換產生的暫時節點，再刪除這次沒有讀到的節點；仍要使用的前綴及其上層節點會保留。

起始符號的狀態與句子無關，載入模型時就先算好，因此第一次組字不需重算。

來源：[core/engine/model/SentenceModel.h:76-128]() [core/engine/model/SentenceModel.cpp:578-611]() [core/engine/model/SentenceModel.cpp:1051-1100]() [core/engine/model/SentenceModel.cpp:1159-1181]()

## 背景排程

`RefineCoordinator` 由 `Environment` 持有，供所有控制器共用。它只有一個背景執行緒，並遵守「最新工作優先」：新工作取代佇列中的工作，正在執行的工作則因世代編號不同而過期。

```mermaid
stateDiagram-v2
  state "閒置" as Idle
  state "排隊" as Queued
  state "執行" as Running
  state "完成待交付" as Finished
  [*] --> Idle
  Idle --> Queued: submit
  Queued --> Running: 背景執行緒取出
  Queued --> Idle: drop 或 cancel
  Running --> Finished: 結果仍是最新
  Running --> Idle: 已過期
  Finished --> Idle: deliver 或 join
```

背景執行緒不直接改動組字。工作只讀取詞格快照與重排專用的解碼器，完成後由 `post` 通知前端，再由主執行緒呼叫 `deliver()`。套用前還會比對組字的修訂編號，內容已改變就不顯示結果。

模型在批次開始前檢查是否過期，執行批次時也會中途檢查。過期批次的節點從快取移除，先前完成的節點仍可供下次使用。

來源：[core/engine/controller/RefineCoordinator.h:43-97]() [core/engine/controller/RefineCoordinator.h:130-202]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:779-798]() [core/engine/model/SentenceModel.cpp:1101-1128]()

## 按鍵何時等候

| 情況 | 行為 |
|---|---|
| 一般讀音鍵 | 丟棄舊重排，不等候 |
| 只改變組字的刪除與移動鍵 | 丟棄舊重排，不等候 |
| 會依目前句子動作的按鍵，例如送出 | 最多等 30 毫秒 |
| 前端要求已完成的結果 | 逾 30 毫秒後，再等最多 500 毫秒 |

一般等候逾時後，控制器丟棄重排並採用畫面上的句子，避免送出後又改變。候選視窗開啟時不套用重排，因為清單內容以當時的句子為準。

拼音引擎沒有 `refineJob()`，控制器會同步執行 `refine()`。沒有設定 `post` 的前端也同步重排。

簡拼開啟時，注音引擎會把尚未打完的音節也放進詞格。前端延後重排且設定了 `post` 時，控制器以 `setRerankOpen()` 讓這種詞格也參與重排，前面的詞不會因新音節而退回走訪結果。在按鍵執行緒上同步重排的前端則等音節打完，避免每個按鍵都執行模型。

來源：[core/engine/controller/Controller.cpp:32-35]() [core/engine/controller/Controller.cpp:522-604]() [core/engine/controller/Controller.cpp:649-678]() [core/engine/engines/IComposer.h:77-88]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:859-869]() [core/engine/model/LatticeDecoder.cpp:180-185]()

## 平台接法

| 平台 | 背景結果的交付 |
|---|---|
| macOS | 送回主佇列後呼叫 `deliver()` |
| Linux | 由 Fcitx5 的事件派發器送回主迴圈，且只套用到仍有焦點的欄位 |
| Windows | `BackgroundRefine` 實驗旗標開啟時才啟用，由擁有結果的連線輪詢取回 |

旗標開啟時，Windows 伺服器處理延後重排的請求後，可短暫等候第一個前綴批次，讓下一次按鍵有較多快取可用。等候期間不持有全域鎖，也不把未完成的批次當成結果。

平台整體架構見[平台整合架構](platforms.md)。

來源：[platforms/macos/Sources/InputController.mm:785-792]() [platforms/linux/Sources/ProjectKey.cpp:1509-1523]() [platforms/windows/Sources/Server/Session.cpp:58-60]() [platforms/windows/Sources/Server/Session.cpp:154-164]() [platforms/windows/Sources/Server/Server.cpp:760-762]() [platforms/windows/Sources/Server/Server.cpp:803-804]() [core/engine/controller/Controller.h:144-164]()
