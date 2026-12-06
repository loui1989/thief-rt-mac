// The menus' own sound: their music (the credits', the Vault's) and the
// Vault's sounds, through SDL beside the game's own sound.
#include "kexui.h"
#include "kexui_internal.h"

#include <SDL.h>

#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_STDIO
#include "../../3rdparty/dr_libs/dr_flac.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

namespace kexui {

namespace {

const int kRate = 48000;

struct Voice
{
   std::vector<float> pcm;   // stereo at kRate
   size_t pos = 0;
   bool loop = false;
   bool on = false;
};

SDL_AudioDeviceID g_device = 0;
std::mutex g_lock;
Voice g_music, g_sound;
float g_musicVolume = 0.8f, g_soundVolume = 1.0f;

void mix(void *, Uint8 *stream, int bytes)
{
   float *out = reinterpret_cast<float *>(stream);
   const size_t frames = size_t(bytes) / (sizeof(float) * 2);
   memset(stream, 0, size_t(bytes));
   std::lock_guard<std::mutex> lock(g_lock);
   for (Voice *v : {&g_music, &g_sound}) {
      if (!v->on || v->pcm.empty())
         continue;
      const float gain = v == &g_music ? g_musicVolume : g_soundVolume;
      for (size_t i = 0; i < frames; ++i) {
         if (v->pos + 1 >= v->pcm.size()) {
            if (!v->loop) {
               v->on = false;
               break;
            }
            v->pos = 0;
         }
         out[i * 2] += v->pcm[v->pos] * gain;
         out[i * 2 + 1] += v->pcm[v->pos + 1] * gain;
         v->pos += 2;
      }
   }
}

bool open_device()
{
   if (g_device)
      return true;
   if (!(SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) && SDL_InitSubSystem(SDL_INIT_AUDIO) != 0)
      return false;
   SDL_AudioSpec want = {}, have = {};
   want.freq = kRate;
   want.format = AUDIO_F32SYS;
   want.channels = 2;
   want.samples = 2048;
   want.callback = mix;
   g_device = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
   if (!g_device)
      return false;
   SDL_PauseAudioDevice(g_device, 0);
   return true;
}

// interleaved samples at some rate and channel count, as stereo at kRate
std::vector<float> to_stereo(const float *in, size_t frames, int channels, int rate)
{
   std::vector<float> out;
   if (!frames || channels <= 0 || rate <= 0)
      return out;
   const double step = double(rate) / kRate;
   const size_t outFrames = size_t(double(frames) / step);
   out.resize(outFrames * 2);
   for (size_t i = 0; i < outFrames; ++i) {
      const double at = i * step;
      const size_t a = std::min(size_t(at), frames - 1), b = std::min(a + 1, frames - 1);
      const float t = float(at - double(a));
      for (int c = 0; c < 2; ++c) {
         const int src = channels == 1 ? 0 : c;
         out[i * 2 + c] = in[a * channels + src] * (1 - t) + in[b * channels + src] * t;
      }
   }
   return out;
}

std::vector<float> decode(const std::string &path)
{
   std::string data;
   if (!ReadData(path, data) || data.size() < 12)
      return {};
   if (!memcmp(data.data(), "fLaC", 4)) {
      unsigned int channels = 0, rate = 0;
      drflac_uint64 frames = 0;
      float *pcm = drflac_open_memory_and_read_pcm_frames_f32(data.data(), data.size(), &channels, &rate, &frames,
                                                               nullptr);
      if (!pcm)
         return {};
      std::vector<float> out = to_stereo(pcm, size_t(frames), int(channels), int(rate));
      drflac_free(pcm, nullptr);
      return out;
   }
   SDL_AudioSpec spec;
   Uint8 *buf = nullptr;
   Uint32 len = 0;
   if (!SDL_LoadWAV_RW(SDL_RWFromConstMem(data.data(), int(data.size())), 1, &spec, &buf, &len))
      return {};
   SDL_AudioCVT cvt;
   std::vector<float> out;
   if (SDL_BuildAudioCVT(&cvt, spec.format, spec.channels, spec.freq, AUDIO_F32SYS, spec.channels, spec.freq) >= 0) {
      std::vector<Uint8> work(size_t(len) * (cvt.len_mult > 0 ? cvt.len_mult : 1));
      memcpy(work.data(), buf, len);
      cvt.buf = work.data();
      cvt.len = int(len);
      if (cvt.needed == 0 || SDL_ConvertAudio(&cvt) == 0) {
         const int bytes = cvt.needed ? cvt.len_cvt : int(len);
         const float *f = reinterpret_cast<const float *>(work.data());
         out = to_stereo(f, size_t(bytes) / sizeof(float) / spec.channels, spec.channels, spec.freq);
      }
   }
   SDL_FreeWAV(buf);
   return out;
}

void start(Voice &v, const std::string &path, bool loop)
{
   std::vector<float> pcm = decode(path);
   if (getenv("KEXUI_TRACE"))
      fprintf(stderr, "Remastered menus: %s, %zu frames of sound (device %u)\n", path.c_str(), pcm.size() / 2,
              unsigned(g_device));
   if (pcm.empty() || !open_device())
      return;
   std::lock_guard<std::mutex> lock(g_lock);
   v.pcm.swap(pcm);
   v.pos = 0;
   v.loop = loop;
   v.on = true;
}

} // namespace

void AudioMusic(const std::string &path, bool loop) { start(g_music, path, loop); }
void AudioSound(const std::string &path) { start(g_sound, path, false); }

void AudioMusicStop()
{
   std::lock_guard<std::mutex> lock(g_lock);
   g_music.on = false;
   g_music.pcm.clear();
}

void AudioSoundStop()
{
   std::lock_guard<std::mutex> lock(g_lock);
   g_sound.on = false;
   g_sound.pcm.clear();
}

bool AudioSoundPlaying()
{
   std::lock_guard<std::mutex> lock(g_lock);
   return g_sound.on;
}

void AudioVolumes(float music, float sound)
{
   std::lock_guard<std::mutex> lock(g_lock);
   g_musicVolume = music;
   g_soundVolume = sound;
}

} // namespace kexui
