// ocr - single-file offline OCR runner + APK bridge daemon.
//
// Everything (ONNX Runtime, OpenCV, the two ONNX weights and the dictionary)
// is linked into this single executable; no external files are required.
//
// The program takes NO command-line arguments. It always runs as a daemon:
// connects to the Android APK's abstract-namespace socket "@ocr_bridge" and
// stays resident waiting for commands. It does NOT take a screenshot or run
// OCR until the APK sends CAPTURE or AUTOCLICK.
//
// Bridge protocol (UTF-8, one line per message, '\n' terminated):
//   client -> APK : HELLO ocr/1
//   APK -> client : PING
//   client -> APK : PONG
//   APK -> client : CAPTURE
//   APK -> client : CAPTURE <image-path>      (OCR an image instead of screencap)
//   APK -> client : AUTOCLICK [rules-path]    (start rule-driven auto click)
//   APK -> client : AUTOCLICK STOP            (stop the auto-click loop)
//   client -> APK : OK <compact single-line JSON>
//   client -> APK : ERR <single-line message>
//   client -> APK : EVENT <compact single-line JSON>  (async auto-click updates)
//
// The rules file lives in the APK's private directory and is read by this
// root-side program:
//   /data/user/0/com.ocr.bridge/files/rules.json
// (falling back to /data/data/com.ocr.bridge/files/rules.json). It is reloaded
// on every AUTOCLICK start, so edits saved by the APK take effect immediately.
// An explicit path may optionally follow AUTOCLICK (used by tests).
//
// The CAPTURE JSON result is also written (pretty-printed) to
// /sdcard/ocr_result.json on a best-effort basis. If the socket closes, the
// daemon stops any running auto-click loop, reconnects and keeps waiting;
// SIGINT/SIGTERM terminate it.
//
// When the socket cannot be reached, the daemon runs
//   /system/bin/am start-foreground-service \
//       -a com.ocr.bridge.action.START -n com.ocr.bridge/.BridgeService --user 0
// (falling back to `am startservice` on Android 7) at most once every 5
// seconds. That starts the APK's exported, headless foreground service
// directly, without launching any Activity or bringing the UI forward.
// Afterwards the normal connect retry loop picks the socket up.
#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>

#include "auto_click.h"
#include "ppocrv6/ocr.h"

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
constexpr const char* kRulesFilePrivate = "/data/user/0/com.ocr.bridge/files/rules.json";
constexpr const char* kRulesFileLegacy = "/data/data/com.ocr.bridge/files/rules.json";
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

// Serializes capture + OCR between the CAPTURE command handler and the
// auto-click worker thread (both may run at the same time).
std::mutex g_capture_mutex;

OcrOutcome runCaptureOrFile(OcrRunner* runner, const std::string& image_path) {
  std::lock_guard<std::mutex> capture_lock(g_capture_mutex);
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

// Runs the rule-driven auto-click loop on a worker thread so that PING,
// CAPTURE and AUTOCLICK STOP remain responsive while it is active. Every
// state change is pushed to the APK as an "EVENT <json>" line.
class AutoClickManager {
 public:
  using EventSender = std::function<bool(const std::string&)>;

  AutoClickManager(OcrRunner* runner, std::string default_path)
      : runner_(runner), default_path_(std::move(default_path)) {}

  ~AutoClickManager() { stop(); }

  void setSender(EventSender sender) {
    std::lock_guard<std::mutex> lock(mutex_);
    sender_ = std::move(sender);
  }

  void clearSender() {
    std::lock_guard<std::mutex> lock(mutex_);
    sender_ = nullptr;
  }

  bool running() const { return running_.load(); }
  int taps() const { return taps_.load(); }
  int scans() const { return scans_.load(); }

  bool start(const std::string& requested_path, std::string* info_json, std::string* error) {
    if (running_.load()) {
      if (error != nullptr) *error = "auto-click already running";
      return false;
    }
    // Reap a worker that finished on its own (max_tap reached / error).
    if (thread_.joinable() && thread_.get_id() != std::this_thread::get_id()) {
      thread_.join();
    }

    const std::string path = requested_path.empty() ? resolveDefaultPath() : requested_path;
    if (path.empty()) {
      if (error != nullptr) *error = std::string("rules file not found: ") + default_path_;
      return false;
    }
    std::shared_ptr<autoclick::RuleSet> rules(new autoclick::RuleSet());
    std::string load_error;
    if (!rules->loadFile(path, &load_error)) {
      if (error != nullptr) *error = load_error;
      return false;
    }
    std::size_t enabled_rules = 0;
    for (const autoclick::Rule& rule : rules->rules()) {
      if (rule.enabled) ++enabled_rules;
    }
    if (enabled_rules == 0) {
      if (error != nullptr) *error = "no enabled rules in " + path;
      return false;
    }
    const autoclick::Settings settings = rules->settings();
    {
      std::lock_guard<std::mutex> lock(mutex_);
      rules_ = rules;
      path_ = path;
      taps_.store(0);
      scans_.store(0);
      stop_requested_ = false;
      running_.store(true);
    }
    if (info_json != nullptr) {
      std::ostringstream out;
      out << "{\"state\":\"running\",\"rules\":" << rules->rules().size()
          << ",\"enabled_rules\":" << enabled_rules
          << ",\"interval_ms\":" << settings.interval_ms
          << ",\"max_tap\":" << settings.max_tap
          << ",\"tap_command\":\"" << jsonEscape(settings.tap_command)
          << "\",\"path\":\"" << jsonEscape(path) << "\"}";
      *info_json = out.str();
    }
    thread_ = std::thread(&AutoClickManager::workerLoop, this);
    sendEvent(makeEventJson("running", 0, 0, settings.max_tap, "", "", -1.0, -1, -1, "", path));
    return true;
  }

  void stop() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stop_requested_ = true;
      cv_.notify_all();
    }
    if (thread_.joinable() && thread_.get_id() != std::this_thread::get_id()) {
      thread_.join();
    }
  }

 private:
  static std::string makeEventJson(const std::string& state, int taps, int scans, int max_tap,
                                   const std::string& rule, const std::string& text,
                                   double score, int x, int y, const std::string& message,
                                   const std::string& path) {
    std::ostringstream out;
    out.precision(3);
    out << std::fixed;
    out << "EVENT {\"event\":\"autoclick\",\"state\":\"" << jsonEscape(state)
        << "\",\"taps\":" << taps << ",\"scans\":" << scans << ",\"max_tap\":" << max_tap;
    if (!rule.empty()) out << ",\"rule\":\"" << jsonEscape(rule) << "\"";
    if (!text.empty()) out << ",\"text\":\"" << jsonEscape(text) << "\"";
    if (score >= 0.0) out << ",\"score\":" << score;
    if (x >= 0 && y >= 0) out << ",\"x\":" << x << ",\"y\":" << y;
    if (!message.empty()) out << ",\"message\":\"" << jsonEscape(message) << "\"";
    if (!path.empty()) out << ",\"path\":\"" << jsonEscape(path) << "\"";
    out << "}";
    return out.str();
  }

  std::string resolveDefaultPath() const {
    if (::access(default_path_.c_str(), R_OK) == 0) return default_path_;
    if (::access(kRulesFileLegacy, R_OK) == 0) return kRulesFileLegacy;
    return std::string();
  }

  bool stopRequested() {
    std::lock_guard<std::mutex> lock(mutex_);
    return stop_requested_;
  }

  bool shouldStop() { return g_stop != 0 || stopRequested(); }

  // Waits up to `ms`; wakes immediately on stop. Returns false when stopping.
  bool waitMs(int ms) {
    if (ms <= 0) return !shouldStop();
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait_for(lock, std::chrono::milliseconds(ms),
                 [this] { return stop_requested_ || g_stop != 0; });
    return !stop_requested_ && g_stop == 0;
  }

  void sendEvent(const std::string& line) {
    EventSender sender;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      sender = sender_;
    }
    if (sender) sender(line);
  }

  void workerLoop() {
    std::shared_ptr<autoclick::RuleSet> rules;
    std::string path;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      rules = rules_;
      path = path_;
    }
    const autoclick::Settings settings = rules->settings();
    const int retry_ms = settings.interval_ms > 0 ? settings.interval_ms : 500;
    int scan_failures = 0;
    int tap_failures = 0;
    std::string final_state = "stopped";
    std::string final_message;

    while (!shouldStop()) {
      if (settings.max_tap > 0 && taps_.load() >= settings.max_tap) {
        final_message = "max_tap reached";
        break;
      }

      OcrOutcome outcome;
      try {
        outcome = runCaptureOrFile(runner_, std::string());
      } catch (const std::exception& error) {
        if (++scan_failures >= 5) {
          final_state = "error";
          final_message = std::string("capture/ocr failed: ") + error.what();
          break;
        }
        sendEvent(makeEventJson("scan_error", taps_.load(), scans_.load(), settings.max_tap,
                                "", "", -1.0, -1, -1, error.what(), ""));
        if (!waitMs(retry_ms)) break;
        continue;
      }
      scan_failures = 0;
      const int scans = scans_.fetch_add(1) + 1;

      autoclick::Click click;
      if (!rules->match(toRuleItems(outcome.items), &click)) {
        sendEvent(makeEventJson("scan", taps_.load(), scans, settings.max_tap, "", "", -1.0,
                                -1, -1, "", ""));
        if (!waitMs(settings.interval_ms)) break;
        continue;
      }

      const std::string command = rules->buildTapCommand(click.x, click.y);
      std::string tap_error;
      if (autoclick::runShellCommand(command, &tap_error) != 0) {
        if (++tap_failures >= 5) {
          final_state = "error";
          final_message = "tap failed: " + tap_error;
          break;
        }
        sendEvent(makeEventJson("tap_error", taps_.load(), scans, settings.max_tap,
                                click.rule_name, click.text, click.score, click.x, click.y,
                                tap_error, ""));
        if (!waitMs(retry_ms)) break;
        continue;
      }
      tap_failures = 0;
      const int taps = taps_.fetch_add(1) + 1;
      sendEvent(makeEventJson("tap", taps, scans, settings.max_tap, click.rule_name, click.text,
                              click.score, click.x, click.y, "", ""));
      if (settings.max_tap > 0 && taps >= settings.max_tap) {
        final_message = "max_tap reached";
        break;
      }
      if (!waitMs(click.wait_ms)) break;
    }

    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (final_message.empty() && stop_requested_) final_message = "stopped";
      running_.store(false);
    }
    sendEvent(makeEventJson(final_state, taps_.load(), scans_.load(), settings.max_tap, "", "",
                            -1.0, -1, -1, final_message, path));
  }

  OcrRunner* runner_;
  std::string default_path_;
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::thread thread_;
  std::shared_ptr<autoclick::RuleSet> rules_;
  std::string path_;
  EventSender sender_;
  std::atomic<bool> running_{false};
  std::atomic<int> taps_{0};
  std::atomic<int> scans_{0};
  bool stop_requested_ = false;
};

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
  AutoClickManager auto_click(&runner, kRulesFilePrivate);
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

    std::mutex send_mutex;
    auto send_reply = [&](const std::string& line) -> bool {
      std::lock_guard<std::mutex> lock(send_mutex);
      return sendLine(fd, line);
    };
    if (!send_reply(kHelloLine)) {
      ::close(fd);
      sleepMs(500);
      continue;
    }
    auto_click.setSender([&](const std::string& line) -> bool {
      std::lock_guard<std::mutex> lock(send_mutex);
      return sendLine(fd, line);
    });

    LineReader reader(fd);
    bool alive = true;
    while (alive && !g_stop) {
      std::string raw;
      const int rc = reader.readLine(&raw);
      if (rc <= 0) break;

      const std::string command = trim(raw);
      if (command.empty()) continue;

      if (command == "PING") {
        alive = send_reply("PONG");
      } else if (command == "AUTOCLICK" || command.rfind("AUTOCLICK ", 0) == 0) {
        const std::string arg =
            command.size() > 9 ? trim(command.substr(9)) : std::string();
        std::string reply;
        if (arg == "STOP") {
          auto_click.stop();
          std::ostringstream out;
          out << "OK {\"state\":\"stopped\",\"taps\":" << auto_click.taps()
              << ",\"scans\":" << auto_click.scans() << "}";
          reply = out.str();
        } else {
          std::string info;
          std::string error;
          if (auto_click.start(arg, &info, &error)) {
            reply = "OK " + info;
          } else {
            reply = "ERR " + oneLine(error);
          }
        }
        alive = send_reply(reply);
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
        {
          std::lock_guard<std::mutex> lock(send_mutex);
          alive = writeAll(fd, response.data(), response.size());
        }
      } else {
        alive = send_reply("ERR unknown command");
      }
    }

    auto_click.clearSender();
    auto_click.stop();
    ::close(fd);
    if (!g_stop) sleepMs(1000);
  }
  return 0;
}

}  // namespace

int main() {
  // No command-line arguments: everything runs through the abstract-namespace
  // bridge protocol.
  return runDaemon(kDefaultSocketName, true);
}
