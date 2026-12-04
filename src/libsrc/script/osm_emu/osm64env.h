// The host side of an x86-64 script module (Thief Gold Remastered's): the
// Windows its static runtime asks of KERNEL32, and the bridge to the engine's
// side, osm32's environment, whose handlers were written for the 32-bit ABI.
//
// The bridge: a call to the engine's side (the script manager, a service, the
// allocator, a proxy) has its arguments copied from the x64 registers and
// stack to a 32-bit stack frame -- each argument one 4-byte slot, as the
// handlers read them: the guest's addresses are below 4 GB, its integers 32
// bits -- and its result copied back (EAX to RAX; a float on the x87 stack to
// XMM0). Float arguments in XMM0-3 are kept aside for the handlers that read
// them (osm32::ReadFloatArgument). What the handlers write to guest memory is
// laid out for the x64 guest by the environment's pointer size.
#ifndef __OSM64ENV_H
#define __OSM64ENV_H

#include <osm_emu/osm64cpu.h>
#include <osm_emu/osm32rt.h>

#pragma pack(push, 8)
#include <stdint.h>
#include <string>
#include <vector>
#pragma pack(pop)

namespace osm64
{

class cWin64
{
public:
   cWin64();

   // the image's imports bound to its traps; its TEB, PEB and static TLS
   bool Prepare(osm32::cImage *image, cMemory *memory,
                osm32::iEnvironment *environment, const char *moduleName,
                uint32_t stackLimit, uint32_t stackBase, std::string *error);
   bool Handles(uint64_t address) const;
   bool Invoke(uint64_t address, sState *state, cMemory *memory,
               std::string *error);
   uint32_t Teb() const { return m_teb; }

private:
   bool InvokeImport(const osm32::sImport &item, sState *state,
                     cMemory *memory, std::string *error);

   const std::vector<osm32::sImport> *m_imports;
   osm32::iEnvironment *m_environment;
   uint32_t m_moduleHandle;
   std::string m_moduleName;
   uint32_t m_teb, m_peb;
   uint32_t m_lastError;
   uint32_t m_commandLine, m_commandLineW, m_environmentW;
   std::vector<uint64_t> m_tls;   // TlsAlloc's slots (and FlsAlloc's)
   std::vector<bool> m_tlsUsed;
   std::vector<uint64_t> m_fls;
   std::vector<bool> m_flsUsed;
};

class cBridge : public iHost
{
public:
   cBridge() : m_win64(0), m_environment(0), m_frame(0) {}
   void Set(cWin64 *win64, osm32::iEnvironment *environment, uint32_t frame)
   {
      m_win64 = win64;
      m_environment = environment;
      m_frame = frame;
   }

   virtual bool Handles(uint64_t address) const;
   virtual bool Invoke(uint64_t address, sState *state, cMemory *memory,
                       std::string *error);

private:
   cWin64 *m_win64;
   osm32::iEnvironment *m_environment;
   uint32_t m_frame;   // where the 32-bit frames are built (a scratch stack)
};

} // namespace osm64

#endif // __OSM64ENV_H
