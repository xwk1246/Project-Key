# 中英混打與模式切換

同一組按鍵可能是注音、拼音、英文或日文。Project Key 用兩種機制處理：在中文組字中自動辨識英文，以及用 `Tab` 或模式鍵明確切換。

## 三種模式

`InputMode` 有中、英、日三個值，由 `Environment` 的 `englishMode`、`japaneseMode` 與設定共同推算。繁體與簡體共用中文模式，不另外成為一種模式。

| 觸發 | 行為 |
|---|---|
| 單按 `Shift` | 在已啟用的模式間切換；第一下回到先前輸入過的模式，中間沒有其他按鍵時再按會輪到其餘模式 |
| `Caps Lock` | 英文與上次使用的中文或日文互換；中文與日文都啟用而未啟用 `Shift` 切換時，依中、英、日輪替 |
| `setOpen` | 供系統自己的中英開關使用 |
| `Shift`+空白鍵 | 切換全形與半形 |

`Shift` 只有在按下與放開之間沒有其他按鍵時才算單按，並可限定左側或右側。`Shift` 與 `Caps Lock` 切換都會先送出目前組字；切換模式也會結束進行中的送出後重選。

「各 App 獨立模式」開啟時，`showMode` 在焦點移到另一個 App 時保存並還原模式、全半形與繁簡；最先取得焦點的 App 沿用目前狀態，之後第一次出現的 App 從中文、半形開始。

來源：[core/engine/controller/ModeSwitch.cpp:48-85]() [core/engine/controller/ModeSwitch.cpp:152-161]() [core/engine/controller/ModeSwitch.cpp:182-310]() [core/engine/controller/Environment.h:192-239]()

## 注音中的英文

「中英混打」預設開啟，讓英文直接留在注音組字中，例如 `USB線` 或 `GitHub`，不必切換模式。它的做法是保留每個音節的原始按鍵，每次輸入後把游標前尚未選定的按鍵整段重新判讀，由 `ZhuyinComposer::reparseActiveRun` 執行。這部分的實作集中在 `MixedInput.cpp`；待判讀的按鍵與所有可能的解讀存放在 `KeyRun`，依序由 `addZhuyinEdges`、`addNumberEdges`、`addMixedWordEdges` 與 `addEnglishEdges` 等函式加入。

判讀範圍從游標往前，遇到已選定的字、標點或文字就停止。如果範圍內都是帶聲調且輸入正常的音節（不含數字），而目前的音節只按了一個鍵，就略過重新判讀。

```mermaid
flowchart TD
  A["新的按鍵"] --> B["收集可重新判讀的按鍵"]
  B --> C["建立注音、英文、混合詞與數字的邊"]
  C --> D["bestPath()<br/>兩狀態動態規劃"]
  D --> E{"最佳路徑含英文或數字"}
  E -->|"是"| F["insertPath()<br/>重建這段讀音格"]
  E -->|"否"| G["維持注音"]
  F --> H["offerRunnerUps()<br/>記錄落選的解讀為候選"]
  G --> H
  H --> I["walk() 選字"]
```

來源：[core/engine/engines/zhuyin/MixedInput.cpp:242-276]() [core/engine/engines/zhuyin/MixedInput.cpp:930-1044]() [core/engine/engines/zhuyin/MixedInput.cpp:1110-1224]() [core/engine/common/Settings.h:90]()

## 判讀規則

每一種解讀是按鍵序列上的一條邊，各有分數，動態規劃選出總分最高的路徑。狀態只區分「前一條是不是英文」，用來禁止兩段英文直接相連，否則任何長字都能切成幾個短字。

避免誤判的限制比分數更重要：

- 英文只能從判讀範圍的開頭、帶聲調的音節之後、數字或混合詞之後，或英文之間的空格之後開始。
- 按鍵本身能組成合法注音時維持注音。未開簡拼與省略聲調時有一個例外：後面接著打字，卻沒有聲調或空白。
- 連字號同時是ㄦ，所以兩側都必須是英文，或結果是已知的正式名稱。
- 第一個字也能讀成一聲音節的英文片語（例如 `up next` 也是「因 next」）預設以中文優先，可用「整段英文優先」設定反轉。

網域名稱也有獨立判斷（`Domains.h`），因為句點與連字號都是注音鍵。常見的頂級網域可以自動採用，其他頂級網域只列為候選。

判讀結果是英文或混合詞時，整段成為讀音格的一格並保留原始按鍵，因此繼續輸入或刪除時仍可改判。沒有勝出的英文解讀記為次佳候選，使用者可從候選清單選取。

來源：[core/engine/engines/zhuyin/Domains.h:11-57]() [core/engine/engines/zhuyin/MixedInput.cpp:694-728]() [core/engine/engines/zhuyin/MixedInput.cpp:754-805]() [core/engine/engines/zhuyin/MixedInput.cpp:848-891]() [core/engine/engines/zhuyin/MixedInput.cpp:930-960]() [core/engine/engines/zhuyin/MixedInput.cpp:1046-1108]() [core/engine/engines/zhuyin/MixedInput.cpp:1181-1192]()

## 數字

大千配置的數字列同時是注音鍵，`2026` 也能讀成「但ㄉ」。「中英混打」開啟時，連續兩個以上的數字視為數字，中間可以有小數點或句點，例如 `3.14` 與 `192.168.1.1`；後面接的音節照常判讀，例如 `2026年`。

哪些情況維持注音，由 `addNumberEdges` 決定：

- 數字連同聲調能拼出詞時，注音優先，例如 `284` 是「大」，數字排在候選的最後。
- 開啟簡拼或省略聲調時，只要數字能拆成音節就維持注音。
- 判讀範圍從組字開頭起全是數字時，不從中間切開，所以 `5678` 不會變成「值78」。
- 按鍵既是數字加一個詞，也是符號順序不同的一個音節時，另外列出前者。例如 `10u4` 是「變」，候選最後有「10億」；排除過「億」就不列出。

數字的每一位各佔讀音格的一格，可以個別刪除。四位以上的數字、游標停在中間的數字，或後面已有文字的數字，修改後剩下的位數會標記為保留，不再重新判讀成注音。

單獨一個數字鍵仍是未完成的音節，後面的按鍵才決定它的身分。`finishNumber` 在組字結束、`→` 或插入符號時處理：`20` 收尾為數字而不是「單」；數字後面接冒號這類符號時保留該數字，所以 `8:30` 不會變成「啊:30」；接句尾標點時則維持注音。

部分配置的數字鍵不全是注音鍵。倚天的 `5` 與 `6` 不是注音鍵，而句點鍵是ㄔ，因此由 `startsNumber` 讓這兩個數字直接開始組字，才能輸入 `5.3` 這類小數。許氏與倚天 26 鍵的句點鍵是「。」，夾在兩個數字之間時改為小數點；判斷依據是控制器記錄的前一個按鍵，或平台確認可讀取的游標前文字。

注音組字中，數字鍵盤的數字與運算符號直接放進組字，不會先送出前面的文字。

來源：[core/engine/engines/zhuyin/MixedInput.cpp:560-639]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:377-497]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:716-740]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:1015-1030]() [core/engine/controller/ComposingKeys.cpp:327-332]() [core/engine/controller/ComposingKeys.cpp:437-451]()

## 英文與混合詞資料

判斷「是不是英文」有兩個來源，各平台使用同一份資料，不依賴系統的拼字檢查。

| 類別 | 資料 | 用途 |
|---|---|---|
| `MixedWords` | `core/data/mixed-words/*.txt` | 混合詞（`CP值`、`T恤`）與正式大小寫（`ChatGPT`、`macOS`） |
| `EnglishWords` | `core/data/english-words.txt` | 一般英文單字表 |

`MixedWords` 的檔案以 Tab 分隔，`M` 開頭的列記錄英文、注音讀音與顯示文字，`C` 開頭的列記錄小寫與正式寫法；程式內另有一份預設值，沒有檔案時仍可使用。`ResolveEnglish` 把按鍵解析為英文：先查正式大小寫，再查單字表，最後對含空格的片語逐字查詢。

`InputMacro` 是另一種特殊詞條。詞庫中以 `MACRO@` 開頭的值在查詢時換成當下的日期、時間或年份，因此「今天」這類讀音可以列出日期。這類詞條只作為候選，解碼、整句重排與選字學習都略過它們：句子不會自動換成日期，選用日期也不影響之後的排序。唯一的例外是單音節讀音沒有其他詞可用時。

來源：[core/engine/model/MixedWords.cpp:100-174]() [core/engine/model/MixedWords.cpp:205-265]() [core/engine/model/EnglishWords.h:1-3]() [core/engine/model/InputMacro.h:1-18]() [core/engine/model/LatticeWalk.cpp:389-414]() [core/engine/model/SentenceRerank.cpp:560-566]() [core/engine/engines/zhuyin/ZhuyinComposer.cpp:1431-1443]()

## 拼音中的英文

拼音的按鍵本來就是字母，所以不重新判讀，而是由 `Controller` 的 `RomanRun` 記錄從頭輸入的整串字母，另外產生英文候選。引擎無法再切出音節時，整串改為原樣保存，不會丟失字母。

`updateRomanOffers` 依情況決定英文的地位：

- 混合詞、無法切成音節的已知英文，或含大寫字母時，英文是首選，空白鍵直接送出英文。
- 整串同時是完整的拼音音節時，中文是首選，英文列在候選中。
- 簡拼可能誤把英文當成縮寫詞時，英文只由 `Tab` 接受。

使用者在候選中選過的英文會以 `latin:` 加上字母為鍵學習，之後提升為首選；改選中文則會取消這項偏好。

來源：[core/engine/controller/Controller.h:530-543]() [core/engine/controller/Controller.cpp:822-903]() [core/engine/controller/ComposingKeys.cpp:66-82]() [core/engine/controller/ComposingKeys.cpp:292-300]() [core/engine/controller/CandidateGrid.cpp:870-884]()

## Tab 轉換

打錯模式時，`Tab` 可以轉換已輸入的內容。組字中的轉換由 `compositionOffer` 判斷，英文模式則由 `englishRunOffer` 判斷；兩者都先在畫面上提示結果，`Tab` 才會執行。

| 目前模式 | 條件 | 轉換結果 |
|---|---|---|
| 中文 | 按鍵拼成英文 | 送出英文，並依設定切到英文模式 |
| 中文 | 按鍵不是注音音節，而是日文詞的羅馬字 | 換成日文組字 |
| 日文（羅馬字） | 按鍵是英文且不是日文詞 | 送出英文 |
| 日文 | 整串按鍵都是注音音節且含聲調鍵 | 換成中文組字 |
| 英文 | 結尾是帶聲調的注音按鍵 | 取代已輸入的英文，換成中文組字 |
| 英文 | 最後一個字是日文詞的羅馬字且不是英文 | 取代該字，換成日文組字 |

英文模式的按鍵已經由應用程式輸入，所以必須先確認游標前文字與記錄相符，再以 `Composition::replaceBefore` 取代。英文中的一聲音節與普通單字太相似，因此要求按鍵含有聲調鍵才提示。

「轉換後切換語言」關閉時，由英文轉成的組字送出後會自動回到英文模式。需要預先告訴系統是否會處理 `Tab` 的平台，可呼叫 `willHandleTab`。

來源：[core/engine/controller/ModeSwitch.cpp:388-439]() [core/engine/controller/ModeSwitch.cpp:550-661]() [core/engine/controller/Controller.cpp:515-516]()

## 中英之間的空格

「中英間加空格」在送出時由 `CjkSpaced` 處理，在漢字與英數字相接處插入空格，並略過含有網址或電子郵件的文字。英文模式的第一個鍵若緊接在剛送出的中文後面，也會先補一個空格；之後若發現使用者輸入的是網址或電子郵件，且應用程式仍顯示相同內容，就把空格取回。中文模式下由應用程式自行輸入的數字或字母若緊接在剛送出的中文後面，控制器也會先補上空格。

來源：[core/engine/controller/Typing.h:60-85]() [core/engine/controller/Controller.cpp:304-312]() [core/engine/controller/ModeSwitch.cpp:336-386]() [core/engine/controller/ComposingKeys.cpp:401-404]()
