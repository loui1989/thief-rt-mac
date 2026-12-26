#include <dds.h>

#include <allocapi.h>
#include <bitmap.h>
#include <resbastm.h>
#include <restruecolor.h>

#include <cstring>
#include <limits>
#include <vector>
#include <chrono>

// BC1-BC5 and BC7 blocks (DX10 DDS files: Thief Gold Remastered's textures are all
// BC7): iOrange's bcdec, MIT or Unlicense (3rdparty/bcdec)
#define BCDEC_STATIC
#define BCDEC_IMPLEMENTATION
#include <bcdec.h>

#ifndef NO_DB_MEM
// Must be last header
#include <memall.h>
#include <dbmem.h>
#endif

namespace
{
constexpr uint32 MakeFourCc(char a, char b, char c, char d)
{
   return static_cast<uint32>(static_cast<uint8>(a)) |
      (static_cast<uint32>(static_cast<uint8>(b)) << 8) |
      (static_cast<uint32>(static_cast<uint8>(c)) << 16) |
      (static_cast<uint32>(static_cast<uint8>(d)) << 24);
}

uint16 ReadLe16(const uint8* source)
{
   return static_cast<uint16>(source[0] |
      (static_cast<uint16>(source[1]) << 8));
}

uint32 ReadLe32(const uint8* source)
{
   return static_cast<uint32>(source[0]) |
      (static_cast<uint32>(source[1]) << 8) |
      (static_cast<uint32>(source[2]) << 16) |
      (static_cast<uint32>(source[3]) << 24);
}

struct RgbaPixel
{
   uint8 r;
   uint8 g;
   uint8 b;
   uint8 a;
};

RgbaPixel Decode565(uint16 value)
{
   RgbaPixel pixel{};
   pixel.r = static_cast<uint8>(((value >> 11) & 31) * 255 / 31);
   pixel.g = static_cast<uint8>(((value >> 5) & 63) * 255 / 63);
   pixel.b = static_cast<uint8>((value & 31) * 255 / 31);
   pixel.a = 255;
   return pixel;
}

uint8 ExpandMasked(uint32 value, uint32 mask, uint8 defaultValue)
{
   if (!mask)
      return defaultValue;

   unsigned shift = 0;
   while (((mask >> shift) & 1) == 0)
      ++shift;
   const uint32 normalizedMask = mask >> shift;
   const uint32 component = (value & mask) >> shift;
   return static_cast<uint8>((static_cast<uint64_t>(component) * 255u +
      normalizedMask / 2u) / normalizedMask);
}

void DecodeColorBlock(const uint8* block, bool dxt1,
                      RgbaPixel* output)
{
   const uint16 color0 = ReadLe16(block);
   const uint16 color1 = ReadLe16(block + 2);
   RgbaPixel colors[4] = { Decode565(color0), Decode565(color1), {}, {} };

   if (!dxt1 || color0 > color1)
   {
      colors[2] = {
         static_cast<uint8>((2 * colors[0].r + colors[1].r) / 3),
         static_cast<uint8>((2 * colors[0].g + colors[1].g) / 3),
         static_cast<uint8>((2 * colors[0].b + colors[1].b) / 3), 255 };
      colors[3] = {
         static_cast<uint8>((colors[0].r + 2 * colors[1].r) / 3),
         static_cast<uint8>((colors[0].g + 2 * colors[1].g) / 3),
         static_cast<uint8>((colors[0].b + 2 * colors[1].b) / 3), 255 };
   }
   else
   {
      colors[2] = {
         static_cast<uint8>((colors[0].r + colors[1].r) / 2),
         static_cast<uint8>((colors[0].g + colors[1].g) / 2),
         static_cast<uint8>((colors[0].b + colors[1].b) / 2), 255 };
      colors[3] = { 0, 0, 0, 0 };
   }

   const uint32 indices = ReadLe32(block + 4);
   for (unsigned i = 0; i < 16; ++i)
      output[i] = colors[(indices >> (i * 2)) & 3];
}

void DecodeDxt3Alpha(const uint8* block, RgbaPixel* output)
{
   for (unsigned i = 0; i < 16; ++i)
   {
      const uint8 nibble = static_cast<uint8>(
         (block[i / 2] >> ((i & 1) * 4)) & 15);
      output[i].a = static_cast<uint8>(nibble * 17);
   }
}

void DecodeDxt5Alpha(const uint8* block, RgbaPixel* output)
{
   uint8 alpha[8] = { block[0], block[1] };
   if (alpha[0] > alpha[1])
   {
      for (unsigned i = 1; i <= 6; ++i)
         alpha[i + 1] = static_cast<uint8>(
            ((7 - i) * alpha[0] + i * alpha[1]) / 7);
   }
   else
   {
      for (unsigned i = 1; i <= 4; ++i)
         alpha[i + 1] = static_cast<uint8>(
            ((5 - i) * alpha[0] + i * alpha[1]) / 5);
      alpha[6] = 0;
      alpha[7] = 255;
   }

   uint64_t indices = 0;
   for (unsigned i = 0; i < 6; ++i)
      indices |= static_cast<uint64_t>(block[i + 2]) << (i * 8);
   for (unsigned i = 0; i < 16; ++i)
      output[i].a = alpha[(indices >> (i * 3)) & 7];
}

bool DecodeBlocks(const uint8* source, size_t sourceSize, uint32 fourCc,
                  unsigned width, unsigned height,
                  std::vector<RgbaPixel>* pixels)
{
   const bool dxt1 = fourCc == MakeFourCc('D', 'X', 'T', '1');
   const bool dxt3 = fourCc == MakeFourCc('D', 'X', 'T', '3');
   const bool dxt5 = fourCc == MakeFourCc('D', 'X', 'T', '5');
   if (!dxt1 && !dxt3 && !dxt5)
      return false;

   const size_t blockBytes = dxt1 ? 8 : 16;
   const size_t blocksWide = (static_cast<size_t>(width) + 3) / 4;
   const size_t blocksHigh = (static_cast<size_t>(height) + 3) / 4;
   if (blocksWide > std::numeric_limits<size_t>::max() / blocksHigh ||
       blocksWide * blocksHigh > sourceSize / blockBytes)
      return false;

   for (size_t blockY = 0; blockY < blocksHigh; ++blockY)
   {
      for (size_t blockX = 0; blockX < blocksWide; ++blockX)
      {
         const uint8* block = source +
            (blockY * blocksWide + blockX) * blockBytes;
         RgbaPixel decoded[16]{};
         DecodeColorBlock(block + (dxt1 ? 0 : 8), dxt1, decoded);
         if (dxt3)
            DecodeDxt3Alpha(block, decoded);
         else if (dxt5)
            DecodeDxt5Alpha(block, decoded);

         for (unsigned y = 0; y < 4; ++y)
         {
            const size_t destinationY = blockY * 4 + y;
            if (destinationY >= height)
               break;
            for (unsigned x = 0; x < 4; ++x)
            {
               const size_t destinationX = blockX * 4 + x;
               if (destinationX < width)
                  (*pixels)[destinationY * width + destinationX] =
                     decoded[y * 4 + x];
            }
         }
      }
   }
   return true;
}

bool DecodeRgb(const uint8* source, size_t sourceSize, unsigned width,
               unsigned height, unsigned bitsPerPixel, uint32 redMask,
               uint32 greenMask, uint32 blueMask, uint32 alphaMask,
               std::vector<RgbaPixel>* pixels)
{
   if (bitsPerPixel != 24 && bitsPerPixel != 32)
      return false;
   const size_t bytesPerPixel = bitsPerPixel / 8;
   const size_t rowBytes = (static_cast<size_t>(width) * bytesPerPixel + 3) &
                           ~static_cast<size_t>(3);
   if (rowBytes > sourceSize || height > sourceSize / rowBytes)
      return false;

   for (unsigned y = 0; y < height; ++y)
   {
      const uint8* row = source + static_cast<size_t>(y) * rowBytes;
      for (unsigned x = 0; x < width; ++x)
      {
         const uint8* encoded = row + static_cast<size_t>(x) * bytesPerPixel;
         uint32 value = static_cast<uint32>(encoded[0]) |
            (static_cast<uint32>(encoded[1]) << 8) |
            (static_cast<uint32>(encoded[2]) << 16);
         if (bytesPerPixel == 4)
            value |= static_cast<uint32>(encoded[3]) << 24;
         (*pixels)[static_cast<size_t>(y) * width + x] = {
            ExpandMasked(value, redMask, 0),
            ExpandMasked(value, greenMask, 0),
            ExpandMasked(value, blueMask, 0),
            ExpandMasked(value, alphaMask, 255) };
      }
   }
   return true;
}

// A DX10 DDS's image (its DXGI format): the block formats bcdec decodes, and plain
// 8-bit RGBA and BGRA. Each block is written as 4x4 RGBA into a scratch block, then
// copied in (the image's edges cut)
bool DecodeDxgi(const uint8* source, size_t sourceSize, uint32 dxgi,
                unsigned width, unsigned height, std::vector<RgbaPixel>* pixels)
{
   if (dxgi == 28 || dxgi == 29 || dxgi == 87 || dxgi == 91)
   {
      const bool bgra = dxgi == 87 || dxgi == 91;
      const size_t count = static_cast<size_t>(width) * height;
      if (count > sourceSize / 4)
         return false;
      for (size_t i = 0; i < count; ++i)
      {
         const uint8* p = source + i * 4;
         (*pixels)[i] = bgra ? RgbaPixel{p[2], p[1], p[0], p[3]}
                             : RgbaPixel{p[0], p[1], p[2], p[3]};
      }
      return true;
   }
   int kind;
   size_t blockBytes;
   switch (dxgi)
   {
   case 70: case 71: case 72: kind = 1; blockBytes = 8; break;    // BC1
   case 73: case 74: case 75: kind = 2; blockBytes = 16; break;   // BC2
   case 76: case 77: case 78: kind = 3; blockBytes = 16; break;   // BC3
   case 79: case 80: kind = 4; blockBytes = 8; break;             // BC4 (grey)
   case 82: case 83: kind = 5; blockBytes = 16; break;            // BC5 (red, green)
   case 97: case 98: case 99: kind = 7; blockBytes = 16; break;   // BC7
   default: return false;
   }
   const size_t blocksWide = (static_cast<size_t>(width) + 3) / 4;
   const size_t blocksHigh = (static_cast<size_t>(height) + 3) / 4;
   if (blocksWide > std::numeric_limits<size_t>::max() / blocksHigh ||
       blocksWide * blocksHigh > sourceSize / blockBytes)
      return false;
   for (size_t blockY = 0; blockY < blocksHigh; ++blockY)
   {
      for (size_t blockX = 0; blockX < blocksWide; ++blockX)
      {
         const uint8* block = source + (blockY * blocksWide + blockX) * blockBytes;
         uint8 rgba[16 * 4];
         if (kind == 4 || kind == 5)
         {
            uint8 two[16 * 2] = {};
            if (kind == 4) bcdec_bc4(block, two, 4);
            else bcdec_bc5(block, two, 8);
            for (int i = 0; i < 16; ++i)
            {
               const uint8 r = kind == 4 ? two[i] : two[i * 2];
               const uint8 g = kind == 4 ? two[i] : two[i * 2 + 1];
               const uint8 b = kind == 4 ? two[i] : 0;
               rgba[i * 4] = r; rgba[i * 4 + 1] = g; rgba[i * 4 + 2] = b; rgba[i * 4 + 3] = 255;
            }
         }
         else
         {
            switch (kind)
            {
            case 1: bcdec_bc1(block, rgba, 16); break;
            case 2: bcdec_bc2(block, rgba, 16); break;
            case 3: bcdec_bc3(block, rgba, 16); break;
            default: bcdec_bc7(block, rgba, 16); break;
            }
         }
         for (unsigned y = 0; y < 4; ++y)
         {
            const size_t destinationY = blockY * 4 + y;
            if (destinationY >= height)
               break;
            for (unsigned x = 0; x < 4; ++x)
            {
               const size_t destinationX = blockX * 4 + x;
               if (destinationX < width)
               {
                  const uint8* p = rgba + (y * 4 + x) * 4;
                  (*pixels)[destinationY * width + destinationX] = {p[0], p[1], p[2], p[3]};
               }
            }
         }
      }
   }
   return true;
}

uint16 Pack565(const RgbaPixel& pixel)
{
   return static_cast<uint16>(((pixel.r >> 3) << 11) |
                              ((pixel.g >> 2) << 5) |
                              (pixel.b >> 3));
}

uint16 Pack1555(const RgbaPixel& pixel)
{
   if (pixel.a < 128)
      return 0;
   return static_cast<uint16>(0x8000 | ((pixel.r >> 3) << 10) |
                              ((pixel.g >> 3) << 5) | (pixel.b >> 3));
}

uint16 Pack4444(const RgbaPixel& pixel)
{
   if (pixel.a < 8)
      return 0;
   return static_cast<uint16>(((pixel.a >> 4) << 12) |
                              ((pixel.r >> 4) << 8) |
                              ((pixel.g >> 4) << 4) | (pixel.b >> 4));
}
}

static grs_bitmap* ResDdsReadImageImpl(IStoreStream* pStream,
                            IResMemOverride* pResMem)
{
   if (!pStream || !pResMem || pStream->GetSize() < 128)
      return nullptr;

   uint8 header[128]{};
   pStream->SetPos(0);
   if (pStream->Read(sizeof(header), reinterpret_cast<char*>(header)) !=
          sizeof(header) ||
       std::memcmp(header, "DDS ", 4) != 0 || ReadLe32(header + 4) != 124 ||
       ReadLe32(header + 76) != 32)
      return nullptr;

   const uint32 height = ReadLe32(header + 12);
   const uint32 width = ReadLe32(header + 16);
   if (!width || !height ||
       width > static_cast<uint32>(std::numeric_limits<int>::max()) ||
       height > static_cast<uint32>(std::numeric_limits<int>::max()) ||
       static_cast<size_t>(width) >
          std::numeric_limits<size_t>::max() / height)
      return nullptr;

   const long streamSize = pStream->GetSize();
   const size_t encodedSize = static_cast<size_t>(streamSize - 128);
   std::vector<uint8> encoded(encodedSize);
   if (pStream->Read(static_cast<long>(encodedSize),
                     reinterpret_cast<char*>(encoded.data())) !=
       static_cast<long>(encodedSize))
      return nullptr;

   const size_t pixelCount = static_cast<size_t>(width) * height;
   std::vector<RgbaPixel> pixels(pixelCount);
   const uint32 pixelFlags = ReadLe32(header + 80);
   bool decoded = false;
   if (pixelFlags & 0x4)
   {
      const uint32 fourCc = ReadLe32(header + 84);
      if (fourCc == MakeFourCc('D', 'X', '1', '0'))
      {
         // (the DX10 header after the DDS one: its DXGI format first, 20 bytes)
         if (encoded.size() >= 20)
         {
            const uint32 dxgi = ReadLe32(encoded.data());
            decoded = DecodeDxgi(encoded.data() + 20, encoded.size() - 20, dxgi,
                                 width, height, &pixels);
            if (!decoded)
               Warning(("Unsupported DDS format (DXGI %u)\n", dxgi));
         }
      }
      else
      {
         decoded = DecodeBlocks(encoded.data(), encoded.size(), fourCc,
                                width, height, &pixels);
         if (!decoded)
            Warning(("Unsupported DDS compression %.4s\n", header + 84));
      }
   }
   else if (pixelFlags & 0x40)
   {
      decoded = DecodeRgb(encoded.data(), encoded.size(), width, height,
         ReadLe32(header + 88), ReadLe32(header + 92),
         ReadLe32(header + 96), ReadLe32(header + 100),
         ReadLe32(header + 104), &pixels);
   }
   if (!decoded)
      return nullptr;

   // (block compression's noise in an opaque texture's alpha -- Nightdive's
   // BC7 walls and models: 254 here and there -- taken as opaque: else the
   // texture is a see-through one, its walls let light and the guards'
   // sight through, its models drawn blended)
   for (auto& pixel : pixels)
   {
      if (pixel.a >= 248)
         pixel.a = 255;
      else if (pixel.a <= 7)
         pixel.a = 0;
   }
   bool hasAlpha = false;
   bool hasPartialAlpha = false;
   for (const auto& pixel : pixels)
   {
      if (pixel.a != 255)
      {
         hasAlpha = true;
         if (pixel.a != 0)
            hasPartialAlpha = true;
      }
   }

   if (pixelCount >
       (std::numeric_limits<size_t>::max() - sizeof(grs_bitmap)) /
          sizeof(uint16))
      return nullptr;
   // the 16-bit pixels, then the image's own RGBA (restruecolor.h)
   const size_t allocationSize = sizeof(grs_bitmap) +
                                 pixelCount * (sizeof(uint16) + 4);
   if (allocationSize > std::numeric_limits<ulong>::max())
      return nullptr;

   LGALLOC_PUSH_CREDIT();
   auto* bitmap = reinterpret_cast<grs_bitmap*>(
      pResMem->ResMalloc(static_cast<ulong>(allocationSize)));
   LGALLOC_POP_CREDIT();
   if (!bitmap)
      return nullptr;

   auto* output = reinterpret_cast<uint16*>(&bitmap[1]);
   for (size_t i = 0; i < pixelCount; ++i)
      output[i] = hasPartialAlpha ? Pack4444(pixels[i]) :
                  hasAlpha ? Pack1555(pixels[i]) : Pack565(pixels[i]);
   auto* trueColor = reinterpret_cast<uint8*>(output + pixelCount);
   for (size_t i = 0; i < pixelCount; ++i)
   {
      trueColor[i * 4] = pixels[i].r; trueColor[i * 4 + 1] = pixels[i].g;
      trueColor[i * 4 + 2] = pixels[i].b; trueColor[i * 4 + 3] = pixels[i].a;
   }

   gr_init_bitmap(bitmap, reinterpret_cast<uint8*>(output), BMT_FLAT16,
      hasPartialAlpha ? BMF_RGB_4444 :
      hasAlpha ? BMF_RGB_1555 : BMF_RGB_565,
      static_cast<int>(width), static_cast<int>(height));
   ResTrueColorRegister(bitmap, trueColor);
   return bitmap;
}

// A true-colour image (a DDS's: its 16-bit pixels, then its RGBA) halved in
// place until no side is over maxSide, a box filter; nonzero if it was. For
// an animated model texture's frames (anim_txt.c): the Thief II HD Mod's
// grass, 98 frames of 2048 pixels, each converted and given to the renderer
// the first time it came round -- 40 to 90 ms a frame for the first loops.
// (Its memory stays as it was; what it is drawn from is a quarter of it.)
extern "C" int ResImageShrinkTrueColor(grs_bitmap* bm, int maxSide)
{
   if (!bm || bm->type != BMT_FLAT16 || maxSide < 16)
      return 0;
   uint8* rgba = const_cast<uint8*>(ResTrueColorFind(bm));
   int w = bm->w, h = bm->h;
   if (!rgba || (w <= maxSide && h <= maxSide) || bm->row != w * 2 ||
       rgba != bm->bits + static_cast<size_t>(w) * h * 2)
      return 0;   // (laid out as ResDdsReadImage makes them only)
   while ((w > maxSide || h > maxSide) && w >= 2 && h >= 2)
   {
      const int nw = w / 2, nh = h / 2;
      // (each pixel written before or at what it is made from)
      for (int y = 0; y < nh; ++y)
         for (int x = 0; x < nw; ++x)
         {
            const uint8* a = rgba + (static_cast<size_t>(2 * y) * w + 2 * x) * 4;
            const uint8* b = a + static_cast<size_t>(w) * 4;
            uint8* d = rgba + (static_cast<size_t>(y) * nw + x) * 4;
            const unsigned alpha = a[3] + a[7] + b[3] + b[7];
            for (int c = 0; c < 3; ++c)
            {
               // (colour weighted by alpha: the clear parts' colour not bled in)
               const unsigned sum = a[c] * a[3] + a[4 + c] * a[7] + b[c] * b[3] + b[4 + c] * b[7];
               d[c] = static_cast<uint8>(alpha ? (sum + alpha / 2) / alpha
                                               : (a[c] + a[4 + c] + b[c] + b[4 + c] + 2) / 4);
            }
            d[3] = static_cast<uint8>((alpha + 2) / 4);
         }
      w = nw;
      h = nh;
   }
   // the 16-bit pixels again, and the RGBA right after them
   const ushort flags = bm->flags;
   const uchar align = bm->align;
   const ushort format = flags & 0x700;
   uint16* out = reinterpret_cast<uint16*>(bm->bits);
   const size_t n = static_cast<size_t>(w) * h;
   uint8* moved = reinterpret_cast<uint8*>(out + n);
   std::memmove(moved, rgba, n * 4);
   for (size_t i = 0; i < n; ++i)
   {
      const RgbaPixel p{moved[i * 4], moved[i * 4 + 1], moved[i * 4 + 2], moved[i * 4 + 3]};
      out[i] = format == BMF_RGB_4444 ? Pack4444(p) : format == BMF_RGB_1555 ? Pack1555(p) : Pack565(p);
   }
   gr_init_bitmap(bm, bm->bits, BMT_FLAT16, flags, w, h);
   bm->flags = flags;
   bm->align = align;
   ResTrueColorRegister(bm, moved);
   return 1;
}

// A true-colour image brought down to w x h in place (each pixel the mean of
// the area it covers, colour weighted by alpha); nonzero if it was. For the
// images of a panel's canvas (resimage.cpp, ApplyUiScale).
extern "C" int ResImageUiScale(grs_bitmap* bm, int w, int h)
{
   if (!bm || bm->type != BMT_FLAT16 || w < 1 || h < 1 || w > bm->w || h > bm->h)
      return 0;
   uint8* rgba = const_cast<uint8*>(ResTrueColorFind(bm));
   const int ow = bm->w, oh = bm->h;
   if (!rgba || bm->row != ow * 2 || rgba != bm->bits + static_cast<size_t>(ow) * oh * 2)
      return 0;   // (laid out as ResDdsReadImage and ResPngReadImage make them only)
   const size_t n = static_cast<size_t>(w) * h;
   uint8* made = static_cast<uint8*>(std::malloc(n * 4));
   if (!made)
      return 0;
   for (int y = 0; y < h; ++y)
   {
      const float y0 = static_cast<float>(y) * oh / h, y1 = static_cast<float>(y + 1) * oh / h;
      for (int x = 0; x < w; ++x)
      {
         const float x0 = static_cast<float>(x) * ow / w, x1 = static_cast<float>(x + 1) * ow / w;
         float sum[4] = {}, plain[3] = {}, area = 0;
         for (int sy = static_cast<int>(y0); sy < oh && sy < y1; ++sy)
         {
            const float fy = (sy + 1 < y1 ? sy + 1 : y1) - (sy > y0 ? sy : y0);
            for (int sx = static_cast<int>(x0); sx < ow && sx < x1; ++sx)
            {
               const float f = fy * ((sx + 1 < x1 ? sx + 1 : x1) - (sx > x0 ? sx : x0));
               const uint8* p = rgba + (static_cast<size_t>(sy) * ow + sx) * 4;
               for (int c = 0; c < 3; ++c)
               {
                  sum[c] += f * p[c] * p[3];
                  plain[c] += f * p[c];
               }
               sum[3] += f * p[3];
               area += f;
            }
         }
         uint8* d = made + (static_cast<size_t>(y) * w + x) * 4;
         for (int c = 0; c < 3; ++c)
            d[c] = static_cast<uint8>((sum[3] > 0 ? sum[c] / sum[3] : area > 0 ? plain[c] / area : 0) + 0.5f);
         d[3] = static_cast<uint8>((area > 0 ? sum[3] / area : 0) + 0.5f);
      }
   }
   // the 16-bit pixels, and the RGBA right after them
   const ushort flags = bm->flags;
   const uchar align = bm->align;
   const ushort format = flags & 0x700;
   uint16* out = reinterpret_cast<uint16*>(bm->bits);
   uint8* moved = reinterpret_cast<uint8*>(out + n);
   std::memcpy(moved, made, n * 4);
   std::free(made);
   for (size_t i = 0; i < n; ++i)
   {
      const RgbaPixel p{moved[i * 4], moved[i * 4 + 1], moved[i * 4 + 2], moved[i * 4 + 3]};
      out[i] = format == BMF_RGB_4444 ? Pack4444(p) : format == BMF_RGB_1555 ? Pack1555(p) : Pack565(p);
   }
   gr_init_bitmap(bm, bm->bits, BMT_FLAT16, flags, w, h);
   bm->flags = flags;
   bm->align = align;
   ResTrueColorRegister(bm, moved);
   return 1;
}

uint8* ResDdsReadPalette(IStoreStream*, IResMemOverride* pResMem)
{
   if (!pResMem)
      return nullptr;

   LGALLOC_PUSH_CREDIT();
   auto* palette = static_cast<uint8*>(pResMem->ResMalloc(3 * 256));
   LGALLOC_POP_CREDIT();
   if (!palette)
      return nullptr;

   for (unsigned i = 0; i < 256; ++i)
   {
      palette[i * 3] = static_cast<uint8>(((i >> 5) & 7) * 255 / 7);
      palette[i * 3 + 1] = static_cast<uint8>(((i >> 2) & 7) * 255 / 7);
      palette[i * 3 + 2] = static_cast<uint8>((i & 3) * 255 / 3);
   }
   return palette;
}

extern "C" { double g_ResImageReadSeconds = 0; }


// (the time images take to read, for the ray tracer's slow-frame log)
extern "C" double g_ResImageReadSeconds;
extern "C" void PlatformLoadProgress(const char *stage);
grs_bitmap* ResDdsReadImage(IStoreStream* pStream,
                            IResMemOverride* pResMem)
{
   const auto t0 = std::chrono::steady_clock::now();
   grs_bitmap* bm = ResDdsReadImageImpl(pStream, pResMem);
   g_ResImageReadSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
   PlatformLoadProgress("images");   // (a mission's hundreds of HD textures)
   return bm;
}
