// What people call a setting besides its name, for the search (common/SettingsSearch.h): each region's own
// words, as its other input methods and systems have taught them, not translations of one another.
#pragma once

namespace ProjectKey::SettingsSearch {

struct Term {
  const char* title;  // what the setting's title has in it, in the interface messages' Traditional Chinese
  const char* names[4];  // Taiwan, mainland China, English, Japanese; separated by 、
};

inline constexpr Term kTerms[] = {
    // Keys
    {"Shift", {"上檔鍵", "上档键、换挡键", "", "シフト"}},
    {"Tab", {"定位鍵、跳格鍵", "制表键", "", "タブ"}},
    {"Caps Lock", {"大寫鎖定、大小寫", "大写锁定、大小写", "uppercase", "キャップスロック、大文字"}},
    {"空白鍵", {"空格鍵", "空格", "space bar", "スペースバー、変換キー"}},
    {"Enter", {"確認鍵、換行", "回车、换行", "return key", "エンター、リターン、改行"}},
    // Switching
    {"切換語言", {"中英切換、切換中英文、切換輸入法", "中英文切换、切换中英文、切换输入法", "toggle language、change input", "言語切替、入力切替、かな英数"}},
    {"切換英文", {"中英切換、切換中英文", "中英文切换、切换中英文", "toggle language", "言語切替、英数切替"}},
    {"繁簡", {"簡繁、簡轉繁、繁轉簡", "简繁、简转繁、繁转简", "traditional simplified、convert characters", "繁体字、簡体字"}},
    {"全形", {"全半形、半形", "全半角、半角", "full-width、half-width、double-byte", "全角英数、半角"}},
    {"切換提示", {"浮動提示、氣泡、中英提示", "悬浮提示、气泡、状态提示", "popup、bubble、badge、overlay", "ポップアップ、バッジ、インジケーター"}},
    {"輸入模式", {"浮動提示、中英提示", "悬浮提示、中英文状态", "indicator、popup", "ポップアップ、入力モード表示"}},
    {"各 App", {"個別、分開", "分别、独立", "per application、program、window", "アプリ別、ウィンドウごと"}},
    // Typing
    {"ㄅ半", {"傳統注音、舊注音、逐字", "传统注音、逐字", "classic、traditional zhuyin、character by character", "従来の注音、一文字ずつ"}},
    {"省略聲調", {"免聲調、不打聲調、無聲調", "免声调、不输声调、无声调", "toneless、without tones、skip tones", "声調なし"}},
    {"重選注音詞", {"再變換、改字、修正", "重新转换、改字、修改", "reconvert、correct、edit", "再変換、修正"}},
    {"音節上限", {"自動送出、長度", "自动上屏、长度", "auto commit、length、buffer", "自動確定、長さ"}},
    {"簡拼", {"首字母、聲母、縮寫", "首字母、声母、缩写", "abbreviation、first letter、shorthand", "頭文字、略語"}},
    {"近似音", {"容錯、捲舌音、口音、前後鼻音", "容错、平翘舌、卷舌、前后鼻音", "similar sounds、accent、tolerance、typo", "曖昧音、似た音"}},
    {"中英混打", {"混合輸入、混輸、英文單字", "混输、混合输入、英文单词", "bilingual、english words", "混合入力、英単語"}},
    {"加空格", {"盤古之白、間距、排版", "盘古之白、间距、排版", "spacing、pangu", "字間、間隔"}},
    {"標點", {"符號、逗號、句號", "符号、逗号、句号", "symbol、comma、period", "記号、読点、句点"}},
    {"反斜線", {"頓號", "顿号", "slash", "円記号、￥"}},
    {"表情符號", {"顏文字、Emoji", "颜文字、表情包、Emoji", "emoticon、smiley", "顔文字、Emoji"}},
    {"轉中文", {"打錯模式、忘記切換", "打错模式、忘记切换", "wrong language、wrong mode、fix", "打ち間違い、モード間違い"}},
    {"轉英文", {"打錯模式、忘記切換", "打错模式、忘记切换", "wrong language、wrong mode、fix", "打ち間違い、モード間違い"}},
    {"輔助使用", {"無障礙", "无障碍、辅助功能", "permission", "権限"}},
    {"日文輸入", {"平假名、片假名、羅馬拼音", "平假名、片假名、罗马音", "romaji、hiragana、katakana、kanji", "ローマ字入力、かな入力、ひらがな、カタカナ、漢字変換"}},
    {"日文隱私", {"無痕、不記錄", "无痕、隐身", "incognito、no history", "シークレット、プライバシー"}},
    {"主體紀元", {"年號、北韓", "年号、朝鲜", "north korea、era", "元号、北朝鮮"}},
    // Voice
    {"語音輸入", {"聽寫、口述、說話", "听写、语音识别、说话", "dictation、speech to text、talk", "音声認識、口述、ディクテーション"}},
    {"麥克風", {"收音、錄音裝置", "话筒、录音设备", "input device、audio", "録音、入力デバイス"}},
    // OCR
    {"螢幕取字", {"截圖取字、圖片轉文字、掃描文字、OCR、Shottr", "截图识字、图片转文字、扫描文字、OCR、Shottr", "ocr、screenshot text、text recognition、capture、shottr", "文字認識、スクショ文字、OCR、Shottr"}},
    {"QR Code", {"二維碼、條碼、掃碼", "二维码、条码、扫码", "barcode、qr、scan", "バーコード、QRコード"}},
    {"保留換行", {"移除換行、合併段落、斷行", "移除换行、合并段落、断行", "line breaks、newlines、single line", "改行、段落"}},
    // Candidates
    {"顯示候選字", {"聯想、即時候選", "联想、候选词", "suggestion、prediction、autocomplete", "予測変換、サジェスト"}},
    {"候選字排列", {"直排、橫排、垂直、水平", "竖排、横排、候选词", "vertical、horizontal、orientation", "縦書き、横書き、向き"}},
    {"欄數", {"候選字數、每頁", "候选词个数、候选数量、每页", "number of candidates、page size", "候補数、候補の数、表示件数"}},
    {"候選列寬度", {"長度", "候选框、长度", "bar、length", "候補ウィンドウ、長さ"}},
    {"選字鍵", {"候選鍵、數字鍵", "候选键、数字键", "candidate keys、number keys", "候補キー、数字キー"}},
    {"數字鍵盤", {"九宮格", "小键盘、九宫格", "numpad、number pad", "ナンバーパッド、10キー"}},
    {"輸入視窗", {"組字窗、浮動視窗", "输入框、悬浮窗", "preedit、floating、composition window", "変換ウィンドウ、未確定文字、フローティング"}},
    // Looks
    {"外觀", {"深色模式、夜間模式、佈景主題、皮膚、透明", "皮肤、主题、暗黑模式、夜间模式、毛玻璃、透明", "theme、skin、dark mode、night mode、transparency", "ダークモード、テーマ、スキン、透明"}},
    {"主題色", {"配色、強調色、候選字顏色", "配色、强调色、候选框颜色、皮肤", "accent、colour、candidate color", "アクセントカラー、配色、候補の色"}},
    {"提示色", {"顏色、配色", "颜色、配色", "colour", "カラー"}},
    {"大小", {"字體大小、字型、放大、縮放", "字号、字体大小、放大、缩放", "font size、text size、zoom、larger", "フォントサイズ、文字サイズ、文字の大きさ、拡大"}},
    {"介面語言", {"語系、顯示語言", "显示语言、语种", "locale、display language", "言語設定、日本語化"}},
    // Words
    {"選過的字", {"自動學習、詞頻、記憶", "自学习、动态调频、词频、记忆", "learning、frequency、adaptive", "自動学習、変換履歴、頻度"}},
    {"學習紀錄", {"歷史、清除、詞頻", "历史、清除、词频", "clear、forget、frequency", "変換履歴、消去"}},
    {"自訂詞", {"字典、辭典、造詞、加詞、詞彙、片語", "词典、字典、造词、用户词库、自定义短语", "user dictionary、personal dictionary、vocabulary、phrase、add word", "ユーザー辞書、単語登録、単語帳"}},
    {"排除詞", {"黑名單、封鎖、字典", "黑名单、屏蔽、词典", "blacklist、blocklist、ban、hide", "ブラックリスト、禁止語、非表示"}},
    {"資料夾", {"備份、位置、檔案", "备份、路径、位置、目录", "backup、location、path、directory", "バックアップ、保存先、ディレクトリ"}},
    // Statistics
    {"打字統計", {"字數、熱力圖、次數", "字数、热力图、次数", "word count、heatmap、usage", "文字数、ヒートマップ、打鍵数"}},
    {"單鍵敲擊", {"軸體壽命、鍵軸", "轴体寿命、键轴", "switch life、lifespan、wear", "スイッチ寿命、キースイッチ"}},
    // Updates and the app
    {"檢查更新", {"升級、新版本", "升级、新版本、检测更新", "upgrade、new version、auto update", "アップデート、アップグレード、最新版"}},
    {"選字模型", {"AI、語言模型", "AI、语言模型", "AI、language model", "AI、言語モデル"}},
    {"更新摘要", {"更新日誌、新功能、版本資訊", "更新日志、新功能", "changelog、release notes", "リリースノート、変更履歴、新機能"}},
    {"歡迎視窗", {"教學、導覽", "教程、引导、向导", "tutorial、onboarding、guide", "チュートリアル、ガイド"}},
    {"原廠設定", {"重設、還原、清除、初始化", "重置、还原、清空、出厂设置、初始化", "reset、factory、erase", "リセット、初期化、工場出荷"}},
    {"贊助", {"捐款、斗內、支持", "捐赠、打赏、支持", "donate、sponsor、tip", "寄付、スポンサー"}},
    {"隱私權", {"個資", "个人信息", "data、tracking", "個人情報"}},
};

}  // namespace ProjectKey::SettingsSearch
