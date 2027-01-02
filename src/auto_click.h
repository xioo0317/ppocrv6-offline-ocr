// Rule-driven auto click support for the single-file ocr runner.
//
// Loads a JSON rule file like:
//   {
//     "settings": { "interval_ms": 500, "max_tap": 10 },
//     "rules": [
//       { "name": "点功能特权", "text": "功能特权",
//         "match": "exact", "min_score": 0.9, "wait_ms": 800 }
//     ]
//   }
//
// and, given recognized OCR items, finds the first matching rule in config
// order and computes the center of the matched text box. The actual tap is
// delegated to a shell command (default "input tap {x} {y}", run via
// `sh -c`), so any script that accepts x/y can be plugged in through
// settings.tap_command.
#pragma once

#include <array>
#include <memory>
#include <string>
#include <vector>

namespace autoclick {

struct Point {
  int x = 0;
  int y = 0;
};

// One recognized text line (decoupled from ppocrv6::OcrItem so that the
// rule logic can be built and tested without OpenCV / ONNX Runtime).
struct Item {
  std::string text;
  double score = 0.0;
  std::array<Point, 4> box{};  // TL, TR, BR, BL
};

struct Settings {
  int interval_ms = 500;   // delay between scans when nothing matched
  int max_tap = 10;        // stop after this many successful taps; <= 0 = unlimited
  std::string tap_command = "input tap {x} {y}";
};

struct Rule {
  std::string name;
  std::string text;
  std::string match = "exact";  // exact | contains | prefix | regex
  double min_score = 0.0;       // only items with score >= min_score qualify
  int wait_ms = -1;             // delay after a tap; -1 = use settings.interval_ms
  bool enabled = true;          // disabled rules are skipped
};

struct Click {
  int rule_index = -1;
  std::string rule_name;
  std::string text;
  double score = 0.0;
  int x = 0;
  int y = 0;
  int wait_ms = 0;
};

// Center of the quadrilateral (average of the four corners, rounded).
Point centerOf(const std::array<Point, 4>& box);

class RuleSet {
 public:
  RuleSet();
  ~RuleSet();
  RuleSet(RuleSet&&) noexcept;
  RuleSet& operator=(RuleSet&&) noexcept;
  RuleSet(const RuleSet&) = delete;
  RuleSet& operator=(const RuleSet&) = delete;

  // Returns false and fills *error on failure.
  bool loadFile(const std::string& path, std::string* error);
  bool loadJson(const std::string& json, std::string* error);

  const Settings& settings() const;
  const std::vector<Rule>& rules() const;

  // Rules are tried in configuration order; the first rule that matches any
  // item wins, and among the items matching that rule the highest score is
  // used (earlier item on ties). Returns false when nothing matched.
  bool match(const std::vector<Item>& items, Click* click) const;

  // Substitutes {x} / {y} in settings.tap_command.
  std::string buildTapCommand(int x, int y) const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Runs `command` with `sh -c`, stdio redirected to /dev/null.
// Returns 0 when the shell exits with status 0, -1 otherwise.
int runShellCommand(const std::string& command, std::string* error);

}  // namespace autoclick
