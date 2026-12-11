#include <cstdint>
#include <cstdio>
#include <map>

#include "bq27220.h"
#include "bq27220_reg.h"

#define CHECK(test) do { if (!(test)) { std::fprintf(stderr, "BQ27220 check failed at %d: %s\n", __LINE__, #test); return 1; } } while (false)

namespace {

constexpr uint16_t OPERATION_CFGUPDATE = 1u << 10;

// Minimal register model of the gauge with bus fault injection.
struct FakeGauge {
    std::map<uint16_t, uint16_t> params;
    std::map<uint8_t, uint16_t> registers;
    uint16_t operation_status = static_cast<uint16_t>(Bq27220OperationStatusSecSealed << 1);
    uint8_t mac_data[2] = {0, 0};
    bool param_pending = false;
    uint16_t pending_address = 0;
    uint16_t pending_value = 0;

    int param_writes = 0;
    int enter_cfg_update = 0;
    int exit_cfg_update = 0;

    int fail_param_selects = 0;       // Next parameter read selections that fail
    int fail_param_write_count = 0;   // Remaining failures for the address below
    uint16_t fail_param_write_address = 0;
    int fail_register_reads = 0;      // Remaining failures for the register below
    uint8_t fail_register = 0;

    void set_security(uint16_t security)
    {
        operation_status = static_cast<uint16_t>((operation_status & ~0x6u) | (security << 1));
    }

    void control(uint16_t command)
    {
        switch (command) {
        case Control_DEVICE_NUMBER:
            mac_data[0] = 0x20;
            mac_data[1] = 0x02;
            break;
        case Control_FW_VERSION:
        case Control_HW_VERSION:
            mac_data[0] = 0x01;
            mac_data[1] = 0x00;
            break;
        case UnsealKey2:
            set_security(Bq27220OperationStatusSecUnsealed);
            break;
        case Control_SEALED:
            set_security(Bq27220OperationStatusSecSealed);
            break;
        case Control_ENTER_CFG_UPDATE:
            ++enter_cfg_update;
            operation_status |= OPERATION_CFGUPDATE;
            break;
        case Control_EXIT_CFG_UPDATE_REINIT:
            ++exit_cfg_update;
            operation_status &= static_cast<uint16_t>(~OPERATION_CFGUPDATE);
            break;
        default:
            break;
        }
    }

    esp_err_t transmit(const uint8_t *data, size_t length)
    {
        if ((data[0] == CommandControl) && (length == 3)) {
            control(static_cast<uint16_t>(data[1] | (data[2] << 8)));
            return ESP_OK;
        }
        if ((data[0] == CommandSelectSubclass) && (length == 3)) {
            if (fail_param_selects > 0) {
                --fail_param_selects;
                return ESP_ERR_TIMEOUT;
            }
            const uint16_t value = params[static_cast<uint16_t>(data[1] | (data[2] << 8))];
            mac_data[0] = static_cast<uint8_t>(value >> 8);
            mac_data[1] = static_cast<uint8_t>(value & 0xFF);
            return ESP_OK;
        }
        if ((data[0] == CommandSelectSubclass) && (length == 5)) {
            const uint16_t address = static_cast<uint16_t>(data[1] | (data[2] << 8));
            if ((address == fail_param_write_address) && (fail_param_write_count > 0)) {
                --fail_param_write_count;
                return ESP_ERR_TIMEOUT;
            }
            param_pending = true;
            pending_address = address;
            pending_value = static_cast<uint16_t>((data[3] << 8) | data[4]);
            return ESP_OK;
        }
        if ((data[0] == CommandMACDataSum) && (length == 3)) {
            if (param_pending) {
                params[pending_address] = pending_value;
                param_pending = false;
                ++param_writes;
            }
            return ESP_OK;
        }
        return ESP_FAIL;
    }

    esp_err_t read(uint8_t address, uint8_t *data)
    {
        if ((address == fail_register) && (fail_register_reads > 0)) {
            --fail_register_reads;
            return ESP_ERR_TIMEOUT;
        }
        uint16_t value = 0;
        if (address == CommandMACData) {
            data[0] = mac_data[0];
            data[1] = mac_data[1];
            return ESP_OK;
        }
        if (address == CommandOperationStatus) {
            value = operation_status;
        } else if (address == CommandDesignCapacity) {
            value = params[AddressDesignCapacity];
        } else {
            value = registers[address];
        }
        data[0] = static_cast<uint8_t>(value & 0xFF);
        data[1] = static_cast<uint8_t>(value >> 8);
        return ESP_OK;
    }
};

FakeGauge *g_gauge = nullptr;

ParamCEDV make_profile()
{
    ParamCEDV profile = {};
    profile.full_charge_cap = 650;
    profile.design_cap = 650;
    profile.EMF = 3670;
    profile.T0 = 4547;
    profile.DOD20 = 3969;
    profile.DOD50 = 3824;
    profile.EDV2 = 3535;
    return profile;
}

void store_profile_key(FakeGauge &gauge, const ParamCEDV &profile)
{
    gauge.params[AddressDesignCapacity] = profile.design_cap;
    gauge.params[AddressEMF] = profile.EMF;
    gauge.params[AddressT0] = profile.T0;
    gauge.params[AddressStartDOD20] = profile.DOD20;
    gauge.params[AddressStartDOD50] = profile.DOD50;
}

bq27220_handle_t init_gauge(FakeGauge &gauge, ParamCEDV &profile)
{
    g_gauge = &gauge;
    bq27220_config_t config = {};
    config.cedv = &profile;
    return bq27220_init(&config);
}

int test_matching_profile_is_kept()
{
    FakeGauge gauge;
    ParamCEDV profile = make_profile();
    store_profile_key(gauge, profile);
    bq27220_handle_t handle = init_gauge(gauge, profile);
    CHECK(handle != nullptr);
    CHECK(gauge.enter_cfg_update == 0);
    CHECK(gauge.param_writes == 0);
    CHECK(bq27220_deinit(handle));
    return 0;
}

int test_short_read_failure_does_not_rewrite_profile()
{
    FakeGauge gauge;
    ParamCEDV profile = make_profile();
    store_profile_key(gauge, profile);
    gauge.fail_param_selects = 1;
    bq27220_handle_t handle = init_gauge(gauge, profile);
    CHECK(handle != nullptr);
    CHECK(gauge.enter_cfg_update == 0);
    CHECK(gauge.param_writes == 0);
    CHECK(bq27220_deinit(handle));
    return 0;
}

int test_lasting_read_failure_does_not_rewrite_profile()
{
    FakeGauge gauge;
    ParamCEDV profile = make_profile();
    store_profile_key(gauge, profile);
    gauge.fail_param_selects = 1000;
    bq27220_handle_t handle = init_gauge(gauge, profile);
    CHECK(handle != nullptr);
    CHECK(gauge.enter_cfg_update == 0);
    CHECK(gauge.param_writes == 0);
    CHECK(bq27220_deinit(handle));

    FakeGauge capacity_gauge;
    store_profile_key(capacity_gauge, profile);
    capacity_gauge.fail_register = CommandDesignCapacity;
    capacity_gauge.fail_register_reads = 1000;
    handle = init_gauge(capacity_gauge, profile);
    CHECK(handle != nullptr);
    CHECK(capacity_gauge.enter_cfg_update == 0);
    CHECK(capacity_gauge.param_writes == 0);
    CHECK(bq27220_deinit(handle));
    return 0;
}

int test_wrong_dod50_is_rewritten()
{
    FakeGauge gauge;
    ParamCEDV profile = make_profile();
    store_profile_key(gauge, profile);
    gauge.params[AddressStartDOD50] = 3880;
    bq27220_handle_t handle = init_gauge(gauge, profile);
    CHECK(handle != nullptr);
    CHECK(gauge.enter_cfg_update == 1);
    CHECK(gauge.exit_cfg_update == 1);
    CHECK(gauge.params[AddressStartDOD50] == profile.DOD50);
    CHECK(bq27220_deinit(handle));
    return 0;
}

int test_different_profile_is_written()
{
    FakeGauge gauge;
    ParamCEDV profile = make_profile();
    bq27220_handle_t handle = init_gauge(gauge, profile);
    CHECK(handle != nullptr);
    CHECK(gauge.enter_cfg_update == 1);
    CHECK(gauge.exit_cfg_update == 1);
    CHECK(gauge.param_writes == 26);
    CHECK(gauge.params[AddressDesignCapacity] == profile.design_cap);
    CHECK(gauge.params[AddressStartDOD50] == profile.DOD50);
    CHECK(gauge.params[AddressEDV2] == profile.EDV2);
    CHECK(bq27220_deinit(handle));
    return 0;
}

int test_short_write_failure_is_repeated()
{
    FakeGauge gauge;
    ParamCEDV profile = make_profile();
    gauge.fail_param_write_address = AddressStartDOD50;
    gauge.fail_param_write_count = 2;
    bq27220_handle_t handle = init_gauge(gauge, profile);
    CHECK(handle != nullptr);
    CHECK(gauge.param_writes == 26);
    CHECK(gauge.params[AddressStartDOD50] == profile.DOD50);
    CHECK(gauge.params[AddressEDV2] == profile.EDV2);
    CHECK(bq27220_deinit(handle));
    return 0;
}

int test_lasting_write_failure_fails_init()
{
    FakeGauge gauge;
    ParamCEDV profile = make_profile();
    gauge.fail_param_write_address = AddressStartDOD50;
    gauge.fail_param_write_count = 1000;
    bq27220_handle_t handle = init_gauge(gauge, profile);
    CHECK(handle == nullptr);
    CHECK(gauge.enter_cfg_update == 1);
    CHECK(gauge.exit_cfg_update == 1);
    CHECK((gauge.operation_status & OPERATION_CFGUPDATE) == 0);
    CHECK(gauge.params.count(AddressStartDOD60) == 0);
    return 0;
}

int test_measurement_reports_read_failures()
{
    FakeGauge gauge;
    ParamCEDV profile = make_profile();
    store_profile_key(gauge, profile);
    bq27220_handle_t handle = init_gauge(gauge, profile);
    CHECK(handle != nullptr);

    gauge.registers[CommandBatteryStatus] = 0x0001;
    gauge.registers[CommandStateOfCharge] = 87;
    gauge.registers[CommandVoltage] = 4012;
    gauge.registers[CommandCurrent] = static_cast<uint16_t>(-120);
    bq27220_measurement_t measurement = {};
    CHECK(bq27220_read_measurement(handle, &measurement));
    CHECK(measurement.status.DSG);
    CHECK(measurement.state_of_charge == 87);
    CHECK(measurement.voltage_mv == 4012);
    CHECK(measurement.current_ma == -120);

    const uint8_t sampled[] = {CommandBatteryStatus, CommandStateOfCharge, CommandVoltage, CommandCurrent};
    for (uint8_t address : sampled) {
        bq27220_measurement_t untouched = {};
        untouched.voltage_mv = 1234;
        gauge.fail_register = address;
        gauge.fail_register_reads = 1;
        CHECK(!bq27220_read_measurement(handle, &untouched));
        CHECK(untouched.voltage_mv == 1234);
    }

    // A status word of zero is a value, not a read failure.
    gauge.registers[CommandBatteryStatus] = 0;
    BatteryStatus status = {};
    status.full = 0xFFFF;
    CHECK(bq27220_get_battery_status(handle, &status) == BQ27220_SUCCESS);
    CHECK(status.full == 0);
    gauge.fail_register = CommandBatteryStatus;
    gauge.fail_register_reads = 1;
    CHECK(bq27220_get_battery_status(handle, &status) == BQ27220_ERROR);
    CHECK(bq27220_deinit(handle));
    return 0;
}

} // namespace

extern "C" {

struct i2c_master_dev_t {
    int unused;
};

esp_err_t i2c_master_bus_add_device(
    i2c_master_bus_handle_t, const i2c_device_config_t *, i2c_master_dev_handle_t *device
)
{
    static i2c_master_dev_t fake_device;
    *device = &fake_device;
    return ESP_OK;
}

esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t)
{
    return ESP_OK;
}

esp_err_t i2c_master_transmit(i2c_master_dev_handle_t, const uint8_t *data, size_t length, int)
{
    return g_gauge->transmit(data, length);
}

esp_err_t i2c_master_transmit_receive(
    i2c_master_dev_handle_t, const uint8_t *write_data, size_t, uint8_t *read_data, size_t, int
)
{
    return g_gauge->read(write_data[0], read_data);
}

} // extern "C"

int main()
{
    if (test_matching_profile_is_kept() != 0) {
        return 1;
    }
    if (test_short_read_failure_does_not_rewrite_profile() != 0) {
        return 1;
    }
    if (test_lasting_read_failure_does_not_rewrite_profile() != 0) {
        return 1;
    }
    if (test_wrong_dod50_is_rewritten() != 0) {
        return 1;
    }
    if (test_different_profile_is_written() != 0) {
        return 1;
    }
    if (test_short_write_failure_is_repeated() != 0) {
        return 1;
    }
    if (test_lasting_write_failure_fails_init() != 0) {
        return 1;
    }
    if (test_measurement_reports_read_failures() != 0) {
        return 1;
    }
    std::puts("bq27220 driver test PASS");
    return 0;
}
