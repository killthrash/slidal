#pragma once

#include "app-window.h"
#include "core/audio/audio_engine.h"
#include "core/settings/settings_store.h"

namespace slidal
{

class AudioOutputController
{
  public:
    AudioOutputController(const AudioOutputView &view, audio::AudioEngine &engine, SettingsStore &settings,
                          std::function<void()> renegotiate);

  private:
    void update(audio::AudioEngine::Outputs outputs);

    const AudioOutputView &view_;
    audio::AudioEngine &engine_;
    SettingsStore &settings_;
    std::function<void()> renegotiate_;
    std::vector<audio::AudioEngine::OutputDevice> devices_;
    std::shared_ptr<int> lifetime_{std::make_shared<int>()};
};

}
