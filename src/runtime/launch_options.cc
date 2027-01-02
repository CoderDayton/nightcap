#include "runtime/launch_options.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace nightcap::launch {
namespace {

// Between the records of kRestoreVariable.
constexpr char kRecord = '\x1e';

bool Blank(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

bool Letter(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

bool Digit(char c) { return c >= '0' && c <= '9'; }

bool PlainWordByte(char c) {
  return Letter(c) || Digit(c) ||
         std::string_view("@%+=:,./-").find(c) != std::string_view::npos;
}

bool Executable(const std::string& path) {
  struct stat info {};
  return stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode) &&
         access(path.c_str(), X_OK) == 0;
}

struct Line {
  std::string_view raw;
  std::optional<Variable> variable;
  bool invalid = false;
};

std::vector<Line> Lines(std::string_view text) {
  std::vector<Line> lines;
  for (std::size_t start = 0; start <= text.size();) {
    const std::size_t end = std::min(text.find('\n', start), text.size());
    Line& entry = lines.emplace_back();
    entry.raw = text.substr(start, end - start);
    start = end + 1;
    std::string_view line = entry.raw;
    while (!line.empty() && Blank(line.front())) line.remove_prefix(1);
    while (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (line.empty()) continue;
    Variable variable;
    variable.enabled = line.front() != '#';
    if (!variable.enabled) {
      line.remove_prefix(1);
      while (!line.empty() && Blank(line.front())) line.remove_prefix(1);
    }
    const std::size_t equals = line.find('=');
    const std::string_view name = line.substr(0, equals);
    if (equals == std::string_view::npos || !IsVariableName(name)) {
      // A switched-off line that isn't a variable is a comment.
      entry.invalid = variable.enabled;
      continue;
    }
    variable.name = name;
    variable.value = line.substr(equals + 1);
    entry.variable = std::move(variable);
  }
  return lines;
}

std::string Format(const Variable& variable) {
  return (variable.enabled ? "" : "#") + variable.name + '=' + variable.value;
}

std::string_view FileName(std::string_view word) {
  const std::size_t slash = word.rfind('/');
  return slash == std::string_view::npos ? word : word.substr(slash + 1);
}

// gamescope's words, its own -- included, as [first, end).
std::optional<std::pair<std::size_t, std::size_t>> GamescopeWords(
    const std::vector<std::string>& wrapper) {
  for (std::size_t i = 0; i < wrapper.size(); ++i) {
    if (FileName(wrapper[i]) != "gamescope") continue;
    std::size_t end = i + 1;
    while (end < wrapper.size() && wrapper[end] != "--" &&
           wrapper[end] != kCommandPlaceholder) {
      ++end;
    }
    if (end < wrapper.size() && wrapper[end] == "--") {
      ++end;
    } else {
      // Without a --, a wrapper offered here is where the command starts.
      for (std::size_t word = i + 1; word < end; ++word) {
        const std::string_view name = FileName(wrapper[word]);
        if (std::find(std::begin(kOfferedWrappers), std::end(kOfferedWrappers),
                      name) != std::end(kOfferedWrappers)) {
          end = word;
        }
      }
    }
    return std::pair{i, end};
  }
  return std::nullopt;
}

std::ptrdiff_t InsertionPoint(const std::vector<std::string>& wrapper) {
  return std::find(wrapper.begin(), wrapper.end(), kCommandPlaceholder) -
         wrapper.begin();
}

int Whole(std::string_view text) {
  int value = 0;
  for (const char c : text) {
    if (!Digit(c) || value > 100000) return 0;
    value = value * 10 + (c - '0');
  }
  return value;
}

// Reads gamescope's options; `other` gets the words of options not known here.
Gamescope ParseGamescope(const std::vector<std::string>& wrapper,
                         std::size_t first, std::size_t end,
                         std::vector<std::string>* other) {
  Gamescope options;
  for (std::size_t i = first; i < end; ++i) {
    std::string_view word = wrapper[i];
    if (word == "--") break;
    std::string_view value;
    bool joined = false;
    if (const std::size_t equals = word.find('=');
        word.rfind("--", 0) == 0 && equals != std::string_view::npos) {
      value = word.substr(equals + 1);
      word = word.substr(0, equals);
      joined = true;
    } else if (word.size() > 2 && word[0] == '-' &&
               std::string_view("whWHS").find(word[1]) !=
                   std::string_view::npos) {
      value = word.substr(2);
      word = word.substr(0, 2);
      joined = true;
    }
    if (word == "-f" || word == "--fullscreen") {
      options.fullscreen = true;
      continue;
    }
    int* number = nullptr;
    if (word == "-w" || word == "--nested-width") number = &options.width;
    if (word == "-h" || word == "--nested-height") number = &options.height;
    if (word == "-W" || word == "--output-width") number = &options.output_width;
    if (word == "-H" || word == "--output-height") {
      number = &options.output_height;
    }
    const bool scaler = word == "-S" || word == "--scaler";
    if (number == nullptr && !scaler) {
      if (other != nullptr) other->push_back(wrapper[i]);
      continue;
    }
    if (!joined && i + 1 < end) value = wrapper[++i];
    if (number != nullptr) {
      *number = Whole(value);
    } else {
      options.scaler = value;
    }
  }
  return options;
}

std::optional<std::string> Value(const std::vector<std::string>& environment,
                                 std::string_view name) {
  for (const std::string& entry : environment) {
    if (entry.size() > name.size() && entry[name.size()] == '=' &&
        entry.compare(0, name.size(), name) == 0) {
      return entry.substr(name.size() + 1);
    }
  }
  return std::nullopt;
}

void Put(std::vector<std::string>* environment, std::string_view name,
         const std::optional<std::string>& value) {
  environment->erase(
      std::remove_if(environment->begin(), environment->end(),
                     [name](const std::string& entry) {
                       return entry.size() > name.size() &&
                              entry[name.size()] == '=' &&
                              entry.compare(0, name.size(), name) == 0;
                     }),
      environment->end());
  if (value) environment->push_back(std::string(name) + '=' + *value);
}

std::vector<std::string> Records(std::string_view text) {
  std::vector<std::string> records;
  for (std::size_t first = 0; first < text.size();) {
    const std::size_t end = std::min(text.find(kRecord, first), text.size());
    records.emplace_back(text.substr(first, end - first));
    first = end + 1;
  }
  return records;
}

std::string JoinRecords(const std::vector<std::string>& records) {
  std::string text;
  for (const std::string& record : records) {
    if (!text.empty()) text.push_back(kRecord);
    text += record;
  }
  return text;
}

}  // namespace

std::vector<Variable> TakeAssignments(std::vector<std::string>* wrapper) {
  std::vector<Variable> taken;
  while (!wrapper->empty()) {
    const std::string& word = wrapper->front();
    const std::size_t equals = word.find('=');
    if (equals == std::string::npos ||
        !IsVariableName(std::string_view(word).substr(0, equals))) {
      break;
    }
    taken.push_back({word.substr(0, equals), word.substr(equals + 1)});
    wrapper->erase(wrapper->begin());
  }
  if (wrapper->size() == 1 && wrapper->front() == kCommandPlaceholder) {
    wrapper->clear();
  }
  return taken;
}

bool SplitCommandLine(std::string_view text, std::vector<std::string>* words,
                      std::string* error) {
  words->clear();
  std::string word;
  bool in_word = false;
  const auto fail = [&](const char* why) {
    words->clear();
    if (error != nullptr) *error = why;
    return false;
  };
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (Blank(c)) {
      if (in_word) words->push_back(std::exchange(word, {}));
      in_word = false;
      continue;
    }
    in_word = true;
    if (c == '\'') {
      const std::size_t end = text.find('\'', i + 1);
      if (end == std::string_view::npos) return fail("a ' quote is never closed");
      word.append(text.substr(i + 1, end - i - 1));
      i = end;
    } else if (c == '"') {
      for (++i;; ++i) {
        if (i >= text.size()) return fail("a \" quote is never closed");
        if (text[i] == '"') break;
        if (text[i] == '\\' && i + 1 < text.size() &&
            std::string_view("\"\\$`").find(text[i + 1]) !=
                std::string_view::npos) {
          ++i;
        }
        word.push_back(text[i]);
      }
    } else if (c == '\\') {
      if (i + 1 == text.size()) return fail("it ends in a lone backslash");
      word.push_back(text[++i]);
    } else {
      word.push_back(c);
    }
  }
  if (in_word) words->push_back(std::move(word));
  return true;
}

std::string JoinCommandLine(const std::vector<std::string>& words) {
  std::string line;
  for (const std::string& word : words) {
    if (!line.empty()) line.push_back(' ');
    if (!word.empty() && std::all_of(word.begin(), word.end(), PlainWordByte)) {
      line += word;
      continue;
    }
    line.push_back('\'');
    for (const char c : word) {
      if (c == '\'') {
        line += "'\\''";
      } else {
        line.push_back(c);
      }
    }
    line.push_back('\'');
  }
  return line;
}

std::vector<std::string> WrapCommand(const std::vector<std::string>& wrapper,
                                     const std::vector<std::string>& command) {
  std::vector<std::string> wrapped = wrapper;
  const std::ptrdiff_t at = InsertionPoint(wrapped);
  if (at < static_cast<std::ptrdiff_t>(wrapped.size())) {
    wrapped.erase(wrapped.begin() + at);
  }
  wrapped.insert(wrapped.begin() + at, command.begin(), command.end());
  return wrapped;
}

std::vector<Variable> ParseVariables(std::string_view text,
                                     std::vector<std::string>* problems) {
  std::vector<Variable> variables;
  std::size_t number = 0;
  for (Line& line : Lines(text)) {
    ++number;
    if (line.invalid && problems != nullptr) {
      problems->push_back("line " + std::to_string(number) +
                          " is not NAME=value");
    }
    if (line.variable) variables.push_back(std::move(*line.variable));
  }
  return variables;
}

std::string EditVariables(std::string_view text, int index,
                          const Variable* variable) {
  const std::vector<Line> lines = Lines(text);
  if (index < 0 && variable != nullptr) {
    int seen = 0;
    for (const Line& line : lines) {
      if (!line.variable) continue;
      if (line.variable->name == variable->name &&
          (index < 0 || line.variable->enabled)) {
        index = seen;
      }
      ++seen;
    }
  }
  const std::string replacement = variable != nullptr ? Format(*variable) : "";
  std::vector<std::string_view> kept;
  bool placed = false;
  int seen = -1;
  for (const Line& line : lines) {
    if (line.variable && ++seen == index) {
      placed = true;
      if (variable != nullptr) kept.push_back(replacement);
      continue;
    }
    kept.push_back(line.raw);
  }
  if (!placed && variable != nullptr) {
    if (!kept.empty() && kept.back().empty()) kept.pop_back();
    kept.push_back(replacement);
  }
  std::string out;
  for (std::size_t at = 0; at < kept.size(); ++at) {
    if (at > 0) out.push_back('\n');
    out += kept[at];
  }
  return out;
}

bool IsVariableName(std::string_view name) {
  if (name.empty() || Digit(name[0])) return false;
  return std::all_of(name.begin(), name.end(),
                     [](char c) { return Letter(c) || Digit(c); });
}

bool IsManagedVariable(std::string_view name) {
  if (name.rfind("NIGHTCAP_", 0) == 0 || name.rfind("MOCKTAIL_", 0) == 0) {
    return true;
  }
  for (const std::string_view managed :
       {"DISPLAY", "WAYLAND_DISPLAY", "XDG_RUNTIME_DIR",
        "DBUS_SESSION_BUS_ADDRESS", "SDL_VIDEO_DRIVER", "SDL_VIDEODRIVER",
        "MANGOHUD", "HOME", "XDG_CONFIG_HOME", "XDG_STATE_HOME",
        "XDG_DATA_HOME", "XDG_CACHE_HOME"}) {
    if (name == managed) return true;
  }
  return false;
}

std::string FindProgram(std::string_view program,
                        std::string_view search_path) {
  if (program.empty()) return {};
  if (program.find('/') != std::string_view::npos) {
    std::string path(program);
    return Executable(path) ? path : std::string();
  }
  for (std::size_t start = 0; start <= search_path.size();) {
    const std::size_t end =
        std::min(search_path.find(':', start), search_path.size());
    const std::string_view folder = search_path.substr(start, end - start);
    start = end + 1;
    if (folder.empty()) continue;
    std::string candidate = std::string(folder) + '/' + std::string(program);
    if (Executable(candidate)) return candidate;
  }
  return {};
}

std::string MissingProgram(const std::vector<std::string>& wrapper,
                           std::string_view search_path) {
  for (std::size_t i = 0; i < wrapper.size(); ++i) {
    const std::string_view name = FileName(wrapper[i]);
    const bool offered =
        std::find(std::begin(kOfferedWrappers), std::end(kOfferedWrappers),
                  name) != std::end(kOfferedWrappers) &&
        HasProgram(wrapper, name);
    if ((i == 0 ? wrapper[i] != kCommandPlaceholder : offered) &&
        FindProgram(wrapper[i], search_path).empty()) {
      return wrapper[i];
    }
  }
  return {};
}

bool HasProgram(const std::vector<std::string>& wrapper,
                std::string_view program) {
  const auto gamescope = GamescopeWords(wrapper);
  for (std::size_t i = 0; i < wrapper.size(); ++i) {
    if (gamescope && i > gamescope->first && i < gamescope->second) continue;
    if (FileName(wrapper[i]) == program) return true;
  }
  return false;
}

std::vector<std::string> WithProgram(const std::vector<std::string>& wrapper,
                                     std::string_view program, bool on) {
  std::vector<std::string> words;
  const auto gamescope = GamescopeWords(wrapper);
  for (std::size_t i = 0; i < wrapper.size(); ++i) {
    const bool option =
        gamescope && i > gamescope->first && i < gamescope->second;
    if (option || FileName(wrapper[i]) != program) words.push_back(wrapper[i]);
  }
  if (on) {
    auto at = InsertionPoint(words);
    if (const auto scope = GamescopeWords(words);
        scope && static_cast<std::ptrdiff_t>(scope->second) == at &&
        words[scope->second - 1] != "--") {
      words.insert(words.begin() + at++, "--");
    }
    words.insert(words.begin() + at, std::string(program));
  }
  return words;
}

std::optional<Gamescope> ReadGamescope(
    const std::vector<std::string>& wrapper) {
  const auto found = GamescopeWords(wrapper);
  if (!found) return std::nullopt;
  return ParseGamescope(wrapper, found->first + 1, found->second, nullptr);
}

std::vector<std::string> WithGamescope(
    const std::vector<std::string>& wrapper,
    const std::optional<Gamescope>& options) {
  std::vector<std::string> words = wrapper;
  std::string program = "gamescope";
  std::vector<std::string> other;
  std::ptrdiff_t at = InsertionPoint(words);
  if (const auto found = GamescopeWords(wrapper)) {
    program = words[found->first];
    ParseGamescope(wrapper, found->first + 1, found->second, &other);
    at = static_cast<std::ptrdiff_t>(found->first);
    words.erase(words.begin() + at,
                words.begin() + static_cast<std::ptrdiff_t>(found->second));
  }
  if (!options) return words;
  std::vector<std::string> part{program};
  const auto add = [&part](const char* flag, int value) {
    if (value <= 0) return;
    part.emplace_back(flag);
    part.push_back(std::to_string(value));
  };
  add("-w", options->width);
  add("-h", options->height);
  add("-W", options->output_width);
  add("-H", options->output_height);
  if (!options->scaler.empty()) {
    part.emplace_back("-S");
    part.push_back(options->scaler);
  }
  if (options->fullscreen) part.emplace_back("-f");
  part.insert(part.end(), other.begin(), other.end());
  part.emplace_back("--");
  words.insert(words.begin() + at, part.begin(), part.end());
  return words;
}

std::string GamescopeProgram(const std::vector<std::string>& wrapper) {
  const auto found = GamescopeWords(wrapper);
  return found ? wrapper[found->first] : std::string();
}

bool GamescopeShowsWaylandCursors(std::string_view version_output) {
  constexpr std::string_view kLabel = "gamescope version ";
  const std::size_t label = version_output.find(kLabel);
  if (label == std::string_view::npos) return false;
  std::size_t at = label + kLabel.size();
  int parts[3] = {0, 0, 0};
  for (int i = 0; i < 3; ++i) {
    const std::size_t first = at;
    while (at < version_output.size() && Digit(version_output[at])) ++at;
    if (at == first) return false;
    parts[i] = Whole(version_output.substr(first, at - first));
    if (i < 2 && (at >= version_output.size() || version_output[at++] != '.')) {
      return false;
    }
  }
  constexpr int kFirst[3] = {3, 17, 3};
  for (int i = 0; i < 3; ++i) {
    if (parts[i] != kFirst[i]) return parts[i] > kFirst[i];
  }
  return true;
}

std::vector<std::string> WithGamescopeWaylandCursor(
    const std::vector<std::string>& wrapper) {
  std::vector<std::string> words = wrapper;
  const auto found = GamescopeWords(wrapper);
  if (!found) return words;
  const auto first =
      wrapper.begin() + static_cast<std::ptrdiff_t>(found->first + 1);
  const auto end = wrapper.begin() + static_cast<std::ptrdiff_t>(found->second);
  for (const char* flag : {"--force-grab-cursor", "--expose-wayland"}) {
    if (std::find(first, end, flag) == end) {
      words.insert(
          words.begin() + static_cast<std::ptrdiff_t>(found->first + 1), flag);
    }
  }
  return words;
}

Start PlanStart(const Request& request) {
  Start start;
  std::vector<std::string> complaints;
  std::vector<Variable> variables =
      ParseVariables(request.variables, &complaints);
  for (const std::string& complaint : complaints) {
    start.problems.push_back("launch.environment: " + complaint +
                             ", so it is left out");
  }

  std::vector<std::string> wrapper;
  std::string error;
  if (!SplitCommandLine(request.wrapper, &wrapper, &error)) {
    start.problems.push_back("launch.wrapper is left out: " + error);
  }
  // Steam's NAME=value %command% form; these win over launch.environment.
  for (Variable& variable : TakeAssignments(&wrapper)) {
    variables.push_back(std::move(variable));
  }
  const bool any_variable =
      std::any_of(variables.begin(), variables.end(),
                  [](const Variable& variable) { return variable.enabled; });

  // What a restart goes back to: a wrapper such as gamescope changes DISPLAY
  // and more for the game, and those die with it.
  const std::string before = JoinRecords(request.environment);
  std::vector<std::string> environment = request.environment;
  const std::string search_path =
      Value(environment, "PATH").value_or(std::string());
  // A bundle's own libraries and tools would break the host's programs.
  const std::optional<std::string> bundle =
      Value(environment, "MOCKTAIL_HOST_ENV");
  const bool bundled = bundle && *bundle == "1";
  const std::string host_path =
      bundled ? Value(environment, "MOCKTAIL_HOST_PATH").value_or(search_path)
              : search_path;

  if (!wrapper.empty()) {
    if (const std::string gamescope = GamescopeProgram(wrapper);
        !gamescope.empty() && request.version) {
      const std::string found = FindProgram(gamescope, host_path);
      // The game then runs on gamescope's Wayland with its cursor held.
      if (!found.empty() &&
          GamescopeShowsWaylandCursors(request.version(found))) {
        wrapper = WithGamescopeWaylandCursor(wrapper);
      }
    }
    // gamescope reorders its arguments, so without a -- it takes the game's
    // as its own.
    if (const auto scope = GamescopeWords(wrapper)) {
      const std::ptrdiff_t at = InsertionPoint(wrapper);
      const auto first =
          wrapper.begin() + static_cast<std::ptrdiff_t>(scope->first);
      if (at > static_cast<std::ptrdiff_t>(scope->first) &&
          std::find(first, wrapper.end(), "--") == wrapper.end()) {
        wrapper.insert(wrapper.begin() + at, "--");
      }
    }
  }

  std::vector<std::string> command{request.self};
  command.insert(command.end(), request.arguments.begin(),
                 request.arguments.end());
  if (!wrapper.empty()) {
    // A wrapper that clears the environment must not leave the game wrapping
    // itself forever.
    std::vector<std::string> restore{"/usr/bin/env",
                                     std::string(kWrappedVariable) + "=1"};
    // An AppImage sets its environment again when it starts; a plain bundle
    // binary needs it handed back past the wrapper.
    if (bundled && !Value(environment, "APPIMAGE")) {
      for (const char* name : {"LD_LIBRARY_PATH", "PATH"}) {
        std::optional<std::string> value = Value(environment, name);
        for (const Variable& variable : variables) {
          if (variable.enabled && variable.name == name) value = variable.value;
        }
        if (value) restore.push_back(std::string(name) + '=' + *value);
      }
    }
    command.insert(command.begin(), restore.begin(), restore.end());
    std::vector<std::string> wrapped = WrapCommand(wrapper, command);
    const std::string found = FindProgram(wrapped.front(), host_path);
    const std::string missing = MissingProgram(wrapper, host_path);
    if (found.empty() || !missing.empty()) {
      start.problems.push_back(
          "launch.wrapper is left out: " +
          (missing.empty() ? wrapped.front() : missing) + " is not installed");
      wrapper.clear();
    } else {
      start.program = found;
      start.arguments = std::move(wrapped);
    }
  }
  if (wrapper.empty()) {
    if (!any_variable) return start;
    command.assign(1, request.self);
    command.insert(command.end(), request.arguments.begin(),
                   request.arguments.end());
    start.program = request.self;
    start.arguments = std::move(command);
  }

  if (!wrapper.empty() && bundled) {
    Put(&environment, "LD_LIBRARY_PATH",
        Value(environment, "MOCKTAIL_HOST_LD_LIBRARY_PATH"));
    Put(&environment, "PATH", host_path);
  }
  std::string names;
  for (const Variable& variable : variables) {
    if (!variable.enabled) continue;
    Put(&environment, variable.name, variable.value);
    names += (names.empty() ? "" : ", ") + variable.name;
  }

  std::string note;
  if (!wrapper.empty()) note = "through " + JoinCommandLine(wrapper);
  if (!names.empty()) note += (note.empty() ? "with " : " with ") + names;
  for (const std::string& problem : start.problems) note += "; " + problem;

  // The kernel refuses one variable over 128 KiB.
  if (before.size() < 120000) Put(&environment, kRestoreVariable, before);
  Put(&environment, kWrappedVariable, "1");
  Put(&environment, kNoteVariable, note);
  if (!request.link.empty()) Put(&environment, kLinkVariable, request.link);
  start.environment = std::move(environment);
  return start;
}

void RestoreEnvironment(std::vector<std::string>* environment) {
  if (const auto before = Value(*environment, kRestoreVariable)) {
    *environment = Records(*before);
  }
  for (const char* name : {kRestoreVariable, kWrappedVariable, kNoteVariable,
                           kLinkVariable}) {
    Put(environment, name, std::nullopt);
  }
}

void ForgetVariable(std::vector<std::string>* environment,
                    std::string_view name) {
  Put(environment, name, std::nullopt);
  if (const auto before = Value(*environment, kRestoreVariable)) {
    std::vector<std::string> records = Records(*before);
    Put(&records, name, std::nullopt);
    Put(environment, kRestoreVariable, JoinRecords(records));
  }
}

std::string Run(const Start& start) {
  std::vector<char*> arguments;
  for (const std::string& argument : start.arguments) {
    arguments.push_back(const_cast<char*>(argument.c_str()));
  }
  arguments.push_back(nullptr);
  std::vector<char*> environment;
  for (const std::string& entry : start.environment) {
    environment.push_back(const_cast<char*>(entry.c_str()));
  }
  environment.push_back(nullptr);
  execve(start.program.c_str(), arguments.data(), environment.data());
  return "cannot start " + start.program + ": " + std::strerror(errno);
}

std::string ProgramVersion(const std::string& program) {
  std::vector<std::string> environment;
  for (char** entry = environ; *entry != nullptr; ++entry) {
    environment.emplace_back(*entry);
  }
  // A bundle's libraries would keep a host program from loading.
  if (Value(environment, "MOCKTAIL_HOST_ENV") == "1") {
    Put(&environment, "LD_LIBRARY_PATH",
        Value(environment, "MOCKTAIL_HOST_LD_LIBRARY_PATH"));
    if (const auto path = Value(environment, "MOCKTAIL_HOST_PATH")) {
      Put(&environment, "PATH", path);
    }
  }
  std::vector<char*> envp;
  for (std::string& entry : environment) envp.push_back(entry.data());
  envp.push_back(nullptr);

  int ends[2];
  if (pipe2(ends, O_CLOEXEC) != 0) return {};
  const pid_t child = fork();
  if (child == 0) {
    setpgid(0, 0);
    dup2(ends[1], STDOUT_FILENO);
    dup2(ends[1], STDERR_FILENO);
    char flag[] = "--version";
    char* const arguments[] = {const_cast<char*>(program.c_str()), flag,
                               nullptr};
    execve(program.c_str(), arguments, envp.data());
    _exit(127);
  }
  close(ends[1]);
  if (child > 0) setpgid(child, child);
  std::string output;
  char buffer[512];
  // A program that hangs here would keep the game from starting. Its own
  // children hold the pipe too, so the whole group is ended.
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (child > 0 && output.size() < 4096) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now());
    if (left.count() <= 0) break;
    pollfd ready{ends[0], POLLIN, 0};
    const int polled = poll(&ready, 1, static_cast<int>(left.count()));
    if (polled < 0 && errno == EINTR) continue;
    if (polled <= 0) break;
    const ssize_t bytes = read(ends[0], buffer, sizeof(buffer));
    if (bytes > 0) output.append(buffer, static_cast<std::size_t>(bytes));
    if (bytes == 0 || (bytes < 0 && errno != EINTR)) break;
  }
  close(ends[0]);
  if (child > 0) kill(-child, SIGKILL);
  while (child > 0 && waitpid(child, nullptr, 0) < 0 && errno == EINTR) {
  }
  return output;
}

}  // namespace nightcap::launch
