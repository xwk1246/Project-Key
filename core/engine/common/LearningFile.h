#pragma once

#include <chrono>
#include <climits>
#include <optional>
#include <sstream>
#include <thread>
#include <tuple>
#ifndef _WIN32
#include <cerrno>
#include <sys/file.h>
#endif
#include "common/PrivateFile.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dpapi.h>
#ifdef _MSC_VER
#pragma comment(lib, "crypt32.lib")
#endif
#endif

namespace ProjectKey {

// When a file was written, how long it is and which file it is: each save replaces the file, so a
// save within one tick of a coarse clock (Windows') that DPAPI's padding leaves the length of still differs.
using FileVersion = std::tuple<std::filesystem::file_time_type, std::uintmax_t, uint64_t>;

// The file's version; none when it is missing.
inline std::optional<FileVersion> FileStamp(const std::string& utf8Path) {
  std::error_code error;
  auto written = std::filesystem::last_write_time(Path(utf8Path), error);
  if (error) return std::nullopt;
  auto size = std::filesystem::file_size(Path(utf8Path), error);
  if (error) return std::nullopt;
  uint64_t id = 0;
#ifdef _WIN32
  HANDLE file = CreateFileW(Path(utf8Path).c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, 0, nullptr);
  BY_HANDLE_FILE_INFORMATION info{};
  if (file != INVALID_HANDLE_VALUE) {
    if (GetFileInformationByHandle(file, &info)) id = (static_cast<uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
    CloseHandle(file);
  }
#else
  struct stat info;
  if (::stat(Path(utf8Path).c_str(), &info) == 0) id = info.st_ino;
#endif
  return FileVersion(written, size, id);
}

namespace LearningFile {
#ifdef _WIN32
inline constexpr char kHeader[] = "PK-DPAPI-1\n";

inline constexpr bool Enabled() { return true; }
#else
// Desktop entry points install their system key store before accessing user
// data. Standalone engine tools and other platforms use their native format.
inline constexpr char kHeader[] = "PK-AESGCM-1\n";
using Codec = bool (*)(bool encrypt, std::string_view input, std::string& output);
inline Codec codec = nullptr;
inline bool Enabled() { return codec != nullptr; }
#endif

// Only static translation keys leave the storage layer. Never log the user's
// file path, words or counters. Settings reset this before each report.
inline constexpr char kReadError[] = "無法讀取檔案。請確認存取權限，關閉占用檔案的程式後重試。";
#ifdef _WIN32
inline constexpr char kDecryptError[] = "無法解密，原檔已保留。請使用原電腦的 Windows 帳戶，或從備份還原。";
#else
inline constexpr char kDecryptError[] = "無法解密，原檔已保留。請解鎖原帳戶的鑰匙圈，或從備份還原。";
#endif
inline constexpr char kInvalidError[] = "檔案格式異常，原檔已保留。請確認版本或從備份還原。";
inline constexpr char kMigrationError[] = "加密轉換失敗，原檔仍為明文。請確認寫入權限及磁碟空間後重試。";
inline constexpr char kSaveError[] = "變更尚未儲存。請確認寫入權限及磁碟空間後重試。";
inline constexpr char kConflict[] = "詞庫已在其他視窗或輸入法中更新。請先複製變更，再重新開啟詞庫。";
inline thread_local const char* lastFailure = nullptr;
inline void (*notifyFailure)(const std::string&, const char*) = nullptr;

inline bool Fail(const std::string& path, const char* reason) {
  lastFailure = reason;
  if (notifyFailure) notifyFailure(path, reason);
  return false;
}

#ifdef _WIN32
struct Buffer {
  DATA_BLOB blob{};
  ~Buffer() {
    if (blob.pbData) {
      SecureZeroMemory(blob.pbData, blob.cbData);
      LocalFree(blob.pbData);
    }
  }
};

inline bool Protect(const std::string& path, std::string& text) {
  if (text.size() > MAXDWORD) return false;
  DATA_BLOB input{static_cast<DWORD>(text.size()), reinterpret_cast<BYTE*>(text.data())};
  Buffer output;
  if (!CryptProtectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output.blob))
    return false;
  return SavePrivateFile(path, [&](std::ostream& out) {
    out << kHeader;
    out.write(reinterpret_cast<const char*>(output.blob.pbData), output.blob.cbData);
  });
}

#else
inline bool Protect(const std::string& path, std::string& text) {
  std::string sealed;
  if (!codec || !codec(true, text, sealed)) return false;
  return SavePrivateFile(path, [&](std::ostream& out) { out << kHeader << sealed; });
}
#endif

enum class Format { History, Phrases, Statistics };

inline bool Read(const std::string& path, std::string& text, bool migrate, Format format = Format::History) {
  text.clear();
  std::error_code error;
  if (!std::filesystem::exists(Path(path), error)) return !error || Fail(path, kReadError);
  std::ifstream in(Path(path), std::ios::binary | std::ios::ate);
  const std::streamoff size = in.tellg();
  if (size < 0 || size > INT_MAX) return Fail(path, kReadError);
  std::string data(static_cast<size_t>(size), '\0');
  in.seekg(0);
  if (!in.read(data.data(), data.size())) return Fail(path, kReadError);
  in.close();
#ifndef _WIN32
  if (!Enabled()) {
    if (data.starts_with("PK-AESGCM-") || data.starts_with("PK-DPAPI-")) return Fail(path, kInvalidError);
    text = std::move(data);
    return true;
  }
#endif
  constexpr size_t offset = sizeof(kHeader) - 1;
  if (data.compare(0, offset, kHeader) != 0) {
    if (!data.empty() && (data.find('\0') != std::string::npos || (format == Format::History && data.find('\t') == std::string::npos) ||
                          (format == Format::Statistics && !data.starts_with("PK1 ")) ||
                          data.size() > INT_MAX ||
#ifdef _WIN32
                          !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data.data(), static_cast<int>(data.size()), nullptr, 0) ||
#endif
                          data.starts_with("PK-AESGCM-") || data.starts_with("PK-DPAPI-"))) return Fail(path, kInvalidError);
    // A previous migration may have failed. Require a successful load
    // before any save can replace nonempty legacy history.
    if (!migrate) return data.empty() || Fail(path, kMigrationError);
    if (!Protect(path, data)) return Fail(path, kMigrationError);
    text = std::move(data);
    return true;
  }
  if (data.size() == offset) return Fail(path, kInvalidError);
#ifdef _WIN32
  DATA_BLOB input{static_cast<DWORD>(data.size() - offset), reinterpret_cast<BYTE*>(data.data() + offset)};
  Buffer output;
  if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output.blob))
    return Fail(path, kDecryptError);
  if (output.blob.cbData) text.assign(reinterpret_cast<const char*>(output.blob.pbData), output.blob.cbData);
  return true;
#else
  return codec(false, std::string_view(data).substr(offset), text) || Fail(path, kDecryptError);
#endif
}

#ifndef _WIN32
inline constexpr const char* kLearningFiles[] = {"choices.txt", "personal.txt", "pinyin-choices.txt", "phrases.txt", "exclude-phrases.txt",
                    "japanese-phrases.txt", "japanese-exclude-phrases.txt", "typing-stats.txt"};

inline void Migrate(const std::filesystem::path& folder) {
  if (folder.empty()) return;
  for (auto name : kLearningFiles) {
    std::string text;
    const std::string_view file(name);
    Read(Utf8(folder / name), text, true, file.ends_with("phrases.txt") ? Format::Phrases :
         file == "typing-stats.txt" ? Format::Statistics : Format::History);
  }
}
#endif

// Held while a file is compared with what was read of it and replaced, so the processes that write
// the files of one folder take turns. A file, not a named mutex: on Windows an engine server runs
// in each of the user's sessions, and those do not share the Local\ names. False after a failure, reported.
class Lock {
 public:
  explicit Lock(const std::string& path) {
    constexpr std::chrono::milliseconds kWait{3000}, kRetry{10};
    auto folder = Path(path).parent_path();
    if (folder.empty()) folder = ".";
    if (CreatePrivateFolder(folder)) {
      const auto until = std::chrono::steady_clock::now() + kWait;
      while (!(held_ = take(folder)) && taken() && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(kRetry);
    }
    if (!held_) Fail(path, kSaveError);
  }
  Lock(const Lock&) = delete;
  Lock& operator=(const Lock&) = delete;
  explicit operator bool() const { return held_; }

#ifdef _WIN32
  ~Lock() { if (held_) CloseHandle(file_); }

 private:
  bool take(const std::filesystem::path& folder) {
    file_ = CreateFileW((folder / "learning.lock").c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_HIDDEN, nullptr);
    return file_ != INVALID_HANDLE_VALUE;
  }
  static bool taken() { return GetLastError() == ERROR_SHARING_VIOLATION; }
  HANDLE file_ = INVALID_HANDLE_VALUE;
#else
  ~Lock() { if (folder_ >= 0) close(folder_); }

 private:
  bool take(const std::filesystem::path& folder) {
    if (folder_ < 0) folder_ = open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    return folder_ >= 0 && flock(folder_, LOCK_EX | LOCK_NB) == 0;
  }
  static bool taken() { return errno == EWOULDBLOCK; }
  int folder_ = -1;
#endif
  bool held_ = false;
};

// A settings dialog may stay open while the input service appends a word.
inline bool UpdatePhrases(const std::string& path, const std::string& original, std::string replacement) {
  Lock lock(path);
  if (!lock) return false;
  std::string current;
  if (!Read(path, current, false, Format::Phrases)) return false;
  if (current != original) return Fail(path, kConflict);
  return Protect(path, replacement) || Fail(path, kSaveError);
}
}  // namespace LearningFile

using LearningInput = std::istringstream;
inline bool OpenLearningFile(const std::string& path, LearningInput& in) {
  std::string text;
  if (!LearningFile::Read(path, text, true)) return false;
  in.str(std::move(text));
  return true;
}

template <class Write>
bool SaveLearningFile(const std::string& path, Write write) {
#ifndef _WIN32
  if (!LearningFile::Enabled()) return SavePrivateFile(path, write);
#endif
  // Startup callers can continue learning in memory after a failed load.
  // Check the destination before replacing another account's data.
  std::string existing;
  if (!LearningFile::Read(path, existing, false)) return false;
  std::ostringstream out;
  write(out);
  if (!out) return LearningFile::Fail(path, LearningFile::kSaveError);
  auto text = out.str();
  return LearningFile::Protect(path, text) || LearningFile::Fail(path, LearningFile::kSaveError);
}
}  // namespace ProjectKey
