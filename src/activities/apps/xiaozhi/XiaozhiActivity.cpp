#include "XiaozhiActivity.h"

#if CROSSPOINT_CAP_MEDIA_AUDIO
#include <HalAudioSession.h>
#include <HalClock.h>
#include <HalPowerManager.h>
#include <I18n.h>
#include <WiFi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "NetworkStartup.h"
#include "WifiCredentialStore.h"
#include "activities/network/WifiSelectionActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"

namespace {
constexpr uint32_t kUiIntervalMs = 800;
constexpr uint32_t kTalkHoldMs = 350;
constexpr uint32_t kWorkerStackBytes = 32768;
struct VoiceIo {
  HalAudioSession* audio;
  std::atomic<bool>* cancelled;
  const std::atomic<bool>* talkHeld;
  bool* inputEnabled;
};

bool cancelled(void* context) { return static_cast<VoiceIo*>(context)->cancelled->load(); }

bool stillHeld(void* context) { return static_cast<VoiceIo*>(context)->talkHeld->load(); }

bool playSpeech(const int16_t* pcm, size_t samples, void* context) {
  auto& io = *static_cast<VoiceIo*>(context);
  if (*io.inputEnabled) {
    if (!io.audio->setInputEnabled(false)) return false;
    *io.inputEnabled = false;
  }
  size_t sent = 0;
  while (sent < samples && !io.cancelled->load()) {
    const size_t written = io.audio->write(pcm + sent, samples - sent, 100);
    if (written == 0) return false;
    sent += written;
  }
  return sent == samples;
}
}  // namespace

void XiaozhiActivity::onEnter() {
  Activity::onEnter();
  done_ = xSemaphoreCreateBinaryStatic(&doneStorage_);
  waitForConfirmRelease_ = mappedInput.isPressed(MappedInputManager::Button::Confirm);
  bool reconnect = WiFi.status() == WL_CONNECTED;
  if (!reconnect) {
    RenderLock lock(*this);
    WIFI_STORE.loadFromFile();
    const auto lastSsid = WIFI_STORE.getLastConnectedSsid();
    reconnect = !lastSsid.empty() && WIFI_STORE.hasSavedCredential(lastSsid);
  }
  if (reconnect) connectWifi();
  requestUpdate();
}

void XiaozhiActivity::publish(const xiaozhi::Snapshot& state, Failure failure) {
  taskENTER_CRITICAL(&snapshotLock_);
  // Only a bounded snapshot copy is protected; never hold a spinlock over I/O.
  if (published_.remote.revision != state.revision || published_.remote.state != state.state ||
      published_.remote.error != state.error || published_.failure != failure ||
      std::memcmp(published_.remote.text, state.text, sizeof(state.text)) != 0) {
    published_.remote = state;
    published_.failure = failure;
    ++published_.serial;
  }
  taskEXIT_CRITICAL(&snapshotLock_);
}

XiaozhiActivity::Published XiaozhiActivity::snapshot() {
  taskENTER_CRITICAL(&snapshotLock_);
  const Published value = published_;
  taskEXIT_CRITICAL(&snapshotLock_);
  return value;
}

void XiaozhiActivity::connectWifi() {
  if (waitingWifi_ || running_) return;
  if (WiFi.status() == WL_CONNECTED) {
    NetworkStartup::prepare(renderer);
    startWorker();
    return;
  }
  ownsWifi_ = true;
  halClock.setAutoSyncEnabled(false);
  waitingWifi_ = true;
  if (!startActivityForResultWith<WifiSelectionActivity>(
          [this](const ActivityResult& result) {
            waitingWifi_ = false;
            waitForConfirmRelease_ = mappedInput.isPressed(MappedInputManager::Button::Confirm);
            if (result.isCancelled || WiFi.status() != WL_CONNECTED) {
              xiaozhi::Snapshot failed;
              failed.state = xiaozhi::State::Error;
              failed.error = xiaozhi::Error::Network;
              publish(failed, Failure::Wifi);
              return;
            }
            NetworkStartup::prepare(renderer);
            startWorker();
          },
          WifiSelectionActivity::AutoConnect::LastSaved)) {
    waitingWifi_ = false;
    xiaozhi::Snapshot failed;
    failed.state = xiaozhi::State::Error;
    failed.error = xiaozhi::Error::Memory;
    publish(failed, Failure::Memory);
  }
}

void XiaozhiActivity::startWorker() {
  if (running_) return;
  if (task_) stopWorker();
  if (!done_) return;
  xSemaphoreTake(done_, 0);
  cancelled_.store(false);
  command_.store(Command::None);
  talkHeld_.store(false);
  halClock.setAutoSyncEnabled(false);
  xiaozhi::Snapshot connecting;
  connecting.state = xiaozhi::State::Connecting;
  publish(connecting);
  running_.store(true);
  // The Xtensa encoding chain exceeds 17 KiB: SILK's fixed local structures
  // remain on the real stack even with its ALLOC arrays in PSRAM. Reserve
  // 32 KiB of internal stack only for this foreground worker, including TLS,
  // bounded snapshots and the microphone frame. Allocation failure is handled.
  if (xTaskCreate(&workerEntry, "Xiaozhi", kWorkerStackBytes, this, 1, &task_) != pdPASS) {
    task_ = nullptr;
    running_.store(false);
    connecting.state = xiaozhi::State::Error;
    connecting.error = xiaozhi::Error::Memory;
    publish(connecting, Failure::Memory);
    LOG_ERR("VOICE", "Cannot allocate voice worker stack");
  }
}

void XiaozhiActivity::workerEntry(void* context) {
  auto* self = static_cast<XiaozhiActivity*>(context);
  self->worker();  // All client/audio locals are destroyed before completion.
  self->running_.store(false);
  xSemaphoreGive(self->done_);
  vTaskDelete(nullptr);  // No access to self after publishing completion.
}

void XiaozhiActivity::worker() {
  HalPowerManager::Lock powerLock;
  xiaozhi::Snapshot state;
  if (!halClock.hasValidTime() && !halClock.syncNow(5000)) {
    state.state = xiaozhi::State::Error;
    state.error = xiaozhi::Error::Clock;
    publish(state, Failure::Clock);
    return;
  }
  if (cancelled_) return;
  HalAudioSession audio;
  if (!audio.beginDuplex(volume_.load())) {
    state.state = xiaozhi::State::Error;
    publish(state, Failure::Audio);
    return;
  }
  bool inputEnabled = false;
  VoiceIo io{&audio, &cancelled_, &talkHeld_, &inputEnabled};
  xiaozhi::Client client;
  client.begin(&playSpeech, &cancelled, &io);
  publish(client.snapshot());
  int16_t input[xiaozhi::Client::INPUT_SAMPLES];
  size_t used = 0;
  bool wasHeld = false;
  uint32_t encodedFrames = 0;
  uint8_t lastVolume = volume_.load();
  while (!cancelled_) {
    const Command command = command_.exchange(Command::None);
    state = client.snapshot();
    const bool held = talkHeld_.load();
    if (command == Command::Retry) {
      auto connecting = state;
      connecting.state = xiaozhi::State::Connecting;
      connecting.error = xiaozhi::Error::None;
      publish(connecting);
      if (state.state == xiaozhi::State::ActivationRequired) {
        client.retryActivation();
      } else {
        client.close();
        client.begin(&playSpeech, &cancelled, &io);
      }
    } else if (held && !wasHeld && state.state == xiaozhi::State::Ready) {
      auto connecting = state;
      connecting.state = xiaozhi::State::Connecting;
      publish(connecting);
      client.startListening(&stillHeld);
    }
    wasHeld = held;
    state = client.snapshot();
    if (state.state == xiaozhi::State::Ready || state.state == xiaozhi::State::Waiting ||
        state.state == xiaozhi::State::Speaking || (state.state == xiaozhi::State::Listening && talkHeld_.load())) {
      client.poll();
      state = client.snapshot();
    }
    const bool wantsInput = state.state == xiaozhi::State::Listening && talkHeld_.load();
    if (wantsInput != inputEnabled) {
      if (!audio.setInputEnabled(wantsInput)) {
        state.state = xiaozhi::State::Error;
        publish(state, Failure::Audio);
        break;
      }
      inputEnabled = wantsInput;
      // Discard codec startup residue once; ADC/DMA were off before this turn.
      if (inputEnabled) {
        used = 0;
        audio.read(input, xiaozhi::Client::INPUT_SAMPLES, 80);
      }
    }
    if (!wantsInput && state.state == xiaozhi::State::Listening) {
      // Preserve the end of the utterance. Opus still needs a full 60 ms frame.
      if (used) {
        std::fill(input + used, input + xiaozhi::Client::INPUT_SAMPLES, int16_t{0});
        client.sendPcm(input, xiaozhi::Client::INPUT_SAMPLES);
      }
      client.stopListening();
    }
    if (wantsInput) {
      used += audio.read(input + used, xiaozhi::Client::INPUT_SAMPLES - used, 20);
      if (used == xiaozhi::Client::INPUT_SAMPLES) {
        if (client.sendPcm(input, used) && encodedFrames++ % 50 == 0) {
          // ESP-IDF reports this low-water mark in bytes. Sample after codec
          // calls unwind; the mark retains their deepest stack usage.
          LOG_INF("VOICE", "Encoded frame; worker stack low-water=%u bytes",
                  static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
        }
        used = 0;
      }
    } else {
      used = 0;
    }
    const uint8_t volume = volume_.load();
    if (volume != lastVolume) {
      audio.setVolume(volume);
      lastVolume = volume;
    }
    publish(client.snapshot());
    vTaskDelay(pdMS_TO_TICKS(5));
  }
  client.close();
  audio.end();
  LOG_INF("VOICE", "Worker exit; stack low-water=%u bytes",
          static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
}

void XiaozhiActivity::stopWorker() {
  cancelled_.store(true);
  talkHeld_.store(false);
  if (task_) {
    // Worker does not acquire RenderLock; its bounded I/O observes cancellation.
    // Join before destroying the client, PCM context, semaphore or Activity.
    xSemaphoreTake(done_, portMAX_DELAY);
    task_ = nullptr;
  }
  xiaozhi::Snapshot idle;
  publish(idle);
  halClock.setAutoSyncEnabled(true);
}

void XiaozhiActivity::prepareForSleep() {
  stopWorker();
  if (ownsWifi_) {
    WiFi.disconnect(false);
    WiFi.mode(WIFI_OFF);  // Disable only; no new driver/font allocations.
    ownsWifi_ = false;
  }
}

void XiaozhiActivity::onExit() {
  prepareForSleep();
  if (done_) {
    vSemaphoreDelete(done_);
    done_ = nullptr;
  }
  Activity::onExit();
}

bool XiaozhiActivity::preventAutoSleep() {
  const auto state = displayed_.remote.state;
  return talkHeld_.load() || state == xiaozhi::State::Connecting || state == xiaozhi::State::Listening ||
         state == xiaozhi::State::Waiting || state == xiaozhi::State::Speaking;
}

void XiaozhiActivity::loop() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    activityManager.goToApps();
    return;
  }
  using Button = MappedInputManager::Button;
  const bool confirmHeld = mappedInput.isPressed(Button::Confirm);
  const auto state = snapshot().remote.state;
  if (waitForConfirmRelease_) {
    if (!confirmHeld) waitForConfirmRelease_ = false;
  } else if (talkHeld_.load()) {
    // wasLongPressed consumes the normal release edge. Use the actual held
    // state to stop, even while the network worker is opening the channel.
    if (!confirmHeld) talkHeld_.store(false);
  } else if (running_ && state == xiaozhi::State::Ready && mappedInput.wasLongPressed(Button::Confirm, kTalkHoldMs)) {
    talkHeld_.store(true);
  } else if (mappedInput.wasReleased(Button::Confirm)) {
    if (!running_) {
      connectWifi();
    } else if (state == xiaozhi::State::ActivationRequired || state == xiaozhi::State::Error) {
      if (WiFi.status() != WL_CONNECTED) {
        stopWorker();
        connectWifi();
      } else {
        command_.store(Command::Retry);
      }
    }
  }
  if (mappedInput.wasPressed(Button::Up) || mappedInput.wasPressed(Button::Down)) {
    const int change = mappedInput.wasPressed(Button::Up) ? 5 : -5;
    volume_.store(static_cast<uint8_t>(std::clamp(static_cast<int>(volume_.load()) + change, 0, 100)));
    requestUpdate();
  }
  const Published next = snapshot();
  const uint32_t now = millis();
  if (next.serial != displayed_.serial &&
      (next.remote.state != displayed_.remote.state || now - lastRenderMs_ >= kUiIntervalMs)) {
    {
      RenderLock lock(*this);
      displayed_ = next;
      lastRenderMs_ = now;
    }
    requestUpdate();
  }
}

const char* XiaozhiActivity::statusText() const {
  if (displayed_.remote.state == xiaozhi::State::Error) {
    if (displayed_.failure == Failure::Audio) return tr(STR_XIAOZHI_AUDIO_ERROR);
    switch (displayed_.remote.error) {
      case xiaozhi::Error::Memory:
        return tr(STR_MEMORY_ERROR);
      case xiaozhi::Error::Clock:
        return tr(STR_XIAOZHI_CLOCK_ERROR);
      case xiaozhi::Error::Tls:
        return tr(STR_XIAOZHI_TLS_ERROR);
      case xiaozhi::Error::Protocol:
        return tr(STR_XIAOZHI_PROTOCOL_ERROR);
      case xiaozhi::Error::Codec:
        return tr(STR_XIAOZHI_CODEC_ERROR);
      case xiaozhi::Error::ReplyTimeout:
        return tr(STR_XIAOZHI_REPLY_TIMEOUT);
      case xiaozhi::Error::Timeout:
        return tr(STR_XIAOZHI_TIMEOUT);
      default:
        return tr(STR_XIAOZHI_NETWORK_ERROR);
    }
  }
  switch (displayed_.remote.state) {
    case xiaozhi::State::Connecting:
      return tr(STR_XIAOZHI_CONNECTING);
    case xiaozhi::State::ActivationRequired:
      return tr(STR_XIAOZHI_ACTIVATE);
    case xiaozhi::State::Ready:
      return tr(STR_XIAOZHI_READY);
    case xiaozhi::State::Listening:
      return tr(STR_XIAOZHI_LISTENING);
    case xiaozhi::State::Waiting:
      return tr(STR_XIAOZHI_WAITING);
    case xiaozhi::State::Speaking:
      return tr(STR_XIAOZHI_SPEAKING);
    default:
      return tr(STR_XIAOZHI_CONNECT);
  }
}

void XiaozhiActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int width = renderer.getScreenWidth();
  drawPageHeader(Rect{0, metrics.topPadding, width, metrics.headerHeight}, tr(STR_XIAOZHI_TITLE));
  const Rect body = pageContentRect();
  const int pad = std::max(12, metrics.contentSidePadding);
  const int line = renderer.getLineHeight(UI_10_FONT_ID);
  const Rect status{body.x + pad, body.y + pad, std::max(1, body.width - pad * 2), line * 3};
  UITheme::drawCenteredWrappedText(renderer, status, UI_12_FONT_ID, statusText(), 3);
  const int top = status.y + status.height + pad;
  const int available = std::max(1, body.y + body.height - top - line * 3 - pad * 3);
  const Rect detail{body.x + pad, top, status.width, available};
  const auto state = displayed_.remote.state;
  if (state == xiaozhi::State::ActivationRequired && displayed_.remote.activationCode[0]) {
    renderer.drawCenteredText(UI_10_FONT_ID, detail.y, tr(STR_XIAOZHI_CODE));
    renderer.drawCenteredText(UI_12_FONT_ID, detail.y + line * 2, displayed_.remote.activationCode, true,
                              EpdFontFamily::BOLD);
    UITheme::drawCenteredWrappedText(
        renderer, Rect{detail.x, detail.y + line * 4, detail.width, std::max(1, detail.height - line * 4)},
        UI_10_FONT_ID, tr(STR_XIAOZHI_BIND_NOTE), 5);
  } else if (state == xiaozhi::State::ActivationRequired) {
    UITheme::drawCenteredWrappedText(renderer, detail, UI_10_FONT_ID, tr(STR_XIAOZHI_BIND_PENDING), 6);
  } else if (state == xiaozhi::State::Idle) {
    UITheme::drawCenteredWrappedText(renderer, detail, UI_10_FONT_ID, tr(STR_XIAOZHI_SETUP_NOTE), 6);
  } else if (displayed_.remote.text[0]) {
    UITheme::drawCenteredWrappedText(renderer, detail, UI_10_FONT_ID, displayed_.remote.text, 8);
  } else {
    UITheme::drawCenteredWrappedText(renderer, detail, UI_10_FONT_ID, tr(STR_XIAOZHI_CONTROLS), 4);
  }
  char volume[48];
  snprintf(volume, sizeof(volume), "%s: %u%%", tr(STR_MUSIC_VOLUME), static_cast<unsigned>(volume_.load()));
  renderer.drawCenteredText(UI_10_FONT_ID, body.y + body.height - line * 2 - pad, volume);
  const char* action = "";
  switch (state) {
    case xiaozhi::State::Listening:
      action = tr(STR_XIAOZHI_END_TALK);
      break;
    case xiaozhi::State::Ready:
      action = tr(STR_XIAOZHI_TALK);
      break;
    case xiaozhi::State::Idle:
      action = tr(STR_XIAOZHI_CONNECT);
      break;
    case xiaozhi::State::ActivationRequired:
      action = tr(STR_XIAOZHI_CHECK_BIND);
      break;
    case xiaozhi::State::Error:
      action = tr(STR_XIAOZHI_RETRY);
      break;
    default:
      break;
  }
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), action, tr(STR_MUSIC_VOLUME), tr(STR_MUSIC_VOLUME));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}
#endif
