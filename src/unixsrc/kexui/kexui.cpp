// The Thief Gold Remastered menus, run by RmlUi (kexui.h).
#include "kexui.h"
#include "kexui_raster.h"
#include "kexui_internal.h"

#include <RmlUi/Core.h>
#include <RmlUi/Lua.h>
#include <RmlUi/Lua/Interpreter.h>

extern "C" {
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <dirent.h>
#include <sys/stat.h>
#include <vector>

namespace kexui {

namespace {

std::string g_root;          // the folder holding menu/, fonts/, localization/
bool g_ready = false;
double g_time = 0.0;
Rml::Context *g_context = nullptr;
SoftwareRenderer g_renderer;
StrMap<std::string> g_strings;   // "main:newGame" -> "New Game"
StrMap<std::string> g_anySection; // "newGame" -> its first section's
int g_modifiers = 0;
Image g_cursor;
int g_mouseX = -1, g_mouseY = -1;

struct Page
{
   Rml::ElementDocument *doc;
   std::string path;   // "menu/main.rml"
   bool dialog;
};
std::vector<Page> g_pages;

} // namespace
std::string Translate(const std::string &token);
namespace {

bool exists(const std::string &p)
{
   struct stat st;
   return stat(p.c_str(), &st) == 0;
}

// ---- RmlUi's ties to the system ---------------------------------------

class System : public Rml::SystemInterface
{
public:
   double GetElapsedTime() override { return g_time; }
   bool LogMessage(Rml::Log::Type type, const Rml::String &message) override
   {
      static const char *kind[] = {"always", "error", "assert", "warning", "info", "debug"};
      if (type <= Rml::Log::LT_INFO)
         fprintf(stderr, "Remastered menus (%s): %s\n", type < 6 ? kind[type] : "?", message.c_str());
      return true;
   }
   int TranslateString(Rml::String &translated, const Rml::String &input) override
   {
      if (input.find('$') == std::string::npos) {
         translated = input;
         return 0;
      }
      // every $section:key (or $key, the [rmlui] section's) in the text
      std::string out;
      int n = 0;
      for (size_t i = 0; i < input.size();) {
         if (input[i] != '$') {
            out += input[i++];
            continue;
         }
         size_t j = i + 1;
         while (j < input.size() && (isalnum((unsigned char)input[j]) || input[j] == '_' || input[j] == ':' ||
                                     input[j] == '/'))
            ++j;
         const std::string token = input.substr(i, j - i);
         const std::string t = Translate(token);
         if (t != token)
            ++n;
         out += t;
         i = j;
      }
      translated = out;
      return n;
   }
   void SetMouseCursor(const Rml::String &) override {}
   void SetClipboardText(const Rml::String &) override {}
   void GetClipboardText(Rml::String &text) override { text.clear(); }
};

// A file the pages read: theirs as it is, theirs changed a little (the options
// tabs, one more), or one of ours made here (the "Thief RT" options page).
struct Handle
{
   std::string data;
   size_t pos = 0;
};

std::string read_all(const std::string &path)
{
   std::string text;
   if (FILE *f = fopen(path.c_str(), "rb")) {
      char buf[65536];
      size_t n;
      while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
         text.append(buf, n);
      fclose(f);
   }
   return text;
}

bool virtual_file(const std::string &rel, std::string &out);

// ---- the Remastered's own archives, read where they are --------------------

// A .kpf is a zip whose files are stored as they are (none compressed): its
// table of contents, then each file read straight out of it.
class Kpf
{
public:
   explicit Kpf(const std::string &path) : m_path(path)
   {
      FILE *f = fopen(path.c_str(), "rb");
      if (!f)
         return;
      fseeko(f, 0, SEEK_END);
      const off_t size = ftello(f);
      const off_t tail = std::min<off_t>(size, 65557);
      std::vector<unsigned char> end(size_t(tail), 0);
      fseeko(f, size - tail, SEEK_SET);
      if (fread(end.data(), 1, end.size(), f) != end.size()) {
         fclose(f);
         return;
      }
      long eocd = -1;
      for (long i = long(end.size()) - 22; i >= 0; --i)
         if (end[i] == 0x50 && end[i + 1] == 0x4b && end[i + 2] == 5 && end[i + 3] == 6) {
            eocd = i;
            break;
         }
      if (eocd < 0) {
         fclose(f);
         return;
      }
      const uint32_t cdSize = le32(&end[eocd + 12]), cdOffset = le32(&end[eocd + 16]);
      std::vector<unsigned char> cd(cdSize);
      fseeko(f, cdOffset, SEEK_SET);
      if (fread(cd.data(), 1, cd.size(), f) != cd.size()) {
         fclose(f);
         return;
      }
      fclose(f);
      for (size_t p = 0; p + 46 <= cd.size() && le32(&cd[p]) == 0x02014b50;) {
         const uint16_t method = le16(&cd[p + 10]);
         const uint32_t csize = le32(&cd[p + 20]), usize = le32(&cd[p + 24]);
         const uint16_t nlen = le16(&cd[p + 28]), xlen = le16(&cd[p + 30]), clen = le16(&cd[p + 32]);
         const uint32_t local = le32(&cd[p + 42]);
         std::string name(reinterpret_cast<const char *>(&cd[p + 46]), nlen);
         if (method == 0 && csize == usize) {
            std::string key = name;
            std::transform(key.begin(), key.end(), key.begin(), ::tolower);
            m_entries[key] = Entry{local, usize};
         }
         p += 46 + nlen + xlen + clen;
      }
   }
   bool Read(const std::string &rel, std::string &out) const
   {
      std::string key = rel;
      std::transform(key.begin(), key.end(), key.begin(), ::tolower);
      auto it = m_entries.find(key);
      if (it == m_entries.end())
         return false;
      FILE *f = fopen(m_path.c_str(), "rb");
      if (!f)
         return false;
      unsigned char hdr[30];
      bool ok = fseeko(f, it->second.local, SEEK_SET) == 0 && fread(hdr, 1, 30, f) == 30 &&
                le32(hdr) == 0x04034b50;
      if (ok) {
         fseeko(f, off_t(it->second.local) + 30 + le16(hdr + 26) + le16(hdr + 28), SEEK_SET);
         out.resize(it->second.size);
         ok = fread(&out[0], 1, out.size(), f) == out.size();
      }
      fclose(f);
      return ok;
   }
   // the names in it (lower case)
   template <class F> void Each(F f) const
   {
      for (const auto &e : m_entries)
         f(e.first);
   }
   bool Has(const std::string &rel) const
   {
      std::string key = rel;
      std::transform(key.begin(), key.end(), key.begin(), ::tolower);
      return m_entries.count(key) != 0;
   }

private:
   struct Entry
   {
      uint32_t local, size;
   };
   static uint32_t le32(const unsigned char *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24); }
   static uint16_t le16(const unsigned char *p) { return uint16_t(p[0] | (p[1] << 8)); }
   std::string m_path;
   StrMap<Entry> m_entries;
};

std::string g_source;   // the Remastered's folder (the installer wrote it down)
std::vector<std::unique_ptr<Kpf>> g_kpfs;
bool g_kpfsOpen = false;

void open_source()
{
   if (g_kpfsOpen)
      return;
   g_kpfsOpen = true;
   // <game>/.thief-rt-remastered, beside <game>/kexui
   std::string mark = read_all(g_root + "/../.thief-rt-remastered");
   while (!mark.empty() && (mark.back() == '\n' || mark.back() == '\r' || mark.back() == ' '))
      mark.pop_back();
   if (const char *env = getenv("THIEF_REMASTERED_SOURCE"))
      mark = env;
   if (mark.empty())
      return;
   g_source = mark;
   for (const char *name : {"base.kpf", "thiefee.kpf", "t1vault.kpf"}) {
      struct stat st;
      const std::string p = g_source + "/" + name;
      if (stat(p.c_str(), &st) == 0)
         g_kpfs.emplace_back(new Kpf(p));
   }
}

class Files : public Rml::FileInterface
{
public:
   Rml::FileHandle Open(const Rml::String &path) override
   {
      std::string rel = path;
      while (!rel.empty() && (rel[0] == '/' || rel[0] == '\\'))
         rel.erase(0, 1);
      Handle *h = new Handle;
      if (!ReadData(path, h->data)) {
         delete h;
         return 0;
      }
      return Rml::FileHandle(h);
   }
   void Close(Rml::FileHandle file) override { delete reinterpret_cast<Handle *>(file); }
   size_t Read(void *buffer, size_t size, Rml::FileHandle file) override
   {
      Handle *h = reinterpret_cast<Handle *>(file);
      const size_t n = std::min(size, h->data.size() - std::min(h->pos, h->data.size()));
      memcpy(buffer, h->data.data() + h->pos, n);
      h->pos += n;
      return n;
   }
   bool Seek(Rml::FileHandle file, long offset, int origin) override
   {
      Handle *h = reinterpret_cast<Handle *>(file);
      long base = origin == SEEK_SET ? 0 : origin == SEEK_CUR ? long(h->pos) : long(h->data.size());
      const long to = base + offset;
      if (to < 0 || to > long(h->data.size()))
         return false;
      h->pos = size_t(to);
      return true;
   }
   size_t Tell(Rml::FileHandle file) override { return reinterpret_cast<Handle *>(file)->pos; }
   size_t Length(Rml::FileHandle file) override { return reinterpret_cast<Handle *>(file)->data.size(); }

   static std::string Full(const std::string &path)
   {
      std::string p = path;
      while (!p.empty() && (p[0] == '/' || p[0] == '\\'))
         p.erase(0, 1);
      std::replace(p.begin(), p.end(), '\\', '/');
      return g_root + "/" + p;
   }
};

System g_system;
Files g_files;

// ---- the renderer's settings as an options page of theirs ----------------

const char *g_portTitle = "Thief RT";
PortRowCount g_portCount = nullptr;
PortRowText g_portLabel = nullptr, g_portValue = nullptr;
PortRowChange g_portChange = nullptr;

std::string escape_rml(const std::string &in)
{
   std::string out;
   for (char c : in) {
      if (c == '<') out += "&lt;";
      else if (c == '>') out += "&gt;";
      else if (c == '&') out += "&amp;";
      else out += c;
   }
   return out;
}

// ---- their options pages, as far as this port goes ---------------------------

// the element starting at the first `start` after `from`, to its closing tag (and the line's end)
bool cut_element(std::string &s, const std::string &start, const std::string &tag)
{
   const size_t a = s.find(start);
   if (a == std::string::npos)
      return false;
   const std::string close = "</" + tag + ">";
   size_t b = s.find(close, a);
   if (b == std::string::npos)
      return false;
   b += close.size();
   size_t lineStart = s.rfind('\n', a);
   lineStart = lineStart == std::string::npos ? a : lineStart;
   s.erase(lineStart, b - lineStart);
   return true;
}

// a setting's line (<label for="id"> ... </label>)
void cut_label(std::string &s, const char *id)
{
   const std::string key = std::string("for=\"") + id + "\"";
   const size_t at = s.find(key);
   if (at == std::string::npos)
      return;
   const size_t label = s.rfind("<label", at);
   if (label == std::string::npos)
      return;
   const size_t end = s.find("</label>", at);
   if (end == std::string::npos)
      return;
   size_t lineStart = s.rfind('\n', label);
   lineStart = lineStart == std::string::npos ? label : lineStart;
   s.erase(lineStart, end + 8 - lineStart);
}

std::string carousel(const char *id, const char *label, std::initializer_list<std::pair<const char *, const char *>> opts)
{
   std::string out = std::string("        <label for=\"") + id + "\">\n            <kex_label>" + label +
                     "</kex_label>\n            <kex_carousel data-value=\"" + id + "\" id=\"" + id + "\">\n";
   for (const auto &o : opts)
      out += std::string("                <option value=\"") + o.first + "\">" + o.second + "</option>\n";
   return out + "            </kex_carousel>\n        </label>\n";
}

// Their options pages, without the settings the port has no use for (the
// KEX engine's own sound, its anti-aliasing and the like -- the renderer's
// are on the Thief RT page; a pad's motion sensor, the Switch's Joy-Cons),
// and with the classic engine's own (fog, weather, sky detail) and the
// port's (full screen or a window, the renderer)
bool options_page(const std::string &rel, std::string &out)
{
   if (rel == "menu/options_game.rml") {
      out = read_all(g_root + "/" + rel);
      return true;
   }
   if (rel == "menu/options_controls.rml") {
      out = read_all(g_root + "/" + rel);
      for (const char *id : {"mouse_sensitivity_y_scale", "joystick_smoothing", "joystick_gyro_enable",
                             "joystick_gyro_turnstyle", "joystick_gyro_invertlook", "nx_joycon_gyro_mode"})
         cut_label(out, id);
      cut_element(out, "<options_header class=\"hide_nooumm\"", "options_header");
      cut_element(out, "<options_link class=\"hide_nooumm\"", "options_link");
      return true;
   }
   if (rel == "menu/options_padbinds.rml") {
      // (and the engine's own pad controls, which its pad layout uses: lean
      // with the left stick, the item and weapon wheel, stepping through
      // weapons and items, walking or running)
      out = read_all(g_root + "/" + rel);
      const size_t end = out.find("</body>");
      if (end != std::string::npos)
         out.insert(end, R"PAD(        <shock2_bind filter="gamepad" label="Lean (hold, steer with the left stick)" command="+gamepad_lean" />
        <shock2_bind filter="gamepad" label="Weapon and item wheel (hold)" command="+gamepad_radial" />
        <shock2_bind filter="gamepad" label="Next weapon" command="gamepad_cycle_weapon 1" />
        <shock2_bind filter="gamepad" label="Previous weapon" command="gamepad_cycle_weapon -1" />
        <shock2_bind filter="gamepad" label="Next item" command="gamepad_cycle_item 1" />
        <shock2_bind filter="gamepad" label="Previous item" command="gamepad_cycle_item -1" />
        <shock2_bind filter="gamepad" label="Put away or draw the weapon" command="toggle_weapon" />
        <shock2_bind filter="gamepad" label="Drop the item" command="gamepad_drop_item" />
        <shock2_bind filter="gamepad" label="Walk or run" command="gamepad_speed_toggle" />
        <shock2_bind filter="gamepad" label="Creep" command="gamepad_force_sneak" />
        <shock2_bind filter="gamepad" label="Quick save" command="quick_save" />
        <shock2_bind filter="gamepad" label="Quick load" command="quick_load" />
        <shock2_bind filter="gamepad" label="Menu" command="sim_menu" />
)PAD");
      return true;
   }
   if (rel == "menu/options_video.rml") {
      out = read_all(g_root + "/" + rel);
      for (const char *id : {"antialiasing", "postprocess", "ambient_occlusion"})
         cut_label(out, id);
      // (fog, weather and sky detail: theirs, left out -- the classic engine has them)
      const size_t open = out.find("<!--");
      const size_t close = out.find("-->");
      if (open != std::string::npos && close != std::string::npos && close > open) {
         out.erase(close, 3);
         out.erase(open, 4);
      }
      const std::string mode = carousel("window_mode", "Display", {{"1", "Full screen"}, {"0", "In a window"}}) +
                               carousel("renderer", "Renderer (from the next start)",
                                        {{"rt", "Path tracer"}, {"gl", "OpenGL"}});
      const size_t link = out.find("<options_link class=\"hide_console\"");
      if (link != std::string::npos) {
         size_t end = out.find("</options_link>", link);
         if (end != std::string::npos)
            out.replace(link, end + 15 - link, mode);
      }
      return true;
   }
   if (rel == "menu/options_audio.rml") {
      out = read_all(g_root + "/" + rel);
      for (const char *id : {"snd_driver", "snd_speaker_mode", "snd_kex_hrtf", "rml_reverb", "snd_kex_reverbcrossfade"})
         cut_label(out, id);
      return true;
   }
   return false;
}

bool virtual_file(const std::string &rel, std::string &out)
{
   if (options_page(rel, out))
      return true;
   if (rel == "menu/tpl_options.rml") {
      // their options tabs, and one more at the right: the renderer's own
      out = read_all(g_root + "/" + rel);
      const std::string anchor = "<options_tbutton class=\"audio\"";
      const size_t at = out.find(anchor);
      if (g_portCount && at != std::string::npos) {
         const size_t end = out.find("</options_tbutton>", at);
         if (end != std::string::npos) {
            const std::string tab = "\n                <options_tbutton class=\"thiefrt\" "
                                    "onclick=\"options.menu('options_thiefrt.rml')\">Thief RT</options_tbutton>";
            out.insert(end + strlen("</options_tbutton>"), tab);
         }
      }
      // (their "Reset Bind" and "Clear Bind": the focused control's)
      for (const char *which : {"$bind:resetBind", "$bind:clearBind"}) {
         const size_t label = out.find(which);
         const size_t click = label == std::string::npos ? label : out.rfind("onclick=\"", label);
         if (click != std::string::npos) {
            const size_t end = out.find('"', click + 9);
            out.replace(click, end + 1 - click,
                        std::string("onclick=\"shock2.") +
                           (strstr(which, "reset") ? "binds_reset_focused()" : "binds_clear_focused()") + "\"");
         }
      }
      const size_t head = out.find("</head>");
      if (head != std::string::npos)
         out.insert(head, "    <style>\n        options_tbutton.thiefrt { left: 1195dp; width: 160dp; font-size: 18pt; }\n"
                          "        kex_cicon.right { pointer-events: none; }\n"
                          "    </style>\n    ");
      return true;
   }
   if (rel == "menu/vault/vault_folder.rml") {
      // (its items: what each is, and what choosing one does -- the
      // Remastered's own code did these from outside the page)
      out = read_all(g_root + "/" + rel);
      const std::string item = "<vault_menu_item data-for=\"vault_menu_items\"";
      const size_t at = out.find(item);
      if (at != std::string::npos)
         out.insert(at + item.size(),
                    " data-attr-kex-vault-type=\"it.type\""
                    " onclick=\"kex_vault.activate(tonumber(element.attributes.ptr))\""
                    " onfocus=\"kex_vault.hover(tonumber(element.attributes.ptr))\""
                    " onmouseover=\"kex_vault.hover(tonumber(element.attributes.ptr))\"");
      return true;
   }
   if (rel == "menu/mods.rml") {
      // (a mod with no picture: none, rather than an empty box)
      out = read_all(g_root + "/" + rel);
      const std::string img = "<img class=\"mod_image\"";
      const size_t at = out.find(img);
      if (at != std::string::npos)
         out.insert(at + 5, "data-class-noimage=\"selected_mod.image_url == ''\" ");
      const size_t head = out.find("</head>");
      if (head != std::string::npos)
         out.insert(head, "<style>img.noimage { display: none; }</style>\n");
      return true;
   }
   if (rel == "menu/pre_map.rml") {
      // (its arrows, which no font of theirs has: the ones of the map page
      // in the game)
      out = read_all(g_root + "/" + rel);
      for (const auto &a : {std::pair<const char *, const char *>{"&#x25C0;", "<map_arrow class=\"left\"/>"},
                            {"&#x25B6;", "<map_arrow class=\"right\"/>"}}) {
         const size_t at = out.find(a.first);
         if (at != std::string::npos)
            out.replace(at, strlen(a.first), a.second);
      }
      const size_t head = out.find("</head>");
      if (head != std::string::npos)
         out.insert(head, "<style>map_arrow { display: inline-block; width: 34dp; height: 40dp; vertical-align: middle; }\n"
                          "map_arrow.left { decorator: image(arrow_left_idle contain); }\n"
                          "map_arrow.right { decorator: image(arrow_right_idle contain); }\n"
                          "map_paginator_button:hover map_arrow.left { decorator: image(arrow_left_hover contain); }\n"
                          "map_paginator_button:hover map_arrow.right { decorator: image(arrow_right_hover contain); }"
                          "</style>\n");
      return true;
   }
   if (rel == "menu/dialog_campaigns.rml") {
      // (a campaign with no picture: none, rather than an empty box)
      out = read_all(g_root + "/" + rel);
      const std::string img = "<img data-attr-src=\"selected_campaign.image_url\"";
      const size_t at = out.find(img);
      if (at != std::string::npos)
         out.insert(at + 5, "data-class-noimage=\"selected_campaign.image_url == ''\" ");
      const size_t head = out.find("</head>");
      if (head != std::string::npos)
         out.insert(head, "<style>campaign_detail img.noimage { display: none; }</style>\n");
      // (Select, clicked: the campaign chosen in the list, as Return does --
      // theirs is a picture of the key only)
      const size_t ret = out.find("kscan_return", out.find("<campaign_actions>"));
      const size_t act = ret == std::string::npos ? ret : out.rfind("<campaign_action", ret);
      if (act != std::string::npos && out.compare(act, 17, "<campaign_actions") != 0)
         out.insert(act + strlen("<campaign_action"),
                    " onclick=\"local e = document:QuerySelector('campaign.selected'); if e then campaign.select(e) end\"");
      return true;
   }
   if (rel == "menu/options_thiefrt.rml") {
      out = "<rml>\n<head>\n<link type=\"text/template\" href=\"tpl_options.rml\" />\n<style>\n"
            "options_tbutton.thiefrt { color: var(--button-active-color); }\n"
            "label.sub kex_label { padding-left: 36dp; }\n"
            "kex_portrow { tab-index: auto; nav: auto; margin-top: 10dp; position: relative; display: block;"
            " width: 560dp; height: 58dp; }\n"
            "kex_portrow carouselvalue { width: 470dp; font-size: 15pt; }\n"
            "</style>\n</head>\n<body template=\"options\" data-model=\"thief_options\">\n";
      out += "<options_header>" + escape_rml(g_portTitle) + "</options_header>\n";
      const int n = g_portCount ? g_portCount() : 0;
      for (int i = 0; i < n; ++i) {
         std::string label = g_portLabel ? g_portLabel(i) : "";
         const bool sub = label.rfind("  ", 0) == 0;
         while (!label.empty() && label[0] == ' ')
            label.erase(0, 1);
         char id[32];
         snprintf(id, sizeof(id), "portrow%d", i);
         out += std::string("<label for=\"") + id + "\"" + (sub ? " class=\"sub\"" : "") + "><kex_label>" +
                escape_rml(label) + "</kex_label><kex_portrow id=\"" + id + "\" row=\"" + std::to_string(i) +
                "\"></kex_portrow></label>\n";
      }
      out += "</body>\n</rml>\n";
      return true;
   }
   return false;
}

// ---- the language's strings -----------------------------------------------

// loc_<language>.txt: [rmlui/main] sections of $key = "value" lines (a value
// may run over several lines; a key with <platforms> after it is a console's)
void load_strings(const std::string &path)
{
   FILE *f = fopen(path.c_str(), "rb");
   if (!f)
      return;
   std::string text;
   char buf[65536];
   size_t n;
   while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
      text.append(buf, n);
   fclose(f);
   std::string section;
   size_t i = 0;
   auto skip_line = [&]() {
      while (i < text.size() && text[i] != '\n')
         ++i;
      if (i < text.size())
         ++i;
   };
   while (i < text.size()) {
      while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r'))
         ++i;
      if (i >= text.size())
         break;
      if (text[i] == '[') {
         const size_t e = text.find(']', i);
         if (e == std::string::npos)
            break;
         section = text.substr(i + 1, e - i - 1);
         i = e + 1;
         skip_line();
         continue;
      }
      if (text[i] != '$') {
         skip_line();
         continue;
      }
      size_t j = i + 1;
      while (j < text.size() && !isspace((unsigned char)text[j]) && text[j] != '=')
         ++j;
      const std::string key = text.substr(i + 1, j - i - 1);
      size_t eq = text.find('=', j);
      const size_t eol = text.find('\n', j);
      if (eq == std::string::npos || (eol != std::string::npos && eq > eol)) {
         i = j;
         skip_line();
         continue;
      }
      const bool variant = text.substr(j, eq - j).find('<') != std::string::npos;
      size_t q = text.find('"', eq);
      if (q == std::string::npos)
         break;
      std::string value;
      size_t k = q + 1;
      for (; k < text.size(); ++k) {
         if (text[k] == '\\' && k + 1 < text.size()) {
            const char c = text[++k];
            value += c == 'n' ? '\n' : c;
            continue;
         }
         if (text[k] == '"')
            break;
         if (text[k] != '\r')
            value += text[k];
      }
      i = k + 1;
      skip_line();
      if (variant)
         continue;
      std::string sec = section;
      if (sec.rfind("rmlui/", 0) == 0)
         sec = sec.substr(6);
      else if (sec == "rmlui")
         sec.clear();
      g_strings[sec.empty() ? key : sec + ":" + key] = value;
      g_anySection.emplace(key, value);
   }
}

// ---- Lua ------------------------------------------------------------------------

lua_State *L()
{
   return Rml::Lua::Interpreter::GetLuaState();
}

// Unregistered functions: answer nil, logged once each.
int missing_function(lua_State *l)
{
   return 0;
}

int table_index(lua_State *l)
{
   // __index(t, name): a stub that answers nil
   const char *name = lua_tostring(l, 2);
   lua_getmetatable(l, 1);
   lua_getfield(l, -1, "__kexui_name");
   const char *table = lua_tostring(l, -1);
   static StrSet told;
   const std::string full = std::string(table ? table : "?") + "." + (name ? name : "?");
   if (told.insert(full).second)
      fprintf(stderr, "Remastered menus: %s() is not there yet (answered nil)\n", full.c_str());
   lua_pushcfunction(l, missing_function);
   return 1;
}

void ensure_table(const char *table)
{
   lua_State *l = L();
   lua_getglobal(l, table);
   if (lua_istable(l, -1)) {
      lua_pop(l, 1);
      return;
   }
   lua_pop(l, 1);
   lua_newtable(l);
   lua_newtable(l);   // its metatable
   lua_pushstring(l, table);
   lua_setfield(l, -2, "__kexui_name");
   lua_pushcfunction(l, table_index);
   lua_setfield(l, -2, "__index");
   lua_setmetatable(l, -2);
   lua_setglobal(l, table);
}

// ---- kexdata: values the pages share (the difficulty chosen) --------------

StrMap<Rml::Variant> g_kexdata;
Rml::DataModelHandle g_kexdataModel;

int kexdata_bind(lua_State *l)
{
   const char *name = luaL_checkstring(l, 1);
   if (!g_kexdata.count(name)) {
      if (lua_isnumber(l, 2))
         g_kexdata[name] = Rml::Variant(int(lua_tointeger(l, 2)));
      else if (lua_isboolean(l, 2))
         g_kexdata[name] = Rml::Variant(bool(lua_toboolean(l, 2)));
      else if (lua_isstring(l, 2))
         g_kexdata[name] = Rml::Variant(Rml::String(lua_tostring(l, 2)));
   }
   return 0;
}

int kexdata_get(lua_State *l)
{
   const char *name = luaL_checkstring(l, 1);
   auto it = g_kexdata.find(name);
   if (it == g_kexdata.end()) {
      lua_pushnil(l);
      return 1;
   }
   const Rml::Variant &v = it->second;
   switch (v.GetType()) {
      case Rml::Variant::BOOL: lua_pushboolean(l, v.Get<bool>()); break;
      case Rml::Variant::STRING: lua_pushstring(l, v.Get<Rml::String>().c_str()); break;
      case Rml::Variant::FLOAT: case Rml::Variant::DOUBLE: lua_pushnumber(l, v.Get<double>()); break;
      default: lua_pushinteger(l, v.Get<int>()); break;
   }
   return 1;
}

int kexdata_set(lua_State *l)
{
   const char *name = luaL_checkstring(l, 1);
   if (lua_isinteger(l, 2))
      g_kexdata[name] = Rml::Variant(int(lua_tointeger(l, 2)));
   else if (lua_isnumber(l, 2))
      g_kexdata[name] = Rml::Variant(float(lua_tonumber(l, 2)));
   else if (lua_isboolean(l, 2))
      g_kexdata[name] = Rml::Variant(bool(lua_toboolean(l, 2)));
   else if (lua_isstring(l, 2))
      g_kexdata[name] = Rml::Variant(Rml::String(lua_tostring(l, 2)));
   if (g_kexdataModel)
      g_kexdataModel.DirtyVariable(name);
   return 0;
}

// ---- kex: the page stack -----------------------------------------------------

int kex_push_menu(lua_State *l) { PushMenu(luaL_checkstring(l, 1)); return 0; }
int kex_swap_menu(lua_State *l) { SwapMenu(luaL_checkstring(l, 1)); return 0; }
int kex_pop_menu(lua_State *) { PopMenu(); return 0; }
int kex_open_dialog(lua_State *l) { OpenDialog(luaL_checkstring(l, 1)); return 0; }
int kex_close_dialog(lua_State *) { CloseDialog(); return 0; }
int kex_swap_dialog(lua_State *l)
{
   const std::string rml = luaL_checkstring(l, 1);
   CloseDialog();
   OpenDialog(rml.c_str());
   return 0;
}
int kex_get_document_path(lua_State *l) { lua_pushstring(l, TopPath()); return 1; }
int kex_get_document_stack_depth(lua_State *l) { lua_pushinteger(l, MenuDepth()); return 1; }
int kex_get_document_from_top(lua_State *l)
{
   const int n = int(luaL_optinteger(l, 1, 0));
   int seen = 0;
   for (auto it = g_pages.rbegin(); it != g_pages.rend(); ++it)
      if (seen++ == n) {
         // (as theirs: a table, its document in .document)
         lua_newtable(l);
         Rml::Lua::LuaType<Rml::Element>::push(l, it->doc, false);
         lua_setfield(l, -2, "document");
         return 1;
      }
   lua_pushnil(l);
   return 1;
}
int kex_cvar_get(lua_State *l)
{
   const char *name = luaL_checkstring(l, 1);
   if (!strcmp(name, "developer"))
      lua_pushinteger(l, 0);
   else
      lua_pushnil(l);
   return 1;
}
// kex.animate(element, property, value, seconds): their credits' roll
int kex_animate(lua_State *l)
{
   Rml::Element *e = Rml::Lua::LuaType<Rml::Element>::check(l, 1);
   const char *name = luaL_checkstring(l, 2), *value = luaL_checkstring(l, 3);
   const double seconds = luaL_optnumber(l, 4, 1.0);
   if (!e)
      return 0;
   Rml::PropertyDictionary d;
   if (!Rml::StyleSheetSpecification::ParsePropertyDeclaration(d, name, value))
      return 0;
   for (const auto &p : d.GetProperties())
      e->Animate(Rml::StyleSheetSpecification::GetPropertyName(p.first), p.second, seconds);
   return 0;
}

int kex_reload_all_documents(lua_State *)
{
   RequestReload();
   return 0;
}

} // namespace

// ---- the public part ----------------------------------------------------------

std::string Translate(const std::string &token)
{
   if (token.empty() || token[0] != '$')
      return token;
   auto it = g_strings.find(token.substr(1));
   if (it != g_strings.end())
      return it->second;
   // (a bare $key in no section's name: the achievements' -- KEX finds it)
   if (token.find(':') == std::string::npos) {
      it = g_anySection.find(token.substr(1));
      if (it != g_anySection.end())
         return it->second;
   }
   return token;
}

std::string Clean(const std::string &path)
{
   std::string p = path;
   const size_t q = p.find('?');
   if (q != std::string::npos)
      p.erase(q);
   std::replace(p.begin(), p.end(), '\\', '/');
   while (!p.empty() && p[0] == '/')
      p.erase(0, 1);
   return p;
}

std::string DiskFile(const std::string &path)
{
   const std::string rel = Clean(path);
   if (rel.empty() || rel.find("..") != std::string::npos)
      return "";
   if (exists(g_root + "/" + rel))
      return g_root + "/" + rel;
   open_source();
   if (!g_source.empty() && exists(g_source + "/" + rel))
      return g_source + "/" + rel;
   return "";
}

bool ReadData(const std::string &path, std::string &out)
{
   const std::string rel = Clean(path);
   if (virtual_file(rel, out))
      return true;
   const std::string disk = DiskFile(rel);
   if (!disk.empty()) {
      struct stat st;
      if (stat(disk.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
         out = read_all(disk);
         return true;
      }
   }
   open_source();
   for (const auto &k : g_kpfs)
      if (k->Read(rel, out))
         return true;
   return false;
}

SoftwareRenderer &Renderer() { return g_renderer; }

// the files in a folder of the Remastered's (the menus' folder, its own, its
// archives), each once, by its path as ReadData takes it
void ListMenuFiles(const char *dir, void (*each)(const char *path, void *context), void *context)
{
   if (!dir || !each)
      return;
   std::string d = Clean(dir);
   while (!d.empty() && d.back() == '/')
      d.pop_back();
   std::string lower = d + "/";
   std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
   StrSet seen;
   auto take = [&](const std::string &name) {
      std::string key = name;
      std::transform(key.begin(), key.end(), key.begin(), ::tolower);
      if (seen.insert(key).second)
         each((d + "/" + name).c_str(), context);
   };
   open_source();
   for (const std::string &root : {g_root, g_source}) {
      if (root.empty())
         continue;
      if (DIR *dh = opendir((root + "/" + d).c_str())) {
         while (dirent *e = readdir(dh))
            if (e->d_name[0] != '.')
               take(e->d_name);
         closedir(dh);
      }
   }
   for (const auto &k : g_kpfs)
      k->Each([&](const std::string &name) {
         if (name.compare(0, lower.size(), lower) == 0 && name.find('/', lower.size()) == std::string::npos &&
             name.size() > lower.size())
            take(name.substr(lower.size()));
      });
}

// (a test run: where something is on the page shown, as fractions of the
// picture -- its text, or #its id -- testdriver.h's "clicktext")
namespace {
std::string plain_text(Rml::Element *e)
{
   std::string rml = e->GetInnerRML(), out;
   bool tag = false;
   for (char c : rml) {
      if (c == '<')
         tag = true;
      else if (c == '>')
         tag = false;
      else if (!tag)
         out += char(tolower((unsigned char)c));
   }
   const size_t a = out.find_first_not_of(" \t\r\n"), b = out.find_last_not_of(" \t\r\n");
   return a == std::string::npos ? "" : out.substr(a, b - a + 1);
}

Rml::Element *find_in(Rml::Element *e, const std::string &want, bool byId)
{
   if (!e || !e->IsVisible())
      return nullptr;
   // (the deepest, then the first in the page: a button's own text, not its frame's)
   for (int i = 0; i < e->GetNumChildren(); ++i)
      if (Rml::Element *hit = find_in(e->GetChild(i), want, byId))
         return hit;
   if (byId ? e->GetId() == want : plain_text(e) == want)
      return e;
   return nullptr;
}
} // namespace

bool TestFindElement(const char *what, float *fx, float *fy)
{
   if (!g_ready || !what || !*what || g_pages.empty())
      return false;
   const bool byId = what[0] == '#';
   std::string want = byId ? what + 1 : what;
   if (!byId)
      for (char &c : want)
         c = c == '_' ? ' ' : char(tolower((unsigned char)c));
   for (auto it = g_pages.rbegin(); it != g_pages.rend(); ++it) {
      Rml::Element *hit = find_in(it->doc, want, byId);
      if (!hit)
         continue;
      const Rml::Vector2f at = hit->GetAbsoluteOffset(Rml::BoxArea::Border);
      const Rml::Vector2f size = hit->GetBox().GetSize(Rml::BoxArea::Border);
      const Rml::Vector2i dims = g_context->GetDimensions();
      if (dims.x <= 0 || dims.y <= 0)
         return false;
      *fx = (at.x + size.x / 2) / dims.x;
      *fy = (at.y + size.y / 2) / dims.y;
      return true;
   }
   return false;
}


bool Ready() { return g_ready; }

void SetAudioVolumes(float music, float sound) { AudioVolumes(music, sound); }

void SetPortOptions(const char *title, PortRowCount count, PortRowText label, PortRowText value,
                    PortRowChange change)
{
   g_portTitle = title ? title : "Thief RT";
   g_portCount = count;
   g_portLabel = label;
   g_portValue = value;
   g_portChange = change;
}

int PortRows() { return g_portCount ? g_portCount() : 0; }
static bool g_reload = false;
void RequestReload() { g_reload = true; }

static std::string g_language = "english";
const char *Language() { return g_language.c_str(); }
// (their pages' fonts for Japanese and Chinese: common.rcss's lang- themes)
static void language_themes()
{
   if (!g_context)
      return;
   g_context->ActivateTheme("lang-ja", g_language == "japanese");
   g_context->ActivateTheme("lang-zh-Hans", g_language == "chinese_hans");
   g_context->ActivateTheme("lang-zh-Hant", g_language == "chinese_hant");
}

void SetLanguage(const char *language)
{
   if (!language || !*language || g_language == language)
      return;
   StrMap<std::string> keep, keepAny;
   keep.swap(g_strings);
   keepAny.swap(g_anySection);
   load_strings(g_root + "/localization/loc_" + language + ".txt");
   if (g_strings.empty()) {
      g_strings.swap(keep);
      g_anySection.swap(keepAny);
      return;
   }
   g_language = language;
   language_themes();
   RequestReload();
}
const char *PortValue(int row) { return g_portValue ? g_portValue(row) : ""; }
void PortChange(int row, int dir)
{
   if (g_portChange)
      g_portChange(row, dir);
}
const char *Root() { return g_root.c_str(); }
Rml::Context *Context() { return g_context; }
lua_State *Lua() { return g_ready ? L() : nullptr; }

void RegisterGlobal(const char *table)
{
   ensure_table(table);
}

void Register(const char *table, const char *name, int (*fn)(lua_State *))
{
   ensure_table(table);
   lua_State *l = L();
   lua_getglobal(l, table);
   lua_pushcfunction(l, fn);
   lua_setfield(l, -2, name);
   lua_pop(l, 1);
}

bool Init(const char *rootPath, const char *languageName)
{
   const std::string root = rootPath ? rootPath : "", language = languageName ? languageName : "english";
   if (g_ready)
      return true;
   g_root = root;
   if (!exists(root + "/menu/main.rml")) {
      fprintf(stderr, "Remastered menus: %s/menu/main.rml not there - the classic menus\n", root.c_str());
      return false;
   }
   g_renderer.read = [](const std::string &src, std::string &out) { return ReadData(src, out); };
   Rml::SetSystemInterface(&g_system);
   Rml::SetFileInterface(&g_files);
   Rml::SetRenderInterface(&g_renderer);
   if (!Rml::Initialise()) {
      fprintf(stderr, "Remastered menus: RmlUi did not start\n");
      return false;
   }
   Rml::Lua::Initialise();

   load_strings(root + "/localization/loc_" + language + ".txt");
   g_language = language;
   if (g_strings.empty() && language != "english") {
      load_strings(root + "/localization/loc_english.txt");
      g_language = "english";
   }

   // the faces the style sheets name
   static const char *faces[] = {
      "fonts/Marcellus-Regular.ttf",
      "fonts/MarcellusSC-Regular.ttf",
      "fonts/AtkinsonHyperlegibleNext-VariableFont_wght.ttf",
      "fonts/AtkinsonHyperlegibleNext-Italic-VariableFont_wght.ttf",
      "fonts/AtkinsonHyperLegible-Regular.otf",
      "fonts/RobotoMono-Regular.ttf",
   };
   int loaded = 0;
   for (const char *f : faces)
      if (exists(root + "/" + f) && Rml::LoadFontFace(f, f == faces[2]))
         ++loaded;
   if (!loaded) {
      fprintf(stderr, "Remastered menus: no fonts in %s/fonts - the classic menus\n", root.c_str());
      Rml::Shutdown();
      return false;
   }

   LoadImageFile(root + "/gfx/cursor.png", g_cursor);

   RegisterWidgets();
   g_context = Rml::CreateContext("main", Rml::Vector2i(1920, 1080));
   if (!g_context) {
      Rml::Shutdown();
      return false;
   }

   // (a computer's: a keyboard and mouse)
   g_context->ActivateTheme("has-kbm", true);
   g_context->ActivateTheme("has-anymouse", true);
   language_themes();

   // kexdata, before any page: the difficulty the pages share
   g_kexdata["difficulty"] = Rml::Variant(0);
   if (Rml::DataModelConstructor c = g_context->CreateDataModel("kexdata")) {
      for (auto &kv : g_kexdata) {
         const std::string name = kv.first;
         c.BindFunc(name, [name](Rml::Variant &v) { v = g_kexdata[name]; },
                    [name](const Rml::Variant &v) { g_kexdata[name] = v; });
      }
      g_kexdataModel = c.GetModelHandle();
   }

   Register("kexdata", "bind", kexdata_bind);
   Register("kexdata", "get", kexdata_get);
   Register("kexdata", "set", kexdata_set);
   Register("kex", "push_menu", kex_push_menu);
   Register("kex", "swap_menu", kex_swap_menu);
   Register("kex", "pop_menu", kex_pop_menu);
   Register("kex", "open_dialog", kex_open_dialog);
   Register("kex", "close_dialog", kex_close_dialog);
   Register("kex", "swap_dialog", kex_swap_dialog);
   Register("kex", "get_document_path", kex_get_document_path);
   Register("kex", "get_document_stack_depth", kex_get_document_stack_depth);
   Register("kex", "get_document_from_top", kex_get_document_from_top);
   Register("kex", "cvar_get", kex_cvar_get);
   Register("kex", "reload_all_documents", kex_reload_all_documents);
   Register("kex", "animate", kex_animate);
   RegisterGlobal("thief");
   RegisterGlobal("shock2");
   // (a method KEX's RmlUi has and this one's Lua plugin hasn't: the next
   // element to take the focus -- the pages use it to focus their first)
   luaL_dostring(L(), R"(
      if Element ~= nil then
         Element.FindNextTabElement = function(self, current, forward)
            for _, sel in ipairs({"[autofocus]", "save_slot", "main_link", "sim_button", "dialog_link",
                                  "mission_start", "option_item", "menu_action"}) do
               local e = self:QuerySelector(sel)
               if e ~= nil then
                  return e
               end
            end
            return nil
         end
         -- (KEX's own keys for a game pad's buttons, which the pages listen
         -- for: here keys no keyboard has, F13 on -- PadButton sends them)
         if rmlui ~= nil and rmlui.key_identifier ~= nil and rmlui.key_identifier.F13 ~= nil then
            local f = rmlui.key_identifier.F13
            for i, n in ipairs({"JOY_FACE_UP", "JOY_FACE_LEFT", "JOY_LEFTSHOULDER", "JOY_RIGHTSHOULDER",
                                "JOY_LEFTTRIGGER", "JOY_RIGHTTRIGGER", "JOY_START", "JOY_BACK",
                                "JOY_FACE_DOWN", "JOY_FACE_RIGHT"}) do
               rmlui.key_identifier[n] = f + i - 1
            end
         end
         for _, cls in ipairs({"Document", "ElementDocument"}) do
            if _G[cls] ~= nil then
               _G[cls].FindNextTabElement = Element.FindNextTabElement
            end
         end
      end
   )");
   g_ready = true;
   fprintf(stderr, "Remastered menus: ready (%s; %zu strings, %d fonts)\n", root.c_str(), g_strings.size(), loaded);
   return true;
}

void Shutdown()
{
   if (!g_ready)
      return;
   CloseAll();
   HudShutdown();
   Rml::Shutdown();
   g_context = nullptr;
   g_ready = false;
}

namespace {

Rml::ElementDocument *load(const char *rml)
{
   std::string path = rml ? rml : "";
   if (path.rfind("menu/", 0) != 0 && path.rfind("/menu/", 0) != 0)
      path = "menu/" + path;
   if (path[0] == '/')
      path.erase(0, 1);
   Rml::ElementDocument *doc = g_context->LoadDocument(path);
   if (!doc)
      fprintf(stderr, "Remastered menus: %s did not load\n", path.c_str());
   return doc;
}

void show_top()
{
   // the top menu shown (with any dialogs over it); the ones under it hidden
   int topMenu = -1;
   for (int i = int(g_pages.size()) - 1; i >= 0; --i)
      if (!g_pages[size_t(i)].dialog) {
         topMenu = i;
         break;
      }
   for (int i = 0; i < int(g_pages.size()); ++i) {
      Page &p = g_pages[size_t(i)];
      if (i >= topMenu) {
         if (!p.doc->IsVisible())
            p.doc->Show(p.dialog ? Rml::ModalFlag::Modal : Rml::ModalFlag::None,
                        Rml::FocusFlag::Auto);
      } else if (p.doc->IsVisible())
         p.doc->Hide();
   }
   if (!g_pages.empty())
      g_pages.back().doc->PullToFront();
}

} // namespace

bool PushMenu(const char *rml)
{
   if (!g_ready)
      return false;
   if (rml && strstr(rml, "options_"))
      ThiefOptionsRefresh();   // (the settings as they are now)
   Rml::ElementDocument *doc = load(rml);
   if (!doc)
      return false;
   g_pages.push_back({doc, doc->GetSourceURL(), false});
   show_top();
   return true;
}

bool SwapMenu(const char *rml)
{
   if (!g_ready)
      return false;
   if (rml && strstr(rml, "options_"))
      ThiefOptionsRefresh();   // (the settings as they are now)
   // (the top menu, and any dialogs over it, replaced)
   while (!g_pages.empty() && g_pages.back().dialog) {
      g_pages.back().doc->Close();
      g_pages.pop_back();
   }
   if (!g_pages.empty()) {
      g_pages.back().doc->Close();
      g_pages.pop_back();
   }
   return PushMenu(rml);
}

void PopMenu()
{
   while (!g_pages.empty() && g_pages.back().dialog) {
      g_pages.back().doc->Close();
      g_pages.pop_back();
   }
   if (!g_pages.empty()) {
      g_pages.back().doc->Close();
      g_pages.pop_back();
   }
   show_top();
}

bool OpenDialog(const char *rml)
{
   if (!g_ready)
      return false;
   Rml::ElementDocument *doc = load(rml);
   if (!doc)
      return false;
   g_pages.push_back({doc, doc->GetSourceURL(), true});
   show_top();
   return true;
}

void CloseDialog()
{
   if (!g_pages.empty() && g_pages.back().dialog) {
      g_pages.back().doc->Close();
      g_pages.pop_back();
      show_top();
   }
}

void CloseAll()
{
   while (!g_pages.empty()) {
      g_pages.back().doc->Close();
      g_pages.pop_back();
   }
}

int MenuDepth()
{
   int n = 0;
   for (const Page &p : g_pages)
      n += !p.dialog;
   return n;
}

const char *TopPath()
{
   for (auto it = g_pages.rbegin(); it != g_pages.rend(); ++it)
      if (!it->dialog)
         return it->path.c_str();
   return "";
}

bool Showing()
{
   return !g_pages.empty();
}

const uint32_t *Render(int width, int height, double seconds)
{
   if (!g_ready || width <= 0 || height <= 0)
      return nullptr;
   g_time = seconds;
   if (g_reload) {
      // (the top page made again: the renderer's settings page, its rows changed)
      g_reload = false;
      const std::string top = TopPath();
      if (!top.empty())
         SwapMenu(top.c_str());
   }
   if (g_context->GetDimensions() != Rml::Vector2i(width, height))
      g_context->SetDimensions(Rml::Vector2i(width, height));
   // their pages are laid out for 1080 lines (1dp = 1px there)
   g_context->SetDensityIndependentPixelRatio(float(height) / 1080.0f);
   g_context->Update();
   g_renderer.Begin(width, height);
   g_context->Render();
   g_renderer.Finish();
   // the pointer (theirs: gfx/cursor.png), at 1080 lines' size
   if (!g_cursor.levels.empty() && g_mouseX >= 0) {
      const float k = float(height) / 1080.0f;
      const int cw = std::max(1, int(g_cursor.w * k + 0.5f)), ch = std::max(1, int(g_cursor.h * k + 0.5f));
      uint32_t *fb = const_cast<uint32_t *>(g_renderer.Pixels());
      for (int y = 0; y < ch; ++y) {
         const int py = g_mouseY + y;
         if (py < 0 || py >= height)
            continue;
         for (int x = 0; x < cw; ++x) {
            const int px = g_mouseX + x;
            if (px < 0 || px >= width)
               continue;
            const uint32_t c = g_cursor.levels[0][size_t(std::min(g_cursor.h - 1, int(y / k))) * g_cursor.w +
                                                   size_t(std::min(g_cursor.w - 1, int(x / k)))];
            const unsigned a = c >> 24;
            if (!a)
               continue;
            uint32_t &d = fb[size_t(py) * width + px];
            unsigned out = 0;
            for (int i = 0; i < 4; ++i) {
               const unsigned sc = (c >> (i * 8)) & 0xff, dc = (d >> (i * 8)) & 0xff;
               out |= std::min(255u, sc + dc * (255 - a) / 255) << (i * 8);
            }
            d = out;
         }
      }
   }
   return g_renderer.Pixels();
}

void MousePosition(int &x, int &y)
{
   x = g_mouseX;
   y = g_mouseY;
}

void MouseMove(int x, int y, int modifiers)
{
   g_mouseX = x;
   g_mouseY = y;
   if (g_ready)
      g_context->ProcessMouseMove(x, y, modifiers);
}

void MouseButton(int button, bool down, int modifiers)
{
   if (!g_ready)
      return;
   if (down)
      g_context->ProcessMouseButtonDown(button, modifiers);
   else
      g_context->ProcessMouseButtonUp(button, modifiers);
}

void MouseWheel(float dy, int modifiers)
{
   if (g_ready)
      g_context->ProcessMouseWheel(Rml::Vector2f(0.0f, dy), modifiers);
}

namespace {

// SDL scancodes (USB usage codes) to RmlUi's keys
Rml::Input::KeyIdentifier key_of(int sc)
{
   using namespace Rml::Input;
   if (sc >= 4 && sc <= 29)
      return KeyIdentifier(KI_A + (sc - 4));
   if (sc >= 30 && sc <= 38)
      return KeyIdentifier(KI_1 + (sc - 30));
   if (sc == 39)
      return KI_0;
   if (sc >= 58 && sc <= 69)
      return KeyIdentifier(KI_F1 + (sc - 58));
   switch (sc) {
      case 40: return KI_RETURN;
      case 41: return KI_ESCAPE;
      case 42: return KI_BACK;
      case 43: return KI_TAB;
      case 44: return KI_SPACE;
      case 73: return KI_INSERT;
      case 74: return KI_HOME;
      case 75: return KI_PRIOR;
      case 76: return KI_DELETE;
      case 77: return KI_END;
      case 78: return KI_NEXT;
      case 79: return KI_RIGHT;
      case 80: return KI_LEFT;
      case 81: return KI_DOWN;
      case 82: return KI_UP;
      case 88: return KI_NUMPADENTER;
      default: return KI_UNKNOWN;
   }
}

} // namespace

bool Key(int sdlScancode, bool down, int modifiers)
{
   if (!g_ready)
      return false;
   const Rml::Input::KeyIdentifier k = key_of(sdlScancode);
   if (k == Rml::Input::KI_UNKNOWN)
      return false;
   // (a note being written on the map has the keys)
   if (down && MapNoteKey(k, (modifiers & Rml::Input::KM_SHIFT) != 0))
      return true;
   bool propagated;
   if (down) {
      propagated = g_context->ProcessKeyDown(k, modifiers);
      if (k == Rml::Input::KI_RETURN || k == Rml::Input::KI_NUMPADENTER) {
         g_context->ProcessTextInput('\n');
         // (KEX: Return presses what has the focus)
         Rml::Element *f = g_context->GetFocusElement();
         if (propagated && f && f->GetTagName() != "body" && f->GetTagName() != "input")
            f->Click();
      }
      // (KEX: Escape presses the page's "go back" -- the element marked
      // kex-goback -- if the page did not take it itself)
      if (propagated && k == Rml::Input::KI_ESCAPE && !g_pages.empty()) {
         Rml::ElementList back;
         g_pages.back().doc->QuerySelectorAll(back, "[kex-goback]");
         bool done = false;
         for (Rml::Element *e : back)
            if (e->IsVisible(true)) {
               e->Click();
               done = true;
               break;
            }
         // (a dialog without one: Escape closes it)
         if (!done && g_pages.back().dialog)
            CloseDialog();
      }
   } else
      propagated = g_context->ProcessKeyUp(k, modifiers);
   return !propagated;
}

void PadButton(const char *kexName, bool down)
{
   if (!g_ready || !kexName)
      return;
   static const char *const kNames[] = {"face_up", "face_left", "leftshoulder", "rightshoulder", "lefttrigger",
                                        "righttrigger", "start", "back", "face_down", "face_right"};
   int index = -1;
   for (int i = 0; i < int(sizeof(kNames) / sizeof(kNames[0])); ++i)
      if (!strcmp(kNames[i], kexName))
         index = i;
   if (index < 0)
      return;
   const Rml::Input::KeyIdentifier k = Rml::Input::KeyIdentifier(Rml::Input::KI_F13 + index);
   if (!down) {
      g_context->ProcessKeyUp(k, 0);
      return;
   }
   // (the page's button for it: the one with kex-button="face_up" and so on)
   if (!g_pages.empty()) {
      Rml::ElementList marked;
      g_pages.back().doc->QuerySelectorAll(marked, std::string("[kex-button=\"") + kexName + "\"]");
      for (Rml::Element *e : marked)
         if (e->IsVisible(true)) {
            e->Click();
            return;
         }
   }
   // (on the map: X writes a note where the pointer is, Y takes one away)
   if ((!strcmp(kexName, "face_left") && MapNotePad(false)) || (!strcmp(kexName, "face_up") && MapNotePad(true)))
      return;
   g_context->ProcessKeyDown(k, 0);
}

void Text(const char *utf8)
{
   if (g_ready && utf8)
      g_context->ProcessTextInput(Rml::String(utf8));
}

} // namespace kexui
