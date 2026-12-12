#pragma once

#include "DeterminismChecker.h"
#include "InputReplay.h"
#include "LockstepSession.h"

namespace RTE {

	/// Gets whether the simulation has to play out exactly the same every time it's run from the same start with the same input, as it does when input is being recorded or played back, in a lockstep multiplayer game, or when determinism is being checked.
	/// While this is so, things that would let the real world leak into the simulation are kept out of it: pathing requests complete by the next sim update rather than whenever their threads get done, there's a set number of Lua states rather than one per CPU core, and scripts get sim time where they ask for real time.
	/// @return Whether the simulation has to be deterministic.
	inline bool SimulationMustBeDeterministic() { return InputReplay::IsActive() || LockstepSession::IsActive() || DeterminismChecker::IsActive(); }
} // namespace RTE
