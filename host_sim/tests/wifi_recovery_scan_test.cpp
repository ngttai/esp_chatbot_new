#include <cstdio>
#include "brookesia/service_wifi/recovery_scan.hpp"

using R = esp_brookesia::service::wifi::RecoveryScan;
#define CHECK(test) do { if (!(test)) { std::fprintf(stderr, "Recovery scan check failed at %d: %s\n", __LINE__, #test); return 1; } } while (false)

int main()
{
    R r;
    CHECK(!r.is_armed());
    r.arm();
    CHECK(r.is_armed());
    CHECK(r.next_delay_ms() == 30000);
    CHECK(r.next_delay_ms() == 60000);
    CHECK(r.next_delay_ms() == 120000);
    CHECK(r.next_delay_ms() == 240000);
    CHECK(r.next_delay_ms() == 300000);
    CHECK(r.next_delay_ms() == 300000);
    r.arm();
    CHECK(r.next_delay_ms() == 300000);
    r.disarm();
    CHECK(!r.is_armed());
    r.arm();
    CHECK(r.next_delay_ms() == 30000);
    CHECK(R::TIMEOUT_MS > R::INTERVAL_MS);
    return 0;
}
