#pragma once

#include <algorithm>
#include <limits>
#include <queue>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include "model/JapaneseContext.h"
#include "model/LatticeDecoder.h"
#include "model/SingleKanji.h"

namespace ProjectKey {

struct JapaneseCandidate {
  int64_t cost = 0;  // Mozc's lexical and connection costs along the path
  std::vector<Segment> segments;
};

// The cheapest paths over POS states, cheapest first, each spelling once and at most count of them.
// A forward Viterbi pass gives each state's cheapest prefix: paths ending at the same position with the
// same right ID have identical future costs. A backward A* search then takes suffixes in order of their
// cheapest completion, so the first path it finishes is the Viterbi path and later ones follow in cost order.
inline std::vector<JapaneseCandidate> JapanesePaths(const JapaneseContext& model, const Lattice& lattice,
                                                    const std::vector<Segment>& baseline, size_t count,
                                                    const std::vector<bool>& pinnedSegments = {}) {
  struct Arc {
    const LatticeNode* node;
    const std::string* word;
    JapaneseContext::Entry entry;
    int support;
  };
  if (!model.hasLexicalCosts() || !count) return {};
  std::vector<std::unordered_map<uint32_t, int64_t>> best(lattice.length + 1);
  std::vector<std::vector<Arc>> arcsInto(lattice.length + 1);
  best[0][0] = 0;
  std::vector<const Segment*> preferred(lattice.length);
  std::vector<const Segment*> pinnedAt(lattice.length);
  std::vector<bool> coveredByPinned(lattice.length);
  for (size_t i = 0; i < baseline.size(); ++i) {
    const auto& segment = baseline[i];
    preferred[segment.start] = &segment;
    if (i < pinnedSegments.size() && pinnedSegments[i]) {
      pinnedAt[segment.start] = &segment;
      for (size_t p = segment.start; p < segment.start + segment.length && p < lattice.length; ++p) {
        coveredByPinned[p] = true;
      }
    }
  }
  for (const auto& node : lattice.nodes) {
    size_t end = node.start + node.length;
    const Segment* pin = pinnedAt[node.start];
    bool exactPin = pin && pin->length == node.length;
    if (!exactPin) {
      if (node.overridden) continue;
      bool crosses = false;
      for (size_t p = node.start; p < end && p < lattice.length; ++p) {
        if (coveredByPinned[p]) {
          crosses = true;
          break;
        }
      }
      if (crosses) continue;
    }
    for (const auto& word : node.unigrams()) {
      if (exactPin) {
        if (word.value() != pin->text) continue;
      } else if (word.score() == SingleKanji::kManualScore) {
        break;
      }
      auto prior = preferred[node.start];
      int support = prior && prior->length == node.length && prior->text == word.value()
                        ? 80 * static_cast<int>(node.length) : 0;
      bool added = false;
      auto add = [&](JapaneseContext::Entry entry) {
        if (best[node.start].empty()) return;
        added = true;
        arcsInto[end].push_back({&node, &word.value(), entry, support});
        for (const auto& [right, before] : best[node.start]) {
          auto cost = before + model.edge(right, entry.left) + entry.lexical - support;
          auto it = best[end].find(entry.right);
          if (it == best[end].end() || cost < it->second) best[end][entry.right] = cost;
        }
      };
      if (node.punctuation) add({0, 0, 0, true});
      else {
        model.visit(node.reading, word.value(), add);
        if (exactPin && !added) add({0, 0, 0, true});
      }
    }
  }
  if (best.back().empty()) return {};

  struct Suffix {
    int64_t estimate, cost;  // the cheapest whole path through it, and its own cost
    size_t position;
    uint32_t right;
    int parent;  // the suffix it extends, an index into suffixes
    const Arc* arc;
  };
  std::vector<Suffix> suffixes;
  auto later = [&suffixes](int a, int b) { return suffixes[a].estimate > suffixes[b].estimate; };
  std::priority_queue<int, std::vector<int>, decltype(later)> open(later);
  for (const auto& [right, cost] : best.back()) {
    suffixes.push_back({cost + model.edge(right, 0), model.edge(right, 0), lattice.length, right, -1, nullptr});
    open.push(static_cast<int>(suffixes.size() - 1));
  }
  std::vector<JapaneseCandidate> result;
  std::unordered_set<std::string> spellings;
  // Bounds the search when many analyses share one spelling.
  for (size_t pops = 0; !open.empty() && result.size() < count && pops < 64 * count; ++pops) {
    int at = open.top();
    open.pop();
    Suffix suffix = suffixes[at];
    if (suffix.position == 0) {
      JapaneseCandidate candidate{suffix.cost, {}};
      std::string text;
      for (int i = at; suffixes[i].arc; i = suffixes[i].parent) {
        const auto& node = *suffixes[i].arc->node;
        candidate.segments.push_back({*suffixes[i].arc->word, node.reading, node.start, node.length});
        text += *suffixes[i].arc->word;
      }
      if (spellings.insert(text).second) result.push_back(std::move(candidate));
      continue;
    }
    for (const auto& arc : arcsInto[suffix.position]) {
      if (arc.entry.right != suffix.right) continue;
      for (const auto& [right, before] : best[arc.node->start]) {
        auto cost = suffix.cost + model.edge(right, arc.entry.left) + arc.entry.lexical - arc.support;
        suffixes.push_back({before + cost, cost, arc.node->start, right, at, &arc});
        open.push(static_cast<int>(suffixes.size() - 1));
      }
    }
  }
  return result;
}

}  // namespace ProjectKey
