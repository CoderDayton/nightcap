# Dead ends

One line per approach that failed: what was tried, the result, why it failed.

- #189: resending the gamepad stick after mouse or keyboard input. Dropped before commit: PlayerModule
  only zeroes movement when PreferredInput becomes Touch, and native button dispatch can't clobber
  Thumbstick1, so the fix's premise was wrong.
- #189 repro: a uinput pad created after launching through `vpn-run` never reached SDL (no
  `[gamepad] detected` line, zero gamepad trace lines). Probably udev hotplug not crossing into the VPN's
  network namespace; create the pad before launch, then it is detected.
