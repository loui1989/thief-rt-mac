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

} // namespace

void SetVideoDecoder(void *(*open)(const char *path, int looping),
                     int (*frame)(void *handle, int lastSerial, VideoCopy copy, void *context),
                     void (*close)(void *handle))
{
   g_open = open;
   g_frame = frame;
   g_close = close;
}

void RegisterMovieElement() { Rml::Factory::RegisterElementInstancer("kex_movie", &g_movie); }

} // namespace kexui
