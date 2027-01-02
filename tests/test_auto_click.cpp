// Unit tests for the rule-driven auto-click module (no OCR models needed).
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <unistd.h>

#include "auto_click.h"

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
  if (!condition) {
    std::cerr << "  [FAIL] " << message << "\n";
    ++failures;
  }
}

autoclick::Item makeItem(const std::string& text, double score, int x1, int y1, int x2,
                         int y2) {
  autoclick::Item item;
  item.text = text;
  item.score = score;
  item.box = {{{x1, y1}, {x2, y1}, {x2, y2}, {x1, y2}}};
  return item;
}

}  // namespace

int main() {
  std::cout << "1) loading the example rules JSON\n";
  const std::string example = R"JSON({
  "settings": {
    "interval_ms": 500,
    "max_tap": 10
  },
  "rules": [
    {
      "name": "点功能特权",
      "text": "功能特权",
      "match": "exact",
      "min_score": 0.9,
      "wait_ms": 800
    }
  ]
})JSON";
  autoclick::RuleSet rules;
  std::string error;
  check(rules.loadJson(example, &error), "loadJson failed: " + error);
  check(rules.settings().interval_ms == 500, "interval_ms mismatch");
  check(rules.settings().max_tap == 10, "max_tap mismatch");
  check(rules.settings().tap_command == "input tap {x} {y}", "default tap_command mismatch");
  check(rules.rules().size() == 1, "rule count mismatch");
  check(rules.rules()[0].name == "点功能特权", "rule name mismatch");
  check(rules.rules()[0].text == "功能特权", "rule text mismatch");
  check(rules.rules()[0].match == "exact", "rule match mismatch");
  check(rules.rules()[0].min_score > 0.8999 && rules.rules()[0].min_score < 0.9001,
        "min_score mismatch");
  check(rules.rules()[0].wait_ms == 800, "wait_ms mismatch");

  std::cout << "2) exact matching, score threshold and center calculation\n";
  const auto items = std::vector<autoclick::Item>{
      makeItem("其他文字", 0.99, 0, 0, 100, 40),
      makeItem("功能特权", 0.95, 100, 200, 300, 260),
  };
  autoclick::Click click;
  check(rules.match(items, &click), "expected a match");
  check(click.rule_index == 0 && click.rule_name == "点功能特权", "click rule mismatch");
  check(click.text == "功能特权", "click text mismatch");
  check(click.x == 200 && click.y == 230, "center should be (200, 230)");
  check(click.wait_ms == 800, "click wait_ms mismatch");

  autoclick::Click no_click;
  check(!rules.match({makeItem("功能特权", 0.89, 100, 200, 300, 260)}, &no_click),
        "score below min_score must not match");
  check(!rules.match({makeItem("功能特权 ", 0.99, 100, 200, 300, 260)}, &no_click),
        "exact match must not ignore extra characters");
  check(!rules.match({makeItem("功能", 0.99, 100, 200, 300, 260)}, &no_click),
        "exact match must not match a substring");

  std::cout << "3) center of a rotated quad and tap command substitution\n";
  autoclick::Item rotated;
  rotated.text = "x";
  rotated.score = 1.0;
  rotated.box = {{{110, 200}, {300, 190}, {305, 250}, {105, 255}}};
  const autoclick::Point center = autoclick::centerOf(rotated.box);
  check(center.x == 205 && center.y == 224, "rotated center mismatch");
  check(rules.buildTapCommand(640, 360) == "input tap 640 360", "tap command mismatch");

  std::cout << "4) match modes, custom tap_command and default wait_ms\n";
  autoclick::RuleSet custom;
  check(custom.loadJson(R"JSON({
    "settings": { "interval_ms": 250, "max_tap": 0, "tap_command": "sh /data/local/tmp/tap.sh {x} {y}" },
    "rules": [
      { "name": "contains", "text": "确认", "match": "contains", "min_score": 0.5 },
      { "name": "prefix", "text": "开始", "match": "prefix" },
      { "name": "regex", "text": "^\\d+元$", "match": "regex", "wait_ms": 10 }
    ]
  })JSON",
                        &error),
        "custom load failed: " + error);
  check(custom.rules().size() == 3, "custom rule count mismatch");
  check(custom.rules()[0].wait_ms == -1, "omitted wait_ms should stay -1");
  check(custom.buildTapCommand(10, 20) == "sh /data/local/tmp/tap.sh 10 20",
        "custom tap command mismatch");

  autoclick::Click hit;
  check(custom.match({makeItem("请点击确认按钮", 0.6, 0, 0, 100, 100)}, &hit) &&
            hit.rule_name == "contains" && hit.x == 50 && hit.y == 50,
        "contains match failed");
  check(!custom.match({makeItem("请点击确认按钮", 0.49, 0, 0, 100, 100)}, &hit),
        "contains below min_score should fail");
  check(custom.match({makeItem("开始游戏", 0.99, 0, 0, 10, 10)}, &hit) &&
            hit.rule_name == "prefix" && hit.wait_ms == 250,
        "prefix match / wait_ms fallback failed");
  check(custom.match({makeItem("100元", 0.99, 0, 0, 10, 10)}, &hit) &&
            hit.rule_name == "regex" && hit.wait_ms == 10,
        "regex match failed");
  check(!custom.match({makeItem("100元整", 0.99, 0, 0, 10, 10)}, &hit),
        "regex should be anchored by ^ and $");

  std::cout << "5) highest score wins within a rule, rule order takes priority\n";
  autoclick::RuleSet multi;
  check(multi.loadJson(R"JSON({
    "settings": { "interval_ms": 100 },
    "rules": [
      { "name": "first", "text": "AB", "match": "contains" },
      { "name": "second", "text": "A", "match": "contains" }
    ]
  })JSON",
                       &error),
        "multi load failed: " + error);
  check(multi.match({makeItem("AB", 0.80, 0, 0, 10, 10), makeItem("AB", 0.95, 100, 100, 140, 140)},
                    &hit) &&
            hit.rule_name == "first" && hit.score > 0.949 && hit.x == 120 && hit.y == 120,
        "should pick the highest-score item of the first rule");

  autoclick::RuleSet defaults;
  check(defaults.loadJson(R"JSON({ "rules": [ { "text": "x" } ] })JSON", &error),
        "defaults load failed: " + error);
  check(defaults.settings().interval_ms == 500 && defaults.settings().max_tap == 10,
        "default settings mismatch");
  check(defaults.rules()[0].enabled, "rules should be enabled by default");

  std::cout << "5b) disabled rules are skipped\n";
  autoclick::RuleSet toggled;
  check(toggled.loadJson(R"JSON({
    "rules": [
      { "name": "off", "text": "A", "enabled": false },
      { "name": "on", "text": "B", "enabled": true }
    ]
  })JSON",
                         &error),
        "toggled load failed: " + error);
  check(!toggled.match({makeItem("A", 1.0, 0, 0, 10, 10)}, &hit),
        "disabled rule must not match");
  check(toggled.match({makeItem("B", 1.0, 0, 0, 10, 10)}, &hit) && hit.rule_name == "on",
        "enabled rule should match");
  check(!toggled.loadJson(R"JSON({"rules":[{"text":"x","enabled":"yes"}]})JSON", &error),
        "non-boolean enabled should fail");

  std::cout << "6) invalid configurations are rejected\n";
  autoclick::RuleSet bad;
  check(!bad.loadJson("{", &error), "broken JSON should fail");
  check(!bad.loadJson(R"JSON({"rules": []})JSON", &error), "empty rules should fail");
  check(!bad.loadJson(R"JSON({"rules":[{"text":"x","match":"fuzzy"}]})JSON", &error),
        "unknown match mode should fail");
  check(!bad.loadJson(R"JSON({"rules":[{"text":"x","min_score":1.5}]})JSON", &error),
        "min_score > 1 should fail");
  check(!bad.loadJson(R"JSON({"rules":[{"text":"x","wait_ms":-5}]})JSON", &error),
        "negative wait_ms should fail");
  check(!bad.loadJson(R"JSON({"settings":{"interval_ms":-1},"rules":[{"text":"x"}]})JSON", &error),
        "negative interval_ms should fail");
  check(!bad.loadJson(R"JSON({"rules":[{"text":"(" ,"match":"regex"}]})JSON", &error),
        "invalid regex should fail");
  check(!bad.loadFile("/nonexistent/rules.json", &error), "missing file should fail");

  std::cout << "7) shell command runner\n";
  const std::string marker =
      "/tmp/ocr_autoclick_test_" + std::to_string(static_cast<long>(::getpid())) + ".txt";
  std::string shellError;
  int rc = autoclick::runShellCommand("echo tap >> '" + marker + "'", &shellError);
  check(rc == 0, "shell echo failed: " + shellError);
  std::ifstream in(marker);
  std::string line;
  std::getline(in, line);
  check(line == "tap", "shell output file mismatch");
  ::unlink(marker.c_str());

  rc = autoclick::runShellCommand("exit 3", &shellError);
  check(rc != 0 && shellError.find("3") != std::string::npos,
        "non-zero exit should be reported: " + shellError);

  if (failures != 0) {
    std::cerr << failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "AUTO CLICK TESTS PASSED\n";
  return 0;
}
