#include "runtime/launcher.h"

#include <algorithm>
#include <cctype>

#include "runtime/discord_rpc.h"
#include "runtime/launch_options.h"
#include "runtime/roblox_launch_uri.h"
#include "runtime/roblox_share_link.h"
#include "runtime/running_instance.h"

namespace nightcap::launcher {
namespace {

constexpr std::string_view kExperiencePrefix =
    "roblox://experiences/start?placeId=";
constexpr char kPasteHint[] = "Paste a place ID or a roblox.com game link.";

bool AllDigits(std::string_view text) {
  return !text.empty() && text.size() <= 19 &&
         std::all_of(text.begin(), text.end(), [](char c) {
           return std::isdigit(static_cast<unsigned char>(c)) != 0;
         });
}

bool StartsWith(std::string_view text, std::string_view prefix) {
  return text.substr(0, prefix.size()) == prefix;
}

std::string_view Trim(std::string_view text) {
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) {
    text.remove_prefix(1);
  }
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) {
    text.remove_suffix(1);
  }
  return text;
}

std::string_view NextSegment(std::string_view* path) {
  const std::size_t end = path->find('/');
  const std::string_view segment = path->substr(0, end);
  path->remove_prefix(end == std::string_view::npos ? path->size() : end + 1);
  return segment;
}

// The value of `name` in a query string, or nullopt when it is absent.
std::optional<std::string_view> QueryValue(std::string_view query,
                                           std::string_view name) {
  while (!query.empty()) {
    const std::size_t end = query.find('&');
    const std::string_view pair = query.substr(0, end);
    if (StartsWith(pair, name) && pair.size() > name.size() &&
        pair[name.size()] == '=') {
      return pair.substr(name.size() + 1);
    }
    query.remove_prefix(end == std::string_view::npos ? query.size() : end + 1);
  }
  return std::nullopt;
}

bool ServerIdSafe(std::string_view id) {
  return id.size() <= 64 &&
         std::all_of(id.begin(), id.end(), [](char c) {
           return std::isxdigit(static_cast<unsigned char>(c)) != 0 || c == '-';
         }) &&
         id.find_first_not_of('-') != std::string_view::npos;
}

bool LinkCodeSafe(std::string_view code) {
  return !code.empty() && code.size() <= 128 &&
         std::all_of(code.begin(), code.end(), [](char c) {
           return std::isalnum(static_cast<unsigned char>(c)) != 0 ||
                  c == '-' || c == '_';
         });
}

}  // namespace

bool Launchable(std::string_view link) {
  mocktail::runtime::RobloxExperienceLaunchRequest request;
  return nightcap::share_links::ServerShareLinkCode(link).has_value() ||
         mocktail::runtime::ParseRobloxLaunchUri(link, &request).ok();
}

std::optional<std::string> JoinLinkFromInput(std::string_view input,
                                             std::string* error) {
  input = Trim(input);
  if (AllDigits(input) && input.find_first_not_of('0') != std::string_view::npos) {
    std::string link = std::string(kExperiencePrefix) + std::string(input);
    if (Launchable(link)) return link;
    *error = kPasteHint;
    return std::nullopt;
  }
  if (StartsWith(input, "roblox://") || StartsWith(input, "roblox-player:")) {
    if (Launchable(input)) return std::string(input);
    *error = kPasteHint;
    return std::nullopt;
  }
  std::string lowered(input);
  // Copied server links carry the server after the '#'.
  const std::string join_page = std::string(mocktail::runtime::kDiscordJoinPage) + "#";
  if (StartsWith(input, join_page)) {
    lowered = "https://www.roblox.com/games/start?" +
              std::string(input.substr(join_page.size()));
  }
  // Scheme and host are case-insensitive; the path and query are not.
  const std::size_t scheme_end = lowered.find("://");
  const std::size_t host_end = lowered.find(
      '/', scheme_end == std::string::npos ? 0 : scheme_end + 3);
  std::transform(lowered.begin(),
                 lowered.begin() + static_cast<std::ptrdiff_t>(std::min(
                                       host_end, lowered.size())),
                 lowered.begin(), [](unsigned char c) {
                   return static_cast<char>(std::tolower(c));
                 });
  std::string_view url = lowered;
  for (std::string_view scheme : {"https://", "http://"}) {
    if (StartsWith(url, scheme)) url.remove_prefix(scheme.size());
  }
  for (std::string_view host : {"www.", "web."}) {
    if (StartsWith(url, host)) url.remove_prefix(host.size());
  }
  if (!StartsWith(url, "roblox.com/")) {
    *error = kPasteHint;
    return std::nullopt;
  }
  url.remove_prefix(std::string_view("roblox.com/").size());
  // Game pages add tabs as #!/game-instances.
  url = url.substr(0, url.find('#'));
  const std::size_t query_at = url.find('?');
  std::string_view path = url.substr(0, query_at);
  const std::string_view query = query_at == std::string_view::npos
                                     ? std::string_view{}
                                     : url.substr(query_at + 1);
  std::string_view segment = NextSegment(&path);
  if (segment == "share" || segment == "share-links") {
    // The game looks the code up, signed in, when it opens the link.
    std::string link = "roblox://navigation/share_links?" + std::string(query);
    if (Launchable(link)) return link;
    *error = "Only private server share links open here. Open this one in your "
             "browser instead.";
    return std::nullopt;
  }
  // Localized pages put the language first: /de/games/<id>.
  if (segment != "games" && segment.size() >= 2 && segment.size() <= 5) {
    segment = NextSegment(&path);
  }
  std::string_view place = NextSegment(&path);
  // Server lists link /games/start?placeId=<id>&gameInstanceId=<server>.
  const bool start_link = segment == "games" && place == "start";
  if (start_link) place = QueryValue(query, "placeId").value_or("");
  if (segment != "games" || !AllDigits(place) ||
      place.find_first_not_of('0') == std::string_view::npos) {
    *error = kPasteHint;
    return std::nullopt;
  }
  std::string link = std::string(kExperiencePrefix) + std::string(place);
  if (const auto server = start_link ? QueryValue(query, "gameInstanceId")
                                     : std::nullopt) {
    if (!ServerIdSafe(*server)) {
      *error = "That server link is not valid.";
      return std::nullopt;
    }
    link += "&gameInstanceId=" + std::string(*server);
  }
  if (const auto code = QueryValue(query, "privateServerLinkCode")) {
    if (!LinkCodeSafe(*code)) {
      *error = "That private server link is not valid.";
      return std::nullopt;
    }
    link += "&linkCode=" + std::string(*code);
  }
  if (!Launchable(link)) {
    *error = kPasteHint;
    return std::nullopt;
  }
  return link;
}

bool ShouldShowLauncher(const LauncherGate& gate) {
  return gate.run_mode && !gate.play && !gate.has_link && !gate.headless &&
         !gate.force_run_latest && !gate.isolated_canary &&
         !gate.skip_requested && !gate.open_game_directly;
}

bool ShouldStartInTray(const LauncherGate& gate) {
  return gate.run_mode && !gate.headless && !gate.force_run_latest &&
         !gate.isolated_canary && !gate.from_launcher &&
         gate.minimizes_after_play && !ShouldShowLauncher(gate);
}

void AddSkipLauncher(std::vector<std::string>* environment,
                     char* const* inherited) {
  const std::string prefix = std::string(kSkipLauncherVariable) + "=";
  if (environment->empty() && inherited != nullptr) {
    for (char* const* entry = inherited; *entry != nullptr; ++entry) {
      environment->emplace_back(*entry);
    }
  }
  environment->erase(
      std::remove_if(environment->begin(), environment->end(),
                     [&](const std::string& entry) {
                       return StartsWith(entry, prefix);
                     }),
      environment->end());
  environment->push_back(prefix + "1");
}

PlayCommand BuildPlayCommand(const std::string& program,
                             const std::vector<std::string>& options,
                             const std::string& link, char* const* inherited,
                             const SoftwareRendering& rendering) {
  PlayCommand command;
  command.arguments.push_back(program);
  command.arguments.insert(command.arguments.end(), options.begin(), options.end());
  // Without --play a plain start would open the launcher again. A link is
  // zeroed in argv once read, so the marker below lets restarts add it back.
  command.arguments.push_back(link.empty() ? std::string("--play") : link);
  const std::string window_only[] = {
      std::string(kPlayProgramVariable) + "=",
      std::string(mocktail::runtime::kRestartProgramVariable) + "=",
      std::string(mocktail::runtime::kInstanceLockVariable) + "=",
      std::string(kFromLauncherVariable) + "=",
      "XDG_ACTIVATION_TOKEN=", "DESKTOP_STARTUP_ID="};
  std::vector<std::string> before;
  for (char* const* entry = inherited; entry != nullptr && *entry != nullptr; ++entry) {
    before.emplace_back(*entry);
  }
  nightcap::launch::RestoreEnvironment(&before);
  for (const std::string& variable : before) {
    if (rendering.applied && (StartsWith(variable, "GSK_RENDERER=") ||
                              StartsWith(variable, "GDK_DISABLE="))) {
      continue;
    }
    if (std::none_of(std::begin(window_only), std::end(window_only),
                     [&](const std::string& prefix) { return StartsWith(variable, prefix); })) {
      command.environment.emplace_back(variable);
    }
  }
  if (!rendering.user_gdk_disable.empty()) {
    command.environment.push_back("GDK_DISABLE=" + rendering.user_gdk_disable);
  }
  command.environment.push_back(std::string(kFromLauncherVariable) + "=1");
  return command;
}

}  // namespace nightcap::launcher
