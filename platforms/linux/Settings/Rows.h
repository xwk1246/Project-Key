// The settings window's groups and rows, shared by the Qt window (Qt.cpp, for
// KDE) and the GTK window (Gtk.cpp, for GNOME and other GTK desktops), and
// matching the macOS and Windows settings. Keys and values are the addon's
// config names (Config in Sources/ProjectKey.cpp), which both windows read and
// write through Fcitx5's controller on D-Bus.
#pragma once

#include "common/LearningFile.h"
#include "common/PhraseHeader.h"
#include <algorithm>
#include <cctype>
#include <ctime>
#include <iterator>
#include <memory>
#include <sys/file.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <list>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "model/Models.h"
#include "ocr/OcrModel.h"
#include "common/TypingStats.h"
#include "common/PanelMetrics.h"
#include "common/Settings.h"
#include "common/Update.h"

namespace ProjectKey { void EnableStorage(); }
namespace ProjectKey::SettingsRows {

using ProjectKey::kCustomSelectionKeys;  // the settings windows name and check 自訂選字鍵 as the engine does
using ProjectKey::SelectionKeysError;
using ProjectKey::kDefaultHalfWidthMarks;
using ProjectKey::kPunctuationMarks;
using ProjectKey::kWidthMarks;
using ProjectKey::WidthMarkCharacter;

constexpr char kFcitx[] = "org.fcitx.Fcitx5";
constexpr char kConfig[] = "fcitx://config/addon/projectkey";
constexpr char kReleases[] = "https://api.github.com/repos/KoukeNeko/Project-Key/releases/latest";
// shortcut: add-on releases (speech-, advanced-) are found only within the newest 100 releases, GitHub's
// page limit; page through the list once an add-on release falls further back.
constexpr char kAllReleases[] = "https://api.github.com/repos/KoukeNeko/Project-Key/releases?per_page=100";
constexpr char kSponsorUrl[] = "https://buymeacoffee.com/doeshing";
constexpr char kPrivacyUrl[] = "https://github.com/KoukeNeko/Project-Key/blob/main/PRIVACY.md";
constexpr char kNoticesUrl[] = "https://github.com/KoukeNeko/Project-Key/blob/main/THIRD_PARTY_NOTICES.md";
constexpr char kRepository[] = "https://github.com/KoukeNeko/Project-Key";
constexpr char kReleasesPage[] = "https://github.com/KoukeNeko/Project-Key/releases";

struct Contributor {
  std::string name, profile, avatar, role;
};

inline std::vector<Contributor> Contributors() {
  const std::filesystem::path dir = PROJECTKEY_DATA_DIR "/contributors";
  std::ifstream file(dir / "people.tsv");
  std::vector<Contributor> people;
  std::string line;
  while (std::getline(file, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    auto tab = line.find('\t');
    if (tab == std::string::npos) continue;
    auto tab2 = line.find('\t', tab + 1);
    std::string name = tab2 == std::string::npos ? line.substr(tab + 1) : line.substr(tab + 1, tab2 - tab - 1);
    std::string role = tab2 == std::string::npos ? "code" : line.substr(tab2 + 1);
    std::filesystem::path image = line.substr(0, tab);
    people.push_back({name, "https://github.com/" + image.stem().string(), (dir / image).string(), role});
  }
  return people;
}

constexpr char kEngineUrl[] = "https://github.com/openvanilla/McBopomofo";
// install.sh, which also updates whatever it or a package installed. It asks for the sudo
// password, so the settings window copies it for a terminal rather than running it.
constexpr char kInstallCommand[] =
    "curl -fsSL https://github.com/KoukeNeko/Project-Key/releases/latest/download/install.sh | sh";

// $XDG_DATA_HOME/projectkey, which the addon (Sources/ProjectKey.cpp) keeps personal.txt and phrases.txt in too; empty without a home.
inline std::filesystem::path UserData() {
  if (const char* data = std::getenv("XDG_DATA_HOME"); data && *data) return std::filesystem::path(data) / "projectkey";
  if (const char* home = std::getenv("HOME")) return std::filesystem::path(home) / ".local/share/projectkey";
  return {};
}

// Where the models the settings windows download go; the engine uses the newest of them
// and the installed ones (core/engine/model/Models.h).
inline std::filesystem::path DownloadedModels() {
  std::filesystem::path data = UserData();
  return data.empty() ? data : data / "models";
}

// A model downloaded apart from the 選字模型 and never bundled: a speech model
// (core/engine/speech/SpeechModel.h). It goes in a folder of its own, a release per folder as for the
// models, and the addon uses the newest (NewestDownload). Its row offers <prefix>YYYY-MM-DD
// releases published with all its files.
struct AddOn {
  const char* title;   // the row's
  const char* folder;  // under UserData()
  const char* prefix;
  std::vector<const char*> files;
  const char* removeTitle, *removeBody;  // 移除's question, as on macOS and Windows
  std::filesystem::path downloaded() const {
    std::filesystem::path data = UserData();
    return data.empty() ? data : data / folder;
  }
};
// The speech models dictation chooses between (Setting::kAutomaticSpeech), in kSpeechModel's order, in SpeechFolder's folders
// (core/engine/controller/Controller.h).
inline const AddOn kSpeechModels[] = {
    {"台灣黑熊 BlackBear-ASR", "blackbear", "blackbear-", {"speech.gguf", "speech-encoder.gguf"}, "移除台灣黑熊？", "將刪除此模型的所有版本與未完成的下載。重新下載後即可再次使用。"},
    {"Qwen3-ASR 0.6B", "speech", "speech-", {"speech.gguf", "speech-encoder.gguf"}, "移除 Qwen3-ASR？", "將刪除此模型的所有版本與未完成的下載。重新下載後即可再次使用。"},
};
inline const AddOn kOcrModel = {
    "本機 OCR 模型",
    ProjectKey::OcrModel::kFolder,
    ProjectKey::OcrModel::kReleasePrefix,
    {ProjectKey::OcrModel::kRequiredFiles.begin(), ProjectKey::OcrModel::kRequiredFiles.end()},
    "移除本機 OCR 模型？",
    "將刪除此模型的所有版本與未完成的下載。重新下載後即可再次使用。",
};

// A kSpeechModel row's, by its key: the folder.
inline const AddOn& SpeechAddOn(const std::string& folder) {
  if (folder == kOcrModel.folder) return kOcrModel;
  return folder == kSpeechModels[1].folder ? kSpeechModels[1] : kSpeechModels[0];
}

inline std::filesystem::path DownloadedSpeech(int model) { return kSpeechModels[model == 1 ? 1 : 0].downloaded(); }

inline const char* PhraseTitle(std::string_view name) {
  if (name == "phrases.txt") return "自訂詞";
  if (name == "exclude-phrases.txt") return "排除詞";
  if (name == "japanese-phrases.txt") return "日文自訂詞";
  if (name == "japanese-exclude-phrases.txt") return "日文排除詞";
  return nullptr;
}

inline const char* PhraseTemplate(const std::string& name) {
  const char* header;
  if (name == "phrases.txt") {
    header = "# 自訂詞彙\n# 每行寫一個詞，輸入法會自動推算讀音。若讀音不符，可在詞後加一個空格，再寫注音或拼音。\n# 以下三種寫法擇一。使用範例時，請移除行首的 # 和空格。\n# 小鍵\n# 小鍵 ㄒㄧㄠˇ-ㄐㄧㄢˋ\n# 小鍵 xiao3-jian4\n#\n# 用 - 連接音節，中間不留空格。\n# 注音一聲不標，其他聲調標在音節後，輕聲也放在最後（如 ㄉㄜ˙）。\n# 漢語拼音可跨方案共用，聲調用 1 到 5 表示，5 為輕聲，省略數字則不限聲調。\n# 讀音後可加 @zhuyin 或 @pinyin 限定輸入方式。\n# 加 @nospeech 停用語音提示，或加 @ja=と-う-きょ-う 指定日文讀音。\n# 加 @key=tokyo 可自訂縮寫。按 Ctrl+Shift+; 後可用縮寫、倉頡或速成查詞。\n# 以 # 開頭的行會略過。存檔後，下次打字時生效。\n";
  } else if (name == "japanese-phrases.txt") {
    header = "# 每行一個日文詞：詞、空白、平假名讀音\n# 讀音的假名以 - 連接，中間不留空白\n# 例：漢字 か-ん-じ\n# 存檔後，下一次打字就會用到；# 開頭的行不會讀入\n";
  } else if (name == "japanese-exclude-phrases.txt") {
    header = "# 每行一個不要出現的日文詞：詞、空白、讀音，格式同日文自訂詞\n# 選字時按 Delete 也會加到這裡\n# 存檔後，下一次打字就會用到；# 開頭的行不會讀入\n";
  } else {
    header = "# 排除詞\n# 每行寫一個不想在候選列表看到的詞，輸入法會自動推算讀音。\n# 若要指定讀音，請在詞後加一個空格，再寫注音或拼音。\n# 以下三種寫法擇一。使用範例時，請移除行首的 # 和空格。\n# 小鍵\n# 小鍵 ㄒㄧㄠˇ-ㄐㄧㄢˋ\n# 小鍵 xiao3-jian4\n#\n# 用 - 連接音節，中間不留空格。\n# 注音一聲不標，其他聲調標在音節後，輕聲也放在最後（如 ㄉㄜ˙）。\n# 漢語拼音可跨方案共用，聲調用 1 到 5 表示，5 為輕聲，省略數字則不限聲調。\n# 讀音後可加 @zhuyin 或 @pinyin 限定輸入方式。\n# 選字時按 Delete 也能將候選詞加入排除詞清單。\n# 以 # 開頭的行會略過。存檔後，下次打字時生效。\n";
  }
  return header;
}

// The user's own words, phrases.txt (core/engine Lexicon::loadUserPhrases), or the words never
// offered, exclude-phrases.txt, which the addon reads again on the next composition after a
// save; made first when missing. Empty when it cannot be made.
inline std::filesystem::path MadeUserFile(const std::string& name) {
  std::filesystem::path data = UserData();
  if (data.empty()) return {};
  std::filesystem::path file = data / name;
  std::error_code error;
  const char* header = PhraseTemplate(name);
  if (std::filesystem::exists(file, error)) {
    MigratePhraseHeader(file, header);
    return file;
  }
  if (error) return {};
  std::filesystem::create_directories(data, error);
  std::ofstream out(file);
  out << header;
  return out.good() ? file : std::filesystem::path();
}

// The folder of the user's files, made first when missing; empty when it cannot be made.
inline std::filesystem::path MadeUserFolder() {
  std::filesystem::path data = UserData();
  std::error_code error;
  if (!data.empty()) std::filesystem::create_directories(data, error);
  return error ? std::filesystem::path() : data;
}

inline std::filesystem::path ModelsInUse() {
  return ProjectKey::ModelsDirectory(PROJECTKEY_DATA_DIR, DownloadedModels());
}

// The 選字模型 row while nothing newer is offered.
inline std::string InstalledModelsText() {
  std::filesystem::path dir = ModelsInUse();
  if (!std::filesystem::exists(dir / "bigram.bin") || !std::filesystem::exists(dir / "chars.bin")) return "未安裝";
  std::string version = ProjectKey::ModelsVersion(dir);
  return version.empty() ? "已安裝" : version;
}

struct ModelsFile {
  std::string name, digest, url;  // digest: sha256:<hex>, as GitHub gives it
  long long size = 0;
};

struct ModelsRelease {
  std::string tag;
  bool draft = false;
  std::vector<ModelsFile> files;
};

struct NewerModels {
  std::string date;  // empty when nothing newer is published
  std::vector<ModelsFile> files;
  long long bytes() const {
    long long total = 0;
    for (const ModelsFile& file : files) total += file.size;
    return total;
  }
};

// The release metadata is fetched, so what it names must stay inside the download folder and come over TLS.
inline bool SafeFile(const ModelsFile& file) {
  return !file.name.empty() && file.name.find_first_of("/\\") == std::string::npos && file.name.find("..") == std::string::npos &&
         file.url.rfind("https://", 0) == 0;
}

// The newest <prefix>YYYY-MM-DD release with all the files named, when newer than inUse.
inline NewerModels FindNewer(const std::vector<ModelsRelease>& releases, const std::string& prefix,
                             const std::vector<std::string>& required, const std::string& inUse) {
  NewerModels newest;
  std::string newestTag;
  for (const ModelsRelease& release : releases) {
    auto has = [&](const std::string& name) {
      return std::any_of(release.files.begin(), release.files.end(), [&](const ModelsFile& file) { return file.name == name && SafeFile(file); });
    };
    if (release.tag.rfind(prefix, 0) != 0 || release.draft || release.tag <= newestTag) continue;
    if (!ProjectKey::IsModelsReleaseDate(release.tag.substr(prefix.size())) || !std::all_of(required.begin(), required.end(), has)) continue;
    newestTag = release.tag;
    newest.files.clear();
    for (const ModelsFile& file : release.files) {
      if (SafeFile(file)) newest.files.push_back(file);
    }
  }
  newest.date = newestTag.empty() ? "" : newestTag.substr(prefix.size());
  if (newest.date <= inUse) return {};
  return newest;
}

// The newest modelsv2-YYYY-MM-DD release fetch-models.sh published with all three files, when newer
// than the models in use.
inline NewerModels FindNewerModels(const std::vector<ModelsRelease>& releases) {
  return FindNewer(releases, ProjectKey::kModelsReleasePrefix, {"data.txt", "bigram.bin", "chars.bin"},
                   ProjectKey::ModelsVersion(ModelsInUse()));
}

// The add-on's version, empty when none is downloaded.
inline std::string AddOnVersion(const AddOn& addOn) {
  std::filesystem::path dir = ProjectKey::NewestDownload(addOn.downloaded());
  return dir.empty() ? "" : ProjectKey::ModelsVersion(dir);
}

inline bool HasPartialDownload(const AddOn& addOn) {
  std::error_code error;
  for (const auto& entry : std::filesystem::directory_iterator(addOn.downloaded(), error)) {
    const auto& path = entry.path();
    if (path.extension() == ".partial" && ProjectKey::IsModelsReleaseDate(path.stem().string()) && entry.is_directory(error)) return true;
  }
  return false;
}

// Whether dictation has a model to choose per mode: both downloaded (ResolveSpeechModel, Environment.h).
inline bool BothSpeechModels() { return !AddOnVersion(kSpeechModels[0]).empty() && !AddOnVersion(kSpeechModels[1]).empty(); }

inline bool CanRemoveAddOn(const AddOn& addOn) {
  return !AddOnVersion(addOn).empty() || HasPartialDownload(addOn);
}

inline std::string InstalledAddOnText(const AddOn& addOn) {
  std::string version = AddOnVersion(addOn);
  if (!version.empty()) return "已下載 " + version;
  return HasPartialDownload(addOn) ? "下載未完成" : "未下載";
}

// Checking again only refreshes the offer. Starting a fresh download replaces partial files.
inline std::string AddOnRetry(const AddOn& addOn) {
  return InstalledAddOnText(addOn) + "\n檢查失敗，<a href=\"#\">重試</a>";
}

inline std::string DownloadAction(const AddOn* addOn) {
  return addOn && HasPartialDownload(*addOn) ? "重新下載" : "下載";
}

inline NewerModels FindNewerAddOn(const std::vector<ModelsRelease>& releases, const AddOn& addOn) {
  return FindNewer(releases, addOn.prefix, std::vector<std::string>(addOn.files.begin(), addOn.files.end()), AddOnVersion(addOn));
}

// The lock lives beside the folder so removing an add-on cannot remove its lock.
// Closing the file releases it, including when a settings window exits mid-download.
using ModelsLock = std::unique_ptr<FILE, int (*)(FILE*)>;

inline ModelsLock LockModels(const std::filesystem::path& folder) {
  ModelsLock lock(nullptr, std::fclose);
  if (folder.empty()) return lock;
  std::error_code error;
  std::filesystem::create_directories(folder.parent_path(), error);
  if (error) return lock;
  lock.reset(std::fopen((folder.string() + ".lock").c_str(), "ae"));
  if (lock && flock(fileno(lock.get()), LOCK_EX | LOCK_NB) != 0) lock.reset();
  return lock;
}

inline bool RemoveAddOn(const AddOn& addOn) {
  auto lock = LockModels(addOn.downloaded());
  if (!lock) return false;
  std::error_code error;
  std::filesystem::remove_all(addOn.downloaded(), error);
  return !error;
}

struct ModelsStage {
  std::filesystem::path path;
  ModelsLock lock{nullptr, std::fclose};

  void abandon() const {
    std::error_code error;
    if (lock) std::filesystem::remove_all(path, error);
  }

  bool finish() const {
    if (!lock) return false;
    auto done = path;
    done.replace_extension();
    std::ofstream marker(path / "models-version.txt");
    marker << done.filename().string() << '\n';
    marker.close();
    if (!marker) return false;
    std::error_code error;
    std::filesystem::rename(path, done, error);
    if (!error) return true;
    // Repair an incomplete same-date install without first deleting the old copy.
    if (error != std::errc::directory_not_empty && error != std::errc::file_exists) return false;
    if (renameat2(AT_FDCWD, path.c_str(), AT_FDCWD, done.c_str(), RENAME_EXCHANGE)) return false;
    abandon();
    return true;
  }
};

inline ModelsStage StartModels(const std::string& date, const std::filesystem::path& folder) {
  auto lock = LockModels(folder);
  if (!lock || !ProjectKey::IsModelsReleaseDate(date)) return {};
  std::error_code error;
  std::filesystem::create_directories(folder, error);
  if (error) return {};
  std::filesystem::directory_iterator entry(folder, error), end;
  for (; !error && entry != end; entry.increment(error)) {
    const auto& path = entry->path();
    if (path.extension() == ".partial" && ProjectKey::IsModelsReleaseDate(path.stem().string())) {
      std::filesystem::remove_all(path, error);
      if (error) return {};
    }
  }
  auto partial = folder / (date + ".partial");
  if (error || !std::filesystem::create_directory(partial, error)) return {};
  return {partial, std::move(lock)};
}

// Homebrew's prefix when this program runs from its fcitx5-projectkey keg, which updates with
// `brew upgrade`; empty when Project Key was installed otherwise, which offers kInstallCommand.
inline std::filesystem::path HomebrewPrefix() {
  std::error_code error;
  std::string self = std::filesystem::read_symlink("/proc/self/exe", error).string();
  size_t cellar = self.find("/Cellar/fcitx5-projectkey/");
  if (error || cellar == std::string::npos) return {};
  std::filesystem::path prefix = self.substr(0, cellar);
  return std::filesystem::exists(prefix / "bin/brew", error) ? prefix : std::filesystem::path();
}

inline std::string ShellQuoted(const std::string& text) {
  std::string quoted = "'";
  for (char c : text) quoted += c == '\'' ? std::string("'\\''") : std::string(1, c);
  return quoted + "'";
}

inline std::filesystem::path UpdateLogPath() {
  const char* cache = std::getenv("XDG_CACHE_HOME");
  const char* home = std::getenv("HOME");
  std::filesystem::path dir = cache && *cache ? std::filesystem::path(cache) : std::filesystem::path(home ? home : "/tmp") / ".cache";
  return dir / "projectkey-update.log";
}

// Strips ANSI escape sequences and surrounding whitespace from a subprocess log line.
inline std::string StripAnsiAndTrim(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (size_t i = 0; i < input.size();) {
    if (input[i] == '\x1b' && i + 1 < input.size() && input[i + 1] == '[') {
      i += 2;
      while (i < input.size() && !(input[i] >= '@' && input[i] <= '~')) ++i;
      if (i < input.size()) ++i;
      continue;
    }
    out.push_back(input[i++]);
  }
  while (!out.empty() && (out.front() == ' ' || out.front() == '\t' || out.front() == '\r' || out.front() == '\n')) out.erase(out.begin());
  while (!out.empty() && (out.back() == ' ' || out.back() == '\t' || out.back() == '\r' || out.back() == '\n')) out.pop_back();
  return out;
}

// The update as a shell command: Homebrew builds the newest release from source (a few minutes)
// and projectkey-link links its files where Fcitx5 and GNOME read them. Output is piped to the UI
// and mirrored to UpdateLogPath().
inline std::string UpdateCommand(const std::filesystem::path& prefix) {
  return ShellQuoted((prefix / "bin/brew").string()) + " upgrade fcitx5-projectkey && " +
         ShellQuoted((prefix / "bin/projectkey-link").string());
}

// The bundled Traditional Chinese changelog JSON (core/data/changelog.json), installed beside data.txt.
inline std::filesystem::path BundledChangelogPath() {
  std::error_code error;
  std::filesystem::path installed = std::filesystem::path(PROJECTKEY_DATA_DIR) / "changelog.json";
  if (std::filesystem::exists(installed, error)) return installed;
  return {};
}

struct ChangelogSection {
  std::string title;
  std::vector<std::string> items;
};

struct ChangelogRelease {
  std::string version, date, summary, url;
  std::vector<ChangelogSection> sections;
};

inline std::string TrimSpaces(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.remove_suffix(1);
  return std::string(s);
}

// Strips basic Markdown inline formatting ([label](url), **bold**, `code`, commit links) for native labels.
inline std::string CleanMarkdownInline(const std::string& input) {
  std::string out;
  out.reserve(input.size());
  for (size_t i = 0; i < input.size();) {
    if (input[i] == '[') {
      size_t close = input.find("](", i + 1);
      if (close != std::string::npos) {
        size_t end = input.find(')', close + 2);
        if (end != std::string::npos) {
          std::string label = input.substr(i + 1, close - i - 1);
          // Drop bare commit links like [`abc1234`](...)
          bool isCommit = label.size() >= 9 && label.front() == '`' && label.back() == '`';
          if (isCommit) {
            for (size_t k = 1; k + 1 < label.size(); ++k) {
              char c = label[k];
              if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) { isCommit = false; break; }
            }
          }
          if (!isCommit) out += label;
          i = end + 1;
          continue;
        }
      }
    }
    if (i + 1 < input.size() && input[i] == '*' && input[i + 1] == '*') {
      i += 2;
      continue;
    }
    if (input[i] == '`') {
      ++i;
      continue;
    }
    out.push_back(input[i++]);
  }
  // Collapse trailing " · " artifacts left after stripping commit links
  std::string res = TrimSpaces(out);
  while (res.size() >= 2 && res.substr(res.size() - 2) == "\xc2\xb7") {
    res = TrimSpaces(res.substr(0, res.size() - 2));
  }
  return res;
}

// Extracts the `## 繁體中文` section from a GitHub Release Markdown body into structured sections + summary.
inline bool ParseZhHantReleaseBody(const std::string& body, std::string& summary, std::vector<ChangelogSection>& sections) {
  sections.clear();
  summary.clear();
  std::vector<std::string> lines;
  for (size_t pos = 0; pos <= body.size();) {
    size_t nl = body.find('\n', pos);
    if (nl == std::string::npos) { lines.push_back(body.substr(pos)); break; }
    lines.push_back(body.substr(pos, nl - pos));
    pos = nl + 1;
  }
  size_t start = lines.size();
  for (size_t i = 0; i < lines.size(); ++i) {
    std::string t = TrimSpaces(lines[i]);
    if (t == "## 繁體中文") { start = i + 1; break; }
  }
  if (start >= lines.size()) return false;

  std::string intro;
  std::string subHeading;
  auto ensureSection = [&](const std::string& title) -> ChangelogSection& {
    if (!sections.empty() && sections.back().title == title) return sections.back();
    sections.push_back({title, {}});
    return sections.back();
  };

  for (size_t i = start; i < lines.size(); ++i) {
    std::string s = TrimSpaces(lines[i]);
    if (s.empty()) continue;
    if (s == "---" || s.rfind("## English", 0) == 0 || s.rfind("## 貢獻者", 0) == 0 ||
        s.rfind("## ❤️", 0) == 0 || s.rfind("## Files", 0) == 0) {
      break;
    }
    if (s.front() == '|' || s.front() == '>' || s.rfind("**完整變更紀錄**", 0) == 0 || s.rfind("完整變更紀錄", 0) == 0) continue;

    if (s.rfind("####", 0) == 0) {
      size_t p = s.find_first_not_of('#');
      subHeading = CleanMarkdownInline(p == std::string::npos ? "" : s.substr(p));
      continue;
    }
    if (s.rfind("##", 0) == 0) {
      size_t p = s.find_first_not_of('#');
      std::string title = CleanMarkdownInline(p == std::string::npos ? "" : s.substr(p));
      if (!title.empty()) ensureSection(title);
      subHeading.clear();
      continue;
    }
    if ((s.rfind("- ", 0) == 0 || s.rfind("* ", 0) == 0)) {
      std::string text = CleanMarkdownInline(s.substr(2));
      if (text.empty()) continue;
      auto& sec = sections.empty() ? ensureSection("更新內容") : sections.back();
      if (!subHeading.empty() && text.rfind(subHeading, 0) != 0) text = subHeading + "：" + text;
      sec.items.push_back(std::move(text));
      continue;
    }
    std::string text = CleanMarkdownInline(s);
    if (text.empty()) continue;
    if (sections.empty()) {
      if (intro.empty()) intro = text;
    } else {
      if (!subHeading.empty()) {
        text = subHeading + " — " + text;
        subHeading.clear();
      }
      sections.back().items.push_back(std::move(text));
    }
  }
  sections.erase(std::remove_if(sections.begin(), sections.end(), [](const ChangelogSection& s) { return s.items.empty(); }), sections.end());
  if (sections.empty() && !intro.empty()) sections.push_back({"更新內容", {intro}});
  if (sections.empty()) return false;
  summary = !intro.empty() ? intro : sections.front().items.front();
  return true;
}

// The releases the update page offers and lists: the newest release's version, page and install.sh,
// and the notes of each.
struct ReleaseManifest {
  std::string latest, htmlUrl, installShUrl, installShDigest;
  std::vector<ChangelogRelease> releases;
};

// A release of GitHub's list, newest first, as each window's JSON library reads it.
struct GitHubRelease {
  std::string tag, htmlUrl, publishedAt, body, installShUrl, installShDigest;
  bool draft = false, prerelease = false;
};

// Adds a published vX.Y.Z release, the first of which is the latest, and lists those with notes.
inline void AddRelease(ReleaseManifest& manifest, const GitHubRelease& release) {
  if (release.draft || release.prerelease || release.tag.size() < 2 || release.tag[0] != 'v') return;
  std::string version = release.tag.substr(1);
  if (VersionNumbers(version).empty()) return;
  if (manifest.latest.empty()) {
    manifest.latest = version;
    manifest.htmlUrl = release.htmlUrl;
    manifest.installShUrl = release.installShUrl;
    manifest.installShDigest = release.installShDigest;
  }
  ChangelogRelease item;
  item.version = version;
  if (release.publishedAt.size() >= 10) item.date = release.publishedAt.substr(0, 10);
  item.url = release.htmlUrl;
  if (ParseZhHantReleaseBody(release.body, item.summary, item.sections)) manifest.releases.push_back(std::move(item));
}

// Whether `latest` is newer than this build, compared as the input method's own check does (Update.h).
inline bool IsNewerThanInstalled(const std::string& latest) {
  std::vector<unsigned long> newer = VersionNumbers(latest);
  return !newer.empty() && newer > VersionNumbers(PROJECTKEY_VERSION);
}

// Only accept HTTPS release/script URLs belonging to Project Key on GitHub.
inline bool SafeUpdateUrl(const std::string& url) {
  return url.rfind("https://github.com/KoukeNeko/Project-Key/", 0) == 0 ||
         url.rfind("https://objects.githubusercontent.com/", 0) == 0 ||
         url.rfind("https://release-assets.githubusercontent.com/", 0) == 0;
}

inline bool ValidSha256Hex(const std::string& hex) {
  if (hex.size() != 64) return false;
  for (unsigned char c : hex) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
  }
  return true;
}

// Non-Homebrew Linux update: downloads install.sh from a verified Project Key URL, requires a valid
// SHA-256 digest, verifies it, and runs it (install.sh invokes pkexec when run without a terminal).
// Returns empty string when the URL or SHA-256 digest is missing or invalid.
inline std::string ScriptUpdateCommand(const std::string& url, const std::string& sha256) {
  std::string target = url.empty() ? "https://github.com/KoukeNeko/Project-Key/releases/latest/download/install.sh" : url;
  if (!SafeUpdateUrl(target)) return {};
  std::string hex = sha256.rfind("sha256:", 0) == 0 ? sha256.substr(7) : sha256;
  if (!ValidSha256Hex(hex)) return {};
  return "tmp=$(mktemp) && trap 'rm -f \"$tmp\"' EXIT && echo '==> 下載更新腳本…' && curl -fsSL " +
         ShellQuoted(target) + " -o \"$tmp\" && printf '%s  %s\\n' " + ShellQuoted(hex) +
         " \"$tmp\" | sha256sum -c - && sh \"$tmp\"";
}

// The settings window of the version just installed, to open once the update is done.
inline std::string UpdatedSettings(const std::filesystem::path& prefix) {
  return (prefix / "opt/fcitx5-projectkey/bin/projectkey-settings").string();
}

// The welcome window (--welcome, which projectkey-link suggests after installing): adds Project
// Key to Fcitx5's input methods, waits for the user to switch to it, and offers a box to try
// it in, as on macOS (WelcomeForm.swift) and Windows (WelcomeWindow.xaml).
constexpr char kInputMethod[] = "projectkey";  // Fcitx5's name for it (projectkey.conf)

// 0 add it, 1 switch to it, 2 try it, 3 done.
inline int WelcomeStep(bool added, bool inUse, bool tried) {
  return !added ? 0 : !tried && !inUse ? 1 : !tried ? 2 : 3;
}

inline const std::vector<const char*> kWelcomeZhuyinLayouts = {"大千", "倚天", "許氏", "倚天 26 鍵", "IBM"};
inline const std::vector<const char*> kWelcomePinyinLayouts = {
    "漢語拼音", "注音二式", "耶魯拼音", "華羅拼音", "通用拼音", "威妥瑪拼音",
    "國語羅馬字", "拉丁化新文字", "郵政式拼音", "法式拼音", "德式拼音"};
inline const std::vector<const char*> kWelcomeShuangpinLayouts = {
    "微軟雙拼", "搜狗雙拼", "小鶴雙拼", "自然碼雙拼", "紫光雙拼", "智能 ABC 雙拼", "拼音加加雙拼", "國標雙拼"};

inline bool IsZhuyinLayoutName(const std::string& layout) {
  return std::find(kWelcomeZhuyinLayouts.begin(), kWelcomeZhuyinLayouts.end(), layout) != kWelcomeZhuyinLayouts.end();
}

inline int LayoutFamilyOf(const std::string& layout) {
  if (IsZhuyinLayoutName(layout)) return 0;
  if (std::find(kWelcomeShuangpinLayouts.begin(), kWelcomeShuangpinLayouts.end(), layout) != kWelcomeShuangpinLayouts.end()) return 2;
  return 1;
}

inline const std::vector<const char*>& LayoutsForFamily(int family) {
  if (family == 1) return kWelcomePinyinLayouts;
  if (family == 2) return kWelcomeShuangpinLayouts;
  return kWelcomeZhuyinLayouts;
}

struct WelcomeDirection {
  bool traditional = true;
  bool simplified = false;
  std::string japanese = "關閉";  // 關閉, 羅馬字, 注音, かな
  std::string layout = "大千";
  bool boBan = false;
  bool digitPicks = false;
  bool mixedInput = true;
  int switchKey = 0;  // 0 Shift, 1 Caps Lock, 2 Both
  bool vertical = false;

  bool hasChinese() const { return traditional || simplified; }
  bool hasJapanese() const { return !japanese.empty() && japanese != "關閉"; }
  bool isZhuyin() const { return IsZhuyinLayoutName(layout); }
};

struct WelcomePresetInfo {
  const char* glyph;
  const char* title;
  const char* detail;
};

inline constexpr WelcomePresetInfo kWelcomePresets[4] = {
    {"ㄅ", "繁體注音（整句）", "大千鍵盤、上下文選字"},
    {"半", "傳統注音（ㄅ半）", "打完聲調逐字選字"},
    {"拼", "拼音／雙拼", "漢語拼音、數字鍵選字"},
    {"あ", "中・英・日多語", "繁中整句加日文羅馬字"},
};

inline void ApplyWelcomePreset(WelcomeDirection& dir, int preset) {
  switch (preset) {
    case 0:
      dir.traditional = true;
      dir.simplified = false;
      dir.japanese = "關閉";
      dir.layout = "大千";
      dir.boBan = false;
      dir.digitPicks = false;
      dir.mixedInput = true;
      break;
    case 1:
      dir.traditional = true;
      dir.simplified = false;
      dir.japanese = "關閉";
      dir.layout = "大千";
      dir.boBan = true;
      dir.digitPicks = false;
      dir.mixedInput = false;
      break;
    case 2:
      dir.traditional = false;
      dir.simplified = true;
      dir.japanese = "關閉";
      dir.layout = "漢語拼音";
      dir.boBan = false;
      dir.digitPicks = true;
      dir.mixedInput = true;
      break;
    case 3:
      dir.traditional = true;
      dir.simplified = false;
      dir.japanese = "羅馬字";
      dir.layout = "大千";
      dir.boBan = false;
      dir.digitPicks = false;
      dir.mixedInput = true;
      break;
    default:
      break;
  }
}

inline int MatchWelcomePreset(const WelcomeDirection& dir) {
  for (int i = 0; i < 4; ++i) {
    WelcomeDirection p = dir;
    ApplyWelcomePreset(p, i);
    if (dir.traditional == p.traditional && dir.simplified == p.simplified && dir.japanese == p.japanese &&
        dir.layout == p.layout && dir.boBan == p.boBan &&
        (dir.isZhuyin() || dir.digitPicks == p.digitPicks) &&
        (dir.boBan || dir.mixedInput == p.mixedInput)) {
      return i;
    }
  }
  return -1;
}

template <class Lookup>
WelcomeDirection DirectionFromConfig(Lookup value) {
  WelcomeDirection dir;
  auto flag = [&](const char* key, bool fallback) {
    std::string v = value(key);
    if (v == "True") return true;
    if (v == "False") return false;
    return fallback;
  };
  dir.traditional = flag("TraditionalChinese", true);
  dir.simplified = flag("Simplified", false);
  std::string ja = value("Japanese");
  if (ja == "羅馬字" || ja == "注音" || ja == "かな" || ja == "關閉") dir.japanese = ja;
  if (!dir.traditional && !dir.simplified && !dir.hasJapanese()) dir.traditional = true;
  std::string layout = value("KeyboardLayout");
  if (!layout.empty()) dir.layout = layout;
  dir.boBan = flag("BoBan", false);
  dir.digitPicks = flag("DigitPicks", false);
  dir.mixedInput = flag("MixedInput", true);
  bool shift = flag("ShiftToggle", true);
  bool caps = flag("CapsLockToggle", false);
  dir.switchKey = shift && caps ? 2 : (caps && !shift ? 1 : 0);
  dir.vertical = value("Vertical") == "直式";
  return dir;
}

inline std::vector<std::pair<std::string, std::string>> WelcomeConfigUpdates(const WelcomeDirection& dir) {
  std::vector<std::pair<std::string, std::string>> out = {
      {"TraditionalChinese", dir.traditional ? "True" : "False"},
      {"Simplified", dir.simplified ? "True" : "False"},
      {"Japanese", dir.japanese.empty() ? "關閉" : dir.japanese},
      {"KeyboardLayout", dir.layout.empty() ? "大千" : dir.layout},
      {"BoBan", (dir.isZhuyin() && dir.boBan) ? "True" : "False"},
      {"DigitPicks", (!dir.isZhuyin() && dir.digitPicks) ? "True" : "False"},
      {"MixedInput", dir.mixedInput ? "True" : "False"},
      {"ShiftToggle", dir.switchKey != 1 ? "True" : "False"},
      {"CapsLockToggle", dir.switchKey != 0 ? "True" : "False"},
      {"Vertical", dir.vertical ? "直式" : "橫式"},
  };
  if (dir.simplified && !dir.traditional) {
    out.push_back({"SimplifiedKeyboardLayout", "與繁體相同"});
  }
  return out;
}

struct TryHint {
  std::string key;
  std::string label;
};

inline std::vector<TryHint> WelcomeTryHints(const WelcomeDirection& dir) {
  const std::string switchKey = dir.switchKey == 1 ? "Caps Lock" : "Shift";
  const std::string switchLabel = (dir.hasChinese() && dir.hasJapanese()) ? "切換 中／英／日" : "切換語言";
  if (!dir.hasChinese() && dir.hasJapanese()) {
    return {{"Space", "轉換／選字"}, {"Enter", "送出"}, {switchKey, switchLabel}};
  }
  if (dir.isZhuyin() && dir.boBan) {
    return {{"↑↓", "選字"}, {"Space", "翻頁"}, {"Enter", "送出"}, {switchKey, switchLabel}};
  }
  if (!dir.isZhuyin()) {
    if (dir.digitPicks) {
      return {{"1–9", "選字"}, {"Space", "確認詞彙"}, {"Enter", "送出"}, {switchKey, switchLabel}};
    }
    return {{"↓", "選字"}, {"Space", "送出整句"}, {switchKey, switchLabel}};
  }
  return {{"Space", "選字"}, {"Enter", "送出"}, {switchKey, switchLabel}};
}

template <class Tr>
inline std::string WelcomeDirectionSummary(const WelcomeDirection& dir, Tr tr) {
  std::vector<std::string> langs;
  if (dir.traditional) langs.emplace_back(tr("繁體中文"));
  if (dir.simplified) langs.emplace_back(tr("簡體中文"));
  if (dir.hasJapanese()) {
    std::string mode = dir.japanese == "注音" ? std::string(tr("注音"))
                     : (dir.japanese == "かな" ? "JIS かな" : std::string(tr("羅馬字")));
    langs.push_back(std::string(tr("日文")) + " (" + mode + ")");
  }
  std::string joinedLang;
  for (size_t i = 0; i < langs.size(); ++i) joinedLang += (i ? " + " : "") + langs[i];
  std::vector<std::string> parts = {joinedLang};
  if (dir.hasChinese()) {
    parts.emplace_back(tr(dir.layout.c_str()));
    if (dir.isZhuyin()) {
      parts.emplace_back(tr(dir.boBan ? "ㄅ半逐字" : "整句選字"));
    } else if (dir.digitPicks) {
      parts.emplace_back(tr("數字鍵選字"));
    }
  }
  parts.emplace_back(tr(dir.vertical ? "直式" : "橫式"));
  std::string out;
  for (size_t i = 0; i < parts.size(); ++i) out += (i ? " · " : "") + parts[i];
  return out;
}

inline std::string WelcomeDirectionSummary(const WelcomeDirection& dir) {
  return WelcomeDirectionSummary(dir, [](const char* s) { return s; });
}

// Persistent UI state for the independent Post-Update (What's New) window, stored beside phrases.txt
// so it works even before Fcitx5 is running.
struct WelcomeState {
  std::string lastSeenVersion;
  bool showWhatsNewOnUpdate = true;
};

inline std::filesystem::path WelcomeStatePath() {
  std::filesystem::path data = UserData();
  return data.empty() ? data : data / "welcome-state.txt";
}

inline WelcomeState ReadWelcomeState() {
  WelcomeState state;
  std::filesystem::path path = WelcomeStatePath();
  if (path.empty()) return state;
  std::ifstream in(path);
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    auto eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string k = line.substr(0, eq), v = line.substr(eq + 1);
    if (k == "LastSeenVersion") state.lastSeenVersion = v;
    else if (k == "ShowWhatsNewOnUpdate") state.showWhatsNewOnUpdate = (v != "0" && v != "false");
  }
  return state;
}

inline bool WriteWelcomeState(const WelcomeState& state) {
  std::filesystem::path data = MadeUserFolder();
  if (data.empty()) return false;
  std::ofstream out(data / "welcome-state.txt");
  out << "LastSeenVersion=" << state.lastSeenVersion << '\n';
  out << "ShowWhatsNewOnUpdate=" << (state.showWhatsNewOnUpdate ? "1" : "0") << '\n';
  return out.good();
}

inline bool ShouldShowWhatsNew(const WelcomeState& state, std::string_view currentVersion, bool alreadyInstalled) {
  if (!state.showWhatsNewOnUpdate) return false;
  auto curNums = VersionNumbers(std::string(currentVersion));
  if (curNums.empty()) return false;
  if (state.lastSeenVersion.empty()) return alreadyInstalled;
  return curNums > VersionNumbers(state.lastSeenVersion);
}

struct WhatsNewEntry {
  std::string title;
  std::string detail;
  bool local = true;
  bool isFix = false;
};

struct WhatsNewSection {
  std::string title;
  std::vector<WhatsNewEntry> items;
};

struct WhatsNewDigest {
  std::string versionBadge;
  std::string fromVersion;
  std::string date;
  std::string summary;
  std::string url;
  int releaseCount = 0;
  int localItemCount = 0;
  int totalItemCount = 0;
  std::vector<WhatsNewEntry> highlights;
  std::vector<WhatsNewSection> sections;
};

inline bool IsIssueReferenceLine(std::string_view text) {
  std::string t = TrimSpaces(text);
  if (t.empty() || t.front() != '#') return false;
  for (size_t i = 0; i < t.size(); ++i) {
    unsigned char c = static_cast<unsigned char>(t[i]);
    if (c == '#' || c == ' ' || c == ',' || (c >= '0' && c <= '9')) continue;
    if (c == 0xc2 && i + 1 < t.size() && static_cast<unsigned char>(t[i + 1]) == 0xb7) { ++i; continue; }
    return false;
  }
  return true;
}

inline bool IsPlatformLocalItem(const std::string& text, std::string_view platformTag) {
  static constexpr std::string_view kTags[] = {"macOS", "Windows", "Linux", "iOS"};
  for (std::string_view tag : kTags) {
    std::string prefix = std::string(tag) + "｜";
    if (text.rfind(prefix, 0) == 0) return tag == platformTag;
  }
  return true;
}

inline WhatsNewEntry SplitWhatsNewEntry(const std::string& raw, bool local, bool isFix) {
  WhatsNewEntry entry;
  entry.local = local;
  entry.isFix = isFix;
  for (const char* sep : {" — ", "：", ": "}) {
    auto pos = raw.find(sep);
    if (pos != std::string::npos && pos > 0 && pos < 90) {
      entry.title = TrimSpaces(raw.substr(0, pos));
      entry.detail = TrimSpaces(raw.substr(pos + std::strlen(sep)));
      return entry;
    }
  }
  entry.title = raw;
  return entry;
}

inline WhatsNewDigest BuildWhatsNewDigest(const std::vector<ChangelogRelease>& releases,
                                          std::string_view lastSeenVersion,
                                          std::string_view currentVersion,
                                          std::string_view platformTag = "Linux") {
  WhatsNewDigest digest;
  if (releases.empty()) return digest;

  std::vector<const ChangelogRelease*> included;
  auto seenNums = VersionNumbers(std::string(lastSeenVersion));
  auto curNums = VersionNumbers(std::string(currentVersion));
  const size_t limit = seenNums.empty() ? 1 : 5;
  for (const auto& rel : releases) {
    auto vNums = VersionNumbers(rel.version);
    if (vNums.empty()) continue;
    if (!curNums.empty() && vNums > curNums) continue;
    if (!seenNums.empty() && vNums <= seenNums) break;
    included.push_back(&rel);
    if (included.size() >= limit) break;
  }
  if (included.empty()) included.push_back(&releases.front());

  const ChangelogRelease& newest = *included.front();
  digest.releaseCount = static_cast<int>(included.size());
  digest.date = newest.date;
  digest.url = newest.url;
  digest.summary = newest.summary;
  if (!lastSeenVersion.empty() && !seenNums.empty() && VersionNumbers(newest.version) > seenNums) {
    digest.fromVersion = "v" + std::string(lastSeenVersion);
  }
  digest.versionBadge = digest.releaseCount > 1 && !digest.fromVersion.empty()
      ? (digest.fromVersion + " → v" + newest.version)
      : ("v" + newest.version);

  // Build categorized entries and pick up to 3 top highlights (prefer local features/improvements first).
  std::vector<WhatsNewEntry> featurePool, fixPool;
  for (const ChangelogRelease* rel : included) {
    for (const auto& sec : rel->sections) {
      bool isFix = sec.title.find("修正") != std::string::npos || sec.title.find("安全") != std::string::npos;
      bool isMaint = sec.title.find("維護") != std::string::npos || sec.title.find("測試") != std::string::npos;
      WhatsNewSection outSec;
      outSec.title = digest.releaseCount > 1 ? ("v" + rel->version + " · " + sec.title) : sec.title;
      for (const std::string& raw : sec.items) {
        if (IsIssueReferenceLine(raw)) continue;
        // Skip continuation paragraphs that don't start a headline when collecting highlights.
        bool isHeadline = raw.find(" — ") != std::string::npos || raw.find("：") != std::string::npos ||
                          raw.find("｜") != std::string::npos;
        bool local = IsPlatformLocalItem(raw, platformTag);
        WhatsNewEntry entry = SplitWhatsNewEntry(raw, local, isFix);
        if (isHeadline || outSec.items.empty()) {
          outSec.items.push_back(entry);
          digest.totalItemCount++;
          if (local) digest.localItemCount++;
          if (local && !isMaint && !entry.title.empty()) {
            if (!isFix) featurePool.push_back(entry);
            else fixPool.push_back(entry);
          }
        }
      }
      if (!outSec.items.empty()) digest.sections.push_back(std::move(outSec));
    }
  }
  for (const auto& e : featurePool) {
    if (digest.highlights.size() >= 3) break;
    digest.highlights.push_back(e);
  }
  for (const auto& e : fixPool) {
    if (digest.highlights.size() >= 3) break;
    digest.highlights.push_back(e);
  }
  return digest;
}

// 恢復原廠設定's question, as on macOS (SettingsForm.swift) and Windows (MainWindow.xaml.cs). 恢復設定
// asks the addon for its defaults (ResetSettings on /projectkey); 一併刪除資料 also removes the user's
// files and has the addon forget the choices it holds (ClearChoices). The downloaded models stay.
constexpr char kRestoreTitle[] = "恢復原廠設定？";
constexpr char kRestoreBody[] = "設定將改回預設值。「一併刪除資料」另刪除自訂詞、排除詞、選字紀錄與打字統計，無法復原；下載的選字模型保留。";

// 一併刪除資料's files: the user's words, choices and statistics. False when one could not be removed.
inline bool RemoveUserData() {
  std::filesystem::path data = UserData();
  if (data.empty()) return true;
  bool removed = true;
  for (const char* name : LearningFile::kLearningFiles) {
    std::error_code error;
    std::filesystem::remove(data / name, error);  // false, without an error, when it is not there
    if (error) removed = false;
  }
  {
    std::error_code error;
    std::filesystem::remove(data / "symbol-keyboard.txt", error);
    if (error) removed = false;
  }
  return removed;
}

inline constexpr char kClearAllTokenFile[] = ".clear-stats";
inline constexpr size_t kClearAllTokenBytes = 16;
inline constexpr size_t kClearAllTokenHexLen = kClearAllTokenBytes * 2;
inline constexpr time_t kClearAllTokenMaxAgeSeconds = 60;

inline bool IsLowerHexToken(const std::string& token) {
  if (token.size() != kClearAllTokenHexLen) return false;
  for (char c : token) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return true;
}

inline void DiscardClearAllToken(const std::filesystem::path& data = UserData()) {
  if (data.empty()) return;
  ::unlink((data / kClearAllTokenFile).c_str());
}

// Single-use token in UserData() proving ClearAll came from a caller with the user's file access.
inline std::string WriteClearAllToken(const std::filesystem::path& data = UserData()) {
  if (data.empty()) return {};
  std::error_code error;
  std::filesystem::create_directories(data, error);
  if (error) return {};
  unsigned char randomBytes[kClearAllTokenBytes];
  std::ifstream urandom("/dev/urandom", std::ios::binary);
  urandom.read(reinterpret_cast<char*>(randomBytes), sizeof(randomBytes));
  if (urandom.gcount() != static_cast<std::streamsize>(sizeof(randomBytes))) return {};
  static constexpr char kHex[] = "0123456789abcdef";
  std::string token;
  token.resize(kClearAllTokenHexLen);
  for (size_t i = 0; i < kClearAllTokenBytes; ++i) {
    token[i * 2] = kHex[randomBytes[i] >> 4];
    token[i * 2 + 1] = kHex[randomBytes[i] & 0x0f];
  }
  const std::filesystem::path path = data / kClearAllTokenFile;
  ::unlink(path.c_str());
  int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
  if (fd < 0) return {};
  size_t written = 0;
  while (written < token.size()) {
    ssize_t n = ::write(fd, token.data() + written, token.size() - written);
    if (n <= 0) {
      ::close(fd);
      ::unlink(path.c_str());
      return {};
    }
    written += static_cast<size_t>(n);
  }
  if (::close(fd) != 0) {
    ::unlink(path.c_str());
    return {};
  }
  return token;
}

inline bool ConsumeClearAllToken(const std::string& token, const std::filesystem::path& data = UserData()) {
  if (data.empty() || !IsLowerHexToken(token)) return false;
  const std::filesystem::path path = data / kClearAllTokenFile;
  int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW);
  if (fd < 0) return false;
  struct stat st;
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != ::getuid() || (st.st_mode & 077) != 0) {
    ::close(fd);
    return false;
  }
  time_t now = std::time(nullptr);
  bool expired = st.st_mtime > now + 5 || now - st.st_mtime > kClearAllTokenMaxAgeSeconds;
  char stored[kClearAllTokenHexLen + 1];
  size_t total = 0;
  while (total < sizeof(stored)) {
    ssize_t n = ::read(fd, stored + total, sizeof(stored) - total);  // flawfinder: ignore, never past stored
    if (n < 0) {
      ::close(fd);
      return false;
    }
    if (n == 0) break;
    total += static_cast<size_t>(n);
  }
  ::close(fd);
  if (expired) {
    ::unlink(path.c_str());
    return false;
  }
  if (total != kClearAllTokenHexLen) return false;
  unsigned char diff = 0;
  for (size_t i = 0; i < kClearAllTokenHexLen; ++i) {
    diff |= static_cast<unsigned char>(stored[i] ^ token[i]);
  }
  if (diff != 0) return false;
  ::unlink(path.c_str());
  return true;
}

struct StatsPage {
  TypingStats::Dashboard view;
  std::string message;
  bool canClear = false;
};

inline StatsPage TypingReport(bool clear = false, int shape = 0, int legends = 0) {
  auto dir = UserData();
  if (dir.empty()) return {{}, "找不到資料夾"};
  auto path = dir / TypingStats::kFile;
  std::error_code error;
  if (clear) std::filesystem::remove(path, error);
  if (error) return {{}, "無法清除統計", true};
  if (!std::filesystem::exists(path, error) && !error) return {{}, "尚無統計。開啟後打字，再切回這裡更新。"};
  LearningFile::lastFailure = nullptr;
  TypingStats stats(path.string());
  if (!stats.saved()) return {{}, LearningFile::lastFailure ? LearningFile::lastFailure : "無法讀取統計", true};
  return {stats.dashboard(shape, legends), "", true};
}

inline constexpr const char* kHeat[] = {"#303b42", "#294d50", "#236561", "#148575", "#18a892", "#65dfbd"};
inline constexpr const char* kTotals[] = {"累計擊鍵", "送出字數", "退格率"};

// A choice of 按鍵's 輸入方式, and the 鍵盤排列 or 方案 under it that make up the config's one value
// (#12). A method with one value, as 與繁體相同, shows no row under it.
struct InputMethod {
  const char* name;
  const char* layoutsTitle;
  std::vector<const char*> values;  // the config's names of its layouts
  std::vector<const char*> shown = {};  // what the list says, when not the names
};

// The method and its layout the config's value names; the first ones when it names none.
inline std::pair<size_t, size_t> FindLayout(const std::vector<InputMethod>& methods, const std::string& value) {
  for (size_t method = 0; method < methods.size(); method++) {
    for (size_t layout = 0; layout < methods[method].values.size(); layout++) {
      if (value == methods[method].values[layout]) return {method, layout};
    }
  }
  return {0, 0};
}

struct Row {
  // kHeading begins another group on the page, under its title; an empty title for none.
  // kInputMethod shares a line with the preceding language toggle.
  enum Kind {
    kToggle, kChoice, kStats, kKey, kShortcut, kLearningRecords, kEditPhrases, kEditSymbolKeyboard, kShowFolder, kRestore, kSpeechModel, kHeading, kInputMethod,
    kMicrophone,  // 麥克風: a kChoice of the microphones there are (MicrophoneChoice)
    kThemeColor,  // a swatch for each of values, then the color CustomThemeColor keeps (ThemeSwatches)
    kSelectionKeys,  // 自訂選字鍵's field: saved once SelectionKeysError finds nothing wrong, which it shows otherwise
    kWidthMarks,     // 自訂標點寬度: a button for each of ProjectKey::kWidthMarks
  } kind;
  const char* key;  // empty for kLearningRecords, kShowFolder, kRestore and kHeading; the file's name for kEditPhrases
  const char* title;
  const char* detail = nullptr;              // a line under the row
  std::vector<const char*> values = {};      // kChoice: the config's names for its options
  std::vector<const char*> shown = {};       // kChoice: what the list says, when not the names
  const char* enabledWith = nullptr;         // the kToggle row's key that enables this row while on; null for always
  const std::vector<InputMethod>* methods = nullptr;  // kInputMethod's
  enum class Section { Plain, Keyboards, Zhuyin, Pinyin, Shared };
  Section section = Section::Plain;

  static Row Heading(const char* title, Section section) {
    Row heading{kHeading, "", title};
    heading.section = section;
    return heading;
  }
};

// 自訂標點寬度's groups: the title and the marks from first up to last. 符號's bits are the setting's default.
struct MarkGroup {
  const char* title;
  int first, last;
  int bits() const { return (1 << last) - (1 << first); }
};
inline constexpr MarkGroup kMarkGroups[] = {{"標點", 0, kPunctuationMarks},
                                            {"符號", kPunctuationMarks, static_cast<int>(std::size(kWidthMarks))}};
// Under them; the second only with 標點組合鍵 at Ctrl.
inline constexpr char kFullWidthOnlyNote[] = "引號、書名號、頓號和刪節號沒有半形，一律是全形。";
inline constexpr char kControlPunctuationNote[] = "標點組合鍵是 Ctrl，注音模式下 Shift+標點鍵打出 < > ? : ! \"，全形或半形依此設定。";

// 麥克風's row as the kChoice it is shown as: 跟隨系統, saved as empty, then the microphones by name
// (Microphone::Names), and the saved one too while it is unplugged. Kept as long as the windows that
// show it, which hold on to the row.
inline const Row& MicrophoneChoice(const Row& row, const std::vector<std::string>& names, const std::string& saved) {
  static std::list<std::string> texts;
  static std::list<Row> choices;
  Row& choice = choices.emplace_back(row);
  choice.kind = Row::kChoice;
  choice.values = {""};
  choice.shown = {"跟隨系統"};
  auto add = [&](const std::string& name) {
    const char* text = texts.emplace_back(name).c_str();
    choice.values.push_back(text);
    choice.shown.push_back(text);
  };
  for (const std::string& name : names) add(name);
  if (!saved.empty() && std::find(names.begin(), names.end(), saved) == names.end()) add(saved);
  return choice;
}

// A row's options, for the search (common/SettingsSearch.h), where its control does not list them.
inline std::string OptionNames(const Row& row) {
  std::string names;
  for (const char* option : row.shown.empty() ? row.values : row.shown) names += (names.empty() ? "" : "\t") + std::string(option);
  return names;
}

// Every method and layout of a kInputMethod row, for the search (common/SettingsSearch.h): its lists show one method's.
inline std::string LayoutNames(const Row& row) {
  std::string names;
  for (const InputMethod& method : *row.methods) {
    names += std::string("\t") + method.name + '\t' + method.layoutsTitle;
    for (const char* layout : method.shown.empty() ? method.values : method.shown) names += std::string("\t") + layout;
  }
  return names.substr(1);
}

inline const std::vector<const char*> kZhuyinLayouts = {"大千", "倚天", "許氏", "倚天 26 鍵", "IBM"};

// Forward declaration: ShowRow checks whether MixedInput supersedes ZhuyinToEnglish.
template <class Value>
bool RowEnabled(const Row& row, Value value);

// Whether a kToggle, kChoice or kWidthMarks row shows. Only hide subordinate switches, keeping the parent and layout selectors
// reachable, and the speech model choice while there is nothing to choose between.
template <class Value>
bool ShowRow(const Row& row, Value value) {
  const std::string key = row.key;
  if (key == "JapanesePrivate" || key == "JapaneseTraditional") {
    const auto method = value("Japanese");
    return !method.empty() && method != "關閉";
  }
  if (key == "CapsLockToggle") return value("EnglishMode") == "True";
  if (key == "HalfWidthMarks") return value("HalfWidthPunctuation") == "自訂";
  if (key == "SymbolKeyboardFile") return value("SymbolKeyboard") == "True";
  if (key == "EnglishPhraseFirst") return value("ZhuyinToEnglish") == "True" || !RowEnabled(Row{Row::kToggle, "ZhuyinToEnglish", ""}, value);
  if (key == "AutomaticSpeech" || key == "SpeechChinese" || key == "SpeechEnglish" || key == "SpeechJapanese") return BothSpeechModels();
  return true;
}

inline constexpr char kMixedInputDisablesTabDetail[] = "已開啟中英混打，中文模式會直接輸入英文；關閉後可調整此項目";

// Whether a row can be changed with the settings as value(key) has them: not while what it adjusts is off
// (enabledWith), nor while a setting it cannot go with is on, as the engine then ignores it (Controller.cpp).
// The windows grey it out and keep its value.
template <class Value>
bool RowEnabled(const Row& row, Value value) {
  auto on = [&value](const std::string& key) { return value(key) == "True"; };
  const std::string key = row.key;
  if (row.enabledWith && !on(row.enabledWith)) return false;
  if (key == "RowWidth") return value("Vertical") != "直式";
  if (key == "ShowWidthFill") return on("ShowModeBadge");  // and enabledWith FullWidthToggle
  // ㄅ半 applies to Zhuyin only. Keep shared options available for other enabled layouts.
  const auto zhuyin = [](const std::string& layout) {
    return std::find(kZhuyinLayouts.begin(), kZhuyinLayouts.end(), layout) != kZhuyinLayouts.end();
  };
  const bool traditionalZhuyin = zhuyin(value("KeyboardLayout"));
  const auto layout = value("SimplifiedKeyboardLayout");
  const bool simplifiedZhuyin = layout == "與繁體相同" ? traditionalZhuyin : zhuyin(layout);
  const auto japanese = value("Japanese");
  const bool japaneseOn = !japanese.empty() && japanese != "關閉";
  const bool traditional = on("TraditionalChinese"), simplified = on("Simplified");
  const bool englishMode = on("EnglishMode"), fullWidthToggle = on("FullWidthToggle");
  const bool boBan = on("BoBan"), abbreviated = on("Abbreviated"), mixedInput = on("MixedInput");
  const bool typingCandidates = on("TypingCandidates");
  // Generated by tools/settings-rules.py
  const bool chinese = traditional || simplified;
  const bool onlyTraditional = traditional && !simplified && !japaneseOn;
  const bool onlySimplified = simplified && !traditional && !japaneseOn;
  const bool canSwitchScript = traditional && simplified;
  const bool canShift = englishMode || (chinese && japaneseOn);
  const bool canRemember = canShift || fullWidthToggle || canSwitchScript;
  const bool hasZhuyin = (traditional && traditionalZhuyin) || (simplified && simplifiedZhuyin);
  const bool hasPinyin = (traditional && !traditionalZhuyin) || (simplified && !simplifiedZhuyin);
  const bool zhuyinSentence = hasZhuyin && !boBan;
  const bool canOmitTones = zhuyinSentence && !abbreviated;
  const bool chineseSentence = hasPinyin || zhuyinSentence;
  const bool mixedInputActive = chineseSentence && mixedInput;
  const bool canZhuyinToEnglish = !mixedInputActive;
  const bool doubtfulInput = zhuyinSentence || japaneseOn;
  const bool sentenceInput = chineseSentence || japaneseOn;
  const bool canPickByKeypad = sentenceInput && typingCandidates;
  // End generated rules
  if (key == "TraditionalChinese") return !onlyTraditional;
  if (key == "Simplified") return !onlySimplified;
  if (key == "SimplifiedToggle" || key == "SimplifiedKey") return canSwitchScript;
  if (key == "ShiftToggle" || key == "ShiftSide") return canShift;
  if (key == "ModePerApp") return canRemember;
  if (key == "ZhuyinToEnglish") return canZhuyinToEnglish;
  if (key == "EnglishPhraseFirst") return on("ZhuyinToEnglish") || mixedInputActive;
  if (key == "TabSwitchesMode") return englishMode && (on("ZhuyinToEnglish") || mixedInputActive || on("EnglishToZhuyin"));
  if (key == "DigitPicks") return hasPinyin && typingCandidates;
  if (key == "CompositionLimit" || key == "ShuangpinKeys") return hasPinyin;
  if (key == "BoBan") return hasZhuyin;
  if (key == "SpaceAction" || key == "ZhuyinReconversion") return zhuyinSentence;
  if (key == "OmitTones") return canOmitTones;
  if (key == "FuzzySounds" || key == "HalfWidthPunctuation" || key == "HalfWidthMarks" || key == "BackslashKey" || key == "CjkSpacing") return chinese;
  if (key == "Abbreviated" || key == "MixedInput") return chineseSentence;
  if (key == "KeypadPicks") return canPickByKeypad;
  if (key == kCustomSelectionKeys) return value("SelectionKeys") == "自訂";
  if (key == "CandidatePosition" || key == "TypingCandidates" || key == "ReturnAction" || key == "AddWordCursor") return sentenceInput;
  if (key == "NextDoubtful") return doubtfulInput;
  if (key == "ProofPreview" || key == "ChoosingProof") return doubtfulInput && !on("InputWindow");
  if (key == "SpeechChinese" || key == "SpeechEnglish" || key == "SpeechJapanese") return !on("AutomaticSpeech");  // kept for when it is off
  if (key == "OcrAction" || key == "OcrKeepLineBreaks" || key == "OcrQrCode" || key == "OcrEngine") return on("Ocr");
  return true;
}

template <class Value>
const char* RowDetail(const Row& row, Value value) {
  if (row.key && std::string_view(row.key) == "ZhuyinToEnglish" && !RowEnabled(row, value)) {
    return kMixedInputDisablesTabDetail;
  }
  return row.detail;
}

// ASCII symbols and their X11/Fcitx5 keysym names, shared by KeyLabel and RecordedKey.
inline constexpr char kAsciiSymbols[] = "!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~";
inline constexpr const char* kAsciiSymbolNames[] = {
    "exclam",       "quotedbl",    "numbersign", "dollar",    "percent",   "ampersand", "apostrophe", "parenleft",
    "parenright",   "asterisk",    "plus",       "comma",     "minus",     "period",    "slash",      "colon",
    "semicolon",    "less",        "equal",      "greater",   "question",  "at",        "bracketleft", "backslash",
    "bracketright", "asciicircum", "underscore", "grave",     "braceleft", "bar",       "braceright", "asciitilde"};

inline bool IsAsciiSymbolKeyName(std::string_view name) {
  if (name.size() == 1) return std::string_view(kAsciiSymbols).find(name[0]) != std::string_view::npos;
  return std::any_of(std::begin(kAsciiSymbolNames), std::end(kAsciiSymbolNames), [&](const char* sym) { return name == sym; });
}

// A kKey or kShortcut row's key as it shows, from the config's form (Fcitx5's: modifiers and a
// keysym name, which X and GDK share, joined by +), with the sides of lone modifiers spelled out.
inline std::string KeyLabel(const std::string& key) {
  static const std::pair<const char*, const char*> kNames[] = {
      {"Alt", "Alt"}, {"Control", "Ctrl"}, {"Super", "Super"}, {"Shift", "Shift"}, {"Meta", "Meta"}, {"Hyper", "Hyper"}};
  if (key.empty()) return "未設定";
  std::string label;
  for (size_t start = 0; start < key.size();) {
    size_t end = key.find('+', start + 1);  // a key named + alone is not a separator
    if (end == std::string::npos) end = key.size();
    std::string part = key.substr(start, end - start), shown = part;
    for (const auto& [prefix, name] : kNames) {
      if (part == prefix) shown = name;
      if (part == std::string(prefix) + "_L") shown = std::string("左 ") + name;
      if (part == std::string(prefix) + "_R") shown = std::string("右 ") + name;
    }
    for (size_t i = 0; i < std::size(kAsciiSymbolNames); ++i) {
      if (part == kAsciiSymbolNames[i]) shown = std::string(1, kAsciiSymbols[i]);
    }
    label += (label.empty() ? "" : "+") + shown;
    start = end + 1;
  }
  return label;
}

// 繁體中文, 簡體中文 and 日文 (Setting::kTraditionalChinese, kSimplified, kJapanese): whether setting key to value
// turns off the last one on, which the windows refuse. text(key) reads a setting as the config has it.
template <class Text>
bool TurnsOffLastLanguage(const std::string& key, const std::string& value, Text text) {
  static const std::string kKeys[] = {"TraditionalChinese", "Simplified", "Japanese"};
  auto on = [](const std::string& v) { return v == "True" || v == "羅馬字" || v == "注音" || v == "かな"; };
  if (std::find(std::begin(kKeys), std::end(kKeys), key) == std::end(kKeys) || on(value)) return false;
  return std::none_of(std::begin(kKeys), std::end(kKeys), [&](const std::string& other) { return other != key && on(text(other)); });
}

// What a key pressed, or a modifier released, while a row records becomes, in the config's form;
// empty while the row waits for another. A key that would no longer type is taken only with Ctrl,
// Alt or Super. A kKey row is held: a modifier released with no key after it, so that it can start
// a combination too, a key that types nothing, or a combination. A kShortcut row is a key that types
// nothing, a combination, or an ASCII symbol typed with Shift (~) — rejecting Shift+letter on
// non-US layouts (e.g. German Odiaeresis / Adiaeresis / Udiaeresis / ssharp).
inline std::string RecordedKey(bool shortcut, const std::string& name, bool modifier, bool released, bool types, bool control,
                               bool alt, bool super, bool shift) {
  if (modifier) return released && !shortcut ? name : "";
  bool letter = name.size() == 1 && std::isalpha(static_cast<unsigned char>(name[0]));
  bool symbol = IsAsciiSymbolKeyName(name);
  if (released || (types && !control && !alt && !super && !(shortcut && shift && symbol))) return "";
  // A symbol's keysym has Shift in it already (colon, not Shift+semicolon), as Fcitx5 matches it.
  return std::string(control ? "Control+" : "") + (alt ? "Alt+" : "") + (super ? "Super+" : "") +
         (shift && (letter || !types) ? "Shift+" : "") + name;
}

// What a recording row shows: the modifiers held so far, as KeyLabel names them, while it waits for the rest.
inline std::string RecordingLabel(bool control, bool alt, bool super, bool shift) {
  std::string held = std::string(control ? "Ctrl+" : "") + (alt ? "Alt+" : "") + (super ? "Super+" : "") + (shift ? "Shift+" : "");
  return held.empty() ? "請按壓組合鍵" : held + "…";
}

// On 關於, under 更新, rather than in a group of its own (Setting::kCheckForUpdates).
// The order of kThemeColor's swatches, by Metrics::Colors::ThemeColor (its values' order), as macOS and
// Windows show them: the system's accent first, the user's own last.
inline const std::vector<int> kThemeSwatches = {Metrics::Colors::kSystemTheme, 0, 1, 2, 3, 4, 5, 6, Metrics::Colors::kCustomTheme};

// A kThemeColor row's swatches: 主題色's, and for 切換提示色 (Metrics::Colors::BadgeColor) the theme's and 白 first, as on Windows.
inline std::vector<int> ThemeSwatches(const Row& row) {
  std::vector<int> swatches = kThemeSwatches;
  if (row.values.size() > Metrics::Colors::kMonochrome) swatches.insert(swatches.begin(), {Metrics::Colors::kFollowTheme, Metrics::Colors::kMonochrome});
  return swatches;
}

// The key keeping a kThemeColor row's 自訂 color: CustomThemeColor, CustomBadgeColor.
inline std::string CustomColorKey(const Row& row) {
  return std::string("Custom") + row.key;
}

// CustomThemeColor's config value (Fcitx5's #rrggbbaa) as 0xRRGGBB; the default, teal, when it is not one.
inline uint32_t CustomThemeColor(const std::string& value) {
  if (value.size() < 7 || value[0] != '#') return Metrics::Colors::kAccent;
  char* end = nullptr;
  unsigned long rgb = std::strtoul(value.substr(1, 6).c_str(), &end, 16);
  return *end ? Metrics::Colors::kAccent : static_cast<uint32_t>(rgb);
}

// What the kThemeColor row says under its swatches: the choice's name, or 自訂 and its #RRGGBB.
inline std::string ThemeColorName(const char* name, int choice, uint32_t custom) {
  if (choice != Metrics::Colors::kCustomTheme) return name;
  char hex[8];
  std::snprintf(hex, sizeof hex, "#%06X", custom & 0xffffff);
  return std::string(name) + " " + hex;
}

inline const Row kCheckForUpdatesRow{Row::kToggle, "CheckForUpdates", "自動檢查更新"};

// A page of the settings window, listed in its sidebar under its icon (a theme's icon name).
inline constexpr char kInputSettings[] = "中文";
inline constexpr char kLearning[] = "詞庫與學習";

struct Group {
  const char* title;
  const char* icon;
  std::vector<Row> rows;
  const char* category = nullptr;
};

inline const std::vector<Group>& Groups() {
  static const std::vector<const char*> proofModes = {"永遠", "有可疑字時", "關閉"};
  static const std::vector<InputMethod> methods = {
      {"注音", "鍵盤排列", kZhuyinLayouts},
      {"拼音（Beta）", "方案", {"漢語拼音", "注音二式", "耶魯拼音", "華羅拼音", "通用拼音", "威妥瑪拼音", "國語羅馬字", "拉丁化新文字", "郵政式拼音", "法式拼音", "德式拼音"}},
      {"雙拼", "方案", {"微軟雙拼", "搜狗雙拼", "小鶴雙拼", "自然碼雙拼", "紫光雙拼", "智能 ABC 雙拼", "拼音加加雙拼", "國標雙拼"},
       {"微軟", "搜狗", "小鶴", "自然碼", "紫光", "智能 ABC", "拼音加加", "國標"}},
  };
  static const std::vector<InputMethod> simplifiedMethods = [] {
    std::vector<InputMethod> choices = {{"與繁體相同", "", {"與繁體相同"}}};
    choices.insert(choices.end(), methods.begin(), methods.end());
    return choices;
  }();
  static const std::vector<Group> groups = {
      {kInputSettings, "中",
       {
           Row::Heading("中文鍵盤", Row::Section::Keyboards),
           {Row::kToggle, "TraditionalChinese", "繁體中文"},
           {Row::kInputMethod, "KeyboardLayout", "輸入方式", nullptr, {}, {}, nullptr, &methods},
           {Row::kToggle, "Simplified", "簡體中文", "與繁體中文都開啟時預設輸出簡體，可用選單或快捷鍵切回繁體"},
           {Row::kInputMethod, "SimplifiedKeyboardLayout", "輸入方式", nullptr, {}, {}, "Simplified", &simplifiedMethods},
           Row::Heading("注音", Row::Section::Zhuyin),
           {Row::kToggle, "BoBan", "ㄅ半模式", "輸入聲調後用方向鍵選字，空白鍵翻頁"},
           {Row::kToggle, "OmitTones", "省略聲調", "ㄕㄉㄜ 直接成「是的」"},
           {Row::kToggle, "ZhuyinReconversion", "送出後重選注音詞（Shift+Backspace）"},
           Row::Heading("拼音與雙拼", Row::Section::Pinyin),
           {Row::kToggle, "DigitPicks", "數字鍵選字", "開啟後無法用數字標聲調"},
           {Row::kChoice, "CompositionLimit", "組字音節上限", "超過上限時，自動送出前面的完整詞，保留後面的音節供修改",
            {"0", "2", "4", "8", "16", "32"}, {"不限", "2 個音節", "4 個音節", "8 個音節", "16 個音節", "32 個音節"}},
           {Row::kToggle, "ShuangpinKeys", "雙拼顯示按鍵", "組字區顯示按下的雙拼鍵，不展開為漢語拼音"},
           Row::Heading("中文共用", Row::Section::Shared),
           {Row::kToggle, "Abbreviated", "簡拼", "ㄨㄇ 成「我們」"},
           {Row::kToggle, "FuzzySounds", "近似音", "ㄓ/ㄗ、ㄣ/ㄥ 等的字也列出"},
           {Row::kToggle, "MixedInput", "中英混打", "中文模式直接輸入英文與中英混合詞，如 USB線、CP值、GitHub。關閉後不自動辨識英文"},
           {Row::kToggle, "CjkSpacing", "中英間加空格"},
       }, "語言"},
      {"英文", "Ａ",
       {
           {Row::kHeading, "", "英文設定"},
           {Row::kToggle, "EnglishMode", "啟用", "關閉後，切換語言時會略過英文"},
           {Row::kToggle, "CapsLockToggle", "Caps Lock 切換英文", "切換英文與上次使用的語言。關閉 Shift 切換時可輪流切換所有語言", {}, {}, "EnglishMode"},
           {Row::kToggle, "EnglishPhraseFirst", "整段英文優先", "開頭可當注音時，「up next」列在「next」前"},
       }},
      {"日文", "あ",
       {
           {Row::kHeading, "", "日文設定"},
           {Row::kChoice, "Japanese", "日文輸入（Beta）", "多一個「あ」模式：打羅馬字、注音或かな成假名與漢字，打錯中、日模式時按 Tab 轉換", {"關閉", "羅馬字", "注音", "かな"}, {"關閉", "羅馬字（shi：し）", "注音（ㄒㄧ：し）", "JIS かな（d：し）"}},
           {Row::kToggle, "JapanesePrivate", "日文隱私模式", "停用日文選字學習、打字統計和再變換"},
           {Row::kToggle, "JapaneseTraditional", "日文傳統變換", "先顯示假名，按空白鍵才轉換漢字"},
       }},
      {"一般設定", "preferences-system-symbolic",
       {
           {Row::kHeading, "", "應用程式"},
           {Row::kToggle, "ModePerApp", "記住各 App 的輸入狀態", "切回 App 時恢復輸入語言、繁簡及全半形狀態"},
           {Row::kToggle, "ShowModeOnFocus", "聚焦時顯示輸入模式", "切換視窗或點入輸入框時，顯示目前的輸入模式", {}, {}, "ShowModeBadge"},
           {Row::kHeading, "", "日期"},
           {Row::kToggle, "Juche", "主體紀元", "今天、今年等日期也列出北韓紀年，如 主體115年"},
       }, "共用設定"},
      {"快捷鍵", "input-keyboard-symbolic",
       {
           {Row::kHeading, "", "切換語言"},
           {Row::kToggle, "ShiftToggle", "單按 Shift 切換語言", "單按回到上次使用的語言，連按可輪流切換已啟用的語言"},
           {Row::kChoice, "ShiftSide", "切換語言的 Shift", nullptr, {"左右皆可", "左 Shift", "右 Shift"}, {}, "ShiftToggle"},
           {Row::kHeading, "", "繁簡切換"},
           {Row::kToggle, "SimplifiedToggle", "快捷鍵切換繁簡", "繁體中文與簡體中文都啟用時可用"},
           {Row::kShortcut, "SimplifiedKey", "繁簡切換鍵", nullptr, {}, {}, "SimplifiedToggle"},
           {Row::kHeading, "", "全半形"},
           {Row::kToggle, "FullWidthToggle", "Shift+Space 切換全形", "全形時英數與符號打成全形"},
           {Row::kHeading, "", "標點符號"},
           {Row::kChoice, "ControlPunctuation", "標點組合鍵", "中文模式下搭配標點鍵輸入中文標點；選 Ctrl 時，注音的 Shift+標點鍵輸入鍵面上的符號", {"Shift", "Ctrl"}},
           {Row::kChoice, "HalfWidthPunctuation", "標點寬度", "中文模式的標點打成全形或半形；選「自訂」可逐個指定", {"全形", "半形", "自訂"}},
           {Row::kWidthMarks, "HalfWidthMarks", "自訂標點寬度", "點標點切換：底色填滿是全形，只填左半是半形"},
           {Row::kToggle, "BackslashKey", "\\ 鍵輸入反斜線"},
           {Row::kToggle, "SymbolKeyboard", "鍵盤式符號表", "按 ` 開啟鍵盤式符號表，按 Tab 切換頁面；關閉時顯示清單式符號表"},
           {Row::kEditSymbolKeyboard, "SymbolKeyboardFile", "自訂鍵盤符號表", "編輯各鍵符號或新增分頁，存檔後下次按 ` 生效"},
           {Row::kHeading, "", "表情符號"},
           {Row::kToggle, "EmojiList", "表情符號表"},
           {Row::kShortcut, "EmojiKey", "表情符號表鍵", nullptr, {}, {}, "EmojiList"},
           {Row::kHeading, "", "跨語言轉換（Tab）"},
           {Row::kToggle, "EnglishToZhuyin", "英文轉中文或日文", "用英文輸入 ji3，按 Tab 成「我」，開日文時 kitte 成「切手」", {}, {}, "EnglishMode"},
           {Row::kToggle, "ZhuyinToEnglish", "中文或日文轉英文", "中文或日文（羅馬字）模式打的 hello 按 Tab 成英文，注音也列入候選"},
           {Row::kToggle, "TabSwitchesMode", "轉換後切換語言", nullptr},
       }},
#ifdef PROJECTKEY_ADVANCED_MODEL
      {"語音輸入", "audio-input-microphone-symbolic",
       {
           {Row::kHeading, "", "錄音"},
           {Row::kToggle, "Dictation", "語音輸入（Beta）", "按住語音輸入鍵說話，放開後輸入；連按兩下則持續錄音"},
           {Row::kKey, "DictationKey", "語音輸入鍵", "開啟語音輸入時只用來錄音，App 收不到", {}, {}, "Dictation"},
           {Row::kMicrophone, "Microphone", "麥克風", nullptr, {}, {}, "Dictation"},
           {Row::kHeading, "", "辨識模型"},
           {Row::kToggle, "AutomaticSpeech", "依輸入模式自動選擇", "自動選擇時，中文用台灣黑熊，英文與日文用 Qwen3-ASR。"},
           {Row::kChoice, "SpeechChinese", "中文", nullptr, {"台灣黑熊", "Qwen3-ASR"}},
           {Row::kChoice, "SpeechEnglish", "英文", nullptr, {"台灣黑熊", "Qwen3-ASR"}},
           {Row::kChoice, "SpeechJapanese", "日文", nullptr, {"台灣黑熊", "Qwen3-ASR"}},
           // AddOnRow: its version, or a download
           {Row::kSpeechModel, "blackbear", kSpeechModels[0].title, "OpenFormosa 開發，聽得懂臺灣國語；約 1.5 GB"},
           {Row::kSpeechModel, "speech", kSpeechModels[1].title, "約 1 GB"},
       }},
#endif
      {"螢幕取字", "edit-find-symbolic",
       {
           {Row::kHeading, "", "螢幕擷取"},
           {Row::kToggle, "Ocr", "啟用螢幕取字（OCR）", "框選螢幕區域辨識文字或 QR Code，放開後自動複製到剪貼簿"},
           {Row::kShortcut, "OcrKey", "螢幕取字快捷鍵", "點擊後按下想設定的組合鍵或功能鍵（Esc 取消）"},
           {Row::kChoice, "OcrAction", "辨識後動作", nullptr, {"複製到剪貼簿", "複製並輸入至游標處", "僅輸入至游標處"}, {}, "Ocr"},
           {Row::kToggle, "OcrKeepLineBreaks", "保留換行", "辨識多行文字時保留原有換行；仍可在結果通知中單次切換", {}, {}, "Ocr"},
           {Row::kToggle, "OcrQrCode", "同時辨識 QR Code", "框選區域內含 QR Code 時自動解碼內容，網址可在通知中開啟", {}, {}, "Ocr"},
           {Row::kHeading, "", "辨識引擎"},
           {Row::kChoice, "OcrEngine", "辨識引擎", "使用作業系統內建的文字辨識，或切換為下載的本機離線模型", {"系統內建", "本機離線模型"}, {}, "Ocr"},
           {Row::kSpeechModel, kOcrModel.folder, kOcrModel.title, "可選下載，提供跨平台一致的中文、英文與日文辨識；約 25 MB"},
       }},
      {"組字與選字", "view-list-ordered-symbolic",
       {
           {Row::kHeading, "", "選字行為"},
           {Row::kChoice, "CandidatePosition", "選字起點", "開啟選字時，先選游標前或游標後的詞", {"游標後", "游標前"}, {"游標後（Windows）", "游標前（macOS）"}},
           {Row::kToggle, "NextDoubtful", "選完跳到下一個可疑處", "選字後移到下一個可能選錯的字"},
           {Row::kHeading, "", "操作方式"},
           {Row::kChoice, "SelectionKeys", "選字鍵", "選字時用這些鍵選取；設為字母時，選字中按這些字母不會接著打字",
            {"123456789", "asdfghjkl", "asdfgzxcvb", "自訂"}},
           {Row::kSelectionKeys, kCustomSelectionKeys, "自訂選字鍵"},
           {Row::kToggle, "KeypadPicks", "數字鍵盤選字", "打字時用數字鍵盤選候選列的字"},
           {Row::kToggle, "WheelScroll", "滾輪捲動候選列", "在候選視窗上捲動時逐列移動"},
           {Row::kHeading, "", "組字與送出"},
           {Row::kChoice, "SpaceAction", "空白鍵", "組字時按空白鍵的動作；注音還沒打完時一律當作一聲，選「無動作」時按 ↓ 選字",
            {"選字", "輸入空白", "送出整句", "無動作"}},
           {Row::kChoice, "ReturnAction", "Enter 鍵", "組字時按 Enter 的動作；送出整句會把沒加聲調的音節也換成字", {"原樣送出", "送出整句"}},
           {Row::kChoice, "AddWordCursor", "加詞後游標", "組字時用 Shift+方向鍵加入自訂詞後的游標位置", {"移到選取尾端", "移到句尾", "停在原地"}},
       }},
      {"外觀與顯示", "view-grid-symbolic",
       {
           {Row::kHeading, "", "顯示與排列"},
           {Row::kToggle, "TypingCandidates", "輸入時顯示候選字", "關閉後可按 ↓ 選字，整句預覽仍依下方設定顯示"},
           {Row::kChoice, "Vertical", "候選字排列", "直式一行一個候選字，↑↓ 選字，←→ 換頁", {"橫式", "直式"}},
           {Row::kChoice, "GridColumns", "每列欄數", nullptr, {"6", "7", "8", "9"}},
           {Row::kChoice, "RowWidth", "候選列寬度", "自動隨候選字長短排列；固定時每格等寬", {"自動", "固定"}},
           {Row::kHeading, "", "顏色與效果"},
           {Row::kChoice, "Appearance", "外觀", "模糊需要 KDE、GNOME、niri，或開了輸入法模糊的 Hyprland。", {"自動", "淺色", "深色", "模糊"}},
           {Row::kThemeColor, "ThemeColor", "主題色", nullptr, {"青綠", "藍", "紫", "粉", "橘", "綠", "石墨", "跟隨系統", "自訂"}},
           {Row::kToggle, "ShowModeBadge", "顯示切換提示", "切換語言、全半形或繁簡時，在游標旁顯示目前的模式"},
           {Row::kThemeColor, "BadgeColor", "切換提示色", "切換語言或全形時的浮動提示顏色",
            {"青綠", "藍", "紫", "粉", "橘", "綠", "石墨", "跟隨系統", "自訂", "跟隨主題色", "白"}, {}, "ShowModeBadge"},
           {Row::kToggle, "ShowWidthFill", "顯示全半形底色", "關閉後，浮動提示只顯示語言圖示，仍可切換全半形", {}, {}, "FullWidthToggle"},
           {Row::kHeading, "", "整句預覽"},
           {Row::kChoice, "ProofPreview", "輸入時", "候選視窗上方列出整句，標出可疑字", proofModes},
           {Row::kChoice, "ChoosingProof", "選字時", nullptr, proofModes},
           {Row::kToggle, "InputWindow", "獨立輸入視窗", "整句只顯示在候選視窗，App 內先放一個空白"},
           {Row::kChoice, "InputWindowScale", "獨立輸入視窗縮放比例", "調整獨立輸入視窗的顯示大小，不影響候選字視窗",
            {"80", "100", "120", "150", "175", "200"}, {"80%", "100%", "120%", "150%", "175%", "200%"}, "InputWindow"},
       }},
      {kLearning, "accessories-dictionary-symbolic",
       {
           {Row::kHeading, "", "個人化學習"},
           {Row::kToggle, "RememberChoices", "記住選過的字", "選過的字之後排在前面"},
           {Row::kLearningRecords, "", "學習紀錄"},
           {Row::kHeading, "", "中文詞庫"},
           {Row::kEditPhrases, "phrases.txt", "自訂詞", "每行一個詞，可只寫詞或附注音／拼音，如 小鍵 ㄒㄧㄠˇ-ㄐㄧㄢˋ"},
           {Row::kEditPhrases, "exclude-phrases.txt", "排除詞", "選字時按 Delete 也會加入"},
           {Row::kHeading, "", "日文詞庫"},
           {Row::kEditPhrases, "japanese-phrases.txt", "日文自訂詞", "每行一個詞和讀音，如 漢字 か-ん-じ"},
           {Row::kEditPhrases, "japanese-exclude-phrases.txt", "日文排除詞", "選字時按 Delete 也會加入"},
           {Row::kHeading, "", "資料位置"},
           {Row::kShowFolder, "", "資料夾", "自訂詞、排除詞與選字紀錄存放處"},
       }, "個人化"},
      {"打字統計", "x-office-spreadsheet-symbolic",
       {
           {Row::kToggle, "TypingStats", "本機打字統計", "只計算小鍵收到的按鍵和送出字數。不儲存文字、按鍵順序或上傳資料"},
           {Row::kChoice, "SwitchLife", "單鍵敲擊提醒", "各鍵累計達到指定次數時提醒，僅供估算",
            {"0", "10000000", "20000000", "50000000", "80000000", "100000000"},
            {"關閉", "1,000 萬次", "2,000 萬次", "5,000 萬次", "8,000 萬次", "1 億次"}, "TypingStats"},
           {Row::kChoice, "StatsShape", "鍵盤外形", nullptr, {"0", "1", "2"}, {"ANSI", "ISO", "JIS"}},
           {Row::kChoice, "StatsLegends", "鍵帽配置", "只影響統計顯示，不改變輸入方式",
            {"0", "1", "2", "3", "4", "5"}, {"依鍵盤外形", "美式 QWERTY", "德文 QWERTZ", "法文 AZERTY", "日文 JIS", "隱藏字母與符號"}},
           {Row::kStats, "", "使用概況"},
       }},
      // Shown under 關於, the page the window adds last; the icon is that page's.
      {"重設", "help-about-symbolic", {{Row::kRestore, "", "恢復原廠設定"}}},
  };
  return groups;
}

}  // namespace ProjectKey::SettingsRows
