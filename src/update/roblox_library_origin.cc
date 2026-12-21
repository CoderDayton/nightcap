#include "update/roblox_library_origin.h"

#include <sys/inotify.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <string_view>
#include <system_error>

#include "compat/guest_abi.h"
#include "update/payload_integrity.h"
#include "update/zip_archive.h"

#ifndef NIGHTCAP_ROBLOX_SIGNING_CERTIFICATES
#error "NIGHTCAP_ROBLOX_SIGNING_CERTIFICATES must list Roblox's certificates"
#endif

namespace mocktail::update {
namespace {

constexpr std::size_t kMaximumLibraryBytes = 512U * 1024U * 1024U;
constexpr std::string_view kWebrtcLibrary = "librobloxwebrtc.so";
constexpr std::uint32_t kFolderEvents =
    IN_CREATE | IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE | IN_MODIFY |
    IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR;

std::string ApkEntry(std::string_view library) {
  return std::string(compat::kGuestLibApkEntryPrefix) +
         std::string(compat::kGuestAbi) + "/" + std::string(library);
}

bool EndsWith(std::string_view text, std::string_view suffix) {
  return text.size() >= suffix.size() &&
         text.substr(text.size() - suffix.size()) == suffix;
}

std::filesystem::path SplitApk(const std::filesystem::path& library) {
  return library.parent_path() / "sober_apk" / compat::kGuestSplitApkFile;
}

std::string CompareWithApk(const std::filesystem::path& file,
                           const std::filesystem::path& apk,
                           const std::string& entry) {
  std::string error;
  const std::string expected =
      HashZipEntry(apk, entry, kMaximumLibraryBytes, &error);
  if (expected.empty()) return "cannot read " + entry + " from the APK: " + error;
  const std::string actual = HashRegularFile(file, &error);
  if (actual.empty()) return error;
  if (actual != expected) return file.string() + " is not Roblox's " + entry;
  return {};
}

}  // namespace

const std::vector<std::string>& BuiltInRobloxSigningCertificates() {
  static const std::vector<std::string> certificates = [] {
    std::vector<std::string> parsed;
    std::string_view list = NIGHTCAP_ROBLOX_SIGNING_CERTIFICATES;
    while (!list.empty()) {
      const std::size_t comma = list.find(',');
      parsed.emplace_back(list.substr(0, comma));
      list = comma == std::string_view::npos ? std::string_view()
                                             : list.substr(comma + 1);
    }
    return parsed;
  }();
  return certificates;
}

std::string CheckRobloxLibraryOrigin(const std::filesystem::path& library,
                                     const std::vector<std::string>& trusted,
                                     const ApkSignatureCheck& verify_signature) {
  const std::filesystem::path apk = SplitApk(library);
  std::error_code filesystem_error;
  if (!std::filesystem::is_regular_file(
          std::filesystem::symlink_status(apk, filesystem_error))) {
    return "no Roblox APK at " + apk.string();
  }
  const ApkSignatureResult signature = verify_signature(apk);
  if (!signature) return "the Roblox APK's signature is broken: " + signature.error;
  const bool signed_by_roblox = std::any_of(
      signature.certificate_sha256.begin(), signature.certificate_sha256.end(),
      [&trusted](const std::string& certificate) {
        return std::find(trusted.begin(), trusted.end(), certificate) !=
               trusted.end();
      });
  if (!signed_by_roblox) return "Roblox did not sign " + apk.string();

  const ZipListResult entries = ListZipEntries(apk);
  if (!entries) return "cannot list the Roblox APK: " + entries.error;
  const std::string webrtc_entry = ApkEntry(kWebrtcLibrary);
  const bool apk_has_webrtc = std::any_of(
      entries.entries.begin(), entries.entries.end(),
      [&webrtc_entry](const ZipEntry& entry) {
        return entry.name == webrtc_entry;
      });

  std::string problem = CompareWithApk(library, apk, ApkEntry("libroblox.so"));
  if (!problem.empty()) return problem;
  const std::filesystem::path webrtc = library.parent_path() / kWebrtcLibrary;
  // Without the file Roblox only loses voice chat.
  if (!std::filesystem::exists(
          std::filesystem::symlink_status(webrtc, filesystem_error))) {
    return {};
  }
  if (!apk_has_webrtc) return webrtc.string() + " is not in the Roblox APK";
  return CompareWithApk(webrtc, apk, webrtc_entry);
}

RobloxLibraryWatch::~RobloxLibraryWatch() {
  if (descriptor_ >= 0) close(descriptor_);
}

bool RobloxLibraryWatch::Arm(const std::filesystem::path& library,
                             std::string* error) {
  descriptor_ = inotify_init1(IN_CLOEXEC);
  if (descriptor_ < 0) {
    *error = std::string("inotify: ") + std::strerror(errno);
    return false;
  }
  const std::filesystem::path apk = SplitApk(library);
  library_folder_ = inotify_add_watch(
      descriptor_, library.parent_path().c_str(), kFolderEvents);
  apk_folder_ = inotify_add_watch(descriptor_, apk.parent_path().c_str(),
                                  kFolderEvents);
  if (library_folder_ < 0 || apk_folder_ < 0) {
    *error = std::string("cannot watch the Roblox folders: ") +
             std::strerror(errno);
    return false;
  }
  // Folder events miss writes through another hard link; the files' own
  // watches do not.
  for (const std::filesystem::path& file :
       {library, library.parent_path() / kWebrtcLibrary, apk}) {
    (void)inotify_add_watch(descriptor_, file.c_str(),
                            IN_MODIFY | IN_DONT_FOLLOW);
  }
  return true;
}

std::string RobloxLibraryWatch::WaitForChange() {
  alignas(inotify_event) char buffer[4096];
  while (true) {
    const ssize_t length = read(descriptor_, buffer, sizeof(buffer));
    if (length < 0) {
      if (errno == EINTR) continue;
      return std::string("cannot follow changes: ") + std::strerror(errno);
    }
    for (ssize_t offset = 0; offset < length;) {
      const auto* event = reinterpret_cast<const inotify_event*>(buffer + offset);
      offset += static_cast<ssize_t>(sizeof(inotify_event) + event->len);
      if ((event->mask & IN_Q_OVERFLOW) != 0) return "too many changes to follow";
      const std::string_view name =
          event->len > 0 ? std::string_view(event->name) : std::string_view();
      if (event->wd == library_folder_ || event->wd == apk_folder_) {
        if ((event->mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_IGNORED)) != 0) {
          return "a Roblox folder moved or was deleted";
        }
        const std::string_view watched =
            event->wd == library_folder_ ? ".so" : ".apk";
        if (EndsWith(name, watched)) return std::string(name) + " changed";
      } else if ((event->mask & IN_MODIFY) != 0) {
        return "a Roblox library or APK was written to";
      }
    }
  }
}

}  // namespace mocktail::update
