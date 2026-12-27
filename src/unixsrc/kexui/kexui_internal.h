// Inside the menus' library only (not for the game's sources: they're built
// packed, these are std:: types).
#pragma once

#include <string>

#include <map>
#include <set>
#include <string>

namespace kexui {

// The game's own sources are built with their structures packed
// (-fpack-struct=1), and a std::map's node packed is not the same as here: a
// std::map<std::string, std::string> of the game's and one of these had the
// same template code (the linker keeps one), and on the Mac that was the
// packed one -- the options read back empty. Containers keyed by a type of
// this file's own are instantiated apart.
namespace {
struct StrLess
{
   bool operator()(const std::string &a, const std::string &b) const { return a < b; }
};
} // namespace
template <class V> using StrMap = std::map<std::string, V, StrLess>;
using StrSet = std::set<std::string, StrLess>;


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
// the map's notes: a key while one is written, the pad's buttons for them
bool MapNoteKey(int key, bool shift);
bool MapNotePad(bool clear);
// (kexui.cpp)
void MousePosition(int &x, int &y);

} // namespace kexui
