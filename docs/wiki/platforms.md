# 平台整合架構

各平台共用 `core/engine` 的 C++ 引擎，平台層只負責接收按鍵、把結果寫回應用程式、繪製視窗與保存設定。

## 共用引擎的邊界

平台層與引擎之間有三個接點。`Environment` 保存詞庫、模型、學習紀錄與設定指標，由同一行程內的輸入情境共用。`Controller` 對應一個輸入情境，接收 `KeyEvent` 並維護組字狀態。`Client` 是平台實作的介面，引擎透過它送出文字、更新組字區與顯示候選字。

```mermaid
flowchart TD
  A["系統按鍵事件"] --> B["平台層轉成 KeyEvent"]
  B --> C["Controller"]
  C --> D["Environment（詞庫、模型、設定）"]
  C --> E["Client 介面"]
  E --> F["insertText：送出文字"]
  E --> G["setComposition：組字區"]
  E --> H["showPanel：候選字"]
```

`Client` 的核心方法必須實作，提示視窗與語音輸入則有不做任何事的預設版本，因此功能較少的平台可以省略。游標位置與長度以 UTF-16 單位表示。引擎不處理的按鍵由平台層決定去向：桌面平台讓按鍵回到應用程式，iOS 則由鍵盤自行寫入。`knowsTextBeforeCaret()` 與 `hasSelection()` 說明平台能否讀到游標前的文字、文件中是否有選取範圍，引擎據此判斷能否改寫已送出的內容。

來源：[core/engine/common/Client.h:58-124]() [platforms/ios/Keyboard/KeyboardViewController.mm:1189-1209]()

## 介面的實作

每個平台各有一個 `Client` 與一個 `Settings` 的實作。macOS 與 iOS 的類別同名，但分屬兩個程式，內容不同。

```mermaid
classDiagram
  direction LR
  class Client {
    <<interface>>
    +insertText(text)*
    +setComposition(composition)*
    +showPanel(content)*
    +hidePanel()*
    +textBeforeCaret()* string
  }
  class Settings {
    <<abstract>>
    +stored(setting)* int
    +set(setting, value)*
    +get(setting) int
  }
  class MacClient["ClientAdapter（macOS）"]
  class IosClient["ClientAdapter（iOS）"]
  class Recorder["Recorder（Windows）"] {
    +reply Reply
  }
  class Session["Session（Linux）"] {
    +controller Controller
    +review InPlaceReview
  }
  class MacSettings["DefaultsSettings（macOS）"]
  class IosSettings["DefaultsSettings（iOS）"]
  class RegistrySettings["RegistrySettings（Windows）"]
  class ConfigSettings["ConfigSettings（Linux）"]
  Client <|-- MacClient
  Client <|-- IosClient
  Client <|-- Recorder
  Client <|-- Session
  Settings <|-- MacSettings
  Settings <|-- IosSettings
  Settings <|-- RegistrySettings
  Settings <|-- ConfigSettings
```

來源：[core/engine/common/Client.h:76-103]() [core/engine/common/Settings.h:118-132]() [platforms/macos/Sources/InputController.mm:144-146]() [platforms/macos/Sources/InputController.mm:903-906]() [platforms/ios/Keyboard/KeyboardViewController.mm:66]() [platforms/ios/Keyboard/KeyboardViewController.mm:159]() [platforms/windows/Sources/Server/RegistrySettings.h:22]() [platforms/windows/Sources/Server/Session.h:28-35]() [platforms/linux/Sources/ProjectKey.cpp:292]() [platforms/linux/Sources/ProjectKey.cpp:487]() [platforms/linux/Sources/ProjectKey.cpp:889-892]()

## 行程模型

| 平台 | 引擎所在行程 | `Controller` 的數量 | 平台介面 |
| --- | --- | --- | --- |
| macOS | 輸入法 App `ProjectKey` | 每個 IMK 工作階段一個 | InputMethodKit |
| Windows | `ProjectKeyServer.exe` | 每條具名管道連線一個 | TSF 文字服務 DLL |
| Linux | Fcitx5 行程內的附加元件 | 每個輸入情境一個 | `InputMethodEngineV2` |
| iOS | 鍵盤擴充行程 | 每個鍵盤畫面控制器一個 | `UIInputViewController` |

Windows 是唯一把引擎與應用程式端程式碼分到兩個行程的平台。TSF 將文字服務載入每個應用程式，若引擎也在其中，每個應用程式都會各有一份詞庫與模型。改由單一伺服器持有 `Environment` 後，文字服務只轉送按鍵並套用回覆。

來源：[platforms/macos/Sources/InputController.mm:1536-1542]() [platforms/windows/Sources/Server/Server.cpp:444-455]() [platforms/linux/Sources/ProjectKey.cpp:1248-1257]() [platforms/ios/Keyboard/KeyboardViewController.mm:755-761]()

## Windows 的跨行程往返

伺服器端的 `Client` 實作是 `Recorder`，它不直接操作文件，而是把每次呼叫記成回覆中的操作。文字服務收到後依序套用，再以 `kPlace` 回報視窗應出現的螢幕位置，由伺服器繪製候選字視窗。

```mermaid
sequenceDiagram
  participant App as 應用程式
  participant TS as 文字服務
  participant Srv as ProjectKeyServer
  App->>TS: 按鍵
  TS->>Srv: kKeyDown
  Srv->>Srv: Controller 處理按鍵
  Srv-->>TS: 操作清單
  TS->>App: 套用文字與組字區
  TS->>Srv: kPlace（螢幕位置）
  Srv->>Srv: 繪製候選字視窗
```

所有請求在同一把鎖 `gLock` 下存取共用環境。管道名稱含使用者 SID，只有系統帳戶、該使用者與應用程式容器可以連線，並拒絕遠端用戶端。文字服務連線後也會核對伺服器執行檔的路徑。協定從版本 5 起只在訊息尾端增加欄位，更新後仍載入舊版文字服務的應用程式可以繼續使用新伺服器。細節見 [Windows 文字服務與伺服器](windows.md)。

來源：[platforms/windows/Sources/Common/Protocol.h:19-82]() [platforms/windows/Sources/Server/Session.h:27-77]() [platforms/windows/Sources/Server/Server.cpp:665-679]() [platforms/windows/Sources/TextService/EngineClient.cpp:109-119]()

## 文字與候選字的輸出

| 平台 | 送出文字 | 組字區 | 候選字 |
| --- | --- | --- | --- |
| macOS | `insertText:replacementRange:` | `setMarkedText:` | 自繪 `NSPanel` |
| Windows | 文字服務在編輯工作階段寫入 | TSF 組字範圍 | 伺服器自繪視窗 |
| Linux | `commitString` | 應用程式內預編輯，或 Fcitx5 面板 | 自繪視窗，無法使用時改用 Fcitx5 面板 |
| iOS | `textDocumentProxy` 的 `insertText:` | `setMarkedText:` | 鍵盤上方的候選列 |

Linux 需要依桌面環境選擇視窗的放置方式：X11 使用自行定位的視窗，Wayland 使用由合成器定位的輸入法彈出視窗，GNOME 則由 GNOME Shell 擴充功能顯示。這些差異收在 `Screen` 介面之後，繪製程式碼相同。

應用程式回報的游標位置可能落後於剛更新的組字區。桌面平台使用共用的 `CaretTracker`，在句尾連續新增至多四個全形字時推估新位置，其他編輯則採用應用程式回報的座標。

「送出後重選注音詞」在 macOS、Linux 與 iOS 由引擎的 `InPlaceReview` 處理。它位於平台按鍵與 `Controller` 之間，確認游標前仍是剛送出的句子，再透過 `Client` 替換。Windows 的文字服務在文件中保留自己的錨點，因此不使用這個類別。

來源：[platforms/macos/Sources/InputController.mm:946-1014]() [platforms/linux/Sources/ProjectKey.cpp:524-604]() [platforms/linux/Sources/Screen.h:1-7]() [platforms/ios/Keyboard/KeyboardViewController.mm:178-221]() [core/engine/common/CaretTracker.h:20-79]() [core/engine/controller/InPlaceReview.h:13-101]()

## 設定介面與儲存位置

| 平台 | 設定介面 | 偏好設定 | 個人詞庫與學習紀錄 |
| --- | --- | --- | --- |
| macOS | SwiftUI 的獨立 App | `org.projectkey.SharedSettings` 偏好設定網域 | `~/Library/Application Support/ProjectKey` |
| Windows | Windows 11 使用 WinUI 3，Windows 10 1809 以上使用系統 XAML | `HKCU\Software\ProjectKey` | `%LOCALAPPDATA%\Project Key` |
| Linux | Qt 或 GTK 視窗 | Fcitx5 的 `conf/projectkey.conf` | `$XDG_DATA_HOME/projectkey` |
| iOS | 主程式與鍵盤內的設定頁 | App Group 的 `UserDefaults` | 鍵盤擴充容器的 Application Support |

設定名稱與預設值由引擎統一定義，各平台只實作讀寫。桌面設定視窗的搜尋也共用引擎的比對規則。變更生效的方式、搜尋與檔案保護見[設定與儲存](settings.md)。

來源：[platforms/macos/Sources/SettingsWindow.mm:109-163]() [platforms/windows/Sources/Common/Win.h:59-80]() [platforms/windows/Settings10/App.cpp:26-30]() [platforms/windows/Sources/Server/Server.cpp:87-95]() [platforms/linux/Settings/Rows.h:85-90]() [platforms/ios/Keyboard/KeyboardViewController.mm:131-145]()

## 敏感欄位的判斷

`Controller::setPersonalEnabled()` 決定一個輸入情境能否讀取與寫入個人化資料，判斷依據由平台提供。

| 平台 | 停用個人化的條件 |
| --- | --- |
| macOS | 安全輸入狀態、無法辨識的應用程式、密碼管理器清單 |
| Windows | 沙盒或低完整性行程、密碼管理器與認證視窗清單 |
| Linux | 輸入情境帶有 `Password` 或 `Sensitive` 旗標 |

Windows 在建立連線時決定，其他兩個平台在處理按鍵時重新檢查。iOS 鍵盤沒有切換此狀態的程式碼。

來源：[core/engine/controller/Controller.cpp:101-119]() [platforms/macos/Sources/InputController.mm:1443-1461]() [platforms/windows/Sources/Server/Server.cpp:352-392]() [platforms/linux/Sources/ProjectKey.cpp:1284-1286]()

## 整句重排的時機

桌面平台先回應按鍵，再計算較慢的整句模型結果。macOS 與 Linux 將結果送回主佇列或主事件迴圈，由 `RefineCoordinator` 確認發出要求的 `Controller` 仍在且結果未過期。Windows 在回覆中設定 `refine` 旗標，文字服務套用該回覆後再以 `kRefine` 取得結果。iOS 建置腳本不加入 `sentence.bin`，中文輸入沒有這個階段。模型本身見[整句模型與背景重排](sentence-model.md)。

來源：[platforms/macos/Sources/InputController.mm:785-792]() [platforms/linux/Sources/ProjectKey.cpp:1509-1523]() [platforms/windows/Sources/Common/Protocol.h:71-75]() [platforms/ios/build.sh:16-23]()

## 閱讀程式碼的起點

| 平台 | 主要檔案 | 詳細頁面 |
| --- | --- | --- |
| macOS | `InputController.mm` | [macOS](macos.md) |
| Windows | `Server.cpp`、`TextService.cpp` | [Windows 文字服務與伺服器](windows.md) |
| Linux | `ProjectKey.cpp` | [Linux（Fcitx5）](linux.md) |
| iOS | `KeyboardViewController.mm` | [iOS 鍵盤](ios.md) |

每個平台都有一個實作 `Client` 的類別與一個實作 `Settings` 的類別，從這兩者可以看出平台差異的範圍。Windows 的兩個類別是 `Session.h` 的 `Recorder` 與 `RegistrySettings.h` 的 `RegistrySettings`，由伺服器與安全桌面的 `ProjectKeySecure.dll` 共用；`TextService.cpp` 不直接使用引擎。

來源：[platforms/macos/Sources/InputController.mm:144-162]() [platforms/windows/Sources/Server/RegistrySettings.h:22-119]() [platforms/windows/Sources/Server/Session.h:28-77]() [platforms/linux/Sources/ProjectKey.cpp:485-494]() [platforms/ios/Keyboard/KeyboardViewController.mm:66-81]()
