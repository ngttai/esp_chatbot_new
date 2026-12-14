/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

// Accepts UI test commands on the USB Serial/JTAG receive channel: synthetic
// touch, state queries and screen capture. Log output is not changed.
namespace remote_control {

// Starts the command task. Call once the display is running.
void start();

} // namespace remote_control
