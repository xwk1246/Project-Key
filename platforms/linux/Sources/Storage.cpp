#include "common/LearningFile.h"
#include <libsecret/secret.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <memory>
#include <mutex>

namespace ProjectKey {
namespace {
using Byte = unsigned char;

// A single key is shared by Fcitx and both settings apps. Serialize initial
// creation across processes and never create a replacement during decryption.
bool Key(bool create, Byte* key) {
  static const SecretSchema schema = {"org.projectkey.Storage", SECRET_SCHEMA_NONE,
                                     {{"version", SECRET_SCHEMA_ATTRIBUTE_STRING}, {nullptr, SECRET_SCHEMA_ATTRIBUTE_STRING}}};
  const auto file = std::filesystem::path(g_get_user_runtime_dir()) / "projectkey-key.lock";
  struct Lock {
    int fd;
    ~Lock() { if (fd >= 0) close(fd); }
  } lock{open(file.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600)};
  if (lock.fd < 0 || flock(lock.fd, LOCK_EX) != 0) return false;
  GError* error = nullptr;
  char* password = secret_password_lookup_sync(&schema, nullptr, &error, "version", "1", nullptr);
  if (error) {
    g_error_free(error);
    return false;
  }
  if (password) {
    gsize size = 0;
    auto* decoded = g_base64_decode(password, &size);
    secret_password_free(password);
    if (size == 32) memcpy(key, decoded, size);
    OPENSSL_cleanse(decoded, size);
    g_free(decoded);
    return size == 32;
  }
  if (!create || RAND_priv_bytes(key, 32) != 1) return false;
  auto* encoded = g_base64_encode(key, 32);
  bool saved = secret_password_store_sync(&schema, SECRET_COLLECTION_DEFAULT, "Project Key", encoded,
                                          nullptr, &error, "version", "1", nullptr);
  OPENSSL_cleanse(encoded, strlen(encoded));
  g_free(encoded);
  g_clear_error(&error);
  return saved;
}

bool Transform(bool encrypt, std::string_view input, std::string& output) {
  static std::mutex mutex;
  static Byte key[32];
  static bool ready = false;
  std::lock_guard guard(mutex);
  if (!ready && !(ready = Key(encrypt, key))) return false;
  // CryptoKit combined format: 12-byte nonce, ciphertext, 16-byte tag.
  if ((!encrypt && input.size() < 28) || input.size() > INT_MAX - 28) return false;
  std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
  if (!ctx) return false;
  std::string buffer(input.size() + 28, '\0');
  auto* dst = reinterpret_cast<Byte*>(buffer.data());
  auto* src = reinterpret_cast<const Byte*>(input.data());
  if (encrypt && RAND_bytes(dst, 12) != 1) return false;
  if (EVP_CipherInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, key, encrypt ? dst : src, encrypt) != 1) return false;
  const int size = static_cast<int>(input.size()) - (encrypt ? 0 : 28);
  if (!encrypt && EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, 16, const_cast<Byte*>(src + 12 + size)) != 1) return false;
  int n = 0, last = 0;
  auto* body = dst + (encrypt ? 12 : 0);
  if (EVP_CipherUpdate(ctx.get(), body, &n, src + (encrypt ? 0 : 12), size) != 1 ||
      EVP_CipherFinal_ex(ctx.get(), body + n, &last) != 1 || n + last != size) return false;
  if (encrypt && EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, 16, body + size) != 1) return false;
  buffer.resize(size + (encrypt ? 28 : 0));
  output.swap(buffer);
  return true;
}
}  // namespace

void EnableStorage() { LearningFile::codec = Transform; }
}  // namespace ProjectKey
