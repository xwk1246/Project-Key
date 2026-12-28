# iOS 鍵盤

iOS 版是開發中的自訂鍵盤，由提供設定的主程式與執行引擎的鍵盤擴充組成。

## 專案組成

`project.yml` 是 XcodeGen 的專案定義，包含 `ProjectKey` 主程式與 `Keyboard` 擴充，最低版本為 iOS 17。擴充直接編譯 `core/engine` 與 McBopomofo 的原始碼，沒有另外產生函式庫。引擎部分以資料夾指定，納入 `common`、`controller`、`engines` 與 `model` 的所有 `.cpp`；`speech` 不在其中，因此沒有語音辨識。

| 檔案 | 內容 |
| --- | --- |
| `App/ProjectKeyApp.swift` | 啟用說明、設定表單與試打欄位 |
| `Keyboard/KeyboardViewController.mm` | 鍵盤版面、引擎連接、候選列與各面板 |
| `Keyboard/KeyOdds.mm` | 下一個注音鍵的機率 |
| `Keyboard/GIFPanel.mm` | GIPHY 圖片面板 |

`build.sh` 產生 `data.txt.pklx` 扁平詞庫索引與 Xcode 專案，並以 Release 組態建置模擬器版本。未最佳化的引擎載入詞庫過慢，系統會放棄啟動該鍵盤並改用內建鍵盤。

來源：[platforms/ios/project.yml:1-91]() [platforms/ios/build.sh:14-31]()

## 引擎連接

`SharedEnvironment()` 在每個擴充行程中建立一次，載入詞庫（含 `data.txt.pklx`）、二元模型、字元模型、英文單字表（`english-words.txt`）與中英混打詞表，並接上背景 `RefineCoordinator`。在 Apple 平台（含 iOS）上，模型與詞庫直接從唯讀記憶體映射讀取（不逐次呼叫 `pread()`），並在閒置、鍵盤收起或收到記憶體警告時呼叫 `ReleaseModelPages()` 與 `FileReads::DropCache()` 歸還頁面。系統經常重新啟動擴充，因此模型、`KeyOdds` 與共用的滑動解碼器（`GlideDecoder`）都在背景預先讀取，減少第一次按鍵與滑動的等待。`candidatesAlwaysOpen` 設為開啟，完成音節後即可直接從 `typingRow()` 填入 `Controller::candidates()` 與候選列，不需每鍵送出 `kEscape`／`kDown`。

```mermaid
flowchart TD
  A["觸控按下：立即高亮、共用預覽氣泡與觸覺回饋"] --> B["排程 FIFO 送鍵：send 建立 KeyEvent（含邊界備選鍵）"]
  B --> C["InPlaceReview::handleKey"]
  C --> I["Controller（搭配背景 RefineCoordinator）"]
  I --> D{"引擎是否處理"}
  D -->|"是"| E["ClientAdapter（快取游標前文字）"]
  D -->|"否"| F["直接寫入 textDocumentProxy"]
  E --> G["標記文字或送出文字"]
  E --> H["候選按鈕物件池更新候選列"]
```

兩指連打時，按下第二鍵會先完成當幀的視覺與觸覺回饋，上一鍵的引擎解碼則排入 FIFO 佇列於下一個 RunLoop 執行，任何非預覽功能鍵（空白、送出、退格、候選字等）會先清空佇列以維持按鍵順序。預覽氣泡全鍵盤共用同一個 `UILabel` 並快取 `shadowPath`，長按提示改用單一輕量 `NSTimer`。一次按鍵可能讓引擎經過數個中間狀態，`batch` 期間會暫存組字區更新，只把最後的結果交給應用程式與候選列；候選列使用按鈕物件池重複利用既有 `UIButton`。`ClientAdapter` 會快取 `documentContextBeforeInput`（只在空組字啟動、游標變更或文字遭替換時重新讀取），避免每鍵跨行程 IPC。送出文字前先清除標記文字，因為部分應用程式直接從標記狀態送出時會留下底線。替換游標前的文字時，每次 `deleteBackward` 會刪除一個完整字元，因此刪除次數依字元長度換算，不直接使用 UTF-16 單位數。

`ClientAdapter` 沒有實作模式提示與提示音，相關方法為空。鍵盤也沒有語音輸入。

來源：[platforms/ios/Keyboard/KeyboardViewController.mm:83-157]() [platforms/ios/Keyboard/KeyboardViewController.mm:159-226]() [platforms/ios/Keyboard/KeyboardViewController.mm:1177-1209]()

## 鍵盤頁面

中文頁依鍵盤方案顯示大千注音或拼音字母。每個注音鍵對應實體鍵盤的字元，引擎收到的內容與桌面版的大千鍵盤相同。`?123` 切換到全形標點頁。模式鍵一律顯示：未開啟日文時於中文與英文（`ABC`）之間切換；開啟日文後於中、日、英三頁循環。羅馬字輸入使用字母頁，注音式日文沿用大千鍵（中文使用拼音時不可用）。

## 滑動輸入（Glide Typing）

在中文（大千注音與所有拼音／雙拼方案）與英文 QWERTY 頁面按下字元鍵後，短距離滑動（小於約 1.3 個鍵寬）仍維持鄰鍵微調；滑行超過門檻即切換為滑動輸入並繪製軌跡，放開手指時交由共用引擎的 `core/engine/engines/GlideDecoder` 依 SHARK2 幾何匹配與語言模型評分解碼：

- **大千注音**：同時支援一筆一音節（含可選聲調鍵）與開啟簡拼時的一筆連詞（2–4 個注音錨點），解碼後的按鍵序列一次送入 `Controller`。
- **拼音與雙拼**：直接沿用 `Reading::AllSpellings()` 的全部拼音方案表，解碼音節與簡拼。
- **英文 QWERTY**：以 `english-words.txt` 搭配詞頻先驗與官方大小寫表解碼單字，自動補空白、支援 Shift 首字大寫，並於候選列顯示前幾名候選詞供單擊替換。

主程式與鍵盤內設定面板皆提供「滑動輸入」（`GlideTyping`，預設開啟）開關。

來源：[platforms/ios/Keyboard/KeyboardViewController.mm:251-298]() [platforms/ios/Keyboard/KeyboardViewController.mm:1334-1389]()

## 觸控範圍與按鍵機率

注音鍵較小，`KeyOdds` 會依目前音節估計下一個符號的機率。它先從詞庫取出每個音節的權重與基準字元機率總和，並建立字元到音節的反向索引。游標前有漢字時，透過 `CharModel::continuations()` 做單次範圍掃描並快取 `(ctxFirst, ctxSecond)`，再以 0.65 的權重混入字元模型結果，直接輸出固定大小的 `std::array<float, 41>` 對數機率陣列，並於獨立序列背景佇列非同步更新。

```mermaid
flowchart TD
  A["目前音節"] --> C["KeyOdds::logOddsAfter（背景佇列＋快取）"]
  B["游標前最多兩個漢字（快取文字）"] --> C
  C --> D["41 鍵對數機率陣列"]
  D --> E["TouchMap（O(1) 3×3 鄰鍵判定）"]
  F["觸控座標"] --> E
  E --> G["主選鍵＋邊界備選鍵與偏移扣分"]
  G --> H["ZhuyinComposer 音節合法性與詞格空間容錯"]
```

`TouchMap` 的幾何座標僅在版面配置或切換頁時計算一次，觸控當下直接以行列座標檢查周圍 3×3 鄰鍵（與 `ㄦ` 鍵），將機率與距離合併計分。可能性較高的鍵能延伸到相鄰鍵的邊緣，範圍不超過鍵寬的四分之一；機率中有 15% 平均分給所有鍵。當觸控落在兩鍵邊界且分數接近時，`KeyEvent` 會一併帶上備選鍵與空間偏移扣分（`altKey`／`altPenalty`），由 `core/engine` 的 `ZhuyinComposer` 進行音節合法性修正與詞格備選展開。拼音、日文、字母與符號頁使用一般按鍵範圍。

來源：[platforms/ios/Keyboard/KeyOdds.mm:15-18]() [platforms/ios/Keyboard/KeyOdds.mm:73-158]() [platforms/ios/Keyboard/KeyboardViewController.mm:508-538]() [platforms/ios/Keyboard/KeyboardViewController.mm:1022-1074]()

## 候選列與面板

iOS 鍵盤採用貼合 Apple 原生注音鍵盤的**漸進式組字與選詞**（由共用 `Controller` 在 `candidatesAlwaysOpen` 模式下驅動）：

- **輸入框保留注音**：未確認的音節全部以空白分隔的注音符號顯示於組字區（例如 `ㄐ ㄊ ㄎ ㄅ` 或 `ㄋㄧˇ ㄏㄠˇ`），Backspace 可逐碼刪除，標點鍵則立即送出前段子句與標點。
- **候選列隨輸入增長並由左而右漸進確認**：第 1 格為整串音節的最佳整句解碼（隨輸入越變越長），其後依序提供多段前綴捷徑、開頭詞候選與單字。點選整句（或按空白／換行）直接全部送出；點選前面較短的前綴詞時，先送出該前綴並留下剩餘注音於輸入框，候選列立即收縮為剩餘音節的候選並以上文重排。
- **送出後下一詞聯想**：未組字且游標前有中文字時，候選列自動以 `Bigram` 與 `CharModel` 列出下一詞聯想（左側保留工具列切換鈕可進入表情符號、GIF、顏文字與設定）；無上下文時顯示四個工具按鈕。候選字較多時可展開成覆蓋按鍵的格狀清單。

主程式開啟「送出後重選注音詞」後，送出注音句子的十秒內，候選列會顯示「重選」。進入重選後，候選列提供取消、上一個詞、下一個詞與下一頁按鈕，各自對應實體鍵盤的按鍵；空白鍵套用目前的候選字，輸入其他字元則結束重選。這項設定預設關閉。

沒有輸入時可開啟表情符號、GIF、顏文字與設定面板。最近使用的符號保存在鍵盤自己的偏好設定中，表情符號與顏文字各最多 32 項。

來源：[platforms/ios/Keyboard/KeyboardViewController.mm:1413-1511]() [platforms/ios/Keyboard/KeyboardViewController.mm:1667-1679]() [platforms/ios/Keyboard/KeyboardViewController.mm:1914-1943]() [platforms/ios/Keyboard/KeyboardViewController.mm:1251-1264]() [core/engine/controller/CommitReview.h:18-25]()

## 設定與完整取用

主程式透過 App Group 的 `UserDefaults` 寫入設定，群組名稱由鍵盤的 `Info.plist` 提供。使用者未允許完整取用時，擴充無法讀取群組資料，會採用預設值，鍵盤內的設定控制項也會停用。

多數設定沿用引擎的名稱與預設值，但簡拼預設開啟，候選字位置固定。觸覺回饋、字元預覽、iOS 18 樣式與自訂符號屬於鍵盤自己的設定。鍵盤每次出現時重新讀取這些值。

主程式無法直接修改擴充容器中的學習紀錄。按下清除後，主程式將 `ClearChoicesRequest` 加一；鍵盤下次出現時與已完成的編號比較，不同才清除。

來源：[platforms/ios/Keyboard/KeyboardViewController.mm:37-81]() [platforms/ios/Keyboard/KeyboardViewController.mm:993-1014]() [platforms/ios/Keyboard/KeyboardViewController.mm:1726-1753]() [platforms/ios/App/ProjectKeyApp.swift:11-41]() [platforms/ios/App/ProjectKeyApp.swift:142-150]()

## 學習紀錄與網路

`personal.txt` 與 `choices.txt` 存放在擴充容器的 Application Support。擴充沒有設定加密函式，因此共用儲存層會寫入明文，保護來自檔案權限與系統的容器隔離。這與桌面版的加密檔案不同，見[設定與儲存](settings.md)。鍵盤也沒有設定自訂詞與排除詞的檔案路徑。

只有 GIF 面板的程式碼會連線到網路，並需要完整取用與建置時提供的 GIPHY 金鑰。請求內容是熱門圖片，或面板預設分類的關鍵字，不含輸入的文字。選取圖片後，資料會複製到剪貼簿，由使用者自行貼上。

來源：[platforms/ios/Keyboard/KeyboardViewController.mm:130-147]() [core/engine/common/LearningFile.h:28-35]() [core/engine/common/LearningFile.h:195-199]() [platforms/ios/Keyboard/GIFPanel.mm:197-224]() [platforms/ios/Keyboard/GIFPanel.mm:306-318]()

## 目前的模型範圍

建置腳本加入 `data.txt.pklx`、`bigram.bin`、`chars.bin` 與日文資料，不加入中文的 `sentence.bin`。擴充保留載入該檔案的程式碼，並依 `os_proc_available_memory()` 在記憶體充裕（至少 24 MB，模擬器回傳 0 時視為未知）且資源存在時載入，重排時亦會檢查可用記憶體（至少 18 MB），同時於 iOS 縮小 `SentenceModel` 快取預算（`kCacheSize = 64`）。模型以唯讀方式映射到記憶體，以配合鍵盤擴充的記憶體限制。

各模型的作用見[格狀解碼器與 n-gram](decoder.md)與[整句模型與背景重排](sentence-model.md)。

來源：[platforms/ios/build.sh:2-6]() [platforms/ios/build.sh:16-23]() [platforms/ios/Keyboard/KeyboardViewController.mm:97-121]()
