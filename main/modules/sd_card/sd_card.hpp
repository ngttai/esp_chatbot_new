#pragma once

namespace sd_card {

// Checks the SD card and initialises it again when it was removed and
// inserted while running. Returns true when the card answers. May block for
// a few seconds while no card is present; do not call from the UI thread.
#ifdef ESP_PLATFORM
bool recover();
#else
inline bool recover()
{
    return true;
}
#endif

} // namespace sd_card
