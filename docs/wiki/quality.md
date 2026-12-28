# 品質保證總覽

專案以數層互補的檢查控制品質：引擎行為由測試程式保護，資料由雜湊與詞典檢查保護，選字品質由凍結的評測集衡量。

## 檢查的層次

```mermaid
flowchart TD
  CHANGE["修改"]
  UNIT["引擎與平台測試<br/>行為正確"]
  STATIC["一致性檢查<br/>設定規則、搜尋清單、詞典"]
  REPLAY["等價回放<br/>輸出未改變"]
  EVAL["凍結評測集<br/>選字品質"]
  CI["CI<br/>各平台建置與測試"]
  REL["發行<br/>版本、簽章、雜湊"]
  CHANGE --> UNIT
  CHANGE --> STATIC
  CHANGE -->|"效能修改"| REPLAY
  CHANGE -->|"模型或排序修改"| EVAL
  UNIT --> CI
  STATIC --> CI
  CI --> REL
```

前兩層會自動執行。等價回放與選字評測需要模型檔、較長的執行時間，或實際安裝的輸入法，因此由開發者手動執行，不在 CI 內。

| 層次 | 防範的問題 | 自動執行 |
|---|---|---|
| 引擎與平台測試 | 按鍵、組字、儲存與通訊協定的錯誤 | 是 |
| 設定規則、搜尋清單與詞典檢查 | 平台之間不一致、產生的程式碼過期、詞典缺字或排序錯誤 | 是 |
| 模型雜湊 | 下載到錯誤或損壞的模型 | 是 |
| 等價回放 | 效能修改意外改變選字 | 否 |
| 選字評測 | 模型或排序修改造成選字退步 | 否 |

來源：[.github/workflows/ci.yml:18-176]() [tools/bigram-trainer/fetch-models.sh:31-47]() [tools/fair-eval/compare-engine.py:1-88]()

## 行為測試

引擎測試是獨立的執行檔，不使用外部測試框架，以 `assert` 判定結果。`ControllerTest` 用假的 `Client` 記錄引擎的輸出，因此能在沒有視窗與輸入法框架的環境驗證完整的按鍵流程。同一份測試在 macOS、Windows 與 Linux 編譯執行，可同時發現編譯器與標準函式庫造成的差異。

平台測試只驗證各前端特有的部分，例如 macOS 的真實按鍵事件、Windows 的管線協定，以及 Linux 的金鑰儲存。各測試程式的範圍見 [測試與 CI](testing.md)。

來源：[core/engine/Tests/ControllerTest.cpp:1-148]() [platforms/macos/test.sh:1-26]() [platforms/linux/test.sh:1-19]() [platforms/windows/build.ps1:132-199]()

## 資料與模型的檢查

模型檔不在儲存庫內，但 SHA-256 在。`fetch-models.sh` 下載後逐一核對，因此更換模型一定會反映為 `models.sha256` 的修改，可在審查時看到。

詞典發行前由 `check-dictionary.py` 檢查：

- **排序**：引擎以位元組順序做二分搜尋，排錯位置的列永遠查不到。
- **單字讀音**：詞裡的每個音節都必須有單字，否則輸入該音節會發出提示音並清除組字。
- **常用字**：指定的常用字必須在該讀音的前 9 個結果內。
- **常用詞**：指定的常用詞分數必須高於各音節最佳單字的總和，否則會被拆成單字。
- **回報詞與排除詞**：選用的兩份清單，確認使用者回報過的詞仍然存在，已排除的詞沒有再次出現。
- **標點順序**：標準鍵盤的標點候選以 `standard-punctuation.txt` 開頭，順序相同。

除了回報詞與排除詞，其餘在 CI 對發行用的詞典執行。回報詞與排除詞只在 `train.sh` 產生新詞典時執行。

來源：[tools/check-dictionary.py:1-52]() [tools/check-dictionary.py:55-166]() [tools/bigram-trainer/train.sh:63-67]() [.github/workflows/ci.yml:128-130]()

## 避免重複定義失去同步

設定項目之間有相依規則，例如某項目關閉時另一項不能使用。這些規則要出現在 C++、Swift 與 C# 的設定程式中，因此由 `settings-rules.py` 從單一來源產生。`--check` 模式重新產生後與現有內容比對，也檢查 Windows 與 iOS 的預設值是否與引擎相同。iOS 刻意不同的預設值必須明列在工具內。

設定搜尋的比對規則只有一份，位於 `SettingsSearch.h`，五個桌面設定視窗共用。macOS 的可搜尋清單由 `settings-search.py` 從設定頁面產生，也以 `--check` 檢查。`RowsTest` 以實際查詢測試搜尋，並確認 `SettingsSearchTerms.h` 的每組別稱仍對應到介面文字，設定改名後遺留的別稱會讓測試失敗。

來源：[tools/settings-rules.py:9-48]() [tools/settings-rules.py:90-120]() [tools/settings-search.py:1-16]() [core/engine/common/SettingsSearch.h:1-3]() [platforms/linux/Settings/RowsTest.cpp:420-491]() [.github/workflows/ci.yml:120-121]()

## 審查規則

根目錄的 `AGENTS.md` 規定程式碼審查的範圍：只回報該次修改新增或加重的問題，並指出具體代價。

| 類別 | 要點 |
|---|---|
| 耦合 | 引擎相依方向為 `common` ← `model` ← `engines` ← `controller`；輸入、轉換與候選規則不得寫在 `platforms/` |
| 內聚 | 類別、函式或檔案不承擔第二項職責；單純過長不構成問題 |
| 程式碼 | 不得有第二份規則來源、手動修改產生的程式碼、忽略錯誤，或沒有第二個用途的抽象 |
| 相容性 | Windows 管線協定只能在尾端附加欄位或操作，因為更新後執行中的應用程式仍使用舊的文字服務 |
| 使用者資料 | 讀取或解密失敗的詞彙、學習與統計檔案必須保留原檔並回報 |
| 設定 | 桌面設定的修改須涵蓋所有設定程式，僅單一平台具備的設定除外 |

安全性審查依 `SECURITY.md`。它把管線訊息、游標前的文字、下載的檔案與 GitHub API 回應列為外部輸入，並列出優先回報的情況，例如輸入內容外洩、在密碼欄位使用個人化學習，以及未通過簽章或雜湊驗證仍安裝更新。文件也說明不視為漏洞的範圍。

這些規則由審查者套用，不是 CI 檢查。

來源：[AGENTS.md:1-46]() [SECURITY.md:13-32]()

## 效能修改的等價驗證

最佳化不應改變選字，專案以逐鍵回放驗證這一點。

`compare-engine.py` 讓兩版引擎輸入同一組凍結的按鍵，比較每次按鍵後的文字、重排後的文字與最後整句。任何一處不同都以非零狀態結束。執行前會核對評測集的雜湊，並清除環境中的 `PK_*` 設定，避免本機設定影響結果。

背景重排另有 `refine-replay.py`。它從第三批評測集的 5,700 筆按鍵中每 19 筆取一筆，共 300 筆，要求各種非同步模式送出的文字與同步執行完全相同。這可以發現因執行緒時序而改變結果的錯誤。

```mermaid
flowchart LR
  KEYS["凍結的按鍵"]
  A["基準版引擎"]
  B["修改版引擎"]
  DIFF["逐鍵與整句比較"]
  OK["輸出相同"]
  NG["非零狀態結束"]
  KEYS --> A
  KEYS --> B
  A --> DIFF
  B --> DIFF
  DIFF -->|"一致"| OK
  DIFF -->|"任一不同"| NG
```

來源：[tools/fair-eval/compare-engine.py:18-88]() [tools/fair-eval/refine-replay.py:9-36]() [core/engine/Tests/RefineReplay.cpp:1-13]()

## 選字品質的衡量

評測集寫定後以 `MANIFEST` 記錄 SHA-256，`run.py` 發現內容不同就拒絕執行。評測規則、指標與統計檢定在執行前登錄，評測集不得用於訓練或調校。這些限制用來避免先看到結果再選擇有利的標準。

開發期間用來診斷問題的題組則分開存放，例如 `tests/rerank-900`。它們參與過修正，因此只能說明某次修改的影響，不能當作獨立的正確率。方法與結果見 [選字評測](benchmark.md)。

來源：[tools/fair-eval/run.py:57-63]() [tools/fair-eval/PROTOCOL.md:56-84]() [tests/fair/README.md:1-24]() [tests/rerank-900/verification.md:1-12]()

## 問題回報與診斷

選字錯誤的回報表單要求輸入方式、鍵盤排列、版本，以及按鍵與預期結果，讓問題可以用相同按鍵重現。游標前的文字也列為欄位，因為它會影響選字。

Linux 設定視窗可產生診斷資訊。環境變數只有在值屬於預先允許的清單時才會輸出，否則一律顯示 `unknown`。新的設定項目也要先加入清單才會出現，避免診斷內容洩漏使用者資料。

安全性漏洞不經公開 Issue，改由 GitHub 的私下回報功能提交。僅最新發行版提供安全性修正。

來源：[.github/ISSUE_TEMPLATE/conversion_error.yml:1-49]() [platforms/linux/Settings/Diagnostics.h:10-32]() [SECURITY.md:3-9]()
