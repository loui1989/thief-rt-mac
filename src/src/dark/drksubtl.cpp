// Subtitles and the reticle, as the Remastered has them (its Audio and Game
// options): what is said, over the view, while it is said; the cutscenes'
// lines over the films; a small dot at the middle of the view.
//
// The lines: NewDark's subtitle files (SUB1: blocks of a kind -- CONVO,
// URGENT, PLAYER, BARK -- and a speaker, then "sub <sample> { text ... }"),
// the Remastered's (subtitles/*.SUB in thiefee.kpf, their text "$keys" of
// its localization files) and any a fan mission brings (subtitles/<language>
// or subtitles/, the text itself). A line shows when its sample starts
// playing (appsfx.cpp) and goes a little after it stops. The cutscenes':
// the Remastered's movies/<film>[_<language>].srt, or a mission's
// subtitles/<language>/<film>.srt.
//
// Drawn by the Remastered menus' text renderer (kexui), as pictures the
// renderers lay over the view (runtime.h's DarkRenderSetHudLayer).

#ifndef DARK_KEXUI
// (no Remastered menus in this build: nothing to draw them with)
extern "C" void DarkSubtitleSoundStart(const char*, int) {}
extern "C" void DarkSubtitleSoundEnd(int) {}
void DarkSubtitlesSetOptions(bool, bool, bool, bool, bool) {}
void DarkHudSetReticle(bool) {}
void DarkHudFrame(void) {}
#else

#include "../../unixsrc/kexui/kexui.h"

#include <appsfx.h>
#include <drksave.h>
#include <contentctx.h>
#include <panltool.h>
#include <movie_backend.h>

#include <dirent.h>


#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

// (unixsrc/render/runtime.h)
void DarkRenderGetDrawableSize(int* width, int* height);
void DarkRenderSetHudLayer(int slot, const void* rgba, int pw, int ph, float x, float y, float w, float h,
                           unsigned serial);

namespace {

enum eKind { kDialogue, kMonologue, kBark };

struct sSubLine
{
   std::string text, speaker;
   int kind;
};

struct sSubHash
{
   size_t operator()(const std::string& s) const { return std::hash<std::string>()(s); }
};
std::unordered_map<std::string, sSubLine, sSubHash> g_lines;
std::string g_loadedFor;

bool g_dialogue = false, g_monologue = false, g_barks = false, g_nonverbal = false, g_cutscenes = false;
bool g_reticle = false;

struct sShown
{
   int handle;
   std::string rml;
   double started, until;
};
std::vector<sShown> g_shown;
// (aligned by hand: this file's structures are packed, as all the game's
// are, a std::mutex too -- and the Mac's pthread_mutex_lock refuses one not
// on its natural boundary: an exception, then abort)
alignas(64) std::mutex g_mutex;

double now_seconds()
{
   static const auto start = std::chrono::steady_clock::now();
   return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

std::string lower(std::string s)
{
   std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(tolower(c)); });
   return s;
}

// a sample's name as the subtitles have it: no folder, no extension, lower case
std::string sample_key(const char* name)
{
   std::string s = name ? name : "";
   const size_t slash = s.find_last_of("/\\");
   if (slash != std::string::npos)
      s.erase(0, slash + 1);
   const size_t dot = s.find_last_of('.');
   if (dot != std::string::npos)
      s.erase(dot);
   return lower(s);
}

std::string rml_escape(const std::string& in)
{
   std::string out;
   for (char c : in) {
      if (c == '&')
         out += "&amp;";
      else if (c == '<')
         out += "&lt;";
      else if (c == '>')
         out += "&gt;";
      else if (c == '\n')
         out += "<br/>";
      else if (c != '\r')
         out += c;
   }
   return out;
}

std::string language()
{
   const char* l = kexui::Ready() ? kexui::Language() : nullptr;
   return l && *l ? l : "english";
}

std::string translate(const std::string& token)
{
   if (token.empty() || token[0] != '$' || !kexui::Ready())
      return token;
   return kexui::TranslateKey(token.c_str());
}

std::string read_file(const std::string& path)
{
   std::string text;
   if (FILE* f = fopen(path.c_str(), "rb")) {
      char buf[8192];
      size_t n;
      while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
         text.append(buf, n);
      fclose(f);
   }
   return text;
}

//------------------------------------------------------------
// SUB1: { TYPE "CONVO" DESCR "$name_GUARD" sub SG106201 { text "$SG106201" } ... }
//

struct sTokens
{
   const std::string& s;
   size_t i = 0;
   explicit sTokens(const std::string& text) : s(text) {}
   // the next token: a word, a quoted string (without its quotes), "{" or "}"
   bool next(std::string& out, bool* quoted = nullptr)
   {
      for (;;) {
         while (i < s.size() && isspace((unsigned char)s[i]))
            ++i;
         if (i + 1 < s.size() && s[i] == '/' && s[i + 1] == '/') {
            while (i < s.size() && s[i] != '\n')
               ++i;
            continue;
         }
         break;
      }
      if (i >= s.size())
         return false;
      if (quoted)
         *quoted = false;
      if (s[i] == '{' || s[i] == '}') {
         out.assign(1, s[i++]);
         return true;
      }
      if (s[i] == '"') {
         out.clear();
         for (++i; i < s.size() && s[i] != '"'; ++i) {
            if (s[i] == '\\' && i + 1 < s.size()) {
               const char c = s[++i];
               out += c == 'n' ? '\n' : c;
            } else
               out += s[i];
         }
         ++i;
         if (quoted)
            *quoted = true;
         return true;
      }
      const size_t a = i;
      while (i < s.size() && !isspace((unsigned char)s[i]) && s[i] != '{' && s[i] != '}' && s[i] != '"')
         ++i;
      out = s.substr(a, i - a);
      return true;
   }
};

int kind_of(const std::string& type)
{
   const std::string t = lower(type);
   if (t == "player")
      return kMonologue;
   if (t == "bark")
      return kBark;
   return kDialogue;   // convo, urgent and any other
}

void parse_sub(const std::string& text)
{
   sTokens tk(text);
   std::string t;
   int depth = 0;
   std::string type = "convo", speaker;
   while (tk.next(t)) {
      if (t == "{") {
         if (++depth == 1)
            type = "convo", speaker.clear();
         continue;
      }
      if (t == "}") {
         depth = std::max(0, depth - 1);
         continue;
      }
      const std::string key = lower(t);
      if (depth == 1 && (key == "type" || key == "descr")) {
         std::string v;
         if (!tk.next(v))
            break;
         (key == "type" ? type : speaker) = v;
      } else if (depth == 1 && key == "sub") {
         std::string name, open;
         if (!tk.next(name) || !tk.next(open) || open != "{")
            break;
         sSubLine line{std::string(), speaker, kind_of(type)};
         std::string k;
         while (tk.next(k) && k != "}") {
            std::string v;
            if (!tk.next(v))
               break;
            if (lower(k) == "text")
               line.text = v;
         }
         if (!line.text.empty())
            g_lines[lower(name)] = line;
      }
   }
}

void load_sub_text(const std::string& text)
{
   if (text.compare(0, 4, "SUB1") == 0 || text.find('{') != std::string::npos)
      parse_sub(text);
}

// the folders of the game's resources, the most wanted first (the mission's,
// the mods', the game's own)
std::vector<std::string> resource_roots()
{
   std::vector<std::string> out;
   const char* list = DarkContentSearchPath(kDarkContentResources);
   std::string all = list ? list : "";
   size_t a = 0;
   while (a <= all.size()) {
      const size_t b = all.find_first_of("+;", a);
      std::string r = all.substr(a, b == std::string::npos ? std::string::npos : b - a);
      while (!r.empty() && isspace((unsigned char)r.back()))
         r.pop_back();
      std::replace(r.begin(), r.end(), '\\', '/');
      if (!r.empty())
         out.push_back(r);
      if (b == std::string::npos)
         break;
      a = b + 1;
   }
   if (out.empty())
      out.push_back(".");
   return out;
}

// a folder's files with that extension (any case), sorted
std::vector<std::string> files_in(const std::string& dir, const char* ext)
{
   std::vector<std::string> out;
   if (DIR* d = opendir(dir.c_str())) {
      while (dirent* e = readdir(d)) {
         const std::string n = e->d_name;
         const size_t dot = n.find_last_of('.');
         if (dot != std::string::npos && lower(n.substr(dot)) == ext)
            out.push_back(dir + "/" + n);
      }
      closedir(d);
   }
   std::sort(out.begin(), out.end());
   return out;
}

// (a folder's entry whatever its case: "subtitles/English")
std::string find_dir(const std::string& parent, const std::string& name)
{
   if (DIR* d = opendir(parent.c_str())) {
      while (dirent* e = readdir(d))
         if (lower(e->d_name) == lower(name)) {
            const std::string out = parent + "/" + e->d_name;
            closedir(d);
            return out;
         }
      closedir(d);
   }
   return "";
}

void load_lines()
{
   const std::string lang = language();
   const std::vector<std::string> roots = resource_roots();
   std::string key = lang;
   for (const auto& r : roots)
      key += "|" + r;
   if (key == g_loadedFor)
      return;
   std::lock_guard<std::mutex> lock(g_mutex);
   g_loadedFor = key;
   g_lines.clear();
   // the Remastered's (its archives), then the game's folders' from the least wanted up
   if (kexui::Ready())
      kexui::ListMenuFiles(
         "subtitles",
         [](const char* path, void*) {
            const std::string p = path;
            if (p.size() < 4 || lower(p.substr(p.size() - 4)) != ".sub")
               return;
            int size = 0;
            if (const char* data = kexui::ReadMenuFile(path, &size))
               load_sub_text(std::string(data, size_t(size)));
         },
         nullptr);
   for (auto it = roots.rbegin(); it != roots.rend(); ++it) {
      const std::string subs = find_dir(*it, "subtitles");
      if (subs.empty())
         continue;
      for (const std::string& f : files_in(subs, ".sub"))
         load_sub_text(read_file(f));
      std::string byLang = find_dir(subs, lang);
      if (byLang.empty() && lang != "english")
         byLang = find_dir(subs, "english");
      if (!byLang.empty())
         for (const std::string& f : files_in(byLang, ".sub"))
            load_sub_text(read_file(f));
   }
   fprintf(stderr, "Subtitles: %zu lines (%s)\n", g_lines.size(), lang.c_str());
}

// the line as it shows: "GUARD: Slows down the intruders though."
std::string line_rml(const sSubLine& line, bool& nonverbal)
{
   std::string text = translate(line.text);
   if (!text.empty() && text[0] == '$')
      return "";   // (a key with no text)
   size_t a = text.find_first_not_of(" \t");
   nonverbal = a != std::string::npos && text[a] == '(';
   std::string out;
   std::string who = translate(line.speaker);
   if (!who.empty() && who[0] != '$') {
      std::string fmt = translate("$subtitles/util:name");
      if (fmt.empty() || fmt[0] == '$' || fmt.find("{}") == std::string::npos)
         fmt = "{}: ";
      const size_t at = fmt.find("{}");
      out += "<sub_name>" + rml_escape(fmt.substr(0, at) + who + fmt.substr(at + 2)) + "</sub_name>";
   }
   out += nonverbal ? "<sub_cc>" + rml_escape(text) + "</sub_cc>" : rml_escape(text);
   return out;
}

//------------------------------------------------------------
// Pictures over the view (the layer 0 is a script's fill: squirrelhost.cpp)
//

unsigned g_subSerial = 1;
std::string g_subShownRml;
std::vector<uint8_t> g_subPixels;
int g_subW = 0, g_subH = 0, g_subForH = 0;

void draw_subtitles(int dw, int dh)
{
   std::string rml;
   {
      std::lock_guard<std::mutex> lock(g_mutex);
      const double t = now_seconds();
      g_shown.erase(std::remove_if(g_shown.begin(), g_shown.end(),
                                   [t](const sShown& s) { return t > s.until || t - s.started > 20.0; }),
                    g_shown.end());
      for (const sShown& s : g_shown)
         rml += "<sub_line>" + s.rml + "</sub_line>";
   }
   if (rml.empty()) {
      g_subShownRml.clear();
      return;
   }
   if (rml != g_subShownRml || dh != g_subForH) {
      g_subShownRml = rml;
      g_subForH = dh;
      int w = 0, h = 0;
      const uint8_t* px = kexui::RasterText(("<sub_box>" + rml + "</sub_box>").c_str(), dw, float(dh) / 1080.0f, &w, &h);
      g_subPixels.assign(px ? px : nullptr, px ? px + size_t(w) * h * 4 : nullptr);
      g_subW = px ? w : 0, g_subH = px ? h : 0;
      ++g_subSerial;
      static const bool s_tell = getenv("THIEF_TEST_SAY") != nullptr;
      if (s_tell)
         fprintf(stderr, "Subtitles: drawn %d x %d for %d x %d\n", g_subW, g_subH, dw, dh);
   }
   if (g_subPixels.empty())
      return;
   const float x = std::floor((dw - g_subW) * 0.5f);
   const float y = std::floor(dh * 0.86f - g_subH);
   DarkRenderSetHudLayer(2, g_subPixels.data(), g_subW, g_subH, x, y, float(g_subW), float(g_subH), g_subSerial);
}

std::vector<uint8_t> g_reticlePixels;
int g_reticleSize = 0;

void draw_reticle(int dw, int dh)
{
   const int size = std::max(7, int(std::lround(dh / 1080.0f * 9.0f)) | 1);
   if (size != g_reticleSize) {
      g_reticleSize = size;
      g_reticlePixels.assign(size_t(size) * size * 4, 0);
      // a light dot with a dark rim, its edges soft
      const float c = (size - 1) * 0.5f, r = size * 0.5f - 0.5f;
      const float inner = r * 0.55f;
      for (int y = 0; y < size; ++y)
         for (int x = 0; x < size; ++x) {
            const float d = std::sqrt((x - c) * (x - c) + (y - c) * (y - c));
            uint8_t* p = &g_reticlePixels[(size_t(y) * size + x) * 4];
            const float rim = std::clamp(r + 0.5f - d, 0.0f, 1.0f);
            const float dot = std::clamp(inner + 0.5f - d, 0.0f, 1.0f);
            const float v = dot * 235.0f + (1.0f - dot) * 20.0f;
            p[0] = p[1] = p[2] = uint8_t(v);
            p[3] = uint8_t(std::clamp(rim * (0.45f + 0.4f * dot), 0.0f, 1.0f) * 255.0f);
         }
   }
   const float x = std::floor((dw - size) * 0.5f), y = std::floor((dh - size) * 0.5f);
   DarkRenderSetHudLayer(1, g_reticlePixels.data(), size, size, x, y, float(size), float(size), unsigned(size));
}

//------------------------------------------------------------
// The cutscenes' subtitles (.srt)
//

struct sCue
{
   double from, to;
   std::string rml;
};
std::vector<sCue> g_cues;
int g_cueShown = -1;
std::vector<uint8_t> g_cuePixels;
int g_cueW = 0, g_cueH = 0;

double srt_time(const std::string& s)
{
   int h = 0, m = 0, sec = 0, ms = 0;
   if (sscanf(s.c_str(), "%d:%d:%d%*[,.]%d", &h, &m, &sec, &ms) < 3)
      return -1.0;
   return h * 3600.0 + m * 60.0 + sec + ms / 1000.0;
}

void parse_srt(const std::string& raw)
{
   std::string text = raw;
   if (text.compare(0, 3, "\xEF\xBB\xBF") == 0)
      text.erase(0, 3);
   std::vector<std::string> lines;
   size_t a = 0;
   while (a <= text.size()) {
      const size_t b = text.find('\n', a);
      std::string l = text.substr(a, b == std::string::npos ? std::string::npos : b - a);
      if (!l.empty() && l.back() == '\r')
         l.pop_back();
      lines.push_back(l);
      if (b == std::string::npos)
         break;
      a = b + 1;
   }
   for (size_t i = 0; i < lines.size(); ++i) {
      const size_t arrow = lines[i].find("-->");
      if (arrow == std::string::npos)
         continue;
      sCue cue;
      cue.from = srt_time(lines[i].substr(0, arrow));
      cue.to = srt_time(lines[i].substr(arrow + 3));
      std::string body;
      for (++i; i < lines.size() && !lines[i].empty(); ++i) {
         // (the tags some have, <i> and the like: their text only)
         std::string l;
         bool tag = false;
         for (char c : lines[i]) {
            if (c == '<')
               tag = true;
            else if (c == '>')
               tag = false;
            else if (!tag)
               l += c;
         }
         body += (body.empty() ? "" : "\n") + l;
      }
      if (cue.from >= 0 && cue.to > cue.from && !body.empty()) {
         cue.rml = rml_escape(body);
         g_cues.push_back(cue);
      }
   }
}

const char* language_suffix(const std::string& lang)
{
   static const struct { const char* lang; const char* suffix; } kSuffix[] = {
      {"french", "_fr"}, {"german", "_de"}, {"spanish", "_es"}, {"italian", "_it"}, {"japanese", "_ja"},
      {"portuguese", "_pt"}, {"chinese_hans", "_zh-Hans"}, {"chinese_hant", "_zh-Hant"},
   };
   for (const auto& s : kSuffix)
      if (lang == s.lang)
         return s.suffix;
   return "";
}

void movie_begin(const char* path)
{
   g_cues.clear();
   g_cueShown = -1;
   if (!g_cutscenes || !path)
      return;
   std::string base = path;
   const size_t slash = base.find_last_of("/\\");
   std::string dir = slash == std::string::npos ? std::string(".") : base.substr(0, slash);
   if (slash != std::string::npos)
      base.erase(0, slash + 1);
   const size_t dot = base.find_last_of('.');
   if (dot != std::string::npos)
      base.erase(dot);
   std::replace(dir.begin(), dir.end(), '\\', '/');
   const std::string lang = language(), suffix = language_suffix(lang);
   std::string text;
   // a mission's: subtitles/<language>/<film>.srt; beside the film; the Remastered's movies/
   for (const std::string& root : resource_roots()) {
      const std::string subs = find_dir(root, "subtitles");
      std::string byLang = subs.empty() ? "" : find_dir(subs, lang);
      if (byLang.empty() && !subs.empty())
         byLang = find_dir(subs, "english");
      if (!byLang.empty()) {
         for (const std::string& f : files_in(byLang, ".srt"))
            if (lower(f.substr(f.find_last_of('/') + 1)) == lower(base) + ".srt") {
               text = read_file(f);
               break;
            }
      }
      if (!text.empty())
         break;
   }
   for (const std::string& name : {base + suffix + ".srt", base + ".srt"}) {
      if (!text.empty())
         break;
      for (const std::string& f : files_in(dir, ".srt"))
         if (lower(f.substr(f.find_last_of('/') + 1)) == lower(name)) {
            text = read_file(f);
            break;
         }
      if (text.empty() && kexui::Ready()) {
         // the Remastered's: movies/<film>.srt, a campaign's in a folder of
         // its own (The Tarnished Mirror's movies/thief-ttm/) -- that first,
         // for a film of a fan mission's (whose names, b21 and intro, the
         // main game's may have too)
         std::vector<std::string> folders;
         kexui::ListMenuFiles(
            "movies",
            [](const char* path, void* list) {
               const std::string p = path;
               const std::string leaf = p.substr(p.find_last_of('/') + 1);
               if (leaf.find('.') == std::string::npos)
                  static_cast<std::vector<std::string>*>(list)->push_back(p);
            },
            &folders);
         const char* fmName = DarkContentFMName();
         const bool fm = (fmName && *fmName) || lower(dir).find("fms/") != std::string::npos;
         if (!fm)
            folders.clear();
         folders.push_back("movies");
         int size = 0;
         for (const std::string& folder : folders) {
            for (const std::string& n : {name, lower(name)})
               if (const char* data = kexui::ReadMenuFile((folder + "/" + n).c_str(), &size)) {
                  text.assign(data, size_t(size));
                  break;
               }
            if (!text.empty())
               break;
         }
      }
   }
   if (!text.empty())
      parse_srt(text);
   fprintf(stderr, "Subtitles: film %s (in %s), %zu lines\n", base.c_str(), dir.c_str(), g_cues.size());
   if (getenv("THIEF_TEST_MOVIE")) {
      fprintf(stderr, "Subtitles: film text starts: %.200s\n", text.c_str());
      for (size_t i = 0; i < g_cues.size() && i < 4; ++i)
         fprintf(stderr, "Subtitles: film line %zu: %.2f-%.2f %s\n", i, g_cues[i].from, g_cues[i].to,
                 g_cues[i].rml.c_str());
   }
}

void movie_draw(unsigned char* rgba, int width, int height, int rowBytes, double seconds)
{
   static int s_calls = 0;
   if (getenv("THIEF_TEST_MOVIE") && s_calls++ % 120 == 0)
      fprintf(stderr, "Subtitles: film frame at %.1f s (%zu lines)\n", seconds, g_cues.size());
   if (g_cues.empty() || !kexui::Ready())
      return;
   int cue = -1;
   for (int i = 0; i < int(g_cues.size()); ++i)
      if (seconds >= g_cues[i].from && seconds < g_cues[i].to)
         cue = i;
   if (cue < 0)
      return;
   if (cue != g_cueShown) {
      g_cueShown = cue;
      int w = 0, h = 0;
      const uint8_t* px = kexui::RasterText(("<sub_box>" + g_cues[cue].rml + "</sub_box>").c_str(), width,
                                            float(height) / 1080.0f, &w, &h);
      g_cuePixels.assign(px ? px : nullptr, px ? px + size_t(w) * h * 4 : nullptr);
      g_cueW = px ? w : 0, g_cueH = px ? h : 0;
      static const bool s_tell = getenv("THIEF_TEST_MOVIE") != nullptr;
      if (s_tell)
         fprintf(stderr, "Subtitles: film line %d at %.1f s: %d x %d on %d x %d\n", cue, seconds, g_cueW, g_cueH,
                 width, height);
   }
   if (g_cuePixels.empty())
      return;
   const int x0 = std::max(0, (width - g_cueW) / 2), y0 = std::max(0, int(height * 0.92f) - g_cueH);
   for (int y = 0; y < g_cueH && y0 + y < height; ++y)
      for (int x = 0; x < g_cueW && x0 + x < width; ++x) {
         const uint8_t* s = &g_cuePixels[(size_t(y) * g_cueW + x) * 4];
         uint8_t* d = rgba + size_t(y0 + y) * rowBytes + size_t(x0 + x) * 4;
         const unsigned a = s[3];
         for (int i = 0; i < 3; ++i)
            d[i] = uint8_t((s[i] * a + d[i] * (255 - a) + 127) / 255);
      }
}

} // namespace

//------------------------------------------------------------
// The game's side
//

extern "C" void DarkSubtitleSoundStart(const char* name, int handle)
{
   if (!(g_dialogue || g_monologue || g_barks) || !name)
      return;
   std::lock_guard<std::mutex> lock(g_mutex);
   auto it = g_lines.find(sample_key(name));
   if (it == g_lines.end())
      return;
   const sSubLine& line = it->second;
   if ((line.kind == kDialogue && !g_dialogue) || (line.kind == kMonologue && !g_monologue) ||
       (line.kind == kBark && !g_barks))
      return;
   bool nonverbal = false;
   const std::string rml = line_rml(line, nonverbal);
   static const bool s_tell = getenv("THIEF_TEST_SAY") != nullptr;
   if (s_tell)
      fprintf(stderr, "Subtitles: %s -> \"%s\"%s\n", name, rml.c_str(), nonverbal ? " (closed caption)" : "");
   if (rml.empty() || (nonverbal && !g_nonverbal))
      return;
   const double t = now_seconds();
   // (the same line again: once)
   for (sShown& s : g_shown)
      if (s.rml == rml) {
         s.handle = handle, s.started = t, s.until = 1e30;
         return;
      }
   g_shown.push_back(sShown{handle, rml, t, 1e30});
   if (g_shown.size() > 3)
      g_shown.erase(g_shown.begin());
}

extern "C" void DarkSubtitleSoundEnd(int handle)
{
   std::lock_guard<std::mutex> lock(g_mutex);
   const double t = now_seconds();
   for (sShown& s : g_shown)
      if (s.handle == handle && s.until > 1e29) {
         // a moment more to read it: at least two seconds in all
         s.until = std::max(t + 0.6, s.started + 2.0);
         s.handle = -1;
      }
}

void DarkSubtitlesSetOptions(bool dialogue, bool monologue, bool barks, bool nonverbal, bool cutscenes)
{
   g_dialogue = dialogue, g_monologue = monologue, g_barks = barks, g_nonverbal = nonverbal;
   g_cutscenes = cutscenes;
   MovieBackendSetOverlay(movie_begin, movie_draw);
   if (dialogue || monologue || barks)
      load_lines();
   if (!(dialogue || monologue || barks)) {
      std::lock_guard<std::mutex> lock(g_mutex);
      g_shown.clear();
   }
}

void DarkHudSetReticle(bool on)
{
   g_reticle = on;
}

// each frame of play
void DarkHudFrame(void)
{
   // (a test run: THIEF_TEST_SAY=sample[,sample...] -- those lines said, five
   // seconds into play and every three seconds after, the subtitles seen)
   static const char* s_say = getenv("THIEF_TEST_SAY");
   static double s_sayAt = -1.0;
   if (s_say && *s_say) {
      const double t = now_seconds();
      if (s_sayAt < 0)
         s_sayAt = t + 5.0;
      else if (t >= s_sayAt) {
         s_sayAt = t + 3.0;
         std::string list = s_say;
         const size_t comma = list.find(',');
         const std::string one = list.substr(0, comma);
         static std::string s_rest;
         s_rest = comma == std::string::npos ? "" : list.substr(comma + 1);
         s_say = s_rest.c_str();
         fprintf(stderr, "Subtitles: test line %s (handle %d)\n", one.c_str(), SFX_Play_Raw(SFX_STATIC, nullptr, one.c_str()));
      }
   }
   // (and THIEF_TEST_MOVIE=b01: that cutscene, three seconds into play)
   static const char* s_movie = getenv("THIEF_TEST_MOVIE");
   static double s_movieAt = -1.0;
   if (s_movie && *s_movie) {
      const double t = now_seconds();
      if (s_movieAt < 0)
         s_movieAt = t + 3.0;
      else if (t >= s_movieAt) {
         const char* m = s_movie;
         s_movie = nullptr;
         fprintf(stderr, "Subtitles: test film %s (%d)\n", m, int(MoviePanel(m)));
      }
   }
   extern void MantleSurveyTick(void);
   MantleSurveyTick();   // (testing: drkgame.cpp)
   // (and THIEF_TEST_LOAD=game0003.sav: that saved game, two seconds into play)
   static const char* s_load = getenv("THIEF_TEST_LOAD");
   static double s_loadAt = -1.0;
   if (s_load && *s_load) {
      const double t = now_seconds();
      if (s_loadAt < 0)
         s_loadAt = t + 2.0;
      else if (t >= s_loadAt) {
         char path[DARK_CONTENT_MAX_PATH];
         DarkContentMakeLoadPath(path, sizeof(path), s_load);
         s_load = nullptr;
         fprintf(stderr, "Test: loading %s\n", path);
         DarkQuickLoadGameFile(path);
         return;
      }
   }
   int dw = 0, dh = 0;
   DarkRenderGetDrawableSize(&dw, &dh);
   if (dw <= 0 || dh <= 0)
      return;
   if (g_dialogue || g_monologue || g_barks) {
      load_lines();   // (another mission's, another language's: read again)
      draw_subtitles(dw, dh);
   }
   if (g_reticle)
      draw_reticle(dw, dh);
}

#endif // DARK_KEXUI
