// Deus Ex: Human Revolution: game-specific host code (game_fixes.cpp).

#pragma once

namespace deusexhr {

// Forgets which disc is in the drive and which threads have started. Both hosts call it before the
// guest starts, because an app can start the game more than once in one process.
void ResetGameFixes();

}  // namespace deusexhr
