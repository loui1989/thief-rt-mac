// The Vault (Extras): Nightdive's archive of concept art, scans, films and
// unused voices -- t1vault.kpf's JSON folders, shown on their pages.
#include "kexui.h"
#include "kexui_internal.h"

#include <RmlUi/Core.h>
#include <RmlUi/Lua.h>

extern "C" {
#include <lauxlib.h>
#include <lua.h>
}

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace kexui {

namespace {

// ---- a little JSON ------------------------------------------------------------

struct Json
{
   enum Kind { Null, Bool, Number, String, Array, Object } kind = Null;
   double number = 0;
   std::string text;
   std::vector<Json> items;                               // (an array's)
   std::vector<std::pair<std::string, Json>> members;     // (an object's)

   const Json *get(const char *key) const
   {
      for (const auto &m : members)
         if (m.first == key)
            return &m.second;
      return nullptr;
   }
   std::string str(const char *key) const
   {
      const Json *j = get(key);
      return j && j->kind == String ? j->text : std::string();
   }
};

class Parser
{
public:
   explicit Parser(const std::string &t) : s(t) {}
   Json parse()
   {
      Json j;
      value(j);
      return j;
   }

private:
   const std::string &s;
   size_t p = 0;
   void ws()
   {
      while (p < s.size() && (isspace((unsigned char)s[p]) || s[p] == ','))
         ++p;   // (commas too: a trailing one is forgiven)
   }
   void utf8(std::string &out, unsigned cp)
   {
      if (cp < 0x80)
         out += char(cp);
      else if (cp < 0x800) {
         out += char(0xc0 | (cp >> 6));
         out += char(0x80 | (cp & 0x3f));
      } else if (cp < 0x10000) {
         out += char(0xe0 | (cp >> 12));
         out += char(0x80 | ((cp >> 6) & 0x3f));
         out += char(0x80 | (cp & 0x3f));
      } else {
         out += char(0xf0 | (cp >> 18));
         out += char(0x80 | ((cp >> 12) & 0x3f));
         out += char(0x80 | ((cp >> 6) & 0x3f));
         out += char(0x80 | (cp & 0x3f));
      }
   }
   std::string string()
   {
      std::string out;
      ++p;   // "
      while (p < s.size() && s[p] != '"') {
         char c = s[p++];
         if (c != '\\' || p >= s.size()) {
            out += c;
            continue;
         }
         c = s[p++];
         switch (c) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': break;
            case 'b': case 'f': break;
            case 'u': {
               unsigned cp = unsigned(strtoul(s.substr(p, 4).c_str(), nullptr, 16));
               p += 4;
               if (cp >= 0xd800 && cp < 0xdc00 && p + 6 <= s.size() && s[p] == '\\' && s[p + 1] == 'u') {
                  const unsigned lo = unsigned(strtoul(s.substr(p + 2, 4).c_str(), nullptr, 16));
                  p += 6;
                  cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
               }
               utf8(out, cp);
               break;
            }
            default: out += c;
         }
      }
      ++p;
      return out;
   }
   void value(Json &j)
   {
      ws();
      if (p >= s.size())
         return;
      const char c = s[p];
      if (c == '{') {
         j.kind = Json::Object;
         ++p;
         for (ws(); p < s.size() && s[p] != '}'; ws()) {
            if (s[p] != '"') {
               ++p;
               continue;
            }
            std::string key = string();
            ws();
            if (p < s.size() && s[p] == ':')
               ++p;
            j.members.emplace_back(key, Json());
            value(j.members.back().second);
         }
         ++p;
      } else if (c == '[') {
         j.kind = Json::Array;
         ++p;
         for (ws(); p < s.size() && s[p] != ']'; ws()) {
            j.items.emplace_back();
            value(j.items.back());
         }
         ++p;
      } else if (c == '"') {
         j.kind = Json::String;
         j.text = string();
      } else if (!s.compare(p, 4, "true")) {
         j.kind = Json::Bool;
         j.number = 1;
         p += 4;
      } else if (!s.compare(p, 5, "false")) {
         j.kind = Json::Bool;
         p += 5;
      } else if (!s.compare(p, 4, "null")) {
         p += 4;
      } else {
         char *end = nullptr;
         j.kind = Json::Number;
         j.number = strtod(s.c_str() + p, &end);
         p = end && end > s.c_str() + p ? size_t(end - s.c_str()) : p + 1;
      }
   }
};

// ---- the Vault's tree ---------------------------------------------------------

struct Node
{
   std::string type, title, description, image, movie, sound;
   std::string itemsFile;   // (its items in another file, read when it's opened)
   bool loaded = false;
   std::vector<std::unique_ptr<Node>> items;
};

void fill(Node &n, const Json &j)
{
   n.type = j.str("type");
   n.title = j.str("title");
   n.description = j.str("description");
   n.image = j.str("image");
   n.movie = j.str("movie");
   n.sound = j.str("sound");
   if (n.sound.empty())
      n.sound = j.str("music");
   const Json *items = j.get("items");
   if (items && items->kind == Json::String)
      n.itemsFile = items->text;
   else if (items && items->kind == Json::Array) {
      for (const Json &i : items->items) {
         if (i.kind != Json::Object || i.get("no_en"))
            continue;
         n.items.emplace_back(new Node);
         fill(*n.items.back(), i);
      }
      n.loaded = true;
   }
}

void load(Node &n)
{
   if (n.loaded)
      return;
   n.loaded = true;
   std::string text;
   if (n.itemsFile.empty() || !ReadData(n.itemsFile, text))
      return;
   const Json j = Parser(text).parse();
   if (const Json *items = j.get("items"))
      for (const Json &i : items->items) {
         if (i.kind != Json::Object)
            continue;
         n.items.emplace_back(new Node);
         fill(*n.items.back(), i);
      }
}

// "/vault/x/y.jpg" -> "/vault/x/y_sml.dds" (the pictures made for these pages), if there
std::string thumb(const std::string &image, const char *size)
{
   std::string path = Clean(image);
   const size_t dot = path.rfind('.');
   if (path.empty() || dot == std::string::npos)
      return "";
   const std::string t = "/" + path.substr(0, dot) + "_" + size + ".dds";
   std::string probe;
   return ReadData(t, probe) ? t : "";   // (read once; the textures are kept)
}

// ---- the pages' data -------------------------------------------------------------

struct sEntry
{
   Rml::String title, type, src_small, src_medium;
   int data_ptr = 0;
};

std::unique_ptr<Node> g_root;
std::vector<Node *> g_folders;        // the way in (the root first)
std::vector<sEntry> g_menu;           // the folder's items
std::vector<sEntry> g_sources;        // the chosen item's pictures
Node *g_chosen = nullptr;
int g_index = 0, g_count = 0;
Rml::String g_desc;
sEntry g_ptr;
Rml::DataModelHandle g_menuModel, g_itemModel;
std::vector<Node *> g_sourceNodes;   // (what each of g_sources is)

sEntry entry_for(const Node &n, int ptr)
{
   sEntry e;
   e.title = n.title;
   e.type = n.type;
   e.data_ptr = ptr;
   std::string image = n.image;
   if (image.empty() && n.type == "inline-folder") {
      Node &nn = const_cast<Node &>(n);
      load(nn);
      if (!nn.items.empty())
         image = nn.items[0]->image;
   }
   if (!image.empty()) {
      e.src_small = thumb(image, "sml");
      e.src_medium = thumb(image, "med");
      if (e.src_medium.empty())
         e.src_medium = "/" + Clean(image);
      if (e.src_small.empty())
         e.src_small = e.src_medium;
   }
   return e;
}

Node *current_folder() { return g_folders.empty() ? nullptr : g_folders.back(); }

void show_item(Node *n)
{
   g_chosen = n;
   g_sources.clear();
   g_sourceNodes.clear();
   g_index = 0;
   g_desc.clear();
   if (n) {
      if (n->type == "inline-folder") {
         load(*n);
         for (auto &i : n->items) {
            g_sources.push_back(entry_for(*i, int(g_sources.size())));
            g_sourceNodes.push_back(i.get());
         }
      } else {
         g_sources.push_back(entry_for(*n, 0));
         g_sourceNodes.push_back(n);
      }
      g_desc = n->description;
   }
   if (g_sources.empty()) {
      g_sources.push_back(sEntry());
      g_sourceNodes.push_back(nullptr);
   }
   g_count = int(g_sourceNodes[0] ? g_sources.size() : 0);
   g_ptr = g_sources[0];
   if (g_sourceNodes[0] && !g_sourceNodes[0]->description.empty())
      g_desc = g_sourceNodes[0]->description;
   if (g_itemModel)
      g_itemModel.DirtyAllVariables();
}

void show_folder()
{
   g_menu.clear();
   Node *f = current_folder();
   if (f) {
      load(*f);
      for (size_t i = 0; i < f->items.size(); ++i) {
         sEntry e;
         e.title = f->items[i]->title;
         e.type = f->items[i]->type;
         e.data_ptr = int(i);
         g_menu.push_back(e);
      }
   }
   if (g_menuModel)
      g_menuModel.DirtyAllVariables();
   Node *first = nullptr;
   if (f)
      for (auto &i : f->items)
         if (i->type != "header") {
            first = i.get();
            break;
         }
   show_item(first);
}

bool open_root()
{
   if (g_root)
      return true;
   std::string text;
   if (!ReadData("vault/defs.json", text))
      return false;
   g_root.reset(new Node);
   fill(*g_root, Parser(text).parse());
   g_root->loaded = true;
   return true;
}

Node *item(int ptr)
{
   Node *f = current_folder();
   return f && ptr >= 0 && ptr < int(f->items.size()) ? f->items[ptr].get() : nullptr;
}

void set_index(int i)
{
   if (g_sources.empty())
      return;
   const int n = int(g_sources.size());
   g_index = ((i % n) + n) % n;
   g_ptr = g_sources[g_index];
   Node *s = g_sourceNodes[g_index];
   g_desc = s && !s->description.empty() ? s->description : g_chosen ? g_chosen->description : "";
   if (g_itemModel)
      g_itemModel.DirtyAllVariables();
}

// the films, played by the game's own player (kexui.h)
void (*g_moviePlayer)(const char *path) = nullptr;

void play(Node *n)
{
   if (!n)
      return;
   if (!n->movie.empty()) {
      const std::string path = DiskFile(n->movie);
      if (!path.empty() && g_moviePlayer) {
         AudioMusicStop();
         g_moviePlayer(path.c_str());
      }
   } else if (!n->sound.empty())
      AudioSound(n->sound);
}

void open_viewer()
{
   // a lone picture: the folder's other pictures either side of it (left, right)
   Node *s = g_sourceNodes.empty() ? nullptr : g_sourceNodes[g_index];
   Node *f = current_folder();
   if (s && g_chosen == s && f && g_chosen->type != "inline-folder") {
      std::vector<sEntry> sources;
      std::vector<Node *> nodes;
      int at = 0;
      for (auto &i : f->items)
         if (i->type == "image" && !i->image.empty()) {
            if (i.get() == s)
               at = int(nodes.size());
            sources.push_back(entry_for(*i, int(nodes.size())));
            nodes.push_back(i.get());
         }
      if (nodes.size() > 1) {
         g_sources.swap(sources);
         g_sourceNodes.swap(nodes);
         g_count = int(g_sources.size());
         set_index(at);
      }
   }
   PushMenu("vault/vault_item_images.rml");
}

void activate(Node *n)
{
   if (!n || n->type == "header")
      return;
   if (n->type == "folder") {
      g_folders.push_back(n);
      show_folder();
      RequestReload();   // (the page again: its list from the top)
      return;
   }
   if (n != g_chosen)
      show_item(n);
   Node *s = g_sourceNodes.empty() ? nullptr : g_sourceNodes[g_index];
   if (s && (!s->movie.empty() || !s->sound.empty()))
      play(s);
   else if (s && !s->image.empty())
      open_viewer();
}

// ---- kex_vault.* (theirs, called by vault.lua and the pages) -------------------

int v_load(lua_State *)
{
   if (open_root() && g_folders.empty()) {
      g_folders.push_back(g_root.get());
      show_folder();
      AudioMusic("vault/loop.flac", true);
   }
   return 0;
}
int v_unload(lua_State *) { return 0; }
int v_show(lua_State *L)
{
   // (back from the viewer: the item as it was)
   Node *was = g_chosen;
   if (g_chosen)
      show_item(g_chosen);
   // the chosen item in focus (or the first)
   Rml::ElementDocument *doc = Rml::Lua::LuaType<Rml::ElementDocument>::check(L, 1);
   if (!doc)
      return 0;
   Rml::ElementList items;
   doc->GetElementsByTagName(items, "vault_menu_item");
   Node *f = current_folder();
   Rml::Element *pick = nullptr;
   for (Rml::Element *e : items) {
      const int ptr = e->GetAttribute<int>("ptr", -1);
      if (e->GetAttribute<Rml::String>("kex-vault-type", "") == "header")
         continue;
      if (!pick)
         pick = e;
      if (f && was && ptr >= 0 && ptr < int(f->items.size()) && f->items[ptr].get() == was) {
         pick = e;
         break;
      }
   }
   if (pick) {
      pick->Focus();
      pick->ScrollIntoView(Rml::ScrollIntoViewOptions(Rml::ScrollAlignment::Nearest));
   }
   return 0;
}

int v_folder_pop(lua_State *)
{
   AudioSoundStop();
   if (g_folders.size() > 1) {
      g_folders.pop_back();
      show_folder();
      RequestReload();
   } else {
      g_folders.clear();
      AudioMusicStop();
      PopMenu();
   }
   return 0;
}

int v_item_navigate(lua_State *L)
{
   // up/down the list: the next item that isn't a heading
   const int dir = int(luaL_optinteger(L, 1, 1)) < 0 ? -1 : 1;
   Rml::Element *focus = Context()->GetFocusElement();
   if (!focus || focus->GetTagName() != "vault_menu_item") {
      // (nothing chosen yet: the first)
      Rml::ElementDocument *doc = focus ? focus->GetOwnerDocument() : nullptr;
      Rml::ElementList items;
      if (doc)
         doc->GetElementsByTagName(items, "vault_menu_item");
      for (Rml::Element *e : items)
         if (e->GetAttribute<Rml::String>("kex-vault-type", "") != "header") {
            e->Focus();
            e->ScrollIntoView(false);
            break;
         }
      return 0;
   }
   for (Rml::Element *e = dir > 0 ? focus->GetNextSibling() : focus->GetPreviousSibling(); e;
        e = dir > 0 ? e->GetNextSibling() : e->GetPreviousSibling())
      if (e->GetTagName() == "vault_menu_item" && e->GetAttribute<Rml::String>("kex-vault-type", "") != "header") {
         e->Focus();
         Rml::ScrollIntoViewOptions o(Rml::ScrollAlignment::Nearest);
         e->ScrollIntoView(o);
         return 0;
      }
   return 0;
}

int v_hover(lua_State *L)
{
   Node *n = item(int(luaL_optinteger(L, 1, -1)));
   if (n && n->type != "header" && n != g_chosen)
      show_item(n);
   return 0;
}

int v_activate(lua_State *L)
{
   activate(item(int(luaL_optinteger(L, 1, -1))));
   return 0;
}

int v_image_select(lua_State *L)
{
   const int i = int(luaL_optinteger(L, 1, 0));
   if (i == g_index) {
      Node *s = g_sourceNodes.empty() ? nullptr : g_sourceNodes[g_index];
      if (s && (!s->movie.empty() || !s->sound.empty()))
         play(s);
      else if (s)
         open_viewer();
      return 0;
   }
   set_index(i);
   return 0;
}

int v_image_shift(lua_State *L)
{
   set_index(g_index + int(luaL_optinteger(L, 1, 1)));
   return 0;
}

int music_play(lua_State *L)
{
   AudioMusic(luaL_checkstring(L, 1), true);
   return 0;
}
int music_stop(lua_State *)
{
   AudioMusicStop();
   return 0;
}

// ---- <vault_image_viewer>: the picture, whole, to zoom into and move about -----

class Viewer : public Rml::Element
{
public:
   explicit Viewer(const Rml::String &tag) : Rml::Element(tag) {}

protected:
   void OnUpdate() override
   {
      Rml::Element::OnUpdate();
      const std::string want = full_image();
      if (getenv("KEXUI_TRACE") && want != m_src)
         fprintf(stderr, "vault viewer: %s (img %p)\n", want.c_str(), (void *)m_img);
      if (want != m_src) {
         m_src = want;
         if (m_img)
            RemoveChild(m_img);
         Rml::XMLAttributes a;
         a["src"] = want;
         Rml::ElementPtr img = Rml::Factory::InstanceElement(this, "img", "img", a);
         m_img = img ? AppendChild(std::move(img)) : nullptr;
         m_zoom = 1.0f;
         m_panX = m_panY = 0.0f;
         m_placed = false;
      }
      place();
   }
   void ProcessDefaultAction(Rml::Event &e) override
   {
      Rml::Element::ProcessDefaultAction(e);
      if (e == Rml::EventId::Mousescroll) {
         const float d = e.GetParameter<float>("wheel_delta_y", 0.0f);
         m_zoom = std::clamp(m_zoom * (d < 0 ? 1.25f : 0.8f), 1.0f, 8.0f);
         m_placed = false;
      } else if (e == Rml::EventId::Mousedown) {
         m_drag = true;
         m_lastX = e.GetParameter<float>("mouse_x", 0);
         m_lastY = e.GetParameter<float>("mouse_y", 0);
      } else if (e == Rml::EventId::Mouseup) {
         m_drag = false;
      } else if (e == Rml::EventId::Mousemove && m_drag) {
         const float x = e.GetParameter<float>("mouse_x", 0), y = e.GetParameter<float>("mouse_y", 0);
         m_panX += x - m_lastX;
         m_panY += y - m_lastY;
         m_lastX = x;
         m_lastY = y;
         m_placed = false;
      } else if (e == Rml::EventId::Keydown) {
         const int k = e.GetParameter<int>("key_identifier", 0);
         if (k == Rml::Input::KI_LEFT || k == Rml::Input::KI_RIGHT) {
            set_index(g_index + (k == Rml::Input::KI_LEFT ? -1 : 1));
         } else if (k == Rml::Input::KI_ADD || k == Rml::Input::KI_OEM_PLUS) {
            m_zoom = std::min(8.0f, m_zoom * 1.25f);
            m_placed = false;
         } else if (k == Rml::Input::KI_SUBTRACT || k == Rml::Input::KI_OEM_MINUS) {
            m_zoom = std::max(1.0f, m_zoom * 0.8f);
            m_placed = false;
         }
      }
   }

   void OnResize() override
   {
      Rml::Element::OnResize();
      m_placed = false;
   }

private:
   std::string full_image() const
   {
      Node *s = g_sourceNodes.empty() || g_index >= int(g_sourceNodes.size()) ? nullptr : g_sourceNodes[g_index];
      if (!s || s->image.empty())
         return "";
      std::string p = Clean(s->image);
      std::string ext = p.substr(p.rfind('.') + 1);
      std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
      if (ext == "jpg" || ext == "jpeg" || ext == "png" || ext == "gif" || ext == "dds")
         return "/" + p;
      return thumb(s->image, "med");   // (a .pcx: the page's own picture of it)
   }
   void place()
   {
      if (!m_img || m_placed)
         return;
      const Rml::Vector2f box = GetBox().GetSize();
      if (box.x <= 1 || box.y <= 1)
         return;   // (not laid out yet)
      float iw = 0, ih = 0;
      Rml::Vector2f dims;
      float ratio = 0;
      if (m_img->GetIntrinsicDimensions(dims, ratio) && dims.x > 0 && dims.y > 0) {
         const float fit = std::min(box.x / dims.x, box.y / dims.y);
         iw = dims.x * fit * m_zoom;
         ih = dims.y * fit * m_zoom;
      } else {
         if (getenv("KEXUI_TRACE"))
            fprintf(stderr, "vault viewer: %s not sized yet (box %.0fx%.0f)\n", m_src.c_str(), box.x, box.y);
         return;   // (not read yet)
      }
      const float maxX = std::max(0.0f, (iw - box.x) / 2), maxY = std::max(0.0f, (ih - box.y) / 2);
      m_panX = std::clamp(m_panX, -maxX, maxX);
      m_panY = std::clamp(m_panY, -maxY, maxY);
      m_img->SetProperty("position", "absolute");
      m_img->SetProperty("width", Rml::CreateString("%.1fpx", iw));
      m_img->SetProperty("height", Rml::CreateString("%.1fpx", ih));
      m_img->SetProperty("left", Rml::CreateString("%.1fpx", (box.x - iw) / 2 + m_panX));
      m_img->SetProperty("top", Rml::CreateString("%.1fpx", (box.y - ih) / 2 + m_panY));
      m_placed = true;
      if (getenv("KEXUI_TRACE"))
         fprintf(stderr, "vault viewer: placed %.0fx%.0f in %.0fx%.0f\n", iw, ih, box.x, box.y);
   }
   Rml::Element *m_img = nullptr;
   std::string m_src = "\x01";
   float m_zoom = 1.0f, m_panX = 0, m_panY = 0, m_lastX = 0, m_lastY = 0;
   bool m_drag = false, m_placed = false;
};

Rml::ElementInstancerGeneric<Viewer> g_viewer;

// <vault_image src="...">: an <img> by another name
class ImageInstancer : public Rml::ElementInstancer
{
public:
   Rml::ElementPtr InstanceElement(Rml::Element *parent, const Rml::String &tag,
                                   const Rml::XMLAttributes &attributes) override
   {
      return Rml::Factory::InstanceElement(parent, "img", tag, attributes);
   }
   void ReleaseElement(Rml::Element *element) override { delete element; }
};
ImageInstancer g_image;

} // namespace

void SetMoviePlayer(void (*play)(const char *path)) { g_moviePlayer = play; }

void VaultRegister()
{
   Rml::Context *ctx = Context();
   // (the type, once: the context's, its models share it)
   if (Rml::DataModelConstructor c = ctx->CreateDataModel("kex_vault")) {
      if (auto s = c.RegisterStruct<sEntry>()) {
         s.RegisterMember("title", &sEntry::title);
         s.RegisterMember("type", &sEntry::type);
         s.RegisterMember("src_small", &sEntry::src_small);
         s.RegisterMember("src_medium", &sEntry::src_medium);
         s.RegisterMember("data_ptr", &sEntry::data_ptr);
      }
      c.RegisterArray<std::vector<sEntry>>();
      c.Bind("vault_menu_items", &g_menu);
      g_menuModel = c.GetModelHandle();
   }
   if (Rml::DataModelConstructor c = ctx->CreateDataModel("kex_vault_item")) {
      c.Bind("vault_item_sources", &g_sources);
      c.Bind("vault_item_index", &g_index);
      c.Bind("vault_item_count", &g_count);
      c.Bind("vault_item_desc", &g_desc);
      c.Bind("vault_item_ptr", &g_ptr);
      g_itemModel = c.GetModelHandle();
   }
   g_sources.push_back(sEntry());   // (never empty: the pages index it)
   g_sourceNodes.push_back(nullptr);
   Register("kex_vault", "load", v_load);
   Register("kex_vault", "unload", v_unload);
   Register("kex_vault", "show", v_show);
   Register("kex_vault", "folder_pop", v_folder_pop);
   Register("kex_vault", "item_navigate", v_item_navigate);
   Register("kex_vault", "image_select", v_image_select);
   Register("kex_vault", "image_shift", v_image_shift);
   Register("kex_vault", "hover", v_hover);
   Register("kex_vault", "activate", v_activate);
   Register("thief", "music_play", music_play);
   Register("thief", "music_stop", music_stop);
   Rml::Factory::RegisterElementInstancer("vault_image", &g_image);
   Rml::Factory::RegisterElementInstancer("vault_image_viewer", &g_viewer);
}

} // namespace kexui
