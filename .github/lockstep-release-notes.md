Lockstep online multiplayer for Cortex Command, built on the Cortex Command Community Project.

Every player's machine runs the whole game, and only the players' input goes over the network, so it plays like a local game rather than a video stream. Players who desync, pause, or crash get back in sync by catching up with the others.

**Everyone has to play the same release on the same OS, at the same game resolution.**

Unzip it and run `Cortex Command.exe`. To host, the host's UDP port 27450 has to be reachable by the others (open it on the router, or use a virtual LAN such as Tailscale or ZeroTier).
