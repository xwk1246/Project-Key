# 輸入方式與組字規則

Project Key 支援注音、拼音、雙拼與日文，macOS、Windows、Linux 與 iOS 的組字規則相同。除另有說明，注音範例皆採大千排列，設定預設值以桌面版為準。

## 輸入方式與鍵盤排列

在設定的「中文」頁選擇「輸入方式」，再選擇鍵盤排列或方案。「繁體中文」與「簡體中文」可以分別指定。

| 輸入方式 | 排列或方案 |
|---|---|
| 注音 | 大千（預設）、倚天、許氏、倚天 26 鍵、IBM |
| 拼音（Beta） | 漢語拼音、注音二式、耶魯拼音、華羅拼音、通用拼音、威妥瑪拼音、國語羅馬字、拉丁化新文字、郵政式拼音、法式拼音、德式拼音 |
| 雙拼 | 微軟、搜狗、小鶴、自然碼、紫光、智能 ABC、拼音加加、國標 |

許氏與倚天 26 鍵的聲調鍵兼作注音鍵，在完整音節之後按下時為聲調。iOS 的注音只有大千排列。日文在「日文」頁另外開啟，見[日文輸入](#日文輸入-beta)。

按鍵依鍵帽上的字元輸入，因此非美式鍵盤也能使用：

- QWERTZ、AZERTY 等配置依鍵帽字元輸入，例如 AZERTY 以 `Shift` 加數字鍵輸入聲調。
- 歐語鍵盤以 `AltGr`（Windows、Linux）打出的可列印字元，或以 `Option`（macOS）打出的可列印 ASCII 字元（如 `\ [ ] { }`），視同一般字元輸入，不會當成快捷鍵放行。死鍵、macOS 的數字鍵盤，以及 `Option` 打出的非 ASCII 字元不在此限。
- 組字中打出的非 ASCII 字元（如德文的 `ü`）照原字留在組字區，可用 `Backspace` 刪除。
- 死鍵（如德文的 `^`）會先送出目前組字，再由系統與下一個鍵組合。

來源：[platforms/linux/Settings/Rows.h:1458-1477]() [platforms/ios/App/ProjectKeyApp.swift:50-54]() [core/engine/controller/Controller.cpp:696-719]() [core/engine/controller/Controller.cpp:755-760]() [core/engine/controller/ComposingKeys.cpp:415-426]()

## 注音組字規則

- **整句組字**　可以輸入整句後再選字。選字會參考前後文與游標前已有的文字，可能選錯的字詞在整句預覽中以底線標出。
- **同位置取代**　輸入同一位置的注音時取代原注音，例如 `ㄅ` 再按 `ㄆ` 為 `ㄆ`，`ㄋㄧ` 再按 `ㄨ` 為 `ㄋㄨ`。
- **一聲與聲調**　`Space` 輸入一聲。詞庫沒有該音節的二聲時，改以三聲查詢。
- **未加聲調的音節**　音節完整後，再按無法接續的注音就開始下一個音節，前一個音節不分聲調比對，例如 `ㄖㄣㄨㄟˊ` 為「認為」。
- **順序容錯**　未依聲母、介音、韻母順序輸入時，按下聲調後合併為一個音節，例如 `ㄧㄚㄐ` 加一聲為 `ㄐㄧㄚ`，`ㄛㄨㄗˋ` 為 `ㄗㄨㄛˋ`。開啟「簡拼」時不合併。

下列設定會改變組字方式，桌面版皆預設關閉：

| 設定 | 效果 |
|---|---|
| 省略聲調 | 再按同一位置的注音時，不取代原注音，而是開始下一個音節，例如 `ㄕㄉㄜ` 為「是的」。依輸入順序已能構成詞語時不合併，例如 `ㄨㄗˋ` 為「污漬」 |
| 簡拼 | 一個注音代表以其開頭的音節，例如 `ㄨㄇ` 為「我們」、`ㄎㄧ` 為「可以」。iOS 預設開啟 |
| 近似音 | 另列 `ㄓ/ㄗ`、`ㄔ/ㄘ`、`ㄕ/ㄙ`、`ㄣ/ㄥ`、`ㄢ/ㄤ` 互換後的字，排在原讀音的字之後 |
| ㄅ半模式 | 每次輸入一個音節，加上聲調後立即列出候選，選字後直接送出 |

開啟「簡拼」時「省略聲調」不生效。開啟「ㄅ半模式」時，「簡拼」「省略聲調」與「中英混打」都不生效。選字原理見[注音引擎](zhuyin.md)。

來源：[core/engine/engines/zhuyin/ZhuyinComposer.cpp:73-96]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:222-327]() [core/engine/engines/zhuyin/ZhuyinModel.h:50-53]() [core/engine/controller/Controller.cpp:126-137]() [core/engine/controller/ComposingKeys.cpp:286-290]() [core/engine/Tests/ComposerTest.cpp:335-415]()

## 數字與小數

開啟「中英混打」（預設開啟）時，注音模式可以直接輸入數字，不必切換語言：

| 按鍵 | 結果 |
|---|---|
| `2026`、`3.14`、`192.168.1.1` | 保留為數字 |
| `2026` 後接「年」的注音 | 2026年 |
| `125` 後接「萬」的注音 | 125萬 |
| `284` | 大（ㄉㄚˋ），`284` 列在候選字最後 |
| `10u4` | 變（ㄅㄧㄢˋ），「10億」列在候選字最後 |

- 連續兩位以上的數字視為數字。若按鍵剛好拼成帶聲調的注音，以中文優先，數字可從候選字選取。
- 數字在句尾時，按 `→` 結束數字並留在組字區，按 `Enter` 送出。`Backspace` 逐位刪除。
- 開啟「簡拼」或「省略聲調」後，能拼成音節的數字鍵優先視為注音。此時可用數字鍵盤輸入數字。
- 倚天的 `5`、`6` 不是注音鍵，直接開始一個數字。許氏與倚天 26 鍵在兩個數字之間按 `.` 為小數點。

來源：[core/engine/engines/zhuyin/MixedInput.cpp:560-639]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:413-497]() [core/engine/controller/ComposingKeys.cpp:236-244]() [core/engine/controller/ComposingKeys.cpp:437-441]() [core/engine/Tests/ControllerTest.cpp:7437-7495]()

## 數字鍵盤（Numpad）

數字鍵盤的按鍵一律輸入數字與符號，不會當作注音或聲調。

- **注音組字中**　`0`–`9` 與 `.`、`+`、`-`、`*`、`/` 加入組字區，前面的字仍可修改。其他按鍵（如 `=`）先送出組字再輸入。
- **拼音、雙拼、日文與 ㄅ半模式**　先送出組字，再輸入該字元。
- **未組字時**　直接輸入。
- **全形**　輸出全形數字與符號。

開啟「數字鍵盤選字」（預設關閉）後，輸入時的候選列顯示期間，數字鍵盤的 `1`–`9` 選取該列的字，選取後可以繼續打字。可用的數字依「每列欄數」而定。以 `↓` 開啟候選後，選字鍵若為數字，數字鍵盤同樣可以選字，不受這項設定影響。

來源：[core/engine/controller/ComposingKeys.cpp:427-454]() [core/engine/controller/CandidateGrid.cpp:351-355]() [core/engine/controller/CandidateGrid.cpp:431-440]() [core/engine/common/Settings.cpp:7-86]()

## 拼音與雙拼

- **聲調與音節**　聲調可以省略。拼出音節後按 `1` 為一聲，`2` 至 `5` 為二聲至輕聲。無法接續的字母開始下一個音節，例如 `nihao` 為「你好」。按 `'` 結束音節，例如 `xi'an`。
- **可拆分的拼寫**　未加聲調且可拆為兩個音節時，另列拆開後的詞，例如 `yue` 列出「餘額」，`xian` 列出「西安」。
- **組字區**　顯示拼寫的字母，音節以空格分隔，例如 `ni hao`。從候選字選取的詞顯示為字，整句顯示在候選視窗的預覽列。雙拼顯示所按的鍵，關閉「雙拼顯示按鍵」（預設開啟）後改為漢語拼音。
- **送出**　`Space` 送出整句，`Enter` 送出所打的字母。選過字後，`Enter` 送出組字區顯示的內容。
- **標點**　輸入標點時，連同整句一起送出。

「數字鍵選字」（預設關閉）讓數字列直接選取候選列的字，`Space` 則逐詞確認。開啟後無法用數字輸入聲調。「組字音節上限」可設為 2、4、8、16 或 32，超過時自動送出前面的詞。

各方案另有下列規則：

- 漢語拼音與威妥瑪拼音的 `ü` 以 `v` 或 `ü` 鍵輸入，例如 `lv` 為 `ㄌㄩ`。威妥瑪拼音以 `'` 表示送氣，例如 `ch'ing` 為 `ㄑㄧㄥ`。
- 德式拼音的 `ä`、`ö`、`ü` 以 `ae`、`oe`、`ue` 輸入。法式拼音的 `ö` 以 `oe` 或 `e` 輸入。
- 國語羅馬字以拼寫表示聲調，例如 `her` 為 `ㄏㄜˊ`，不使用聲調鍵。
- 郵政式拼音等方案中，拼寫相同的音節一併列出，例如 `chungking` 為「重慶」。
- 雙拼每個音節兩鍵，例如小鶴雙拼的 `nihc` 為「你好」。微軟雙拼的 `;` 為 `ing`，未輸入字母時仍為標點。
- 開啟「簡拼」後，單一聲母代表以其開頭的音節。

各方案的拼寫處理見[拼音與雙拼引擎](pinyin.md)。

來源：[core/engine/engines/pinyin/PinyinComposer.cpp:248-381]() [core/engine/controller/Display.cpp:166-286]() [core/engine/controller/ComposingKeys.cpp:84-90]() [core/engine/controller/ComposingKeys.cpp:177-197]() [core/engine/controller/ComposingKeys.cpp:333-344]() [core/engine/Tests/ComposerTest.cpp:1684-1858]()

## 日文輸入（Beta）

在「日文」頁將「日文輸入（Beta）」設為「羅馬字」「注音」或「JIS かな」。iOS 提供羅馬字與注音。

- **即時變換**　輸入時直接轉為漢字，例如 `みなみくりはしえき` 為「南栗橋駅」。按 `Space` 開啟候選並移至下一個。
- **日文傳統變換**　預設關閉。開啟後先顯示假名，按 `Space` 才變換。
- **調整文節**　候選開啟時按 `Tab`、`Shift+Tab` 切換文節，按 `Shift+←`、`Shift+→` 縮短或延長範圍。
- **補全**　輸入至少兩個假名後按 `Shift+Tab` 查看補全，例如 `きょう` 列出日期。
- **重新變換**　送出後按 `Shift+Backspace` 重新選字，需要 App 提供游標前的文字。
- **日文隱私模式**　預設關閉。開啟後停止學習、打字統計與重新變換。

`F6` 至 `F10` 等按鍵見[完整按鍵表](keybindings.md)，變換方式見[日文引擎](japanese.md)。

來源：[core/engine/controller/CandidateGrid.cpp:77-133]() [core/engine/engines/japanese/JapaneseComposer.cpp:582-681]() [core/engine/controller/ModeSwitch.cpp:663-714]() [core/engine/controller/ComposingKeys.cpp:118-127]()

## 標點

中文標點直接加入組字區。注音鍵盤上的 `,` `.` `/` `;` 是注音鍵，因此標點需要搭配「標點組合鍵」，macOS 預設為 `Shift`，Windows 與 Linux 預設為 `Ctrl`。

| 標點 | 設為 `Shift` | 設為 `Ctrl` |
|---|---|---|
| ， | `Shift+,` | `Ctrl+,` |
| 。 | `Shift+.` | `Ctrl+.` |
| ？ | `Shift+/` | `Ctrl+/` 或 `Ctrl+Shift+/` |
| ： | `Shift+;` | `Ctrl+Shift+;` |
| ； | `Shift+;` 後從候選字選取 | `Ctrl+;` |
| 、 | `\` | `\` 或 `Ctrl+'` |
| ！ | `Shift+1` | `Ctrl+Shift+1` |

- 注音模式設為 `Ctrl` 時，`Shift` 打出鍵面上的 `<`、`>`、`"`、`?`、`:`、`!`，寬度依「標點寬度」：全形時以 `＜＞＂？：！` 輸入；半形時照原字元輸入，並先送出組字。拼音與雙拼沒有這些鍵位衝突，仍依鍵帽直接輸入中文標點（並套用「標點寬度」）。
- `[`、`]` 輸入 `「`、`」`，`{`、`}` 輸入 `『`、`』`（候選含 `《`、`》`、`｛`、`｝`、`【`、`】` 等）。在德語、法語等鍵盤上，透過 `AltGr`（Windows、Linux）或 `Option`（macOS）打出的 `\ [ ] { }` 同樣對應至中文標點。
- 未組字且已有自訂詞時，`Ctrl+Shift+;` 會開啟[自訂詞查詢](#前文-日期與自訂詞查詢)，此時不輸入「：」。
- `\` 在所有中文排列都輸入「、」。開啟「\ 鍵輸入反斜線」（預設關閉）後改為輸入 `\`，並先送出組字。
- 部分標點有其他候選，例如大千的「，」另列「、」「《」「〈」，「。」另列「⋯⋯」「・」「》」「〉」。單獨輸入而沒有其他候選的標點直接送出。
- 「標點寬度」（預設「全形」）選「半形」後，有半形對應的標點以半形輸入。`、`、`「` 等標點維持全形。
- 「標點寬度」選「自訂」後，可在「自訂標點寬度」逐個指定 `，。；：？！（）` 與 `＠＃＄％＆＊＋＝｜～＿＜＞＂`。前一組預設全形，後一組預設半形；`（`、`）` 一起切換，`＜`、`＞` 亦同。
- 拼音與雙拼依鍵帽直接輸入中文標點，常用標點在非美式鍵盤上不需 `AltGr` 或死鍵即可輸入：`,` `.` `;` `:` `?` `!` 直接送出 `，。；：？！`（微軟雙拼輸入字母後，`;` 是 `ing`，不輸出「；」），`/` 輸出「、」（候選保留 `/`、`／`、`÷`，例如德語鍵盤為 `Shift+7`；數字鍵盤 `/` 維持 `/`），`<` `>` 輸出 `《` `》`（候選含 `〈` `〉`、`「` `」`、`『` `』`、`【` `】`），`"` 依前文自動配對 `「` 與 `」`（候選另含 `『` `』`、`“` `”`），`_` 輸出 `＿`（候選含 `——`、`……`）。句尾輸入多候選標點會先送出前面的拼音句並暫留組字區供 `↓` 選字，繼續輸入字母或空白鍵時自動送出首選；游標移至句中時則直接插在游標處。

來源：[core/engine/controller/ComposingKeys.cpp:302-347]() [core/engine/controller/Controller.cpp:765-768]() [core/engine/controller/Typing.h:51-58]() [core/engine/common/Settings.h:79-81]() [tools/bigram-trainer/standard-punctuation.txt:1-24]() [platforms/linux/Settings/Rows.h:1458-1621]()

## 中英混打與互轉

- **中英混打**（預設開啟）　在注音模式輸入 `USB`、`GitHub`、網址等英文時，不必切換語言。常見名稱自動套用正式大小寫。英文之後按 `Space` 輸入空格，要選字時按 `↓`。
- **整段英文優先**（預設關閉）　整段按鍵同時能解讀為英文與注音時，優先採用英文。
- **中文轉英文**　誤用中文模式輸入英文時，按 `Tab` 轉為英文，例如 `chatgpt` 轉為 `ChatGPT`。
- **英文轉中文**　誤用英文模式輸入帶聲調的注音（`ji3cl3`）或拼音（`ni3hao3`）時，畫面預覽轉換結果，按 `Tab` 轉回組字。
- **日文互轉**　開啟日文輸入後，中文、英文與日文之間也能以 `Tab` 轉換。
- **中英間加空格**（預設關閉）　送出時在漢字與英文字母、數字之間加入空格。含網址或電子郵件地址的文字不處理。

英文轉換需要 App 提供游標前的文字，部分終端機與舊式視窗無法使用。「轉換後切換語言」決定轉換後是否停留在新的語言。判斷方式見[中英混打](mixed-input.md)。

來源：[core/engine/controller/ModeSwitch.cpp:388-661]() [core/engine/controller/ComposingKeys.cpp:104-109]() [core/engine/controller/Typing.h:60-85]() [core/engine/common/Settings.cpp:7-86]()

## 前文、日期與自訂詞查詢

**接續前文選字**　組字時參考游標前的文字。App 無法提供時，改用剛才送出的文字。

**日期與時間**　輸入下列詞語時，候選字包含對應的日期或時間：

| 詞語 | 候選內容 |
|---|---|
| 今天、昨天、明天 | 西元、民國、農曆、日本年號日期與星期 |
| 今年、去年、明年 | 西元、民國、日本年號、干支與生肖 |
| 現在 | 目前時間 |

日期與時間須自行選取，不會自動取代輸入的詞語，選取後也不列入選字紀錄。

**自訂詞查詢**　已有自訂詞時，可在中文模式且未組字時按 `Ctrl+Shift+;`，輸入自訂詞的倉頡碼、速成碼或 `@key=` 縮寫。按 `Tab` 切換同碼詞，按 `Space` 或 `Enter` 送出，按 `Esc` 取消。縮寫的寫法見[設定、隱私與本機資料](settings-and-privacy.md)。

來源：[core/engine/controller/ComposingKeys.cpp:272-284]() [core/engine/model/InputMacro.cpp:127-190]() [core/engine/controller/Controller.cpp:612-647]() [core/engine/controller/Controller.cpp:721-736]() [core/engine/controller/PhraseLookup.h:12-62]()

## 送出後重選

開啟「送出後重選注音詞（Shift+Backspace）」（預設關閉）後，以 `Enter` 或 `Tab` 送出的注音整句可在 10 秒內重選：

1. 按 `Shift+Backspace`，面板從最後一個有其他候選的詞開始。
2. 按 `Ctrl+←`、`Ctrl+→` 切換詞語，macOS 為 `⌥←`、`⌥→`。
3. 用方向鍵挑選，按 `Enter` 或數字鍵確認。按 `Esc` 保留原文。

每次替換一個詞。這項功能適用於繁體注音整句輸入，不適用於簡體中文、拼音、日文與 ㄅ半模式。App 必須提供游標前的文字，且不能有選取範圍。Windows 支援標準文字欄位、Chromium 與 Office。

來源：[core/engine/controller/CommitReview.h:15-107]() [core/engine/controller/ReviewCandidates.h:28-61]() [core/engine/controller/Controller.cpp:221-280]() [platforms/windows/Sources/TextService/TextService.cpp:881-915]()

## 遊戲模式（Alpha）

目前僅 Windows 提供，預設關閉，需先在設定的「遊戲模式（Alpha）」頁開啟（Windows 10 在「一般設定」頁）。此功能仍在 Alpha 測試階段，部分遊戲可能無法正確判斷聊天狀態。在遊戲中，Project Key 不處理按鍵，與使用英文鍵盤相同，工作列圖示顯示 X，僅於聊天時恢復輸入。

- **辨識遊戲**　安裝在 Steam、Xbox 或 Epic Games 的遊戲，以及 Windows 記錄為遊戲的程式（例如 Minecraft），會自動使用遊戲模式。沒有辨識到的遊戲可在設定的「遊戲模式（Alpha）」頁加入，或在遊戲中開啟輸入法選單勾選「遊戲模式（Alpha）」；不是遊戲的程式也在這兩處關閉。
- **開始聊天**　單按右 `Shift`。若剛按過 `Enter`、`T`、`Y` 或 `/`，Project Key 會記住該鍵是這款遊戲的聊天鍵，之後按下就自動恢復輸入。每款遊戲可以記住多個聊天鍵，例如全體用 `T`、隊伍用 `Y`；已有其他聊天鍵時不會記住 `/`，因為它多半用來輸入指令。聊天鍵也可以在設定中直接選擇，包括 `/` 和其他字母、數字或符號鍵，例如 `U`。
- **自動找出聊天鍵**　遊玩時隱藏滑鼠游標的遊戲（例如 Minecraft），按下 `Enter`、`T` 或 `Y` 後若游標出現，從下一個字開始恢復輸入，並記住該鍵，不必先按右 `Shift`。只會自動找出第一個聊天鍵，其他的要按右 `Shift` 加入。游標一直顯示，或由遊戲自行繪製時，仍要按一次右 `Shift`。
- **結束聊天**　`Enter` 送出、`Esc` 取消，或再按一次右 `Shift`。組字中的 `Enter` 與 `Esc` 仍先用於組字。聊天時出現的游標再次隱藏後，下一個按鍵起也回到遊戲。由聊天鍵開始的聊天以右 `Shift` 結束時，會忘記該聊天鍵，也不再自動猜測該鍵；剛按下聊天鍵的 2 秒內，右 `Shift` 不會結束聊天。
- **輸入模式**　聊天時預設為中文或日文，左 `Shift` 仍可切換語言。聊天結束後恢復原本的模式。

有些遊戲在聊天以外的時間自行停用輸入法，Project Key 會改用遊戲的設定，不需要右 `Shift`。Minecraft 26.1 與 26.2 在文字欄位開啟輸入法、離開後關閉，Project Key 會跟著恢復與停用；但遊戲只還原上次的狀態，所以每次啟動遊戲後，第一次輸入前可能仍要按一次右 `Shift`。判斷方式見 [Windows 文字服務與伺服器](windows.md#遊戲模式)。

來源：[core/engine/controller/GameMode.h:1-50]() [core/engine/controller/GameMode.cpp:11-123]() [core/engine/controller/ModeSwitch.cpp:87-110]() [platforms/windows/Settings/MainWindow.Games.cs]()

## 符號、表情、全形與簡體中文

- **符號表**　按 `` ` `` 開啟，再按符號鍵或 `Shift` 加字母切換至該鍵的清單，例如 `Shift+A` 為 `Ａ`、`ａ`、`Ⓐ`。注音輸入到一半時，`` ` `` 輸入「‘」。
- **表情符號表**　預設關閉。開啟後按 `~` 依分類選取，第一項為 `～`，按 `Esc` 返回分類。未開啟時 `~` 輸入「～」。
- **詞語的表情符號**　選字時，詞語對應的表情符號列在候選字最後，不受表情符號表設定影響。
- **全形**　按 `Shift+Space` 切換全形與半形，也可由輸入法選單切換。全形時，未組字而輸入的字母、數字、符號與空白以全形輸出。
- **簡體中文**　在「中文」頁啟用後，送出的字轉為簡體。同時啟用繁體與簡體時，可由輸入法選單切換。開啟「快捷鍵切換繁簡」（預設關閉）後，也可按 `Ctrl+Shift+F`（macOS 為 `⌃⇧F`）。繁簡使用不同排列時，切換會先送出組字。

繁簡切換鍵與表情符號表鍵可在「快捷鍵」頁自訂。

來源：[core/engine/controller/ComposingKeys.cpp:302-305]() [core/engine/controller/CandidateGrid.cpp:314-327]() [core/engine/controller/CandidateGrid.cpp:356-360]() [core/engine/controller/ModeSwitch.cpp:263-287]() [core/engine/controller/Environment.h:167-190]() [platforms/linux/Settings/Rows.h:1458-1621]()
