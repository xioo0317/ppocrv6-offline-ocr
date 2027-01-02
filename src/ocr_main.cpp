// ocr - single-file offline OCR runner + APK bridge daemon.
//
// Everything (ONNX Runtime, OpenCV, the two ONNX weights and the dictionary)
// is linked into this single executable; no external files are required.
//
// Modes (no help text is printed):
//   ocr
//       Daemon mode. Connects to the Android APK's abstract-namespace socket
//       "@ocr_bridge" and stays resident waiting for commands. It does NOT
//       take a screenshot or run OCR until the APK sends CAPTURE.
//   ocr <image.png> [output.json]
//       One-shot file mode (no socket): OCR the given image and write JSON to
//       output.json (default /sdcard/ocr_result.json).
//   ocr --once [output.json]
//       One-shot capture mode (no socket): screencap -> OCR -> write JSON.
//   ocr --socket <name>
//       Override the abstract-namespace name (default: ocr_bridge).
//   ocr --no-autostart
//       Do not try to revive the APK service via `am start-foreground-service`
//       when the socket is unreachable (by default it is attempted at most
//       every 5 seconds).
//   ocr --rules <rules.json> [--source-image <image.png>]
//       Rule-driven auto-click loop (no socket): screencap -> OCR -> match
//       rules -> tap the center of the matched text box through
//       `sh -c "input tap <x> <y>"` (configurable via settings.tap_command),
//       repeating with settings.interval_ms / rule.wait_ms until
//       settings.max_tap successful taps (0 = unlimited) or SIGINT/SIGTERM.
//       --source-image OCRs a fixed image instead of capturing the screen
//       (useful for testing rules on the host).
//
// Bridge protocol (UTF-8, one line per message, '\n' terminated):
//   client -> APK : HELLO ocr/1
//   APK -> client : PING
//   client -> APK : PONG
//   APK -> client : CAPTURE
//   APK -> client : CAPTURE <image-path>      (OCR an image instead of screencap)
//   client -> APK : OK <compact single-line JSON>
//   client -> APK : ERR <single-line message>
// The JSON result is also written (pretty-printed) to /sdcard/ocr_result.json
// on a best-effort basis. If the socket closes, the daemon reconnects and
// keeps waiting; SIGINT/SIGTERM terminate it.
//
// When the socket cannot be reached, the daemon runs
//   /system/bin/am start-foreground-service \
//       -a com.ocr.bridge.action.START -n com.ocr.bridge/.BridgeService --user 0
// (falling back to `am startservice` on Android 7) at most once every 5
// seconds. That starts the APK's exported, headless foreground service
// directly, without launching any Activity or bringing the UI forward.
// Afterwards the normal connect retry loop picks the socket up. Disable with
// --no-autostart.
#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>

#include "ppocrv6/ocr.h"
#include "auto_click.h"

extern "C" {
extern const unsigned char g_ocr_det_onnx[];
extern const unsigned char g_ocr_det_onnx_end[];
extern const unsigned char g_ocr_rec_onnx[];
extern const unsigned char g_ocr_rec_onnx_end[];
extern const unsigned char g_ocr_dict_txt[];
extern const unsigned char g_ocr_dict_txt_end[];
}

namespace {

constexpr const char* kDefaultSocketName = "ocr_bridge";
constexpr const char* kHelloLine = "HELLO ocr/1";
constexpr const char* kDefaultOutput = "/sdcard/ocr_result.json";
constexpr const char* kBridgeServiceComponent = "com.ocr.bridge/.BridgeService";
constexpr const char* kBridgeStartAction = "com.ocr.bridge.action.START";
constexpr std::size_t kMaxCommandLine = 16 * 1024;

volatile sig_atomic_t g_stop = 0;

void handleStopSignal(int) { g_stop = 1; }

void installSignalHandlers() {
  struct sigaction action;
  std::memset(&action, 0, sizeof(action));
  action.sa_handler = handleStopSignal;
  ::sigemptyset(&action.sa_mask);
  action.sa_flags = 0;  // no SA_RESTART: interrupt blocking read()/nanosleep()
  ::sigaction(SIGINT, &action, nullptr);
  ::sigaction(SIGTERM, &action, nullptr);
  ::signal(SIGPIPE, SIG_IGN);
}

void sleepMs(int ms) {
  struct timespec request;
  request.tv_sec = ms / 1000;
  request.tv_nsec = static_cast<long>(ms % 1000) * 1000000L;
  while (!g_stop && ::nanosleep(&request, &request) < 0 && errno == EINTR) {
  }
}

std::string trim(const std::string& input) {
  std::size_t begin = 0;
  std::size_t end = input.size();
  auto isSpace = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
  while (begin < end && isSpace(static_cast<unsigned char>(input[begin]))) ++begin;
  while (end > begin && isSpace(static_cast<unsigned char>(input[end - 1]))) --end;
  return input.substr(begin, end - begin);
}

std::string oneLine(const std::string& input) {
  std::string out = input;
  for (char& c : out) {
    if (c == '\n' || c == '\r') c = ' ';
  }
  return out;
}

std::vector<unsigned char> captureScreen() {
  const char* command = nullptr;
  if (::access("/system/bin/screencap", X_OK) == 0) {
    command = "/system/bin/screencap -p";
  } else if (::access("/vendor/bin/screencap", X_OK) == 0) {
    command = "/vendor/bin/screencap -p";
  } else {
    command = "screencap -p";
  }

  FILE* pipe = ::popen(command, "r");
  if (pipe == nullptr) {
    throw std::runtime_error("cannot start screencap");
  }
  std::vector<unsigned char> png;
  unsigned char buffer[65536];
  size_t got = 0;
  while ((got = std::fread(buffer, 1, sizeof(buffer), pipe)) > 0) {
    png.insert(png.end(), buffer, buffer + got);
  }
  const int status = ::pclose(pipe);
  if (status != 0) {
    throw std::runtime_error("screencap failed with status " + std::to_string(status));
  }
  if (png.empty()) {
    throw std::runtime_error("screencap produced no data");
  }
  return png;
}

void readFileBytes(const std::string& path, std::vector<unsigned char>* out) {
  std::ifstream file(path, std::ios::binary);
  if (!file) throw std::runtime_error("cannot open image: " + path);
  out->assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
  if (out->empty()) throw std::runtime_error("empty image: " + path);
}

void writeTextFile(const std::string& path, const std::string& text) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) throw std::runtime_error("cannot write result: " + path);
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  out.flush();
  if (!out.good()) throw std::runtime_error("cannot write result: " + path);
}

std::string jsonEscape(const std::string& input) {
  std::string out;
  out.reserve(input.size() + 8);
  for (unsigned char c : input) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  return out;
}

struct OcrOutcome {
  std::string label;
  int width = 0;
  int height = 0;
  double elapse_ms = 0.0;
  std::vector<ppocrv6::OcrItem> items;
};

// Builds the result JSON. pretty=false yields a single line usable as a
// protocol response ("OK <json>\n"); pretty=true matches the file format.
std::string buildResultJson(const OcrOutcome& outcome, bool pretty) {
  const std::string body = ppocrv6::OcrEngine::toJson(outcome.items, pretty);
  const std::size_t pos = body.find("\"results\"");
  if (pos == std::string::npos) {
    throw std::runtime_error("unexpected JSON layout");
  }

  std::ostringstream out;
  out.precision(1);
  out << std::fixed;
  if (pretty) {
    out << "{\n  \"image\": \"" << jsonEscape(outcome.label) << "\",\n  ";
    out << "\"width\": " << outcome.width << ",\n  ";
    out << "\"height\": " << outcome.height << ",\n  ";
    out << "\"elapse_ms\": " << outcome.elapse_ms << ",\n  ";
    out << "\"count\": " << outcome.items.size() << ",\n  ";
    out << body.substr(pos);
  } else {
    out << "{\"image\":\"" << jsonEscape(outcome.label) << "\",\"width\":" << outcome.width
        << ",\"height\":" << outcome.height << ",\"elapse_ms\":" << outcome.elapse_ms
        << ",\"count\":" << outcome.items.size() << "," << body.substr(pos);
  }
  return out.str();
}

class OcrRunner {
 public:
  OcrOutcome run(const std::vector<unsigned char>& encoded, const std::string& label) {
    if (encoded.empty()) throw std::runtime_error("empty image data");
    const cv::Mat image = cv::imdecode(encoded, cv::IMREAD_COLOR);
    if (image.empty()) throw std::runtime_error("cannot decode image: " + label);
    ensureEngine();

    OcrOutcome outcome;
    outcome.label = label;
    outcome.width = image.cols;
    outcome.height = image.rows;
    const auto start = std::chrono::steady_clock::now();
    outcome.items = engine_->run(image);
    outcome.elapse_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
            .count();
    return outcome;
  }

 private:
  void ensureEngine() {
    if (engine_) return;
    ppocrv6::OcrOptions options;
    options.det_model_data = g_ocr_det_onnx;
    options.det_model_size = static_cast<std::size_t>(g_ocr_det_onnx_end - g_ocr_det_onnx);
    options.rec_model_data = g_ocr_rec_onnx;
    options.rec_model_size = static_cast<std::size_t>(g_ocr_rec_onnx_end - g_ocr_rec_onnx);
    options.dict_data = reinterpret_cast<const char*>(g_ocr_dict_txt);
    options.dict_size = static_cast<std::size_t>(g_ocr_dict_txt_end - g_ocr_dict_txt);
    engine_.reset(new ppocrv6::OcrEngine(options));
  }

  std::unique_ptr<ppocrv6::OcrEngine> engine_;
};

// Newline-delimited reader for protocol commands.
class LineReader {
 public:
  explicit LineReader(int fd) : fd_(fd) {}

  // 1 = line read, 0 = EOF/stop, -1 = read error, -2 = line too long.
  int readLine(std::string* line) {
    for (;;) {
      const std::size_t newline = buffer_.find('\n');
      if (newline != std::string::npos) {
        *line = buffer_.substr(0, newline);
        buffer_.erase(0, newline + 1);
        if (!line->empty() && (*line)[line->size() - 1] == '\r') line->pop_back();
        return 1;
      }
      if (buffer_.size() > kMaxCommandLine) return -2;
      char chunk[1024];
      const ssize_t n = ::read(fd_, chunk, sizeof(chunk));
      if (n > 0) {
        buffer_.append(chunk, static_cast<std::size_t>(n));
        continue;
      }
      if (n == 0) {
        if (!buffer_.empty()) {
          *line = buffer_;
          buffer_.clear();
          return 1;  // tolerate a final line without '\n'
        }
        return 0;
      }
      if (errno == EINTR) {
        if (g_stop) return 0;
        continue;
      }
      return -1;
    }
  }

 private:
  int fd_;
  std::string buffer_;
};

int connectBridge(const std::string& name) {
  if (name.empty() || name.size() > sizeof(sockaddr_un::sun_path) - 2) {
    errno = EINVAL;
    return -1;
  }
  const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return -1;

  sockaddr_un addr;
  std::memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  addr.sun_path[0] = '\0';  // Linux abstract namespace
  std::memcpy(addr.sun_path + 1, name.data(), name.size());
  const socklen_t len = static_cast<socklen_t>(
      offsetof(struct sockaddr_un, sun_path) + 1 + name.size());

  int rc;
  do {
    rc = ::connect(fd, reinterpret_cast<const struct sockaddr*>(&addr), len);
  } while (rc < 0 && errno == EINTR && !g_stop);
  if (rc < 0) {
    const int err = errno;
    ::close(fd);
    errno = err;
    return -1;
  }
  return fd;
}

bool writeAll(int fd, const char* data, std::size_t size) {
  std::size_t offset = 0;
  while (offset < size) {
    const ssize_t n = ::send(fd, data + offset, size - offset, MSG_NOSIGNAL);
    if (n > 0) {
      offset += static_cast<std::size_t>(n);
      continue;
    }
    if (n < 0 && errno == EINTR && !g_stop) continue;
    return false;
  }
  return true;
}

bool sendLine(int fd, const std::string& line) {
  return writeAll(fd, line.data(), line.size()) && writeAll(fd, "\n", 1);
}

OcrOutcome runCaptureOrFile(OcrRunner* runner, const std::string& image_path) {
  std::vector<unsigned char> bytes;
  std::string label;
  if (image_path.empty()) {
    bytes = captureScreen();
    label = "screencap";
  } else {
    readFileBytes(image_path, &bytes);
    label = image_path;
  }
  return runner->run(bytes, label);
}

// Runs `am <args...>` in a child process with stdio redirected to /dev/null.
// Only possible on Android (where /system/bin/am exists); returns true when
// the command exits with status 0.
bool runAm(const char* const* argv) {
  if (::access("/system/bin/am", X_OK) != 0) return false;
  const pid_t pid = ::fork();
  if (pid < 0) return false;
  if (pid == 0) {
    const int devnull = ::open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      ::dup2(devnull, STDIN_FILENO);
      ::dup2(devnull, STDOUT_FILENO);
      ::dup2(devnull, STDERR_FILENO);
      if (devnull > STDERR_FILENO) ::close(devnull);
    }
    ::setenv("ANDROID_ROOT", "/system", 1);
    ::setenv("ANDROID_DATA", "/data", 1);
    ::execv("/system/bin/am", const_cast<char* const*>(argv));
    ::_exit(127);
  }
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR) return false;
    if (g_stop) break;
  }
  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

// Starts the APK's exported headless foreground service directly through the
// activity manager. No Activity is launched, so the UI is not brought forward
// and no transparent-activity trampoline is needed. On Android 8+ the
// foreground-service flavour is required for background starts; Android 7
// only has `am startservice`, so it is used as a fallback.
bool launchBridgeService() {
  const char* foreground[] = {
      "am", "start-foreground-service", "-a", kBridgeStartAction, "-n",
      kBridgeServiceComponent, "--user", "0", nullptr};
  if (runAm(foreground)) return true;
  const char* background[] = {
      "am", "startservice", "-a", kBridgeStartAction, "-n",
      kBridgeServiceComponent, "--user", "0", nullptr};
  return runAm(background);
}

int runDaemon(const std::string& socket_name, bool auto_start) {
  installSignalHandlers();
  OcrRunner runner;
  bool waiting_reported = false;
  bool launch_attempted = false;
  std::chrono::steady_clock::time_point last_launch;

  while (!g_stop) {
    const int fd = connectBridge(socket_name);
    if (fd < 0) {
      if (!waiting_reported) {
        std::fprintf(stderr, "ocr: waiting for APK bridge @%s\n", socket_name.c_str());
        waiting_reported = true;
      }
      if (auto_start) {
        const auto now = std::chrono::steady_clock::now();
        const auto since_last =
            std::chrono::duration_cast<std::chrono::milliseconds>(now - last_launch).count();
        if (!launch_attempted || since_last >= 5000) {
          launch_attempted = true;
          last_launch = now;
          if (launchBridgeService()) {
            sleepMs(400);  // give the APK a moment to create the socket
            continue;
          }
        }
      }
      sleepMs(1000);
      continue;
    }

    waiting_reported = false;
    launch_attempted = false;
    if (!sendLine(fd, kHelloLine)) {
      ::close(fd);
      sleepMs(500);
      continue;
    }

    LineReader reader(fd);
    bool alive = true;
    while (alive && !g_stop) {
      std::string raw;
      const int rc = reader.readLine(&raw);
      if (rc <= 0) break;

      const std::string command = trim(raw);
      if (command.empty()) continue;

      if (command == "PING") {
        alive = sendLine(fd, "PONG");
      } else if (command == "CAPTURE" || command.rfind("CAPTURE ", 0) == 0) {
        const std::string image_path =
            command.size() > 8 ? trim(command.substr(8)) : std::string();
        std::string response;
        try {
          const OcrOutcome outcome = runCaptureOrFile(&runner, image_path);
          const std::string compact = buildResultJson(outcome, false);
          try {
            writeTextFile(kDefaultOutput, buildResultJson(outcome, true));
          } catch (const std::exception& error) {
            std::fprintf(stderr, "ocr: warning: %s\n", error.what());
          }
          response = "OK " + compact + "\n";
        } catch (const std::exception& error) {
          response = "ERR " + oneLine(error.what()) + "\n";
        }
        alive = writeAll(fd, response.data(), response.size());
      } else {
        alive = sendLine(fd, "ERR unknown command");
      }
    }

    ::close(fd);
    if (!g_stop) sleepMs(1000);
  }
  return 0;
}

std::vector<autoclick::Item> toRuleItems(const std::vector<ppocrv6::OcrItem>& items) {
  std::vector<autoclick::Item> converted;
  converted.reserve(items.size());
  for (const ppocrv6::OcrItem& item : items) {
    autoclick::Item out;
    out.text = item.text;
    out.score = item.score;
    for (std::size_t i = 0; i < 4; ++i) {
      out.box[i].x = item.box[i].x;
      out.box[i].y = item.box[i].y;
    }
    converted.push_back(std::move(out));
  }
  return converted;
}

// Applies a rule file in a standalone loop: screencap -> OCR -> match ->
// tap the center of the matched box via the configured shell command. The
// rules file is the only input, so the APK does not need to change.
int runAutoClick(const std::string& rules_path, const std::string& source_image) {
  installSignalHandlers();
  autoclick::RuleSet rules;
  std::string error;
  if (!rules.loadFile(rules_path, &error)) {
    std::fprintf(stderr, "ocr: %s\n", error.c_str());
    return 1;
  }
  const autoclick::Settings& settings = rules.settings();
  std::fprintf(stderr,
               "ocr: auto-click rules=%s count=%zu interval_ms=%d max_tap=%d tap_command=\"%s\"\n",
               rules_path.c_str(), rules.rules().size(), settings.interval_ms, settings.max_tap,
               settings.tap_command.c_str());
  if (!source_image.empty()) {
    std::fprintf(stderr, "ocr: auto-click source image=%s\n", source_image.c_str());
  }

  OcrRunner runner;
  int taps = 0;
  int scans = 0;
  int scan_failures = 0;
  int tap_failures = 0;
  const int retry_ms = settings.interval_ms > 0 ? settings.interval_ms : 500;

  while (!g_stop) {
    if (settings.max_tap > 0 && taps >= settings.max_tap) break;

    OcrOutcome outcome;
    try {
      outcome = runCaptureOrFile(&runner, source_image);
    } catch (const std::exception& e) {
      std::fprintf(stderr, "ocr: capture/ocr failed: %s\n", e.what());
      if (++scan_failures >= 5) {
        std::fprintf(stderr, "ocr: giving up after %d consecutive capture/ocr failures\n",
                     scan_failures);
        return 1;
      }
      sleepMs(retry_ms);
      continue;
    }
    scan_failures = 0;
    ++scans;

    try {
      writeTextFile(kDefaultOutput, buildResultJson(outcome, true));
    } catch (const std::exception& e) {
      std::fprintf(stderr, "ocr: warning: %s\n", e.what());
    }

    autoclick::Click click;
    if (!rules.match(toRuleItems(outcome.items), &click)) {
      sleepMs(settings.interval_ms);
      continue;
    }

    const std::string command = rules.buildTapCommand(click.x, click.y);
    std::string tap_error;
    if (autoclick::runShellCommand(command, &tap_error) != 0) {
      std::fprintf(stderr, "ocr: tap failed rule=\"%s\" text=\"%s\" center=(%d,%d) cmd=\"%s\": %s\n",
                   click.rule_name.c_str(), click.text.c_str(), click.x, click.y,
                   command.c_str(), tap_error.c_str());
      if (++tap_failures >= 5) {
        std::fprintf(stderr, "ocr: giving up after %d consecutive tap failures\n", tap_failures);
        return 1;
      }
      sleepMs(settings.interval_ms);
      continue;
    }
    tap_failures = 0;
    ++taps;
    if (settings.max_tap > 0) {
      std::fprintf(stderr,
                   "ocr: tap %d/%d rule=\"%s\" text=\"%s\" score=%.3f center=(%d,%d) cmd=\"%s\"\n",
                   taps, settings.max_tap, click.rule_name.c_str(), click.text.c_str(),
                   click.score, click.x, click.y, command.c_str());
    } else {
      std::fprintf(stderr,
                   "ocr: tap %d rule=\"%s\" text=\"%s\" score=%.3f center=(%d,%d) cmd=\"%s\"\n",
                   taps, click.rule_name.c_str(), click.text.c_str(), click.score, click.x,
                   click.y, command.c_str());
    }
    sleepMs(click.wait_ms);
  }
  std::fprintf(stderr, "ocr: auto-click stopped, taps=%d scans=%d\n", taps, scans);
  return 0;
}

int runOnce(OcrRunner* runner, const std::string& output_path) {
  try {
    const OcrOutcome outcome = runCaptureOrFile(runner, std::string());
    writeTextFile(output_path, buildResultJson(outcome, true));
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "ocr: %s\n", error.what());
    return 1;
  }
}

int runFile(OcrRunner* runner, const std::string& input_path,
            const std::string& output_path) {
  try {
    const OcrOutcome outcome = runCaptureOrFile(runner, input_path);
    writeTextFile(output_path, buildResultJson(outcome, true));
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "ocr: %s\n", error.what());
    return 1;
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::string socket_name = kDefaultSocketName;
  bool once = false;
  bool auto_start = true;
  std::string rules_path;
  std::string source_image;
  std::vector<std::string> positional;

  for (int i = 1; i < argc; ++i) {
    const std::string arg = (argv[i] != nullptr) ? argv[i] : "";
    if (arg == "--once") {
      once = true;
    } else if (arg == "--socket") {
      if (i + 1 < argc && argv[i + 1] != nullptr && argv[i + 1][0] != '\0') {
        socket_name = argv[++i];
      }
    } else if (arg == "--no-autostart") {
      auto_start = false;
    } else if (arg == "--rules") {
      if (i + 1 >= argc || argv[i + 1] == nullptr || argv[i + 1][0] == '\0') {
        std::fprintf(stderr, "ocr: --rules requires a path\n");
        return 2;
      }
      rules_path = argv[++i];
    } else if (arg == "--source-image") {
      if (i + 1 >= argc || argv[i + 1] == nullptr || argv[i + 1][0] == '\0') {
        std::fprintf(stderr, "ocr: --source-image requires a path\n");
        return 2;
      }
      source_image = argv[++i];
    } else if (arg.empty() || arg[0] == '-') {
      continue;  // no help/usage output
    } else {
      positional.push_back(arg);
    }
  }

  if (!rules_path.empty()) {
    return runAutoClick(rules_path, source_image);
  }
  if (once) {
    OcrRunner runner;
    const std::string output_path = positional.empty() ? kDefaultOutput : positional[0];
    return runOnce(&runner, output_path);
  }
  if (!positional.empty()) {
    OcrRunner runner;
    const std::string output_path =
        positional.size() > 1 ? positional[1] : kDefaultOutput;
    return runFile(&runner, positional[0], output_path);
  }
  return runDaemon(socket_name, auto_start);
}
