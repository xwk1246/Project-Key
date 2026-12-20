<p align="center">
  <strong>Project Key Kaname Project（PKKP）</strong><br>
  Project Key 的新架構研究計畫：目標對於降低按鍵延遲與記憶體用量，提升選字正確率。將於不久的將來推出！！
</p>

<p align="center">
  <img alt="Project Key：整句「我們把舊的程式重構成模組」，可能選錯的「程式」以底線標出，下方為候選列" src=".github/assets/hero.png" width="780">
</p>

<p align="center">
  <strong>Project Key 支援注音、拼音、雙拼與日文輸入。</strong><br>
  依整句上下文選字，並在預覽中標示可能需要修正的字詞。
</p>

<p align="center">
  <a href="https://github.com/KoukeNeko/Project-Key/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/KoukeNeko/Project-Key?style=for-the-badge&label=RELEASE&color=2196F3"></a>
  <a href="https://github.com/KoukeNeko/Project-Key/releases"><img alt="Downloads" src="https://img.shields.io/endpoint?url=https%3A%2F%2Fkoukeneko.github.io%2FProject-Key%2Fdownloads.json&style=for-the-badge"></a>
  <a href="https://github.com/KoukeNeko/Project-Key/actions/workflows/ci.yml"><img alt="CI" src="https://img.shields.io/github/actions/workflow/status/KoukeNeko/Project-Key/ci.yml?branch=main&style=for-the-badge&label=CI"></a>
</p>

<p align="center">
  <a href="#安裝">安裝</a> · <a href="#主要功能">主要功能</a> · <a href="#常用按鍵">常用按鍵</a> · <a href="#選字正確率">選字正確率</a> · <a href="#更新與移除">更新與移除</a> · <a href="PRIVACY.md">隱私權政策</a> · <a href="https://github.com/KoukeNeko/Project-Key/wiki">Wiki</a>
</p>

## 安裝

| 平台 | 安裝方式 |
| --- | --- |
| macOS 13 以上（Apple 晶片） | 下載 [`.pkg` 安裝程式][release]，或執行 `brew install --cask koukeneko/tap/project-key` |
| Windows 10 1903 以上（x64／ARM64） | 下載[對應架構的 `setup.exe`][release]，或使用 [Scoop](#windows-scoop) 安裝 |
| Linux（Fcitx5） | Debian、Ubuntu、Fedora、openSUSE、Arch、Gentoo 及其衍生版可使用下方指令 |

**iOS 版仍在開發中，尚無可用版本。**

### Windows (Scoop)

已安裝 Scoop 的使用者可在 PowerShell 執行下列指令。若已加入 `koukeneko` 套件來源，只需執行第二行。

```powershell
scoop bucket add koukeneko https://github.com/KoukeNeko/scoop-bucket
scoop install koukeneko/project-key
```

### Linux（Fcitx5）

```sh
curl -fsSL https://github.com/KoukeNeko/Project-Key/releases/latest/download/install.sh | sh
```

<details>
<summary><strong>Linux 發行版支援與安裝方式</strong></summary>

安裝指令會依發行版選擇安裝方式。從原始碼建置通常需要數分鐘。

| 發行版 | 安裝方式 |
| --- | --- |
| Ubuntu、Kubuntu 22.04 與 24.04、Debian 13、Pop!_OS 24.04、Fedora 43 | 透過套件庫安裝 |
| Gentoo（amd64、arm64） | 透過 [Portage](docs/installation.md#gentooportage) 從原始碼建置 |
| Arch Linux 及其衍生版 | 從原始碼建置，亦可自行下載 [`.pkg.tar.zst` 套件][release] |
| openSUSE Leap 16.0 | 從原始碼建置，亦可自行下載 [`.rpm` 套件][release]（連同 `fcitx5-projectkey-data`） |
| 其他 Debian、Ubuntu、Fedora 版本 | 從原始碼建置 |

[已測試的桌面環境](docs/installation.md#linuxfcitx5) · [手動設定套件庫與桌面整合](https://github.com/KoukeNeko/Project-Key/wiki/Linux-Desktop-Guide)

</details>

### 初次設定

- **macOS**　安裝後，在歡迎視窗按「加入」，將 Project Key 加入系統輸入法。選字模型已內建。
- **Windows**　安裝程式會自動加入輸入法。
- **Linux**　請以一般使用者執行上方指令，安裝時會自動加入輸入法。GNOME 使用者須重新登入後才會生效。

## 主要功能

### 中文整句選字

Project Key 會根據游標前的文字與正在輸入的句子排列候選字，並在預覽中以底線標出可能需要修正的字詞。輸入長句時，可先打完整句，再按 `↓` 開啟候選列，用 `Tab` 逐一檢查標示處。

- **注音**　支援大千、倚天、許氏、倚天 26 鍵及 IBM 排列。可開啟省略聲調、注音順序容錯或近似音。習慣逐字選字的使用者可在桌面版「打字」設定中啟用「ㄅ半模式」。
- **拼音與雙拼**　提供 19 種方案，支援簡拼。桌面版可設定組字音節上限，或啟用數字鍵選字，搭配空白鍵逐詞確認。
- **中英混打**　在注音模式下可連續輸入「我用GitHub管理專案」，無須切換語言。中英互轉也支援 `ChatGPT`、`iPhone` 等專有名稱的大小寫。

### 選字與修正

以「我們把舊的程式重構成模組」為例，如果預覽將「程式」轉成「城市」，可以保留整句，只修改這個詞。

1. 用方向鍵將游標移至「城市」，按 `↓` 開啟候選列。
2. 按「程式」對應的數字鍵完成選字。若還有其他標示處，可在選字時按 `Tab` 跳轉。
3. 確認整句後按 `Enter` 送出。

若經常輸入同一個專有名詞，可在組字時按住 `Shift`，用左右鍵選取完整詞組，再按 `Enter` 加入自訂詞。

### 日文輸入（Beta）

支援羅馬字、注音與 JIS 假名。桌面版預設在輸入時即時轉換為漢字，也可開啟「日文傳統變換」，先輸入假名，再按空白鍵選字。

- **調整文節**　開啟候選列後，用 `←`、`→` 切換文節，按住 `Shift` 搭配方向鍵縮短或延長選字範圍。
- **詞彙補全**　輸入至少兩個假名後，按 `Shift+Tab` 預覽補全結果。例如輸入 `きょう` 可查看和曆日期。
- **重新選字**　在支援讀取游標前文字的應用程式中，剛送出日文後可按 `Shift+Backspace` 重新選字。

日文專名使用 [JMnedict](https://www.edrdg.org/enamdict/enamdict_doc.html) 離線索引。例如輸入 `みなみくりはしえき`，可直接選取「南栗橋駅」。日文隱私模式會停用選字學習、打字統計及重新選字。

### 個人化與隱私

- **詞彙管理**　可將常用人名、地名或專業術語加入自訂詞，排除不需要的候選字，或刪除單筆選字學習紀錄。
- **打字統計**　預設關閉。啟用後可查看鍵盤熱力圖、左右手負荷及最近 7 個使用日的打字統計。本機僅保存彙總數字，不記錄輸入內容或按鍵順序。
- **語音輸入**　可下載台灣黑熊 BlackBear-ASR 或 Qwen3-ASR 0.6B 模型，在本機完成辨識。支援按住錄音與免持錄音，錄音不會上傳。

[輸入方式與組字規則](https://github.com/KoukeNeko/Project-Key/wiki/Input-Methods) · [設定與隱私](https://github.com/KoukeNeko/Project-Key/wiki/Settings-and-Privacy)

## 常用按鍵

| 操作時機 | 按鍵 | 功能 |
| --- | --- | --- |
| 注音組字中 | `Space` | 完成一聲音節，沒有未完成的注音時則開啟候選列 |
| 拼音組字中 | `Space` | 預設送出整句，啟用數字鍵選字後改為逐詞確認 |
| 中文組字中 | `↓` | 開啟候選列 |
| 中文組字中 | `Shift+←`、`Shift+→` | 選取音節，再按 `Enter` 加入自訂詞 |
| 選字中 | `1–9` | 依候選列顯示的編號選字 |
| 選字中 | `Tab` | 跳至下一個有底線標示的字詞 |
| 選字中 | `+` | 將反白的候選字加入自訂詞 |
| 選字中 | 連按兩次 `Delete` | 排除反白的候選字 |
| 選字中 | `Alt+Backspace` | 刪除反白候選字的學習紀錄 |
| 加入或排除後 | `Backspace` | 立即撤銷上一步操作 |
| 組字中 | `` ` ``、`~` | 分別開啟符號表、表情符號表 |
| 日文組字中 | `F6`–`F10` | 依序轉為平假名、片假名、半形片假名、全形英數或半形英數 |
| 聯想詞已啟用 | `Shift+1–9` | 送出上一個詞後，選取接續的聯想詞 |
| 一般輸入 | `Shift+Space` | 切換全形與半形 |
| 語音輸入已啟用 | 右 `Alt`（macOS 右 `⌥`） | 按住錄音、放開辨識，連按兩下啟動免持錄音 |

[更多按鍵與操作範例](docs/input.md) · [完整按鍵表](https://github.com/KoukeNeko/Project-Key/wiki/Keybindings)

## 選字正確率

第三批盲測涵蓋 19 類語料，共 5,700 句。測試在 macOS 上逐鍵輸入整句，中途不手動選字，只有整句與原文完全相符才計為正確。

| 輸入法 | 全部（19 類） | 真實 4 類 | 生成 15 類 | 帶前文 | 記憶體（footprint） |
|---|---:|---:|---:|---:|---:|
| **Project Key 0.19.3**（加測） | **88.4%** | **86.6%** | **88.9%** | **90.3%** | **28.1 MB** |
| **Project Key 0.17.4**（主批次基準） | **88.1%** | **86.2%** | **88.5%** | **90.0%** | 71.9 MB |
| 善解輸入法 1.2.2（預設設定） | 85.4% | 83.8% | 85.8% | 87.1% | 243.3 MB |
| 靈犀注音（0c）0.2.19 | 84.1% | 84.6% | 84.0% | 84.1% | 280.9 MB |
| macOS 內建注音（macOS 27.3） | 74.9% | 72.4% | 75.6% | 74.8% | 22.4 MB |
| Taipo 0.1.0-beta | 71.3% | 69.9% | 71.6% | 71.3% | 129.5 MB |
| 狗哥智慧輸入法 1.7.0 | 70.8% | 70.8% | 70.8% | 70.8% | 47.6 MB |
| 千秋 1.2.10 | 68.8% | 66.2% | 69.5% | 68.8% | 40.5 MB |
| 知音 0.1.9* | 54.2% | 53.8% | 54.2% | 54.4% | 2,081.9 MB |
| 唯音 5.1.5 | 54.0% | 53.8% | 54.0% | 54.0% | 58.4 MB |
| 琦琦輸入法 1.5.6（開發者實測） | 52.5% | 48.7% | 53.5% | 52.5% | 46.1 MB |
| 小麥注音 3.1.1 | 52.2% | 56.2% | 51.1% | 52.2% | 13.7 MB |
| 如喜 0.9.9.12.6 | 51.9% | 56.2% | 50.8% | 51.9% | 150.6 MB |

[琦琦輸入法 1.5.6](https://polobread.github.io/KeyKeyWeb/benchmark.html) 為開發者於 2026-12-20 使用「好打注音／標準」在 M2 Pro、macOS 27.2.1 上的同集實測。第一組寫入 1 筆 Bigram 學習記錄，後兩組學習資料為空。

主批次測試前會隔離使用者資料並關閉學習。善解輸入法受系統沙盒限制，沿用既有預設設定。記憶體欄列出主要測試條件下的峰值，多行程輸入法採各常駐行程峰值加總。

\* 知音 0.1.9 的組字上限為 40 個注音符號，測試中 16 字以上的句子均遭截斷。

0.19.3 使用 `models-2026-12-18` 在同一批測試集上補測。提供前文時，測試程式會在游標前放入最多 64 字的原文。

[互動圖表](https://koukeneko.github.io/Project-Key/benchmark.html) · [各輸入法比較與測試條件](docs/benchmark.md) · [測試語料](tests/fair/README.md)

## 更新與移除

有新版本時，輸入法選單會顯示更新提示。macOS 的選字模型隨程式更新，語音模型可在設定中獨立下載。其他平台若只需更新選字模型，可前往「設定 → 關於 → 選字模型」。更新或移除程式後，系統會保留自訂詞、排除詞、選字紀錄及個人設定。

| 安裝方式 | 更新 | 移除 |
| --- | --- | --- |
| macOS Homebrew | `brew upgrade --cask project-key` | `brew uninstall --cask project-key` |
| Windows 安裝程式 | 執行[新版安裝程式][release] | 在「設定 → 應用程式」移除 Project Key |
| Windows Scoop | `scoop update project-key` | `scoop uninstall project-key` |
| Linux | 再次執行安裝指令，或透過套件管理員更新 | [執行移除指令](docs/installation.md#更新與移除) |

## 回報問題

在桌面版開啟「設定 → 關於 → 自我診斷」，確認內容後按「複製診斷資訊」，可連同重現步驟貼到 [GitHub Issues](https://github.com/KoukeNeko/Project-Key/issues/new)。報告在本機產生，包含版本、執行環境、輸入設定與語音模型安裝狀態，不含輸入內容、自訂選字鍵文字、詞庫、學習紀錄或檔案路徑。無法判讀的選項顯示為 `unknown`。

## 開發與建置

各平台共用 [C++20 核心引擎](core/engine/)，負責組字、候選字排序與按鍵處理。[平台整合程式](platforms/) 分別使用 macOS InputMethodKit、Windows TSF、Linux Fcitx5 與開發中的 [iOS 鍵盤擴充功能](platforms/ios/README.md)。

建置腳本會下載 [指定版本](MCBOPOMOFO_COMMIT) 的小麥注音（McBopomofo）、產生詞庫並執行引擎測試。若要使用與發行版相同的選字模型，可執行 `tools/bigram-trainer/fetch-models.sh`。

[各平台建置指令與工具需求](docs/installation.md#相容性與從原始碼建置) · [架構與上下文模型](https://github.com/KoukeNeko/Project-Key/wiki/Architecture-and-Models) · [評測工具](tools/fair-eval/README.md)

## 授權

Project Key 以 [MITNC-1.0](LICENSE)（MIT + NO CLAUDE License）授權發布。詞庫與選字引擎源自 [McBopomofo](https://github.com/openvanilla/McBopomofo)（MIT）。發行版所附上下文模型以 CC BY-SA 4.0 授權，補充詞彙後的詞庫以 LGPL-2.1-or-later 授權；詳見 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。

### 商標

macOS、iOS 為 Apple Inc. 的商標，Windows 為 Microsoft Corporation 的商標，Linux 為 Linus Torvalds 的註冊商標。Project Key 與上述公司無任何關聯，名稱僅用於識別相關平台。

[release]: https://github.com/KoukeNeko/Project-Key/releases/latest
