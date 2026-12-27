// <kex_movie src="/menu/movies/x.webm" looping="1">: the Remastered menus'
// moving backgrounds -- a film decoded by the game (movie.cpp, on a thread of
// its own), its newest frame drawn here as the element's picture. Where it
// can't be played, the page's still background shows through as before.
#include "kexui.h"
#include "kexui_internal.h"
#include "kexui_raster.h"

#include <RmlUi/Core.h>

#include <SDL.h>

#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace kexui {

namespace {

void *(*g_open)(const char *, int) = nullptr;
int (*g_frame)(void *, int, VideoCopy, void *) = nullptr;
void (*g_close)(void *) = nullptr;

class KexMovie : public Rml::Element
{
public:
   explicit KexMovie(const Rml::String &tag) : Rml::Element(tag) {}
   ~KexMovie() override { stop(); }

protected:
   void OnAttributeChange(const Rml::ElementAttributes &changed) override
   {
      Rml::Element::OnAttributeChange(changed);
      if (changed.count("src"))
         stop();
   }

   void OnRender() override
   {
      Rml::Element::OnRender();
      const std::string src = GetAttribute<Rml::String>("src", "");
      if (src.empty() || !g_open || !g_frame)
         return;
      if (!m_handle && !m_failed) {
         const std::string path = DiskFile(src);
         m_handle = path.empty() ? nullptr : g_open(path.c_str(), GetAttribute<int>("looping", 1));
         m_failed = !m_handle;
         m_serial = 0;
      }
      if (!m_handle)
         return;
      m_serial = g_frame(m_handle, m_serial, &KexMovie::copy, this);
      if (getenv("KEXUI_TRACE") && m_serial / 60 != m_traced) {
         m_traced = m_serial / 60;
         fprintf(stderr, "Remastered menus: %s frame %d at %.2f s\n", src.c_str(), m_serial,
                 double(SDL_GetTicks()) / 1000.0);
      }
      if (m_serial <= 0 || !m_texture)
         return;

      const Rml::Vector2f size = GetBox().GetSize(Rml::BoxArea::Border);
      if (size.x <= 0 || size.y <= 0)
         return;
      if (!m_geometry || size != m_size) {
         if (m_geometry)
            Renderer().ReleaseGeometry(m_geometry);
         // the film to cover the element, centred (its sides cut, not stretched)
         float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
         if (m_w > 0 && m_h > 0) {
            const float boxAspect = size.x / size.y, filmAspect = float(m_w) / float(m_h);
            if (filmAspect > boxAspect) {
               const float keep = boxAspect / filmAspect;
               u0 = (1 - keep) / 2;
               u1 = 1 - u0;
            } else if (filmAspect < boxAspect) {
               const float keep = filmAspect / boxAspect;
               v0 = (1 - keep) / 2;
               v1 = 1 - v0;
            }
         }
         Rml::Vertex v[4];
         const Rml::ColourbPremultiplied white(255, 255, 255, 255);
         v[0] = {{0, 0}, white, {u0, v0}};
         v[1] = {{size.x, 0}, white, {u1, v0}};
         v[2] = {{size.x, size.y}, white, {u1, v1}};
         v[3] = {{0, size.y}, white, {u0, v1}};
         const int idx[6] = {0, 1, 2, 0, 2, 3};
         m_geometry = Renderer().CompileGeometry(Rml::Span<const Rml::Vertex>(v, 4), Rml::Span<const int>(idx, 6));
         m_size = size;
      }
      Renderer().RenderGeometry(m_geometry, GetAbsoluteOffset(Rml::BoxArea::Border), m_texture);
   }

private:
   static void copy(void *self, const void *rgba, int w, int h)
   {
      KexMovie *m = static_cast<KexMovie *>(self);
      if (!m->m_texture)
         m->m_texture = m->Renderer().CreateDynamicTexture(w, h);
      if (w != m->m_w || h != m->m_h)
         m->m_size = Rml::Vector2f(-1, -1);   // (the cover again)
      m->m_w = w;
      m->m_h = h;
      m->Renderer().UpdateDynamicTexture(m->m_texture, static_cast<const uint32_t *>(rgba), w, h);
   }
   static SoftwareRenderer &Renderer() { return kexui::Renderer(); }

   void stop()
   {
      if (m_handle && g_close)
         g_close(m_handle);
      m_handle = nullptr;
      m_failed = false;
      m_serial = 0;
      if (m_geometry)
         Renderer().ReleaseGeometry(m_geometry);
      m_geometry = 0;
      if (m_texture)
         Renderer().ReleaseTexture(m_texture);
      m_texture = 0;
      m_w = m_h = 0;
   }

   void *m_handle = nullptr;
   bool m_failed = false;
   int m_serial = 0, m_w = 0, m_h = 0, m_traced = -1;
   Rml::TextureHandle m_texture = 0;
   Rml::CompiledGeometryHandle m_geometry = 0;
   Rml::Vector2f m_size{-1, -1};
};

Rml::ElementInstancerGeneric<KexMovie> g_movie;

// ---- <shop_model objid="N">: the game's own picture of an item ---------------

int (*g_paint)(int, int, int, int, int, uint32_t *) = nullptr;

class KexItemModel : public Rml::Element
{
public:
   explicit KexItemModel(const Rml::String &tag) : Rml::Element(tag) {}
   ~KexItemModel() override { release(); }

protected:
   void OnRender() override
   {
      Rml::Element::OnRender();
      const int objid = GetAttribute<int>("objid", 0);
      const Rml::Vector2f size = GetBox().GetSize(Rml::BoxArea::Content);
      if (!g_paint || objid == 0 || size.x < 4 || size.y < 4)
         return;
      const int w = std::min(512, int(size.x + 0.5f)), h = std::min(512, int(size.y + 0.5f));
      // the chosen one turns (as the classic shop's did); the rest are drawn once
      const bool turning = IsClassSet("help");
      const int angle = turning ? int(Rml::GetSystemInterface()->GetElapsedTime() * 16384.0) & 0xffff : 0x4000;
      if (objid != m_objid || w != m_w || h != m_h || (turning && angle != m_angle)) {
         m_pixels.assign(size_t(w) * h, 0);
         m_ok = g_paint(objid, w, h, angle, turning ? 1 : 0, m_pixels.data()) != 0;
         if (m_ok) {
            if (!m_texture)
               m_texture = kexui::Renderer().CreateDynamicTexture(w, h);
            kexui::Renderer().UpdateDynamicTexture(m_texture, m_pixels.data(), w, h);
         }
         if (w != m_w || h != m_h || !m_geometry) {
            if (m_geometry)
               kexui::Renderer().ReleaseGeometry(m_geometry);
            const Rml::ColourbPremultiplied white(255, 255, 255, 255);
            Rml::Vertex v[4];
            v[0] = {{0, 0}, white, {0, 0}};
            v[1] = {{size.x, 0}, white, {1, 0}};
            v[2] = {{size.x, size.y}, white, {1, 1}};
            v[3] = {{0, size.y}, white, {0, 1}};
            const int idx[6] = {0, 1, 2, 0, 2, 3};
            m_geometry =
               kexui::Renderer().CompileGeometry(Rml::Span<const Rml::Vertex>(v, 4), Rml::Span<const int>(idx, 6));
         }
         m_objid = objid;
         m_w = w;
         m_h = h;
         m_angle = angle;
      }
      if (m_ok && m_texture && m_geometry)
         kexui::Renderer().RenderGeometry(m_geometry, GetAbsoluteOffset(Rml::BoxArea::Content), m_texture);
   }

private:
   void release()
   {
      if (m_geometry)
         kexui::Renderer().ReleaseGeometry(m_geometry);
      if (m_texture)
         kexui::Renderer().ReleaseTexture(m_texture);
      m_geometry = 0;
      m_texture = 0;
   }
   std::vector<uint32_t> m_pixels;
   int m_objid = 0, m_w = 0, m_h = 0, m_angle = -1;
   bool m_ok = false;
   Rml::TextureHandle m_texture = 0;
   Rml::CompiledGeometryHandle m_geometry = 0;
};

Rml::ElementInstancerGeneric<KexItemModel> g_itemModel;

} // namespace

void SetVideoDecoder(void *(*open)(const char *path, int looping),
                     int (*frame)(void *handle, int lastSerial, VideoCopy copy, void *context),
                     void (*close)(void *handle))
{
   g_open = open;
   g_frame = frame;
   g_close = close;
}

// ---- <thief_map>: the map page's picture, as large as fits -------------------

namespace {
std::vector<uint32_t> g_mapPixels;
int g_mapW = 0, g_mapH = 0, g_mapSerial = 0;
MapNoteHooks g_notes;
int g_mapNotesPage = -1;   // (the game's number of the page shown)

// The notes are counted in the classic page's pixels, whatever the picture's
constexpr float kPageW = 552.0f;
constexpr size_t kNoteBytes = 127;

class KexMap;
KexMap *g_map = nullptr;   // (the one last made: a page has one)

// The page, and the notes on it: a click where there is none begins one, on
// one goes on with it; typed until a click elsewhere, Return or Escape
// (Shift+Return: another line). The right button takes one away.
class KexMap : public Rml::Element
{
public:
   explicit KexMap(const Rml::String &tag) : Rml::Element(tag) { g_map = this; }
   ~KexMap() override
   {
      if (g_map == this)
         g_map = nullptr;
      if (m_geometry)
         kexui::Renderer().ReleaseGeometry(m_geometry);
      if (m_texture)
         kexui::Renderer().ReleaseTexture(m_texture);
   }

protected:
   void OnRender() override
   {
      Rml::Element::OnRender();
      if (g_mapPixels.empty())
         return;
      const Rml::Vector2f size = GetBox().GetSize(Rml::BoxArea::Content);
      if (size.x < 4 || size.y < 4)
         return;
      if (m_serial != g_mapSerial) {
         if (!m_texture)
            m_texture = kexui::Renderer().CreateDynamicTexture(g_mapW, g_mapH);
         kexui::Renderer().UpdateDynamicTexture(m_texture, g_mapPixels.data(), g_mapW, g_mapH);
         m_size = Rml::Vector2f(-1, -1);
         m_serial = g_mapSerial;
      }
      if (!m_geometry || size != m_size) {
         if (m_geometry)
            kexui::Renderer().ReleaseGeometry(m_geometry);
         // the page whole, as large as fits, in the middle
         float x, y, w, h;
         place(size, x, y, w, h);
         const Rml::ColourbPremultiplied white(255, 255, 255, 255);
         Rml::Vertex v[4];
         v[0] = {{x, y}, white, {0, 0}};
         v[1] = {{x + w, y}, white, {1, 0}};
         v[2] = {{x + w, y + h}, white, {1, 1}};
         v[3] = {{x, y + h}, white, {0, 1}};
         const int idx[6] = {0, 1, 2, 0, 2, 3};
         m_geometry =
            kexui::Renderer().CompileGeometry(Rml::Span<const Rml::Vertex>(v, 4), Rml::Span<const int>(idx, 6));
         m_size = size;
      }
      kexui::Renderer().RenderGeometry(m_geometry, GetAbsoluteOffset(Rml::BoxArea::Content), m_texture);
   }

   void OnUpdate() override
   {
      Rml::Element::OnUpdate();
      if (m_editing && m_page != g_mapNotesPage)
         finish();
      m_page = g_mapNotesPage;
      const Rml::Vector2f size = GetBox().GetSize(Rml::BoxArea::Content);
      const bool caret = m_editing && std::fmod(Rml::GetSystemInterface()->GetElapsedTime(), 1.0) < 0.6;
      if (!m_dirty && size == m_notesSize && m_notesSerial == g_mapSerial && caret == m_caret)
         return;
      m_dirty = false;
      m_notesSize = size;
      m_notesSerial = g_mapSerial;
      m_caret = caret;
      write_notes(size);
   }

   void ProcessDefaultAction(Rml::Event &ev) override
   {
      Rml::Element::ProcessDefaultAction(ev);
      if (ev == Rml::EventId::Mousedown) {
         float x, y;
         if (!on_page(ev.GetParameter("mouse_x", 0.0f), ev.GetParameter("mouse_y", 0.0f), x, y))
            return;
         const int button = ev.GetParameter("button", 0);
         if (button == 0)
            write_at(x, y);
         else if (button == 1)
            clear_at(x, y);
      } else if (ev == Rml::EventId::Blur)
         finish();
      else if (m_editing && ev == Rml::EventId::Textinput) {
         const Rml::String text = ev.GetParameter("text", Rml::String());
         if (!text.empty() && (unsigned char)text[0] >= 32)
            type(text);
      }
   }

public:
   void Pad(bool clear)
   {
      Rml::Context *ctx = GetContext();
      float x, y;
      int mx = 0, my = 0;
      MousePosition(mx, my);
      if (!ctx || !on_page(float(mx), float(my), x, y))
         return;
      if (clear)
         clear_at(x, y);
      else if (m_editing)
         finish();
      else
         write_at(x, y);
   }
   bool Editing() const { return m_editing; }
   void Key(int k)
   {
      if (k == Rml::Input::KI_BACK || k == Rml::Input::KI_DELETE) {
         while (!m_text.empty() && ((unsigned char)m_text.back() & 0xc0) == 0x80)
            m_text.pop_back();
         if (!m_text.empty())
            m_text.pop_back();
         keep();
      } else if (k == Rml::Input::KI_RETURN || k == Rml::Input::KI_NUMPADENTER)
         type("\n");
   }
   void Finish() { finish(); }

private:
   // where the page is in the element: whole, as large as fits, in the middle
   static void place(Rml::Vector2f size, float &x, float &y, float &w, float &h)
   {
      const float fit = std::min(size.x / g_mapW, size.y / g_mapH);
      w = g_mapW * fit;
      h = g_mapH * fit;
      x = (size.x - w) / 2;
      y = (size.y - h) / 2;
   }

   // a place on the screen, in the classic page's pixels
   bool on_page(float sx, float sy, float &px, float &py)
   {
      if (g_mapPixels.empty() || !g_notes.count)
         return false;
      const Rml::Vector2f size = GetBox().GetSize(Rml::BoxArea::Content), at = GetAbsoluteOffset(Rml::BoxArea::Content);
      float x, y, w, h;
      place(size, x, y, w, h);
      px = (sx - at.x - x) / w * kPageW;
      py = (sy - at.y - y) / w * kPageW;
      return px >= 0 && py >= 0 && px < kPageW && py < kPageW * h / w;
   }

   // the note there, -1 for none
   int note_at(float px, float py)
   {
      const Rml::Vector2f size = GetBox().GetSize(Rml::BoxArea::Content);
      float x, y, w, h;
      place(size, x, y, w, h);
      const float one = kPageW / w;   // (a pixel of ours in the page's)
      for (int i = g_notes.count() - 1; i >= 0; --i) {
         int page, nx, ny;
         const char *text = "";
         if (!g_notes.get(i, &page, &nx, &ny, &text) || page != g_mapNotesPage)
            continue;
         float tw = 0, th = 0;
         extent(text, tw, th);
         tw = std::max(tw * one, 8.0f);
         th = std::max(th * one, 8.0f);
         if (px >= nx - tw / 2 - 2 && px < nx + tw / 2 + 2 && py >= ny - 2 && py < ny + th + 2)
            return i;
      }
      return -1;
   }

   // a note's size as it is written: its element's
   void extent(const std::string &text, float &w, float &h)
   {
      w = h = 0;
      Rml::Element *like = nullptr;
      for (int i = 0; i < GetNumChildren(); ++i)
         if (GetChild(i)->GetTagName() == "map_note")
            like = GetChild(i);
      if (!like)
         return;
      const float line = like->GetLineHeight();
      size_t a = 0;
      while (a <= text.size()) {
         size_t b = text.find('\n', a);
         if (b == std::string::npos)
            b = text.size();
         w = std::max(w, float(Rml::ElementUtilities::GetStringWidth(like, text.substr(a, b - a))));
         h += line;
         a = b + 1;
      }
   }

   void write_at(float px, float py)
   {
      const int at = note_at(px, py);
      if (m_editing && at >= 0 && at == m_note)
         return;
      finish();
      // (one gone empty was before it: found again)
      m_note = note_at(px, py);
      m_text.clear();
      if (m_note >= 0) {
         int page, x, y;
         const char *text = "";
         g_notes.get(m_note, &page, &x, &y, &text);
         m_x = x;
         m_y = y;
         m_text = text;
      } else {
         m_x = int(px + 0.5f);
         m_y = int(py + 0.5f);
      }
      m_editing = m_dirty = true;
      m_page = g_mapNotesPage;
      Focus();
   }

   void clear_at(float px, float py)
   {
      finish();
      const int at = note_at(px, py);
      if (at >= 0)
         g_notes.remove(at);
      m_dirty = true;
   }

   void type(const std::string &text)
   {
      if (m_text.size() + text.size() > kNoteBytes)
         return;
      m_text += text;
      keep();
   }

   // (kept as it is typed: leaving the page any way loses nothing)
   void keep()
   {
      m_dirty = true;
      if (m_note >= 0)
         g_notes.text(m_note, m_text.c_str());
      else if (!m_text.empty())
         m_note = g_notes.add(m_page, m_x, m_y, m_text.c_str());
   }

   void finish()
   {
      if (!m_editing)
         return;
      m_editing = false;
      m_dirty = true;
      if (m_note >= 0 && m_text.find_first_not_of(" \n") == std::string::npos)
         g_notes.remove(m_note);
      m_note = -1;
      m_text.clear();
   }

   void write_notes(Rml::Vector2f size)
   {
      while (GetNumChildren() > 0)
         RemoveChild(GetFirstChild());
      if (g_mapPixels.empty() || !g_notes.count || size.x < 4 || size.y < 4 || !GetOwnerDocument())
         return;
      float x, y, w, h;
      place(size, x, y, w, h);
      const auto put = [&](const std::string &text, int nx, int ny) {
         Rml::ElementPtr note = GetOwnerDocument()->CreateElement("map_note");
         // (its middle where it was put: a box as wide as the page about it)
         char css[400];
         snprintf(css, sizeof(css),
                  "position:absolute;display:block;pointer-events:none;white-space:pre;text-align:center;"
                  "width:%.1fpx;left:%.1fpx;top:%.1fpx;font-size:%.1fpx;line-height:1.15em;color:#140c04;font-family:Marcellus;"
                  "font-effect:glow(%.0fpx %.0fpx 0px 0px #f2ebd0);",
                  w, x + nx * w / kPageW - w / 2, y + ny * w / kPageW, 16.0f * w / kPageW, std::max(1.0f, w / kPageW * 0.6f),
                  std::max(2.0f, w / kPageW * 1.6f));
         note->SetAttribute("style", css);
         Rml::Element *e = AppendChild(std::move(note));
         size_t a = 0;
         for (bool first = true; a <= text.size(); first = false) {
            size_t b = text.find('\n', a);
            if (b == std::string::npos)
               b = text.size();
            if (!first)
               e->AppendChild(GetOwnerDocument()->CreateElement("br"));
            e->AppendChild(GetOwnerDocument()->CreateTextNode(text.substr(a, b - a)));
            a = b + 1;
         }
      };
      for (int i = 0; i < g_notes.count(); ++i) {
         int page, nx, ny;
         const char *text = "";
         if (g_notes.get(i, &page, &nx, &ny, &text) && page == g_mapNotesPage && !(m_editing && i == m_note))
            put(text, nx, ny);
      }
      // (the one being written, last: extent() measures by it too)
      put(m_editing ? m_text + (m_caret ? "|" : " ") : std::string(), m_editing ? m_x : 0, m_editing ? m_y : 0);
   }

   int m_serial = -1;
   Rml::TextureHandle m_texture = 0;
   Rml::CompiledGeometryHandle m_geometry = 0;
   Rml::Vector2f m_size{-1, -1};

   bool m_editing = false, m_dirty = true, m_caret = false;
   int m_note = -1, m_x = 0, m_y = 0, m_page = -1, m_notesSerial = -1;
   std::string m_text;
   Rml::Vector2f m_notesSize{-1, -1};
};

Rml::ElementInstancerGeneric<KexMap> g_mapElement;
} // namespace

void SetMapNoteHooks(const MapNoteHooks &hooks) { g_notes = hooks; }
void ThiefSetMapNotesPage(int page) { g_mapNotesPage = page; }

// (kexui.cpp, before the page has a key: true, it was the note's)
bool MapNoteKey(int key, bool shift)
{
   if (!g_map || !g_map->Editing())
      return false;
   if (key == Rml::Input::KI_ESCAPE || ((key == Rml::Input::KI_RETURN || key == Rml::Input::KI_NUMPADENTER) && !shift))
      g_map->Finish();
   else
      g_map->Key(key);
   return true;
}

bool MapNotePad(bool clear)
{
   if (!g_map || !g_map->IsVisible(true))
      return false;
   g_map->Pad(clear);
   return true;
}

void ThiefSetMapPicture(const uint32_t *rgba, int w, int h)
{
   if (!rgba || w <= 0 || h <= 0) {
      g_mapPixels.clear();
      return;
   }
   // (premultiplied, as the renderer has its pictures)
   g_mapPixels.resize(size_t(w) * h);
   for (size_t i = 0; i < g_mapPixels.size(); ++i) {
      const uint32_t c = rgba[i], a = c >> 24;
      g_mapPixels[i] = a == 255 ? c
                                : (((c & 255) * a / 255) | ((((c >> 8) & 255) * a / 255) << 8) |
                                   ((((c >> 16) & 255) * a / 255) << 16) | (a << 24));
   }
   g_mapW = w;
   g_mapH = h;
   ++g_mapSerial;
}

void SetItemPainter(int (*paint)(int objid, int w, int h, int angle, int turning, uint32_t *rgba)) { g_paint = paint; }

void RegisterMovieElement()
{
   Rml::Factory::RegisterElementInstancer("kex_movie", &g_movie);
   Rml::Factory::RegisterElementInstancer("shop_model", &g_itemModel);
   Rml::Factory::RegisterElementInstancer("thief_map", &g_mapElement);
}

} // namespace kexui
