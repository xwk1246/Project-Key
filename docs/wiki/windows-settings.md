# Windows 設定程式與安裝

Windows 有兩個設定程式：Windows 11 使用 WinUI 3，Windows 10 使用 XAML Islands。兩者除了設定頁，也負責歡迎視窗、更新、安裝與移除；實際的檔案複製與註冊由 PowerShell 指令碼執行。輸入法本身的架構見 [Windows 文字服務與伺服器](windows.md)。

## 兩個設定程式

兩個程式的執行檔同名，分別放在安裝目錄的 `Settings\` 與 `Settings10\`。`SettingsExe()` 以組建編號 22000 為界選擇其中一個，伺服器、安裝程式與語言列選單都經由它開啟設定。

| 項目 | `Settings` | `Settings10` |
|---|---|---|
| 系統 | Windows 11（組建 22000 以上） | Windows 10 1809（組建 17763）以上 |
| 技術 | C#、.NET 10、WinUI 3 | C++/WinRT、XAML Islands |
| 執行階段 | 不隨附 Windows App Runtime，使用系統已安裝的版本 | 不需要 .NET 或 App Runtime |
| 引擎程式碼 | 經 `ProjectKeyStats.dll` 以 P/Invoke 呼叫 | 直接連結 |

保留兩份介面程式碼的代價，是設定項目與更新規則都需要在兩邊一致。能共用的部分改由引擎的 C++ 提供，例如打字統計、學習紀錄、自訂選字鍵的檢查與設定搜尋；設定項目之間的停用條件則由 `tools/settings-rules.py` 產生。跨平台的設定模型見 [設定](settings.md)。

來源：[platforms/windows/Sources/Common/Win.h:59-80]() [platforms/windows/Settings/ProjectKeySettings.csproj]() [platforms/windows/Settings10/App.cpp:1-59]() [platforms/windows/Settings10/Xaml.h:1-4]() [platforms/windows/Settings/TypingReport.cpp:1-20]() [platforms/windows/build.ps1:275-279]()

### Windows 10 1809 的處理

組建 18362 以前的 XAML Islands 有幾項限制，`Settings10` 在 `Xaml.cpp` 集中處理：

| 限制 | 做法 |
|---|---|
| 輸入法無法在 XAML 文字方塊中輸入 | `TypeNatively()` 在取得焦點時，於方塊上覆蓋系統的 `EDIT` 控制項，失去焦點後把文字寫回 |
| 一個執行緒只能有一個 XAML 視窗 | `OpenElsewhere()` 以另一個行程開啟第二個視窗 |
| 對話框沒有 `XamlRoot` | `ShowDialog()` 把對話框放進視窗內容中顯示 |

來源：[platforms/windows/Settings10/Xaml.h:74-93]() [platforms/windows/Settings10/Xaml.cpp:290-369]() [platforms/windows/Settings10/Xaml.cpp:474-478]() [platforms/windows/Settings10/Xaml.cpp:793-805]()

## 設定頁與儲存

主視窗以左側導覽分頁，兩個程式的頁面相同：中文、英文、日文、一般設定、快捷鍵、語音輸入、組字與選字、外觀與顯示、詞庫與學習、打字統計、更新、關於。語音輸入頁只在建置時加入語音模型支援才出現。遊戲模式（Alpha）頁目前僅 Windows 11 的設定程式提供；Windows 10 的設定程式只在一般設定頁提供開關，沒有遊戲清單。

```mermaid
flowchart TD
  A["設定控制項"] -->|"變更時立即寫入"| B["HKCU Software ProjectKey"]
  B -->|"變更通知"| C["伺服器的 RegistrySettings"]
  C --> D["各應用程式的 Controller"]
  E["詞庫與學習頁"] --> F["LOCALAPPDATA 的使用者檔案"]
  E -->|"kClearChoices"| G["具名管道"]
  H["模型下載"] --> F
  H -->|"kReloadModels、kReloadSpeech"| G
  G --> C
```

設定沒有「套用」按鈕。`Bind` 把控制項接到登錄檔數值，變更時立即寫入，伺服器收到通知後更新快取。需要伺服器立刻動作的事項才經由具名管道送出，例如清除選字紀錄與重新載入模型；等待時間以兩秒為限。

兩個程式都依職責拆分主視窗的程式碼。`Settings` 的 `MainWindow` 分成 `Hotkeys`、`Search`、`Models`、`Updates`、`Learning`、`Stats`、`Punctuation`、`Games`、`Licenses` 等部分類別檔案；`Settings10` 對應為 `Main.cpp`、`MainKeys.cpp`、`MainUpdates.cpp`、`MainLearning.cpp`、`MainReports.cpp`、`MainLicenses.cpp` 與 `Releases.cpp`。

錄製快捷鍵時，設定視窗會加上 `ProjectKeyRecordingKey` 視窗屬性。文字服務看到這個屬性便讓按鍵直接通過，避免想錄製的按鍵先被輸入法處理。

來源：[platforms/windows/Settings/MainWindow.xaml:52-96]() [platforms/windows/Settings/MainWindow.xaml.cs:379-387]() [platforms/windows/Settings/MainWindow.Hotkeys.cs:25-173]() [platforms/windows/Settings/MainWindow.xaml.cs:389-414]() [platforms/windows/Settings/MainWindow.xaml.cs:511-541]() [platforms/windows/Settings10/Main.cpp:518-549]() [platforms/windows/Settings10/Main.h:45-160]()

## 設定搜尋

導覽窗格頂端的搜尋方塊列出符合的設定與所在頁面。比對規則在引擎的 `FindSettings()`，兩個程式只提供設定清單：`Settings` 在翻譯介面前走訪各頁的 `SettingsCard`，經 `ProjectKeyStats.dll` 呼叫；`Settings10` 在 `AddCard()` 建立設定時登記，並直接呼叫。

下拉選單的選項會一併列入。色票、鍵盤排列與麥克風等無法從控制項直接取得的選項，以 `AddOptions()` 補上。目前隱藏的設定不顯示，停用的設定仍會列出。選取結果後，視窗切換到該頁、捲到該設定並標示 1.5 秒；直接按 Enter 則開啟第一筆。規則本身見 [設定](settings.md)。

來源：[platforms/windows/Settings/MainWindow.Search.cs:13-105]() [platforms/windows/Settings/SettingsSearch.cpp:1-10]() [platforms/windows/Settings10/Main.cpp:374-485]()

## 模型下載與更新

模型與程式分開發布。設定程式從 GitHub 的發行版清單尋找日期較新的模型，並檢查檔名與雜湊值。檔案先下載到名稱以 `.partial` 結尾的資料夾，全部通過 SHA-256 檢查後才改名；`models-version.txt` 在改名前最後寫入，因此中斷的下載不會被當成完整版本。完成後送出 `kReloadModels`，伺服器改用新模型。語音模型採相同流程，並可單獨移除；下載、移除或切換語音設定時改送 `kReloadSpeech`，只重新載入語音模型。

程式更新使用已安裝的 `install.ps1`，以 `-Zip`、`-Digest` 與 `-Update` 執行。偵測到 Scoop 安裝時改為提供 `scoop update` 指令。`Settings10` 在 `Releases.cpp` 與 `MainUpdates.cpp` 實作同一套規則。模型的版本選擇見 [詞庫](lexicon.md) 與 [發行流程](release.md)。

來源：[platforms/windows/Settings/MainWindow.Models.cs:17-45]() [platforms/windows/Settings/MainWindow.Models.cs:165-280]() [platforms/windows/Settings/MainWindow.Updates.cs:16-19]() [platforms/windows/Settings/MainWindow.Updates.cs:133-246]() [platforms/windows/Settings10/Releases.cpp:28-172]() [platforms/windows/Settings10/MainUpdates.cpp:465-506]()

## 安裝程式

下載的 `setup.exe` 是一個小型 stub 後面接上發行版 zip。stub 找出 zip 的起點，用系統的 `tar.exe` 解壓到 `%TEMP%\ProjectKey-setup-<行程編號>`，再以 `--setup` 開啟其中適合目前系統的設定程式，結束後刪除該資料夾。stub 本身不要求管理員權限。

```mermaid
sequenceDiagram
  participant U as setup.exe
  participant S as 設定程式（--setup）
  participant P as install.ps1
  participant E as 提升權限的 install.ps1
  U->>U: 解壓縮附加的 zip
  U->>S: 開啟安裝視窗
  S->>S: 檢查系統版本與處理器架構
  S->>P: 執行安裝指令碼
  P->>E: 要求管理員權限
  E->>E: 驗證、複製、註冊
  E-->>P: 結果
  P-->>S: 啟動伺服器並回傳結束碼
  S->>S: 加入鍵盤，首次安裝時下載模型
```

安裝視窗依目前狀態提供安裝、更新、重新安裝或移除，執行期間不允許關閉。使用者在權限提示按下取消時，指令碼傳回 1223，視窗據此說明未取得權限，並提供重試。安裝完成後，`Settings10` 以已安裝的程式另開行程顯示更新摘要或歡迎視窗；無法啟動時保留安裝視窗並提供重試。

來源：[platforms/windows/Sources/Setup/Setup.cpp:1-96]() [.github/workflows/release.yml:176-184]() [platforms/windows/Settings/SetupWindow.xaml.cs:17-144]() [platforms/windows/Settings10/Setup.cpp:115-236]() [platforms/windows/Settings10/Setup.cpp:321-325]()

## 安裝指令碼

`install.ps1` 分成一般權限與提升權限兩段。一般權限的一段設定登入時啟動伺服器、啟動伺服器並建立開始功能表捷徑，這些都屬於使用者；提升權限的一段只處理系統範圍的檔案與註冊：

1. 使用 `-Zip` 時，把套件解壓到只有管理員能寫入的 Program Files 暫存位置，並在那裡重新核對 SHA-256，避免檔案在驗證後遭到替換。
2. 先把目前的伺服器改名再停止，因為開啟中的應用程式會立刻重新啟動它；載入中的 DLL 同樣改名，再以 `robocopy` 複製其餘檔案。
3. 以 `regsvr32` 註冊 DLL。
4. 最後才放回伺服器，因此新伺服器不會搭配尚未複製完成的資料啟動。
5. 寫入「已安裝的應用程式」項目。

失敗時指令碼還原舊的伺服器，並把紀錄寫到 `%ProgramData%\Project Key\install.log`。安裝完成後，它比對執行中應用程式載入的 DLL 時間戳記，列出仍在使用舊版 DLL 的應用程式；這些應用程式可繼續輸入，因為新版伺服器接受舊協定。

來源：[platforms/windows/install.ps1:1-121]() [platforms/windows/install.ps1:123-172]()

## 歡迎與新功能視窗

首次安裝後以 `--welcome` 開啟歡迎視窗，分成兩步。第一步選擇輸入方向，可從繁體注音、ㄅ半、拼音與中英日四組預設開始，再調整鍵盤排列；第二步把 Project Key 加入鍵盤清單並提供試打欄位。視窗每 500 毫秒查詢一次系統的語言清單，使用者在系統設定中自行加入時，狀態也會更新。加入鍵盤使用 `input.dll` 的 `InstallLayoutOrTip`。

已加入鍵盤的使用者再以 `--welcome` 開啟時，改為顯示一次新功能視窗，並記錄目前版本。程式的啟動參數如下：

| 參數 | 用途 |
|---|---|
| `--setup`、`--uninstall` | 安裝與移除視窗 |
| `--welcome`、`--welcome-force` | 歡迎視窗；後者略過「已加入」的判斷 |
| `--whats-new`、`--whats-new-auto` | 新功能視窗；後者每個版本只顯示一次 |
| `--edit-phrases`、`--edit-excluded` | 直接編輯自訂詞或排除詞 |

沒有參數時開啟主視窗；已有設定視窗時，則把既有視窗帶到前景。

來源：[platforms/windows/Settings/App.xaml.cs:21-74]() [platforms/windows/Settings/WelcomeWindow.xaml.cs:16-150]() [platforms/windows/Settings/WelcomeWindow.xaml.cs:359-414]() [platforms/windows/Settings/WhatsNewWindow.xaml.cs:64-78]() [platforms/windows/Settings10/Welcome.cpp:848-878]()

## 移除與還原

`uninstall.ps1` 先從鍵盤清單移除 Project Key，刪除登入啟動項目與捷徑，再以管理員權限停止伺服器並解除 DLL 註冊。仍被應用程式載入的檔案無法刪除，會移到 `%TEMP%`。`HKCU\Software\ProjectKey` 的設定保留，重新安裝後可沿用。

「恢復原廠設定」則屬於設定程式：它刪除登錄檔設定並通知伺服器，另可一併刪除自訂詞、選字紀錄與打字統計；已下載的模型保留。

來源：[platforms/windows/uninstall.ps1:1-42]() [platforms/windows/Settings/MainWindow.xaml.cs:459-490]() [platforms/windows/Settings10/Main.cpp:1507-1535]()
