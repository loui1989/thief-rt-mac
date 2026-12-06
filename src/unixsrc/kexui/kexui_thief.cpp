// The Remastered pages' data models (thief_missel, thief_save, kex_user) and
// the parts of their thief.* calls that are the menus' own business (which
// mission is picked on the new game page). What needs the game is registered
// by it (src/dark/drkkexui.cpp).
#include "kexui.h"

#include <RmlUi/Core.h>
extern "C" {
#include <lauxlib.h>
#include <lua.h>
}

#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

namespace kexui {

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
int g_selected = 0;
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

int missel_starting_missions(lua_State *l)
{
   // the training and the first mission
   push_missions(l, getenv("THIEF_ALL_MISSIONS") ? g_campaign.size() : 2);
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
   if (g_selected < 0 || g_selected >= int(g_missions.size()))
      g_selected = 0;
   // (the first real mission, not the training, to start with)
   if (g_missions.size() > 1 && g_selected == 0)
      g_selected = 1;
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

} // namespace

void ThiefSetCampaign(int count, const int *missions, const char *const *titles)
{
   g_campaign.clear();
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
                   const int *simTimes, const int *timestamps, const int *difficulties, int recent)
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

void ThiefModelsInit()
{
   Rml::Context *ctx = Context();
   if (!ctx)
      return;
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
      c.Bind("objectives", &g_goals);
      c.Bind("title", &g_goalTitle);
      c.Bind("difficulty", &g_goalDifficulty);
      c.Bind("complete", &g_goalComplete);
      g_goalsModel = c.GetModelHandle();
   }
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
