// The Thief Gold Remastered menus (Nightdive's KEX front end: RmlUi documents,
// style sheets and Lua scripts from its base.kpf), run by RmlUi in this port.
//
// The documents and their scripts are Nightdive's, read from the player's own
// copy of the Remastered (the installer unpacks them into <game>/kexui). What
// they ask of the KEX engine -- kex.push_menu, thief.start_game, the data
// models of saved games, objectives, the shop -- is answered here and by the
// game (drkkexui.cpp), through the Host hooks below.
#pragma once
// (Plain C types only across this header: the game's sources are built with
// their structures packed (-fpack-struct=1), RmlUi's not.)
#include <stdint.h>

struct lua_State;
namespace Rml {
class Context;
class ElementDocument;
} // namespace Rml

namespace kexui {

// Brought up once: false (and the classic menus stay) when the Remastered's
// menu files or fonts are not there.
bool Init(const char *root, const char *language = "english");
void Shutdown();
bool Ready();

Rml::Context *Context();
const char *Root();   // the folder the menus are in
lua_State *Lua();

// A Lua function in one of the tables the documents call (kex, thief, ...).
// (Functions not registered answer nil, and are logged once.)
void Register(const char *table, const char *name, int (*fn)(lua_State *));
void RegisterGlobal(const char *table);   // (a table with no functions yet)

// The page stack (kex.push_menu etc.). Paths are under menu/: "main.rml".
bool PushMenu(const char *rml);
bool SwapMenu(const char *rml);
void PopMenu();
bool OpenDialog(const char *rml);
void CloseDialog();
void CloseAll();
int MenuDepth();
const char *TopPath();   // "menu/main.rml"
bool Showing();          // a page or dialog is up

// A frame: the documents updated and drawn at that size, in RGBA (alpha
// premultiplied; the menus cover the window, so it is opaque but for any
// part left uncovered).
const uint32_t *Render(int width, int height, double seconds);

// Input, in window pixels. Key: an SDL scancode. Returns whether the menus
// took it.
void MouseMove(int x, int y, int modifiers);
void MouseButton(int button, bool down, int modifiers);
void MouseWheel(float dy, int modifiers);
bool Key(int sdlScancode, bool down, int modifiers);
void Text(const char *utf8);
// modifiers: 1 ctrl, 2 shift, 4 alt, 8 meta

// (kexui_sdl.cpp) SDL's events, and the picture's size for the window
bool HandleSDLEvent(const void *sdlEvent);
void FrameSize(int drawableW, int drawableH, int &w, int &h);
void SetFrameGeometry(int renderW, int renderH, int windowW, int windowH);

// (kexui_hud.cpp) Text drawn as the menus draw theirs, for pictures over the
// game (the subtitles): rml laid out across width pixels (the menus' sizes
// times scale: 1 at 1080 lines), as straight RGBA, cut to what was drawn
// (null: nothing). The pixels are kept until the next call.
const uint8_t *RasterText(const char *rml, int width, float scale, int *outW, int *outH);
// a $key of the menus' strings in the language chosen ("$SG106201": its text;
// the token itself if there is none)
const char *TranslateKey(const char *token);
// a file of the Remastered's, as the menus find theirs (their folder, the
// Remastered's own folder and its archives); kept until the next call
const char *ReadMenuFile(const char *path, int *size);
// the same, where it is on disk (null: not on disk)
const char *MenuFilePath(const char *path);
// the files in one of its folders ("subtitles"), each by its path for ReadMenuFile
void ListMenuFiles(const char *dir, void (*each)(const char *path, void *context), void *context);
void HudShutdown();

// A game pad's button in the pages (KEX's names: face_down A, face_right B,
// face_left X, face_up Y, leftshoulder, rightshoulder, lefttrigger,
// righttrigger, start, back): the page's element with that kex-button
// pressed if there is one shown, else the key KEX gives the pages for it
// (rmlui.key_identifier.JOY_FACE_UP and so on). The D-pad and A and B are
// the arrow keys, Return and Escape: Key.
void PadButton(const char *kexName, bool down);

// The game's side of the pages' data (kexui_thief.cpp): the campaign's
// missions (in order, with their titles), for the new game page.
void ThiefSetCampaign(int count, const int *missions, const char *const *titles);
// The Campaign page's list (ids are the page's names for them), and which is chosen.
void ThiefSetCampaigns(int count, const char *const *ids, const char *const *titles,
                       const char *const *descriptions, const char *const *images, int selected);
const char *ThiefSelectedCampaign();
// The Mods page: the mods folder's mods (those in the mod_path "installed",
// in its order), the one chosen kept by its name
struct ModInfo
{
   const char *name, *title, *author, *version, *description, *image;
   int installed, enabled;
};
void ThiefSetMods(int count, const ModInfo *mods);
void ThiefModelsInit();   // (after Init: the data models the pages bind)
void RegisterWidgets();   // (kexui_widgets.cpp: their kex_checkbox etc., before any page)
// Options (thief_options): each value their option pages show, read and set
// through the game -- as text ("0.75", "1", "openal").
typedef const char *(*OptionGet)(const char *name);
typedef void (*OptionSet)(const char *name, const char *value);
void ThiefOptionsInit(OptionGet get, OptionSet set);
void ThiefOptionsRefresh();   // (read them all again)
// The renderer's own settings, as one more options page of theirs (a "Thief
// RT" tab): its rows' names and values, a step either way.
typedef int (*PortRowCount)(void);
typedef const char *(*PortRowText)(int row);
typedef void (*PortRowChange)(int row, int dir);
// the menus' language (localization/loc_<language>.txt): the pages made again
void SetLanguage(const char *language);
const char *Language();
void RequestReload();
// The pages' looping films (<kex_movie>): the game's decoder (movie.cpp)
typedef void (*VideoCopy)(void *context, const void *rgba, int width, int height);
void SetVideoDecoder(void *(*open)(const char *path, int looping),
                     int (*frame)(void *handle, int lastSerial, VideoCopy copy, void *context),
                     void (*close)(void *handle));
// The Controls pages' keys (<shock2_bind command="...">): the game's input
// binder behind them. keys: a command's keys as shown, one a line; start:
// catch the next key or button for it (BindCaptureDone when it's caught or
// given up); reset: its keys as they came; clear: none
struct BindHooks
{
   // (pad: a game pad's controls -- the page's filter="gamepad" -- not the
   // keyboard's and mouse's)
   const char *(*keys)(const char *command, bool pad);
   void (*start)(const char *command, bool pad);
   void (*reset)(const char *command, bool pad);
   void (*clear)(const char *command, bool pad);
};
void SetBindHooks(const BindHooks &hooks);
// (a test run: where an element with that text -- or #id -- is, 0..1 across and down)
bool TestFindElement(const char *what, float *fx, float *fy);
void BindCaptureDone();
bool BindCapturing();   // (the next key is the binder's: the menus let it by)
// The Vault's films: played by the game's own player (a full path)
void SetMoviePlayer(void (*play)(const char *path));
// The menus' music and sounds: how loud (0..1)
void SetAudioVolumes(float music, float sound);
void SetPortOptions(const char *title, PortRowCount count, PortRowText label, PortRowText value,
                    PortRowChange change);
// Saved games (thief_save): the slots shown, 0-14 and 15 the quick save;
// recent: the index (into these) of the newest, -1 for none.
// stats: each slot's campaign so far (NULL: none known)
struct ThiefSaveStats
{
   int time, loot, spent, kills, knockouts, dealt, taken, lockpick, pickpocket, aerials;
};
void ThiefSetSaves(int count, const int *slots, const int *exists, const char *const *missions,
                   const int *simTimes, const int *timestamps, const int *difficulties, int recent,
                   const ThiefSaveStats *stats = nullptr);
int ThiefSelectedSlot();
// The mission's objectives (thief_goals): state 0 to do, 1 done, 2 not
// needed, 3 failed.
void ThiefSetGoals(const char *title, int difficulty, int complete, int count, const char *const *descs,
                   const char *const *fictions, const int *states);
// The mission's stats (thief_goals' stats[n].value), in the page's order.
void ThiefSetStats(int count, const int *values);

// The loading screen (thief_loading): waiting for "Continue" (the difficulty
// still to choose), a saved game's, the mission without a shop or briefing.
void ThiefSetLoading(int waiting, int savegame, int skipLoadout, int skipBriefing);
void ThiefSetLoadProgress(float current, float max);   // ("Loading: 42%")

// The shop (thief_loadout): the player's own things (region 0), the cart (1),
// the store (2); the one chosen (currently_selected_slot).
struct ShopItem
{
   int objid, region, count, price;
   const char *name;
};
void ThiefSetLoadout(int cash, int count, const ShopItem *items);
void ThiefSetShopSelection(int objid, const char *name, const char *description);
// The map (thief_map, <thief_map>): which page of how many (from 0), and
// its picture (RGBA, not premultiplied; copied)
void ThiefSetMapPages(int current, int count);
void ThiefSetMapPicture(const uint32_t *rgba, int w, int h);
// The notes on it (the game keeps them): places in the classic page's 552 x
// 360, the middle of a note's top edge; the page the game's number.
struct MapNoteHooks
{
   int (*count)(void) = nullptr;
   int (*get)(int note, int *page, int *x, int *y, const char **text) = nullptr;
   int (*add)(int page, int x, int y, const char *text) = nullptr;   // (its number)
   void (*text)(int note, const char *text) = nullptr;
   void (*remove)(int note) = nullptr;
};
void SetMapNoteHooks(const MapNoteHooks &hooks);
void ThiefSetMapNotesPage(int page);

// An item's picture (<shop_model objid=...>): drawn by the game into rgba
// (w x h, RGBA premultiplied, alpha 0 where nothing is), turned by angle
// (0..65535); turning: the one chosen, turning about (sized to keep its size).
void SetItemPainter(int (*paint)(int objid, int w, int h, int angle, int turning, uint32_t *rgba));

} // namespace kexui
