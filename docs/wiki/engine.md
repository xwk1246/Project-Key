# 核心引擎架構

`core/engine` 是各平台共用的 C++ 核心：收下按鍵、組出句子、決定候選字與送出的文字，但不直接操作任何作業系統的輸入法 API。

## 分層

核心大致分為四層，依賴方向由上往下，下層不引用上層的標頭；`speech` 只使用 `common`。`common` 放平台與引擎都會用到的型別與工具，`controller` 處理按鍵與狀態，`engines` 是三種語言的組字器，`model` 是詞庫、語言模型與解碼器。

```mermaid
flowchart TD
  subgraph PLATFORMS["platforms/"]
    P["macOS、Windows、Linux、iOS 前端"]
  end
  subgraph CONTROLLER["controller/"]
    C["Controller"]
    E["Environment"]
    RC["RefineCoordinator"]
    DC["DictationController"]
  end
  subgraph ENGINES["engines/"]
    I["IComposer"]
    Z["ZhuyinComposer"]
    Y["PinyinComposer"]
    J["JapaneseComposer"]
  end
  subgraph MODEL["model/"]
    D["LatticeDecoder"]
    L["Lexicon"]
    N["Bigram、CharModel"]
    S["SentenceModel"]
    U["UserChoices、PersonalModel"]
  end
  subgraph SPEECH["speech/"]
    SP["DictationState、SpeechModel、Microphone"]
  end
  subgraph COMMON["common/"]
    K["Client、KeyEvent、Settings"]
  end
  P -->|"KeyEvent"| C
  P --> SP
  C --> E
  C --> DC
  DC --> SP
  C --> I
  E --> RC
  I --> Z
  I --> Y
  I --> J
  Z --> D
  Y --> D
  J --> D
  D --> L
  D --> N
  D --> S
  D --> U
  MODEL --> COMMON
  SPEECH --> COMMON
```

| 目錄或檔案 | 內容 |
|---|---|
| `common/` | `Client`、`KeyEvent`、`Settings`、設定搜尋、學習檔的格式、UTF-8 與檔案工具、候選視窗尺寸 |
| `controller/` | 按鍵、模式切換、候選視窗、顯示、送出後重選、學習存檔的時機、背景重排 |
| `engines/` | `IComposer` 介面與注音、拼音、日文三個實作 |
| `model/` | 詞庫、拼音讀音表、n-gram、格狀解碼、整句模型、個人化資料 |
| `speech/` | 語音辨識，見[語音輸入](speech.md) |
| `OnScreenKeyboard.h`、`DesktopKeyboard.h` | 桌面版螢幕鍵盤的按鍵對應與版面 |

`common/Client.h` 只使用標準函式庫，平台的繪圖程式與 Windows 文字服務引入它時，不會連帶需要引擎的其他部分。

來源：[core/engine/common/Client.h:1-12]() [core/engine/engines/IComposer.h:1-19]() [core/engine/engines/GridComposer.h:1-4]() [core/engine/model/LatticeDecoder.h:1-3]() [AGENTS.md:10-14]()

## 平台介面

平台與核心之間只有兩個方向的資料。輸入方向是 `KeyEvent`：一個 `Key` 列舉值、依系統鍵盤配置打出的字元，以及修飾鍵、數字鍵盤、無聲鍵（dead key）等旗標。字元取自系統配置，所以同一個實體鍵在不同配置下會得到不同的 `characters`。輸出方向是抽象類別 `Client`，由各平台實作。

| `Client` 方法 | 用途 | 必須實作 |
|---|---|---|
| `insertText` | 送出文字並結束組字 | 是 |
| `setComposition` | 更新文件內的組字文字、游標與選取範圍 | 是 |
| `showPanel`、`hidePanel` | 顯示或關閉候選視窗 | 是 |
| `showIndicator`、`beep` | 模式徽章與提示音 | 是 |
| `textBeforeCaret` | 游標前的文字，未知時為空字串 | 是 |
| `knowsTextBeforeCaret` | 上一項是否真的反映文件內容 | 否，預設為真 |
| `hasSelection` | 文件內是否有選取的文字，送出後重選時用來避免取代到選取內容 | 否，預設為假 |
| `showHint`、`hideHint` | 候選視窗旁的 `Tab` 提示 | 否 |
| `showDictation`、`dictate` | 語音輸入的顯示與錄音步驟 | 否 |

候選視窗的全部內容由 `PanelContent` 描述，包含整句預覽、各列候選、選取位置、頁碼與提示鍵帽；平台只負責畫出來。`Composition` 描述文件內的組字文字。兩者的字串是 UTF-8，但游標與範圍以 UTF-16 單位計算，和 TSF 的計數方式一致。

來源：[core/engine/common/Client.h:16-41]() [core/engine/common/Client.h:58-103]() [core/engine/common/Client.h:105-124]() [core/engine/controller/InPlaceReview.h:71-81]()

## 共用狀態 Environment

每個輸入欄位或連線各有自己的 `Controller`，所有工作階段共用的東西則放在 `Environment`：詞庫與模型的 `shared_ptr`、個人化學習資料與檔案路徑、設定物件、中英日模式與全半形開關，以及背景重排的協調器。切換到英文模式會影響全部欄位；若開啟「各 App 獨立模式」，則由 `Controller::showMode` 在焦點改變時換入該 App 的狀態。

平台差異也以 `Environment` 的欄位表示，而不是在核心內判斷作業系統：

- `appTypesUnhandledKeys`：輸入法不處理的鍵會由應用程式自己輸入。macOS 與 Linux 設為真；Windows 不設，因此由核心代為插入字元。
- `candidatesAlwaysOpen`：iOS 使用，打字時就列出候選。
- `hintWindow`：`Tab` 提示有獨立視窗。
- `systemSwitch`：系統另有中英開關，Windows 使用。
- `columnsSpannedBy`：由平台量測候選字寬，回傳佔用的欄數。

日文詞庫與模型不在啟動時讀取，第一次需要時才載入。

來源：[core/engine/controller/Environment.h:64-165]() [core/engine/controller/ModeSwitch.cpp:48-141]() [platforms/linux/Sources/ProjectKey.cpp:1503-1508]() [platforms/windows/Sources/Server/Server.cpp:781-807]() [platforms/ios/Keyboard/KeyboardViewController.mm:148]()

## 組字引擎

`IComposer` 是三個引擎共同的抽象介面，分成狀態查詢、編輯、游標、模型設定、輸出與候選等幾組方法。`Controller` 依設定建立其中一個實作：

- [注音引擎](zhuyin.md)與[日文引擎](japanese.md)繼承 `GridComposer`，兩者都以 McBopomofo 的 `ReadingGrid` 存放讀音。
- [拼音引擎](pinyin.md)自行保存字母與鎖定範圍，不使用 `ReadingGrid`。

三者都把目前的讀音轉成 `Lattice`，交給同一個 `LatticeDecoder` 求出最佳切分；結果是一串 `Segment`，每段記錄文字、讀音、起點、長度、是否可疑與是否由使用者選定。解碼方式見[格狀解碼器與 n-gram](decoder.md)。

```mermaid
classDiagram
  class IComposer {
    <<interface>>
    +typeReadingKey(key) KeyResult
    +segments() Segment[]
    +candidates(segment) string[]
    +choose(segment, value) bool
    +refine() bool
    +refineJob() RefineJob
  }
  class GridComposer {
    <<abstract>>
    #grid_ ReadingGrid
    #segments_ Segment[]
    #walk()*
    #gridLattice() Lattice
  }
  class ZhuyinComposer {
    -refiner_ LatticeDecoder
    -meta_ SlotMeta[]
  }
  class JapaneseComposer {
    -kana_ map
    -addNames(lattice)
  }
  class PinyinComposer {
    -atoms_ Atom[]
    -locks_ Lock[]
    -walk()
  }
  class ZhuyinModel {
    +getUnigrams(reading) Unigram[]
  }
  class LatticeDecoder {
    +decode(lattice) DecodeResult
  }
  IComposer <|-- GridComposer
  IComposer <|-- PinyinComposer
  GridComposer <|-- ZhuyinComposer
  GridComposer <|-- JapaneseComposer
  GridComposer *-- LatticeDecoder
  PinyinComposer *-- LatticeDecoder
  ZhuyinComposer ..> ZhuyinModel : 查詞
```

只有單一引擎才有的功能（日文的假名按鍵、注音的行內英文、拼音的拼寫）留在該引擎的類別上，`Controller` 需要時以 `dynamic_cast` 取得具體型別。`engines/Composer.h` 是包住三個引擎的外層類別，供評估工具與測試使用；`Controller` 直接建立具體引擎，不經過它。

來源：[core/engine/engines/IComposer.h:23-110]() [core/engine/engines/GridComposer.h:23-84]() [core/engine/engines/zhuyin/ZhuyinComposer.h:214-227]() [core/engine/engines/pinyin/PinyinComposer.h:158-177]() [core/engine/engines/japanese/JapaneseComposer.h:130-152]() [core/engine/engines/zhuyin/ZhuyinModel.h:111-118]() [core/engine/model/LatticeDecoder.h:30-39]() [core/engine/controller/Controller.cpp:154-211]() [core/engine/engines/Composer.cpp:9-29]()

## 一次按鍵的路徑

以注音輸入一個音節為例，按鍵進入 `Controller::handleKey` 後，先記錄統計與模式、處理尚未完成的重排，再分派到組字或選字流程。引擎更新讀音並重新解碼，最後由 `refresh` 一次更新組字文字與候選視窗。回傳值表示這個鍵是否已被輸入法處理。

```mermaid
sequenceDiagram
  participant P as 平台程式
  participant C as Controller
  participant E as IComposer
  participant D as LatticeDecoder
  P->>C: handleKey(KeyEvent)
  C->>C: 捨棄或結算上一次重排
  C->>E: typeReadingKey(key)
  E->>D: decode(Lattice)
  D-->>E: Segment 清單
  C->>E: segments()、candidates()
  C->>P: setComposition()
  C->>P: showPanel()
  C-->>P: 已處理
  P->>C: refine() 或 refineAfterKey()
```

最後一步是整句模型重排。解碼器的即時結果先顯示，前端在這個鍵的畫面送出後才要求重排；以 Linux 為例，`handleKey` 之後若 `refinePending()` 為真，就排入一個延後事件呼叫 `refineAfterKey()`。按鍵的細部分派見[控制器與按鍵處理](controller.md)。

來源：[core/engine/controller/Controller.cpp:482-520]() [core/engine/controller/ComposingKeys.cpp:349-382]() [core/engine/controller/Display.cpp:513-562]() [platforms/linux/Sources/ProjectKey.cpp:1377-1390]()

## 執行緒模型

`Controller`、引擎與 `Environment` 都沒有自己的鎖，假設由同一條執行緒（或由平台以鎖序列化）呼叫。例外只有整句模型重排：`RefineCoordinator` 擁有一條背景執行緒，由所有控制器共用。

```mermaid
flowchart TD
  A["Controller::submitRefine()"] -->|"RefineJob 與世代編號"| Q["佇列，只留最新工作"]
  Q --> W["背景執行緒執行 decode"]
  W -->|"仍是最新世代"| R["保存結果並呼叫 post"]
  W -->|"已過期"| X["丟棄"]
  R --> V["平台主執行緒呼叫 deliver()"]
  V --> S["Controller::onRefineReady()"]
  S --> T["組字未變才套用"]
```

重點規則如下：

- 平台以 `setPost` 提供「請主執行緒稍後呼叫 `deliver()`」的方法。未設定時沒有背景執行緒，重排改為同步執行。背景執行時，注音尚未加聲調的音節也會一起重排；同步執行時則等音節結束，避免每個鍵都重排一次。
- 每個工作有世代編號，新工作取代佇列中的舊工作；執行中的舊工作在下一個檢查點停止。
- 工作只讀取快照後的 `Lattice` 與一個獨立的解碼器，結果套用前再比對組字版本，組字已改變就不套用。
- 會修改詞庫或學習資料的動作（選字、重新載入自訂詞等）先呼叫 `cancelAndWait()`，確保背景工作不再讀取。

macOS 以主佇列、Linux 以事件迴圈的排程器呼叫 `deliver()`。Windows 伺服器預設同步重排；登錄檔的 `BackgroundRefine` 實驗旗標開啟時才使用背景執行緒，此時 `post` 是空函式，由持有鎖的管線連線以輪詢方式取回結果。目前只有注音引擎提供背景工作；拼音只在 `refine()` 內同步重排，日文則在每次解碼時就完成重排。

來源：[core/engine/controller/RefineCoordinator.h:1-5]() [core/engine/controller/RefineCoordinator.h:43-97]() [core/engine/controller/RefineCoordinator.h:155-202]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:779-798]() [core/engine/engines/IComposer.h:78-88]() [core/engine/controller/Controller.cpp:522-526]() [platforms/macos/Sources/InputController.mm:785-792]() [platforms/linux/Sources/ProjectKey.cpp:1512-1523]() [platforms/windows/Sources/Server/Session.cpp:154-164]() [platforms/windows/Sources/Server/Server.cpp:761-762]() [platforms/windows/Sources/Server/Server.cpp:803-804]()

## 螢幕鍵盤

桌面版螢幕鍵盤的行為也放在核心。`OnScreenKeyboard.h` 定義四個頁面（注音、拼音、英文、符號）的 4×10 按鍵與底列，並把點擊轉成 `KeyEvent` 或直接輸入的文字，因此點擊與實體鍵盤走同一條 `handleKey` 路徑。`DesktopKeyboard.h` 供 Windows 與 Linux 使用，計算各按鍵、候選與標題列的位置，並判斷點擊命中哪個項目；它不繪圖，文字寬度由平台傳入量測函式。macOS 的面板只使用前者。

來源：[core/engine/OnScreenKeyboard.h:1-43]() [core/engine/OnScreenKeyboard.h:178-222]() [core/engine/DesktopKeyboard.h:11-53]() [core/engine/DesktopKeyboard.h:185-228]()
