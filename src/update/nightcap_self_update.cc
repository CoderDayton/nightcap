#include "update/nightcap_self_update.h"

#include <fcntl.h>
#include <openssl/evp.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <memory>
#include <nlohmann/json.hpp>

#include "update/file_lock.h"
#include "update/nightcap_release.h"
#include "update/state_file.h"

extern char** environ;

namespace mocktail::update {
namespace {

using Path = std::filesystem::path;

constexpr std::size_t kMaxAssetBytes = std::size_t{1} << 30;
constexpr std::size_t kMaxSumsBytes = 64 * 1024;
const std::vector<std::string> kDownloadHosts = {
    "github.com", "release-assets.githubusercontent.com",
    "objects.githubusercontent.com"};

bool Fail(std::string* error, std::string message) {
  if (error != nullptr) *error = std::move(message);
  return false;
}

void Say(int descriptor, const std::string& message) {
  if (descriptor < 0) return;
  const std::string packet = "P" + message;
  (void)send(descriptor, packet.data(), packet.size(), MSG_NOSIGNAL);
}

Path StoreRoot(const NightcapUpdaterEnvironment& env) {
  return env.data_root / "self-update";
}

HttpTransferRequest SmallRequest(std::string url, std::size_t limit) {
  HttpTransferRequest request;
  request.url = std::move(url);
  request.allowed_hosts = kDownloadHosts;
  request.maximum_bytes = limit;
  request.connect_timeout_ms = 5000;
  request.transfer_timeout_ms = 20000;
  request.maximum_attempts = 2;
  return request;
}

std::string StringField(const nlohmann::json& object, const char* key) {
  const auto it = object.find(key);
  return it != object.end() && it->is_string() ? it->get<std::string>()
                                               : std::string();
}

std::optional<std::string> Sha256File(const Path& file) {
  const int descriptor = open(file.c_str(), O_RDONLY | O_CLOEXEC);
  if (descriptor < 0) return std::nullopt;
  std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(
      EVP_MD_CTX_new(), EVP_MD_CTX_free);
  bool ok = context && EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr);
  std::vector<unsigned char> buffer(1 << 16);
  while (ok) {
    const ssize_t got = read(descriptor, buffer.data(), buffer.size());
    if (got == 0) break;
    if (got < 0) {
      ok = errno == EINTR;
      continue;
    }
    ok = EVP_DigestUpdate(context.get(), buffer.data(),
                          static_cast<std::size_t>(got)) == 1;
  }
  close(descriptor);
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned int length = 0;
  if (!ok || EVP_DigestFinal_ex(context.get(), digest, &length) != 1) {
    return std::nullopt;
  }
  std::string hex;
  constexpr char kDigits[] = "0123456789abcdef";
  for (unsigned int i = 0; i < length; ++i) {
    hex.push_back(kDigits[digest[i] >> 4]);
    hex.push_back(kDigits[digest[i] & 15]);
  }
  return hex;
}

bool CopyFile(const Path& from, const Path& to, std::string* error) {
  const int in = open(from.c_str(), O_RDONLY | O_CLOEXEC);
  if (in < 0) return Fail(error, "cannot read " + from.string() + ": " + std::strerror(errno));
  const int out = open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
  if (out < 0) {
    const int saved = errno;
    close(in);
    return Fail(error, "cannot create " + to.string() + ": " + std::strerror(saved));
  }
  std::string failure;
  std::vector<char> buffer(1 << 16);
  for (;;) {
    const ssize_t got = read(in, buffer.data(), buffer.size());
    if (got == 0) break;
    if (got < 0) {
      if (errno == EINTR) continue;
      failure = "cannot read " + from.string() + ": " + std::strerror(errno);
      break;
    }
    for (ssize_t done = 0; done < got && failure.empty();) {
      const ssize_t wrote = write(out, buffer.data() + done,
                                  static_cast<std::size_t>(got - done));
      if (wrote < 0 && errno == EINTR) continue;
      if (wrote <= 0) {
        failure = "cannot write " + to.string() + ": " + std::strerror(errno);
      } else {
        done += wrote;
      }
    }
    if (!failure.empty()) break;
  }
  if (failure.empty() && fsync(out) != 0) {
    failure = "cannot sync " + to.string() + ": " + std::strerror(errno);
  }
  close(in);
  if (close(out) != 0 && failure.empty()) {
    failure = "cannot write " + to.string() + ": " + std::strerror(errno);
  }
  if (!failure.empty()) {
    (void)unlink(to.c_str());
    return Fail(error, failure);
  }
  return true;
}

void SyncDirectory(const Path& directory) {
  const int descriptor =
      open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (descriptor < 0) return;
  (void)fsync(descriptor);
  close(descriptor);
}

std::string PkexecFailure(int status) {
  if (status == 126) return "the administrator prompt was dismissed";
  if (status == 127) {
    return "the administrator password was not accepted, or no "
           "authentication agent is running";
  }
  if (status < 0) return "the package manager could not be started";
  return "the package manager exited with status " + std::to_string(status);
}

std::optional<NightcapRelease> FetchLatest(
    const NightcapUpdaterEnvironment& env, std::string* error) {
  HttpTransferRequest request = SmallRequest(kNightcapLatestReleaseUrl, 512 * 1024);
  request.allowed_hosts = {"api.github.com"};
  request.headers = {"Accept: application/vnd.github+json"};
  const HttpBytesResult reply = env.fetch(request);
  if (!reply) {
    Fail(error, "cannot reach GitHub: " + reply.error);
    return std::nullopt;
  }
  auto release = ParseLatestRelease(reply.bytes, error);
  if (!release) return std::nullopt;
  nlohmann::json assets = nlohmann::json::array();
  for (const ReleaseAsset& asset : release->assets) assets.push_back(asset.name);
  std::error_code ignored;
  std::filesystem::create_directories(StoreRoot(env), ignored);
  (void)WriteStateFile(StoreRoot(env) / "latest.json",
                       {{"checked_at", env.now()},
                        {"version", release->version},
                        {"page", release->page},
                        {"assets", assets}});
  return release;
}

// A release this process is too old to be, installed by an earlier run of
// this same install; another copy's update does not replace this one.
std::string PendingVersion(const NightcapUpdaterEnvironment& env) {
  const nlohmann::json installed =
      ReadStateFile(StoreRoot(env) / "installed.json");
  if (!installed.is_object() ||
      StringField(installed, "kind") != InstallKindName(env.method.kind) ||
      StringField(installed, "appimage") != env.method.appimage.string()) {
    return {};
  }
  const std::string version = StringField(installed, "version");
  return CompareVersions(version, env.running_version).value_or(0) > 0
             ? version
             : std::string();
}

struct Verified {
  std::string asset;
  std::string sha256;
  const ReleaseAsset* file = nullptr;
};

std::optional<Verified> VerifyRelease(const NightcapUpdaterEnvironment& env,
                                      const NightcapRelease& release,
                                      std::string* error) {
  const auto name = AssetNameFor(env.method, release.version);
  const ReleaseAsset* asset = name ? release.Find(*name) : nullptr;
  if (asset == nullptr) {
    Fail(error, "Nightcap " + release.version + " has no download for this install");
    return std::nullopt;
  }
  const ReleaseAsset* sums = release.Find(kSumsAsset);
  const ReleaseAsset* signature = release.Find(kSumsSignatureAsset);
  if (sums == nullptr || signature == nullptr) {
    Fail(error, "Nightcap " + release.version + " is not signed");
    return std::nullopt;
  }
  const HttpBytesResult sums_text = env.fetch(SmallRequest(sums->url, kMaxSumsBytes));
  if (!sums_text) {
    Fail(error, "cannot download SHA256SUMS: " + sums_text.error);
    return std::nullopt;
  }
  const HttpBytesResult signature_bytes =
      env.fetch(SmallRequest(signature->url, 1024));
  if (!signature_bytes) {
    Fail(error, "cannot download SHA256SUMS.sig: " + signature_bytes.error);
    return std::nullopt;
  }
  // The tag is signed with the sums: the AppImage's name never changes, so an
  // old release's signed files could otherwise be republished as a new one.
  if (!VerifyEd25519("nightcap v" + release.version + "\n" + sums_text.bytes,
                     signature_bytes.bytes, env.public_key_pem, error)) {
    return std::nullopt;
  }
  const auto table = ParseSums(sums_text.bytes, error);
  if (!table) return std::nullopt;
  const auto entry = table->find(*name);
  if (entry == table->end()) {
    Fail(error, "the signed SHA256SUMS does not list " + *name);
    return std::nullopt;
  }
  return Verified{*name, entry->second, asset};
}

std::string IncomingPrefix(const Path& target) {
  return "." + target.filename().string() + ".new-";
}

// Callers hold the install lock, so no copy here is still being written.
void RemoveIncomingCopies(const Path& target) {
  const std::string prefix = IncomingPrefix(target);
  std::error_code listing;
  for (const auto& entry :
       std::filesystem::directory_iterator(target.parent_path(), listing)) {
    if (entry.path().filename().string().rfind(prefix, 0) == 0) {
      (void)unlink(entry.path().c_str());
    }
  }
}

// The new file goes next to the AppImage and is renamed over it, so the
// AppImage is whole at every moment and the running copy keeps its open file.
bool InstallAppImage(const NightcapUpdaterEnvironment& env, const Path& file,
                     const std::string& sha256, std::string* error) {
  const Path target = env.method.appimage;
  const Path previous = target.string() + ".previous";
  const Path incoming =
      target.parent_path() / (IncomingPrefix(target) + std::to_string(getpid()));
  RemoveIncomingCopies(target);
  if (!CopyFile(file, incoming, error)) return false;
  if (chmod(incoming.c_str(), 0755) != 0) {
    const int saved = errno;
    (void)unlink(incoming.c_str());
    return Fail(error, "cannot make " + incoming.string() +
                           " executable: " + std::strerror(saved));
  }
  if (Sha256File(incoming) != sha256) {
    (void)unlink(incoming.c_str());
    return Fail(error, incoming.string() + " does not match the signed SHA256SUMS");
  }
  (void)unlink(previous.c_str());
  if (link(target.c_str(), previous.c_str()) != 0) {
    std::fprintf(stderr, "[native-updater] warning: cannot keep %s: %s\n",
                 previous.c_str(), std::strerror(errno));
  }
  if (rename(incoming.c_str(), target.c_str()) != 0) {
    const int saved = errno;
    (void)unlink(incoming.c_str());
    return Fail(error, "cannot replace " + target.string() + ": " +
                           std::strerror(saved));
  }
  SyncDirectory(target.parent_path());
  return true;
}

bool InstallPackage(const NightcapUpdaterEnvironment& env, const Path& file,
                    std::string* error) {
  std::vector<std::string> argv = {"pkexec"};
  switch (env.method.kind) {
    case InstallKind::kDeb:
      argv.insert(argv.end(), {"apt-get", "install", "-y"});
      break;
    case InstallKind::kRpm:
      argv.insert(argv.end(), {"dnf", "install", "-y"});
      break;
    default:
      return Fail(error, "Nightcap cannot install this kind of update");
  }
  argv.push_back(file.string());
  const int status = env.run ? env.run(argv) : -1;
  if (status != 0) return Fail(error, PkexecFailure(status));
  return true;
}

int RunProgram(const std::vector<std::string>& argv) {
  std::vector<char*> args;
  for (const std::string& arg : argv) args.push_back(const_cast<char*>(arg.c_str()));
  args.push_back(nullptr);
  pid_t pid = -1;
  if (posix_spawnp(&pid, args[0], nullptr, nullptr, args.data(), environ) != 0) {
    return -1;
  }
  int status = 0;
  pid_t waited = -1;
  while ((waited = waitpid(pid, &status, 0)) < 0 && errno == EINTR) {
  }
  if (waited != pid) return -1;
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

}  // namespace

std::string NightcapStatus::ToJson() const {
  return nlohmann::json{
      {"installed", installed},
      {"latest", latest ? nlohmann::json(*latest) : nlohmann::json(nullptr)},
      {"installed_pending", installed_pending},
      {"page", page},
      {"kind", std::string(InstallKindName(method.kind))},
      {"package", method.package},
      {"checked_at", checked_at},
      {"newer", newer},
      {"can_install", can_install},
      {"command", method.command},
      {"note", note}}
      .dump();
}

std::optional<NightcapStatus> CheckNightcapRelease(
    const NightcapUpdaterEnvironment& env, bool force, bool offline,
    std::string* error) {
  NightcapStatus status;
  status.installed = env.running_version;
  status.installed_pending = PendingVersion(env);
  status.method = env.method;
  std::vector<std::string> assets;
  const nlohmann::json last = ReadStateFile(StoreRoot(env) / "latest.json");
  const auto checked_at = last.is_object() ? last.find("checked_at") : last.end();
  const std::int64_t checked =
      last.is_object() && checked_at != last.end() &&
              checked_at->is_number_integer()
          ? checked_at->get<std::int64_t>()
          : 0;
  const auto age = std::chrono::seconds(env.now() - checked);
  const bool stale = !last.is_object() || age < std::chrono::seconds(0) ||
                     age >= kNightcapCheckInterval;
  std::optional<NightcapRelease> release;
  if (!offline && (force || stale)) {
    std::string fetch_error;
    release = FetchLatest(env, &fetch_error);
    if (!release && (force || !last.is_object())) {
      Fail(error, fetch_error);
      return std::nullopt;
    }
  }
  if (release) {
    status.latest = release->version;
    status.page = release->page;
    status.checked_at = env.now();
    for (const ReleaseAsset& asset : release->assets) assets.push_back(asset.name);
  } else if (last.is_object()) {
    if (const std::string version = StringField(last, "version"); !version.empty()) {
      status.latest = version;
    }
    status.page = StringField(last, "page");
    status.checked_at = checked;
    if (const auto names = last.find("assets");
        names != last.end() && names->is_array()) {
      for (const nlohmann::json& name : *names) {
        if (name.is_string()) assets.push_back(name.get<std::string>());
      }
    }
  }
  const std::string effective = status.installed_pending.empty()
                                    ? env.running_version
                                    : status.installed_pending;
  status.newer = status.latest &&
                 CompareVersions(*status.latest, effective).value_or(0) > 0;
  if (!env.method.self_update) {
    status.note = env.method.reason;
    // The release's own deb or Fedora rpm on a machine without pkexec.
    const auto asset = status.newer && env.method.package == "nightcap"
                           ? AssetNameFor(env.method, *status.latest)
                           : std::nullopt;
    if (asset && std::find(assets.begin(), assets.end(), *asset) != assets.end()) {
      const std::string url =
          std::string(kReleaseDownloadPrefix) + "v" + *status.latest + "/" + *asset;
      if (env.method.kind == InstallKind::kDeb) {
        status.method.command = "curl -LO " + url + " && sudo apt install ./" + *asset;
      } else if (env.method.kind == InstallKind::kRpm) {
        status.method.command = "sudo dnf install " + url;
      }
    }
  } else if (env.public_key_pem.empty()) {
    status.note = "This build has no release key, so it cannot check a download.";
  } else if (status.newer) {
    const auto listed = [&assets](const std::string& name) {
      return std::find(assets.begin(), assets.end(), name) != assets.end();
    };
    const auto asset = AssetNameFor(env.method, *status.latest);
    status.can_install = asset && listed(*asset) && listed(kSumsAsset) &&
                         listed(kSumsSignatureAsset);
    if (!status.can_install) {
      status.note = asset && listed(*asset)
                        ? "It is not signed, so it cannot be installed."
                        : "It has no download for this install.";
    }
  }
  return status;
}

void CleanUpInterruptedInstall(const NightcapUpdaterEnvironment& env) {
  if (env.method.kind != InstallKind::kAppImage || env.method.appimage.empty()) {
    return;
  }
  const int lock = open((StoreRoot(env) / ".install.lock").c_str(),
                        O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (lock < 0) return;
  if (flock(lock, LOCK_EX | LOCK_NB) == 0) {
    RemoveIncomingCopies(env.method.appimage);
  }
  close(lock);
}

bool InstallNightcapRelease(const NightcapUpdaterEnvironment& env,
                            int progress_fd, std::string* message,
                            std::string* error) {
  if (!env.method.self_update) return Fail(error, env.method.reason);
  if (env.public_key_pem.empty()) {
    return Fail(error, "this build has no release key, so it cannot check a download");
  }
  // The launch-time pass and the Settings button can both get here.
  std::error_code ignored;
  std::filesystem::create_directories(StoreRoot(env), ignored);
  struct Lock {
    int descriptor;
    ~Lock() {
      if (descriptor >= 0) close(descriptor);
    }
  } lock{open((StoreRoot(env) / ".install.lock").c_str(),
              O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600)};
  std::string lock_error = "cannot open the Nightcap update lock";
  if (lock.descriptor < 0 ||
      !LockExclusiveWithin(lock.descriptor, std::chrono::minutes(10),
                           "Nightcap update lock", &lock_error)) {
    return Fail(error, lock_error);
  }
  Say(progress_fd, "Checking for a new Nightcap...");
  const auto release = FetchLatest(env, error);
  if (!release) return false;
  const std::string pending = PendingVersion(env);
  const std::string effective = pending.empty() ? env.running_version : pending;
  if (CompareVersions(release->version, effective).value_or(0) <= 0) {
    if (message != nullptr) {
      *message = pending.empty()
                     ? "Nightcap " + effective + " is the newest release"
                     : "Nightcap " + pending + " is installed; restart Nightcap to use it";
    }
    return true;
  }
  const auto verified = VerifyRelease(env, *release, error);
  if (!verified) return false;

  HttpTransferRequest request;
  request.url = verified->file->url;
  request.allowed_hosts = kDownloadHosts;
  request.maximum_bytes = kMaxAssetBytes;
  request.transfer_timeout_ms = 0;
  request.progress_label = "Nightcap " + release->version;
  const Path directory = env.cache_root / "nightcap" / release->version;
  std::filesystem::create_directories(directory, ignored);
  const Path file = directory / verified->asset;
  const HttpDownloadResult download = env.download(request, file, progress_fd);
  const auto discard = [&] { std::filesystem::remove_all(env.cache_root / "nightcap", ignored); };
  if (!download) {
    discard();
    return Fail(error, "cannot download " + verified->asset + ": " + download.error);
  }
  if (download.sha256 != verified->sha256 ||
      download.bytes_written != verified->file->size) {
    discard();
    return Fail(error, verified->asset + " does not match the signed SHA256SUMS");
  }

  Say(progress_fd, "Installing Nightcap " + release->version + "...");
  const bool installed = env.method.kind == InstallKind::kAppImage
                             ? InstallAppImage(env, file, verified->sha256, error)
                             : InstallPackage(env, file, error);
  discard();
  if (!installed) return false;
  (void)WriteStateFile(StoreRoot(env) / "installed.json",
                       {{"version", release->version},
                        {"kind", std::string(InstallKindName(env.method.kind))},
                        {"appimage", env.method.appimage.string()},
                        {"installed_at", env.now()}});
  if (message != nullptr) {
    *message = "Installed Nightcap " + release->version +
               "; it starts the next time Nightcap opens";
  }
  return true;
}

NightcapUpdaterEnvironment SystemNightcapUpdaterEnvironment(
    std::filesystem::path data_root, std::filesystem::path cache_root,
    std::string running_version, std::string public_key_pem) {
  NightcapUpdaterEnvironment env;
  env.data_root = std::move(data_root);
  env.cache_root = std::move(cache_root);
  env.running_version = std::move(running_version);
  env.public_key_pem = std::move(public_key_pem);
  env.method = DetectInstallMethod(SystemInstallProbe());
  env.fetch = DownloadBytes;
  env.download = [](const HttpTransferRequest& request, const Path& destination,
                    int progress_fd) {
    return DownloadFile(request, destination, progress_fd);
  };
  env.run = RunProgram;
  env.now = [] { return static_cast<std::int64_t>(std::time(nullptr)); };
  return env;
}

}  // namespace mocktail::update
