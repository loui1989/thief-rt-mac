// Portable PE32 image reader used by the embedded legacy OSM runtime.
// This code only maps the guest image; it never asks the host OS to load it.

#ifndef __OSM32IMG_H
#define __OSM32IMG_H

#pragma pack(push, 8)
#include <stdint.h>
#include <string>
#include <vector>
#pragma pack(pop)

namespace osm32
{

struct sImport
{
   std::string module;
   std::string name;
   uint32_t iatRva;
   uint16_t ordinal;
   bool byOrdinal;
};

class cImage
{
public:
   cImage();

   bool Load(const char *path, std::string *error);
   bool Relocate(uint32_t newBase, std::string *error);

   uint32_t PreferredBase() const { return m_preferredBase; }
   // a PE32+ image (x86-64: Nightdive's script modules): its pointers and
   // import entries 8 bytes; loaded below 4 GB all the same (Relocate)
   bool Is64() const { return m_pe64; }
   uint64_t PreferredBase64() const { return m_preferredBase64; }
   // its static TLS (PE32+: .tls): the template's range (image addresses),
   // the zero fill after it, where the index goes, the callbacks' array
   bool HasTls() const { return m_tlsStart != 0; }
   uint32_t TlsStart() const { return m_tlsStart; }
   uint32_t TlsEnd() const { return m_tlsEnd; }
   uint32_t TlsZeroFill() const { return m_tlsZeroFill; }
   uint32_t TlsIndexAddress() const { return m_tlsIndex; }
   uint32_t TlsCallbacks() const { return m_tlsCallbacks; }
   uint32_t LoadedBase() const { return m_loadedBase; }
   uint32_t EntryPoint() const { return m_loadedBase + m_entryPointRva; }
   uint32_t ImageSize() const { return static_cast<uint32_t>(m_image.size()); }

   const uint8_t *Data() const { return m_image.empty() ? 0 : &m_image[0]; }
   uint8_t *Data() { return m_image.empty() ? 0 : &m_image[0]; }

   uint32_t FindExport(const char *name) const;
   const std::vector<sImport> &Imports() const { return m_imports; }

private:
   bool ReadImports(uint32_t rva, uint32_t size, std::string *error);
   bool ReadExports(uint32_t rva, uint32_t size, std::string *error);
   bool ReadRelocations(uint32_t rva, uint32_t size, std::string *error);
   bool ReadTls(uint32_t rva, uint32_t size, std::string *error);
   uint32_t ImageAddress(uint64_t va) const;   // (TLS: virtual addresses, relocated)
   bool Contains(uint32_t rva, size_t size) const;
   const char *StringAt(uint32_t rva) const;

   struct sExport
   {
      std::string name;
      uint32_t rva;
   };

   struct sRelocation
   {
      uint32_t rva;
      bool wide;   // DIR64
   };

   std::vector<uint8_t> m_image;
   std::vector<sImport> m_imports;
   std::vector<sExport> m_exports;
   std::vector<sRelocation> m_relocations;
   uint32_t m_preferredBase;
   uint32_t m_loadedBase;
   uint32_t m_entryPointRva;
   bool m_pe64;
   uint64_t m_preferredBase64;
   uint64_t m_base64;   // where its addresses are now
   uint32_t m_tlsRva, m_tlsStart, m_tlsEnd, m_tlsZeroFill, m_tlsIndex, m_tlsCallbacks;
};

} // namespace osm32

#endif // __OSM32IMG_H
