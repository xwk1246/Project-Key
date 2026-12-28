#pragma once

#include "controller/Environment.h"

namespace ProjectKey {

// The file read again when it changed since `known` (Environment::personalStamp and the like); true
// when it was. The reranks in the background, which read the model, stop first.
template <class Model>
inline bool ReloadLearningFile(const std::shared_ptr<Model>& model, const std::string& path,
                               std::optional<FileVersion>& known, bool& dirty,
                               RefineCoordinator* refines = nullptr) {
  if (!model || path.empty()) return false;
  auto stamp = FileStamp(path);
  if (stamp == known) return false;
  known = stamp;
  if (refines) refines->cancelAndWait();
  if (!model->load(path)) return false;
  dirty = false;
  return true;
}

// Both models rewrite their entire file. Coalesce rapid changes independently,
// but always flush on deactivation, explicit deletion and forgetting a choice.
// A file changed elsewhere since it was read is read again instead, so the edit is not written over; true then.
template <class Model>
inline bool SaveLearning(const std::shared_ptr<Model>& model, const std::string& path, bool& dirty,
                         std::chrono::steady_clock::time_point& saved, bool force,
                         std::optional<FileVersion>& known,
                         std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now(),
                         RefineCoordinator* refines = nullptr) {
  if (!dirty || !model || path.empty()) return false;
  if (!force && saved != std::chrono::steady_clock::time_point{} && now - saved < std::chrono::seconds(5)) return false;
  saved = now;
  LearningFile::Lock lock(path);
  if (!lock) return false;
  if (ReloadLearningFile(model, path, known, dirty, refines)) return true;
  if (model->save(path)) dirty = false;
  known = FileStamp(path);
  return false;
}

inline void SavePersonal(Environment& env, bool force) {
  SaveLearning(env.personal, env.personalPath, env.personalDirty, env.personalSaved, force, env.personalStamp,
               std::chrono::steady_clock::now(), env.refines.get());
}

inline void SaveUserChoices(Environment& env, bool force) {
  if (SaveLearning(env.userChoices, env.userChoicesPath, env.userChoicesDirty, env.userChoicesSaved, force, env.userChoicesStamp,
                   std::chrono::steady_clock::now(), env.refines.get())) {
    ClearRecentChoices(env);
  }
  std::string pinyinPath = !env.pinyinUserChoicesPath.empty() ? env.pinyinUserChoicesPath : PinyinUserChoicesPath(env);
  if (SaveLearning(env.pinyinUserChoices, pinyinPath, env.pinyinUserChoicesDirty, env.pinyinUserChoicesSaved, force, env.pinyinUserChoicesStamp,
                   std::chrono::steady_clock::now(), env.refines.get()) && env.pinyinUserModel) {
    *env.pinyinUserModel = *NewUserModel();
  }
}

}  // namespace ProjectKey
