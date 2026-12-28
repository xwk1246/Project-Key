# 專案總覽

Project Key 是一套跨平台中文輸入法，支援注音、拼音與日文輸入，並以本機模型做整句選字。程式碼分成一份共用的 C++20 引擎，以及 macOS、Windows、Linux、iOS 各自的前端。

## 引擎與平台的分界

平台前端把系統事件轉成 `KeyEvent`，交給 `Controller::handleKey`。回傳 `true` 表示輸入法已處理這個按鍵，`false` 表示應交還給應用程式。引擎不直接碰視窗、系統 API 或應用程式的文字欄位，需要改變畫面或文字時，一律呼叫 `Client` 介面，由各平台實作。

`Client.h` 只依賴標準函式庫。候選視窗的內容由 `PanelContent` 描述，組字區由 `Composition` 描述，前端只負責把這些資料畫出來。所以按鍵規則、選字、模式切換與學習都只有一份實作，平台之間的差異集中在事件來源、繪製與儲存方式。

| 介面 | 方向 | 內容 |
|---|---|---|
| `KeyEvent` | 平台 → 引擎 | 按鍵與修飾鍵狀態 |
| `Client::insertText`、`setComposition` | 引擎 → 平台 | 送出文字、更新組字區 |
| `Client::showPanel`、`hidePanel` | 引擎 → 平台 | 候選視窗的內容與收起 |
| `Client::textBeforeCaret` | 引擎 → 平台 | 取得游標前的文字作為上下文 |

來源：[core/engine/common/Client.h:1-41]() [core/engine/common/Client.h:59-124]() [core/engine/controller/Controller.h:1-40]()

## 系統全貌

```mermaid
flowchart TD
  subgraph APPS["應用程式的行程"]
    APP["應用程式"]
    DLL["TextService<br/>ProjectKey.dll（Windows）"]
  end
  subgraph HOSTS["載入引擎的行程"]
    MAC["macOS<br/>PKInputController"]
    SRV["Windows<br/>ProjectKeyServer.exe"]
    LIN["Linux<br/>Fcitx5 與 projectkey.so"]
    IOS["iOS<br/>KeyboardViewController"]
  end
  subgraph CORE["core/engine"]
    CTL["controller<br/>Controller、Environment"]
    ENG["engines<br/>注音、拼音、日文"]
    MOD["model<br/>Lexicon、LatticeDecoder、SentenceModel"]
  end
  subgraph FILES["本機檔案"]
    DATA["詞庫與模型<br/>data.txt、bigram.bin、chars.bin、sentence.bin、bidir.bin"]
    USER["個人資料<br/>phrases.txt、choices.txt、personal.txt"]
  end
  APP --> DLL
  DLL -->|"named pipe"| SRV
  APP -->|"InputMethodKit"| MAC
  APP -->|"Fcitx5"| LIN
  APP -->|"鍵盤擴充功能"| IOS
  MAC --> CTL
  SRV --> CTL
  LIN --> CTL
  IOS --> CTL
  CTL --> ENG
  CTL --> MOD
  ENG --> MOD
  MOD --> DATA
  MOD --> USER
```

macOS、Linux 與 iOS 的前端在自己的行程內建立 `Controller`。Windows 的文字服務是載入每個應用程式的 DLL，詞庫與模型則由每個登入工作階段一個的伺服器行程持有，兩者以 named pipe 溝通，應用程式不必各自載入一份模型。

來源：[platforms/macos/Sources/InputController.mm:1538]() [platforms/windows/Sources/Server/Server.cpp:444-455]() [platforms/ios/Keyboard/KeyboardViewController.mm:759]() [platforms/linux/Sources/ProjectKey.cpp:880-892]() [platforms/windows/README.md:7-13]()

## 引擎內部的分工

`Controller` 處理按鍵規則與候選視窗的狀態，實際的組字交給 `IComposer` 的實作。注音、拼音與日文各有一個 composer，共用同一組介面，所以 `Controller` 的多數流程不需要知道目前是哪一種讀音系統。

`Environment` 保存整個輸入法共用的狀態：詞庫、雙字組與字元模型、整句模型、使用者詞彙、選字紀錄、設定，以及中、英、日模式。模式放在這裡，不放在 `Controller`，因此所有輸入工作階段共用同一個中英開關。日文詞庫在第一次需要時才讀取，沒有啟用日文時不占用記憶體。

整句重排是可延後的工作。前端可以先顯示按鍵結果，再由 `refine()` 在背景重排，結果經 `RefineCoordinator` 送回。會改變模型或學習資料的操作，必須先停止正在執行的重排。

| 位置 | 職責 | 相關頁面 |
|---|---|---|
| `core/engine/controller` | 按鍵、模式、候選視窗、送出後重選、背景重排的排程 | [控制器與按鍵處理](controller.md) |
| `core/engine/engines` | 各讀音系統的組字 | [核心引擎架構](engine.md) |
| `core/engine/model` | 詞庫、解碼器、統計模型、學習紀錄 | [整句選字流程](conversion.md) |
| `core/engine/speech` | 麥克風與語音辨識 | [語音輸入](speech.md) |
| `core/engine/common` | 前端與引擎共用的型別、設定、設定搜尋與更新檢查 | [設定與儲存](settings.md) |

來源：[core/engine/engines/IComposer.h:1-110]() [core/engine/controller/Environment.h:65-165]() [core/engine/controller/Controller.h:135-168]()

## 儲存庫配置

| 資料夾或檔案 | 內容 |
|---|---|
| `core/engine` | 共用引擎與其測試 |
| `core/data` | 隨程式版本管理的資料：倉頡碼、emoji、英文詞表、日文句子模型、簡繁對照表、更新日誌 |
| `platforms/macos`、`windows`、`linux`、`ios` | 各平台的前端、設定視窗、建置與安裝指令碼 |
| `tools` | 訓練、下載、檢查、評測與產生程式碼的工具 |
| `tests` | 凍結的評測集與回放紀錄 |
| `distribution` | 發行說明與測試版說明 |
| `docs` | 使用說明、設定搜尋說明、評測結果、效能紀錄與這份 wiki |
| `AGENTS.md`、`SECURITY.md` | 程式碼審查規則（含核心各層的依賴方向）與安全規則 |
| `MCBOPOMOFO_COMMIT`、`LLAMA_RELEASE` | 外部原始碼的固定版本 |

中文詞庫、雙字組、字元與整句模型不在儲存庫內，建置前由 `fetch-models.sh` 從模型發行版下載，並核對 SHA-256。

來源：[core/engine]() [core/data]() [tools/bigram-trainer/fetch-models.sh:1-47]() [MCBOPOMOFO_COMMIT]() [LLAMA_RELEASE]() [AGENTS.md:8-16]() [SECURITY.md]()

## 外部元件

- **McBopomofo**：提供注音音節與鍵盤配置、格狀圖，以及基礎詞典。Linux 的 `engine` 函式庫連結 `McBopomofoLMLib`、`MandarinLib` 與 `gramambular2_lib`，其他平台使用同一份固定的 commit。
- **llama.cpp**：只供語音輸入使用。建置時沒有提供 `PROJECTKEY_LLAMA`，輸入法照常可用，但沒有語音功能。macOS 與 Linux 的語音模型在獨立的輔助程式內執行，不占用輸入法行程的記憶體。
- **Sparkle**：macOS 用來檢查並驗證更新來源，不負責自動安裝。

來源：[platforms/linux/CMakeLists.txt:51-83]() [platforms/macos/build.sh:39-66]() [platforms/macos/Sources/Updater/Info.plist:10-16]()

## 閱讀順序

| 目的 | 頁面 |
|---|---|
| 在本機建出可執行的版本 | [從原始碼建置](build.md) |
| 了解按鍵如何變成文字 | [控制器與按鍵處理](controller.md)、[候選字、顯示與送出後重選](candidates.md) |
| 了解讀音處理 | [注音引擎](zhuyin.md)、[拼音引擎](pinyin.md)、[日文引擎](japanese.md)、[中英混打與模式切換](mixed-input.md) |
| 了解選字 | [整句選字流程](conversion.md)、[詞庫](lexicon.md)、[格狀解碼器與 n-gram](decoder.md)、[整句模型與背景重排](sentence-model.md)、[個人化與學習紀錄](personalization.md) |
| 修改平台前端 | [平台整合架構](platforms.md)、[macOS](macos.md)、[Windows 文字服務與伺服器](windows.md)、[Linux（Fcitx5）](linux.md)、[iOS 鍵盤](ios.md) |
| 重新訓練模型 | [模型與詞庫訓練](training.md) |
| 驗證修改與發行 | [品質保證總覽](quality.md)、[測試與 CI](testing.md)、[選字評測](benchmark.md)、[發行與更新](release.md) |

來源：[core/engine]() [platforms]() [tools]() [tests]()
