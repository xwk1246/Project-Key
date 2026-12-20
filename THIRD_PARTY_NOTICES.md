# Third-Party Notices and Attribution

Project Key 本體以 **MIT + NO CLAUDE License（MITNC-1.0）**（`SPDX: LicenseRef-MITNC-1.0`）授權發布，詳見 [`LICENSE`](LICENSE)（`Copyright (c) 2026 Project Key contributors`）。

本文件依「散布與授權邊界」區分下列四類第三方軟體與資料來源，並提供對應之版本識別、著作權聲明、SPDX 授權識別碼及條文檢附位置：

1. **隨專案散布或建置時靜態連結之元件**：隨原始碼或各平台二進位檔一同散布或連結。
2. **獨立授權之執行期資料檔與模型**：於執行期讀取、可由使用者自由替換或移除之資料與權重檔案；無該等檔案時，引擎自動回退至 McBopomofo 基礎詞庫與排序。
3. **宿主環境動態連結相依項目**：由作業系統或系統套件庫提供，不隨本專案散布。
4. **僅於本機訓練與評測使用之工具與來源**：用於本機語料建置、模型訓練或效能評測，不隨原始碼或發行版二進位檔散布。

---

## 元件與授權總覽

| 元件／資料集 | 鎖定版本／識別碼 | SPDX 授權 | 散布與使用範圍 | 隨附授權文件 |
|---|---|---|---|---|
| **McBopomofo** | `d2ab27f4` | `MIT` | 建置時下載並靜態連結（引擎與基礎詞庫） | `McBopomofo-LICENSE.txt` |
| **llama.cpp** | `b12283` | `MIT` | 建置時選用靜態連結（`PROJECTKEY_LLAMA`） | 上游 `LICENSE` |
| **miniaudio** | 隨 llama.cpp `b12283` 附帶 | `Unlicense OR MIT-0` | 隨 llama.cpp 建置並連結（語音錄音） | 上游 `LICENSE` |
| **OpenCC 繁簡轉換表** | `ver. 1.4.2` | `Apache-2.0` | 隨專案與發行版散布（`core/data/TSCharacters.txt`） | [`OPENCC-LICENSE.txt`](core/data/OPENCC-LICENSE.txt) |
| **Unicode CLDR / Emoji 資料** | CLDR + `emoji-test.txt` | `Unicode-3.0` | 隨專案與發行版散布（`core/data/emoji.txt`） | [`EMOJI-NOTICE.txt`](core/data/EMOJI-NOTICE.txt) |
| **SCOWL 英文詞表** | `2020.12.07`（en_US，size 60） | `LicenseRef-SCOWL` | 隨專案與發行版散布（`core/data/english-words.txt`） | [`SCOWL-LICENSE.txt`](core/data/SCOWL-LICENSE.txt) |
| **Wayland 協定 XML** | 6 份協定（見 1.6 節） | `MIT` | 隨專案散布（Linux 建置期產生介面碼） | 各 XML 檔 `<copyright>` |
| **Windows App SDK / CommunityToolkit** | `2.6.5` / `8.2.251219` | `MIT` | Windows 設定視窗（NuGet 建置納入） | NuGet 套件中繼資料 |
| **補充詞庫（`data.txt`）** | `models-*` 發行版 | `LGPL-2.1-or-later` | 執行期獨立讀取、可替換 | [`MODELS-NOTICE.txt`](tools/bigram-trainer/MODELS-NOTICE.txt)、[`LICENSE-LGPL-2.1.txt`](tools/bigram-trainer/LICENSE-LGPL-2.1.txt) |
| **上下文語言模型（`bigram.bin`、`chars.bin`、`sentence.bin`）** | `models-*` 發行版 | `CC-BY-SA-4.0` | 執行期獨立讀取、可替換（僅含統計與權重，不含原文） | [`MODELS-NOTICE.txt`](tools/bigram-trainer/MODELS-NOTICE.txt) |
| **日文語言模型（`japanese-sentence.bin`）** | 本專案訓練 | `CC-BY-SA-4.0` | 隨專案與發行版散布（`core/data/japanese-sentence.bin`），執行期獨立讀取、可替換（僅含權重，不含原文） | [`JAPANESE-SENTENCE-NOTICE.txt`](core/data/JAPANESE-SENTENCE-NOTICE.txt) |
| **本機語音辨識模型（`speech.gguf`、`speech-encoder.gguf`）** | `blackbear-*`、`speech-*` 發行版 | `Apache-2.0` | 執行期選用、由設定視窗按需下載 | 發行版隨附 `Apache-2.0` 條文（`blackbear-*` 另附上游 `NOTICE`） |

---

## 一、隨專案散布或於建置時靜態連結之軟體與資料元件

### 1.1 McBopomofo

- **上游來源**：<https://github.com/openvanilla/McBopomofo>
- **鎖定版本**：commit [`d2ab27f4cb637307ec19cb0ac0ec04c8869f5439`](MCBOPOMOFO_COMMIT)
- **著作權聲明**：`Copyright (c) 2011-2026 Mengjuei Hsieh et al.`
- **授權條款**：`MIT`
- **使用與建置變更說明**：
  - macOS、Windows、Linux 與 iOS 各平台建置腳本均依 [`MCBOPOMOFO_COMMIT`](MCBOPOMOFO_COMMIT) 取得 McBopomofo 之核心引擎（`gramambular2`、`Mandarin`、`McBopomofoLM`）並靜態連結進執行檔，詞庫 `data.txt` 與聯想詞表 `associated-phrases-v2.txt` 隨安裝包發布，並檢附 `McBopomofo-LICENSE.txt`。
  - [`tests/corpus/corpus.tsv`](tests/corpus/corpus.tsv) 之 `zhuyin` 欄位係以 McBopomofo 詞庫自動標註後，再行人工複核修正。
  - **建置期相容性修補**：Windows 建置腳本（[`platforms/windows/build.ps1`](platforms/windows/build.ps1)）會改寫 `AssociatedPhrasesV2.cpp` 與 `ParselessLM.cpp` 中 `string_view` 迭代器指標宣告（`const auto*` 改為 `auto`）以相容 MSVC；Linux 建置（[`platforms/linux/CMakeLists.txt`](platforms/linux/CMakeLists.txt)）會針對 `McBopomofoLMLib` 加上編譯參數 `-include iterator` 以相容 libc++。

```text
MIT License

Copyright (c) 2011-2026 Mengjuei Hsieh et al.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

### 1.2 llama.cpp 與 miniaudio（選用之本機語音推論後端）

- **llama.cpp**
  - **上游來源**：<https://github.com/ggml-org/llama.cpp>
  - **鎖定版本**：[`b12283`](LLAMA_RELEASE)
  - **授權條款**：`MIT`
  - **使用說明**：當建置目標啟用本機語音／進階模型支援（`PROJECTKEY_LLAMA`、Windows `build.ps1 -Llama` 或發行版建置）時，建置腳本會依 [`LLAMA_RELEASE`](LLAMA_RELEASE) 取得原始碼並靜態連結其 CPU 後端與多模態音訊模組 `mtmd`，用於執行語音辨識推論（`core/engine/speech/SpeechModel.h`）。
- **miniaudio**
  - **上游來源**：<https://github.com/mackron/miniaudio>（隨 llama.cpp 原始碼樹提供）
  - **著作權人**：David Reid
  - **授權條款**：`Unlicense OR MIT-0`（Public Domain 或 MIT No Attribution）
  - **使用說明**：隨上述 `llama.cpp` 一同建置並靜態連結，供語音輸入擷取麥克風音訊（`core/engine/speech/Microphone.h`）。

### 1.3 OpenCC 繁簡轉換表

- **檔案位置**：[`core/data/TSCharacters.txt`](core/data/TSCharacters.txt)
- **上游來源**：<https://github.com/BYVoid/OpenCC>（`ver. 1.4.2`）
- **授權條款**：`Apache-2.0`
- **隨附條文**：[`core/data/OPENCC-LICENSE.txt`](core/data/OPENCC-LICENSE.txt)（各平台安裝包均隨 `TSCharacters.txt` 一同安裝此條文）
- **使用說明**：開啟「簡體中文」輸出時，組字引擎依此對照表將送出文字逐字轉為簡體中文。

### 1.4 Unicode CLDR 與 Unicode Emoji 資料

- **檔案位置**：[`core/data/emoji.txt`](core/data/emoji.txt)（由 [`tools/emoji/build-emoji.py`](tools/emoji/build-emoji.py) 產生）
- **上游來源**：[Unicode CLDR](https://cldr.unicode.org) 繁體中文表情符號註解（`common/annotations/zh_Hant.xml`）與 Unicode `emoji-test.txt`
- **著作權聲明**：`Copyright © 2004-2024 Unicode, Inc.`
- **授權條款**：`Unicode-3.0`（Unicode License v3）
- **隨附條文**：[`core/data/EMOJI-NOTICE.txt`](core/data/EMOJI-NOTICE.txt)（各平台安裝包均隨 `emoji.txt` 一同安裝此聲明）

### 1.5 SCOWL 英文詞表

- **檔案位置**：[`core/data/english-words.txt`](core/data/english-words.txt)（由 [`tools/english-words/build-english-words.py`](tools/english-words/build-english-words.py) 展開 SCOWL en_US Hunspell 詞典之詞綴產生）
- **上游來源**：[SCOWL](http://wordlist.aspell.net/)（Spell Checker Oriented Word Lists）`hunspell-en_US-2020.12.07`，即 SCOWL size 60
- **著作權聲明**：`Copyright 2000-2018 by Kevin Atkinson`，及其收錄來源之著作權人
- **授權條款**：SCOWL 授權（寬鬆授權，須保留著作權與許可聲明；SPDX 授權清單無對應識別碼，套件中繼資料記為 `LicenseRef-SCOWL`）。收錄來源另含 public domain 詞表、WordNet 1.6 授權與 Ispell 之 BSD 式授權，條文均載於隨附檔案
- **隨附條文**：[`core/data/SCOWL-LICENSE.txt`](core/data/SCOWL-LICENSE.txt)（各平台安裝包均隨 `english-words.txt` 一同安裝此條文）
- **使用說明**：注音模式判斷所打字母是否為英文（行內英文與 Tab 英文提示）時查詢此詞表，各平台相同，不使用系統拼字檢查。

### 1.6 Wayland 協定 XML 定義（Linux）

[`platforms/linux/protocols/`](platforms/linux/protocols/) 目錄包含以下六份 Wayland 協定 XML 規格檔，於 Linux 建置期由 `wayland-scanner` 產生 C 介面程式碼並連結至 Fcitx5 附加元件。所有檔案均以 `MIT` 授權發布，完整著作權與授權聲明載於各 XML 檔案開頭之 `<copyright>` 區段：

| 協定檔案 | 上游來源／模組 | 著作權人 | SPDX 授權 |
|---|---|---|---|
| `alpha-modifier-v1.xml` | `wayland-protocols`（`staging/alpha-modifier`） | `Copyright © 2024 Xaver Hugl` | `MIT` |
| `ext-background-effect-v1.xml` | `wayland-protocols`（`staging/ext-background-effect`） | `Copyright (C) 2015 Martin Gräßlin, 2015 Marco Martin, 2020 Vlad Zahorodnii, 2024 Xaver Hugl` | `MIT` |
| `fractional-scale-v1.xml` | `wayland-protocols`（`staging/fractional-scale`） | `Copyright © 2022 Kenny Levinsen` | `MIT` |
| `input-method-unstable-v1.xml` | `wayland-protocols`（`unstable/input-method`） | `Copyright © 2012, 2013 Intel Corporation` | `MIT` |
| `input-method-unstable-v2.xml` | `wlroots`（`input-method-unstable-v2`） | `Copyright © 2008-2011 Kristian Høgsberg, 2010-2013 Intel Corporation, 2012-2013 Collabora, Ltd., 2015-2016 Jan Arne Petersen, 2017-2018 Red Hat, Inc., 2018 Purism SPC` | `MIT` |
| `viewporter.xml` | `wayland-protocols`（`stable/viewporter`） | `Copyright © 2013-2016 Collabora, Ltd.` | `MIT` |

### 1.7 Windows 設定視窗 NuGet 套件

[`platforms/windows/Settings/ProjectKeySettings.csproj`](platforms/windows/Settings/ProjectKeySettings.csproj) 於建置期透過 NuGet 取得以下套件：

| NuGet 套件 | 鎖定版本 | 授權條款 | 說明 |
|---|---|---|---|
| [`Microsoft.WindowsAppSDK`](https://github.com/microsoft/WindowsAppSDK) | `2.6.5` | `MIT` | WinUI 3 設定介面；執行環境 Windows App Runtime 由系統提供 |
| [`CommunityToolkit.WinUI.Controls.SettingsControls`](https://github.com/CommunityToolkit/Windows) | `8.2.251219` | `MIT` | 設定項目控制項，隨設定程式建置納入 |
| `Microsoft.Windows.SDK.BuildTools` | `10.0.28000.2957` | Microsoft Software License Terms | 僅限建置期工具，不隨程式散布 |

### 1.8 系統動態連結相依項目（不隨專案散布）

以下相依函式庫於執行期由目標作業系統或 Linux 發行版套件管理員動態載入，本專案原始碼與發行版安裝包均未隨附其二進位檔：

- **Linux（Fcitx5 附加元件與設定視窗）**：`Fcitx5`（`Core`、`Utils`、`Module::DBus`、`Module::Wayland`、`Module::Notifications`）、`XCB`／`xcb-xkb`、`Cairo`／`Pango`、`wayland-client`、`GLib/GIO`、`Qt 5`／`Qt 6`（`Widgets`、`DBus`、`Network`），以及選用之 `libadwaita-1`、`libsoup-3.0` 與 `json-glib-1.0`（GTK 設定視窗）。
- **macOS／iOS**：作業系統內建框架（`InputMethodKit`、`Cocoa`、`Accelerate`、`UIKit` 等）。

---

## 二、獨立授權之執行期資料檔與語言／語音模型

本節所列檔案均為**獨立之執行期資料或模型權重檔**，與 Project Key 主程式（`LicenseRef-MITNC-1.0`）分開授權。發行版建置時由 [`tools/bigram-trainer/fetch-models.sh`](tools/bigram-trainer/fetch-models.sh) 自 GitHub 發行版下載、以 [`tools/bigram-trainer/models.sha256`](tools/bigram-trainer/models.sha256) 核對雜湊值，並與 [`tools/bigram-trainer/MODELS-NOTICE.txt`](tools/bigram-trainer/MODELS-NOTICE.txt) 及 [`tools/bigram-trainer/LICENSE-LGPL-2.1.txt`](tools/bigram-trainer/LICENSE-LGPL-2.1.txt) 一同安裝於執行目錄。

> **可替換性與授權邊界說明**：使用者可隨時自由替換或刪除以下任何檔案，無須重新編譯或重新連結主程式（符合 `LGPL-2.1-or-later` 之可替換性要求，亦不將 `CC-BY-SA-4.0` 資料授權擴及至主程式程式碼）。未提供時，引擎自動回退至 McBopomofo 基礎詞庫與基礎排序；未提供 `sentence.bin` 時，引擎略過整句候選重排。

### 2.1 補充詞庫（`data.txt`）

- **授權條款**：`LGPL-2.1-or-later`（條文見 [`tools/bigram-trainer/LICENSE-LGPL-2.1.txt`](tools/bigram-trainer/LICENSE-LGPL-2.1.txt)；檔案本身即為可檢視修改之文字原始形式）
- **組成來源**：
  1. **McBopomofo 基礎詞庫**：`MIT`（見 1.1 節）。
  2. **新酷音詞庫（`libchewing-data`）**：`dict/chewing/tsi.csv`，鎖定 commit `c44e81aef24b06f1509f19e1be54c99812d0c43f`（<https://github.com/chewing/libchewing-data>），`Copyright (c) 2025 libchewing Core Team`，`LGPL-2.1-or-later`。
  3. **全國路名資料（115 年版）**：路名與鄉鎮市區名，資料提供者：內政部戶政司（<https://data.gov.tw/dataset/35321>），採「政府資料開放授權條款第 1 版」（<https://data.gov.tw/license>）。
  4. **訓練語料新詞挖掘**：透過 [`tools/bigram-trainer/mine.cpp`](tools/bigram-trainer/mine.cpp) 與 [`supplement.py`](tools/bigram-trainer/supplement.py) 自訓練文字萃取之高頻新詞。
  5. **教育部國語辭典**：《重編國語辭典修訂本》與《國語辭典簡編本》的詞目與注音（不含釋義），中華民國教育部，`CC-BY-ND-3.0-TW`（<https://creativecommons.org/licenses/by-nd/3.0/tw/>）。
  6. **中文維基百科**：條目名稱（<https://dumps.wikimedia.org/zhwiki/latest/zhwiki-latest-all-titles-in-ns0.gz>）與字詞轉換組（`Module:CGroup`、`Template:CGroup`）的臺灣用詞，維基百科貢獻者，`CC-BY-SA-4.0`。
  7. **Wikidata**：人物與虛構角色名稱（<https://www.wikidata.org>），`CC0-1.0`。
  8. **使用者回報缺少的詞**：[`tools/bigram-trainer/reported-terms.tsv`](tools/bigram-trainer/reported-terms.tsv)。

### 2.2 上下文語言模型（`bigram.bin`、`chars.bin`、`sentence.bin`）

- **授權條款**：`CC-BY-SA-4.0`（<https://creativecommons.org/licenses/by-sa/4.0/>）
- **檔案內容說明**：僅包含詞雙連／三連統計（`bigram.bin`）、字元三元組統計（`chars.bin`）以及約 2,970 萬參數之字元級 GPT-2 權重（`sentence.bin`；8 層、寬度 512、8 位元整數量化，以知識蒸餾自本專案另外兩個只以這些來源訓練之模型，以 Gemma 4 E4B 的評分微調，最後以政府新聞稿繼續訓練並與先前的權重加權平均），**不含任何原始訓練文本**。
- **訓練語料來源**（臺灣繁體中文多源混合語料，總計約 **1.64 億字**；標示「僅 `sentence.bin`」者只用於該檔，`sentence.bin` 起始模型的訓練語料連同其餘來源約 **7.8 億字**（含重複採樣））：

| 類別 | 資料集／來源名稱 | 上游來源連結 | 授權條款（SPDX） | 用途與處理說明 |
|---|---|---|---|---|
| **Hugging Face 資料集** | `agentlans/fineweb2-chinese`（`TAIWAN.jsonl.zst`） | <https://huggingface.co/datasets/agentlans/fineweb2-chinese> | `ODC-By-1.0`（涵蓋資料集本身；網頁內容著作權屬原作者） | 臺灣繁體中文網頁文字（衍生自 `HuggingFaceFW/fineweb-2`），為主體語料；已排除新聞與雜誌媒體網站及帶有新聞署名（如「記者…／」、「中央社」）的頁面，以及也出現在這類頁面上的文字行 |
| **Hugging Face 資料集** | `HuggingFaceFW/fineweb-2`（`cmn_Hani` 其中 12 個檔案） | <https://huggingface.co/datasets/HuggingFaceFW/fineweb-2> | `ODC-By-1.0`（涵蓋資料集本身；網頁內容著作權屬原作者），另受 [Common Crawl 使用條款](https://commoncrawl.org/terms-of-use)約束 | `.tw` 網域的臺灣網頁文字，去除簡體頁面與垃圾內容頁面，並與上一列同樣排除新聞頁面；`bigram.bin`、`chars.bin` 只用其中約 1,490 萬字 |
| **Hugging Face 資料集** | `twinkle-ai/tw-reasoning-instruct-50k` | <https://huggingface.co/datasets/twinkle-ai/tw-reasoning-instruct-50k> | `MIT` | 臺灣繁體中文問答與推論語料；依資料集說明，推理內容由語言模型生成 |
| **Hugging Face 資料集** | `erhwenkuo/wikinews-zhtw` | <https://huggingface.co/datasets/erhwenkuo/wikinews-zhtw> | `CC-BY-4.0`（2025-01-30 前發表的文章為 `CC-BY-2.5`） | 繁體中文維基新聞（維基新聞貢獻者） |
| **Hugging Face 資料集** | `OpenFormosa/common_voice_25_zh-TW` | <https://huggingface.co/datasets/OpenFormosa/common_voice_25_zh-TW> | `CC0-1.0` | Mozilla Common Voice 25 臺灣華語驗證語句轉錄文字 |
| **Hugging Face 資料集** | `wikimedia/wikipedia`（`20231101.zh` 第一分片） | <https://huggingface.co/datasets/wikimedia/wikipedia> | `CC-BY-SA-4.0` | 維基百科貢獻者；經移除行政區劃模板並以 OpenCC 轉為臺灣正體後限制比重納入 |
| **Hugging Face 模型（改寫）** | `MediaTek-Research/Breeze-7B-Instruct-v1_0` | <https://huggingface.co/MediaTek-Research/Breeze-7B-Instruct-v1_0> | `Apache-2.0` | 聯發創新基地模型；用於將立法院公報段落改寫為臺灣日常口語文本 |
| **政府開放資料** | 立法院公報（資料提供者：立法院） | <https://ppg.ly.gov.tw>（經 [g0v 立法院 API](https://v2.ly.govapi.tw) 取得） | 政府資料開放授權條款第 1 版（與 `CC-BY-4.0` 相容） | 國會議事與近期公報文本，原典及改寫口語文本均有納入 |
| **政府開放資料** | 政府機關的新聞稿與公告（20 個提供機關、48 個資料集，清單見 [`MODELS-NOTICE.txt`](tools/bigram-trainer/MODELS-NOTICE.txt)） | <https://data.gov.tw> | 政府資料開放授權條款第 1 版（與 `CC-BY-4.0` 相容） | 約 2,760 萬字，發布日期在 2026-11-07 之前；任一來源不超過這部分文字的 20% |
| **作者授權語料**（僅 `sentence.bin`） | 毛哥EM資訊密技、`elvismao.com`、中文維基百科 `Template:User_Edit_Mr.` | <https://emtech.cc/>、<https://elvismao.com/zh-Hant/>、<https://zh.wikipedia.org/zh-tw/Template:User_Edit_Mr.> | 作者本人授權用於模型訓練（維基百科條目另採 `CC-BY-SA-4.0`） | 由作者毛哥EM（Elvis Dragon Mao，<https://github.com/elvisdragonmao>）授權納入之現代科技與設計教學語料 |
| **Hugging Face 資料集**（僅 `sentence.bin`） | `wikimedia/wikipedia`（`20231101.zh` 第二、第三分片） | <https://huggingface.co/datasets/wikimedia/wikipedia> | `CC-BY-SA-4.0` | 維基百科貢獻者；以 OpenCC 轉為臺灣正體 |
| **政府開放資料**（僅 `sentence.bin`） | 《重編國語辭典修訂本》（`dict_revised_2015_20260929`）、《國語辭典簡編本》（`dict_concised_2014_20260929`），中華民國教育部 | <https://language.moe.gov.tw/001/Upload/Files/site_content/M0001/respub/dict_reviseddict_download.html>、<https://language.moe.gov.tw/001/Upload/Files/site_content/M0001/respub/dict_concised_download.html> | `CC-BY-ND-3.0-TW` | 釋義與例句（不含單獨成行的詞目） |
| **字幕語料**（僅 `sentence.bin`） | OPUS OpenSubtitles v2018 繁體中文（`zh_tw`） | <https://opus.nlpl.eu/legacy/OpenSubtitles-v2018.php>，字幕取自 <http://www.opensubtitles.org/> | OPUS 未標示授權；依其要求附上來源連結並引用 P. Lison and J. Tiedemann, 2016, *OpenSubtitles2016: Extracting Large Parallel Corpora from Movie and TV Subtitles*, LREC 2016 | 口語對白，僅保留以常用字為主的句子 |
| **例句語料**（僅 `sentence.bin`） | Tatoeba 繁體中文華語例句（`cmn_sentences` 匯出檔） | <https://tatoeba.org> | `CC-BY-2.0-FR` | Tatoeba 貢獻者；日常例句 |
| **聊天訊息**（僅 `sentence.bin`） | g0v Slack `#rand0m` 頻道 | <https://g0v-slack-archive.g0v.ronny.tw/index/channel/CGU1SLHNH> | `CC0-1.0`（頻道說明） | 標註不釋出的訊息不採用 |
| **程式產生**（僅 `sentence.bin`） | [`tools/lm-trainer/colloquial.py`](tools/lm-trainer/colloquial.py) 寫出的句子 | 本專案 | `LicenseRef-MITNC-1.0` | 的／得／地、在／再等功能詞的口語句型 |
| **Hugging Face 模型（評分）**（僅 `sentence.bin`） | `google/gemma-4-E4B`（Gemma 4 E4B，Google DeepMind） | <https://huggingface.co/google/gemma-4-E4B> | `Apache-2.0`（依模型說明，<https://ai.google.dev/gemma/docs/gemma_4_license>） | 只為候選句評分，作為最後微調目標的一部分；未使用其寫出的文字訓練，模型本身不隨附 |

### 2.3 選用本機語音辨識模型（`speech.gguf`、`speech-encoder.gguf`）

設定視窗提供兩種，各放在自己的資料夾，由「語音模型」設定選用其一。

**台灣黑熊 BlackBear-ASR（預設）**

- **上游來源**：[`OpenFormosa/blackbear-asr`](https://huggingface.co/OpenFormosa/blackbear-asr)（OpenFormosa；語言模型為 [`OpenFormosa/Barbet`](https://github.com/OpenFormosa/Barbet)，程式碼見 [`OpenFormosa/blackbear-asr`](https://github.com/OpenFormosa/blackbear-asr)）
- **轉換來源**：以 [`tools/speech-model/convert_blackbear.py`](tools/speech-model/convert_blackbear.py) 轉為 GGUF（語言模型 `Q8_0`、聲學編碼器 `F16`），由本專案的 [`core/engine/speech/BlackBear.cpp`](core/engine/speech/BlackBear.cpp) 以 ggml 推論
- **授權條款**：`Apache-2.0`
- **取得與使用方式**：設定視窗於使用者選擇下載時，自 `blackbear-YYYY-MM-DD` GitHub Release 取得模型與上游 `LICENSE`、`NOTICE`，供離線語音辨識使用（錄音不上傳至外部伺服器）。

**Qwen3-ASR 0.6B**

- **上游來源**：[`Qwen/Qwen3-ASR-0.6B`](https://huggingface.co/Qwen/Qwen3-ASR-0.6B)（阿里巴巴通義千問團隊）
- **轉換來源**：經 `llama.cpp` 轉換並量化為 8 位元（`Q8_0`）GGUF（參見 [`ggml-org/Qwen3-ASR-0.6B-GGUF`](https://huggingface.co/ggml-org/Qwen3-ASR-0.6B-GGUF)）
- **授權條款**：`Apache-2.0`
- **取得與使用方式**：設定視窗於使用者選擇下載時，自 `speech-YYYY-MM-DD` GitHub Release 取得模型與對應 `Apache-2.0` 條文，供離線語音辨識使用（錄音不上傳至外部伺服器）。

---

## 三、僅於本機訓練與評測時使用之元件（不隨專案散布）

[`tools/corpus-evaluator/setup.sh`](tools/corpus-evaluator/setup.sh)、[`tools/bigram-trainer/train.sh`](tools/bigram-trainer/train.sh) 與語料訓練管線會將相關工具與資料下載至本機工作目錄或 `.cache/`（已列入 `.gitignore`），僅用於本機詞庫重建、模型訓練與選字評測，不隨本專案儲存庫或發行版散布。

> **關於 `train.sh` 與正式發行模型之差異**：[`tools/bigram-trainer/train.sh`](tools/bigram-trainer/train.sh) 提供以中文維基百科分片、立法院公報、`libchewing-data` 與全國路名資料為主的輕量本機重建腳本；正式發行之 `models-*` 模型則另納入第 2.2 節所述之全部 Hugging Face 語料與作者授權語料進行混合訓練。

### 3.1 選字評測工具鏈（`tools/corpus-evaluator`）

| 元件 | 上游來源 | SPDX 授權 | 用途 |
|---|---|---|---|
| `librime` | <https://github.com/rime/librime> | `BSD-3-Clause` | 選字評測基準引擎 |
| `rime-prelude`、`rime-essay`、`rime-bopomofo`、`rime-terra-pinyin` | <https://github.com/rime> | `LGPL-3.0-or-later` | RIME 注音方案與詞庫 |
| `OpenCC` 資料 | <https://github.com/BYVoid/OpenCC> | `Apache-2.0` | RIME 臺灣正體轉換 |
| `libchewing` | <https://github.com/chewing/libchewing> | `LGPL-2.1-or-later` | 新酷音評測基準引擎 |
| `McBopomofo` | <https://github.com/openvanilla/McBopomofo> | `MIT` | McBopomofo 評測基準引擎 |

### 3.2 本機訓練與資料處理相依套件

| 元件 | 上游來源 | SPDX 授權 | 用途 |
|---|---|---|---|
| `Apache Arrow / pyarrow` | <https://arrow.apache.org> | `Apache-2.0` | 讀取 Parquet 格式語料（維基百科、維基新聞、問答語料） |
| `python-zstandard` | <https://github.com/indygreg/python-zstandard> | `BSD-3-Clause` | 解壓縮 `fineweb2-chinese`（`.jsonl.zst`） |
| `PyTorch` | <https://pytorch.org> | `BSD-3-Clause` | `tools/lm-trainer/train.py` GPU 訓練 |
| `Hugging Face Transformers` | <https://github.com/huggingface/transformers> | `Apache-2.0` | GPT-2 架構定義與詞元化（`BertTokenizerFast`、`GPT2LMHeadModel`） |
| `OpenCC` | <https://github.com/BYVoid/OpenCC> | `Apache-2.0` | 簡轉臺灣正體前處理（`train.sh`、`tw_conv_guard.py`） |

---

## 四、授權維護與商標聲明

- **新增或變更隨附元件**：日後若將第三節所列之任何元件改為隨專案原始碼或二進位發行版散布，必須將對應著作權與授權聲明移至第一節或第二節，並檢附完整授權條文；所有 `LGPL` 元件亦須保持執行期可替換或提供對應目的碼／重新連結手段。
- **商標聲明**：`macOS`、`iOS` 為 Apple Inc. 之註冊商標；`Windows` 為 Microsoft Corporation 之註冊商標；`Linux` 為 Linus Torvalds 之註冊商標。Project Key 與上述公司或商標權人無任何隸屬或贊助關係，文中提及僅用於說明相容平台。

## Mozc single kanji

[Single kanji data](https://github.com/google/mozc/blob/master/src/data/single_kanji/single_kanji.tsv), sorted and formatted as C++ strings.

```
Copyright 2010-2018, Google Inc.
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are
met:

  * Redistributions of source code must retain the above copyright
    notice, this list of conditions and the following disclaimer.
  * Redistributions in binary form must reproduce the above
    copyright notice, this list of conditions and the following disclaimer
    in the documentation and/or other materials provided with the
    distribution.
  * Neither the name of Google Inc. nor the names of its
    contributors may be used to endorse or promote products derived from
    this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

```

## Japanese conversion metadata

The connection matrix, part-of-speech labels and reading corrections derive from
[Mozc dictionary_oss](https://github.com/google/mozc/tree/ab464869f9730206a0d79a38490f25a7bc4d727f/src/data/dictionary_oss).
They use the Mozc license above and the dictionary notices in JAPANESE-NOTICE.txt distributed with the Japanese model.
Project Key quantizes costs, indexes reading/word pairs and reformats the correction table.

The postal index derives from [Japan Post's UTF-8 address data](https://www.post.japanpost.jp/service/search/zipcode/download/utf-zip.html).
Japan Post [permits redistribution](https://www.post.japanpost.jp/service/search/zipcode/download/utf-readme.html).
The index omits pronunciation, metadata, parenthetical restrictions and duplicate entries.

## JMnedict

Project Key uses [JMnedict](https://www.edrdg.org/enamdict/enamdict_doc.html) © Electronic Dictionary Research and Development Group.
The offline index is adapted from the 2026-12-17 release under [CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/).
It preserves reading restrictions and name types, normalizes kana, merges duplicates and omits translations and entry identifiers.
See [EDRDG's licence](https://www.edrdg.org/edrdg/licence.html) and [the bundled documentation](core/data/JMNEDICT-NOTICE.txt).

## Japanese sentence model

`core/data/japanese-sentence.bin` holds the weights of a 12.8-million-parameter character-level GPT-2
(6 layers, width 384, 8-bit integers) that Project Key trained with [tools/lm-trainer](tools/lm-trainer/JAPANESE.md).
It contains no training text. It is distributed under [CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/)
and was trained on:

- the first shard of the Japanese [wikimedia/wikipedia](https://huggingface.co/datasets/wikimedia/wikipedia) dataset
  (Wikipedia contributors, CC BY-SA 4.0);
- the public-domain works in modern kana of [Aozora Bunko](https://www.aozora.gr.jp/), as cleaned by
  [globis-university/aozorabunko-clean](https://huggingface.co/datasets/globis-university/aozorabunko-clean) (CC BY 4.0);
- the articles of [Japanese Wikinews](https://ja.wikinews.org/) (Wikinews contributors, CC BY 2.5);
- the Japanese sentences of [Tatoeba](https://tatoeba.org) (Tatoeba contributors, CC BY 2.0 FR).
