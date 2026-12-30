#ifndef NIGHTCAP_RUNTIME_BINDABLE_KEYS_H_
#define NIGHTCAP_RUNTIME_BINDABLE_KEYS_H_

#include <string_view>

namespace nightcap::runtime {

// Mouse buttons are numbered from here, above SDL's last scancode (511).
inline constexpr int kMouseKeys = 512;

// A key or mouse button a setting can hold. A key is told by where it is on the
// keyboard, whatever the layout.
struct BindableKey {
  int code;  // an SDL scancode, or kMouseKeys plus the button
  std::string_view name;
  std::string_view label;
  int linux_key;  // from linux/input-event-codes.h, 0 for a mouse button
};

// Null when there is none.
const BindableKey* FindKeyByCode(int code);
const BindableKey* FindKeyByName(std::string_view name);
const BindableKey* FindKeyByLinuxKey(int linux_key);

}  // namespace nightcap::runtime

#endif  // NIGHTCAP_RUNTIME_BINDABLE_KEYS_H_
