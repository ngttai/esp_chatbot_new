#include <cstdio>
#include <string>
#include "sd_card/sd_card_recovery.hpp"

#define CHECK(test) do { if (!(test)) { std::fprintf(stderr, "SD card check failed at %d: %s\n", __LINE__, #test); return 1; } } while (false)

namespace {

// Card double: answers status requests only while inserted and initialised.
struct FakeCard {
    bool inserted = true;
    bool initialised = true;
    bool volume_valid = true;
    std::string calls;
};

bool responds(void *ctx)
{
    auto *card = static_cast<FakeCard *>(ctx);
    card->calls += 's';
    return card->inserted && card->initialised;
}

void invalidate_volume(void *ctx)
{
    auto *card = static_cast<FakeCard *>(ctx);
    card->calls += 'v';
    card->volume_valid = false;
}

bool reinitialise(void *ctx)
{
    auto *card = static_cast<FakeCard *>(ctx);
    card->calls += 'i';
    card->initialised = card->inserted;
    return card->initialised;
}

sd_card::CardOps ops_for(FakeCard &card)
{
    return {responds, invalidate_volume, reinitialise, &card};
}

int test_healthy_card_is_left_alone()
{
    FakeCard card;
    CHECK(sd_card::recover_card(ops_for(card)) == sd_card::Outcome::Healthy);
    CHECK(card.calls == "s");
    CHECK(card.volume_valid);
    return 0;
}

int test_removed_card_is_absent()
{
    FakeCard card;
    card.inserted = false;
    CHECK(sd_card::recover_card(ops_for(card)) == sd_card::Outcome::Absent);
    CHECK(card.calls == "svi");
    CHECK(!card.volume_valid);
    return 0;
}

int test_reinserted_card_is_recovered()
{
    FakeCard card;
    // Insertion powers the card up uninitialised.
    card.initialised = false;
    CHECK(sd_card::recover_card(ops_for(card)) == sd_card::Outcome::Recovered);
    // The volume is dropped before the card is initialised.
    CHECK(card.calls == "svis");
    CHECK(!card.volume_valid);

    card.calls.clear();
    CHECK(sd_card::recover_card(ops_for(card)) == sd_card::Outcome::Healthy);
    CHECK(card.calls == "s");
    return 0;
}

int test_absent_then_inserted()
{
    FakeCard card;
    card.inserted = false;
    card.initialised = false;
    CHECK(sd_card::recover_card(ops_for(card)) == sd_card::Outcome::Absent);
    card.inserted = true;
    CHECK(sd_card::recover_card(ops_for(card)) == sd_card::Outcome::Recovered);
    return 0;
}

} // namespace

int main()
{
    if (test_healthy_card_is_left_alone() != 0) return 1;
    if (test_removed_card_is_absent() != 0) return 1;
    if (test_reinserted_card_is_recovered() != 0) return 1;
    if (test_absent_then_inserted() != 0) return 1;
    std::puts("sd_card_recovery_test passed");
    return 0;
}
