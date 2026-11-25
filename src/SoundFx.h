#pragma once

// Short UI sound effects for the launcher (console-style feedback). The sounds
// are synthesized at first use (no audio files to ship) and played
// asynchronously; a new sound replaces the one still playing.

namespace SoundFx {

enum class Sound {
    Move,      // selection moved
    Select,    // A on a tile / menu entry, drop
    Back,      // B: close menu, leave folder, cancel
    MenuOpen,  // START menu
    Launch,    // starting an app or game
    Open,      // launcher appears
    Close,     // launcher goes away
    Error,     // something didn't work
};

void Play(Sound sound);
void SetEnabled(bool enabled);
bool Enabled();

}  // namespace SoundFx
