#ifndef MOCKTAIL_UPDATE_ROBLOX_LIBRARY_ORIGIN_H_
#define MOCKTAIL_UPDATE_ROBLOX_LIBRARY_ORIGIN_H_

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "update/apk_signature.h"

namespace mocktail::update {

// Roblox's APK signing certificates, fixed when Nightcap is built so no file
// or variable at run time can add one.
const std::vector<std::string>& BuiltInRobloxSigningCertificates();

using ApkSignatureCheck =
    std::function<ApkSignatureResult(const std::filesystem::path&)>;

// Why `library` and its sibling librobloxwebrtc.so differ from sober_apk/'s
// split APK, or why no `trusted` certificate signed it; empty when neither.
std::string CheckRobloxLibraryOrigin(
    const std::filesystem::path& library,
    const std::vector<std::string>& trusted,
    const ApkSignatureCheck& verify_signature = VerifyApkSignature);

// Reports any change to the libraries in `library`'s folder or to its split
// APK. Arm it before the check reads them, so a swap during the check counts.
class RobloxLibraryWatch {
 public:
  RobloxLibraryWatch() = default;
  RobloxLibraryWatch(const RobloxLibraryWatch&) = delete;
  RobloxLibraryWatch& operator=(const RobloxLibraryWatch&) = delete;
  ~RobloxLibraryWatch();

  bool Arm(const std::filesystem::path& library, std::string* error);
  // Blocks until something changes and says what.
  std::string WaitForChange();

 private:
  int descriptor_ = -1;
  int library_folder_ = -1;
  int apk_folder_ = -1;
};

}

#endif
