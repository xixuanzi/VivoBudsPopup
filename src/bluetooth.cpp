#include "bluetooth.h"

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2bth.h>
#include <windows.h>
#include <bluetoothapis.h>

#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <vector>

#include "log.h"

namespace {

// vivo / iQOO private GAIA service over classic RFCOMM.
const GUID kVivoGaiaService = {0x00000837, 0xd102, 0x11e1,
                               {0x9b, 0x23, 0x00, 0x02, 0x5b, 0x00, 0xa5, 0xa5}};

// GAIA query 0x0207, vendor 0x001B, version 4, no payload:
// FF 04 00 00 | 001B 0207
const unsigned char kBatteryQuery[] = {0xFF, 0x04, 0x00, 0x00, 0x00, 0x1B, 0x02, 0x07};

std::wstring Lower(const std::wstring& s) {
    std::wstring out = s;
    for (auto& c : out) c = (wchar_t)towlower(c);
    return out;
}

bool Contains(const std::wstring& haystack, const wchar_t* needle) {
    return haystack.find(needle) != std::wstring::npos;
}

bool WaitWritable(SOCKET s, int timeoutMs) {
    fd_set wf, ef;
    FD_ZERO(&wf);
    FD_ZERO(&ef);
    FD_SET(s, &wf);
    FD_SET(s, &ef);
    timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
    return select(0, nullptr, &wf, &ef, &tv) > 0;
}

bool SendAll(SOCKET s, const unsigned char* data, int len) {
    int sent = 0;
    while (sent < len) {
        int r = send(s, reinterpret_cast<const char*>(data) + sent, len - sent, 0);
        if (r > 0) {
            sent += r;
            continue;
        }
        if (r == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) {
            if (!WaitWritable(s, 500)) return false;
            continue;
        }
        return false;
    }
    return true;
}

// Parses GAIA frames from the stream; returns true once a valid 0x8207 battery report is found.
bool ExtractBattery(std::vector<unsigned char>& buf, BatteryLevels& out) {
    for (;;) {
        // Resynchronise on the 0xFF frame delimiter.
        size_t skip = 0;
        while (skip < buf.size() && buf[skip] != 0xFF) ++skip;
        if (skip > 0) buf.erase(buf.begin(), buf.begin() + (std::ptrdiff_t)skip);
        if (buf.size() < 3) return false;

        const unsigned char flags = buf[2];
        const size_t lenField = (flags & 0x02) ? 2 : 1;
        if (buf.size() < 3 + lenField) return false;

        const size_t payloadLen = (flags & 0x02)
            ? ((size_t)buf[3] << 8 | buf[4])
            : (size_t)buf[3];
        const size_t headerLen = 3 + lenField + 4;  // FF ver flags [len] vendor(2) cmd(2)
        const size_t checksum = (flags & 0x01) ? 1 : 0;
        const size_t frameLen = headerLen + payloadLen + checksum;

        if (frameLen > 4096) {
            buf.erase(buf.begin());  // nonsense length, drop leading 0xFF and resync
            continue;
        }
        if (buf.size() < frameLen) return false;

        const size_t off = 3 + lenField;
        const unsigned int vendor = ((unsigned int)buf[off] << 8) | buf[off + 1];
        const unsigned int cmd = ((unsigned int)buf[off + 2] << 8) | buf[off + 3];
        const unsigned char* payload = buf.data() + headerLen;

        if (vendor == 0x001B && cmd == 0x8207 && payloadLen >= 5) {
            // status, left %, right %, case %, charging bits
            out.left = payload[1] <= 100 ? payload[1] : -1;
            out.right = payload[2] <= 100 ? payload[2] : -1;
            out.caseLevel = payload[3] <= 100 ? payload[3] : -1;
            out.charging = payload[4];
            buf.erase(buf.begin(), buf.begin() + (std::ptrdiff_t)frameLen);
            if (out.any()) return true;
            continue;  // all components invalid, keep waiting for a usable report
        }

        buf.erase(buf.begin(), buf.begin() + (std::ptrdiff_t)frameLen);
    }
}

}  // namespace

bool IsVivoEarbudsName(const std::wstring& name) {
    const std::wstring s = Lower(name);
    const bool brand = Contains(s, L"vivo") || Contains(s, L"iqoo");
    const bool buds = Contains(s, L"tws") || Contains(s, L"buds") || Contains(s, L"earbuds");
    if (!brand || !buds) return false;

    static const wchar_t* const kNotBuds[] = {
        L"watch", L"band", L"phone", L"pad", L"book", L"speaker", L" tv", L"tv ", L"mouse", L"keyboard"
    };
    for (const wchar_t* word : kNotBuds) {
        if (Contains(s, word)) return false;
    }
    return true;
}

bool FindConnectedVivoEarbuds(EarbudsLink& out) {
    out = EarbudsLink{};

    BLUETOOTH_DEVICE_SEARCH_PARAMS search{};
    search.dwSize = sizeof(search);
    search.fReturnAuthenticated = TRUE;
    search.fReturnRemembered = TRUE;
    search.fReturnConnected = TRUE;
    search.fIssueInquiry = FALSE;
    search.cTimeoutMultiplier = 0;

    BLUETOOTH_DEVICE_INFO info{};
    info.dwSize = sizeof(info);

    HBLUETOOTH_DEVICE_FIND handle = BluetoothFindFirstDevice(&search, &info);
    if (!handle) return false;

    bool found = false;
    do {
        if (info.fConnected && IsVivoEarbudsName(info.szName)) {
            out.connected = true;
            out.address = info.Address.ullLong;
            out.name = info.szName;
            found = true;
            break;
        }
    } while (BluetoothFindNextDevice(handle, &info));

    BluetoothFindDeviceClose(handle);
    return found;
}

bool QueryVivoBattery(uint64_t address, BatteryLevels& out,
                      int connectTimeoutMs, int readTimeoutMs) {
    out = BatteryLevels{};

    SOCKET s = socket(AF_BTH, SOCK_STREAM, BTHPROTO_RFCOMM);
    if (s == INVALID_SOCKET) {
        LogLine(L"RFCOMM socket() failed, WSA " + std::to_wstring(WSAGetLastError()));
        return false;
    }

    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking);

    SOCKADDR_BTH sa{};
    sa.addressFamily = AF_BTH;
    sa.btAddr = address;
    sa.serviceClassId = kVivoGaiaService;
    sa.port = 0;  // let Windows resolve the RFCOMM channel through SDP

    int rc = connect(s, reinterpret_cast<sockaddr*>(&sa), sizeof(sa));
    if (rc == SOCKET_ERROR) {
        const int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK) {
            LogLine(L"RFCOMM connect() failed, WSA " + std::to_wstring(err));
            closesocket(s);
            return false;
        }

        fd_set wf, ef;
        FD_ZERO(&wf);
        FD_ZERO(&ef);
        FD_SET(s, &wf);
        FD_SET(s, &ef);
        timeval tv{connectTimeoutMs / 1000, (connectTimeoutMs % 1000) * 1000};
        const int sel = select(0, nullptr, &wf, &ef, &tv);
        if (sel <= 0) {
            LogLine(sel == 0 ? L"RFCOMM connect timed out"
                             : L"RFCOMM select() failed, WSA " + std::to_wstring(WSAGetLastError()));
            closesocket(s);
            return false;
        }
        int soError = 0;
        int soLen = sizeof(soError);
        getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soError), &soLen);
        if (soError != 0) {
            LogLine(L"RFCOMM connect failed, WSA " + std::to_wstring(soError));
            closesocket(s);
            return false;
        }
    }

    if (!SendAll(s, kBatteryQuery, (int)sizeof(kBatteryQuery))) {
        LogLine(L"RFCOMM send failed, WSA " + std::to_wstring(WSAGetLastError()));
        closesocket(s);
        return false;
    }

    const ULONGLONG deadline = GetTickCount64() + (ULONGLONG)readTimeoutMs;
    std::vector<unsigned char> buffer;
    bool ok = false;

    while (GetTickCount64() < deadline && !ok) {
        const ULONGLONG remaining = deadline - GetTickCount64();
        const int waitMs = (int)std::min<ULONGLONG>(remaining, 80);
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(s, &rf);
        timeval tv{waitMs / 1000, (waitMs % 1000) * 1000};
        const int sel = select(0, &rf, nullptr, nullptr, &tv);
        if (sel <= 0) continue;

        unsigned char chunk[512];
        const int r = recv(s, reinterpret_cast<char*>(chunk), (int)sizeof(chunk), 0);
        if (r > 0) {
            buffer.insert(buffer.end(), chunk, chunk + r);
            ok = ExtractBattery(buffer, out);
        } else if (r == 0) {
            LogLine(L"RFCOMM closed by earbuds");
            break;
        } else {
            const int err = WSAGetLastError();
            if (err != WSAEWOULDBLOCK) {
                LogLine(L"RFCOMM recv failed, WSA " + std::to_wstring(err));
                break;
            }
        }
    }

    closesocket(s);
    if (!ok) out = BatteryLevels{};
    return ok;
}
