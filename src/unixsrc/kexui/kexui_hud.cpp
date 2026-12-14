// Text over the game (the subtitles), drawn as the menus draw theirs: a
// second RmlUi context of its own, with its own software renderer, laid out
// and drawn only when the text changes.
#include "kexui.h"
#include "kexui_internal.h"
#include "kexui_raster.h"

#include <RmlUi/Core.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace kexui {

std::string Translate(const std::string &token);

namespace {

SoftwareRenderer g_hudRenderer;
Rml::Context *g_hud = nullptr;
Rml::ElementDocument *g_doc = nullptr;
std::vector<uint8_t> g_out;

const char *const kHudDoc = R"(<rml><head><style>
body {
   font-family: "Atkinson Hyperlegible Next";
   font-weight: normal;
   font-size: 34dp;
   color: #f2eee4;
   width: 100%;
   text-align: center;
   margin: 0;
   padding: 0;
}
sub_box {
   display: inline-block;
   padding: 10dp 22dp 12dp 22dp;
   background-color: #000000a8;
   border-radius: 8dp;
   line-height: 1.3;
}
sub_name { color: #e8c36a; }
sub_line { display: block; }
sub_cc { color: #b9b4a8; font-style: italic; }
</style></head><body id="hud"></body></rml>)";

bool ready()
{
   if (g_hud)
      return true;
   if (!Ready())
      return false;
   g_hudRenderer.read = [](const std::string &src, std::string &out) { return ReadData(src, out); };
   g_hud = Rml::CreateContext("hud", Rml::Vector2i(1920, 400), &g_hudRenderer);
   if (!g_hud)
      return false;
   g_doc = g_hud->LoadDocumentFromMemory(kHudDoc, "[hud]");
   if (!g_doc)
      return false;
   g_doc->Show(Rml::ModalFlag::None, Rml::FocusFlag::None);
   return true;
}

} // namespace

const uint8_t *RasterText(const char *rml, int width, float scale, int *outW, int *outH)
{
   *outW = *outH = 0;
   if (!rml || !*rml || width <= 0 || !ready())
      return nullptr;
   const int height = std::max(64, int(400.0f * scale));
   if (g_hud->GetDimensions() != Rml::Vector2i(width, height))
      g_hud->SetDimensions(Rml::Vector2i(width, height));
   g_hud->SetDensityIndependentPixelRatio(scale);
   // (a line no wider than three quarters of the picture, in pixels -- as a
   // percentage the box came out as narrow as its longest word)
   std::string text = rml;
   char box[96];
   snprintf(box, sizeof(box), "<sub_box style=\"max-width: %dpx;\">", int(width * 0.76f));
   for (size_t at = text.find("<sub_box>"); at != std::string::npos; at = text.find("<sub_box>", at + 1))
      text.replace(at, 9, box);
   g_doc->SetInnerRML(text);
   g_hud->Update();
   g_hudRenderer.Begin(width, height);
   g_hud->Render();
   g_hudRenderer.Finish();
   // what was drawn: its rows and columns, the rest cut away
   const uint32_t *px = g_hudRenderer.Pixels();
   int x0 = width, x1 = -1, y0 = height, y1 = -1;
   for (int y = 0; y < height; ++y)
      for (int x = 0; x < width; ++x)
         if (px[size_t(y) * width + x] >> 24) {
            x0 = std::min(x0, x), x1 = std::max(x1, x);
            y0 = std::min(y0, y), y1 = std::max(y1, y);
         }
   if (x1 < x0 || y1 < y0)
      return nullptr;
   const int w = x1 - x0 + 1, h = y1 - y0 + 1;
   g_out.resize(size_t(w) * h * 4);
   for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
         const uint32_t c = px[size_t(y0 + y) * width + x0 + x];
         const unsigned a = c >> 24;
         uint8_t *o = &g_out[(size_t(y) * w + x) * 4];
         for (int i = 0; i < 3; ++i) {
            const unsigned v = (c >> (i * 8)) & 0xff;
            o[i] = uint8_t(a ? std::min(255u, (v * 255 + a / 2) / a) : 0);
         }
         o[3] = uint8_t(a);
      }
   *outW = w;
   *outH = h;
   return g_out.data();
}

const char *TranslateKey(const char *token)
{
   static std::string s;
   s = Translate(token ? token : "");
   return s.c_str();
}

const char *ReadMenuFile(const char *path, int *size)
{
   static std::string s;
   *size = 0;
   if (!path || !ReadData(path, s))
      return nullptr;
   *size = int(s.size());
   return s.data();
}

const char *MenuFilePath(const char *path)
{
   static std::string s;
   s = path ? DiskFile(path) : "";
   return s.empty() ? nullptr : s.c_str();
}

void HudShutdown()
{
   if (g_hud)
      Rml::RemoveContext("hud");
   g_hud = nullptr;
   g_doc = nullptr;
}

} // namespace kexui
