// The Remastered menus' renderer: RmlUi drawn in software into an RGBA image,
// which either renderer (OpenGL or the path tracer) then shows as it shows a
// movie frame. A menu is a handful of pictures and some text: no GPU needed,
// and one renderer for both backends.
#pragma once
#include <RmlUi/Core/RenderInterface.h>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace kexui {

// An image: RGBA, alpha premultiplied, with its smaller copies (mip levels).
struct Image
{
   int w = 0, h = 0;
   std::vector<std::vector<uint32_t>> levels;   // [0] full size
   bool dynamic = false;                        // (a movie's: replaced each frame)
};

// Reads an image file (DDS, PNG, TGA, JPEG) as premultiplied RGBA with mips.
bool LoadImageFile(const std::string &path, Image &out);
bool LoadImageData(const unsigned char *data, size_t size, Image &out);
void BuildMips(Image &img);

class SoftwareRenderer : public Rml::RenderInterface
{
public:
   // where "/menu/..." paths start
   std::function<bool(const std::string &, std::string &)> read;

   void Begin(int width, int height);   // a frame: cleared to transparent black
   void Finish();                       // the frame's triangles drawn (on all cores)
   const uint32_t *Pixels() const { return m_fb.data(); }
   int Width() const { return m_w; }
   int Height() const { return m_h; }

   // a texture whose pixels the host changes (a movie)
   Rml::TextureHandle CreateDynamicTexture(int w, int h);
   void UpdateDynamicTexture(Rml::TextureHandle t, const uint32_t *rgba, int w, int h);

   Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex> vertices,
                                               Rml::Span<const int> indices) override;
   void RenderGeometry(Rml::CompiledGeometryHandle geometry, Rml::Vector2f translation,
                       Rml::TextureHandle texture) override;
   void ReleaseGeometry(Rml::CompiledGeometryHandle geometry) override;
   Rml::TextureHandle LoadTexture(Rml::Vector2i &dimensions, const Rml::String &source) override;
   Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> source, Rml::Vector2i dimensions) override;
   void ReleaseTexture(Rml::TextureHandle texture) override;
   void EnableScissorRegion(bool enable) override;
   void SetScissorRegion(Rml::Rectanglei region) override;
   void EnableClipMask(bool enable) override;
   void RenderToClipMask(Rml::ClipMaskOperation operation, Rml::CompiledGeometryHandle geometry,
                         Rml::Vector2f translation) override;
   void SetTransform(const Rml::Matrix4f *transform) override;

private:
   struct Geometry
   {
      std::vector<Rml::Vertex> vertices;
      std::vector<int> indices;
   };
   enum class Target { Colour, Mask };
   // A triangle ready to fill: its box on screen (clipped), its edges and
   // the planes of its colour and texture coordinates.
   struct Tri
   {
      int x0, y0, x1, y1;
      float A[3], B[3], C[3], bias[3];
      float col[4][3];   // r g b a: per pixel across, down, at 0
      float uv[2][3];
      const Image *tex;
      int level;
      bool flat;
      Target target;
      bool maskOn;
      uint8_t maskRef, maskValue;
      int fill;          // >= 0: not a triangle, the mask filled with this
   };
   void Draw(const Geometry &g, Rml::Vector2f translation, const Image *tex, Target target, uint8_t maskValue);
   void FillBand(int y0, int y1);
   std::vector<Tri> m_tris;
   std::vector<Geometry *> m_deadGeometry;
   std::vector<Image *> m_deadImages;

   int m_w = 0, m_h = 0;
   std::vector<uint32_t> m_fb;
   std::vector<uint8_t> m_mask;
   bool m_maskOn = false;
   uint8_t m_maskRef = 0;
   bool m_scissorOn = false;
   Rml::Rectanglei m_scissor;
   bool m_transformOn = false;
   float m_transform[16] = {};
};

} // namespace kexui
