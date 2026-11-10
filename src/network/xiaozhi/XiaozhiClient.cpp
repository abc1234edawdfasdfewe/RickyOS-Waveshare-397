#include "XiaozhiClient.h"

#if CROSSPOINT_CAP_MEDIA_AUDIO && !defined(SIMULATOR)
#include <Arduino.h>
#include <ArduinoJson.h>
#include <HalSystem.h>
#include <Logging.h>
#include <Memory.h>
#include <PubSubClient.h>
#include <SecureClient.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <opus.h>
#include <wolfssl/wolfcrypt/aes.h>
#include <wolfssl/wolfcrypt/random.h>
#include <wolfssl/wolfcrypt/sha.h>
#include <wolfssl/wolfcrypt/sha256.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "XiaozhiProtocol.h"
#include "XiaozhiTrust.h"

extern "C" {
extern char* global_stack;
extern char* scratch_ptr;
}

namespace xiaozhi {
namespace {
constexpr char OTA_HOST[] = "api.tenclass.net";
constexpr char OTA_PATH[] = "/xiaozhi/ota/";
constexpr const char* BOARD = wire::BOARD_TYPE;
constexpr uint32_t HELLO_TIMEOUT_MS = 10000;
constexpr uint32_t REPLY_TIMEOUT_MS = 30000;
constexpr uint32_t SPEECH_IDLE_MS = 15000;
constexpr uint32_t UDP_TAIL_MS = 750;
constexpr uint32_t UDP_SEND_GRACE_MS = 120;
constexpr size_t OPUS_SCRATCH = 120000;  // Upstream fixed-point pseudostack budget.
std::atomic_flag codecOwner = ATOMIC_FLAG_INIT;

void copyText(char* dest, size_t capacity, const char* source) {
  if (!source) source = "";
  size_t n = std::min(strlen(source), capacity - 1);
  while (n && (static_cast<uint8_t>(source[n]) & 0xC0) == 0x80) --n;
  memcpy(dest, source, n);
  dest[n] = 0;
}
template <size_t N>
bool field(JsonVariantConst item, char (&dest)[N], bool required = true) {
  const char* value = item.as<const char*>();
  if (!value || strlen(value) >= N || (required && !*value)) return !required && item.isNull();
  copyText(dest, N, value);
  return true;
}
bool headerSafe(const char* value) {
  for (const unsigned char* p = reinterpret_cast<const unsigned char*>(value); *p; ++p)
    if (*p < 0x20 || *p > 0x7E) return false;
  return true;
}

// ArduinoJson owns these C-API allocations. The cap is per transient document;
// external JSON cannot grow a device-wide allocator without a bound.
class JsonAllocator : public ArduinoJson::Allocator {
  struct alignas(std::max_align_t) Header {
    size_t size;
  };
  size_t used_ = 0;

 public:
  void* allocate(size_t n) override {
    if (n > 24576 - used_) return nullptr;
    auto* p = static_cast<Header*>(malloc(sizeof(Header) + n));
    if (!p) return nullptr;
    p->size = n;
    used_ += n;
    return p + 1;
  }
  void deallocate(void* p) override {
    if (!p) return;
    auto* h = static_cast<Header*>(p) - 1;
    used_ -= h->size;
    free(h);
  }
  void* reallocate(void* p, size_t n) override {
    if (!p) return allocate(n);
    auto* h = static_cast<Header*>(p) - 1;
    const size_t old = h->size;
    if (n > 24576 - (used_ - old)) return nullptr;
    auto* next = static_cast<Header*>(realloc(h, sizeof(Header) + n));
    if (!next) return nullptr;
    next->size = n;
    used_ = used_ - old + n;
    return next + 1;
  }
};

// PubSubClient treats every byte returned by read() as data after
// available() reports bytes. SecureClient can report encrypted TCP bytes
// before wolfSSL has a complete record. Never give MQTT a synthetic 0xff
// for that temporary lack of plaintext. Drop the stream if it stalls mid-frame.
class VoiceTls final : public freeink::SecureClient {
 public:
  using SecureClient::read;
  using SecureClient::write;

  int read() override {
    const uint32_t start = millis();
    uint8_t byte;
    while (connected() && millis() - start < 1000) {
      const int n = SecureClient::read(&byte, 1);
      if (n == 1) return byte;
      if (n < 0) break;
      delay(1);
    }
    stop();
    return -1;
  }
};

size_t base64(const uint8_t* source, size_t length, char* out, size_t capacity) {
  static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const size_t need = (length + 2) / 3 * 4;
  if (need + 1 > capacity) return 0;
  size_t pos = 0;
  for (size_t i = 0; i < length; i += 3) {
    const uint32_t value = static_cast<uint32_t>(source[i]) << 16 |
                           (i + 1 < length ? static_cast<uint32_t>(source[i + 1]) << 8 : 0) |
                           (i + 2 < length ? source[i + 2] : 0);
    out[pos++] = alphabet[value >> 18];
    out[pos++] = alphabet[(value >> 12) & 63];
    out[pos++] = i + 1 < length ? alphabet[(value >> 6) & 63] : '=';
    out[pos++] = i + 2 < length ? alphabet[value & 63] : '=';
  }
  out[pos] = 0;
  return pos;
}
}  // namespace

struct Client::Impl {
  Snapshot status;
  PcmSink sink = nullptr;
  CancelCheck cancellation = nullptr;
  void* context = nullptr;
  VoiceTls tls;
  PubSubClient mqtt{tls};
  WiFiUDP udp;
  WC_RNG rng{};
  Aes aes{};
  bool rngReady = false, aesReady = false, ownsCodec = false;
  bool websocket = false, channelReady = false, activationChallenge = false;
  bool ttsEnding = false, serverEnded = false, heardSpeech = false;
  uint8_t wsVersion = 3, fragmentedOpcode = 0;
  uint32_t localSequence = 0, remoteSequence = 0, sentSamples = 0;
  uint32_t replyStarted = 0, lastAudio = 0, ttsEndedAt = 0;
  uint16_t mqttPort = 8883, udpPort = 0;
  IPAddress udpAddress;
  char deviceId[18] = {}, clientId[37] = {}, host[96] = {}, path[256] = {};
  char token[512] = {}, mqttId[192] = {}, username[384] = {}, password[512] = {};
  char publishTopic[128] = {}, subscribeTopic[128] = {}, session[97] = {};
  uint8_t nonce[16] = {}, key[16] = {}, packet[wire::MAX_UDP] = {};
  uint8_t frame[wire::MAX_JSON + 1] = {};
  size_t fragmentedLength = 0;
  int16_t decoded[1920] = {};  // Up to 120 ms at the fixed 16 kHz output rate.
  std::unique_ptr<uint8_t[]> encoderMemory, decoderMemory;
  memory::ByteBuffer scratch;
  OpusEncoder* encoder = nullptr;
  OpusDecoder* decoder = nullptr;

  ~Impl() { shutdown(); }
  bool cancelled() const { return cancellation && cancellation(context); }
  void set(State state, Error error = Error::None) {
    if (status.state != state || status.error != error) {
      status.state = state;
      status.error = error;
      ++status.revision;
    }
  }
  bool fail(Error error) {
    if (!cancelled() && status.state != State::Error)
      LOG_ERR("XZ", "Voice failure state=%u error=%u transport=%s frames=%lu", static_cast<unsigned>(status.state),
              static_cast<unsigned>(error), websocket ? "wss" : "mqtt",
              static_cast<unsigned long>(sentSamples / Client::INPUT_SAMPLES));
    set(State::Error, cancelled() ? Error::Cancelled : error);
    return false;
  }
  bool readExact(uint8_t* out, size_t size, uint32_t timeout = 2000) {
    const uint32_t start = millis();
    size_t got = 0;
    while (got < size && !cancelled() && millis() - start < timeout) {
      const int available = tls.available();
      if (available > 0) {
        const int n = tls.read(out + got, std::min(size - got, static_cast<size_t>(available)));
        if (n < 0) return false;
        if (n == 0) {
          // SecureClient reports wolfSSL WANT_READ/WANT_WRITE as zero, even
          // when available() counted an incomplete encrypted TCP record.
          if (!tls.connected()) return false;
          delay(1);
        } else {
          got += n;
        }
      } else {
        if (!tls.connected()) break;
        delay(1);
      }
    }
    return got == size;
  }
  bool line(char* out, size_t capacity) {
    size_t count = 0;
    uint8_t c;
    while (count + 1 < capacity) {
      if (!readExact(&c, 1)) return false;
      if (c == '\n') {
        out[count] = 0;
        return true;
      }
      if (c != '\r') out[count++] = static_cast<char>(c);
    }
    return false;
  }
  bool send(const uint8_t* bytes, size_t count) {
    size_t done = 0;
    const uint32_t start = millis();
    while (done < count && !cancelled() && millis() - start < 3000) {
      const size_t n = tls.write(bytes + done, count - done);
      if (!n) {
        if (!tls.connected()) return false;
        delay(1);  // Retry the same remaining buffer until ready/deadline/cancel.
      } else {
        done += n;
      }
    }
    return done == count;
  }
  bool identity() {
    HalSystem::DeviceId mac;
    if (!HalSystem::getWifiStationMac(mac)) return false;
    snprintf(deviceId, sizeof(deviceId), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4],
             mac[5]);
    uint8_t digest[32];
    char seed[80];
    snprintf(seed, sizeof(seed), "RickyOS-Xiaozhi-identity-v1/%s", deviceId);
    wc_Sha256 sha256{};
    if (wc_InitSha256(&sha256) != 0) return false;
    const bool hashed = wc_Sha256Update(&sha256, reinterpret_cast<const uint8_t*>(seed), strlen(seed)) == 0 &&
                        wc_Sha256Final(&sha256, digest) == 0;
    wc_Sha256Free(&sha256);
    if (!hashed) return false;
    digest[6] = (digest[6] & 15) | 0x50;
    digest[8] = (digest[8] & 63) | 0x80;
    snprintf(clientId, sizeof(clientId), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             digest[0], digest[1], digest[2], digest[3], digest[4], digest[5], digest[6], digest[7], digest[8],
             digest[9], digest[10], digest[11], digest[12], digest[13], digest[14], digest[15]);
    return true;
  }
  void configureTls() {
    tls.setTimeout(1500);
    tls.setCACert(ROOT_CA);
    tls.setAbortCallback([this] { return cancelled(); });
  }
  bool http(bool activate, int& code, size_t& bodyLength) {
    tls.stop();
    configureTls();
    if (!tls.connect(OTA_HOST, 443)) return fail(Error::Tls);
    char payload[768];
    if (activate)
      strcpy(payload, wire::ACTIVATION_V1_PAYLOAD);
    else if (!wire::provisioningBody(payload, sizeof(payload), deviceId, clientId, CROSSPOINT_VERSION))
      return fail(Error::Protocol);
    char request[1400];
    const int n = snprintf(request, sizeof(request),
                           "POST %s%s HTTP/1.1\r\nHost: %s\r\nUser-Agent: %s/%s RickyOS\r\nActivation-Version: 1\r\n"
                           "Device-Id: %s\r\nClient-Id: %s\r\nAccept-Language: zh-CN\r\nAccept-Encoding: identity\r\n"
                           "Content-Type: application/json\r\nContent-Length: %u\r\nConnection: close\r\n\r\n%s",
                           OTA_PATH, activate ? "activate" : "", OTA_HOST, BOARD, CROSSPOINT_VERSION, deviceId,
                           clientId, static_cast<unsigned>(strlen(payload)), payload);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(request) || !send(reinterpret_cast<uint8_t*>(request), n))
      return fail(Error::Network);
    char header[512];
    if (!line(header, sizeof(header)) || sscanf(header, "HTTP/%*s %d", &code) != 1) return fail(Error::Protocol);
    if (activate) {
      // Activation v1 is status-only. A 202 or 200 need not carry a body.
      bodyLength = 0;
      tls.stop();
      return true;
    }
    bool chunked = false;
    long length = -1;
    unsigned headerBytes = 0;
    while (true) {
      if (!line(header, sizeof(header)) || (headerBytes += strlen(header) + 2) > 8192) return fail(Error::Protocol);
      if (!*header) break;
      if (strncasecmp(header, "Content-Length:", 15) == 0) {
        char* end = nullptr;
        length = strtol(header + 15, &end, 10);
        if (!end || *end || length < 0 || length > static_cast<long>(wire::MAX_JSON)) return fail(Error::Protocol);
      }
      if (strncasecmp(header, "Transfer-Encoding:", 18) == 0) {
        if (!strstr(header + 18, "chunked")) return fail(Error::Protocol);
        chunked = true;
      }
    }
    bodyLength = 0;
    if (chunked) {
      while (true) {
        if (!line(header, sizeof(header))) return fail(Error::Network);
        char* end = nullptr;
        const unsigned long amount = strtoul(header, &end, 16);
        if (end == header || (*end && *end != ';') || amount > wire::MAX_JSON - bodyLength)
          return fail(Error::Protocol);
        if (!amount) break;
        if (!readExact(frame + bodyLength, amount) || !line(header, sizeof(header)) || *header)
          return fail(Error::Network);
        bodyLength += amount;
      }
    } else if (length >= 0) {
      if (!readExact(frame, length)) return fail(Error::Network);
      bodyLength = length;
    } else
      return fail(Error::Protocol);
    frame[bodyLength] = 0;
    tls.stop();
    return true;
  }
  bool provision() {
    set(State::Connecting);
    memset(token, 0, sizeof(token));
    memset(password, 0, sizeof(password));
    status.activationCode[0] = 0;
    int code = 0;
    size_t size = 0;
    if (!http(false, code, size)) return false;
    if (code != 200) return fail(Error::Network);
    JsonAllocator allocator;
    JsonDocument doc(&allocator);
    if (deserializeJson(doc, frame, size, DeserializationOption::NestingLimit(8))) return fail(Error::Protocol);
    const auto activation = doc["activation"];
    const char* challenge = activation["challenge"] | "";
    activationChallenge = *challenge != 0;
    if (activationChallenge || activation["code"].is<const char*>()) {
      if (!activation["code"].isNull() && !field(activation["code"], status.activationCode, false))
        return fail(Error::Protocol);
      set(State::ActivationRequired);
      ++status.revision;
      return false;
    }
    auto ws = doc["websocket"];
    websocket = ws["url"].is<const char*>();
    if (websocket) {
      const char* url = ws["url"];
      if (strncmp(url, "wss://", 6) != 0) return fail(Error::Protocol);
      const char* slash = strchr(url + 6, '/');
      if (!slash || static_cast<size_t>(slash - url - 6) >= sizeof(host) || strlen(slash) >= sizeof(path))
        return fail(Error::Protocol);
      memcpy(host, url + 6, slash - url - 6);
      host[slash - url - 6] = 0;
      char* port = strchr(host, ':');
      if (port) {
        if (strcmp(port, ":443") != 0) return fail(Error::Protocol);
        *port = 0;
      }
      if (!wire::officialHost(host) || !headerSafe(slash)) return fail(Error::Protocol);
      strcpy(path, slash);
      if (!field(ws["token"], token, false) || !headerSafe(token)) return fail(Error::Protocol);
      const int version = ws["version"] | 3;
      if (version < 1 || version > 3) return fail(Error::Protocol);
      wsVersion = version;
    } else {
      auto mq = doc["mqtt"];
      if (!field(mq["endpoint"], host) || !field(mq["client_id"], mqttId) || !field(mq["username"], username) ||
          !field(mq["password"], password) || !field(mq["publish_topic"], publishTopic) ||
          !field(mq["subscribe_topic"], subscribeTopic, false))
        return fail(Error::Protocol);
      char* colon = strchr(host, ':');
      if (colon) {
        if (strcmp(colon, ":8883") != 0) return fail(Error::Protocol);
        *colon = 0;
      }
      if (!wire::officialHost(host)) return fail(Error::Protocol);
    }
    set(State::Ready);
    return true;
  }
  bool wsSend(uint8_t opcode, const uint8_t* data, size_t size) {
    if (size > wire::MAX_JSON) return false;
    uint8_t header[8], mask[4];
    if (wc_RNG_GenerateBlock(&rng, mask, sizeof(mask)) != 0) return false;
    size_t length = 0;
    header[length++] = 0x80 | opcode;
    if (size < 126)
      header[length++] = 0x80 | size;
    else {
      header[length++] = 0xFE;
      wire::put16(header + length, size);
      length += 2;
    }
    memcpy(header + length, mask, 4);
    length += 4;
    if (!send(header, length)) return false;
    uint8_t chunk[256];
    for (size_t i = 0; i < size;) {
      const size_t count = std::min(sizeof(chunk), size - i);
      for (size_t j = 0; j < count; ++j) chunk[j] = data[i + j] ^ mask[(i + j) % 4];
      if (!send(chunk, count)) return false;
      i += count;
    }
    return true;
  }
  bool sendText(const char* text) {
    return websocket ? wsSend(1, reinterpret_cast<const uint8_t*>(text), strlen(text))
                     : mqtt.publish(publishTopic, text);
  }
  bool connectWebsocket() {
    configureTls();
    if (!tls.connect(host, 443)) return fail(Error::Tls);
    uint8_t random[16];
    char requestKey[25], expected[29];
    if (wc_RNG_GenerateBlock(&rng, random, sizeof(random)) != 0 || !base64(random, 16, requestKey, sizeof(requestKey)))
      return fail(Error::Memory);
    char seed[80];
    snprintf(seed, sizeof(seed), "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", requestKey);
    uint8_t digest[20];
    wc_Sha sha{};
    if (wc_InitSha(&sha) != 0) return fail(Error::Protocol);
    const bool hashed =
        wc_ShaUpdate(&sha, reinterpret_cast<const uint8_t*>(seed), strlen(seed)) == 0 && wc_ShaFinal(&sha, digest) == 0;
    wc_ShaFree(&sha);
    if (!hashed || !base64(digest, 20, expected, sizeof(expected))) return fail(Error::Protocol);
    char request[1400];
    const int n = snprintf(request, sizeof(request),
                           "GET %s HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                           "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\nProtocol-Version: %u\r\n"
                           "Device-Id: %s\r\nClient-Id: %s\r\n%s%s%s\r\n",
                           path, host, requestKey, wsVersion, deviceId, clientId, *token ? "Authorization: " : "",
                           *token && !strchr(token, ' ') ? "Bearer " : "", token);
    // Authorization's terminating CRLF is separate from the HTTP blank line.
    if (n <= 0 || static_cast<size_t>(n) + 2 >= sizeof(request)) return fail(Error::Protocol);
    if (*token) {
      request[n - 2] = 0;
      strcat(request, "\r\n\r\n");
    }
    if (!send(reinterpret_cast<uint8_t*>(request), strlen(request))) return fail(Error::Network);
    char header[512];
    int code = 0;
    bool accepted = false, upgraded = false;
    if (!line(header, sizeof(header)) || sscanf(header, "HTTP/%*s %d", &code) != 1 || code != 101)
      return fail(Error::Protocol);
    unsigned bytes = 0;
    while (true) {
      if (!line(header, sizeof(header)) || (bytes += strlen(header) + 2) > 8192) return fail(Error::Protocol);
      if (!*header) break;
      if (strncasecmp(header, "Sec-WebSocket-Accept:", 21) == 0) {
        const char* value = header + 21;
        while (*value == ' ') ++value;
        accepted = strcmp(value, expected) == 0;
      }
      if (strncasecmp(header, "Upgrade:", 8) == 0) {
        const char* value = header + 8;
        while (*value == ' ') ++value;
        upgraded = strcasecmp(value, "websocket") == 0;
      }
    }
    return accepted && upgraded;
  }
  bool connect() {
    set(State::Connecting);
    channelReady = false;
    fragmentedOpcode = 0;
    fragmentedLength = 0;
    serverEnded = ttsEnding = heardSpeech = false;
    session[0] = 0;
    remoteSequence = localSequence = sentSamples = 0;
    if (websocket) {
      if (!connectWebsocket()) return status.state == State::Error ? false : fail(Error::Protocol);
    } else if (!mqtt.connected()) {
      configureTls();
      if (!mqtt.setBufferSize(wire::MAX_JSON + 256)) return fail(Error::Memory);
      mqtt.setServer(host, mqttPort);
      mqtt.setKeepAlive(60);
      mqtt.setSocketTimeout(1);
      mqtt.setCallback([this](char*, uint8_t* data, unsigned length) {
        if (length <= wire::MAX_JSON)
          parseMessage(data, length);
        else
          fail(Error::Protocol);
      });
      if (!mqtt.connect(mqttId, username, password)) return fail(Error::Tls);
      // Some official brokers push to an automatic per-client subscription;
      // subscribe only when a concrete topic is supplied, never the literal null.
      if (*subscribeTopic && strcmp(subscribeTopic, "null") != 0 && !mqtt.subscribe(subscribeTopic))
        return fail(Error::Network);
    }
    char hello[256];
    snprintf(hello, sizeof(hello),
             "{\"type\":\"hello\",\"version\":%u,\"transport\":\"%s\",\"features\":{\"mcp\":false},"
             "\"audio_params\":{\"format\":\"opus\",\"sample_rate\":16000,\"channels\":1,\"frame_duration\":60}}",
             websocket ? wsVersion : 3, websocket ? "websocket" : "udp");
    if (!sendText(hello)) return fail(Error::Network);
    const uint32_t helloStarted = millis();
    while (!channelReady && status.state != State::Error && !cancelled() &&
           millis() - helloStarted < HELLO_TIMEOUT_MS) {
      if (!pump()) return false;
      delay(1);
    }
    if (!channelReady) return fail(Error::Timeout);
    set(State::Ready);
    return true;
  }
  bool initCodec() {
    if (ownsCodec) return true;
    if (codecOwner.test_and_set()) return fail(Error::Memory);
    ownsCodec = true;
    // Dedicated bounded scratch in PSRAM avoids codec VLAs on the 16 KiB
    // worker stack. Encoder/decoder state uses the fallible ordinary allocator.
    scratch = memory::makePsramByteBufferNoThrow(OPUS_SCRATCH + 64);
    encoderMemory = makeUniqueNoThrow<uint8_t[]>(opus_encoder_get_size(1));
    decoderMemory = makeUniqueNoThrow<uint8_t[]>(opus_decoder_get_size(1));
    if (!scratch || !encoderMemory || !decoderMemory) {
      LOG_ERR("XZ", "Opus allocation failed");
      return fail(Error::Memory);
    }
    memset(scratch.get() + OPUS_SCRATCH, 0xA5, 64);
    global_stack = scratch_ptr = reinterpret_cast<char*>(scratch.get());
    encoder = reinterpret_cast<OpusEncoder*>(encoderMemory.get());
    decoder = reinterpret_cast<OpusDecoder*>(decoderMemory.get());
    if (opus_encoder_init(encoder, 16000, 1, OPUS_APPLICATION_VOIP) != OPUS_OK ||
        opus_decoder_init(decoder, 16000, 1) != OPUS_OK ||
        opus_encoder_ctl(encoder, OPUS_SET_COMPLEXITY(0)) != OPUS_OK ||
        opus_encoder_ctl(encoder, OPUS_SET_BITRATE(24000)) != OPUS_OK ||
        opus_encoder_ctl(encoder, OPUS_SET_MAX_BANDWIDTH(OPUS_BANDWIDTH_WIDEBAND)) != OPUS_OK)
      return fail(Error::Codec);
    return true;
  }
  bool scratchIntact() {
    for (size_t i = 0; i < 64; ++i)
      if (scratch.get()[OPUS_SCRATCH + i] != 0xA5) return fail(Error::Codec);
    return true;
  }
  bool receiveAudio(const uint8_t* bytes, size_t length) {
    if (status.state != State::Waiting && status.state != State::Speaking) return true;
    if (!decoder || length == 0 || length > wire::MAX_OPUS) return fail(Error::Protocol);
    const int samples = opus_decode(decoder, bytes, length, decoded, std::size(decoded), 0);
    if (!scratchIntact()) return false;
    if (samples < 0 && !websocket) return true;  // A bad UDP datagram must not end the reply.
    if (samples < 0) return fail(Error::Codec);
    if (samples && (!sink || !sink(decoded, samples, context))) return fail(Error::Network);
    heardSpeech = heardSpeech || samples > 0;
    lastAudio = millis();
    set(State::Speaking);  // UDP audio can arrive before its control message.
    return true;
  }
  bool parseMessage(const uint8_t* bytes, size_t size) {
    if (!size || size > wire::MAX_JSON) return fail(Error::Protocol);
    JsonAllocator allocator;
    JsonDocument doc(&allocator);
    if (deserializeJson(doc, bytes, size, DeserializationOption::NestingLimit(8))) return fail(Error::Protocol);
    const char* type = doc["type"] | "";
    if (strcmp(type, "hello") == 0) {
      if (status.state != State::Connecting || channelReady) return true;
      if (!field(doc["session_id"], session) || !wire::validSession(session)) return fail(Error::Protocol);
      const char* transport = doc["transport"] | "";
      const int rate = doc["audio_params"]["sample_rate"] | 24000;
      const int duration = doc["audio_params"]["frame_duration"] | 60;
      if ((rate != 8000 && rate != 12000 && rate != 16000 && rate != 24000 && rate != 48000) || duration <= 0 ||
          duration > 120)
        return fail(Error::Protocol);
      if (websocket) {
        if (strcmp(transport, "websocket") != 0) return fail(Error::Protocol);
      } else {
        const char* server = doc["udp"]["server"] | "";
        const int port = doc["udp"]["port"] | 0;
        if (port <= 0 || port > UINT16_MAX) return fail(Error::Protocol);
        udpPort = port;
        const char* keyHex = doc["udp"]["key"] | "";
        const char* nonceHex = doc["udp"]["nonce"] | "";
        // The endpoint is authenticated by the MQTT TLS channel. Official UDP
        // hosts can be numeric IPs, so do not impose a DNS suffix on this field.
        if (strcmp(transport, "udp") != 0 || !udpPort || !*server || strlen(server) >= 96 || !headerSafe(server) ||
            !wire::decodeHex(keyHex, key, 16) || !wire::decodeHex(nonceHex, nonce, 16) ||
            WiFi.hostByName(server, udpAddress) != 1 || !udp.begin(0))
          return fail(Error::Protocol);
        if (wc_AesSetKey(&aes, key, 16, nullptr, AES_ENCRYPTION) != 0) return fail(Error::Codec);
      }
      channelReady = true;
    } else if (channelReady) {
      const char* incomingSession = doc["session_id"] | "";
      if (*incomingSession && strcmp(incomingSession, session) != 0) return true;
      if (strcmp(type, "goodbye") == 0) {
        if (websocket || *incomingSession) {
          if (status.state == State::Listening) return fail(Error::Network);
          // Finish after pump() returns; do not mutate the MQTT connection
          // from its callback. UDP audio may still be in flight.
          serverEnded = true;
          ttsEndedAt = millis();
        }
      } else if (status.state == State::Waiting || status.state == State::Speaking) {
        if (strcmp(type, "tts") == 0) {
          const char* state = doc["state"] | "";
          if (strcmp(state, "start") == 0) {
            ttsEnding = false;
          } else if (strcmp(state, "stop") == 0) {
            ttsEnding = true;
            ttsEndedAt = millis();
          }
        }
        if ((strcmp(type, "tts") == 0 || strcmp(type, "stt") == 0) && doc["text"].is<const char*>()) {
          copyText(status.text, sizeof(status.text), doc["text"]);
          ++status.revision;
        }
      }
    }
    // No MCP, remote shell, OTA update, volume control or reboot commands are advertised or executed.
    return true;
  }
  bool pumpWebsocket() {
    if (!tls.connected()) return fail(Error::Network);
    if (!tls.available()) return true;
    uint8_t head[2];
    if (!readExact(head, 2)) return fail(Error::Network);
    const bool fin = (head[0] & 0x80) != 0;
    const uint8_t opcode = head[0] & 15;
    if ((head[0] & 0x70) || (head[1] & 0x80)) return fail(Error::Protocol);
    size_t size = head[1] & 127;
    if (size == 127) return fail(Error::Protocol);
    if (size == 126) {
      uint8_t length[2];
      if (!readExact(length, 2)) return fail(Error::Network);
      size = wire::be16(length);
    }
    if (opcode >= 8) {
      uint8_t control[125];
      if (!fin || size > sizeof(control) || !readExact(control, size)) return fail(Error::Protocol);
      if (opcode == 9) return wsSend(10, control, size);
      if (opcode == 10) return true;
      return fail(Error::Network);
    }
    if (opcode != 0) {
      if (fragmentedOpcode || (opcode != 1 && opcode != 2)) return fail(Error::Protocol);
      fragmentedOpcode = opcode;
    } else if (!fragmentedOpcode)
      return fail(Error::Protocol);
    if (size > wire::MAX_JSON - fragmentedLength || !readExact(frame + fragmentedLength, size))
      return fail(Error::Protocol);
    fragmentedLength += size;
    if (!fin) return true;
    const uint8_t type = fragmentedOpcode;
    fragmentedOpcode = 0;
    size_t payload = fragmentedLength;
    fragmentedLength = 0;
    if (type == 1) return parseMessage(frame, payload);
    const uint8_t* data = frame;
    if (wsVersion == 2) {
      if (payload < 16 || wire::be16(data) != 2 || wire::be16(data + 2) != 0 || wire::be32(data + 12) != payload - 16)
        return fail(Error::Protocol);
      data += 16;
      payload -= 16;
    } else if (wsVersion == 3) {
      if (payload < 4 || data[0] != 0 || wire::be16(data + 2) != payload - 4) return fail(Error::Protocol);
      data += 4;
      payload -= 4;
    }
    return receiveAudio(data, payload);
  }
  bool pump() {
    if (cancelled()) return fail(Error::Cancelled);
    if (websocket) return pumpWebsocket();
    if (!mqtt.loop() || !mqtt.connected()) return fail(Error::Network);
    if (status.state == State::Error) return false;
    if (!channelReady) return true;
    const int length = udp.parsePacket();
    if (length <= 0) return true;
    if (length > static_cast<int>(sizeof(packet)) || udp.remoteIP() != udpAddress || udp.remotePort() != udpPort) {
      while (udp.available()) udp.read();
      return true;
    }
    const int n = udp.read(packet, sizeof(packet));
    if (n != length || !wire::validUdp(packet, n, remoteSequence)) return true;
    uint8_t iv[16];
    memcpy(iv, packet, 16);
    if (wc_AesSetIV(&aes, iv) != 0 || wc_AesCtrEncrypt(&aes, packet + 16, packet + 16, n - 16) != 0)
      return fail(Error::Codec);
    remoteSequence = wire::be32(packet + 12);
    return receiveAudio(packet + 16, n - 16);
  }
  void finishTurn() {
    if (channelReady && !websocket && !serverEnded && !cancelled()) {
      char text[160];
      snprintf(text, sizeof(text), "{\"session_id\":\"%s\",\"type\":\"goodbye\"}", session);
      if (!sendText(text)) tls.stop();
    }
    udp.stop();
    if (websocket) tls.stop();
    channelReady = false;
    session[0] = 0;
    ttsEnding = serverEnded = false;
    set(State::Ready);
  }
  bool startListening(CancelCheck stillHeld) {
    if (status.state != State::Ready || cancelled()) return false;
    if (!connect()) return false;
    if (stillHeld && !stillHeld(context)) {
      finishTurn();
      return false;
    }
    if (!initCodec() || opus_encoder_ctl(encoder, OPUS_RESET_STATE) != OPUS_OK ||
        opus_decoder_ctl(decoder, OPUS_RESET_STATE) != OPUS_OK)
      return status.state == State::Error ? false : fail(Error::Codec);
    if (stillHeld && !stillHeld(context)) {
      finishTurn();
      return false;
    }
    char text[192];
    snprintf(text, sizeof(text), "{\"session_id\":\"%s\",\"type\":\"listen\",\"state\":\"start\",\"mode\":\"manual\"}",
             session);
    if (!sendText(text)) return fail(Error::Network);
    status.text[0] = 0;
    set(State::Listening);
    return true;
  }
  bool stopListening() {
    if (status.state != State::Listening) return false;
    if (sentSamples == 0) {
      finishTurn();
      return true;
    }
    // UDP audio and MQTT control use different sockets. Give the last audio
    // datagram a short head start before asking the service to transcribe.
    if (!websocket) delay(UDP_SEND_GRACE_MS);
    if (cancelled()) return fail(Error::Cancelled);
    char text[192];
    snprintf(text, sizeof(text), "{\"session_id\":\"%s\",\"type\":\"listen\",\"state\":\"stop\"}", session);
    if (!sendText(text)) return fail(Error::Network);
    replyStarted = lastAudio = millis();
    set(State::Waiting);
    return true;
  }
  bool poll() {
    if (status.state == State::ActivationRequired) return !cancelled();
    if (status.state == State::Error) return false;
    if (!channelReady) {
      if (!websocket && mqtt.connected()) mqtt.loop();
      return true;
    }
    if (!pump()) return false;
    const uint32_t now = millis();
    if ((ttsEnding || serverEnded) &&
        (websocket || (now - ttsEndedAt >= UDP_TAIL_MS && now - lastAudio >= UDP_TAIL_MS))) {
      const bool emptyReply = !heardSpeech && (status.state == State::Waiting || status.state == State::Speaking);
      finishTurn();
      if (emptyReply) return fail(Error::ReplyTimeout);
    } else if ((status.state == State::Waiting && now - replyStarted >= REPLY_TIMEOUT_MS) ||
               (status.state == State::Speaking && now - lastAudio >= SPEECH_IDLE_MS)) {
      finishTurn();
      return fail(Error::ReplyTimeout);
    }
    return true;
  }
  bool sendPcm(const int16_t* data, size_t samples) {
    if (status.state != State::Listening || !data || samples != INPUT_SAMPLES || cancelled()) return false;
    uint8_t compressed[wire::MAX_OPUS];
    const int n = opus_encode(encoder, data, samples, compressed, sizeof(compressed));
    if (n <= 0 || !scratchIntact()) return fail(Error::Codec);
    if (websocket) {
      uint8_t out[16 + wire::MAX_OPUS];
      size_t head = 0;
      if (wsVersion == 2) {
        memset(out, 0, 16);
        wire::put16(out, 2);
        wire::put32(out + 8, sentSamples / 16);
        wire::put32(out + 12, n);
        head = 16;
      } else if (wsVersion == 3) {
        out[0] = out[1] = 0;
        wire::put16(out + 2, n);
        head = 4;
      }
      memcpy(out + head, compressed, n);
      if (!wsSend(2, out, n + head)) return fail(Error::Network);
    } else {
      memcpy(packet, nonce, 16);
      wire::put16(packet + 2, n);
      wire::put32(packet + 8, sentSamples / 16);
      wire::put32(packet + 12, ++localSequence);
      if (wc_AesSetIV(&aes, packet) != 0 || wc_AesCtrEncrypt(&aes, packet + 16, compressed, n) != 0 ||
          !udp.beginPacket(udpAddress, udpPort) || udp.write(packet, n + 16) != static_cast<size_t>(n + 16) ||
          !udp.endPacket())
        return fail(Error::Network);
    }
    sentSamples += samples;
    return true;
  }
  void shutdown() {
    udp.stop();
    if (!websocket) mqtt.disconnect();
    tls.stop();
    channelReady = false;
    if (aesReady) {
      wc_AesFree(&aes);
      aesReady = false;
    }
    if (rngReady) {
      wc_FreeRng(&rng);
      rngReady = false;
    }
    if (ownsCodec) {
      global_stack = scratch_ptr = nullptr;
      scratch.reset();
      encoderMemory.reset();
      decoderMemory.reset();
      encoder = nullptr;
      decoder = nullptr;
      codecOwner.clear();
      ownsCodec = false;
    }
    memset(token, 0, sizeof(token));
    memset(password, 0, sizeof(password));
    memset(key, 0, sizeof(key));
    memset(nonce, 0, sizeof(nonce));
  }
};

Client::Client() = default;
Client::~Client() = default;
bool Client::begin(PcmSink sink, CancelCheck cancelled, void* context) {
  close();
  impl_ = makeUniqueNoThrow<Impl>();
  if (!impl_) {
    LOG_ERR("XZ", "Client allocation failed");
    fallbackError_ = Error::Memory;
    return false;
  }
  auto& p = *impl_;
  p.sink = sink;
  p.cancellation = cancelled;
  p.context = context;
  if (time(nullptr) < 1704067200) return p.fail(Error::Clock);
  if (WiFi.status() != WL_CONNECTED) return p.fail(Error::Network);
  if (!p.identity() || wc_InitRng(&p.rng) != 0) return p.fail(Error::Memory);
  p.rngReady = true;
  if (wc_AesInit(&p.aes, nullptr, INVALID_DEVID) != 0) return p.fail(Error::Memory);
  p.aesReady = true;
  return p.provision();
}
bool Client::retryActivation() {
  if (!impl_ || impl_->status.state != State::ActivationRequired) return false;
  if (impl_->activationChallenge) {
    int code = 0;
    size_t size = 0;
    if (!impl_->http(true, code, size)) return false;
    if (wire::activationResult(code) == wire::ActivationResult::Pending) return false;
    if (wire::activationResult(code) != wire::ActivationResult::Activated) return impl_->fail(Error::Network);
  }
  return impl_->provision();
}
bool Client::startListening(CancelCheck stillHeld) { return impl_ && impl_->startListening(stillHeld); }
bool Client::stopListening() { return impl_ && impl_->stopListening(); }
bool Client::sendPcm(const int16_t* data, size_t count) { return impl_ && impl_->sendPcm(data, count); }
bool Client::poll() { return impl_ && impl_->poll(); }
void Client::close() {
  impl_.reset();
  fallbackError_ = Error::None;
}
Snapshot Client::snapshot() const {
  if (impl_) return impl_->status;
  Snapshot status;
  status.error = fallbackError_;
  if (fallbackError_ != Error::None) status.state = State::Error;
  return status;
}
}  // namespace xiaozhi
#else
namespace xiaozhi {
struct Client::Impl {};
Client::Client() : fallbackError_(Error::Network) {}
Client::~Client() = default;
bool Client::begin(PcmSink, CancelCheck, void*) { return false; }
bool Client::retryActivation() { return false; }
bool Client::startListening(CancelCheck) { return false; }
bool Client::stopListening() { return false; }
bool Client::sendPcm(const int16_t*, size_t) { return false; }
bool Client::poll() { return false; }
void Client::close() { impl_.reset(); }
Snapshot Client::snapshot() const {
  Snapshot s;
  s.state = State::Error;
  s.error = fallbackError_;
  return s;
}
}  // namespace xiaozhi
#endif
