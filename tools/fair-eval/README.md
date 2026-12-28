# fair-eval：注音輸入法盲測工具

本資料夾收錄盲測所用的工具，用於在受測系統均未接觸過的測試集上，比較 Project Key、善解與 0c 的選字正確率。協定見 [PROTOCOL.md](PROTOCOL.md)；macOS 各輸入法的實測輸出、版本與記憶體紀錄見 [`fair-eval-2026-12` 分支的 reports/fair-2026-12](https://github.com/KoukeNeko/Project-Key/tree/fair-eval-2026-12/reports/fair-2026-12)。測試集位於 [tests/fair/](../../tests/fair/)，**不得用於任何訓練或調校**。

## 檔案

| 檔案 | 用途 |
|---|---|
| `collect/` | 測試文字的來源：抓取政府新聞稿的腳本（`scrape.py` 產生上一層的 `news.jsonl`，快取存於 `raw/`；遵守 robots.txt，同一主機每次請求間隔至少 1.1 秒）、各機關的授權紀錄（`news-sources.md`）與口語文字的撰寫指示（`chat-brief.md`）；第三批另有開放資料介面的蒐集腳本（`opendata.py`）、生成類的撰寫指示與紀錄（`gen-brief.md`）及合併腳本（`written.py`） |
| `make_testset.py` | 切分、篩選、去污染與抽樣，產生不含讀音的列 |
| `moe.py` | 讀取教育部辭典的字頭與讀音 |
| `ANNOTATION.md` | 讀音標註規範（校對者與判定者依此作業） |
| `readings.py` | 讀音：`propose` 產生自動提議，`agree` 比較兩位校對者，`apply` 寫出兩份測試集與 `MANIFEST` |
| `run.py` | 對凍結的測試集執行一套系統，輸出每列送出的文字 |
| `score.py` | 計算正確率、CER、信賴區間與成對檢定；輸出盲評用的錯誤清單 |
| [`adapters/llavon/`](#拉風輸入法引擎測試) | 拉風輸入法的 macOS 引擎測試，直接呼叫 C API，與實裝版分開報告 |
| [`adapters/vchewing/`](#唯音輸入法-523-引擎測試) | 唯音輸入法 v5.2.3 的無頭掛具測試，呼叫 `vChewingDebuggable --cli benchmark`，支援原廠辭典與外掛 DOTF 模型 |
| `adapters/projectkey/build.ps1` | 以 MSVC 建置 Project Key 的評測介面程式 |
| `adapters/shanjie/` | 善解的逐鍵驅動程式（Rust，呼叫善解自身的 `cli::replay`）；第二個參數選聊天或書面設定 |
| `mac/` | macOS 安裝版的驅動程式：`imedrive.swift` 與建出兩個 App 的 `build.sh`，見下方「macOS 安裝版」 |
| `adapters/zeroc/` | 0c 的驅動程式（Go，以 `-overlay` 編入 0c 模組，授權為 AGPL-3.0-only），不收錄於 main；見 [`fair-eval-2026-12` 分支](https://github.com/KoukeNeko/Project-Key/tree/fair-eval-2026-12/tools/fair-eval/adapters/zeroc) |

## 重現步驟（Windows）

環境需求：Python 3.11 以上（`uv`）、Visual Studio 2022 以上的 MSVC、Rust、Go，以及執行過 `platforms/windows/build.ps1` 的 McBopomofo 物件檔。

```powershell
# 1. 取得各系統
git worktree add --detach <pk> f154da3                   # Project Key
git clone https://github.com/Nanako0129/shanjie <sj>; git -C <sj> checkout b180ac9
#    善解的模型依 <sj>\data\*.sha256 自其發行版下載到 <sj>\data\lm
git clone https://github.com/0c-biggo/0c-ime <zc>; git -C <zc> checkout v0.2.17
#    0c 的發行包 0c-ime-0.2.17（assets\data、models\select），以及裝有 numpy、onnxruntime 的 Python
#    Project Key 的模型：models-2026-12-08 發行版的 data.txt、bigram.bin、chars.bin、sentence.bin

# 2. 建置驅動程式
adapters\projectkey\build.ps1 -Checkout <pk> -Out <bin>
adapters\shanjie\build.ps1    -Checkout <sj> -Out <bin>
adapters\zeroc\build.ps1      -Source <zc>   -Out <bin>

# 3. 執行（每套系統、每種條件一次；--context 為有上下文的次要條件）
python -I run.py projectkey ..\..\tests\fair\fresh-2026-12.tsv out\projectkey.tsv --bin <bin>\projectkey.exe --models <models>
python -I run.py shanjie    ..\..\tests\fair\fresh-2026-12.tsv out\shanjie.tsv    --bin <bin>\sj-commit.exe
python -I run.py zeroc      ..\..\tests\fair\fresh-2026-12.tsv out\zeroc.tsv      --bin <bin>\zc-eval.exe `
  --release <0c-ime-0.2.17> --python <python> --worker <zc>\platforms\neural\runtime\sequence_runtime.py

#    善解依 App 切換聊天／書面設定；run.py shanjie 預設 --profile register，口語列用聊天設定、新聞列用書面設定
#    （--profile chat 為每列都用聊天設定）。這需要依步驟 2 重新建置的 sj-commit：舊版會忽略設定參數，一律用聊天設定
#    次要條件：同樣三行，加 --context 輸出到 out-context\；或改用 fresh-2026-12-typed.tsv 輸出到 out-typed\

# 4. 計分（每個輸出資料夾各一次；--sheet 產生盲評用的錯誤清單）
python -I score.py ..\..\tests\fair\fresh-2026-12.tsv out --variants <sj>\eval\variants.tsv --sheet out\sheet.jsonl
```

## macOS 安裝版

`mac/imedrive.swift` 將每一列的按鍵送入已安裝的輸入法，並記錄該輸入法送出的文字。`mac/build.sh` 由同一次編譯產生兩個 App，兩者僅 bundle ID 與名稱不同：

| App | bundle ID | `run.py` 參數 | 輸入的列 |
|---|---|---|---|
| `imedrive.app` | `org.projectkey.fair-eval.imedrive` | `--bin` | 新聞（未指定 `--chat-bin` 時為全部） |
| `imedrive-chat.app` | `org.projectkey.fair-eval.imedrive.chat` | `--chat-bin` | 口語 |

`--list` 列出已啟用的輸入來源；`run.py` 的 `--source` 採用其中的 id。

```sh
mac/build.sh
mac/imedrive.app/Contents/MacOS/imedrive --list
python3 -I run.py mac ../../tests/fair/fresh-2026-12.tsv out-context/<系統>.tsv \
  --bin mac/imedrive.app --chat-bin mac/imedrive-chat.app --source <輸入來源 id> --context
```

- **以 App 形式封裝的理由**：輸入法可取得目前輸入對象 App 的 bundle ID。以 `swiftc -o imedrive` 編譯出的單一執行檔不具 bundle ID；善解對不具 bundle ID 的 client 會暫停學習，且不讀取游標前的文字，`--context` 因而對其無效（善解 `docs/spec/learning.md` §2.2、§3.1）。
- **口語列使用另一個 App 的理由**：部分輸入法依 App 切換設定。善解預設於聊天 App 採聊天設定、於其他 App 採書面設定，使用者亦可在輸入選單中逐一指定（善解 `docs/spec/macos-shell.md` §5）。口語列由 `imedrive-chat.app` 輸入、新聞列由 `imedrive.app` 輸入，兩者即可分別對應使用者在聊天 App 與一般寫作 App 中的設定。

善解的設定：將 `imedrive-chat.app` 指定為聊天設定（等同於在輸入選單勾選「這個 App 用聊天設定」）；`imedrive.app` 無須設定，預設即為書面設定。善解僅於啟動時讀取此設定，因此須先結束善解再寫入，並於**重新開機**後才開始執行：

```sh
P=~/Library/Containers/com.nyanako.inputmethod.shanjie/Data/Library/Preferences/com.nyanako.inputmethod.shanjie.plist
pkill -U "$(id -u)" -f '/Input Methods/善解輸入法\.app/Contents/MacOS/shanjie( |$)'
defaults write "$P" appProfiles -dict org.projectkey.fair-eval.imedrive.chat chat
sleep 2; killall cfprefsd; sleep 1
defaults read "$P" appProfiles
sync; sudo shutdown -r now
```

`defaults read` 應輸出 `"org.projectkey.fair-eval.imedrive.chat" = chat;`。結束善解之後不得直接開始執行：善解由系統重新啟動後的十餘秒內，按下 Return 可能尚未送出組字，最初數列的輸出因而為空或不完整，其後一列則會夾帶先前累積的文字，而 `run.py` 無法偵測此情形。重新開機後由系統依正常程序啟動善解，即無此問題。

`-dict` 會取代全部的個別 App 設定；若已在選單中為其他 App 指定過設定，請改用 `-dict-add`。

測試集的建置（步驟 0，已完成，記錄於此以供查核）：

```powershell
uv run --no-project --with pyahocorasick --with openpyxl python -I make_testset.py --news news.jsonl --chat chat-written.txt `
  --corpora <Project Key 訓練語料> --moe <重編國語辭典修訂本.xlsx> <國語辭典簡編本.xlsx> --out rows.tsv
python -I -X utf8 readings.py propose rows.tsv --proposal proposal.jsonl --moe <修訂本.xlsx> <簡編本.xlsx>
#    兩位校對者依 ANNOTATION.md 各自寫出更正檔（v1\*.jsonl、v2\*.jsonl）
python -I -X utf8 readings.py agree rows.tsv --proposal proposal.jsonl --v1 v1\*.jsonl --v2 v2\*.jsonl --disagreements disagreements.jsonl --moe ...
#    判定者對 disagreements.jsonl 逐一擇定讀音（adjudication.jsonl）
python -I -X utf8 readings.py apply rows.tsv --proposal proposal.jsonl --v1 ... --v2 ... --adjudication adjudication.jsonl `
  --out ..\..\tests\fair\fresh-2026-12.tsv --typed ..\..\tests\fair\fresh-2026-12-typed.tsv --moe ...
```

## 第三批（十九個分類）

分類、來源與規則見 [PROTOCOL.md](PROTOCOL.md) 第 7 節。十三個生成類先行建置並凍結（`fresh-2026-12-c-written.tsv`）；四個真實類與後增的兩個生成類（`gazette`、`travel`）於 12 月 14 日建置，各分類的文字日期範圍見 `PROTOCOL.md` 第 7.1 節。

```sh
# 生成類：三個模型各依 collect/gen-brief.md 寫出 <gen>/<model>/<register>.txt，合併成 <gen>/<register>.jsonl
python3 -I collect/written.py <gen>

# 真實類（uv run --no-project --with requests --with beautifulsoup4 python -I ...）
collect/scrape.py --dates=2026-12-11,2026-12-12,2026-12-13 --out=<dir>           # news
collect/opendata.py health --since=2026-11-01 --out=<dir>
collect/opendata.py speech --since=2026-10-01 --out=<dir>                         # 依會議日期
collect/opendata.py wiki   --since=2026-12-08 --until=2026-12-10 --out=<dir>      # --until 之後至少三日再執行

# 建置：每個分類一組 --input <分類> <formal|chat> <檔案> 300；--corpora 可列多個資料夾
uv run --no-project --with pyahocorasick --with openpyxl python -I make_testset.py \
  --input legal formal <gen>/legal.jsonl 300 ... --input chat chat <gen>/chat.jsonl 300 ... \
  --exclude ../../tests/fair/fresh-2026-12.tsv ../../tests/fair/fresh-2026-12-b.tsv --prefix c \
  --corpora <訓練語料> ... --moe <修訂本.xlsx> <簡編本.xlsx> --out rows.tsv
#    12 月 14 日的建置：--input 依序為 health、speech、wiki、news、gazette、travel（均為 formal），--exclude 另加 fresh-2026-12-c-written.tsv；
#    建置後依分類分成 fresh-2026-12-c.tsv 與 fresh-2026-12-c-wiki.tsv 兩份
# 讀音：readings.py propose、agree、apply，同上方「測試集的建置」
```

macOS 上的正式執行（`PROTOCOL.md` 7.4）以 `mac/run-ime.sh` 進行。該腳本以輸入來源 id 與 App 路徑指定受測對象，適用於任何已安裝且已啟用的輸入法，不限於本文件列出的系統。

```sh
mac/build.sh
mac/imedrive.app/Contents/MacOS/imedrive --list          # 列出已啟用的輸入來源 id
mac/run-ime.sh <名稱> <輸入來源 id> <輸入法的 .app> ../../tests/fair/fresh-2026-12-c-written.tsv
python3 -I score.py ../../tests/fair/fresh-2026-12-c-written.tsv       out/primary   # 另列各類平均（全部／真實／生成）與依句長的結果
python3 -I score.py ../../tests/fair/fresh-2026-12-c-written.tsv       out/context
python3 -I score.py ../../tests/fair/fresh-2026-12-c-written-typed.tsv out/typed
```

第三批分為三份測試集（`fresh-2026-12-c-written.tsv`、`fresh-2026-12-c.tsv`、`fresh-2026-12-c-wiki.tsv`），各自以獨立的輸出資料夾執行（`OUT=out-c mac/run-ime.sh ...`）。`PROTOCOL.md` 7.4 的主要指標為十九個分類的平均，計分前先將三份測試集與各系統的三份輸出接合；各列以 `id` 對應，`id` 在三份之間不重複：

```sh
T=../../tests/fair; mkdir -p all/primary
awk 'FNR>1 || NR==1' $T/fresh-2026-12-c-written.tsv $T/fresh-2026-12-c.tsv $T/fresh-2026-12-c-wiki.tsv > all/testset.tsv
for f in out/primary/*.tsv; do n=$(basename "$f")
  awk 'FNR>1 || NR==1' "out/primary/$n" "out-c/primary/$n" "out-wiki/primary/$n" > "all/primary/$n"; done
python3 -I score.py all/testset.tsv all/primary     # context 條件同法；typed 條件改接三份 -typed.tsv
```

- **條件**：未指定時依序執行 `primary`、`context`、`typed` 三種條件，結果寫入 `out/<條件>/<名稱>.tsv`。僅執行部分條件時，將條件名稱列於指令末尾。已完成的條件不重複執行；中斷的條件以相同指令重新執行時，自中斷處接續。
- **次要條件不重複輸入**：`primary` 完成後，`context` 與 `typed` 不再輸入與 `primary` 輸入相同的列（沒有前文且按鍵相同），沿用其輸出；`context` 先輸入 300 列有前文的列，輸出與 `primary` 完全相同時，其餘各列亦沿用（`PROTOCOL.md` 7.4）。輸出檔的 `typed` 欄標示各列為本次輸入（1）或沿用（0）。對應 `run.py` 的 `--primary <primary 的輸出檔>` 與 `--probe 300`；不給 `--primary` 時輸入全部的列。
- **送出後的等候**：按 Enter 後等候文字連續 200 毫秒不變（`run.py --commit-wait`，預設 200）。每十列中的一列另等至連續 500 毫秒不變作為查核，結果記於 `.json` 的 `commit_wait_check`（`PROTOCOL.md` 7.4）。
- **紀錄**：每次執行另行記錄輸入法的版本與檔案 SHA-256（`out/bundles/`）及每秒的記憶體用量（`out/memory/`）；各程序的峰值彙整於 `out/memory.tsv`。
- **暖機檢查**：輸入測試集之前，先輸入兩列不屬於任何測試集的句子。輸出不含中文時（例如授權過期或缺少系統權限），腳本以結束碼 20 中止，不輸入測試集。
- **依 App 切換設定的輸入法**：加上 `--app chat` 或 `--app formal`，整份測試集即由該 App 輸入。善解的兩種設定各執行一次，並視為兩套系統分別報告（設定方式見上方「macOS 安裝版」）：

  ```sh
  mac/run-ime.sh bopomola-chat   com.nyanako.inputmethod.shanjie.shanjie.zhuyin "$HOME/Library/Input Methods/善解輸入法.app" <測試集> --app chat
  mac/run-ime.sh bopomola-formal com.nyanako.inputmethod.shanjie.shanjie.zhuyin "$HOME/Library/Input Methods/善解輸入法.app" <測試集> --app formal
  ```

- **隔離**：`run-ime.sh` 不更動輸入法的設定與使用者資料。執行者須依 `PROTOCOL.md` 第 3a 節，於執行前關閉自動學習，並將學習紀錄與自訂詞移出，執行結束後復原。本批受測的輸入法可由 `mac/iso.sh` 代為執行：`isolate <代號>` 備份並重設偏好設定、移出使用者資料、關閉學習；`restore <代號>` 移回資料並以 SHA-256 核對。`iso.sh` 需要輸入來源的輔助程式，建置方式為 `swiftc -O -o ~/pk-fair/tisctl mac/tisctl.swift`。善解的資料位於沙盒容器，無法由外部移出，不在 `iso.sh` 的處理範圍，須於其設定中關閉學習。其他輸入法須自行處理。
- **執行環境**：執行期間不得操作鍵盤、滑鼠或切換視窗，否則輸入會落入驅動程式的視窗。每個條件開始前，腳本會等待鍵盤與滑鼠連續 120 秒無輸入。同一輸出資料夾同時只允許一份腳本執行。

本批受測的輸入法如下，輸入來源 id 與 App 路徑即 `mac/run-ime.sh` 的第二、三個參數（`mac/iso.sh` 的 `source_of`、`app_of` 為同一份對照）。各套於執行時的版本與檔案 SHA-256 隨結果記錄於 `out/bundles/`。簡單注音與ㄅ半注音逐字選字，本批不執行（`PROTOCOL.md` 7.4）；兩者留在表中，供 `mac/iso.sh` 與前兩批對照。

| 代號 | 輸入法 | 輸入來源 id | App |
|---|---|---|---|
| `projectkey` | Project Key | `org.projectkey.inputmethod.ProjectKey.ProjectKey.Bopomofo` | `~/Library/Input Methods/ProjectKey.app` |
| `bopomola-chat`、`bopomola-formal` | 善解（BopoMola） | `com.nyanako.inputmethod.shanjie.shanjie.zhuyin` | `~/Library/Input Methods/善解輸入法.app` |
| `lingxi` | 0c（靈犀注音） | `com.biggo.inputmethod.0c.Bopomofo` | `~/Library/Input Methods/0c.app` |
| `zingime` | 晶晶（ZingIME） | `tw.zingime.inputmethod.ZingIME.ZingIME.Bopomofo` | `~/Library/Input Methods/ZingIME.app` |
| `vchewing` | 唯音（vChewing-CHT） | `org.atelierInmu.inputmethod.vChewing.IMECHT` | `~/Library/Input Methods/vChewing.app` |
| `mcbopomofo` | 小麥注音 | `org.openvanilla.inputmethod.McBopomofo.McBopomofo.Bopomofo` | `~/Library/Input Methods/McBopomofo.app` |
| `plainbopomofo` | 簡單注音 | `org.openvanilla.inputmethod.McBopomofo.McBopomofo.PlainBopomofo` | `~/Library/Input Methods/McBopomofo.app` |
| `chewing` | 超注音 | `tw.superime.inputmethod.ChaozhuyinMacOS.zhuyin` | `/Library/Input Methods/ChaozhuyinMacOS.app` |
| `bpmhalf` | ㄅ半注音 | `com.waynesan.inputmethod.BopomofoHalf.BopomofoHalf.Bopomofo` | `/Library/Input Methods/BopomofoHalf.app` |
| `apple` | macOS 內建注音 | `com.apple.inputmethod.TCIM.Zhuyin` | `/System/Library/Input Methods/TCIM.app` |
| `taipo` | Taipo | `com.unknowntpo.inputmethod.Taipo.zhuyin` | `~/Library/Input Methods/TaipoIME.app` |
| `chiakey` | 千秋 | `com.chiakey.inputmethod.ChiaKey.Hant` | `~/Library/Input Methods/ChiaKey.app` |
| `ruhi` | 如喜 | `org.ruhos.ruhi.inputmethod.RuhI.RuhI.zhHant` | `/Library/Input Methods/RuhI.app` |
| `gouge` | 狗哥智慧輸入法 | `tw.local.inputmethod.GougeSmartInput.Zhuyin` | `/Library/Input Methods/狗哥智慧輸入法.app` |
| `zhiyin` | 知音 | `org.zhiyin.inputmethod.Zhiyin` | `/Library/Input Methods/Zhiyin.app` |

## 拉風輸入法引擎測試

在 Apple Silicon 上使用 [ime-unix v0.14.0](https://github.com/llavon-ime/ime-unix/releases/tag/v0.14.0) 的 C API 與同版 macOS 套件內的推論服務、字表和模型。直接解開套件即可，不需要安裝輸入來源。請先準備 Xcode 命令列工具、CMake、nlohmann_json 3.12.0、Python 3 和已登入的 GitHub CLI。

在 `tools/fair-eval/adapters/llavon/` 目錄執行以下指令。若 CMake 找不到 nlohmann_json，可用 `-DCMAKE_PREFIX_PATH` 指定安裝位置。

```bash
work=$(mktemp -d)
gh repo clone llavon-ime/ime-unix "$work/src" -- --branch v0.14.0 --depth 1
gh release download v0.14.0 -R llavon-ime/ime-unix -p '*.pkg' -D "$work"
pkg="$work/llavon-ime-0.14.0-arm64.pkg"
echo "3b4acc4ebddeb0622e3172394d51db8bed5eae9827a75dca9db899774e0ecb3f  $pkg" | shasum -a 256 -c - || exit 1
pkgutil --expand-full "$pkg" "$work/expanded"
release="$work/expanded/llavon-ime-component.pkg/Payload/Library/Application Support/llavon-ime"
cmake -S "$work/src/engine" -B "$work/build" -DCMAKE_BUILD_TYPE=Release \
  -DLLAVON_IME_ENGINE_BUILD_TESTS=OFF \
  -DLLAVON_IME_TABLE_SOURCE_DIR="$release/payload/share/llavon-ime/tables"
cmake --build "$work/build" -j 6
clang++ -std=c++20 -O2 -I "$work/src/engine/include" main.cpp \
  "$work/build/libllavon_ime_engine.a" "$work/build/protocol/libllavon_ime_protocol.a" \
  -framework CoreFoundation -o "$work/driver"
gh api 'repos/Nanako0129/shanjie/contents/eval/variants.tsv?ref=b180ac9' \
  -H 'Accept: application/vnd.github.raw+json' > "$work/variants.tsv"
python3 -I benchmark.py "$work/driver" "$release" "$work/variants.tsv" "$work/results"
```

程式會核對第三批三份題庫的 SHA-256，依 wiki、written、其餘五類的順序執行。先輸入「你好」暖機 15 秒，再逐句清空前文、以大千鍵位連續送鍵，按 Return 後等引擎完成非同步選字。每句最多等 10 秒，逾時或沒有輸出即停止。測試不載入使用者詞庫，不操作候選字。

`results/llavon.tsv` 記錄題號、送出文字及按鍵呼叫耗時。耗時未含等待推論的時間，不能當作輸入延遲。請檢查 `service.log` 的模型載入與後端紀錄。若只取得字表候選，該次結果無效。`sha256.json` 記錄輸入與執行檔雜湊，`scores.json` 和 `scores.md` 由共用的 [score.py](score.py) 產生。此測試未經 macOS 組字視窗，僅評估無前文的引擎選字。

## 唯音輸入法 5.2.3 引擎測試

使用 [vChewing-macOS 5.2.3](https://github.com/vChewing/vChewing-macOS/releases/tag/5.2.3)（commit `6ecf5415`）內建的無頭評測介面 `vChewingDebuggable --cli benchmark`，不需安裝輸入來源，且每次請求皆在隔離的 `InMemoryDefaultsStore` 內執行，不影響本機使用者偏好與詞庫。請先準備 Xcode、Python 3 與已登入的 GitHub CLI。

```bash
work=$(mktemp -d)
gh repo clone vChewing/vChewing-macOS "$work/src" -- --branch 5.2.3 --depth 1
xcodebuild -project "$work/src/vChewing.xcodeproj" -scheme vChewingDebuggable \
  -configuration Release -derivedDataPath "$work/dd" \
  CODE_SIGN_IDENTITY="-" CODE_SIGNING_REQUIRED=NO build
app="$work/dd/Build/Products/Release/vChewingDebuggable.app"

# 1. 原廠辭典（無 DOTF）
python3 -I tools/fair-eval/adapters/vchewing/benchmark.py "$app" "$work/results/stock" \
  --system-code vchewing-5.2.3 --conditions primary context typed

# 2. 外掛 DOTF 模型（以 Project Key models-2026-12-25 sentence.bin 或善解 1.3.0 tinylm.sjtl 為例）
#    先依 Issue #231 / BopoMola #143 規格於 $work/dotf/ 備妥模型與 manifest.json（含相符之 model_crc32）
python3 -I tools/fair-eval/adapters/vchewing/benchmark.py "$app" "$work/results/pksm" \
  --system-code vchewing-5.2.3-pksm --manifest "$work/dotf/manifest.json" \
  --conditions primary typed --workers 4 --isolate-circuit-breaker
```

- **偏好隔離**：每筆請求皆顯式設定 `FetchSuggestionsFromPerceptionOverrideModel: false`、`UserPhrasesDatabaseBypassed: true` 與 `CheckUpdateAutomatically: false`（與 `mac/iso.sh` 一致），並採用大千鍵位（`keyboardParser: 0`）、關閉狂打模式（`furiousTyping: "off"`）。
- **防斷路器連鎖（`--isolate-circuit-breaker`）**：唯音 5.2.3 的 `ProcessRerankBackend` 內建 2.0 秒單次 RPC 逾時，且 `RerankCircuitBreaker` 於滑動視窗（20 句、最少 8 句）逾時率達 25% 或改選率達 75% 時會永久停用本會話的 DOTF。若依題庫原序於單一會話跑 Project Key DOTF，第 9 句即會跳脫；加上 `--isolate-circuit-breaker` 會先將長短句交錯，並將任何遭斷路器略過的列改以獨立 2 句小批次重跑，使每句皆在未修改版 2.0 秒逾時規則下獲得獨立評估。
- **記憶體與計分**：腳本透過 macOS `proc_pid_rusage`（`RUSAGE_INFO_V4`）同步追蹤 `vChewingDebuggable` 與其啟動的 `reranker` 子行程，記錄各行程峰值 RSS、footprint 與 `ri_lifetime_max_phys_footprint`。計分預設呼叫 `score.py` 不帶 `--variants`（與第三批 `mac-c` 主表完全一致），亦可傳入 `--variants` 附加 MOE 異體詞表。
