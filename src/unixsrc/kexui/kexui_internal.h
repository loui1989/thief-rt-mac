// Inside the menus' library only (not for the game's sources: they're built
// packed, these are std:: types).
#pragma once

#include <string>

namespace kexui {

// A file the pages name ("menu/main.rml", "/vault/x.jpg?pixelated=true"):
// ours as made here, then the unpacked menus' folder, then the Remastered's
// own folder (where the installer found it) and its archives -- base.kpf,
// thiefee.kpf, t1vault.kpf (the Vault: two gigabytes, read where it is).
bool ReadData(const std::string &path, std::string &out);
// The same as a real file on disk, if it is one (films: played from there).
std::string DiskFile(const std::string &path);
// A page's name for a file, as the archives name it: no leading '/', no "?..."
std::string Clean(const std::string &path);

// Sound: one piece of music (looped or not), and one sound over it (.wav or .flac)
void AudioMusic(const std::string &path, bool loop);
void AudioMusicStop();
void AudioSound(const std::string &path);
void AudioSoundStop();
bool AudioSoundPlaying();
void AudioVolumes(float music, float sound);

// the Vault (kexui_vault.cpp)
void VaultRegister();

// (kexui.cpp)
void RequestReload();
class SoftwareRenderer;
SoftwareRenderer &Renderer();

// <shock2_bind> (kexui_binds.cpp)
void RegisterBindElement();
void RegisterBindFunctions();

// <kex_movie> (kexui_movie.cpp)
void RegisterMovieElement();

} // namespace kexui
