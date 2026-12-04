#include "plugins/state_store.h"

#include <stdlib.h>
#include <sys/stat.h>

#include <fstream>
#include <sstream>
#include <string>
#include <thread>

#include <gtest/gtest.h>

namespace nightcap::plugins {
namespace {

class PluginStateStoreTest : public testing::Test {
 protected:
  void SetUp() override {
    std::string pattern = (std::filesystem::temp_directory_path() /
                           "plugin_state_store_test.XXXXXX")
                              .string();
    ASSERT_NE(mkdtemp(pattern.data()), nullptr);
    root_ = pattern;
    path_ = root_ / "plugins" / "state.json";
  }
  void TearDown() override { std::filesystem::remove_all(root_); }

  void WriteRaw(const std::string& text) {
    std::filesystem::create_directories(path_.parent_path());
    std::ofstream(path_) << text;
  }
  std::string ReadRaw() const {
    std::ifstream file(path_);
    std::stringstream contents;
    contents << file.rdbuf();
    return contents.str();
  }

  std::filesystem::path root_;
  std::filesystem::path path_;
};

TEST_F(PluginStateStoreTest, AMissingFileIsAnEmptyState) {
  const LoadedState state = LoadState(path_);
  EXPECT_EQ(state.status, StateStatus::kMissing);
  EXPECT_TRUE(state.plugins.empty());
}

TEST_F(PluginStateStoreTest, RoundTripsEveryField) {
  std::string error;
  ASSERT_TRUE(UpdateState(
      path_,
      [](PluginStates& plugins) {
        PluginState& snake = plugins["snake"];
        snake.enabled = true;
        snake.granted = {Capability::kPanels, Capability::kData};
        snake.consented_version = "1.0.0";
        snake.hud_hidden = true;
        plugins["sky-pack"].enabled = false;
      },
      &error))
      << error;

  const LoadedState state = LoadState(path_);
  ASSERT_EQ(state.status, StateStatus::kOk) << state.error;
  ASSERT_EQ(state.plugins.size(), 2u);
  const PluginState& snake = state.plugins.at("snake");
  EXPECT_TRUE(snake.enabled);
  EXPECT_EQ(snake.granted,
            (std::set<Capability>{Capability::kPanels, Capability::kData}));
  EXPECT_EQ(snake.consented_version, "1.0.0");
  EXPECT_TRUE(snake.hud_hidden);
  EXPECT_FALSE(state.plugins.at("sky-pack").enabled);
}

TEST_F(PluginStateStoreTest, WritesAPrivateFile) {
  std::string error;
  ASSERT_TRUE(UpdateState(path_, [](PluginStates&) {}, &error)) << error;
  struct stat status {};
  ASSERT_EQ(stat(path_.c_str(), &status), 0);
  EXPECT_EQ(status.st_mode & 0777, 0600u);
}

TEST_F(PluginStateStoreTest, NeverOverwritesAnUnreadableFile) {
  const std::string garbage = "{\"version\":1,\"plugins\":{\"snake\":";
  WriteRaw(garbage);

  const LoadedState state = LoadState(path_);
  EXPECT_EQ(state.status, StateStatus::kUnreadable);
  EXPECT_FALSE(state.error.empty());

  std::string error;
  bool called = false;
  EXPECT_FALSE(UpdateState(
      path_, [&](PluginStates&) { called = true; }, &error));
  EXPECT_FALSE(called);
  EXPECT_FALSE(error.empty());
  EXPECT_EQ(ReadRaw(), garbage);
}

TEST_F(PluginStateStoreTest, WrongTypesMakeTheFileUnreadable) {
  for (const char* text :
       {R"({"version":1,"plugins":{"snake":{"enabled":"yes"}}})",
        R"({"version":1,"plugins":{"snake":{"granted":"panels"}}})",
        R"({"version":1,"plugins":{"snake":{"granted":[4]}}})",
        R"({"version":1,"plugins":[]})",
        R"({"version":"1","plugins":{}})",
        R"({"version":1,"plugins":{"Bad Id":{}}})", R"([])"}) {
    WriteRaw(text);
    EXPECT_EQ(LoadState(path_).status, StateStatus::kUnreadable) << text;
  }
}

TEST_F(PluginStateStoreTest, ANewerFormatIsNotOverwritten) {
  const std::string newer = R"({"version":2,"plugins":{}})";
  WriteRaw(newer);
  EXPECT_EQ(LoadState(path_).status, StateStatus::kUnreadable);
  std::string error;
  EXPECT_FALSE(UpdateState(path_, [](PluginStates&) {}, &error));
  EXPECT_EQ(ReadRaw(), newer);
}

TEST_F(PluginStateStoreTest, KeepsGrantNamesThisVersionDoesNotKnow) {
  WriteRaw(R"({"version":1,"plugins":{"snake":{
    "enabled":true,"granted":["panels","camera.control"]}}})");
  LoadedState state = LoadState(path_);
  ASSERT_EQ(state.status, StateStatus::kOk) << state.error;
  EXPECT_EQ(state.plugins.at("snake").granted,
            std::set<Capability>{Capability::kPanels});

  std::string error;
  ASSERT_TRUE(UpdateState(
      path_,
      [](PluginStates& plugins) {
        plugins["snake"].granted.insert(Capability::kData);
      },
      &error))
      << error;
  state = LoadState(path_);
  ASSERT_EQ(state.status, StateStatus::kOk) << state.error;
  EXPECT_EQ(state.plugins.at("snake").unknown_grants,
            std::vector<std::string>{"camera.control"});
  EXPECT_EQ(state.plugins.at("snake").granted,
            (std::set<Capability>{Capability::kPanels, Capability::kData}));
}

TEST_F(PluginStateStoreTest, ResetReplacesAnUnreadableFile) {
  WriteRaw("not json");
  std::string error;
  ASSERT_TRUE(ResetState(path_, &error)) << error;
  const LoadedState state = LoadState(path_);
  EXPECT_EQ(state.status, StateStatus::kOk) << state.error;
  EXPECT_TRUE(state.plugins.empty());
}

TEST_F(PluginStateStoreTest, ConcurrentUpdatesAreNotLost) {
  constexpr int kRounds = 40;
  auto worker = [this](const std::string& id) {
    for (int round = 0; round < kRounds; ++round) {
      std::string error;
      bool saved = false;
      // On a slow disk one worker can keep the other off the lock past its
      // wait. That is refused, not lost, so ask again.
      do {
        error.clear();
        saved = UpdateState(
            path_,
            [&](PluginStates& plugins) {
              plugins[id].consented_version = std::to_string(round + 1);
            },
            &error);
      } while (!saved && error.find("still locked") != std::string::npos);
      ASSERT_TRUE(saved) << error;
    }
  };
  std::thread first(worker, "first-plugin");
  std::thread second(worker, "second-plugin");
  first.join();
  second.join();
  const LoadedState state = LoadState(path_);
  ASSERT_EQ(state.status, StateStatus::kOk) << state.error;
  EXPECT_EQ(state.plugins.at("first-plugin").consented_version,
            std::to_string(kRounds));
  EXPECT_EQ(state.plugins.at("second-plugin").consented_version,
            std::to_string(kRounds));
}

}  // namespace
}  // namespace nightcap::plugins
