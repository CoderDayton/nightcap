#include "runtime/ca_bundle_client_settings.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <string>

namespace mocktail::runtime {
namespace {

std::string Value(const nlohmann::json& json, const char* key) {
  return json.value(key, std::string());
}

nlohmann::json MergeCaBundle(const std::string& base) {
  std::string merged;
  std::string error;
  EXPECT_TRUE(MergeCaBundleClientSettingsOverrides(base, &merged, &error))
      << error;
  return nlohmann::json::parse(merged);
}

TEST(CaBundleTest, MakesRobloxTrustTheConfiguredBundle) {
  const nlohmann::json merged =
      MergeCaBundle(R"({"FIntTargetRefreshRate":"144"})");
  EXPECT_EQ(Value(merged, "DFFlagHttpUseEmbeddedCaCerts"), "False");
  EXPECT_EQ(Value(merged, "FIntTargetRefreshRate"), "144");
  EXPECT_EQ(merged.size(), 2U);
}

TEST(CaBundleTest, KeepsAnExplicitValue) {
  EXPECT_EQ(Value(MergeCaBundle(R"({"DFFlagHttpUseEmbeddedCaCerts":"True"})"),
                  "DFFlagHttpUseEmbeddedCaCerts"),
            "True");
}

TEST(CaBundleTest, RejectsOverridesThatAreNotAnObject) {
  std::string merged;
  std::string error;
  EXPECT_FALSE(MergeCaBundleClientSettingsOverrides("[]", &merged, &error));
  EXPECT_FALSE(error.empty());
}

}  // namespace
}  // namespace mocktail::runtime
