// Rule-driven auto click support for the single-file ocr runner.
// See auto_click.h for the rule JSON format and semantics.
#include "auto_click.h"

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <regex>
#include <sstream>
#include <utility>

namespace autoclick {
namespace {

// ---------------------------------------------------------------------------
// Minimal JSON parser (objects, arrays, strings, numbers, booleans, null).
// ---------------------------------------------------------------------------
struct JsonValue {
  enum Type { kNull, kBool, kNumber, kString, kArray, kObject };
  Type type = kNull;
  bool boolean = false;
  double number = 0.0;
  std::string string;
  std::vector<JsonValue> array;
  std::map<std::string, JsonValue> object;

  const JsonValue* find(const std::string& key) const {
    if (type != kObject) return nullptr;
    const auto it = object.find(key);
    return it == object.end() ? nullptr : &it->second;
  }
};

void appendUtf8(std::string* out, unsigned code) {
  if (code <= 0x7F) {
    out->push_back(static_cast<char>(code));
  } else if (code <= 0x7FF) {
    out->push_back(static_cast<char>(0xC0 | (code >> 6)));
    out->push_back(static_cast<char>(0x80 | (code & 0x3F)));
  } else if (code <= 0xFFFF) {
    out->push_back(static_cast<char>(0xE0 | (code >> 12)));
    out->push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | (code & 0x3F)));
  } else {
    out->push_back(static_cast<char>(0xF0 | (code >> 18)));
    out->push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | (code & 0x3F)));
  }
}

class JsonParser {
 public:
  explicit JsonParser(const std::string& text) : text_(text) {}

  bool parse(JsonValue* out, std::string* error) {
    skipWhitespace();
    if (!parseValue(out, 0, error)) return false;
    skipWhitespace();
    if (pos_ != text_.size()) return fail(error, "unexpected trailing characters");
    return true;
  }

 private:
  bool fail(std::string* error, const std::string& message) {
    if (error != nullptr) {
      *error = "JSON error at byte " + std::to_string(pos_) + ": " + message;
    }
    return false;
  }

  void skipWhitespace() {
    while (pos_ < text_.size()) {
      const char c = text_[pos_];
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        ++pos_;
      } else {
        break;
      }
    }
  }

  bool parseValue(JsonValue* out, int depth, std::string* error) {
    if (depth > 64) return fail(error, "nesting too deep");
    if (pos_ >= text_.size()) return fail(error, "unexpected end of input");
    const char c = text_[pos_];
    if (c == '{') return parseObject(out, depth, error);
    if (c == '[') return parseArray(out, depth, error);
    if (c == '"') {
      out->type = JsonValue::kString;
      return parseString(&out->string, error);
    }
    if (c == 't') return parseLiteral("true", JsonValue::kBool, out, true, error);
    if (c == 'f') return parseLiteral("false", JsonValue::kBool, out, false, error);
    if (c == 'n') return parseLiteral("null", JsonValue::kNull, out, false, error);
    if (c == '-' || (c >= '0' && c <= '9')) return parseNumber(out, error);
    return fail(error, "unexpected character");
  }

  bool parseLiteral(const char* literal, JsonValue::Type type, JsonValue* out, bool boolean,
                    std::string* error) {
    const std::size_t len = std::strlen(literal);
    if (text_.compare(pos_, len, literal) != 0) {
      return fail(error, std::string("invalid literal, expected ") + literal);
    }
    pos_ += len;
    out->type = type;
    out->boolean = boolean;
    return true;
  }

  bool parseNumber(JsonValue* out, std::string* error) {
    const char* start = text_.c_str() + pos_;
    char* end = nullptr;
    errno = 0;
    const double value = std::strtod(start, &end);
    if (end == start) return fail(error, "invalid number");
    if (errno == ERANGE) return fail(error, "number out of range");
    pos_ += static_cast<std::size_t>(end - start);
    out->type = JsonValue::kNumber;
    out->number = value;
    return true;
  }

  static int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  }

  bool parseHex4(unsigned* out, std::string* error) {
    if (pos_ + 4 > text_.size()) return fail(error, "truncated \\u escape");
    unsigned value = 0;
    for (int i = 0; i < 4; ++i) {
      const int digit = hexDigit(text_[pos_ + i]);
      if (digit < 0) return fail(error, "invalid \\u escape");
      value = (value << 4) | static_cast<unsigned>(digit);
    }
    pos_ += 4;
    *out = value;
    return true;
  }

  bool parseString(std::string* out, std::string* error) {
    if (pos_ >= text_.size() || text_[pos_] != '"') return fail(error, "expected '\"'");
    ++pos_;
    out->clear();
    for (;;) {
      if (pos_ >= text_.size()) return fail(error, "unterminated string");
      const unsigned char c = static_cast<unsigned char>(text_[pos_++]);
      if (c == '"') return true;
      if (c < 0x20) return fail(error, "control character in string");
      if (c != '\\') {
        out->push_back(static_cast<char>(c));
        continue;
      }
      if (pos_ >= text_.size()) return fail(error, "unterminated escape");
      const char esc = text_[pos_++];
      switch (esc) {
        case '"': out->push_back('"'); break;
        case '\\': out->push_back('\\'); break;
        case '/': out->push_back('/'); break;
        case 'b': out->push_back('\b'); break;
        case 'f': out->push_back('\f'); break;
        case 'n': out->push_back('\n'); break;
        case 'r': out->push_back('\r'); break;
        case 't': out->push_back('\t'); break;
        case 'u': {
          unsigned code = 0;
          if (!parseHex4(&code, error)) return false;
          if (code >= 0xD800 && code <= 0xDBFF) {
            if (pos_ + 2 > text_.size() || text_[pos_] != '\\' || text_[pos_ + 1] != 'u') {
              return fail(error, "missing low surrogate");
            }
            pos_ += 2;
            unsigned low = 0;
            if (!parseHex4(&low, error)) return false;
            if (low < 0xDC00 || low > 0xDFFF) return fail(error, "invalid low surrogate");
            code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
          } else if (code >= 0xDC00 && code <= 0xDFFF) {
            return fail(error, "unexpected low surrogate");
          }
          appendUtf8(out, code);
          break;
        }
        default:
          return fail(error, "invalid escape");
      }
    }
  }

  bool parseArray(JsonValue* out, int depth, std::string* error) {
    ++pos_;  // '['
    out->type = JsonValue::kArray;
    skipWhitespace();
    if (pos_ < text_.size() && text_[pos_] == ']') {
      ++pos_;
      return true;
    }
    for (;;) {
      JsonValue element;
      skipWhitespace();
      if (!parseValue(&element, depth + 1, error)) return false;
      out->array.push_back(std::move(element));
      skipWhitespace();
      if (pos_ >= text_.size()) return fail(error, "unterminated array");
      const char c = text_[pos_++];
      if (c == ']') return true;
      if (c != ',') return fail(error, "expected ',' or ']'");
    }
  }

  bool parseObject(JsonValue* out, int depth, std::string* error) {
    ++pos_;  // '{'
    out->type = JsonValue::kObject;
    skipWhitespace();
    if (pos_ < text_.size() && text_[pos_] == '}') {
      ++pos_;
      return true;
    }
    for (;;) {
      skipWhitespace();
      std::string key;
      if (!parseString(&key, error)) return false;
      skipWhitespace();
      if (pos_ >= text_.size() || text_[pos_] != ':') return fail(error, "expected ':'");
      ++pos_;
      skipWhitespace();
      JsonValue value;
      if (!parseValue(&value, depth + 1, error)) return false;
      out->object[key] = std::move(value);
      skipWhitespace();
      if (pos_ >= text_.size()) return fail(error, "unterminated object");
      const char c = text_[pos_++];
      if (c == '}') return true;
      if (c != ',') return fail(error, "expected ',' or '}'");
    }
  }

  const std::string& text_;
  std::size_t pos_ = 0;
};

bool readInt(const JsonValue& value, const std::string& what, int* out, std::string* error) {
  if (value.type != JsonValue::kNumber) {
    *error = what + " must be a number";
    return false;
  }
  const double rounded = std::floor(value.number + 0.5);
  if (std::fabs(value.number - rounded) > 1e-9 || rounded < -2147483648.0 ||
      rounded > 2147483647.0) {
    *error = what + " must be an integer";
    return false;
  }
  *out = static_cast<int>(rounded);
  return true;
}

bool readNumber(const JsonValue& value, const std::string& what, double* out,
                std::string* error) {
  if (value.type != JsonValue::kNumber) {
    *error = what + " must be a number";
    return false;
  }
  *out = value.number;
  return true;
}

bool readString(const JsonValue& value, const std::string& what, std::string* out,
                std::string* error) {
  if (value.type != JsonValue::kString) {
    *error = what + " must be a string";
    return false;
  }
  *out = value.string;
  return true;
}

std::string replaceAll(std::string text, const std::string& from, const std::string& to) {
  if (from.empty()) return text;
  std::size_t pos = 0;
  while ((pos = text.find(from, pos)) != std::string::npos) {
    text.replace(pos, from.size(), to);
    pos += to.size();
  }
  return text;
}

}  // namespace

struct RuleSet::Impl {
  Settings settings;
  std::vector<Rule> rules;
  std::vector<std::regex> compiled;  // parallel to rules, only for match == "regex"
  std::vector<bool> has_regex;
};

RuleSet::RuleSet() : impl_(new Impl()) {}
RuleSet::~RuleSet() = default;
RuleSet::RuleSet(RuleSet&&) noexcept = default;
RuleSet& RuleSet::operator=(RuleSet&&) noexcept = default;

Point centerOf(const std::array<Point, 4>& box) {
  long sum_x = 0;
  long sum_y = 0;
  for (const Point& p : box) {
    sum_x += p.x;
    sum_y += p.y;
  }
  Point center;
  center.x = static_cast<int>(std::lround(static_cast<double>(sum_x) / 4.0));
  center.y = static_cast<int>(std::lround(static_cast<double>(sum_y) / 4.0));
  return center;
}

bool RuleSet::loadFile(const std::string& path, std::string* error) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    if (error != nullptr) *error = "cannot open rules file: " + path;
    return false;
  }
  std::ostringstream buffer;
  buffer << file.rdbuf();
  if (!file.good() && !file.eof()) {
    if (error != nullptr) *error = "cannot read rules file: " + path;
    return false;
  }
  std::string failure;
  if (!loadJson(buffer.str(), &failure)) {
    if (error != nullptr) *error = path + ": " + failure;
    return false;
  }
  return true;
}

bool RuleSet::loadJson(const std::string& json, std::string* error) {
  std::string failure;
  auto fail = [&](const std::string& message) {
    if (error != nullptr) *error = message;
    return false;
  };

  JsonValue root;
  JsonParser parser(json);
  if (!parser.parse(&root, &failure)) return fail(failure);
  if (root.type != JsonValue::kObject) return fail("root must be a JSON object");

  Impl next;

  if (const JsonValue* settings = root.find("settings")) {
    if (settings->type != JsonValue::kObject) return fail("settings must be an object");
    if (const JsonValue* v = settings->find("interval_ms")) {
      if (!readInt(*v, "settings.interval_ms", &next.settings.interval_ms, &failure)) {
        return fail(failure);
      }
      if (next.settings.interval_ms < 0) return fail("settings.interval_ms must be >= 0");
    }
    if (const JsonValue* v = settings->find("max_tap")) {
      if (!readInt(*v, "settings.max_tap", &next.settings.max_tap, &failure)) {
        return fail(failure);
      }
      if (next.settings.max_tap < 0) return fail("settings.max_tap must be >= 0 (0 = unlimited)");
    }
    if (const JsonValue* v = settings->find("tap_command")) {
      if (!readString(*v, "settings.tap_command", &next.settings.tap_command, &failure)) {
        return fail(failure);
      }
      if (next.settings.tap_command.empty()) {
        return fail("settings.tap_command must not be empty");
      }
    }
  }

  const JsonValue* rules = root.find("rules");
  if (rules == nullptr) return fail("missing \"rules\" array");
  if (rules->type != JsonValue::kArray) return fail("\"rules\" must be an array");
  if (rules->array.empty()) return fail("\"rules\" must not be empty");

  for (std::size_t i = 0; i < rules->array.size(); ++i) {
    const JsonValue& entry = rules->array[i];
    const std::string where = "rules[" + std::to_string(i) + "]";
    if (entry.type != JsonValue::kObject) return fail(where + " must be an object");

    Rule rule;
    if (const JsonValue* v = entry.find("name")) {
      if (!readString(*v, where + ".name", &rule.name, &failure)) return fail(failure);
    }
    const JsonValue* text = entry.find("text");
    if (text == nullptr) return fail(where + ".text is required");
    if (!readString(*text, where + ".text", &rule.text, &failure)) return fail(failure);
    if (rule.text.empty()) return fail(where + ".text must not be empty");
    if (const JsonValue* v = entry.find("match")) {
      if (!readString(*v, where + ".match", &rule.match, &failure)) return fail(failure);
    }
    if (rule.match != "exact" && rule.match != "contains" && rule.match != "prefix" &&
        rule.match != "regex") {
      return fail(where + ".match must be one of exact/contains/prefix/regex");
    }
    if (const JsonValue* v = entry.find("min_score")) {
      if (!readNumber(*v, where + ".min_score", &rule.min_score, &failure)) return fail(failure);
      if (rule.min_score < 0.0 || rule.min_score > 1.0) {
        return fail(where + ".min_score must be within [0, 1]");
      }
    }
    if (const JsonValue* v = entry.find("wait_ms")) {
      if (!readInt(*v, where + ".wait_ms", &rule.wait_ms, &failure)) return fail(failure);
      if (rule.wait_ms < 0) return fail(where + ".wait_ms must be >= 0");
    }
    if (const JsonValue* v = entry.find("enabled")) {
      if (v->type != JsonValue::kBool) return fail(where + ".enabled must be a boolean");
      rule.enabled = v->boolean;
    }

    std::regex compiled;
    bool has_regex = false;
    if (rule.match == "regex") {
      try {
        compiled = std::regex(rule.text, std::regex::ECMAScript);
        has_regex = true;
      } catch (const std::regex_error& e) {
        return fail(where + ".text is not a valid regular expression: " + e.what());
      }
    }
    next.rules.push_back(rule);
    next.compiled.push_back(compiled);
    next.has_regex.push_back(has_regex);
  }

  *impl_ = std::move(next);
  return true;
}

const Settings& RuleSet::settings() const { return impl_->settings; }
const std::vector<Rule>& RuleSet::rules() const { return impl_->rules; }

bool RuleSet::match(const std::vector<Item>& items, Click* click) const {
  const Impl& impl = *impl_;
  for (std::size_t r = 0; r < impl.rules.size(); ++r) {
    const Rule& rule = impl.rules[r];
    if (!rule.enabled) continue;
    const Item* best = nullptr;
    for (const Item& item : items) {
      if (item.score + 1e-9 < rule.min_score) continue;
      bool matched = false;
      if (rule.match == "exact") {
        matched = item.text == rule.text;
      } else if (rule.match == "contains") {
        matched = item.text.find(rule.text) != std::string::npos;
      } else if (rule.match == "prefix") {
        matched = item.text.rfind(rule.text, 0) == 0;
      } else if (rule.match == "regex" && impl.has_regex[r]) {
        matched = std::regex_search(item.text, impl.compiled[r]);
      }
      if (matched && (best == nullptr || item.score > best->score)) {
        best = &item;
      }
    }
    if (best != nullptr) {
      const Point center = centerOf(best->box);
      if (click != nullptr) {
        click->rule_index = static_cast<int>(r);
        click->rule_name = rule.name;
        click->text = best->text;
        click->score = best->score;
        click->x = center.x;
        click->y = center.y;
        click->wait_ms = rule.wait_ms >= 0 ? rule.wait_ms : impl.settings.interval_ms;
      }
      return true;
    }
  }
  return false;
}

std::string RuleSet::buildTapCommand(int x, int y) const {
  std::string command = impl_->settings.tap_command;
  command = replaceAll(std::move(command), "{x}", std::to_string(x));
  command = replaceAll(std::move(command), "{y}", std::to_string(y));
  return command;
}

int runShellCommand(const std::string& command, std::string* error) {
  if (command.empty()) {
    if (error != nullptr) *error = "empty shell command";
    return -1;
  }
  const char* shell = nullptr;
  if (::access("/system/bin/sh", X_OK) == 0) {
    shell = "/system/bin/sh";
  } else if (::access("/bin/sh", X_OK) == 0) {
    shell = "/bin/sh";
  } else {
    shell = "sh";
  }

  const pid_t pid = ::fork();
  if (pid < 0) {
    if (error != nullptr) *error = std::string("fork failed: ") + std::strerror(errno);
    return -1;
  }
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
    ::execlp(shell, "sh", "-c", command.c_str(), static_cast<char*>(nullptr));
    ::_exit(127);
  }

  int status = 0;
  for (;;) {
    const pid_t waited = ::waitpid(pid, &status, 0);
    if (waited == pid) break;
    if (waited < 0 && errno == EINTR) continue;
    if (error != nullptr) *error = std::string("waitpid failed: ") + std::strerror(errno);
    return -1;
  }
  if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return 0;
  if (error != nullptr) {
    if (WIFEXITED(status)) {
      *error = "shell command exited with status " + std::to_string(WEXITSTATUS(status));
    } else if (WIFSIGNALED(status)) {
      *error = "shell command killed by signal " + std::to_string(WTERMSIG(status));
    } else {
      *error = "shell command failed";
    }
  }
  return -1;
}

}  // namespace autoclick
