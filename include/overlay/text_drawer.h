#ifndef NIGHTCAP_OVERLAY_TEXT_DRAWER_H_
#define NIGHTCAP_OVERLAY_TEXT_DRAWER_H_

#include "overlay/canvas.h"

namespace nightcap::overlay {

// Draws with Roblox's own font. Each has a font of its own, so give every
// thread that draws one.
TextDrawer MakeTextDrawer();

}  // namespace nightcap::overlay

#endif  // NIGHTCAP_OVERLAY_TEXT_DRAWER_H_
