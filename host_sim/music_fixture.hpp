#pragma once

namespace host_sim {

// Points the music data layer at a temporary folder with deterministic tracks.
// An existing ESP_CHATBOT_MUSIC_DIR is kept unless `force` is set.
void prepare_music_fixture(bool force);

// Points the radio at a temporary station file. An existing
// ESP_CHATBOT_RADIO_FILE is kept unless `force` is set.
void prepare_radio_fixture(bool force);

} // namespace host_sim
