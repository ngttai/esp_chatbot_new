# HLS .aac segments start with an ID3 tag, which the decoder probe reads as MP3.
# When AAC was requested, skip the tag and keep AAC unless the data is clearly another container.
audio_ownership_replace_source(espressif__gmf_audio "esp_gmf_audio_dec.c"
    [=[esp_audio_simple_dec_type_t dec_type = audio_dec_detect_type(audio_dec->in_data.buffer, audio_dec->in_data.len, dec_cfg->dec_type);]=]
    [=[if (dec_cfg->dec_type == ESP_AUDIO_SIMPLE_DEC_TYPE_AAC && audio_dec->in_data.len >= 10 &&
            MATCH_HEADER(audio_dec->in_data.buffer, 0, "ID3")) {
            const uint8_t *b = audio_dec->in_data.buffer;
            uint32_t tag = 10 + (((uint32_t)(b[6] & 0x7F) << 21) | ((uint32_t)(b[7] & 0x7F) << 14) |
                                 ((uint32_t)(b[8] & 0x7F) << 7) | (uint32_t)(b[9] & 0x7F));
            if (tag < audio_dec->in_data.len &&
                audio_dec_check_type(b + tag, audio_dec->in_data.len - tag, ESP_AUDIO_SIMPLE_DEC_TYPE_AAC)) {
                audio_dec->in_data.buffer += tag;
                audio_dec->in_data.len -= tag;
                ESP_LOGI(TAG, "Skipped ID3 tag (%lu bytes) before AAC", (unsigned long)tag);
            }
        }
        esp_audio_simple_dec_type_t dec_type;
        if (dec_cfg->dec_type == ESP_AUDIO_SIMPLE_DEC_TYPE_AAC &&
            !audio_dec_check_type(audio_dec->in_data.buffer, audio_dec->in_data.len, ESP_AUDIO_SIMPLE_DEC_TYPE_WAV) &&
            !audio_dec_check_type(audio_dec->in_data.buffer, audio_dec->in_data.len, ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC) &&
            !audio_dec_check_type(audio_dec->in_data.buffer, audio_dec->in_data.len, ESP_AUDIO_SIMPLE_DEC_TYPE_M4A) &&
            !audio_dec_check_type(audio_dec->in_data.buffer, audio_dec->in_data.len, ESP_AUDIO_SIMPLE_DEC_TYPE_OGG) &&
            !audio_dec_check_type(audio_dec->in_data.buffer, audio_dec->in_data.len, ESP_AUDIO_SIMPLE_DEC_TYPE_TS)) {
            dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_AAC;
        } else {
            dec_type = audio_dec_detect_type(audio_dec->in_data.buffer, audio_dec->in_data.len, dec_cfg->dec_type);
        }]=])

# HLS .ts segments must reach the decoder under the fourcc its TS parser is registered with.
audio_ownership_replace_source(jason-mao__av_processor "src/audio_processor.c"
    [=[music_info.format_id = ESP_FOURCC_M2TS;]=]
    [=[music_info.format_id = ESP_FOURCC_TO_INT('T', 'S', ' ', ' ');]=])
