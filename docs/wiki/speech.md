# 語音輸入

語音輸入在裝置上錄音並辨識，再把結果送進目前的文字欄位。共用引擎負責按鍵狀態、模型選擇與文字整理，平台負責麥克風權限、背景工作與回到正確的欄位。

## 支援條件

語音功能依賴 llama.cpp，建置時未提供該原始碼就不包含辨識器。macOS、Windows 與 Linux 有平台接線；iOS 鍵盤不使用這組元件。使用者還須下載至少一個語音模型並開啟語音輸入。

模型只在 CPU 執行。Linux 與 macOS 把模型放在獨立的輔助程式，Windows 則由輸入法伺服器中的工作執行緒載入。

來源：[platforms/linux/CMakeLists.txt:58-83]() [platforms/macos/build.sh:149-155]() [platforms/windows/Sources/Server/Server.cpp:168-191]() [core/engine/speech/SpeechModel.cpp:59-84]()

## 按鍵狀態

錄音鍵預設為右 Alt（macOS 為右 Option）。按住時錄音，放開後辨識；快速按兩下則進入免按住模式，再按一次才結束。

```mermaid
stateDiagram-v2
  state "閒置" as Idle
  state "按住錄音" as Holding
  state "免按住錄音" as HandsFree
  state "辨識中" as Transcribing
  [*] --> Idle
  Idle --> Holding: 按下
  Holding --> Idle: 短按或被其他按鍵中斷
  Idle --> HandsFree: 400 毫秒內再次按下
  Holding --> Transcribing: 按住至少 250 毫秒後放開
  HandsFree --> Transcribing: 再按一次
  HandsFree --> Idle: Esc
  Holding --> Transcribing: 錄滿 60 秒
  HandsFree --> Transcribing: 錄滿 60 秒
  Transcribing --> Idle: 完成或取消
```

免按住錄音開始後 500 毫秒內再按一次，會視為取消。錄音超過 30 秒後按 Esc，需要再按一次確認，避免誤刪較長的內容。最後 10 秒顯示倒數；開始 1.5 秒後仍沒有聲音時顯示提示。

`DictationState` 由所有輸入工作階段共用，因為麥克風與模型只有一組。`DictationController` 只處理狀態，實際錄音與辨識透過 `Client::dictate()` 交給平台。

來源：[core/engine/controller/DictationController.h:12-54]() [core/engine/controller/DictationController.cpp:12-141]() [core/engine/speech/Dictation.h:18-40]()

## 從錄音到文字

```mermaid
sequenceDiagram
  participant K as 按鍵處理
  participant D as DictationController
  participant P as 平台端
  participant S as 語音模型
  K->>D: 開始
  D->>P: kRecord
  P->>P: 錄音並預先載入模型
  P-->>D: 回報音量
  K->>D: 結束
  D->>P: kTranscribe
  P->>S: 音訊與詞彙提示
  S-->>P: 辨識文字
  P-->>D: insertDictation()
  D-->>K: 整理後送出
```

`Microphone` 透過 miniaudio 錄製 16 kHz 單聲道音訊，停止後剪去前後靜音。模型載入可與錄音並行，因此不必等模型就緒才開始說話。

錄音期間，已說的內容以組字文字顯示在欄位中。`DictationPreview` 只重讀最後幾秒，超過 8 秒就在停頓處切開並保留前段，更新速度不隨錄音長度變慢。錄音結束時若仍在辨識即時文字，模型會中途停止，再以整段錄音重新辨識，結果取代先前顯示的文字，因此兩者的用字與標點可能不同。欄位正在組字、選字，或使用獨立輸入視窗時，不顯示即時文字。開始顯示前若有選取的文字也不顯示，以免取代它；已開始顯示後則不再檢查選取範圍。

辨識結果會移除子句開頭的「嗯」「呃」「欸」。目前若有組字或候選視窗，文字先保留，等組字結束再送出，避免插入未完成的輸入。送出的文字也會依[個人化](personalization.md)設定參與學習。

來源：[core/engine/speech/Microphone.cpp:40-114]() [core/engine/speech/Dictation.h:42-114]() [core/engine/speech/DictationPreview.h:1-76]() [core/engine/speech/SpeechModel.h:25-28]() [core/engine/controller/Controller.cpp:407-449]() [platforms/linux/Sources/ProjectKey.cpp:987-1040]()

## 模型選擇

| 模型 | 資料夾 | 自動選擇時用於 |
|---|---|---|
| 台灣黑熊（BlackBear-ASR） | `blackbear` | 中文模式 |
| Qwen3-ASR 0.6B | `speech` | 英文與日文模式 |

使用者可以改為替各模式指定模型。只下載一個模型時，所有模式都使用它。兩者都已下載且採自動選擇時，首選模型載入失敗會改用另一個；手動指定則不自行替換。

選擇在錄音開始時決定。錄音途中切換輸入模式，只影響下一次錄音。

來源：[core/engine/controller/Environment.h:216-252]() [core/engine/common/Settings.h:100-116]() [core/engine/speech/SpeechModel.h:1-6]()

## 辨識器

兩種模型都以 `speech.gguf` 與 `speech-encoder.gguf` 組成。`SpeechModel::load()` 讀取編碼器檔的架構名稱，決定由哪個實作處理。

### Qwen3-ASR

此路徑由 llama.cpp 的 mtmd 處理音訊。提示固定要求繁體，並加入最多 50 個使用者詞彙。輸出採貪婪解碼，再移除模型附加的語言標記。

### BlackBear-ASR

`BlackBear` 直接以 ggml 建立運算圖。編碼器把音訊轉成每秒 12.5 個影格，再由含 Mamba2 與注意力層的語言模型產生文字。

超過 30 秒的錄音會切成最多 25 秒的區段，切點選在附近最安靜的位置。解碼器會偵測句尾重複，避免模型陷入迴圈。含數字的詞不放進提示，因為模型可能寫出提示中的數字，而不是實際聽到的內容。

模型權重以檔案映射讀取，模型檔由 `tools/speech-model/convert_blackbear.py` 轉換。

來源：[core/engine/speech/SpeechModel.cpp:16-84]() [core/engine/speech/SpeechModel.cpp:93-143]() [core/engine/speech/BlackBear.h:1-34]() [core/engine/speech/BlackBear.cpp:46-56]() [core/engine/speech/BlackBear.cpp:253-283]() [core/engine/speech/BlackBear.cpp:812-895]()

## 詞彙提示

`DictationWords()` 提供兩類詞：使用者詞彙檔中允許語音使用的詞，以及最近自動學到的新詞。檔案後方較新的詞先送出。標有 `@nospeech`、`@zhuyin` 或 `@pinyin` 的詞不提供給語音模型，即使學習紀錄中也有相同的詞。

提示只影響模型偏好的寫法，不保證結果一定採用該詞。詞彙格式見[詞庫](lexicon.md)。

來源：[core/engine/controller/Environment.cpp:231-252]() [core/engine/common/SharedPhrases.h:11-31]()

## 輔助程式與通訊

Linux 與 macOS 以標準輸入與輸出連接輔助程式。輔助程式載入模型後，先回傳取樣率；之後每個請求包含音訊與詞彙，回應則是一段 UTF-8 文字。音訊、詞彙與文字都有長度前綴與上限，讀到異常長度就中止。

獨立行程有兩項作用：語音模型不占用輸入法行程的記憶體，辨識程式異常結束時也不影響輸入法。輔助程式異常結束時，該次錄音沒有結果，下一次錄音會重新啟動它。

關閉語音輸入時，平台關閉管線並結束輔助程式，讓系統收回模型記憶體。取消辨識不必等模型停止；世代編號不符的回答會被丟棄。

來源：[core/engine/speech/SpeechProtocol.h:1-103]() [core/engine/speech/SpeechHelper.cpp:1-59]() [platforms/linux/Sources/ProjectKey.cpp:1057-1190]() [platforms/macos/Sources/InputController.mm:238-325]()

## 平台差異

| 平台 | 錄音 | 辨識 | 結果送往 |
|---|---|---|---|
| macOS | 主執行緒控制 | 序列佇列與輔助程式 | 主佇列 |
| Windows | 伺服器 | 伺服器的工作執行緒 | 發出請求的連線 |
| Linux | Fcitx5 執行緒控制 | 工作執行緒與輔助程式 | 目前焦點或原欄位 |

Linux 的 Wayland 輸入法不能把文字送到沒有焦點的欄位，因此結果會保留到 Project Key 的欄位取得焦點。Windows 工作執行緒閒置五分鐘後，只保留最近使用的模型。

來源：[platforms/macos/Sources/InputController.mm:177-294]() [platforms/windows/Sources/Server/Server.cpp:244-343]() [platforms/windows/Sources/Server/Server.cpp:462-492]() [platforms/windows/Sources/Server/Server.cpp:562-607]() [platforms/linux/Sources/ProjectKey.cpp:1747-1809]()
