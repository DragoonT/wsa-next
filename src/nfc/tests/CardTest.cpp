// WSA-Next © 2026 Marek Wesołowski - wesmar
// Fake PC/SC card. No reader, card or Android is used: every APDU stays in this process.
#include <winsock2.h>
#include <Windows.h>
#include <winscard.h>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <functional>
#include <stop_token>
#include <string>
#include <vector>

namespace fake {
std::vector<std::vector<BYTE>> sent;
std::vector<BYTE> atr;
LONG establish(DWORD, LPCVOID, LPCVOID, LPSCARDCONTEXT context) { *context = 1; return SCARD_S_SUCCESS; }
LONG release(SCARDCONTEXT) { return SCARD_S_SUCCESS; }
LONG connect(SCARDCONTEXT, LPCWSTR, DWORD, DWORD, LPSCARDHANDLE card, LPDWORD protocol) {
    *card = 1;
    *protocol = SCARD_PROTOCOL_T0;
    return SCARD_S_SUCCESS;
}
LONG disconnect(SCARDHANDLE, DWORD) { return SCARD_S_SUCCESS; }
LONG attrib(SCARDHANDLE, DWORD, LPBYTE value, LPDWORD size) {
    std::memcpy(value, atr.data(), atr.size());
    *size = static_cast<DWORD>(atr.size());
    return SCARD_S_SUCCESS;
}
LONG transmit(SCARDHANDLE, LPCSCARD_IO_REQUEST, LPCBYTE apdu, DWORD size, LPSCARD_IO_REQUEST, LPBYTE out, LPDWORD outSize) {
    sent.emplace_back(apdu, apdu + size);
    out[0] = 0x90;
    out[1] = 0;
    *outSize = 2;
    return SCARD_S_SUCCESS;
}
}  // namespace fake
#define SCardEstablishContext fake::establish
#define SCardReleaseContext fake::release
#define SCardConnectW fake::connect
#define SCardDisconnect fake::disconnect
#define SCardGetAttrib fake::attrib
#define SCardTransmit fake::transmit
#include "../NfcBridge.cpp"

// The rest of the host is not part of this test.
namespace WN {
std::wstring ErrorText(std::wstring_view what, unsigned long) { return std::wstring(what); }
bool IsElevated() { return false; }
namespace Text { std::wstring Get(UINT) { return {}; } }
namespace Bt { void LogLine(std::string_view) {} }
namespace Guest {
void Serve(std::uint32_t, const char*, const std::function<void(std::uintptr_t, std::stop_token)>&, std::stop_token) {}
}
}  // namespace WN

using namespace WN::Nfc;

int main() {
    const std::vector<std::uint8_t> select{0x00, 0xa4, 0x04, 0x00, 0x07, 0xa0, 0, 0, 0, 0x04, 0x10, 0x10, 0x00};
    const std::vector<std::vector<std::uint8_t>> pin{
        {0x00, 0x20, 0x00, 0x80, 0x08, 0x24, 0x12, 0x34, 0xff, 0xff, 0xff, 0xff, 0xff},  // VERIFY (EMV plaintext PIN)
        {0x00, 0x21, 0x00, 0x80, 0x00},                                                // VERIFY, odd INS
        {0x84, 0x24, 0x00, 0x01, 0x00},                                                // EMV PIN CHANGE/UNBLOCK
        {0x00, 0x25, 0x00, 0x01, 0x00}, {0x00, 0x26, 0x00, 0x01}, {0x00, 0x28, 0x00, 0x01},
        {0x00, 0x2c, 0x00, 0x81}, {0x00, 0x2d, 0x00, 0x81, 0x00},
        {0x00, 0x20},                                                                  // truncated
    };

    // A payment card in a contact slot: an EMV ATR without the PC/SC storage-card RID.
    fake::atr = {0x3b, 0x6e, 0x00, 0x00, 0x80, 0x31, 0x80, 0x66, 0xb0, 0x84, 0x0c, 0x01, 0x6e, 0x01, 0x83, 0x00, 0x90, 0x00};
    {
        Card card;
        const auto tag = card.Open(L"Alcorlink USB Smart Card Reader 0");
        assert(tag && tag->uid.empty() && fake::sent.empty());  // no GET UID on a contact card
        // Since #115 PIN commands reach a card in a contact slot too, unchanged: picking a contact
        // reader is the user's decision, and the command line warns about it.
        for (const auto& apdu : pin) {
            if (apdu.size() >= 4) assert(card.Transmit(apdu));
        }
        assert(fake::sent.size() == pin.size() - 1);
        for (std::size_t i = 0; i + 1 < pin.size(); ++i) assert(fake::sent[i] == pin[i]);
        fake::sent.clear();
        assert(card.Transmit(select) && fake::sent.size() == 1 && fake::sent[0] == select);
        const std::vector<std::uint8_t> challenge{0x00, 0x84, 0x00, 0x00, 0x08};  // GET CHALLENGE passes
        assert(card.Transmit(challenge) && fake::sent.size() == 2);
    }

    // A contactless reader is held to the card on purpose: commands go through unchanged.
    fake::sent.clear();
    fake::atr = {0x3b, 0x88, 0x80, 0x01, 0x00, 0x00, 0x00, 0x00, 0x33, 0x81, 0x81, 0x00, 0x3a};
    {
        Card card;
        assert(card.Open(L"ACS ACR122U PICC Interface 0"));
        fake::sent.clear();  // GET UID
        for (const auto& apdu : pin) {
            if (apdu.size() >= 4) assert(card.Transmit(apdu));
        }
        assert(fake::sent.size() == pin.size() - 1);
    }
    std::puts("PASS fake PC/SC: commands, PIN commands too, reach the card unchanged in contact and contactless readers");
}
