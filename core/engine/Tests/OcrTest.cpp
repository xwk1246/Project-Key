#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "ocr/OcrModel.h"
#include "ocr/OcrPostProcess.h"
#include "ocr/OcrProtocol.h"
#include "ocr/OcrState.h"
#include "ocr/QrDecoder.h"

using namespace ProjectKey;
using namespace ProjectKey::Ocr;

namespace {

void TestCleanCjkSpaces() {
  assert(CleanCjkSpaces("你 好 世 界") == "你好世界");
  assert(CleanCjkSpaces("我 用 GitHub 管 理 專 案") == "我用 GitHub 管理專案");
  assert(CleanCjkSpaces("Hello world 123") == "Hello world 123");
  assert(CleanCjkSpaces("繁 體 ， 標 點 ！") == "繁體，標點！");
  assert(CleanCjkSpaces("日 本 語 の テ ス ト") == "日本語のテスト");
  // Intentional double space between CJK tokens is preserved as one space when separated by >1 space.
  assert(CleanCjkSpaces("甲  乙") == "甲  乙");
}

void TestGroupLinesAndOrdering() {
  std::vector<OcrBlock> blocks = {
      {"world", {0.30f, 0.50f, 0.20f, 0.10f, 0.99f}},
      {"測試", {0.25f, 0.105f, 0.10f, 0.10f, 0.98f}},
      {"Hello", {0.05f, 0.51f, 0.20f, 0.10f, 0.99f}},
      {"中文", {0.05f, 0.10f, 0.18f, 0.10f, 0.99f}},
  };
  auto lines = GroupLines(blocks);
  assert(lines.size() == 2);
  assert(lines[0] == "中文測試");
  assert(lines[1] == "Hello world");
}

void TestJoinLinesSmart() {
  assert(JoinLinesSmart({"這是第一行", "這是第二行"}) == "這是第一行這是第二行");
  assert(JoinLinesSmart({"Hello", "world"}) == "Hello world");
  assert(JoinLinesSmart({"recog-", "nition"}) == "recognition");
  assert(JoinLinesSmart({"Hello", "世界"}) == "Hello 世界");
  assert(JoinLinesSmart({"世界", "Hello"}) == "世界 Hello");
  assert(JoinLinesSmart({"a -", "b"}) == "a - b");  // space before hyphen is not word-break hyphenation
}

void TestSafeUrlParsing() {
  std::string url, host;
  assert(ParseSafeUrl("https://shottr.cc/new", url, host));
  assert(url == "https://shottr.cc/new");
  assert(host == "shottr.cc");

  assert(ParseSafeUrl("  HTTP://Example.COM:8080/path?q=1  ", url, host));
  assert(url == "http://Example.COM:8080/path?q=1");
  assert(host == "Example.COM");

  // Userinfo stripped from display host.
  assert(ParseSafeUrl("https://user:pass@evil.example/login", url, host));
  assert(host == "evil.example");

  // Unsafe schemes rejected.
  assert(!ParseSafeUrl("javascript:alert(1)", url, host));
  assert(!ParseSafeUrl("file:///etc/passwd", url, host));
  assert(!ParseSafeUrl("smb://server/share", url, host));
  assert(!ParseSafeUrl("https://example.com/a b", url, host));
  assert(!ParseSafeUrl("https://", url, host));
  assert(!ParseSafeUrl("not a url", url, host));
}

void TestBuildResultTextAndQr() {
  std::vector<OcrBlock> blocks = {
      {"你 好", {0.1f, 0.1f, 0.3f, 0.1f, 1.0f}},
      {"世 界", {0.1f, 0.3f, 0.3f, 0.1f, 1.0f}},
  };
  OcrResult textRes = BuildResult(blocks, {});
  assert(textRes.kind == OcrKind::kText);
  assert(textRes.lineCount == 2);
  assert(textRes.textWithBreaks == "你好\n世界");
  assert(textRes.textWithoutBreaks == "你好世界");
  assert(textRes.canToggleLineBreaks());
  assert(textRes.text(true) == "你好\n世界");
  assert(textRes.text(false) == "你好世界");
  assert(textRes.charCount == 5);  // 4 hanzi + 1 newline

  // QR code takes priority when enabled.
  std::vector<OcrBarcode> qr = {{"QR", "https://shottr.cc/"}};
  OcrResult qrRes = BuildResult(blocks, qr);
  assert(qrRes.kind == OcrKind::kBarcode);
  assert(qrRes.barcodeFormat == "QR");
  assert(qrRes.text(true) == "https://shottr.cc/");
  assert(qrRes.openableUrl == "https://shottr.cc/");
  assert(qrRes.openableHost == "shottr.cc");
  assert(!qrRes.canToggleLineBreaks());

  // With QR disabled, falls back to text blocks.
  OcrOptions noQr;
  noQr.detectQrCode = false;
  OcrResult fallback = BuildResult(blocks, qr, noQr);
  assert(fallback.kind == OcrKind::kText);
  assert(fallback.textWithBreaks == "你好\n世界");
}

void TestPreviewTruncation() {
  assert(FormatPreview("a\nb\nc\nd", 3, 100) == "a\nb\nc…");
  assert(FormatPreview("一二三四五六", 3, 4) == "一二三四…");
  assert(FormatPreview("短文", 3, 10) == "短文");
}

void TestSelectionAndSessionState() {
  SelectionRect r = SelectionRect::FromPoints(100, 200, 40, 120);
  assert(r.x == 40 && r.y == 120 && r.width == 60 && r.height == 80);
  assert(r.isValid());
  assert(!SelectionRect::FromPoints(10, 10, 15, 15).isValid());

  SelectionRect moved = r.movedBy(200, 200).clampedTo(0, 0, 250, 300);
  assert(moved.x == 190 && moved.y == 220 && moved.width == 60 && moved.height == 80);

  OcrSessionState state;
  assert(state.phase() == OcrPhase::kIdle);
  uint64_t g1 = state.beginCapture(true);
  assert(state.phase() == OcrPhase::kCapturing);
  assert(state.beginRecognize(g1, false));
  assert(state.phase() == OcrPhase::kRecognizing);

  // Starting a new capture invalidates g1.
  uint64_t g2 = state.beginCapture(true);
  assert(!state.complete(g1, BuildResultFromLines({"stale"}, {})));
  assert(state.beginRecognize(g2, true));  // Shift inverted keepLineBreaks -> false
  assert(!state.keepLineBreaks());
  assert(state.complete(g2, BuildResultFromLines({"第一行", "第二行"}, {})));
  assert(state.phase() == OcrPhase::kToast);
  assert(state.activeText() == "第一行第二行");

  auto toggled = state.toggleLineBreaks();
  assert(toggled && *toggled == "第一行\n第二行");
  assert(state.keepLineBreaks());

  state.dismissToast(g1);  // wrong generation ignored
  assert(state.phase() == OcrPhase::kToast);
  state.dismissToast(g2);
  assert(state.phase() == OcrPhase::kIdle);
}

void TestProtocolRoundTripAndBounds() {
  OcrIPC::Request req;
  req.width = 4;
  req.height = 3;
  req.stride = 16;
  req.format = OcrIPC::PixelFormat::kBgra8;
  req.detectQrCode = true;
  req.languages = {"zh-Hant", "en-US", "ja-JP"};
  req.pixels.assign(48, 0xAB);

  std::vector<uint8_t> wire;
  assert(OcrIPC::EncodeRequest(req, wire));
  OcrIPC::Request decodedReq;
  assert(OcrIPC::DecodeRequest(wire.data(), wire.size(), decodedReq));
  assert(decodedReq.width == 4 && decodedReq.height == 3 && decodedReq.stride == 16);
  assert(decodedReq.detectQrCode);
  assert(decodedReq.languages == req.languages);
  assert(decodedReq.pixels == req.pixels);

  // Truncation safety at every prefix length.
  for (size_t cut = 0; cut < wire.size(); cut++) {
    OcrIPC::Request truncated;
    assert(!OcrIPC::DecodeRequest(wire.data(), cut, truncated));
  }

  // Oversized image rejected.
  OcrIPC::Request huge = req;
  huge.width = OcrIPC::kMaxImageWidth + 1;
  assert(!OcrIPC::EncodeRequest(huge, wire));

  OcrIPC::Response resp;
  resp.status = OcrIPC::Status::kOk;
  resp.blocks = {{"測試", {0.1f, 0.2f, 0.3f, 0.05f, 0.95f}}};
  resp.barcodes = {{"QR", "https://shottr.cc/"}};
  assert(OcrIPC::EncodeResponse(resp, wire));

  OcrIPC::Response decodedResp;
  assert(OcrIPC::DecodeResponse(wire.data(), wire.size(), decodedResp));
  assert(decodedResp.status == OcrIPC::Status::kOk);
  assert(decodedResp.blocks.size() == 1 && decodedResp.blocks[0].text == "測試");
  assert(decodedResp.barcodes.size() == 1 && decodedResp.barcodes[0].payload == "https://shottr.cc/");

  for (size_t cut = 0; cut < wire.size(); cut++) {
    OcrIPC::Response truncated;
    assert(!OcrIPC::DecodeResponse(wire.data(), cut, truncated));
  }
}

void TestModelDiscovery() {
  namespace fs = std::filesystem;
  fs::path temp = fs::temp_directory_path() / "projectkey-ocr-test";
  std::error_code ec;
  fs::remove_all(temp, ec);

  assert(!OcrModel::IsInstalled(temp));

  // Incomplete newer release (missing platform runner) must be ignored.
  fs::path missingRunner = temp / OcrModel::kFolder / "2026-12-26";
  fs::create_directories(missingRunner, ec);
  std::ofstream(missingRunner / "models-version.txt") << "2026-12-26\n";
  std::ofstream(missingRunner / "det.onnx") << "x";
  std::ofstream(missingRunner / "rec.onnx") << "x";
  std::ofstream(missingRunner / "keys.txt") << "x";
  assert(!OcrModel::IsInstalled(temp));

  // Incomplete newer release (missing keys.txt) must be ignored.
  fs::path incomplete = temp / OcrModel::kFolder / "2026-12-25";
  fs::create_directories(incomplete, ec);
  std::ofstream(incomplete / "models-version.txt") << "2026-12-25\n";
  std::ofstream(incomplete / "det.onnx") << "x";
  std::ofstream(incomplete / "rec.onnx") << "x";
  assert(!OcrModel::IsInstalled(temp));

  // Complete older release must be selected over incomplete newer ones.
  fs::path complete = temp / OcrModel::kFolder / "2026-12-01";
  fs::create_directories(complete, ec);
  std::ofstream(complete / "models-version.txt") << "2026-12-01\n";
  for (const char* f : OcrModel::kRequiredFiles) {
    std::ofstream(complete / f) << "x";
  }
  assert(OcrModel::IsInstalled(temp));
  assert(OcrModel::FindInstalled(temp) == complete);

  // QR raw payload preservation (leading/trailing spaces and CRLF stay intact).
  OcrResult rawQr = BuildResult({}, {{"QR", " secret \r\nline2 "}});
  assert(rawQr.kind == OcrKind::kBarcode);
  assert(rawQr.textWithBreaks == " secret \r\nline2 ");
  assert(rawQr.textWithoutBreaks == " secret \r\nline2 ");
  assert(rawQr.openableUrl.empty());

  fs::remove_all(temp, ec);
}

void TestQrDecoderNormalAndInverted() {
  static constexpr const char* kMatrix[29] = {
      ".............................",
      ".............................",
      "..#######.#.##..##..#######..",
      "..#.....#.....#...#.#.....#..",
      "..#.###.#..#..#.#.#.#.###.#..",
      "..#.###.#.#...#..##.#.###.#..",
      "..#.###.#.###.#.###.#.###.#..",
      "..#.....#.####....#.#.....#..",
      "..#######.#.#.#.#.#.#######..",
      "..........#.#.##..#..........",
      "..#...#.###..#.#...#####..#..",
      "..###.....###..####...##.#...",
      "....###.##..#....########....",
      "..#.###..###..#.#..#....##...",
      ".....#..#...#..###.##..####..",
      "..######..#...#..#....#..#...",
      "....##.##....######.#####....",
      ".....#.#.##.##.#..#.###.##...",
      "..###.#.#.###.##..#######....",
      "..........###..####...#......",
      "..#######.###.....#.#.#......",
      "..#.....#.....#.#.#...#####..",
      "..#.###.#.####.##.#######.#..",
      "..#.###.#..##.#....###..###..",
      "..#.###.#..######.#.#..#.#...",
      "..#.....#..#.#.#.....#####...",
      "..#######.#.#.##.#..#...###..",
      ".............................",
      ".............................",
  };
  constexpr uint32_t kScale = 6;
  constexpr uint32_t kDim = 29 * kScale;
  std::vector<uint8_t> normal(kDim * kDim * 4u, 255);
  std::vector<uint8_t> inverted(kDim * kDim * 4u, 0);
  for (uint32_t r = 0; r < 29; r++) {
    for (uint32_t c = 0; c < 29; c++) {
      bool dark = kMatrix[r][c] == '#';
      uint8_t v = dark ? 0 : 255;
      uint8_t inv = dark ? 255 : 0;
      for (uint32_t dy = 0; dy < kScale; dy++) {
        for (uint32_t dx = 0; dx < kScale; dx++) {
          size_t idx = (static_cast<size_t>(r * kScale + dy) * kDim + (c * kScale + dx)) * 4u;
          normal[idx] = normal[idx + 1] = normal[idx + 2] = v;
          normal[idx + 3] = 255;
          inverted[idx] = inverted[idx + 1] = inverted[idx + 2] = inv;
          inverted[idx + 3] = 255;
        }
      }
    }
  }

  auto decoded = DecodeQrBgra(normal.data(), kDim, kDim, kDim * 4u);
  assert(decoded.size() == 1);
  assert(decoded[0].format == "QR");
  assert(decoded[0].payload == "https://shottr.cc/");

  auto decodedDark = DecodeQrRgba(inverted.data(), kDim, kDim, kDim * 4u);
  assert(decodedDark.size() == 1);
  assert(decodedDark[0].payload == "https://shottr.cc/");

  OcrResult res = BuildResult({}, decoded);
  assert(res.kind == OcrKind::kBarcode);
  assert(res.openableUrl == "https://shottr.cc/");
  assert(res.openableHost == "shottr.cc");
}

}  // namespace

int main() {
  TestCleanCjkSpaces();
  TestGroupLinesAndOrdering();
  TestJoinLinesSmart();
  TestSafeUrlParsing();
  TestBuildResultTextAndQr();
  TestPreviewTruncation();
  TestSelectionAndSessionState();
  TestProtocolRoundTripAndBounds();
  TestModelDiscovery();
  TestQrDecoderNormalAndInverted();
  std::puts("OcrTest passed.");
  return 0;
}
