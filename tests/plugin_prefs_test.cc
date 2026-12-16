#include "plugins/prefs.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace nightcap::plugins {
namespace {

using nlohmann::json;

std::vector<PrefField> Fields(const json& declared) {
  std::vector<PrefField> fields;
  std::string error;
  EXPECT_TRUE(ParsePreferences(declared, &fields, &error)) << error;
  return fields;
}

void ExpectRefused(const json& declared, const std::string& mentions) {
  std::vector<PrefField> fields;
  std::string error;
  EXPECT_FALSE(ParsePreferences(declared, &fields, &error)) << declared.dump();
  EXPECT_NE(error.find(mentions), std::string::npos)
      << "error: " << error << "\ndeclared: " << declared.dump();
}

const json kDeclared = json::parse(R"([
  {"key": "show", "type": "bool", "title": "Show", "default": true},
  {"key": "size", "type": "int", "title": "Size", "default": 3,
   "minimum": 1, "maximum": 9, "step": 2},
  {"key": "corner", "type": "choice", "title": "Corner", "default": "top_right",
   "options": [{"value": "top_right", "label": "Top right"},
               {"value": "bottom_left", "label": "Bottom left"}],
   "group": "Layout", "description": "Where it sits."},
  {"key": "name", "type": "text", "title": "Name", "default": "", "maxLength": 8}
])");

TEST(PluginPrefsTest, AcceptsEveryType) {
  const std::vector<PrefField> fields = Fields(kDeclared);
  ASSERT_EQ(fields.size(), 4u);
  EXPECT_EQ(fields[0].key, "show");
  EXPECT_EQ(fields[2].type, PrefType::kChoice);
}

TEST(PluginPrefsTest, ResolvesDefaultsAndStoredValues) {
  const std::vector<PrefField> fields = Fields(kDeclared);
  std::vector<std::string> fallbacks;
  const json resolved = ResolvePreferences(
      fields, {{"size", 5}, {"corner", "bottom_left"}, {"gone", 1}}, &fallbacks);
  EXPECT_EQ(resolved, json({{"show", true}, {"size", 5},
                            {"corner", "bottom_left"}, {"name", ""}}));
  EXPECT_TRUE(fallbacks.empty());
}

TEST(PluginPrefsTest, AStaleValueFallsBackToTheDefault) {
  const std::vector<PrefField> fields = Fields(kDeclared);
  std::vector<std::string> fallbacks;
  const json resolved = ResolvePreferences(
      fields,
      {{"show", "yes"}, {"size", 4}, {"corner", "middle"}, {"name", "too long name"}},
      &fallbacks);
  EXPECT_EQ(resolved, json({{"show", true}, {"size", 3},
                            {"corner", "top_right"}, {"name", ""}}));
  EXPECT_EQ(fallbacks,
            (std::vector<std::string>{"show", "size", "corner", "name"}));
  // Not an object at all: every default.
  EXPECT_EQ(ResolvePreferences(fields, json::array(), nullptr)["size"], 3);
}

TEST(PluginPrefsTest, AHugeWholeNumberDoesNotWrapIntoRange) {
  const std::vector<PrefField> fields = Fields(json::parse(R"([
    {"key": "n", "type": "int", "title": "N", "default": 0,
     "minimum": -10, "maximum": 10},
    {"key": "wide", "type": "int", "title": "Wide", "default": 0,
     "minimum": -9223372036854775806, "maximum": 9223372036854775807, "step": 3}
  ])"));
  EXPECT_FALSE(FitsPreference(fields[0], json(18446744073709551615ull)));
  EXPECT_TRUE(FitsPreference(fields[1], json(9223372036854775806ll)));
  EXPECT_FALSE(FitsPreference(fields[1], json(9223372036854775807ll)));
}

TEST(PluginPrefsTest, RefusesBadDeclarations) {
  ExpectRefused(json::object(), "array");
  ExpectRefused(json::parse(R"([{"key":"a","type":"bool","title":"A","default":true},
                                {"key":"a","type":"bool","title":"B","default":true}])"),
                "\"a\"");
  ExpectRefused(json::parse(R"([{"key":"a","type":"color","title":"A","default":1}])"),
                "type");
  ExpectRefused(json::parse(R"([{"key":"Bad Key","type":"bool","title":"A","default":true}])"),
                "key");
  ExpectRefused(json::parse(R"([{"key":"a","type":"bool","default":true}])"), "title");
  ExpectRefused(json::parse("[{\"key\":\"a\",\"type\":\"bool\",\"title\":\"A\\u0007\",\"default\":true}]"),
                "title");
  ExpectRefused(json::parse(R"([{"key":"a","type":"bool","title":"A"}])"), "default");
  ExpectRefused(json::parse(R"([{"key":"a","type":"int","title":"A","default":10,
                                 "minimum":1,"maximum":9}])"),
                "default");
  ExpectRefused(json::parse(R"([{"key":"a","type":"int","title":"A","default":1,
                                 "minimum":5,"maximum":1}])"),
                "minimum");
  ExpectRefused(json::parse(R"([{"key":"a","type":"int","title":"A","default":1,
                                 "step":0}])"),
                "step");
  ExpectRefused(json::parse(R"([{"key":"a","type":"choice","title":"A","default":"x",
                                 "options":[{"value":"y","label":"Y"}]}])"),
                "default");
  ExpectRefused(json::parse(R"([{"key":"a","type":"choice","title":"A","default":"x",
                                 "options":[]}])"),
                "options");
  ExpectRefused(json::parse(R"([{"key":"a","type":"text","title":"A","default":"",
                                 "maxLength":5000}])"),
                "maxLength");
  json many = json::array();
  for (int i = 0; i < 65; ++i) {
    many.push_back({{"key", "k" + std::to_string(i)}, {"type", "bool"},
                    {"title", "T"}, {"default", false}});
  }
  ExpectRefused(many, "64");
}

}
}
