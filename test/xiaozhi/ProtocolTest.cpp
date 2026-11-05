#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>

#include "network/xiaozhi/XiaozhiProtocol.h"

int main() {
  namespace w = xiaozhi::wire;
  char body[768];
  assert(w::provisioningBody(body, sizeof(body), "11:22:33:44:55:66", "01234567-89ab-5cde-8012-3456789abcde",
                             "1.1.7-dev"));
  assert(strstr(body, "\"type\":\"esp32-s3-epaper-3.97\""));
  assert(strstr(body, "\"name\":\"esp32-s3-epaper-3.97\""));
  assert(strstr(body, "\"manufacturer\":\"waveshare\""));
  assert(strstr(body, "\"name\":\"RickyOS\",\"version\":\"1.1.7-dev\""));
  assert(!strstr(body, "waveshare_epaper_3_97"));
  assert(!w::provisioningBody(body, 20, "11:22:33:44:55:66", "uuid", "1.1.7-dev"));
  assert(!w::provisioningBody(body, sizeof(body), "11:22:33:44:55:66", "uuid", "1.1\"injected"));
  assert(strcmp(w::ACTIVATION_V1_PAYLOAD, "{}") == 0);
  assert(w::activationResult(202) == w::ActivationResult::Pending);
  assert(w::activationResult(200) == w::ActivationResult::Activated);
  assert(w::activationResult(401) == w::ActivationResult::Failed);
  assert(w::officialHost("api.tenclass.net"));
  assert(w::officialHost("mqtt.xiaozhi.me"));
  assert(!w::officialHost("api.tenclass.net.example.org"));
  assert(!w::officialHost("eviltenclass.net"));
  assert(!w::officialHost(""));
  assert(!w::officialHost(nullptr));
  std::array<uint8_t, 16> key{};
  assert(w::decodeHex("0123456789ABCDEFfedcba9876543210", key.data(), key.size()));
  assert(key[0] == 1 && key[15] == 0x10);
  assert(!w::decodeHex("0123456789ABCDEFfedcba987654321", key.data(), key.size()));
  assert(!w::decodeHex("0123456789ABCDEFfedcba987654321X", key.data(), key.size()));
  assert(w::validSession("ff3c17-abc_def.123"));
  assert(!w::validSession("escape\"injection"));
  assert(!w::validSession("newline\n"));
  assert(!w::validSession(""));
  std::array<uint8_t, w::MAX_UDP + 1> packet{};
  packet[0] = 1;
  for (size_t bytes = 1; bytes <= w::MAX_OPUS; ++bytes) {
    w::put16(packet.data() + 2, bytes);
    w::put32(packet.data() + 8, 0x01020304);
    w::put32(packet.data() + 12, bytes + 1);
    assert(w::be16(packet.data() + 2) == bytes);
    assert(w::be32(packet.data() + 8) == 0x01020304);
    assert(w::validUdp(packet.data(), bytes + w::UDP_HEADER, bytes));
    assert(!w::validUdp(packet.data(), bytes + w::UDP_HEADER, bytes + 1));
    assert(!w::validUdp(packet.data(), bytes + w::UDP_HEADER - 1, 0));
  }
  assert(!w::validUdp(packet.data(), packet.size(), 0));
  packet[0] = 2;
  assert(!w::validUdp(packet.data(), w::MAX_UDP, 0));
  std::puts("Xiaozhi wire: bounds, byte order, replay rejection, hex keys and official hostname boundaries passed.");
}
