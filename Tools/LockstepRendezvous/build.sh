#!/bin/sh
# Builds the lockstep rendezvous server on Linux or macOS, needing only a C++ compiler, not the game's other dependencies.
# Usage, from anywhere: Tools/LockstepRendezvous/build.sh [output path, LockstepRendezvous by default]
# CXX picks the compiler, and LDFLAGS adds linker flags, like -static.
set -eu

root=$(cd "$(dirname "$0")/../.." && pwd)
output=${1:-LockstepRendezvous}
compiler=${CXX:-c++}
jobs=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)
objects=$(mktemp -d)
trap 'rm -rf "$objects"' EXIT

# RakNet is old code, built the way the game's build builds it.
export compiler root objects
find "$root/external/sources/RakNet/src" -name '*.cpp' | xargs -P "$jobs" -I {} sh -c \
	'"$compiler" -std=gnu++11 -O2 -w -fpermissive -I"$root/external/sources/RakNet/include" -c "$1" -o "$objects/$(basename "$1" .cpp).o"' sh {}

"$compiler" -std=c++20 -O2 -Wall \
	-isystem "$root/external/sources/RakNet/include" -I"$root/Source/System" \
	"$root/Tools/LockstepRendezvous/LockstepRendezvous.cpp" "$objects"/*.o \
	-lpthread ${LDFLAGS:-} -o "$output"
echo "Built $output"
