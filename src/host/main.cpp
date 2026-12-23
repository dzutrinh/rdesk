// rdesk-host: shares this machine's primary screen and accepts remote input.
// Command-line front end for HostServer (the rdesk GUI app uses it too).
#ifdef _WIN32
#include <windows.h>
#endif

#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "common/net.h"
#include "common/secure.h"
#include "host/host_server.h"

using namespace rd;

namespace {

void usage() {
  std::printf(
      "usage: rdesk-host [--port N] [--password P] [--fps N] [--view-only] [--no-clipboard]\n"
      "                  [--no-files] [--files-dir DIR] [--paste-limit MB] [--no-announce]\n"
      "                  [--codec h264|jpeg] [--bitrate KBPS] [--encoder NAME] [--quality 1-100]\n"
      "  If --password is omitted, a random 8-character one is generated and printed.\n"
      "  --encoder forces an FFmpeg H.264 encoder (h264_nvenc, h264_qsv, h264_amf,\n"
      "  h264_mf, libx264; on macOS h264_videotoolbox, libx264); by default the first\n"
      "  one that works is used.\n"
      "  --quality applies to --codec jpeg only.\n"
      "  Files dropped on the viewer are saved to --files-dir (default: Downloads/rdesk).\n"
      "  --paste-limit, on macOS: files copied on the viewer's computer are downloaded at once,\n"
      "  to be pasted here, if they aren't larger than this together (default: 200).\n"
      "  Other computers on the network can list this one (name and address);\n"
      "  --no-announce hides it from them.\n");
}

bool parseArgs(int argc, char** argv, HostConfig& o) {
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
    const char* v = nullptr;
    if (a == "--port" && (v = next())) o.port = static_cast<uint16_t>(std::atoi(v));
    else if (a == "--password" && (v = next())) o.password = v;
    else if (a == "--fps" && (v = next())) o.fps = std::atoi(v);
    else if (a == "--quality" && (v = next())) o.quality = std::atoi(v);
    else if (a == "--view-only") o.viewOnly = true;
    else if (a == "--no-clipboard") o.clipboard = false;
    else if (a == "--no-files") o.files = false;
    else if (a == "--no-announce") o.announce = false;
    else if (a == "--files-dir" && (v = next())) o.filesDir = v;
    else if (a == "--paste-limit" && (v = next())) o.pasteLimit = std::strtoull(v, nullptr, 10) * 1'000'000;
    else if (a == "--bitrate" && (v = next())) o.bitrateKbps = std::atoi(v);
    else if (a == "--encoder" && (v = next())) o.encoder = v;
    else if (a == "--codec" && (v = next()) && (std::string(v) == "h264" || std::string(v) == "jpeg"))
      o.codec = std::string(v) == "h264" ? Codec::H264 : Codec::Jpeg;
    else { usage(); return false; }
  }
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  HostConfig cfg;
  cfg.logStats = true;
  if (!parseArgs(argc, argv, cfg)) return 1;
  if (!cryptoInit()) { std::fprintf(stderr, "libsodium init failed\n"); return 1; }
  if (!netInit()) { std::fprintf(stderr, "network init failed\n"); return 1; }
  if (cfg.password.empty()) cfg.password = randomPassword();

#ifdef _WIN32
  // Work in physical pixels so capture size and mouse mapping agree.
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
#endif
  setvbuf(stdout, nullptr, _IONBF, 0);

  HostServer server([](const std::string& line) { std::printf("%s\n", line.c_str()); });
  std::string err;
  if (!server.start(cfg, err)) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
  std::printf("password: %s\n", cfg.password.c_str());
  std::string ip = localIPv4();
  if (!ip.empty()) std::printf("viewers connect to: %s\n", ip.c_str());

  for (;;) std::this_thread::sleep_for(std::chrono::hours(1));  // Ctrl+C to quit
}
