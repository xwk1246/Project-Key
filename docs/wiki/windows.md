# Windows 文字服務與伺服器

Windows 版分成兩個主要部分：載入每個應用程式的 TSF 文字服務 `ProjectKey.dll`，以及每個登入工作階段一個的伺服器行程 `ProjectKeyServer.exe`。前者只轉送按鍵與改寫文件，後者持有引擎、模型與學習資料，並繪製候選視窗。設定程式與安裝流程見 [Windows 設定程式與安裝](windows-settings.md)。

## 行程分工

TSF 會把文字服務載入到使用者打字的每個行程，而且應用程式關閉前不會換成新版。因此 DLL 刻意做得很少：它回報按鍵與游標位置、執行伺服器回覆的動作，其餘判斷都在伺服器。更新伺服器後，選字、排序與視窗外觀在所有已開啟的應用程式同時生效，不必重新啟動它們。

```mermaid
flowchart TD
  A["應用程式"] -->|"TSF 按鍵事件"| B["TextService（ProjectKey.dll）"]
  B --> C["EngineClient"]
  C -->|"具名管道"| D["ProjectKeyServer.exe"]
  D --> E["Controller 與引擎"]
  D --> F["Panels 執行緒"]
  F --> G["候選視窗與模式標記"]
  E -->|"回覆動作"| C
  B -->|"edit session"| A
```

| 部分 | 職責 |
|---|---|
| `Sources/TextService` | TSF 介面、組字區改寫、語言列按鈕、管道用戶端 |
| `Sources/Server` | 連線、共用引擎、語音輸入、候選視窗與螢幕鍵盤 |
| `Sources/Secure` | 安全桌面用的行程內引擎 `ProjectKeySecure.dll` |
| `Sources/Common` | 協定、版面量測、登錄檔與路徑、語音鍵比對 |
| `compat`、`Tests` | 編譯相容標頭與測試 |

DLL 匯出 COM 的註冊函式。註冊時寫入 `HKLM` 的 `InprocServer32`、zh-TW 語言設定檔，並登記鍵盤、顯示屬性、沉浸式介面、系統匣與 UI 元素等類別，讓市集應用程式與開始功能表也能使用。其中 `TIPCAP_COMLESS` 讓輸入法也能在沒有初始化 COM 的執行緒啟用；Minecraft 26.2 以前使用的 GLFW 就是如此，少了這個類別，Windows 不會載入文字服務。因此 `ActivateEx` 啟用時不可使用 `CoCreateInstance`。

來源：[platforms/windows/Sources/TextService/TextService.h:1-36]() [platforms/windows/Sources/TextService/Dll.cpp:75-133]() [platforms/windows/Sources/Server/Server.cpp:1-4]() [platforms/windows/Sources/Server/CandidateWindow.h:1-5]()

## 類別與協定資料

DLL 與伺服器只透過 `Protocol.h` 的 `Message` 與 `Reply` 交換資料。每條管道連線對應一個 `Connection`。它繼承 `Session`，由 `Session` 擁有該連線的 `Controller` 與 `Recorder`；`Connection` 只處理伺服器才提供的請求。

```mermaid
classDiagram
  namespace ProjectKeyDll {
    class TextService {
      +OnTestKeyDown()
      +OnKeyDown()
      -pending_ Reply
    }
    class EngineClient {
      +send(message) Reply
      +takeNewSession() bool
    }
    class Mirror {
      +follow(owner, server)
    }
    class CandidateList
    class LangBarButton
  }
  namespace ProtocolH {
    class Message {
      +type Request
      +key KeyEvent
      +context string
      +place Place
    }
    class Reply {
      +handled bool
      +englishMode bool
      +refine bool
    }
    class Operation {
      +op Op
      +text string
      +composition Composition
      +panel PanelContent
    }
  }
  namespace ProjectKeyServerExe {
    class Connection {
      +run()
      -serve(message) string
    }
    class Session {
      +answer(message) string
    }
    class Recorder {
      +reply Reply
    }
    class Controller
  }
  TextService *-- EngineClient
  TextService *-- Mirror
  TextService --> CandidateList
  TextService --> LangBarButton
  EngineClient ..> Message : 送出
  EngineClient ..> Reply : 收到
  Connection ..> Message : 讀取
  Session <|-- Connection
  Session *-- Recorder
  Session *-- Controller
  Controller --> Recorder : Client 介面
  Recorder *-- Reply
  Reply *-- "*" Operation
```

來源：[platforms/windows/Sources/TextService/TextService.h:28-36]() [platforms/windows/Sources/TextService/TextService.h:153]() [platforms/windows/Sources/TextService/TextService.h:236-253]() [platforms/windows/Sources/TextService/EngineClient.h:18-58]() [platforms/windows/Sources/TextService/Mirror.h:16-44]() [platforms/windows/Sources/Common/Protocol.h:303-315]() [platforms/windows/Sources/Common/Protocol.h:386-415]() [platforms/windows/Sources/Server/Session.h:28-77]() [platforms/windows/Sources/Server/Session.h:82-118]() [platforms/windows/Sources/Server/Server.cpp:416-648]()

## 文字服務的生命週期

`TextService` 每個 UI 執行緒一個。`ActivateEx` 掛上按鍵、焦點與組字等事件接收器，建立語言列按鈕、接收點擊用的隱藏訊息視窗與候選清單 UI 元素，再送出一次 `kState` 請求；這次請求同時啟動伺服器並取得目前的中／英狀態。`Deactivate` 依相反方向解除。

焦點改變時，服務先以 `kDeactivate` 讓組字中的內容送出，再以 `kShowMode` 要求顯示模式標記。應用程式自行結束組字時，服務送出 `kReset`，使伺服器端的組字狀態與文件一致。

系統的「開啟／關閉輸入法」compartment 也與中／英模式同步，因此 Ctrl+Space 切換的是同一個狀態。輸入欄停用鍵盤時，按鍵直接交回應用程式。

來源：[platforms/windows/Sources/TextService/TextService.cpp:200-371]() [platforms/windows/Sources/TextService/TextService.cpp:375-478]() [platforms/windows/Sources/TextService/TextService.cpp:1894-1932]()

## 一次按鍵的流程

TSF 先以測試階段詢問輸入法是否要處理按鍵，再送出正式的按下事件；也有應用程式（例如 Chromium）直接呼叫後者。所以服務在測試階段就送出請求並保留回覆，正式階段沿用同一份，確保每個按鍵只讓引擎處理一次。`keyDown()` 依序嘗試語音鍵、繁簡切換快捷鍵、修飾鍵與送出後重選的按鍵，都不符合才送出 `kKeyDown`。

```mermaid
sequenceDiagram
  participant A as 應用程式
  participant T as TextService
  participant S as 伺服器
  participant P as 候選視窗執行緒
  A->>T: 按鍵
  T->>S: kKeyDown（按鍵、修飾鍵、游標前文字）
  S->>S: Controller 處理按鍵
  S-->>T: 動作清單與模式狀態
  T->>A: 在 edit session 改寫文件
  T->>S: kPlace（螢幕座標）
  S->>P: 顯示或移動視窗
  T->>S: kRefine（需要延後重排時）
  S-->>T: 更新後的動作
```

按鍵可能開始新的組字，或在英文模式下可能把剛輸入的注音轉回組字時，`kKeyDown` 會附上游標前最多 64 個字元，供引擎使用；前文如何影響排序見 [注音引擎](zhuyin.md) 與 [句子模型](sentence-model.md)。回覆中的動作依序套用：先改寫文件，再依新的游標位置放置視窗，所以座標取自應用程式完成排版之後。

句子模型的重排不與按鍵一起等待。伺服器回報還有重排工作時，DLL 以視窗訊息排程 `kRefine`；訊息編號由 `RegisterWindowMessageW` 取得，因為有應用程式會把佇列中的 `WM_APP` 當成自己的訊息，例如 Windows Terminal 會因此關閉視窗。使用者若已先打了後續按鍵，這些按鍵優先處理。

`EditSession` 會先要求同步執行，遭拒時再改為非同步。取得錨點時依序嘗試游標、游標前一字、上次的錨點、GUI 游標與輸入欄位，因為不少應用程式無法回報所有位置。

經由 IMM32 相容層運作的傳統文字框不提供文件內容，服務讀不到游標前的文字。這類欄位在英文模式下不顯示轉換成注音的提示，Tab 也照常交給應用程式。

來源：[platforms/windows/Sources/TextService/TextService.cpp:540-583]() [platforms/windows/Sources/TextService/TextService.cpp:47-59]() [platforms/windows/Sources/TextService/TextService.cpp:812-999]() [platforms/windows/Sources/TextService/TextService.cpp:1229-1278]() [platforms/windows/Sources/TextService/TextService.cpp:1362-1471]() [platforms/windows/Sources/TextService/TextService.cpp:1726-1843]()

### 送出後重選

「送出後重選注音詞」開啟時，以 Enter 或 Tab 送出組字的請求會標示為 `reviewable`。伺服器在回覆中附上可重選的整句文字，DLL 記住送出位置，並在十秒內接受 Shift+Backspace；之後的選字按鍵以 `kReview` 送到伺服器。

改寫前，`checkReview()` 會確認焦點、游標位置與游標前的文字都和送出時相同，再只替換有差異的部分。文件有其他編輯、焦點改變、逾時或輸入其他按鍵時，DLL 以 `kFinishReview` 結束重選。其他平台使用引擎的 `InPlaceReview`，見 [候選字、顯示與送出後重選](candidates.md)。

來源：[platforms/windows/Sources/TextService/TextService.cpp:704-810]() [platforms/windows/Sources/TextService/TextService.cpp:881-915]() [platforms/windows/Sources/TextService/TextService.cpp:952-955]() [platforms/windows/Sources/Common/ReviewRange.h:8-24]() [platforms/windows/Sources/Server/Session.cpp:66-77]()

## 管道協定

管道名稱為 `\\.\pipe\ProjectKey-<使用者 SID>-<工作階段 ID>`，採訊息模式。候選視窗只能顯示在伺服器所在的桌面，所以同一位使用者若同時有兩個工作階段（例如遠端桌面或子工作階段），各用自己的伺服器。0.21.5 以前的 DLL 使用不含工作階段 ID 的名稱；伺服器也接聽這個名稱，由先啟動的一個持有。兩個伺服器共用學習紀錄與打字統計檔案，以資料夾內的 `learning.lock` 輪流寫入；儲存前若發現檔案已由另一個更新，就改為重新讀取，不覆寫。數值為 little-endian，字串為帶長度的 UTF-8。`Reader` 在資料不足時設為失敗並回傳空值，呼叫端以 `ok()` 檢查，截斷的訊息不會讀到範圍外。

目前版本是 5，仍接受版本 4。應用程式可能長時間使用舊 DLL，所以伺服器以收到的訊息版本回覆；從版本 5 起，新增內容只能是接在末端的欄位或新動作，每個動作帶有長度，舊的一方可略過不認得的部分。

| 請求類別 | 請求 |
|---|---|
| 按鍵 | `kKeyDown`、`kShift`、`kCapsLock`、`kOtherModifier` |
| 狀態 | `kState`、`kToggleMode`、`kToggleSimplified`、`kToggleFullWidth`、`kToggleGame`、`kShowMode` |
| 組字生命週期 | `kDeactivate`、`kReset`、`kRefine`、`kReview`、`kFinishReview` |
| 視窗 | `kPlace`、`kHideWindows`、`kClickCandidate`、`kToggleGrid`、`kScrollCandidates`、`kToggleKeyboard` |
| 語音 | `kDictationKey`、`kDictated` |
| 設定 | `kShowSettings`、`kClearChoices`、`kReloadModels`、`kReloadSpeech`、`kOpen` |

回覆是一串動作，種類包括插入文字、設定組字區、顯示或隱藏面板與提示、模式標記、提示音及語音狀態，外加中／英等目前狀態。

來源：[platforms/windows/Sources/Common/Protocol.h:19-122]() [platforms/windows/Sources/Common/Protocol.h:124-184]() [platforms/windows/Sources/Common/Protocol.h:303-515]() [platforms/windows/Sources/Common/Win.h:40-43]()

## 連線、逾時與安全性

`EngineClient` 在應用程式的執行緒上執行，伺服器停滯時不能讓應用程式一起停住，因此每個階段都有上限：

| 情況 | 上限 |
|---|---|
| 管道忙碌 | 500 毫秒 |
| 等待回覆 | 2 秒 |
| 伺服器已逾時過 | 500 毫秒 |
| 等待伺服器啟動 | 3 秒 |
| 啟動失敗後再次啟動 | 60 秒 |

連線中斷時會重新連線一次，但逾時的請求不會重送，否則伺服器可能已處理該按鍵而造成重複輸入。只有一般權限、非沙盒的行程會啟動伺服器，提升權限或 AppContainer 內的應用程式只連到既有的伺服器。

兩端互相限制信任範圍。用戶端以只供識別的等級連線，並確認管道另一端的執行檔就是安裝目錄裡的 `ProjectKeyServer.exe`。伺服器端的管道只接受本機連線，權限開放給使用者本人、SYSTEM 與 AppContainer，並標示低完整性，讓沙盒應用程式也能打字；沙盒應用程式不能建立管道執行個體。

個人化學習只對一般應用程式啟用，沙盒應用程式與已知的密碼管理程式除外，語音輸入也拒絕來自沙盒的請求。清除選字紀錄與重新載入模型只接受設定程式送出的請求。學習資料的內容見 [個人化學習](personalization.md)。

來源：[platforms/windows/Sources/TextService/EngineClient.cpp:11-211]() [platforms/windows/Sources/Server/Server.cpp:345-421]() [platforms/windows/Sources/Server/Server.cpp:510-520]() [platforms/windows/Sources/Server/Server.cpp:545-552]() [platforms/windows/Sources/Server/Server.cpp:660-679]()

## 安全桌面

UAC 與登入畫面上的程式以 SYSTEM 執行，在另一個桌面上，連不到使用者的伺服器，也看不到伺服器的視窗。`ActivateEx` 偵測到安全模式（`TF_TMF_SECUREMODE`）時，`EngineClient` 改為載入安裝目錄的 `ProjectKeySecure.dll`，以同樣的 `Protocol` 訊息直接呼叫它。

```mermaid
flowchart TD
  A["consent.exe 或 LogonUI"] -->|"TSF 按鍵事件"| B["TextService（ProjectKey.dll）"]
  B --> C["EngineClient"]
  C -->|"行程內呼叫"| D["ProjectKeySecure.dll"]
  D --> E["Session、Controller 與引擎"]
  D --> F["Panels 執行緒"]
  F --> G["安全桌面上的候選視窗"]
```

DLL 與伺服器共用 `Session` 與 `Panels`。視窗執行緒會加入呼叫端執行緒的桌面，候選視窗才會出現在安全桌面上。引擎只讀取安裝目錄的模型，不讀使用者下載的版本，設定沿用 SYSTEM 帳戶的值，未設定時即為預設值。

此模式不學習、不提供語音輸入與送出後重選，也不啟動其他程式。`LaunchSettings` 在 SYSTEM 身分下直接拒絕，語言列選單不列出開啟設定的項目，避免開出 SYSTEM 權限的設定視窗。

能否啟用由 Windows 決定：系統帳戶啟用著同語言的微軟鍵盤 IME（例如微軟注音）時，第三方輸入法可能無法在安全桌面打字。實測只從系統帳戶的輸入法清單移除微軟注音並不夠，重新開機後會被加回；解除安裝微軟注音後可以打字。

來源：[platforms/windows/Sources/Secure/SecureEngine.cpp:20-99]() [platforms/windows/Sources/TextService/EngineClient.cpp:53-77]() [platforms/windows/Sources/TextService/TextService.cpp:208]() [platforms/windows/Sources/TextService/TextService.cpp:257]() [platforms/windows/Sources/Common/Win.cpp:72-76]() [platforms/windows/README.md:15-18]()

## 遊戲模式

每條連線建立時，伺服器依執行檔的路徑判斷程式是否為遊戲。依據有三種：Steam 與 Xbox 的遊戲資料夾、Epic Games Launcher 的安裝紀錄，以及 Windows 記在登錄檔 `GameConfigStore` 的程式。Windows 可能在遊戲第一次執行後才記錄，所以 `kShowMode` 會再查一次。

判斷結果經 `Controller::setApp()` 交給共用引擎的 `GameMode`，由它決定是否放行按鍵、哪些鍵開始聊天，以及何時結束。使用者對各程式的選擇優先於自動判斷，連同聊天鍵以文字存在 `GameApps` 設定。滑鼠游標是否隱藏由伺服器的 `Recorder` 查詢，因為目前收到按鍵的程式就是使用中的程式。

有些遊戲只在聊天欄位啟用輸入法。文字服務在 `kShowMode` 中回報這種情況，`GameMode` 就不自動停用輸入法。另有遊戲保留輸入法，只以 `ImmSetOpenStatus` 開關（Minecraft 26.1 與 26.2）；`openChanged` 送出 `kOpen`，`Controller::setOpen()` 依此開始或結束聊天。回覆附上目前狀態，只有停用輸入法時（`kSuspended`）語言列才顯示 X；輸入法選單的勾選項目送出 `kToggleGame`。操作方式見[輸入方式](input-methods.md#遊戲模式-alpha)。

來源：[platforms/windows/Sources/Common/Games.h:49-97]() [platforms/windows/Sources/Server/Server.cpp:400-407]() [platforms/windows/Sources/Server/Server.cpp:523-530]() [platforms/windows/Sources/Server/Session.h:27-34]() [core/engine/controller/GameMode.cpp:47-82]() [core/engine/common/GameApps.h:11-71]() [platforms/windows/Sources/TextService/LangBarButton.cpp:244-249]()

## 伺服器行程

`wWinMain` 以 mutex 確保每位使用者只有一個伺服器，接著載入模型、啟動視窗執行緒、開啟使用者資料，再進入接受管道連線的迴圈。每條連線由一個執行緒處理，對應一個 `Connection` 物件。它繼承 `Session`，由後者持有該連線的 `Controller`、`Recorder` 與尚未放置的視窗內容；同時最多 256 條連線。引擎與模型由所有連線共用，以 `gLock` 保護。`Session::handle()` 依請求種類分派，語音、設定程式與模型重載等只有伺服器提供的請求由 `Connection::handle()` 處理；`fillState()` 在每個回覆填入目前的模式與設定。`Controller` 的行為見 [按鍵控制器](controller.md)。

`Controller` 要求的動作由 `Recorder` 收集成回覆。顯示面板的動作會先留在伺服器，等 DLL 送來 `kPlace` 告知座標後才交給視窗執行緒，伺服器會先確認請求所附的視窗屬於管道另一端的行程。

設定存於 `HKCU\Software\ProjectKey`，`RegistrySettings` 快取數值並以登錄檔變更通知更新，因此設定程式寫入後不需要重新啟動。使用者資料位於 `%LOCALAPPDATA%\Project Key\`，可用 `PROJECTKEY_DATA_DIR` 改到其他位置；學習檔以目前帳戶的 DPAPI 加密。

語音輸入由一個工作執行緒負責，不佔用連線執行緒。它可持有兩個語音模型，閒置五分鐘，或載入時可用記憶體低於 2 GB，便卸載未使用的一個。詳見 [語音輸入](speech.md)。

伺服器若繼承了應用程式的 MSIX 套件身分，會以沒有套件身分的方式重新啟動自己，避免登錄檔與檔案寫入被導向該套件的虛擬化位置。

早於 1903 的 Windows 10 不支援資訊清單的 `activeCodePage`，伺服器在組建 18362 以前改以 `setlocale` 設定 UTF-8，使窄字元檔案路徑仍能正確解讀。

來源：[core/engine/common/LearningFile.h:60-85]() [platforms/windows/Sources/Server/Server.cpp:52-95]() [platforms/windows/Sources/Server/RegistrySettings.h:22-119]() [platforms/windows/Sources/Server/Server.cpp:53-67]() [platforms/windows/Sources/Server/Server.cpp:168-343]() [platforms/windows/Sources/Server/Server.cpp:415-648]() [platforms/windows/Sources/Server/Session.cpp:15-185]() [platforms/windows/Sources/Server/Server.cpp:715-851]() [platforms/windows/Sources/Common/Process.h:14-67]()

## 候選視窗

`Panels` 在自己的執行緒建立候選視窗、提示、校對列與模式標記，連線執行緒以佇列交付內容。只有目前顯示面板的連線可以單獨移動或隱藏它，背景應用程式的排版變化不會影響使用中的視窗。

視窗以 Direct2D 與 DirectWrite 繪製，並依系統版本選擇外觀：Windows 11 使用系統圓角與背景材質，Windows 10 另有對應的邊角與 Acrylic 處理。選取的候選字會通知螢幕閱讀程式。內容與排列規則屬於共用引擎，見 [候選視窗](candidates.md)。

開始功能表與搜尋的顯示層級高於一般桌面視窗，伺服器的視窗會被蓋住。在這些介面中，DLL 建立屬於該應用程式的視窗，再用 DWM 縮圖即時映出伺服器的視窗，並跟著它移動。模式標記的映像不接受點擊。

全螢幕遊戲與觸控式鍵盤等自行繪製候選字的應用程式，則透過 `CandidateList` 這個 TSF UI 元素取得清單，不顯示伺服器的視窗。

來源：[platforms/windows/Sources/Server/Panels.cpp:28-351]() [platforms/windows/Sources/Server/CandidateWindow.cpp:136-225]() [platforms/windows/Sources/Server/CandidateWindow.cpp:532-727]() [platforms/windows/Sources/TextService/Mirror.cpp:42-147]() [platforms/windows/Sources/TextService/CandidateList.h:1-55]()

## 建置與測試

`build.ps1` 取得固定版本的 McBopomofo，將 `core/engine` 的 `common`、`controller`、`engines` 與 `model` 資料夾中所有 `.cpp` 編成引擎函式庫，再編譯 DLL、伺服器、安裝程式 stub 與兩個設定程式，產生詞庫後執行測試。提供 llama.cpp 時才加入語音輸入。

| 測試 | 範圍 |
|---|---|
| `ComposerTest`、`ControllerTest` | 共用引擎與控制器 |
| `ProtocolTest` | 協定往返與各種長度的截斷訊息 |
| `EngineClientTest` | 回覆延遲、重新連線與按鍵不重送 |
| `SecureEngineTest` | 不啟動伺服器，載入 `ProjectKeySecure.dll` 組字與送出 |
| `LearningFileTest`、`LayerStreamTest`、`UpgradesTest` | 學習檔的讀寫與加密、句子模型逐層載入、排序與學習規則 |
| `ServerTest.ps1`、`TypingTest.ps1`、`BrowserTest.ps1` | 對實際伺服器與應用程式的操作 |

最後一列的 PowerShell 測試不在 `build.ps1` 的自動測試清單內。`ProjectKeyServer.exe --selftest` 可檢查已安裝的模型：它載入隨附模型並打出「今天」，成功時結束代碼為 0。各平台測試的整體安排見 [測試](testing.md)。

來源：[platforms/windows/build.ps1:1-146]() [platforms/windows/build.ps1:194-338]() [platforms/windows/Tests/EngineClientTest.cpp:1-5]() [platforms/windows/Tests/ProtocolTest.cpp]() [platforms/windows/Tests/ServerTest.ps1]() [platforms/windows/Sources/Server/Server.cpp:681-711]()
