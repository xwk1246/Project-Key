#pragma once

#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#include "model/CharModel.h"

// A sentence model (tools/lm-trainer/export.py's layout) of one layer, two wide, with zero
// weights but for the final bias and the token embedding: every position then predicts the same
// logits, the final bias times each token's embedding. `favored` gets `logit` (float16, 8 by default), the rest 0.
// A `follower` gets logit -1, but 5 right after `favored`: its final norm weight reads the token before.
// `favored` can be "[CLS]", the token a sentence starts with.
inline void WriteSentenceModel(const std::string& path, const std::vector<std::string>& characters, const char* favored, uint16_t logit = 0x4800,
                               const char* follower = nullptr) {
  const uint32_t embd = 2, context = 16, vocab = 5 + static_cast<uint32_t>(characters.size());
  std::ofstream out(path, std::ios::binary);
  out.write("PKSM0001", 8);
  for (uint32_t v : {vocab, 1u, 1u, embd, context}) out.write(reinterpret_cast<const char*>(&v), 4);
  std::vector<uint32_t> codePoints(5, 0);
  for (const std::string& c : characters) codePoints.push_back(ProjectKey::CharModel::CodePoints(c)[0]);
  out.write(reinterpret_cast<const char*>(codePoints.data()), codePoints.size() * 4);
  auto halves = [&](size_t count, uint16_t value = 0) {
    for (size_t i = 0; i < count; i++) out.write(reinterpret_cast<const char*>(&value), 2);
  };
  for (size_t v = 0; v < vocab; v++) {  // token embedding: [favored][0] = logit, the follower's (-1, -1)
    bool isFavored = favored && (v >= 5 ? characters[v - 5] : v == 2 ? "[CLS]" : "") == favored;
    bool isFollower = follower && v >= 5 && characters[v - 5] == follower;
    halves(1, isFavored ? logit : isFollower ? 0xBC00 : 0);
    halves(1, isFollower ? 0xBC00 : 0);
  }
  halves(context * embd);  // positions
  halves(2 * embd + embd * 3 * embd + 3 * embd + embd * embd + embd + 2 * embd + embd * 4 * embd + 4 * embd + 4 * embd * embd + embd);
  halves(1);                             // ln_f weight: 6 in the second dimension, which only `favored` sets apart
  halves(1, follower ? 0x4600 : 0);
  halves(1, favored ? 0x3C00 : 0);  // ln_f bias: 1 in the first dimension
  halves(embd - 1);
}
