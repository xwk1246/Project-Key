# 模型與詞庫訓練

`tools` 內的程式負責產生詞庫、n-gram、整句模型與語音模型檔。一般建置只下載已發布的模型；需要改善詞彙或重新訓練時，才執行這裡的流程。

## 產物與工具

| 產物 | 主要工具 | 使用者 |
|---|---|---|
| `data.txt` | `supplement.py`、`mine.cpp` | [詞庫](lexicon.md) |
| `data.txt.pklx` | `compile-lexicon.py` | `FlatLexicon` |
| `bigram.bin` | `train.cpp` | [解碼器](decoder.md) |
| `chars.bin` | `chars.cpp` | 字元 n-gram |
| `sentence.bin` | `tools/lm-trainer` | [整句模型](sentence-model.md) |
| `japanese-context.bin` | `japanese_context.py` | 日文詞類連接 |
| `japanese-sentence.bin` | `tools/lm-trainer` | 日文整句重排 |
| `speech.gguf` 與編碼器 | `convert_blackbear.py` | [語音輸入](speech.md) |

```mermaid
flowchart TD
  A["公開語料"] --> B["清理與轉換用字"]
  D["McBopomofo 詞庫"] --> E["補充與校正詞彙"]
  B --> E
  E --> F["data.txt"]
  F --> G["斷詞"]
  B --> G
  G --> H["bigram.bin"]
  B --> I["chars.bin"]
  B --> J["字元編號語料"]
  J --> K["GPT-2 訓練"]
  K --> L["sentence.bin"]
```

來源：[tools/bigram-trainer/train.sh:38-70]() [tools/lm-trainer/prepare.py:1-14]() [tools/lm-trainer/export.py:1-20]() [tools/speech-model/convert_blackbear.py:1-10]()

## 本機訓練與發布模型

`train.sh` 是本機的輕量流程。它使用一個中文維基百科分片，存在公報文字時也一併加入，並產生 `data.txt`、`bigram.bin` 與 `chars.bin`。它不訓練 `sentence.bin`，結果也不等同發布的模型。

發布模型使用多個來源的臺灣繁體中文語料，成分與授權列在 `MODELS-NOTICE.txt`。因此不能只執行 `train.sh` 來重現發布檔。

執行 `train.sh` 前，須先由 macOS 建置流程取得 McBopomofo 詞庫。兩個參數分別是字數上限與詞對的最低次數，預設為 2 億字與 3 次。

來源：[tools/bigram-trainer/train.sh:1-52]() [tools/bigram-trainer/MODELS-NOTICE.txt:8-60]()

## 建立詞庫

`supplement.py` 依序處理詞庫，每一步的輸出是下一步的輸入：

1. 加入 libchewing 有而 McBopomofo 沒有的詞。
2. 由 `mine.cpp` 從語料找出常相鄰、但詞庫未收錄的組合。
3. 加入路名與地名，並把 `standard-punctuation.txt` 的標準鍵盤標點放在最前面。詞庫保留每個標點第一次出現的列，因此這份檔案決定標點候選的順序。
4. 依單字在語料中的實際讀音，調整多音字分數。
5. 套用回報詞彙與排除清單。排除清單也移除「周一」「周年」等寫法，改用「週」。

不同來源的次數尺度不同，不能直接當作詞庫分數。工具以兩邊都有的詞做迴歸，並依詞長分組，再把次數換算到原詞庫的尺度。探勘的詞還須通過次數、相關程度與包含關係的檢查，避免收入較長詞的片段。

讀音校正必須放在合併之後，而且只能執行一次；重複執行會再次降低分數。完成後由 `check-dictionary.py` 檢查回報詞彙、排除清單與標點順序，通過後才寫成 `data.txt`。

`rebase` 用於 McBopomofo 更新詞庫的情況。它把新版的修正帶入已發布的詞庫，不重新訓練 n-gram。

來源：[tools/bigram-trainer/train.sh:54-67]() [tools/bigram-trainer/standard-punctuation.txt:1-24]() [tools/bigram-trainer/rejected-terms.tsv]() [tools/bigram-trainer/supplement.py:1-44]() [tools/bigram-trainer/mine.cpp:1-10]() [tools/bigram-trainer/reading_shares.py:1-11]()

## 訓練 n-gram

`train.cpp` 先用詞庫切開每段連續漢字，再計算詞對與三詞組。每段前後加入邊界詞，讓模型學到哪些詞常在句首或句尾。低於最低次數的項目不寫入檔案，但計算機率的分母仍包含它們。

`chars.cpp` 不斷詞，直接計算連續字元。它使用 0.75 的絕對折扣，把折扣釋出的機率交給較短的上下文。被次數門檻捨棄的部分不分配給退避，避免沒見過的組合分數過高。

兩個程式直接使用引擎的 `Bigram` 與 `CharModel` 程式碼寫檔，因此訓練端與執行端共用同一份檔案格式定義。

來源：[tools/bigram-trainer/train.cpp:50-126]() [tools/bigram-trainer/chars.cpp:1-50]() [tools/bigram-trainer/train.sh:38-41]() [tools/bigram-trainer/train.sh:68-69]()

## 訓練整句模型

`prepare.py` 把語料切成漢字句，移除句內標點，並在數字、拉丁字母與句末標點處斷開。這與組字區送入模型的形式一致。每 100 句保留一句作驗證，次數不足的字改為未知符號。

`train.py` 建立字元級 GPT-2，提供四種大小，預設上下文為 64 個符號。除了預測下一字的損失，還可加入：

| 選項 | 用途 |
|---|---|
| `--margin-loss` | 拉開正確字與最強競爭字的差距 |
| `--distill-teacher` | 以較大的模型作為教師 |
| `--self-norm` | 讓模型不需完整計算正規化總和 |
| `--init` | 從既有模型繼續訓練 |

語料中較少見的用法另有資料產生工具。`colloquial.py` 補充口語虛詞，`homophones.py` 平衡同音詞的出現次數，`engine_pairs.py` 找出引擎在沒有整句模型時的錯誤。`contrast.py` 以正確句與同音錯句成對訓練，目標更接近輸入法實際要做的選擇。

發布的 `sentence.bin` 在主要訓練後還經過數次微調。`models-2026-12-25` 新增的一次使用臺灣用語的同音混淆句對，再與先前的權重等權平均。

`export.py` 將權重寫成引擎格式，可選 FP16 或每列對稱量化的 INT8。

以 `train.sh` 留下的語料訓練小型模型的指令如下。`train.py` 沒有 CUDA 時會改用 CPU：

```sh
python3 -I tools/lm-trainer/prepare.py <資料目錄> < tools/bigram-trainer/.cache/text-200000000.txt
python3 tools/lm-trainer/train.py <資料目錄> <模型目錄> --size small
python3 tools/lm-trainer/export.py <模型目錄> tools/bigram-trainer/.cache/sentence.bin
```

來源：[tools/lm-trainer/prepare.py:1-98]() [tools/lm-trainer/train.py:24-90]() [tools/bigram-trainer/train.sh:25]() [tools/lm-trainer/colloquial.py:1-12]() [tools/lm-trainer/homophones.py:1-12]() [tools/lm-trainer/engine_pairs.py:1-10]() [tools/lm-trainer/contrast.py:1-16]() [tools/bigram-trainer/MODELS-NOTICE.txt:62-84]() [tools/lm-trainer/export.py:1-64]()

## 日文資料

日文詞庫與 n-gram 使用獨立的發布標籤。詞類連接資料由 Mozc 詞庫產生，人名來自 JMnedict，郵遞地名另行整理。這些查詢資料直接放在 `core/data`。

日文整句模型使用相同的訓練與匯出程式，但由 `prepare_japanese.py` 保留漢字、平假名與片假名。訓練文字會排除測試集的句子，降低評測受污染的風險。

來源：[tools/bigram-trainer/JAPANESE.md:1-30]() [tools/bigram-trainer/jmnedict.py:1-6]() [tools/bigram-trainer/fetch-models.sh:29-42]() [tools/lm-trainer/JAPANESE.md:1-30]() [tools/lm-trainer/prepare_japanese.py:1-22]()

## 發布與更新

```mermaid
flowchart TD
  A["訓練完成的檔案"] --> B["建立 models-日期 預先發布版本"]
  B --> C["更新 fetch-models.sh 的 TAG"]
  C --> D["更新 models.sha256"]
  D --> E["新建置下載並驗證"]
  B --> F["設定程式提供模型更新"]
  F --> G["引擎載入較新的完整目錄"]
```

`fetch-models.sh` 下載固定標籤的檔案，核對 SHA-256，再寫入 `models-version.txt`。設定程式也能下載較新的模型；`ModelsDirectory()` 只採用版本檔與目錄名稱相符且比內建版本新的目錄，因此中斷的下載不會被載入。

已安裝的程式可能取得新模型，所以檔案格式必須維持相容。格式需要改變時，使用新的標籤前綴，避免舊程式下載無法讀取的檔案。

模型變更後應以固定題組比較結果，見[選字評測](benchmark.md)。程式版本的流程見[發行與更新](release.md)。

來源：[tools/bigram-trainer/fetch-models.sh:1-47]() [core/engine/model/Models.h:13-44]() [core/engine/controller/Environment.cpp:75-127]()
