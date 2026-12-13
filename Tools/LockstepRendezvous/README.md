# Lockstep rendezvous server

Lets lockstep multiplayer games be joined by a short **game code**, through home routers' NATs, without anyone forwarding ports.

The host's game registers with the server and gets a code, like `PT55XY`. A player joining by that code asks the server for the host,
and the server gets both routers to let each other's packets through (NAT punch-through, with RakNet's `NatPunchthroughServer`).
The two games then connect directly. The game itself never goes through the server, so it needs next to no bandwidth or CPU.

It has to run on a machine both players can reach, with a public IP address, such as a small VPS, with its UDP port (61111 by default) open.
Everyone then sets the same server in the game's **Multiplayer** window, under **Rendezvous server**, as `address` or `address:port`.

Getting through doesn't work if both routers are symmetric NATs, which some mobile and corporate networks are. The host then has to forward its game port (27450) instead, and the others join by its address.

## Running it

The release has a Linux build, `LockstepRendezvous-linux-x86_64`, linked statically, so it runs on any x86_64 Linux:

    chmod +x LockstepRendezvous-linux-x86_64
    ./LockstepRendezvous-linux-x86_64 [port]

Or with Docker, built from the repository's root:

    docker build -f Tools/LockstepRendezvous/Dockerfile -t cortex-lockstep-rendezvous .
    docker run -d --restart unless-stopped --network host cortex-lockstep-rendezvous [port]

On Linux, `--network host` is the most reliable way to give it its UDP port. (Docker Desktop's port publishing on macOS didn't pass its traffic in testing; run the binary directly there.)

## Building it

On Linux or macOS, with only a C++20 compiler, from anywhere:

    Tools/LockstepRendezvous/build.sh [output path]

The game's own Meson build also builds it, as `LockstepRendezvous`, next to the game.

## What it keeps

Only the games currently registered (their codes, and their hosts' RakNet IDs), forgotten as soon as a host disconnects, and how many codes each IP address looked up in the last minute,
so codes can't be found by trying them all (20 a minute at most). It keeps no logs besides games being registered and gone.
