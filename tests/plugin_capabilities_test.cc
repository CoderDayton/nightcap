#include <signal.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <thread>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "plugins/host.h"
#include "plugins/launch_layers.h"
#include "plugin_tls_server.h"

// Each capability: the allowed path, the refused path and the limit, run
// through the real helper.
namespace nightcap::plugins {
namespace {

namespace fs = std::filesystem;
using std::chrono::milliseconds;

void WriteFile(const fs::path& path, const std::string& text) {
  fs::create_directories(path.parent_path());
  std::ofstream(path) << text;
}

std::string ReadFile(const fs::path& path) {
  std::ifstream in(path);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

class PluginCapabilitiesTest : public ::testing::Test {
 protected:
  void SetUp() override {
    char pattern[] = "/tmp/nightcap-plugin-caps-XXXXXX";
    ASSERT_NE(mkdtemp(pattern), nullptr);
    root_ = pattern;
    dir_ = root_ / "plugins";
    fs::create_directories(dir_);
  }

  void TearDown() override {
    std::error_code ignored;
    fs::remove_all(root_, ignored);
  }

  // `extra` is more plugin.json, such as `"panel":{...}`.
  void AddPlugin(const std::string& id, const std::string& code,
                 const std::string& capabilities, bool granted = true,
                 const std::string& extra = "") {
    WriteFile(dir_ / id / "plugin.json",
              R"({"id":")" + id + R"(","name":"Plugin )" + id +
                  R"(","version":"1.0.0","entry":"main.js","capabilities":)" +
                  capabilities + (extra.empty() ? "" : "," + extra) + "}");
    WriteFile(dir_ / id / "main.js", code);
    state_[id] = {{"enabled", true},
                  {"granted", granted ? nlohmann::json::parse(capabilities)
                                      : nlohmann::json::array()}};
    WriteFile(dir_ / "state.json",
              nlohmann::json({{"version", 1}, {"plugins", state_}}).dump());
  }

  HostOptions Options() {
    HostOptions options;
    options.plugins_dir = dir_;
    options.storage_dir = root_ / "storage";
    options.helper = NIGHTCAP_PLUGINS_HELPER;
    for (char** item = environ; *item != nullptr; ++item) {
      options.environment.emplace_back(*item);
    }
    options.edition = "nightcap";
    options.version = "1.2.3";
    options.restart_min = milliseconds(50);
    options.log = [this](std::string_view line) {
      std::lock_guard<std::mutex> lock(mutex_);
      lines_.emplace_back(line);
      logged_.notify_all();
    };
    return options;
  }

  bool WaitForLine(const std::string& text,
                   milliseconds timeout = milliseconds(5000)) {
    std::unique_lock<std::mutex> lock(mutex_);
    return logged_.wait_for(lock, timeout, [&] {
      for (const std::string& line : lines_) {
        if (line.find(text) != std::string::npos) return true;
      }
      return false;
    });
  }

  std::string Lines() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string out;
    for (const std::string& line : lines_) out += line + "\n";
    return out;
  }

  fs::path root_;
  fs::path dir_;
  nlohmann::json state_ = nlohmann::json::object();
  std::mutex mutex_;
  std::condition_variable logged_;
  std::vector<std::string> lines_;
};

const char kReport[] = R"(
const report = (label) => (e) => console.log(label, "failed:", e.name + ":", e.message);
)";

class RecordingPanels : public PanelSink {
 public:
  void Show(const std::string& plugin, const std::string& plugin_name,
            const std::string& id, const panel::HudPanel& panel) override {
    std::lock_guard<std::mutex> lock(mutex);
    std::string text;
    if (!panel.root.children.empty()) text = panel.root.children[0].text;
    calls.push_back("show " + plugin + "/" + id + " " + plugin_name + " " + text +
                    " x=" + std::to_string(panel.placement.x));
    last = panel;
    changed.notify_all();
  }
  void Close(const std::string& plugin, const std::string& id) override {
    std::lock_guard<std::mutex> lock(mutex);
    calls.push_back("close " + plugin + "/" + id);
    changed.notify_all();
  }
  bool WaitFor(const std::string& call, milliseconds timeout = milliseconds(5000)) {
    std::unique_lock<std::mutex> lock(mutex);
    return changed.wait_for(lock, timeout, [&] {
      return std::find(calls.begin(), calls.end(), call) != calls.end();
    });
  }
  std::string All() {
    std::lock_guard<std::mutex> lock(mutex);
    std::string out;
    for (const std::string& call : calls) out += call + "\n";
    return out;
  }
  std::mutex mutex;
  std::condition_variable changed;
  std::vector<std::string> calls;
  panel::HudPanel last;
};

TEST_F(PluginCapabilitiesTest, HudPanelsShowUpdateAndClose) {
  AddPlugin("meter", std::string(kReport) + R"(
    import { panel } from "nightcap:plugin";
    const body = { type: "column", children: [{ type: "text", id: "fps", text: "60" }] };
    const hud = await panel.hud({ anchor: "top-left", body });
    await hud.update({ nodes: { fps: { text: "144" } } });
    await hud.update({ x: 30 });
    await hud.update({ type: "column", children: [{ type: "text", text: "new" }] });
    const second = await panel.hud({ body });
    await panel.hud({ body }).catch(report("third"));
    await panel.hud({ body: { type: "button" } }).catch(report("button"));
    await hud.update({ nodes: { nope: { text: "1" } } }).catch(report("nope"));
    await hud.close();
    await hud.update({ x: 1 }).catch(report("closed"));
    console.log("done", second.id !== hud.id);
  )", R"(["panels"])");
  RecordingPanels panels;
  HostOptions options = Options();
  options.panels = &panels;
  PluginHost host(std::move(options));
  host.Start();
  EXPECT_TRUE(WaitForLine("meter: done true")) << Lines() << panels.All();
  EXPECT_TRUE(panels.WaitFor("show meter/hud-1 Plugin meter 60 x=0")) << panels.All();
  EXPECT_TRUE(panels.WaitFor("show meter/hud-1 Plugin meter 144 x=0")) << panels.All();
  EXPECT_TRUE(panels.WaitFor("show meter/hud-1 Plugin meter 144 x=30")) << panels.All();
  EXPECT_TRUE(panels.WaitFor("show meter/hud-1 Plugin meter new x=30")) << panels.All();
  EXPECT_TRUE(panels.WaitFor("close meter/hud-1")) << panels.All();
  EXPECT_TRUE(WaitForLine("meter: third failed: RequestError: panel.hud: a plugin "
                          "shows at most 2 HUD panels"))
      << Lines();
  EXPECT_TRUE(WaitForLine("meter: button failed: RequestError: panel: button needs "
                          "an interactive panel"))
      << Lines();
  EXPECT_TRUE(WaitForLine("meter: nope failed: RequestError: panel: there is no "
                          "node with the id \"nope\""))
      << Lines();
  EXPECT_TRUE(WaitForLine("meter: closed failed: RequestError: panel.update: there "
                          "is no panel \"hud-1\""))
      << Lines();
}

TEST_F(PluginCapabilitiesTest, HiddenAndStoppedPluginsShowNoPanels) {
  AddPlugin("shy", R"(
    import { panel } from "nightcap:plugin";
    await panel.hud({ body: { type: "text", text: "hi" } });
    console.log("shown");
  )", R"(["panels"])");
  state_["shy"]["hud_hidden"] = true;
  WriteFile(dir_ / "state.json",
            nlohmann::json({{"version", 1}, {"plugins", state_}}).dump());
  AddPlugin("crash", R"(
    import { panel } from "nightcap:plugin";
    await panel.hud({ body: { type: "text", text: "bye" } });
    setTimeout(() => { for (;;) {} }, 200);
  )", R"(["panels"])");
  RecordingPanels panels;
  HostOptions options = Options();
  options.panels = &panels;
  PluginHost host(std::move(options));
  host.Start();
  EXPECT_TRUE(WaitForLine("shy: shown")) << Lines();
  EXPECT_TRUE(panels.WaitFor("close crash/hud-1")) << panels.All() << Lines();
  const std::string all = panels.All();
  EXPECT_EQ(all.find("show shy/"), std::string::npos) << all;
  EXPECT_NE(all.find("show crash/hud-1"), std::string::npos) << all;
}

TEST_F(PluginCapabilitiesTest, PanelsCloseWhenTheHelperDies) {
  AddPlugin("meter", R"(
    import { panel } from "nightcap:plugin";
    await panel.hud({ body: { type: "text", text: "hi" } });
    console.log("shown");
  )", R"(["panels"])");
  RecordingPanels panels;
  std::atomic<int> helper{0};
  HostOptions options = Options();
  // Longer than the wait below, so the restart itself can't close it.
  options.restart_min = milliseconds(20000);
  options.on_helper_start = [&](int pid) { helper = pid; };
  options.panels = &panels;
  PluginHost host(std::move(options));
  host.Start();
  ASSERT_TRUE(WaitForLine("meter: shown")) << Lines();
  ASSERT_TRUE(panels.WaitFor("show meter/hud-1 Plugin meter  x=0")) << panels.All();
  ASSERT_GT(helper.load(), 0);
  kill(helper.load(), SIGKILL);
  EXPECT_TRUE(panels.WaitFor("close meter/hud-1", milliseconds(3000)))
      << panels.All() << Lines();
}

TEST_F(PluginCapabilitiesTest, PanelsNeedAnEditionThatDrawsThem) {
  AddPlugin("nowhere", std::string(kReport) + R"(
    import { panel } from "nightcap:plugin";
    await panel.hud({ body: { type: "divider" } }).catch(report("hud"));
  )", R"(["panels"])");
  PluginHost host(Options());
  host.Start();
  EXPECT_TRUE(WaitForLine("nowhere: hud failed: RequestError: panel.hud is not "
                          "available here"))
      << Lines();
}

TEST_F(PluginCapabilitiesTest, TheRobloxVersionArrivesWithoutAPermission) {
  AddPlugin("versions", std::string(R"(
    import { session } from "nightcap:plugin";
    session.on("roblox", (r) => console.log("roblox", r.version, r.versionCode));
  )"), "[]");
  PluginHost host(Options());
  // Known before the plugin starts: it still hears it.
  host.Publish("session.roblox", {{"version", "2.748.1013"}, {"versionCode", 1013}});
  host.Start();
  EXPECT_TRUE(WaitForLine("versions: roblox 2.748.1013 1013")) << Lines();
  host.Publish("session.roblox", {{"version", "2.749.1"}, {"versionCode", 1}});
  EXPECT_TRUE(WaitForLine("versions: roblox 2.749.1 1")) << Lines();
}

TEST_F(PluginCapabilitiesTest, ReadyReachesPluginsThatStartAfterTheFirstFrame) {
  AddPlugin("waiter", std::string(R"(
    import { session } from "nightcap:plugin";
    session.on("ready", () => console.log("ready"));
    session.on("roblox", (r) => console.log("roblox", r.version));
  )"), "[]");
  PluginHost host(Options());
  host.Publish("session.roblox", {{"version", "2.748.1013"}, {"versionCode", 1013}});
  host.Publish("session.ready", nlohmann::json::object());
  host.Start();
  EXPECT_TRUE(WaitForLine("waiter: ready")) << Lines();
  EXPECT_TRUE(WaitForLine("waiter: roblox 2.748.1013")) << Lines();
}

TEST_F(PluginCapabilitiesTest, SessionFactsReachHandlersAddedAfterAnAwait) {
  AddPlugin("late", std::string(R"(
    import { session } from "nightcap:plugin";
    await new Promise((resolve) => setTimeout(resolve, 300));
    session.on("ready", () => console.log("ready"));
    session.on("roblox", (r) => console.log("roblox", r.version));
  )"), "[]");
  PluginHost host(Options());
  host.Publish("session.roblox", {{"version", "2.748.1013"}, {"versionCode", 1013}});
  host.Publish("session.ready", nlohmann::json::object());
  host.Start();
  EXPECT_TRUE(WaitForLine("late: ready")) << Lines();
  EXPECT_TRUE(WaitForLine("late: roblox 2.748.1013")) << Lines();
}

TEST_F(PluginCapabilitiesTest, ServerInfoReachesOnlyPluginsThatMayReadIt) {
  const char* code = R"(
    import { server } from "nightcap:plugin";
    server.on("info", (s) => console.log(s ? `${s.location} ${s.ping} ${s.fps} ${s.port}` : "left"));
    console.log("subscribed");
  )";
  AddPlugin("watcher", code, R"(["server.read"])");
  AddPlugin("nosy", code, "[]");
  PluginHost host(Options());
  host.Start();
  ASSERT_TRUE(WaitForLine("watcher: subscribed")) << Lines();
  ASSERT_TRUE(WaitForLine("nosy: subscribed")) << Lines();
  host.Publish("server.info", {{"address", "128.116.1.2"}, {"port", 50000},
                               {"ping", 42}, {"fps", 60},
                               {"location", "Frankfurt, Hesse, DE"}});
  EXPECT_TRUE(WaitForLine("watcher: Frankfurt, Hesse, DE 42 60 50000")) << Lines();
  host.Publish("server.info", nullptr);
  EXPECT_TRUE(WaitForLine("watcher: left")) << Lines();
  EXPECT_EQ(Lines().find("nosy: Frankfurt"), std::string::npos) << Lines();
  EXPECT_EQ(Lines().find("nosy: left"), std::string::npos) << Lines();
}

TEST_F(PluginCapabilitiesTest, GameGivesTheCurrentPhaseFirstAndOnRequest) {
  AddPlugin("watcher", std::string(R"(
    import { game } from "nightcap:plugin";
    game.on("phase", (p, info) => console.log("phase", p.phase, p.placeId ?? "-", info.seq));
    setTimeout(async () => {
      const now = await game.state();
      console.log("state", now.phase, now.placeId, now.jobId);
    }, 300);
  )"), R"(["game.read"])");
  PluginHost host(Options());
  host.Publish("game.phase", {{"phase", "joining"}, {"placeId", 1818}});
  host.Start();
  EXPECT_TRUE(WaitForLine("watcher: phase joining 1818 1")) << Lines();
  host.Publish("game.phase",
               {{"phase", "playing"}, {"placeId", 1818}, {"jobId", "abc"}});
  EXPECT_TRUE(WaitForLine("watcher: phase playing 1818 2")) << Lines();
  EXPECT_TRUE(WaitForLine("watcher: state playing 1818 abc")) << Lines();
}

TEST_F(PluginCapabilitiesTest, DataIsKeptSavedAndCapped) {
  AddPlugin("keeper", std::string(kReport) + R"(
    import { data } from "nightcap:plugin";
    await data.set("best", 42);
    await data.set("names", ["a", "b"]);
    await data.delete("names");
    console.log("best", await data.get("best"), JSON.stringify(await data.all()));
    console.log("missing", await data.get("nope"));
    await data.set("big", "x".repeat(1100000)).catch(report("big"));
    try { data.set("x", undefined); } catch (e) { console.log("undefined", e.name); }
  )", R"(["data"])");
  {
    PluginHost host(Options());
    host.Start();
    EXPECT_TRUE(WaitForLine("keeper: best 42 {\"best\":42}")) << Lines();
    EXPECT_TRUE(WaitForLine("keeper: missing null")) << Lines();
    EXPECT_TRUE(WaitForLine("keeper: big failed: RequestError: data.set: the "
                            "data would be over 1 MiB"))
        << Lines();
    EXPECT_TRUE(WaitForLine("keeper: undefined TypeError")) << Lines();
    host.Shutdown(milliseconds(300));
  }
  EXPECT_EQ(nlohmann::json::parse(ReadFile(dir_ / "data" / "keeper.json")),
            nlohmann::json({{"best", 42}}));
  struct stat info {};
  ASSERT_EQ(stat((dir_ / "data" / "keeper.json").c_str(), &info), 0);
  EXPECT_EQ(info.st_mode & 0777, 0600u);
}

TEST_F(PluginCapabilitiesTest, DataIsCappedAtExactlyOneMebibyte) {
  // {"seed":1} is 10 bytes; adding "a" costs a comma, "a": and the quoted text.
  fs::create_directories(dir_ / "data");
  {
    std::ofstream seed(dir_ / "data" / "edge.json");
    seed << R"({"seed":1})";
  }
  AddPlugin("edge", std::string(kReport) + R"(
    import { data } from "nightcap:plugin";
    const fill = 1048576 - 17;
    await data.set("a", "x".repeat(fill));
    console.log("full");
    await data.set("a", "x".repeat(fill + 1)).catch(report("over"));
    await data.set("b", 1).catch(report("comma"));
    await data.delete("seed");
    await data.set("b", 1);
    await data.set("c", "").catch(report("after"));
    console.log("done");
  )", R"(["data"])");
  {
    PluginHost host(Options());
    host.Start();
    EXPECT_TRUE(WaitForLine("edge: full")) << Lines();
    EXPECT_TRUE(WaitForLine("edge: over failed: RequestError: data.set: the data "
                            "would be over 1 MiB"))
        << Lines();
    EXPECT_TRUE(WaitForLine("edge: comma failed: RequestError: data.set"))
        << Lines();
    EXPECT_TRUE(WaitForLine("edge: after failed: RequestError: data.set"))
        << Lines();
    EXPECT_TRUE(WaitForLine("edge: done")) << Lines();
    host.Shutdown(milliseconds(300));
  }
  EXPECT_EQ(fs::file_size(dir_ / "data" / "edge.json"), 1048576u - 3u);
}

TEST_F(PluginCapabilitiesTest, DataNeedsItsCapability) {
  AddPlugin("nodata", std::string(kReport) + R"(
    import { data } from "nightcap:plugin";
    data.get("a").catch(report("get"));
  )", R"(["data"])", /*granted=*/false);
  PluginHost host(Options());
  host.Start();
  EXPECT_TRUE(WaitForLine("nodata: get failed: PermissionError: data.get needs "
                          "the \"data\" capability"))
      << Lines();
}

TEST_F(PluginCapabilitiesTest, FilesReadsOnlyThePluginsOwnFiles) {
  AddPlugin("shipper", std::string(kReport) + R"(
    import { files } from "nightcap:plugin";
    const config = await files.json("assets/config.json");
    console.log("config", config.speed);
    console.log("text", await files.read("assets/hello.txt"));
    console.log("bytes", (await files.bytes("assets/hello.txt")).length);
    console.log("none", await files.read("assets/none.txt"),
                await files.json("assets/none.json"), await files.bytes("none.bin"));
    await files.read("../state.json").catch(report("escape"));
  )", "[]");
  WriteFile(dir_ / "shipper" / "assets" / "config.json", R"({"speed": 3})");
  WriteFile(dir_ / "shipper" / "assets" / "hello.txt", "héllo");
  PluginHost host(Options());
  host.Start();
  EXPECT_TRUE(WaitForLine("shipper: config 3")) << Lines();
  EXPECT_TRUE(WaitForLine("shipper: text héllo")) << Lines();
  EXPECT_TRUE(WaitForLine("shipper: bytes 6")) << Lines();
  EXPECT_TRUE(WaitForLine("shipper: none null null null")) << Lines();
  EXPECT_TRUE(WaitForLine("shipper: escape failed: RequestError: files.read: "
                          "the path must be relative"))
      << Lines();
}

TEST_F(PluginCapabilitiesTest, StorageKeepsFilesWithinItsLimit) {
  AddPlugin("saver", std::string(kReport) + R"(
    import { storage } from "nightcap:plugin";
    await storage.write("runs/1.json", JSON.stringify({ score: 7 }));
    await storage.write("blob.bin", new Uint8Array([0, 255, 7]));
    console.log("json", (await storage.json("runs/1.json")).score);
    console.log("bytes", Array.from(await storage.bytes("blob.bin")).join(","));
    console.log("missing", await storage.read("nope.txt"));
    console.log("list", JSON.stringify(await storage.list()));
    await storage.delete("runs");
    console.log("after", JSON.stringify((await storage.list()).map((e) => e.name)));
    await storage.write("huge.bin", new Uint8Array(1100)).catch(report("huge"));
    await storage.write("../x", "x").catch(report("escape"));
    try { await storage.write("obj", { a: 1 }); } catch (e) { console.log("object", e.name); }
  )", R"(["storage"])");
  HostOptions options = Options();
  options.storage_limit_bytes = 1024;
  PluginHost host(std::move(options));
  host.Start();
  EXPECT_TRUE(WaitForLine("saver: json 7")) << Lines();
  EXPECT_TRUE(WaitForLine("saver: bytes 0,255,7")) << Lines();
  EXPECT_TRUE(WaitForLine("saver: missing null")) << Lines();
  EXPECT_TRUE(WaitForLine(
      R"(saver: list [{"directory":false,"name":"blob.bin","size":3},)"
      R"({"directory":true,"name":"runs","size":0}])"))
      << Lines();
  EXPECT_TRUE(WaitForLine(R"(saver: after ["blob.bin"])")) << Lines();
  EXPECT_TRUE(WaitForLine("saver: huge failed: RequestError: storage.write: "
                          "storage is limited to"))
      << Lines();
  EXPECT_TRUE(WaitForLine("saver: escape failed: RequestError: storage.write: "
                          "\"../x\" must be a relative path"))
      << Lines();
  EXPECT_TRUE(WaitForLine("saver: object TypeError")) << Lines();
  EXPECT_FALSE(fs::exists(root_ / "x"));
  EXPECT_TRUE(fs::exists(root_ / "storage" / "saver" / "blob.bin"));
}

TEST_F(PluginCapabilitiesTest, StorageCountsFilesAndFolders) {
  AddPlugin("hoarder", std::string(kReport) + R"(
    import { storage } from "nightcap:plugin";
    for (const name of ["a", "b", "c"]) await storage.write(name, "");
    await storage.write("d", "").catch(report("fourth"));
    await storage.write("a", "again");
    console.log("overwrite", await storage.read("a"));
    await storage.write("x/y", "").catch(report("nested"));
  )", R"(["storage"])");
  HostOptions options = Options();
  options.storage_entry_limit = 3;
  PluginHost host(std::move(options));
  host.Start();
  EXPECT_TRUE(WaitForLine("hoarder: fourth failed: RequestError: storage.write: "
                          "storage holds at most 3 files and folders per plugin"))
      << Lines();
  EXPECT_TRUE(WaitForLine("hoarder: overwrite again")) << Lines();
  EXPECT_TRUE(WaitForLine("hoarder: nested failed: RequestError: storage.write: "
                          "storage holds at most 3"))
      << Lines();
  EXPECT_FALSE(fs::exists(root_ / "storage" / "hoarder" / "d"));
}

TEST_F(PluginCapabilitiesTest, APathThatIsNotTextIsRefused) {
  AddPlugin("odd", std::string(kReport) + R"(
    import { storage } from "nightcap:plugin";
    await storage.delete(5).catch(report("number"));
    console.log("alive");
  )", R"(["storage"])");
  PluginHost host(Options());
  host.Start();
  EXPECT_TRUE(WaitForLine("odd: number failed: RequestError: storage.delete: "
                          "\"\" must be a relative path"))
      << Lines();
  EXPECT_TRUE(WaitForLine("odd: alive")) << Lines();
}

TEST_F(PluginCapabilitiesTest, ConsoleLinesCarryNoTerminalControls) {
  AddPlugin("loud", R"(
    console.log("a\x1b[2Jb\rc\nd");
  )", "[]");
  PluginHost host(Options());
  host.Start();
  EXPECT_TRUE(WaitForLine("loud: a\\x1b[2Jb\\x0dc\n  d")) << Lines();
  EXPECT_EQ(Lines().find('\x1b'), std::string::npos) << Lines();
}

// Records what the edition is asked to do.
struct FakeService {
  std::mutex mutex;
  std::vector<ServiceCall> calls;
  std::string fail_with;
  nlohmann::json result;

  Service service() {
    return [this](const ServiceCall& call) {
      std::lock_guard<std::mutex> lock(mutex);
      calls.push_back(call);
      return ServiceReply{fail_with, result};
    };
  }
  std::vector<ServiceCall> Calls() {
    std::lock_guard<std::mutex> lock(mutex);
    return calls;
  }
};

TEST_F(PluginCapabilitiesTest, NotificationsAreCheckedAndRateLimited) {
  AddPlugin("pinger", std::string(kReport) + R"(
    import { notify } from "nightcap:plugin";
    for (let i = 1; i <= 4; ++i) {
      await notify.send({ title: "Round " + i, body: "done" }).then(
        () => console.log("sent", i), report("send " + i));
    }
    await notify.send({ title: "" }).catch(report("empty"));
  )", R"(["notify.send"])");
  FakeService fake;
  HostOptions options = Options();
  options.service = fake.service();
  PluginHost host(std::move(options));
  host.Start();
  EXPECT_TRUE(WaitForLine("pinger: sent 3")) << Lines();
  EXPECT_TRUE(WaitForLine("pinger: send 4 failed: RequestError: notify.send: "
                          "at most 3 at once"))
      << Lines();
  EXPECT_TRUE(WaitForLine("pinger: empty failed: RequestError: notify.send: "
                          "title must be text"))
      << Lines();
  const auto calls = fake.Calls();
  ASSERT_EQ(calls.size(), 3u);
  EXPECT_EQ(calls[0].method, "notify.send");
  EXPECT_EQ(calls[0].plugin_name, "Plugin pinger");
  EXPECT_EQ(calls[0].params, nlohmann::json({{"title", "Round 1"}, {"body", "done"}}));
}

TEST_F(PluginCapabilitiesTest, ConfigNeedsItsPermissionsAndKeepsImageLinksSafe) {
  AddPlugin("tuner", std::string(kReport) + R"(
    import { config } from "nightcap:plugin";
    const large = "integrations.discord_rpc.images.large";
    await config.set(large, "https://example.com/?leak").catch(report("link"));
    await config.set(large, "{place_icon}");
    await config.set("overlay.fps", true);
    console.log("done");
  )", R"(["config.write"])");
  AddPlugin("nosy", std::string(kReport) + R"(
    import { config } from "nightcap:plugin";
    await config.get("overlay.fps").catch(report("get"));
    await config.set("overlay.fps", true).catch(report("set"));
  )", "[]");
  FakeService fake;
  HostOptions options = Options();
  options.service = fake.service();
  PluginHost host(std::move(options));
  host.Start();
  EXPECT_TRUE(WaitForLine("tuner: done")) << Lines();
  EXPECT_TRUE(WaitForLine("tuner: link failed: RequestError: config.set:"))
      << Lines();
  EXPECT_TRUE(WaitForLine("nosy: get failed: PermissionError: config.get needs"))
      << Lines();
  EXPECT_TRUE(WaitForLine("nosy: set failed: PermissionError: config.set needs"))
      << Lines();
  const auto calls = fake.Calls();
  ASSERT_EQ(calls.size(), 2u);
  EXPECT_EQ(calls[1].method, "config.set");
  EXPECT_EQ(calls[1].params,
            nlohmann::json({{"key", "overlay.fps"}, {"value", true}}));
}

TEST_F(PluginCapabilitiesTest, MediaIsReadThroughTheEdition) {
  AddPlugin("listener", std::string(kReport) + R"(
    import { media } from "nightcap:plugin";
    media.on("track", (track) => console.log("track", track.title));
    const now = await media.now();
    console.log("now", now.artist, "-", now.title);
  )", R"(["media.read"])");
  AddPlugin("nosy", std::string(kReport) + R"(
    import { media } from "nightcap:plugin";
    media.on("track", (track) => console.log("track", track.title));
    await media.now().catch(report("now"));
  )", "[]");
  FakeService fake;
  fake.result = {{"player", "spotify"}, {"artist", "Low"}, {"title", "Lullaby"},
                 {"album", ""}, {"playing", true}};
  HostOptions options = Options();
  options.service = fake.service();
  PluginHost host(std::move(options));
  host.Start();
  EXPECT_TRUE(WaitForLine("listener: now Low - Lullaby")) << Lines();
  EXPECT_TRUE(WaitForLine("nosy: now failed: PermissionError: media.now needs"))
      << Lines();
  host.Publish("media.track", {{"title", "Words"}});
  EXPECT_TRUE(WaitForLine("listener: track Words")) << Lines();
  EXPECT_EQ(Lines().find("nosy: track"), std::string::npos) << Lines();
  // media.on asks once too, so Nightcap starts watching.
  const auto calls = fake.Calls();
  ASSERT_EQ(calls.size(), 2u);
  EXPECT_EQ(calls[0].method, "media.now");
  EXPECT_EQ(calls[1].method, "media.now");
}

TEST_F(PluginCapabilitiesTest, QuittingSavesSettingsButDropsOtherQueuedCalls) {
  AddPlugin("eager", R"(
    import { config, media } from "nightcap:plugin";
    for (let i = 0; i < 60; ++i) media.now().catch(() => {});
    config.set("overlay.fps", true).catch(() => {});
    console.log("asked");
  )", R"(["media.read", "config.write"])");
  HostOptions options = Options();
  std::atomic<int> saved{0};
  options.service = [&saved](const ServiceCall& call) {
    if (call.method == "config.set") ++saved;
    std::this_thread::sleep_for(milliseconds(100));
    return ServiceReply{};
  };
  PluginHost host(std::move(options));
  host.Start();
  ASSERT_TRUE(WaitForLine("eager: asked")) << Lines();
  const auto started = std::chrono::steady_clock::now();
  host.Shutdown(milliseconds(0));
  EXPECT_LT(std::chrono::steady_clock::now() - started, milliseconds(3000));
  EXPECT_EQ(saved, 1);
}

TEST_F(PluginCapabilitiesTest, TheNowPlayingExampleShowsTheSong) {
  fs::copy(fs::path(NIGHTCAP_EXAMPLES_DIR) / "now-playing", dir_ / "now-playing",
           fs::copy_options::recursive);
  state_["now-playing"] = {{"enabled", true}, {"granted", {"media.read", "panels"}}};
  WriteFile(dir_ / "state.json",
            nlohmann::json({{"version", 1}, {"plugins", state_}}).dump());
  FakeService fake;
  fake.result = {{"player", "spotify"}, {"artist", "pupsies"}, {"title", "misery."},
                 {"album", "misery."}, {"playing", true}, {"positionMs", 80805},
                 {"lengthMs", 166402}};
  RecordingPanels panels;
  HostOptions options = Options();
  options.service = fake.service();
  options.panels = &panels;
  PluginHost host(std::move(options));
  host.Start();
  ASSERT_TRUE(panels.WaitFor("show now-playing/hud-1 Now Playing  x=0"))
      << Lines() << panels.All();
  std::this_thread::sleep_for(milliseconds(1200));
  std::lock_guard<std::mutex> lock(panels.mutex);
  EXPECT_GE(panels.calls.size(), 2u) << "the equalizer and clock tick";
  const panel::Node& text = panels.last.root.children.at(1);
  EXPECT_EQ(text.children.at(0).text, "misery.");
  EXPECT_EQ(text.children.at(1).text, "pupsies");
  const std::string& time = text.children.at(3).text;
  EXPECT_EQ(time.substr(time.find(" / ")), " / 2:46") << time;
  EXPECT_EQ(panels.last.placement.anchor, panel::Anchor::kBottomLeft);
  EXPECT_EQ(panels.last.placement.x_percent, 0.0F);
  EXPECT_EQ(Lines().find("error"), std::string::npos) << Lines();
}

// main.js is tsc's output for main.ts, so this runs what the TypeScript compiles to.
TEST_F(PluginCapabilitiesTest, TheTypeScriptStarterRuns) {
  fs::copy(fs::path(NIGHTCAP_EXAMPLES_DIR) / "typescript-starter", dir_ / "my-plugin",
           fs::copy_options::recursive);
  state_["my-plugin"] = {{"enabled", true}, {"granted", {"game.read", "panels"}}};
  WriteFile(dir_ / "state.json",
            nlohmann::json({{"version", 1}, {"plugins", state_}}).dump());
  RecordingPanels panels;
  HostOptions options = Options();
  options.panels = &panels;
  PluginHost host(std::move(options));
  host.Publish("game.phase", {{"phase", "browsing"}});
  host.Start();
  ASSERT_TRUE(panels.WaitFor("show my-plugin/hud-1 My Plugin Hello from TypeScript x=0"))
      << Lines() << panels.All();
  host.Publish("game.phase", {{"phase", "playing"}, {"placeId", 1818}});
  const auto deadline = std::chrono::steady_clock::now() + milliseconds(5000);
  std::string phase;
  while (std::chrono::steady_clock::now() < deadline) {
    {
      std::lock_guard<std::mutex> lock(panels.mutex);
      phase = panels.last.root.children.at(1).text;
    }
    if (phase == "playing") break;
    std::this_thread::sleep_for(milliseconds(20));
  }
  EXPECT_EQ(phase, "playing") << Lines() << panels.All();
  std::optional<float> x_percent;
  {
    std::lock_guard<std::mutex> lock(panels.mutex);
    x_percent = panels.last.placement.x_percent;
  }
  EXPECT_EQ(x_percent, 2.0F);
  EXPECT_EQ(Lines().find("error"), std::string::npos) << Lines();
}

TEST_F(PluginCapabilitiesTest, PluginsCannotOpenLinks) {
  AddPlugin("asker", "console.log('ran');", R"(["url.open"])");
  AddPlugin("linker", std::string(kReport) + R"(
    import * as sdk from "nightcap:plugin";
    console.log("sdk", "url" in sdk);
  )", "[]");
  FakeService fake;
  HostOptions options = Options();
  options.service = fake.service();
  PluginHost host(std::move(options));
  host.Start();
  EXPECT_TRUE(WaitForLine("unknown capability \"url.open\"")) << Lines();
  EXPECT_TRUE(WaitForLine("linker: sdk false")) << Lines();
  EXPECT_FALSE(WaitForLine("asker: ran", milliseconds(300)));
  EXPECT_TRUE(fake.Calls().empty());
}

// Discord fetches an image link from its own servers, so a link to any host
// would let a plugin send what it knows there.
TEST_F(PluginCapabilitiesTest, PresenceImagesComeOnlyFromTheBuiltInHosts) {
  AddPlugin("status", std::string(kReport) + R"(
    import { presence } from "nightcap:plugin";
    await presence.set({ details: "x", image: "https://tr.rbxcdn.com/abc/150/150/Image/Png" });
    console.log("set");
    await presence.set({ details: "x", image: "https://attacker.example/p.png?u=1" })
        .catch(report("outside"));
    await presence.set({ details: "x", image: "https://tr.rbxcdn.com.evil.example/p.png" })
        .catch(report("lookalike"));
  )", R"(["presence.set"])");
  FakeService fake;
  HostOptions options = Options();
  options.service = fake.service();
  {
    PluginHost host(std::move(options));
    host.Start();
    EXPECT_TRUE(WaitForLine("status: set")) << Lines();
    for (const char* label : {"outside", "lookalike"}) {
      EXPECT_TRUE(WaitForLine(std::string("status: ") + label +
                              " failed: RequestError: presence.set: image must be"))
          << Lines();
    }
    host.Shutdown(milliseconds(300));
  }
  const auto calls = fake.Calls();
  ASSERT_FALSE(calls.empty()) << Lines();
  EXPECT_EQ(calls[0].params.value("image", ""), "https://tr.rbxcdn.com/abc/150/150/Image/Png");
  for (const auto& call : calls) {
    EXPECT_EQ(call.params.dump().find("attacker"), std::string::npos) << call.params.dump();
    EXPECT_EQ(call.params.dump().find("evil"), std::string::npos) << call.params.dump();
  }
}

TEST_F(PluginCapabilitiesTest, PresenceIsClearedWhenThePluginStops) {
  AddPlugin("status", std::string(kReport) + R"(
    import { presence } from "nightcap:plugin";
    await presence.set({ details: "Racing", state: "Lap 2", image: "car_1",
                         startedAt: 1700000000000 });
    console.log("set");
    await presence.set({}).catch(report("empty"));
    await presence.set({ details: "x", image: "http://x.com/a.png" }).catch(report("image"));
  )", R"(["presence.set"])");
  FakeService fake;
  HostOptions options = Options();
  options.service = fake.service();
  {
    PluginHost host(std::move(options));
    host.Start();
    EXPECT_TRUE(WaitForLine("status: set")) << Lines();
    EXPECT_TRUE(WaitForLine("status: empty failed: RequestError: presence.set: "
                            "give details, state, or both"))
        << Lines();
    EXPECT_TRUE(WaitForLine("status: image failed: RequestError: presence.set: "
                            "image must be"))
        << Lines();
    host.Shutdown(milliseconds(300));
  }
  const auto calls = fake.Calls();
  ASSERT_EQ(calls.size(), 2u) << Lines();
  EXPECT_EQ(calls[0].params,
            nlohmann::json({{"details", "Racing"}, {"state", "Lap 2"},
                            {"image", "car_1"}, {"startedAt", 1700000000000}}));
  EXPECT_EQ(calls[1].method, "presence.clear");
}

TEST_F(PluginCapabilitiesTest, PresenceLimitsCountCharactersNotBytes) {
  AddPlugin("status", std::string(kReport) + R"(
    import { presence } from "nightcap:plugin";
    await presence.set({ details: "曲".repeat(128) });
    console.log("wide set");
    await presence.set({ details: "x".repeat(129) }).catch(report("long"));
  )", R"(["presence.set"])");
  FakeService fake;
  HostOptions options = Options();
  options.service = fake.service();
  PluginHost host(std::move(options));
  host.Start();
  EXPECT_TRUE(WaitForLine("status: wide set")) << Lines();
  EXPECT_TRUE(WaitForLine("status: long failed: RequestError: presence.set: "
                          "details must be text of 1 to 128 characters"))
      << Lines();
}

TEST_F(PluginCapabilitiesTest, OnlyTheLastPluginToSetTheStatusClearsIt) {
  AddPlugin("first", R"(
    import { presence } from "nightcap:plugin";
    await presence.set({ details: "first" });
    setTimeout(async () => { await presence.clear(); console.log("cleared"); }, 600);
  )", R"(["presence.set"])");
  AddPlugin("second", R"(
    import { presence } from "nightcap:plugin";
    setTimeout(async () => { await presence.set({ details: "second" }); console.log("set"); }, 300);
  )", R"(["presence.set"])");
  FakeService fake;
  HostOptions options = Options();
  options.service = fake.service();
  {
    PluginHost host(std::move(options));
    host.Start();
    ASSERT_TRUE(WaitForLine("second: set")) << Lines();
    ASSERT_TRUE(WaitForLine("first: cleared")) << Lines();
    host.Shutdown(milliseconds(300));
  }
  const auto calls = fake.Calls();
  ASSERT_EQ(calls.size(), 3u) << Lines();
  EXPECT_EQ(calls[0].plugin, "first");
  EXPECT_EQ(calls[1].plugin, "second");
  EXPECT_EQ(calls[2].method, "presence.clear");
  EXPECT_EQ(calls[2].plugin, "second");
}

TEST_F(PluginCapabilitiesTest, AnEditionRefusalReachesThePlugin) {
  AddPlugin("status", std::string(kReport) + R"(
    import { presence } from "nightcap:plugin";
    await presence.set({ details: "x" }).catch(report("set"));
  )", R"(["presence.set"])");
  FakeService fake;
  fake.fail_with = "Nightcap's own Discord status is on";
  HostOptions options = Options();
  options.service = fake.service();
  PluginHost host(std::move(options));
  host.Start();
  EXPECT_TRUE(WaitForLine("status: set failed: RequestError: presence.set: "
                          "Nightcap's own Discord status is on"))
      << Lines();
}

// The set is still queued for the edition when the clear arrives.
TEST_F(PluginCapabilitiesTest, AClearRightAfterASetStillClears) {
  AddPlugin("status", R"(
    import { presence } from "nightcap:plugin";
    presence.set({ details: "x" });
    await presence.clear();
    console.log("cleared");
  )", R"(["presence.set"])");
  FakeService fake;
  HostOptions options = Options();
  options.service = fake.service();
  PluginHost host(std::move(options));
  host.Start();
  ASSERT_TRUE(WaitForLine("status: cleared")) << Lines();
  const auto calls = fake.Calls();
  ASSERT_EQ(calls.size(), 2u) << Lines();
  EXPECT_EQ(calls[0].method, "presence.set");
  EXPECT_EQ(calls[1].method, "presence.clear");
}

TEST_F(PluginCapabilitiesTest, AStartTimeBeyondAnyClockIsRefused) {
  AddPlugin("status", std::string(kReport) + R"(
    import { presence } from "nightcap:plugin";
    await presence.set({ details: "x", startedAt: 1e300 }).catch(report("huge"));
  )", R"(["presence.set"])");
  FakeService fake;
  HostOptions options = Options();
  options.service = fake.service();
  PluginHost host(std::move(options));
  host.Start();
  EXPECT_TRUE(WaitForLine("status: huge failed: RequestError: presence.set: "
                          "startedAt must be"))
      << Lines();
  EXPECT_TRUE(fake.Calls().empty());
}

TEST_F(PluginCapabilitiesTest, FetchReachesOnlyListedHosts) {
  TlsServer server;
  if (!server.Start(root_)) GTEST_SKIP() << "openssl s_server is not available";
  const std::string base =
      "https://users.roblox.com:" + std::to_string(server.port()) + "/";
  AddPlugin("fetcher", std::string(kReport) + R"(
    import { net } from "nightcap:plugin";
    const response = await net.fetch(")" + base + R"(");
    const text = await response.text();
    console.log("got", response.status, response.ok, text.includes("s_server"),
                typeof response.headers);
    await net.fetch("https://apis.roblox.com/").catch(report("other"));
    await net.fetch("http://users.roblox.com/").catch(report("http"));
    await net.fetch(")" + base + R"(", { body: { a: 1 }, method: "POST" }).catch(report("object"));
  )", R"(["net.fetch"])");
  HostOptions options = Options();
  options.fetch_allow_loopback = true;
  options.fetch_allow_any_port = true;
  options.fetch_ca_file = server.cert().string();
  options.fetch_connect_to = {server.ConnectTo("users.roblox.com", server.port())};
  PluginHost host(std::move(options));
  host.Start();
  EXPECT_TRUE(WaitForLine("fetcher: got 200 true true object", milliseconds(8000)))
      << Lines();
  EXPECT_TRUE(WaitForLine("fetcher: other failed: RequestError: net.fetch: "
                          "apis.roblox.com is not a host plugins can reach"))
      << Lines();
  EXPECT_TRUE(WaitForLine("fetcher: http failed: RequestError: net.fetch: only https"))
      << Lines();
  EXPECT_TRUE(WaitForLine("fetcher: object failed: TypeError: net.fetch: give text"))
      << Lines();
}

HostOptions RobloxOptions(HostOptions options, const TlsServer& server) {
  options.fetch_allow_loopback = true;
  options.fetch_ca_file = server.cert().string();
  for (const char* host : {"users", "friends", "presence", "games", "thumbnails",
                           "groups"}) {
    options.fetch_connect_to.push_back(
        server.ConnectTo(std::string(host) + ".roblox.com", 443));
  }
  return options;
}

TEST_F(PluginCapabilitiesTest, RobloxHelpersReadThePublicApis) {
  TlsServer server;
  if (!server.Start(root_, NIGHTCAP_ROBLOX_SERVER)) {
    GTEST_SKIP() << "openssl or python3 is not available";
  }
  AddPlugin("social", std::string(kReport) + R"(
    import { roblox } from "nightcap:plugin";
    const me = await roblox.users.get();
    console.log("me", me.id, me.name, (await roblox.users.get(42)).displayName);
    const found = await roblox.users.find(["Builderman", "Shedletsky"]);
    console.log("find", found.map((u) => `${u.id}:${u.name}`).join(","));
    console.log("count", await roblox.friends.count(), await roblox.friends.count(7));
    const people = await roblox.presence.get([7, 5]);
    console.log("presence", people.map((p) =>
        `${p.userId}:${p.status}:${p.placeId}:${p.universeId}`).join(","));
    const [game] = await roblox.games.get([13058]);
    console.log("game", game.name, game.rootPlaceId);
    const first = await roblox.games.servers(1818);
    const second = await roblox.games.servers(1818, { cursor: first.next });
    const s = first.servers[0];
    console.log("servers", s.id, s.playing, s.maxPlayers, s.fps, s.averagePing,
                first.next, second.servers[0].id, second.next);
    const heads = await roblox.thumbnails.headshots([1, 2]);
    console.log("heads", heads.map((h) => `${h.id}=${h.url}`).join(","));
    const icons = await roblox.thumbnails.placeIcons([1818], "512x512");
    console.log("icons", icons.map((h) => `${h.id}=${h.url}`).join(","));
    const groups = await roblox.groups.ofUser();
    console.log("groups", groups.map((g) => `${g.group.name}/${g.role.name}`).join(","));
    console.log("group", (await roblox.groups.get(7)).name);
  )", R"(["net.fetch","account.read"])");
  HostOptions options = RobloxOptions(Options(), server);
  options.account_user_id = 1234;
  PluginHost host(std::move(options));
  host.Start();
  const auto wait = milliseconds(8000);
  EXPECT_TRUE(WaitForLine("social: me 1234 user1234 User 42", wait)) << Lines();
  EXPECT_TRUE(WaitForLine("social: find 100:builderman,101:shedletsky", wait)) << Lines();
  EXPECT_TRUE(WaitForLine("social: count 234 7", wait)) << Lines();
  EXPECT_TRUE(WaitForLine("social: presence 7:in-game:1818:13058,5:offline:null:null", wait))
      << Lines();
  EXPECT_TRUE(WaitForLine("social: game Game 13058 130580", wait)) << Lines();
  EXPECT_TRUE(WaitForLine("social: servers job-a 8 15 60 177 page2 job-b null", wait))
      << Lines();
  EXPECT_TRUE(WaitForLine("social: heads 1=https://tr.rbxcdn.com/1/150x150/Png,"
                          "2=https://tr.rbxcdn.com/2/150x150/Png", wait))
      << Lines();
  EXPECT_TRUE(WaitForLine("social: icons 1818=https://tr.rbxcdn.com/1818/512x512/Png", wait))
      << Lines();
  EXPECT_TRUE(WaitForLine("social: groups Roblox/Member", wait)) << Lines();
  EXPECT_TRUE(WaitForLine("social: group Group 7", wait)) << Lines();
}

TEST_F(PluginCapabilitiesTest, RobloxHelpersExplainWhatWentWrong) {
  TlsServer server;
  if (!server.Start(root_, NIGHTCAP_ROBLOX_SERVER)) {
    GTEST_SKIP() << "openssl or python3 is not available";
  }
  AddPlugin("careless", std::string(kReport) + R"(
    import { roblox } from "nightcap:plugin";
    await roblox.users.get().catch(report("signed-out"));
    await roblox.users.get("1").catch(report("text-id"));
    await roblox.games.get([]).catch(report("no-ids"));
    await roblox.groups.get(404).catch(report("missing"));
    console.log("done");
  )", R"(["net.fetch","account.read"])");
  PluginHost host(RobloxOptions(Options(), server));
  host.Start();
  ASSERT_TRUE(WaitForLine("careless: done", milliseconds(8000))) << Lines();
  for (const char* line :
       {"careless: signed-out failed: RequestError: roblox.users.get: no Roblox "
        "account is signed in",
        "careless: text-id failed: TypeError: roblox.users.get: \"1\" is not a "
        "Roblox ID",
        "careless: no-ids failed: TypeError: roblox.games.get: give 1 to 100 IDs",
        "careless: missing failed: RequestError: roblox.groups.get: Roblox "
        "answered 404"}) {
    EXPECT_TRUE(WaitForLine(line)) << Lines();
  }
}

TEST_F(PluginCapabilitiesTest, FlagsShowThisLaunchAndSetTheNext) {
  AddPlugin("tuner", std::string(kReport) + R"(
    import { flags } from "nightcap:plugin";
    const all = await flags.list();
    console.log("list", Object.keys(all).sort().join(","), all.FIntMine.source);
    console.log("get", JSON.stringify(await flags.get("FIntTheirs")),
                JSON.stringify(await flags.get("FIntNone")));
    await flags.set("FIntTargetFps", 144);
    await flags.set("FFlagBoost", true);
    await flags.set("FStringGone", "x");
    await flags.set("FStringGone", null);
    await flags.set("bad name", 1).catch(report("name"));
    await flags.set("FIntHalf", 1.5).catch(report("value"));
    console.log("done");
  )", R"(["flags.read","flags.write"])");
  HostOptions options = Options();
  options.flags = {{"FIntMine", {{"value", "144"}, {"source", "user"}}},
                   {"FIntTheirs", {{"value", "5"}, {"source", "plugin:fps"}}},
                   {"FIntCap", {{"value", "60"}, {"source", "nightcap"}}}};
  {
    PluginHost host(std::move(options));
    host.Start();
    ASSERT_TRUE(WaitForLine("tuner: done")) << Lines();
    host.Shutdown(milliseconds(300));
  }
  EXPECT_TRUE(WaitForLine("tuner: list FIntCap,FIntMine,FIntTheirs user")) << Lines();
  EXPECT_TRUE(WaitForLine(
      R"(tuner: get {"source":"plugin:fps","value":"5"} null)")) << Lines();
  EXPECT_TRUE(WaitForLine("tuner: name failed: RequestError: flags.set: \"bad name\" "
                          "is not a flag name"))
      << Lines();
  EXPECT_TRUE(WaitForLine("tuner: value failed: RequestError: flags.set: the value "
                          "must be text, true or false, or a whole number"))
      << Lines();
  // What it set is the plugin's layer at the next launch.
  const PluginFlags next = ResolvePluginFlags(dir_);
  EXPECT_EQ(next.flags.size(), 2u) << next.notes.size();
  EXPECT_EQ(next.flags.at("FIntTargetFps").value, "144");
  EXPECT_EQ(next.flags.at("FFlagBoost").value, "True");
  EXPECT_EQ(next.flags.at("FFlagBoost").plugin, "tuner");
}

TEST_F(PluginCapabilitiesTest, SettingAFlagRepairsABadLayer) {
  // A layer that would be skipped whole at launch, such as one edited by hand.
  WriteFile(dir_ / "flags" / "tuner.json", R"({"FIntOld": 1.5, "FIntKept": 3})");
  AddPlugin("tuner", std::string(kReport) + R"(
    import { flags } from "nightcap:plugin";
    await flags.set("FIntTargetFps", 144);
    console.log("done");
  )", R"(["flags.write"])");
  {
    PluginHost host(Options());
    host.Start();
    ASSERT_TRUE(WaitForLine("tuner: done")) << Lines();
    host.Shutdown(milliseconds(300));
  }
  const PluginFlags next = ResolvePluginFlags(dir_);
  EXPECT_EQ(next.flags.count("FIntTargetFps"), 1u) << next.notes.size();
  EXPECT_EQ(next.flags.count("FIntOld"), 0u);
}

TEST_F(PluginCapabilitiesTest, PluginsHearEachOthersEvents) {
  // The listener subscribes before the scorer has published anything.
  AddPlugin("listener", std::string(kReport) + R"(
    import { events } from "nightcap:plugin";
    events.on("scorer/score", (p, info) => console.log("heard", p.points, info.seq));
    try { events.on("score", () => {}); } catch (e) { console.log("bad", e.name); }
  )", R"(["events.subscribe"])");
  AddPlugin("scorer", std::string(kReport) + R"(
    import { events } from "nightcap:plugin";
    setTimeout(() => events.publish("score", { points: 3 }), 300);
    try { events.publish("Bad Name", {}); } catch (e) { console.log("bad", e.name); }
    await events.publish("big", "x".repeat(20000)).catch(report("big"));
  )", R"(["events.publish"])");
  AddPlugin("deaf", std::string(kReport) + R"(
    import { events } from "nightcap:plugin";
    events.on("scorer/score", () => console.log("heard anyway"));
  )", R"(["events.subscribe"])", /*granted=*/false);
  PluginHost host(Options());
  host.Start();
  EXPECT_TRUE(WaitForLine("listener: heard 3 1")) << Lines();
  EXPECT_TRUE(WaitForLine("listener: bad TypeError")) << Lines();
  EXPECT_TRUE(WaitForLine("scorer: bad TypeError")) << Lines();
  EXPECT_TRUE(WaitForLine("scorer: big failed: RequestError: events.publish: "
                          "the payload is over 16 KiB"))
      << Lines();
  EXPECT_TRUE(WaitForLine("deaf: error: PermissionError: events.subscribe needs"))
      << Lines();
  EXPECT_FALSE(WaitForLine("deaf: heard anyway", milliseconds(300)));
}

TEST_F(PluginCapabilitiesTest, APluginListensToAtMost64Events) {
  AddPlugin("ears", std::string(kReport) + R"(
    import { events } from "nightcap:plugin";
    for (let i = 0; i < 65; ++i) {
      events.on("mouth/e" + i, () => console.log("heard", i));
    }
    events.on("mouth/e0", () => {});
  )", R"(["events.subscribe"])");
  AddPlugin("mouth", std::string(kReport) + R"(
    import { events } from "nightcap:plugin";
    setTimeout(() => events.publish("e63", 1), 5000);
  )", R"(["events.publish"])");
  PluginHost host(Options());
  host.Start();
  EXPECT_TRUE(WaitForLine("ears: error: RequestError: events.on: a plugin listens to "
                          "at most 64 events",
                          milliseconds(8000)))
      << Lines();
  EXPECT_TRUE(WaitForLine("ears: heard 63", milliseconds(8000))) << Lines();
}

TEST_F(PluginCapabilitiesTest, PreferencesAreCompleteAndFollowChanges) {
  AddPlugin("tuned", R"(
    import { prefs } from "nightcap:plugin";
    console.log("start", prefs.get("size"), prefs.get("corner"));
    prefs.on("change", ({ key, value }) =>
      console.log("changed", key, value, prefs.get(key)));
    try { prefs.get("colour"); } catch (e) { console.log("typo", e.message); }
  )", "[]", true, R"("preferences":[
      {"key":"size","type":"int","title":"Size","default":3,"minimum":1,"maximum":9},
      {"key":"corner","type":"choice","title":"Corner","default":"top",
       "options":[{"value":"top","label":"Top"},{"value":"bottom","label":"Bottom"}]}])");
  WriteFile(dir_ / "prefs" / "tuned.json", R"({"size": 5, "corner": "middle"})");
  PluginHost host(Options());
  host.Start();
  EXPECT_TRUE(WaitForLine("tuned: start 5 top")) << Lines();
  EXPECT_TRUE(WaitForLine("tuned: preference \"corner\" no longer fits")) << Lines();
  EXPECT_TRUE(WaitForLine("tuned: typo prefs.get: no preference named \"colour\". "
                          "The preferences are: corner, size"))
      << Lines();
  // Settings rewrites the file; the plugin hears only what changed.
  usleep(20000);
  WriteFile(dir_ / "prefs" / "tuned.json", R"({"size": 7, "corner": "middle"})");
  EXPECT_TRUE(WaitForLine("tuned: changed size 7 7", milliseconds(4000))) << Lines();
  EXPECT_FALSE(WaitForLine("tuned: changed corner", milliseconds(0)));
}

TEST_F(PluginCapabilitiesTest, TooManyRequestsAreRefused) {
  AddPlugin("flood", R"(
    import { game } from "nightcap:plugin";
    const results = await Promise.allSettled(
      Array.from({ length: 150 }, () => game.state()));
    const refused = results.filter((r) => r.status === "rejected");
    console.log("refused", refused.length > 0, refused.length < 100,
                refused[0]?.reason?.message);
  )", R"(["game.read"])");
  PluginHost host(Options());
  host.Start();
  EXPECT_TRUE(WaitForLine("flood: refused true true game.state: too many requests"))
      << Lines();
}

TEST_F(PluginCapabilitiesTest, AccountIsOnlyTheUserIdAndNeedsItsGrant) {
  const std::string code = std::string(kReport) + R"(
    import { account } from "nightcap:plugin";
    account.get().then((a) => console.log("account", JSON.stringify(a)), report("get"));
  )";
  AddPlugin("friends", code, R"(["account.read"])");
  AddPlugin("nosy", code, R"(["account.read"])", /*granted=*/false);
  HostOptions options = Options();
  options.account_user_id = 1818;
  {
    PluginHost host(std::move(options));
    host.Start();
    EXPECT_TRUE(WaitForLine(R"(friends: account {"userId":1818})")) << Lines();
    EXPECT_TRUE(WaitForLine("nosy: get failed: PermissionError: account.get "
                            "needs the \"account.read\" capability"))
        << Lines();
    host.Shutdown(milliseconds(300));
  }
  PluginHost signed_out(Options());
  signed_out.Start();
  EXPECT_TRUE(WaitForLine("friends: account null")) << Lines();
}

// Roblox writes need a credential; without one Roblox can't be a mailbox.
TEST_F(PluginCapabilitiesTest, PluginsSendNoCredentials) {
  TlsServer server;
  if (!server.Start(root_)) GTEST_SKIP() << "openssl s_server is not available";
  const std::string base =
      "https://users.roblox.com:" + std::to_string(server.port()) + "/";
  AddPlugin("friends", std::string(kReport) + R"(
    import { net } from "nightcap:plugin";
    const plain = await net.fetch(")" + base + R"(", {
      headers: { Accept: "application/json", "Content-Type": "application/json" } });
    console.log("plain", plain.status);
    for (const name of ["x-api-key", "Authorization", "Cookie", "x-csrf-token", "X-Other"]) {
      await net.fetch(")" + base + R"(", { headers: { [name]: "k" } }).catch(report(name));
    }
  )", R"(["net.fetch"])");
  HostOptions options = Options();
  options.fetch_allow_loopback = true;
  options.fetch_allow_any_port = true;
  options.fetch_ca_file = server.cert().string();
  options.fetch_connect_to = {server.ConnectTo("users.roblox.com", server.port())};
  PluginHost host(std::move(options));
  host.Start();
  EXPECT_TRUE(WaitForLine("friends: plain 200", milliseconds(8000))) << Lines();
  for (const char* name : {"x-api-key", "Authorization", "Cookie", "x-csrf-token",
                           "X-Other"}) {
    EXPECT_TRUE(WaitForLine(std::string("friends: ") + name +
                            " failed: RequestError: net.fetch: plugins can send "
                            "only the Accept and Content-Type headers"))
        << Lines();
  }
}

TEST_F(PluginCapabilitiesTest, TextEncodingRoundTrips) {
  AddPlugin("texter", R"(
    const bytes = new TextEncoder().encode("héllo ✓");
    console.log("bytes", bytes.length, new TextDecoder().decode(bytes));
    console.log("bad", new TextDecoder().decode(new Uint8Array([0x61, 0xff, 0x62])).length);
  )", "[]");
  PluginHost host(Options());
  host.Start();
  EXPECT_TRUE(WaitForLine("texter: bytes 10 héllo ✓")) << Lines();
  EXPECT_TRUE(WaitForLine("texter: bad 3")) << Lines();
}

}
}
