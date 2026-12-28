#undef NDEBUG
#include <cassert>
#include <string>
#include <string_view>
#include <vector>
#include "CommitBatch.h"

int main() {
  using ProjectKey::CommitBatch;
  CommitBatch batch;
  auto expectEnqueue = [&](std::string_view text, bool expected = true) {
    bool queued = batch.enqueue(text);
    assert(queued == expected);
  };

  // 1. Unbatched enqueue returns false and leaves nothing pending.
  assert(!batch.pending());
  expectEnqueue("可以", false);
  assert(!batch.pending());

  // 2. Single enqueue inside begin/end emits clear then commit.
  {
    std::vector<std::string> log;
    batch.begin();
    expectEnqueue("可以");
    assert(batch.pending());
    assert(log.empty());
    batch.end([&] { log.push_back("clear"); }, [&](const std::string& s) { log.push_back("commit:" + s); });
    assert(!batch.pending());
    assert((log == std::vector<std::string>{"clear", "commit:可以"}));
  }

  // 3. Multiple enqueues inside begin/end coalesce into one clear and one commit.
  {
    std::vector<std::string> log;
    batch.begin();
    expectEnqueue("可以");
    expectEnqueue(" ");
    assert(log.empty());
    batch.end([&] { log.push_back("clear"); }, [&](const std::string& s) { log.push_back("commit:" + s); });
    assert(!batch.pending());
    assert((log == std::vector<std::string>{"clear", "commit:可以 "}));
  }

  // 4. Empty enqueue emits clear only.
  {
    std::vector<std::string> log;
    batch.begin();
    expectEnqueue("");
    assert(batch.pending());
    batch.end([&] { log.push_back("clear"); }, [&](const std::string& s) { log.push_back("commit:" + s); });
    assert(!batch.pending());
    assert((log == std::vector<std::string>{"clear"}));
  }

  // 5. Empty enqueue followed by non-empty emits clear and commit of the non-empty text.
  {
    std::vector<std::string> log;
    batch.begin();
    expectEnqueue("");
    expectEnqueue(" ");
    batch.end([&] { log.push_back("clear"); }, [&](const std::string& s) { log.push_back("commit:" + s); });
    assert(!batch.pending());
    assert((log == std::vector<std::string>{"clear", "commit: "}));
  }

  // 6. Mid-batch flush runs before subsequent enqueue.
  {
    std::vector<std::string> log;
    batch.begin();
    expectEnqueue("可以");
    batch.flush([&] { log.push_back("clear"); }, [&](const std::string& s) { log.push_back("commit:" + s); });
    assert(!batch.pending());
    assert((log == std::vector<std::string>{"clear", "commit:可以"}));
    expectEnqueue("1");
    batch.end([&] { log.push_back("clear"); }, [&](const std::string& s) { log.push_back("commit:" + s); });
    assert(!batch.pending());
    assert((log == std::vector<std::string>{"clear", "commit:可以", "clear", "commit:1"}));
  }

  // 7. Nested begin/end flushes only when the outermost batch ends.
  {
    std::vector<std::string> log;
    auto clear = [&] { log.push_back("clear"); };
    auto commit = [&](const std::string& s) { log.push_back("commit:" + s); };
    batch.begin();
    expectEnqueue("你");
    batch.begin();
    expectEnqueue("好");
    batch.end(clear, commit);
    assert(log.empty() && batch.pending());
    batch.end(clear, commit);
    assert(!batch.pending());
    assert((log == std::vector<std::string>{"clear", "commit:你好"}));
  }

  // 8. Re-entrancy inside commit callback sees pending() == false and depth_ == 0.
  {
    std::vector<std::string> log;
    bool nestedEnqueued = true;
    batch.begin();
    expectEnqueue("甲");
    batch.end([&] { log.push_back("clear"); }, [&](const std::string& s) {
      assert(!batch.pending());
      nestedEnqueued = batch.enqueue("乙");
      log.push_back("commit:" + s);
    });
    assert(!nestedEnqueued && !batch.pending());
    assert((log == std::vector<std::string>{"clear", "commit:甲"}));
  }
}
