#pragma once

#include <cstdint>
#include <string>

struct EarbudsLink {
    bool connected = false;
    uint64_t address = 0;
    std::wstring name;
};

struct BatteryLevels {
    int left = -1;       // -1 = unknown / unavailable
    int right = -1;
    int caseLevel = -1;
    unsigned int charging = 0;  // bit0 = left, bit1 = right, bit2 = case

    bool any() const { return left >= 0 || right >= 0 || caseLevel >= 0; }
};

// Matches vivo / iQOO TWS earbuds only, never phones, watches or other Bluetooth devices.
bool IsVivoEarbudsName(const std::wstring& name);

// Finds a vivo earbuds device that is currently connected as a classic Bluetooth audio device.
bool FindConnectedVivoEarbuds(EarbudsLink& out);

// Opens the private vivo GAIA RFCOMM channel and asks for battery levels (0x0207 -> 0x8207).
bool QueryVivoBattery(uint64_t address, BatteryLevels& out,
                      int connectTimeoutMs = 2500, int readTimeoutMs = 1400);
