// The Remastered pages' data models (thief_missel, thief_save, kex_user) and
// the parts of their thief.* calls that are the menus' own business (which
// mission is picked on the new game page). What needs the game is registered
// by it (src/dark/drkkexui.cpp).
#include "kexui.h"
#include "kexui_internal.h"

#include <RmlUi/Core.h>
extern "C" {
#include <lauxlib.h>
#include <lua.h>
}

#include <algorithm>
#include <cmath>
#include <dirent.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <string>
#include <vector>

namespace kexui {

std::string Translate(const std::string &token);   // (kexui.cpp)

namespace {

// thief_missel: the missions a new game can start at
struct sMission
{
   int mission = 0;
   Rml::String title, mission_sprite;
   bool has_score = false, detected = false;
   int starting_loot = 0, time = 0, total_loot = 0, money_spent = 0, kills = 0, knockouts = 0;
   int damage_dealt = 0, damage_taken = 0, lock_pick = 0, pick_pocket = 0, aerials = 0, mission_loot = 0;
};
std::vector<sMission> g_campaign;     // all of them, in the campaign's order
std::vector<sMission> g_missions;     // the ones shown (revealed)
int g_selected = -1;   // (-1: not chosen yet)
Rml::DataModelHandle g_misselModel;

// thief_save: saved games
struct sSaveSlot
{
   int slot = 0;
   bool exists = false, quick_slot = false, usable = true;
   Rml::String mission;
   int sim_time = 0, timestamp = 0, difficulty = 0;
   int camp_time = 0, camp_loot = 0, camp_money_spent = 0, camp_kills = 0, camp_knockouts = 0;
   int camp_damage_dealt = 0, camp_damage_taken = 0, camp_lock_pick = 0, camp_pick_pocket = 0, camp_aerials = 0;
};
std::vector<sSaveSlot> g_slots;
int g_recentIndex = -1;
int g_index = 0;   // the slot a dialog is about
Rml::DataModelHandle g_saveModel;

// thief_goals: the mission's objectives
struct sGoal
{
   Rml::String desc, fiction;
   int state = 0;
};
std::vector<sGoal> g_goals;
struct sStat
{
   int value = 0;
};
std::vector<sStat> g_stats(32);   // (never fewer than the page reads)
Rml::String g_goalTitle;
int g_goalDifficulty = 0;
bool g_goalComplete = false;
Rml::DataModelHandle g_goalsModel;

// kex_user: the player (a console account's, in KEX)
struct sUser
{
   Rml::String name = "Garrett";
   Rml::String image_url = "user:0";
} g_user;

// sim_time: milliseconds as h:mm:ss
Rml::Variant sim_time(const Rml::VariantList &args)
{
   const int ms = args.empty() ? 0 : args[0].Get<int>();
   const int s = ms / 1000;
   char buf[32];
   if (s >= 3600)
      snprintf(buf, sizeof(buf), "%d:%02d:%02d", s / 3600, (s / 60) % 60, s % 60);
   else
      snprintf(buf, sizeof(buf), "%d:%02d", s / 60, s % 60);
   return Rml::Variant(Rml::String(buf));
}

// timestamp: seconds since 1970 as a date and time
Rml::Variant timestamp(const Rml::VariantList &args)
{
   const time_t t = time_t(args.empty() ? 0 : args[0].Get<int>());
   char buf[64];
   struct tm tmv;
   localtime_r(&t, &tmv);
   strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tmv);
   return Rml::Variant(Rml::String(buf));
}

void dirty_missel(const char *what = nullptr)
{
   if (!g_misselModel)
      return;
   if (what)
      g_misselModel.DirtyVariable(what);
   else
      g_misselModel.DirtyAllVariables();
}

int missel_load_file(lua_State *) { return 0; }

int missel_refresh(lua_State *)
{
   // (no best scores kept yet: every mission shows "no data")
   g_missions.clear();
   dirty_missel();
   return 0;
}

void push_missions(lua_State *l, size_t count)
{
   lua_newtable(l);
   int n = 0;
   for (size_t i = 0; i < g_campaign.size() && i < count; ++i) {
      lua_pushinteger(l, g_campaign[i].mission);
      lua_rawseti(l, -2, ++n);
   }
}

// Thief Gold's campaign starts with the training (mission 1): it and the
// first mission are open, the first mission chosen. A fan campaign (The
// Tarnished Mirror: 21 to 24) starts with its first.
bool campaign_has_training() { return !g_campaign.empty() && g_campaign[0].mission == 1; }

int missel_starting_missions(lua_State *l)
{
   push_missions(l, getenv("THIEF_ALL_MISSIONS") ? g_campaign.size() : campaign_has_training() ? 2 : 1);
   return 1;
}

int missel_all_missions(lua_State *l)
{
   push_missions(l, g_campaign.size());
   return 1;
}

int missel_reveal(lua_State *l)
{
   const int miss = int(luaL_checkinteger(l, 1));
   for (const sMission &m : g_missions)
      if (m.mission == miss)
         return 0;
   for (const sMission &m : g_campaign)
      if (m.mission == miss) {
         g_missions.push_back(m);
         break;
      }
   dirty_missel("missions");
   return 0;
}

int missel_check_selected(lua_State *)
{
   // (the first real mission, not the training, to start with)
   if (g_selected < 0 || g_selected >= int(g_missions.size()))
      g_selected = g_missions.size() > 1 && campaign_has_training() ? 1 : 0;
   dirty_missel("selected");
   return 0;
}

int missel_get_selected(lua_State *l)
{
   lua_pushinteger(l, g_selected);
   return 1;
}

int missel_set_selected(lua_State *l)
{
   g_selected = int(luaL_checkinteger(l, 1));
   if (g_selected < 0 || g_selected >= int(g_missions.size()))
      g_selected = 0;
   dirty_missel("selected");
   return 0;
}

int missel_len_selected(lua_State *l)
{
   lua_pushinteger(l, int(g_missions.size()));
   return 1;
}

int missel_idx_to_miss(lua_State *l)
{
   const int i = int(luaL_checkinteger(l, 1));
   lua_pushinteger(l, i >= 0 && i < int(g_missions.size()) ? g_missions[size_t(i)].mission : 0);
   return 1;
}

int missel_clear_stats(lua_State *) { return 0; }

int set_selected_slot(lua_State *l)
{
   g_index = int(luaL_checkinteger(l, 1));
   if (g_saveModel)
      g_saveModel.DirtyVariable("index");
   return 0;
}

int get_selected_slot(lua_State *l)
{
   lua_pushinteger(l, g_index);
   return 1;
}

int kexdata_difficulty()
{
   lua_State *l = Lua();
   if (!l)
      return 0;
   lua_getglobal(l, "kexdata");
   lua_getfield(l, -1, "get");
   lua_pushstring(l, "difficulty");
   int d = 0;
   if (lua_pcall(l, 1, 1, 0) == 0)
      d = int(lua_tointeger(l, -1));
   lua_pop(l, 2);
   return d;
}


// ---- thief_options: the option pages' values, the game's own ----------------

// Every value their option pages bind (data-value, and those in expressions).
const char *const kOptionNames[] = {
   // game
   "g_language", "snd_voice_language", "thiefee", "t1rsfx", "fov", "bob_factor", "reticule_enabled",
   "climb_touch", "auto_search", "bow_zoom", "goal_notify", "auto_equip", "inv_item_timeout",
   // controls
   "mouse_sensitivity", "mouse_sensitivity_y_scale", "mouse_invert", "joystick_sensitivity_x",
   "joystick_sensitivity_y", "joystick_smoothing", "joystick_invert_turn", "joystick_invert_look",
   "joystick_deadzone_left", "joystick_deadzone_right", "joystick_swapsticks", "g_vibration",
   "g_vibrationVolume", "joystick_gyro_enable", "joystick_gyro_turnstyle", "joystick_gyro_invertlook",
   "nx_joycon_gyro_mode",
   // video
   "antialiasing", "postprocess", "ambient_occlusion", "gamma", "fogging", "render_weather", "enhanced_sky",
   "selected_display", "selected_mode", "selected_refresh", "selected_windowmode", "selected_rhi",
   "selected_vsync",
   // audio
   "snd_mastervolume", "snd_volume", "snd_ambientvolume", "snd_movievolume", "snd_driver", "snd_speaker_mode",
   "snd_kex_hrtf", "rml_reverb", "snd_kex_reverbcrossfade", "enable_subtitles", "enable_nonverbal",
   "enable_sub_bark", "enable_sub_info", "cc_enable", "g_muteOnFocusLost",
   // the port's own (the Video page: kexui.cpp's)
   "window_mode", "renderer",
};
StrMap<std::string> g_options;
OptionGet g_optionGet = nullptr;
OptionSet g_optionSet = nullptr;
Rml::DataModelHandle g_optionsModel;

// A value as the pages' expressions want it: a number if it is one.
Rml::Variant option_variant(const std::string &v)
{
   char *end = nullptr;
   const double d = strtod(v.c_str(), &end);
   if (!v.empty() && end && !*end) {
      if (std::fabs(d - std::round(d)) < 1e-9 && std::fabs(d) < 1e9)
         return Rml::Variant(int(std::lround(d)));
      return Rml::Variant(float(d));
   }
   return Rml::Variant(Rml::String(v));
}

Rml::Variant abs_transform(const Rml::VariantList &args)
{
   return Rml::Variant(args.empty() ? 0.0f : std::fabs(args[0].Get<float>()));
}

// ---- the extras' pages: achievements (all locked: none are kept here), and
// empty vault, campaigns (for now) -------------------------------------------

struct sAch
{
   Rml::String title, desc, string_id, locked_path, unlocked_path;
   bool unlocked = false, hidden = false;
};
std::vector<sAch> g_achs;
sAch g_selectedAch;
Rml::DataModelHandle g_achModel;

// the menus' languages: localization/loc_<id>.txt, named in their own
struct sLang
{
   Rml::String id, name;
};
std::vector<sLang> g_languages;

void find_languages()
{
   static const struct { const char *id, *name; } kNames[] = {
      {"english", "English"}, {"french", "Français"}, {"german", "Deutsch"}, {"italian", "Italiano"},
      {"spanish", "Español"}, {"polish", "Polski"}, {"russian", "Русский"}, {"japanese", "日本語"},
      {"korean", "한국어"}, {"czech", "Čeština"}, {"portuguese", "Português"}, {"brazilian", "Português (Brasil)"},
      {"schinese", "简体中文"}, {"tchinese", "繁體中文"}, {"turkish", "Türkçe"}, {"ukrainian", "Українська"},
      {"hungarian", "Magyar"}, {"latam", "Español (Latinoamérica)"}, {"chinese_hans", "简体中文"},
      {"chinese_hant", "繁體中文"},
   };
   g_languages.clear();
   if (!Root())
      return;
   if (DIR *d = opendir((std::string(Root()) + "/localization").c_str())) {
      while (dirent *e = readdir(d)) {
         std::string f = e->d_name;
         if (f.rfind("loc_", 0) != 0 || f.size() < 9 || f.substr(f.size() - 4) != ".txt")
            continue;
         sLang l;
         l.id = f.substr(4, f.size() - 8);
         l.name = l.id;
         if (!l.name.empty())
            l.name[0] = char(toupper((unsigned char)l.name[0]));
         for (const auto &k : kNames)
            if (l.id == k.id)
               l.name = k.name;
         g_languages.push_back(l);
      }
      closedir(d);
   }
   std::sort(g_languages.begin(), g_languages.end(),
             [](const sLang &a, const sLang &b) {
                // (English first; a strict order -- one that called English
                // "before" itself broke std::sort, and the heap with it)
                if (a.id == b.id)
                   return false;
                if (a.id == "english" || b.id == "english")
                   return a.id == "english";
                return a.id < b.id;
             });
}

struct sNamed
{
   Rml::String name, title, displayName, description, image_url, src_small, src_medium, extract_progress;
   bool extract_visible = false;
   int data_ptr = 0;
};
std::vector<sNamed> g_noItems;
sNamed g_noItem;
// the Mods page (Extras): the mods folder's, those in the game's mod_path
struct sMod
{
   Rml::String name, displayName, title, author, version, description, image_url;
   bool is_installed = false, is_enabled = false, enabled = false;
};
std::vector<sMod> g_installedMods, g_availableMods;
sMod g_selectedMod;
Rml::String g_selectedModName;
Rml::DataModelHandle g_modsModel, g_selModModel;

void pick_mod(const std::string &name)
{
   g_selectedMod = sMod();
   g_selectedModName = "";
   for (auto *list : {&g_installedMods, &g_availableMods})
      for (const sMod &m : *list)
         if (m.name == name || (name.empty() && g_selectedModName.empty())) {
            g_selectedMod = m;
            g_selectedModName = m.name;
         }
   if (g_modsModel)
      g_modsModel.DirtyAllVariables();
   if (g_selModModel)
      g_selModModel.DirtyAllVariables();
}

int mods_select(lua_State *L)
{
   pick_mod(luaL_optstring(L, 1, ""));
   return 0;
}

int mods_get_selected(lua_State *L)
{
   lua_pushstring(L, g_selectedModName.c_str());
   return 1;
}

int mods_autofocus(lua_State *)
{
   // the chosen mod's line, or the first
   Rml::ElementDocument *doc = nullptr;
   if (Rml::Element *f = Context()->GetFocusElement())
      doc = f->GetOwnerDocument();
   if (!doc)
      return 0;
   Rml::ElementList items;
   doc->GetElementsByTagName(items, "mods_item");
   Rml::Element *pick = nullptr;
   for (Rml::Element *e : items) {
      if (!pick)
         pick = e;
      if (e->GetAttribute<Rml::String>("modname", "") == g_selectedModName) {
         pick = e;
         break;
      }
   }
   if (pick)
      pick->Focus();
   return 0;
}

std::vector<sNamed> g_campaigns;
sNamed g_selectedCampaign;
Rml::DataModelHandle g_campaignsModel;

int select_campaign(lua_State *L)
{
   const char *name = luaL_optstring(L, 1, "");
   for (const sNamed &c : g_campaigns)
      if (c.name == name)
         g_selectedCampaign = c;
   if (g_campaignsModel)
      g_campaignsModel.DirtyAllVariables();
   return 0;
}
int g_zero = 0;
Rml::String g_noText;

// achievements.json: {"achievements": [{"string_id", "ordinal", "title", "description", "dark_hidden"}]}
void load_achievements()
{
   FILE *f = fopen(Root() ? (std::string(Root()) + "/achievements.json").c_str() : "", "rb");
   if (!f)
      return;
   std::string text;
   char buf[8192];
   size_t n;
   while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
      text.append(buf, n);
   fclose(f);
   auto field = [](const std::string &obj, const char *key) {
      const std::string k = std::string("\"") + key + "\"";
      size_t p = obj.find(k);
      if (p == std::string::npos)
         return std::string();
      p = obj.find(':', p + k.size());
      if (p == std::string::npos)
         return std::string();
      ++p;
      while (p < obj.size() && isspace((unsigned char)obj[p]))
         ++p;
      if (p < obj.size() && obj[p] == '"') {
         const size_t e = obj.find('"', p + 1);
         return obj.substr(p + 1, e - p - 1);
      }
      size_t e = p;
      while (e < obj.size() && obj[e] != ',' && obj[e] != '}' && !isspace((unsigned char)obj[e]))
         ++e;
      return obj.substr(p, e - p);
   };
   size_t at = text.find('[');
   while (at != std::string::npos) {
      const size_t b = text.find('{', at);
      if (b == std::string::npos)
         break;
      const size_t e = text.find('}', b);
      if (e == std::string::npos)
         break;
      const std::string obj = text.substr(b, e - b + 1);
      sAch a;
      a.string_id = field(obj, "string_id");
      a.title = Translate(field(obj, "title"));
      a.desc = Translate(field(obj, "description"));
      a.hidden = field(obj, "dark_hidden") == "true";
      const int ordinal = atoi(field(obj, "ordinal").c_str());
      char icon[64];
      snprintf(icon, sizeof(icon), "/gfx/ach/A%02d.dds", ordinal + 1);
      a.unlocked_path = icon;
      snprintf(icon, sizeof(icon), "/gfx/ach/A%02db.dds", ordinal + 1);
      a.locked_path = icon;
      g_achs.push_back(a);
      at = e + 1;
   }
   if (!g_achs.empty())
      g_selectedAch = g_achs[0];
}

int ach_select(lua_State *l)
{
   const char *id = luaL_optstring(l, 1, "");
   for (const sAch &a : g_achs)
      if (a.string_id == id)
         g_selectedAch = a;
   if (g_achModel)
      g_achModel.DirtyVariable("selected_ach");
   return 0;
}

int nothing(lua_State *) { return 0; }

template <typename T>
void register_named(Rml::DataModelConstructor &c)
{
   // (the types are the context's, shared by its models: once)
   static bool done = false;
   if (done)
      return;
   done = true;
   if (auto s = c.RegisterStruct<sNamed>()) {
      s.RegisterMember("name", &sNamed::name);
      s.RegisterMember("title", &sNamed::title);
      s.RegisterMember("displayName", &sNamed::displayName);
      s.RegisterMember("description", &sNamed::description);
      s.RegisterMember("image_url", &sNamed::image_url);
      s.RegisterMember("src_small", &sNamed::src_small);
      s.RegisterMember("src_medium", &sNamed::src_medium);
      s.RegisterMember("extract_progress", &sNamed::extract_progress);
      s.RegisterMember("extract_visible", &sNamed::extract_visible);
      s.RegisterMember("data_ptr", &sNamed::data_ptr);
   }
   c.RegisterArray<std::vector<sNamed>>();
}

// ---- the map's pages (thief_map; the picture: kexui_movie.cpp) ---------------

int g_mapPage = 0, g_mapMax = 0;
Rml::DataModelHandle g_mapModel;

void placeholder_models(Rml::Context *ctx)
{
   load_achievements();
   if (Rml::DataModelConstructor c = ctx->CreateDataModel("kex-achievements")) {
      if (auto s = c.RegisterStruct<sAch>()) {
         s.RegisterMember("title", &sAch::title);
         s.RegisterMember("desc", &sAch::desc);
         s.RegisterMember("string_id", &sAch::string_id);
         s.RegisterMember("locked_path", &sAch::locked_path);
         s.RegisterMember("unlocked_path", &sAch::unlocked_path);
         s.RegisterMember("unlocked", &sAch::unlocked);
         s.RegisterMember("hidden", &sAch::hidden);
      }
      c.RegisterArray<std::vector<sAch>>();
      c.Bind("achs", &g_achs);
      c.Bind("selected_ach", &g_selectedAch);
      g_achModel = c.GetModelHandle();
   }
   if (Rml::DataModelConstructor c = ctx->CreateDataModel("shock2_mods")) {
      if (auto m = c.RegisterStruct<sMod>()) {
         m.RegisterMember("name", &sMod::name);
         m.RegisterMember("displayName", &sMod::displayName);
         m.RegisterMember("title", &sMod::title);
         m.RegisterMember("author", &sMod::author);
         m.RegisterMember("version", &sMod::version);
         m.RegisterMember("description", &sMod::description);
         m.RegisterMember("image_url", &sMod::image_url);
         m.RegisterMember("is_installed", &sMod::is_installed);
         m.RegisterMember("is_enabled", &sMod::is_enabled);
         m.RegisterMember("enabled", &sMod::enabled);
      }
      c.RegisterArray<std::vector<sMod>>();
      c.Bind("installed_mods", &g_installedMods);
      c.Bind("available_mods", &g_availableMods);
      c.Bind("selected_name", &g_selectedModName);
      g_modsModel = c.GetModelHandle();
   }
   if (Rml::DataModelConstructor c = ctx->CreateDataModel("shock2_selected_mod")) {
      c.Bind("selected_mod", &g_selectedMod);
      g_selModModel = c.GetModelHandle();
   }
   Register("shock2", "mods_select", mods_select);
   Register("shock2", "mods_get_selected", mods_get_selected);
   Register("shock2", "mods_autofocus", mods_autofocus);
   Register("shock2", "mods_refresh_buttons", nothing);
   if (Rml::DataModelConstructor c = ctx->CreateDataModel("campaigns")) {
      register_named<sNamed>(c);
      c.Bind("available_campaigns", &g_campaigns);
      c.Bind("selected_campaign", &g_selectedCampaign);
      g_campaignsModel = c.GetModelHandle();
   }
   VaultRegister();
   if (Rml::DataModelConstructor c = ctx->CreateDataModel("thief_map")) {
      c.Bind("current_page", &g_mapPage);
      c.Bind("max_page", &g_mapMax);
      c.BindFunc("page_offset", [](Rml::Variant &v) { v = 1; });
      g_mapModel = c.GetModelHandle();
   }
   RegisterBindFunctions();
   Register("kex", "ach_select", ach_select);
   Register("thief", "select_campaign", select_campaign);
   Register("thief", "cancel_extract", nothing);
   Register("kex", "ach_refresh", nothing);
}

} // namespace

void ThiefOptionsInit(OptionGet get, OptionSet set)
{
   g_optionGet = get;
   g_optionSet = set;
   ThiefOptionsRefresh();
}

void ThiefOptionsRefresh()
{
   for (const char *name : kOptionNames)
      g_options[name] = g_optionGet ? (g_optionGet(name) ? g_optionGet(name) : "") : "0";
   if (getenv("KEXUI_TRACE")) {
      std::string all;
      for (const char *name : kOptionNames)
         all += std::string(" ") + name + "=" + g_options[name];
      fprintf(stderr, "Remastered menus: options (%s, model %s, %p %zu):%s\n", g_optionGet ? "read" : "no reader",
              g_optionsModel ? "up" : "not up", (void *)&g_options, g_options.size(), all.c_str());
   }
   if (!g_options["g_language"].empty())
      SetLanguage(g_options["g_language"].c_str());
   if (g_optionsModel)
      g_optionsModel.DirtyAllVariables();
}

void ThiefSetCampaigns(int count, const char *const *ids, const char *const *titles,
                       const char *const *descriptions, const char *const *images, int selected)
{
   g_campaigns.clear();
   for (int i = 0; i < count; ++i) {
      sNamed c;
      c.name = ids[i] ? ids[i] : "";
      c.title = c.displayName = titles[i] ? titles[i] : "";
      c.description = descriptions[i] ? descriptions[i] : "";
      c.image_url = images[i] ? images[i] : "";
      g_campaigns.push_back(c);
   }
   g_selectedCampaign = selected >= 0 && selected < count ? g_campaigns[selected] : sNamed();
   if (g_campaignsModel)
      g_campaignsModel.DirtyAllVariables();
}

void ThiefSetMods(int count, const ModInfo *mods)
{
   g_installedMods.clear();
   g_availableMods.clear();
   for (int i = 0; i < count; ++i) {
      sMod m;
      m.name = mods[i].name ? mods[i].name : "";
      m.title = mods[i].title && *mods[i].title ? mods[i].title : m.name;
      m.displayName = m.title;
      m.author = mods[i].author ? mods[i].author : "";
      m.version = mods[i].version ? mods[i].version : "";
      m.description = mods[i].description ? mods[i].description : "";
      m.image_url = mods[i].image ? mods[i].image : "";
      m.is_installed = mods[i].installed != 0;
      m.is_enabled = m.enabled = mods[i].enabled != 0;
      (m.is_installed ? g_installedMods : g_availableMods).push_back(m);
   }
   bool still = false;
   for (auto *list : {&g_installedMods, &g_availableMods})
      for (const sMod &m : *list)
         still = still || m.name == g_selectedModName;
   pick_mod(still ? g_selectedModName : std::string());
}

const char *ThiefSelectedCampaign() { return g_selectedCampaign.name.c_str(); }

void ThiefSetCampaign(int count, const int *missions, const char *const *titles)
{
   g_campaign.clear();
   g_selected = -1;
   for (int i = 0; i < count; ++i) {
      sMission m;
      m.mission = missions[i];
      m.title = titles && titles[i] ? titles[i] : "";
      char sprite[16];
      snprintf(sprite, sizeof(sprite), "miss%d", missions[i]);
      m.mission_sprite = sprite;
      g_campaign.push_back(m);
   }
}

void ThiefSetSaves(int count, const int *slots, const int *exists, const char *const *missions,
                   const int *simTimes, const int *timestamps, const int *difficulties, int recent,
                   const ThiefSaveStats *stats)
{
   g_slots.clear();
   for (int i = 0; i < count; ++i) {
      sSaveSlot s;
      s.slot = slots[i];
      s.exists = exists[i] != 0;
      s.quick_slot = slots[i] == 15;
      s.usable = true;
      s.mission = missions && missions[i] ? missions[i] : "";
      s.sim_time = simTimes ? simTimes[i] : 0;
      s.timestamp = timestamps ? timestamps[i] : 0;
      // (an empty slot shows no difficulty)
      s.difficulty = !s.exists ? -1 : difficulties ? difficulties[i] : 0;
      if (stats && s.exists) {
         const ThiefSaveStats &t = stats[i];
         s.camp_time = t.time;
         s.camp_loot = t.loot;
         s.camp_money_spent = t.spent;
         s.camp_kills = t.kills;
         s.camp_knockouts = t.knockouts;
         s.camp_damage_dealt = t.dealt;
         s.camp_damage_taken = t.taken;
         s.camp_lock_pick = t.lockpick;
         s.camp_pick_pocket = t.pickpocket;
         s.camp_aerials = t.aerials;
      }
      g_slots.push_back(s);
   }
   g_recentIndex = recent;
   if (g_saveModel)
      g_saveModel.DirtyAllVariables();
}

int ThiefSelectedSlot()
{
   return g_index;
}

void ThiefSetGoals(const char *title, int difficulty, int complete, int count, const char *const *descs,
                   const char *const *fictions, const int *states)
{
   g_goalTitle = title ? title : "";
   g_goalDifficulty = difficulty;
   g_goalComplete = complete != 0;
   g_goals.clear();
   for (int i = 0; i < count; ++i) {
      sGoal g;
      g.desc = descs && descs[i] ? descs[i] : "";
      g.fiction = fictions && fictions[i] ? fictions[i] : g.desc;
      g.state = states ? states[i] : 0;
      g_goals.push_back(g);
   }
   if (g_goalsModel)
      g_goalsModel.DirtyAllVariables();
}

void ThiefSetStats(int count, const int *values)
{
   g_stats.assign(size_t(count > 32 ? count : 32), sStat());
   for (int i = 0; i < count; ++i)
      g_stats[i].value = values[i];
   if (g_goalsModel)
      g_goalsModel.DirtyAllVariables();
}

// ---- the loading screen and the shop ----------------------------------------

struct sShopItem
{
   int objid = 0, container = 0, count = 0, price = 0;
   Rml::String name, desc;
};
float g_loadCurrent = 0, g_loadMax = 1;
bool g_loadWaiting = false, g_loadSavegame = false, g_skipLoadout = false, g_skipBriefing = false;
Rml::DataModelHandle g_loadingModel, g_loadoutModel;
int g_cash = 0;
std::vector<sShopItem> g_store, g_cart, g_starting;
sShopItem g_shopSel;

void loading_models(Rml::Context *ctx)
{
   if (Rml::DataModelConstructor c = ctx->CreateDataModel("thief_loading")) {
      c.Bind("show_difficulty", &g_loadWaiting);
      c.Bind("savegame", &g_loadSavegame);
      c.Bind("skip_loadout", &g_skipLoadout);
      c.Bind("skip_briefing", &g_skipBriefing);
      c.Bind("current", &g_loadCurrent);
      c.Bind("max", &g_loadMax);
      g_loadingModel = c.GetModelHandle();
   }
   if (Rml::DataModelConstructor c = ctx->CreateDataModel("thief_loadout")) {
      if (auto s = c.RegisterStruct<sShopItem>()) {
         s.RegisterMember("objid", &sShopItem::objid);
         s.RegisterMember("container", &sShopItem::container);
         s.RegisterMember("count", &sShopItem::count);
         s.RegisterMember("price", &sShopItem::price);
         s.RegisterMember("name", &sShopItem::name);
         s.RegisterMember("desc", &sShopItem::desc);
      }
      c.RegisterArray<std::vector<sShopItem>>();
      c.Bind("cash", &g_cash);
      c.Bind("storefront", &g_store);
      c.Bind("cart", &g_cart);
      c.Bind("starting", &g_starting);
      c.Bind("currently_selected_slot", &g_shopSel);
      g_loadoutModel = c.GetModelHandle();
   }
}

void ThiefSetLoading(int waiting, int savegame, int skipLoadout, int skipBriefing)
{
   g_loadWaiting = waiting != 0;
   g_loadSavegame = savegame != 0;
   g_skipLoadout = skipLoadout != 0;
   g_skipBriefing = skipBriefing != 0;
   if (g_loadingModel)
      g_loadingModel.DirtyAllVariables();
}

void ThiefSetMapPages(int current, int count)
{
   g_mapPage = current;
   g_mapMax = count > 0 ? count - 1 : 0;
   if (g_mapModel)
      g_mapModel.DirtyAllVariables();
}

void ThiefSetLoadProgress(float current, float max)
{
   g_loadCurrent = current;
   g_loadMax = max > 0 ? max : 1;
   if (g_loadingModel)
      g_loadingModel.DirtyVariable("current"), g_loadingModel.DirtyVariable("max");
}

void ThiefSetLoadout(int cash, int count, const ShopItem *items)
{
   g_cash = cash;
   g_store.clear();
   g_cart.clear();
   g_starting.clear();
   for (int i = 0; i < count; ++i) {
      sShopItem it;
      it.objid = items[i].objid;
      it.container = items[i].region;
      it.count = items[i].count;
      it.price = items[i].price;
      it.name = items[i].name ? items[i].name : "";
      (it.container == 2 ? g_store : it.container == 1 ? g_cart : g_starting).push_back(it);
   }
   if (g_loadoutModel)
      g_loadoutModel.DirtyAllVariables();
}

void ThiefSetShopSelection(int objid, const char *name, const char *description)
{
   g_shopSel = sShopItem();
   g_shopSel.objid = objid;
   g_shopSel.container = 3;
   g_shopSel.name = name ? name : "";
   g_shopSel.desc = description ? description : "";
   if (g_loadoutModel)
      g_loadoutModel.DirtyAllVariables();
}

void ThiefModelsInit()
{
   Rml::Context *ctx = Context();
   if (!ctx)
      return;
   loading_models(ctx);
   if (Rml::DataModelConstructor c = ctx->CreateDataModel("thief_missel")) {
      if (auto s = c.RegisterStruct<sMission>()) {
         s.RegisterMember("mission", &sMission::mission);
         s.RegisterMember("title", &sMission::title);
         s.RegisterMember("mission_sprite", &sMission::mission_sprite);
         s.RegisterMember("has_score", &sMission::has_score);
         s.RegisterMember("detected", &sMission::detected);
         s.RegisterMember("starting_loot", &sMission::starting_loot);
         s.RegisterMember("time", &sMission::time);
         s.RegisterMember("total_loot", &sMission::total_loot);
         s.RegisterMember("money_spent", &sMission::money_spent);
         s.RegisterMember("kills", &sMission::kills);
         s.RegisterMember("knockouts", &sMission::knockouts);
         s.RegisterMember("damage_dealt", &sMission::damage_dealt);
         s.RegisterMember("damage_taken", &sMission::damage_taken);
         s.RegisterMember("lock_pick", &sMission::lock_pick);
         s.RegisterMember("pick_pocket", &sMission::pick_pocket);
         s.RegisterMember("aerials", &sMission::aerials);
         s.RegisterMember("mission_loot", &sMission::mission_loot);
      }
      c.RegisterArray<std::vector<sMission>>();
      c.Bind("missions", &g_missions);
      c.Bind("selected", &g_selected);
      c.BindFunc("difficulty", [](Rml::Variant &v) { v = kexdata_difficulty(); });
      c.RegisterTransformFunc("sim_time", sim_time);
      g_misselModel = c.GetModelHandle();
   }
   if (Rml::DataModelConstructor c = ctx->CreateDataModel("thief_save")) {
      if (auto s = c.RegisterStruct<sSaveSlot>()) {
         s.RegisterMember("slot", &sSaveSlot::slot);
         s.RegisterMember("exists", &sSaveSlot::exists);
         s.RegisterMember("quick_slot", &sSaveSlot::quick_slot);
         s.RegisterMember("usable", &sSaveSlot::usable);
         s.RegisterMember("mission", &sSaveSlot::mission);
         s.RegisterMember("sim_time", &sSaveSlot::sim_time);
         s.RegisterMember("timestamp", &sSaveSlot::timestamp);
         s.RegisterMember("difficulty", &sSaveSlot::difficulty);
         s.RegisterMember("camp_time", &sSaveSlot::camp_time);
         s.RegisterMember("camp_loot", &sSaveSlot::camp_loot);
         s.RegisterMember("camp_money_spent", &sSaveSlot::camp_money_spent);
         s.RegisterMember("camp_kills", &sSaveSlot::camp_kills);
         s.RegisterMember("camp_knockouts", &sSaveSlot::camp_knockouts);
         s.RegisterMember("camp_damage_dealt", &sSaveSlot::camp_damage_dealt);
         s.RegisterMember("camp_damage_taken", &sSaveSlot::camp_damage_taken);
         s.RegisterMember("camp_lock_pick", &sSaveSlot::camp_lock_pick);
         s.RegisterMember("camp_pick_pocket", &sSaveSlot::camp_pick_pocket);
         s.RegisterMember("camp_aerials", &sSaveSlot::camp_aerials);
      }
      c.RegisterArray<std::vector<sSaveSlot>>();
      c.Bind("slots", &g_slots);
      c.Bind("recent_index", &g_recentIndex);
      c.Bind("index", &g_index);
      c.BindFunc("slot", [](Rml::Variant &v) { v = g_index; });
      // (transforms are the context's: sim_time is the missions model's)
      c.RegisterTransformFunc("timestamp", timestamp);
      g_saveModel = c.GetModelHandle();
   }
   if (Rml::DataModelConstructor c = ctx->CreateDataModel("thief_goals")) {
      if (auto s = c.RegisterStruct<sGoal>()) {
         s.RegisterMember("desc", &sGoal::desc);
         s.RegisterMember("fiction", &sGoal::fiction);
         s.RegisterMember("state", &sGoal::state);
      }
      c.RegisterArray<std::vector<sGoal>>();
      if (auto s = c.RegisterStruct<sStat>())
         s.RegisterMember("value", &sStat::value);
      c.RegisterArray<std::vector<sStat>>();
      c.Bind("stats", &g_stats);
      c.Bind("objectives", &g_goals);
      c.Bind("title", &g_goalTitle);
      c.Bind("difficulty", &g_goalDifficulty);
      c.Bind("complete", &g_goalComplete);
      g_goalsModel = c.GetModelHandle();
   }
   if (Rml::DataModelConstructor c = ctx->CreateDataModel("thief_options")) {
      for (const char *n : kOptionNames) {
         const std::string name = n;
         c.BindFunc(name, [name](Rml::Variant &v) {
                       v = option_variant(g_options[name]);
                       static int traced = 0;
                       if (traced < 60 && getenv("KEXUI_TRACE")) {
                          ++traced;
                          fprintf(stderr, "Remastered menus: option %s (%zu) read as '%s' (type %c, '%s') from %p (%zu)\n",
                                  name.c_str(), name.size(), g_options[name].c_str(), char(v.GetType()),
                                  v.Get<Rml::String>().c_str(), (void *)&g_options, g_options.size());
                       }
                    },
                    [name](const Rml::Variant &v) {
                       std::string text = v.Get<Rml::String>();
                       if (v.GetType() == Rml::Variant::BOOL)
                          text = v.Get<bool>() ? "1" : "0";
                       if (getenv("KEXUI_TRACE"))
                          fprintf(stderr, "Remastered menus: option %s set to '%s' (was '%s')\n", name.c_str(),
                                  text.c_str(), g_options[name].c_str());
                       g_options[name] = text;
                       if (name == "g_language")
                          SetLanguage(text.c_str());
                       if (g_optionSet)
                          g_optionSet(name.c_str(), text.c_str());
                    });
      }
      find_languages();
      if (auto l = c.RegisterStruct<sLang>()) {
         l.RegisterMember("id", &sLang::id);
         l.RegisterMember("name", &sLang::name);
      }
      c.RegisterArray<std::vector<sLang>>();
      c.Bind("languages", &g_languages);
      c.RegisterTransformFunc("abs", abs_transform);
      g_optionsModel = c.GetModelHandle();
   }
   placeholder_models(ctx);
   if (Rml::DataModelConstructor c = ctx->CreateDataModel("kex_user")) {
      if (auto s = c.RegisterStruct<sUser>()) {
         s.RegisterMember("name", &sUser::name);
         s.RegisterMember("image_url", &sUser::image_url);
      }
      c.Bind("user", &g_user);
   }

   Register("thief", "missel_load_file", missel_load_file);
   Register("thief", "missel_refresh", missel_refresh);
   Register("thief", "missel_starting_missions", missel_starting_missions);
   Register("thief", "missel_all_missions", missel_all_missions);
   Register("thief", "missel_reveal", missel_reveal);
   Register("thief", "missel_check_selected", missel_check_selected);
   Register("thief", "missel_get_selected", missel_get_selected);
   Register("thief", "missel_set_selected", missel_set_selected);
   Register("thief", "missel_len_selected", missel_len_selected);
   Register("thief", "missel_idx_to_miss", missel_idx_to_miss);
   Register("thief", "missel_clear_stats", missel_clear_stats);
   Register("thief", "set_selected_slot", set_selected_slot);
   Register("thief", "get_selected_slot", get_selected_slot);
}

} // namespace kexui
