#pragma once

#ifdef __cplusplus
#define ESP_STATIC_ASSERT(expr, msg) static_assert(expr, msg)
#else
#define ESP_STATIC_ASSERT(expr, msg) _Static_assert(expr, msg)
#endif
