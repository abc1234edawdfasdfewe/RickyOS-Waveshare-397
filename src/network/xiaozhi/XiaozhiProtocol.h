#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>

namespace xiaozhi::wire {
constexpr size_t MAX_JSON = 4096;
constexpr size_t MAX_OPUS = 1275;
constexpr size_t UDP_HEADER = 16;
constexpr size_t MAX_UDP = UDP_HEADER + MAX_OPUS;
constexpr char BOARD_TYPE[] = "esp32-s3-epaper-3.97";
constexpr char ACTIVATION_V1_PAYLOAD[] = "{}";
enum class ActivationResult { Activated, Pending, Failed };
inline ActivationResult activationResult(int httpStatus) {
  return httpStatus == 200   ? ActivationResult::Activated
         : httpStatus == 202 ? ActivationResult::Pending
                             : ActivationResult::Failed;
}
inline bool identityAtom(const char* value) {
  if (!value || !*value) return false;
  for (const char* p = value; *p; ++p)
    if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '-' || *p == '_' ||
          *p == '.' || *p == ':' || *p == '+'))
      return false;
  return true;
}
inline bool provisioningBody(char* out, size_t capacity, const char* deviceId, const char* clientId,
                             const char* version) {
  if (!out || !capacity || !identityAtom(deviceId) || !identityAtom(clientId) || !identityAtom(version)) return false;
  const int count = snprintf(
      out, capacity,
      "{\"version\":2,\"flash_size\":16777216,\"psram_size\":8388608,\"mac_address\":\"%s\","
      "\"uuid\":\"%s\",\"chip_model_name\":\"esp32s3\",\"application\":{\"name\":\"RickyOS\","
      "\"version\":\"%s\"},\"board\":{\"type\":\"%s\",\"name\":\"%s\",\"manufacturer\":\"waveshare\",\"mac\":\"%s\"}}",
      deviceId, clientId, version, BOARD_TYPE, BOARD_TYPE, deviceId);
  return count > 0 && static_cast<size_t>(count) < capacity;
}

inline uint16_t be16(const uint8_t* p) { return static_cast<uint16_t>(p[0] << 8 | p[1]); }
inline uint32_t be32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 8 |
         p[3];
}
inline void put16(uint8_t* p, uint16_t value) {
  p[0] = value >> 8;
  p[1] = value;
}
inline void put32(uint8_t* p, uint32_t value) {
  p[0] = value >> 24;
  p[1] = value >> 16;
  p[2] = value >> 8;
  p[3] = value;
}
inline bool decodeHex(const char* hex, uint8_t* out, size_t size) {
  if (!hex || strlen(hex) != size * 2) return false;
  const auto digit = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  for (size_t i = 0; i < size; ++i) {
    const int a = digit(hex[i * 2]), b = digit(hex[i * 2 + 1]);
    if (a < 0 || b < 0) return false;
    out[i] = static_cast<uint8_t>(a * 16 + b);
  }
  return true;
}
inline bool validUdp(const uint8_t* packet, size_t length, uint32_t lastSequence) {
  return packet && length >= UDP_HEADER && length <= MAX_UDP && packet[0] == 1 &&
         be16(packet + 2) == length - UDP_HEADER && be32(packet + 12) > lastSequence;
}
inline bool officialHost(const char* host) {
  if (!host) return false;
  const size_t n = strlen(host);
  for (const char* suffix : {"tenclass.net", "xiaozhi.me"}) {
    const size_t s = strlen(suffix);
    if (n >= s && strcmp(host + n - s, suffix) == 0 && (n == s || host[n - s - 1] == '.')) return true;
  }
  return false;
}
inline bool validSession(const char* value) {
  if (!value || !*value || strlen(value) > 96) return false;
  for (const char* p = value; *p; ++p)
    if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '-' || *p == '_' ||
          *p == '.'))
      return false;
  return true;
}
}  // namespace xiaozhi::wire
