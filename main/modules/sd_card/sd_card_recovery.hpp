#pragma once

namespace sd_card {

enum class Outcome {
    Healthy,   // The card answered; nothing was changed.
    Recovered, // The card was initialised again.
    Absent,    // No card answered.
};

struct CardOps {
    // Returns true when the card answers a status request.
    bool (*responds)(void *ctx);
    // Makes the filesystem mount the volume again on its next access.
    void (*invalidate_volume)(void *ctx);
    // Runs the card initialisation sequence; returns true on success.
    bool (*reinitialise)(void *ctx);
    void *ctx;
};

// Brings back a card that stopped answering. The volume is invalidated before
// the card is initialised so no cached filesystem state survives a card change.
inline Outcome recover_card(const CardOps &ops)
{
    if (ops.responds(ops.ctx)) return Outcome::Healthy;
    ops.invalidate_volume(ops.ctx);
    if (!ops.reinitialise(ops.ctx)) return Outcome::Absent;
    return ops.responds(ops.ctx) ? Outcome::Recovered : Outcome::Absent;
}

} // namespace sd_card
