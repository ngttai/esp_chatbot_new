#pragma once

#include "esp_err.h"

#define ESP_GOTO_ON_FALSE(a, err_code, goto_tag, log_tag, ...) do { \
    if (!(a)) { \
        ret = (err_code); \
        goto goto_tag; \
    } \
} while (0)

#define ESP_RETURN_ON_FALSE(a, err_code, log_tag, ...) do { \
    if (!(a)) { \
        return (err_code); \
    } \
} while (0)
