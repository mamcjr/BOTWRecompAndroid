// (BOTWRecompAndroid) SavageWind-Coop's UPnP port forwarding is Windows-only; on a phone a hotspot or the same Wi-Fi
// needs none, and mobile data is behind CGNAT anyway: nothing is asked of the router.
#pragma once
static inline void coop_upnp_start(int port) { (void)port; }
static inline void coop_upnp_stop(void) {}
