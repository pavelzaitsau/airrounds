// SPDX-License-Identifier: GPL-3.0-only
#pragma once

namespace airrounds {

// The release version of the ESP32 firmware. Keep it equal to fap_version in
// flipper/application.fam; tests/mac/test_version.py fails `make check` otherwise.
constexpr char firmwareVersion[] = "0.2";

} // namespace airrounds
