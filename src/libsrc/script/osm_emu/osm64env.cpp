// The host side of an x86-64 script module: its KERNEL32, and the bridge to
// the engine's side (see osm64env.h).

#include <osm_emu/osm64env.h>
#include <osm_emu/osm32bridge.h>

#pragma pack(push, 8)
#include <chrono>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#pragma pack(pop)

namespace osm64
{

namespace
{

const uint32_t kWin64Trap = 0xf8000000u;
const uint32_t kTrapStride = 16;
const uint32_t kProcessHeap = 0x5ff00000u;    // (a handle: never dereferenced)
const uint32_t kKernel32 = 0x5ff10000u;
const uint32_t kStdHandle = 0x5ff20000u;
const uint64_t kInvalidHandle = ~0ull;

bool Fail(std::string *error, const std::string &message)
{
   if (error)
      *error = message;
   return false;
}

bool Trace()
{
   static const bool on = getenv("DARK_OSM32_IMPORTS") != 0;
   return on;
}

// argument i of an x64 call, on entry (the return address at RSP)
bool Arg(const sState &s, const cMemory &m, unsigned i, uint64_t *v, std::string *error)
{
   static const unsigned regs[4] = {kRcx, kRdx, kR8, kR9};
   if (i < 4)
   {
      *v = s.r[regs[i]];
      return true;
   }
   const uint64_t at = s.r[kRsp] + 8 + 8ull * i;
   if (at >> 32)
      return Fail(error, "x64 guest stack argument above 4 GB");
   return m.Read64(static_cast<uint32_t>(at), v, error);
}

bool Return(sState *s, const cMemory &m, uint64_t value, std::string *error)
{
   uint64_t back;
   if (!m.Read64(static_cast<uint32_t>(s->r[kRsp]), &back, error))
      return false;
   s->r[kRsp] += 8;
   s->r[kRax] = value;
   s->rip = back;
   return true;
}

bool ReadWide(const cMemory &m, uint32_t address, int count, std::u16string *out, std::string *error)
{
   out->clear();
   for (uint32_t i = 0; count < 0 ? i < 0x100000 : i < static_cast<uint32_t>(count); ++i)
   {
      uint16_t c;
      if (!m.Read16(address + i * 2, &c, error)) return false;
      if (count < 0 && !c) return true;
      out->push_back(static_cast<char16_t>(c));
   }
   return true;
}

bool WriteBytes(cMemory *m, uint32_t address, const void *bytes, size_t size, std::string *error)
{
   return !size || m->Load(address, bytes, size, error);
}

bool Zero(cMemory *m, uint32_t address, size_t size, std::string *error)
{
   std::vector<uint8_t> zeros(size, 0);
   return WriteBytes(m, address, zeros.data(), size, error);
}

} // namespace

cWin64::cWin64()
 : m_imports(0),
   m_environment(0),
   m_moduleHandle(0),
   m_teb(0),
   m_peb(0),
   m_lastError(0),
   m_commandLine(0),
   m_commandLineW(0),
   m_environmentW(0)
{
}

bool cWin64::Prepare(osm32::cImage *image, cMemory *memory,
                     osm32::iEnvironment *environment, const char *moduleName,
                     uint32_t stackLimit, uint32_t stackBase, std::string *error)
{
   m_imports = &image->Imports();
   m_environment = environment;
   m_moduleHandle = image->LoadedBase();
   m_moduleName = moduleName ? moduleName : "script";
   m_lastError = 0;
   m_tls.clear();
   m_tlsUsed.clear();
   m_fls.clear();
   m_flsUsed.clear();

   // its imports: each a trap (8-byte entries)
   uint8_t *data = image->Data();
   for (size_t i = 0; i < m_imports->size(); ++i)
   {
      const uint64_t trap = kWin64Trap + static_cast<uint32_t>(i) * kTrapStride;
      memcpy(data + (*m_imports)[i].iatRva, &trap, 8);
      if (Trace() && (*m_imports)[i].module != "KERNEL32.dll")
         fprintf(stderr, "OSM64 import from %s: %s\n", (*m_imports)[i].module.c_str(),
                 (*m_imports)[i].name.c_str());
   }

   // the TEB (GS: its self at 0x30, the stack at 8 and 0x10, the static TLS
   // array at 0x58, the PEB at 0x60, the ids at 0x40 and 0x48) and the PEB
   m_teb = environment->AllocGuest(0x2000, error);
   m_peb = environment->AllocGuest(0x1000, error);
   const uint32_t tlsArray = environment->AllocGuest(64 * 8, error);
   if (!m_teb || !m_peb || !tlsArray ||
       !Zero(memory, m_teb, 0x2000, error) || !Zero(memory, m_peb, 0x1000, error) ||
       !Zero(memory, tlsArray, 64 * 8, error) ||
       !memory->Write64(m_teb + 0x08, stackBase, error) ||
       !memory->Write64(m_teb + 0x10, stackLimit, error) ||
       !memory->Write64(m_teb + 0x30, m_teb, error) ||
       !memory->Write64(m_teb + 0x40, 0x1000, error) ||
       !memory->Write64(m_teb + 0x48, 0x1004, error) ||
       !memory->Write64(m_teb + 0x58, tlsArray, error) ||
       !memory->Write64(m_teb + 0x60, m_peb, error) ||
       !memory->Write64(m_peb + 0x10, m_moduleHandle, error) ||
       !memory->Write64(m_peb + 0x30, kProcessHeap, error))
      return false;

   // its static TLS (one thread: index 0)
   if (image->HasTls())
   {
      const uint32_t templateSize = image->TlsEnd() - image->TlsStart();
      const uint32_t size = templateSize + image->TlsZeroFill();
      const uint32_t block = environment->AllocGuest(size ? size : 16, error);
      if (!block || !Zero(memory, block, size ? size : 16, error))
         return false;
      const uint32_t offset = image->TlsStart() - image->LoadedBase();
      if (templateSize && (offset > image->ImageSize() || templateSize > image->ImageSize() - offset))
         return Fail(error, "x64 module's TLS template lies outside it");
      if (!WriteBytes(memory, block, data + offset, templateSize, error) ||
          !memory->Write64(tlsArray, block, error))
         return false;
      if (image->TlsIndexAddress())
      {
         const uint32_t indexOffset = image->TlsIndexAddress() - image->LoadedBase();
         if (indexOffset + 4 > image->ImageSize())
            return Fail(error, "x64 module's TLS index lies outside it");
         memset(data + indexOffset, 0, 4);
      }
   }

   // the command line, its environment
   static const char kCommandLine[] = "darkengine";
   m_commandLine = environment->AllocGuest(sizeof(kCommandLine), error);
   m_commandLineW = environment->AllocGuest(sizeof(kCommandLine) * 2, error);
   m_environmentW = environment->AllocGuest(8, error);
   if (!m_commandLine || !m_commandLineW || !m_environmentW ||
       !WriteBytes(memory, m_commandLine, kCommandLine, sizeof(kCommandLine), error) ||
       !Zero(memory, m_environmentW, 8, error))
      return false;
   for (size_t i = 0; i < sizeof(kCommandLine); ++i)
      if (!memory->Write16(m_commandLineW + static_cast<uint32_t>(i) * 2,
                           static_cast<uint8_t>(kCommandLine[i]), error))
         return false;
   return true;
}

bool cWin64::Handles(uint64_t address) const
{
   if (!m_imports || address < kWin64Trap || address >= kWin64Trap + 0x100000)
      return false;
   const uint64_t offset = address - kWin64Trap;
   return offset % kTrapStride == 0 && offset / kTrapStride < m_imports->size();
}

bool cWin64::Invoke(uint64_t address, sState *state, cMemory *memory, std::string *error)
{
   const osm32::sImport &item = (*m_imports)[(address - kWin64Trap) / kTrapStride];
   if (Trace())
      fprintf(stderr, "OSM64 import %s (%llx %llx %llx %llx)\n", item.name.c_str(),
              static_cast<unsigned long long>(state->r[kRcx]),
              static_cast<unsigned long long>(state->r[kRdx]),
              static_cast<unsigned long long>(state->r[kR8]),
              static_cast<unsigned long long>(state->r[kR9]));
   if (!InvokeImport(item, state, memory, error))
   {
      if (error && error->find(item.name) == std::string::npos)
         *error = "KERNEL32!" + item.name + ": " + *error;
      return false;
   }
   return true;
}

bool cWin64::InvokeImport(const osm32::sImport &item, sState *state, cMemory *memory,
                          std::string *error)
{
   const std::string &name = item.name;
   uint64_t a[8] = {};
   for (unsigned i = 0; i < 8; ++i)
      Arg(*state, *memory, i, &a[i], 0);
   const uint32_t p0 = static_cast<uint32_t>(a[0]), p1 = static_cast<uint32_t>(a[1]),
                  p2 = static_cast<uint32_t>(a[2]), p3 = static_cast<uint32_t>(a[3]);
   auto ret = [&](uint64_t v) { return Return(state, *memory, v, error); };

   // locks, conditions, critical sections: one thread
   if (name == "AcquireSRWLockExclusive" || name == "ReleaseSRWLockExclusive" ||
       name == "WakeAllConditionVariable" || name == "EnterCriticalSection" ||
       name == "LeaveCriticalSection" || name == "DeleteCriticalSection")
      return ret(0);
   if (name == "SleepConditionVariableSRW")
      return Fail(error, "the guest waits on a condition (one thread: forever)");
   if (name == "InitializeCriticalSectionAndSpinCount" || name == "InitializeCriticalSectionEx")
      return (!p0 || Zero(memory, p0, 40, error)) && ret(1);
   if (name == "EncodePointer" || name == "DecodePointer")
      return ret(a[0]);

   // errors
   if (name == "GetLastError") return ret(m_lastError);
   if (name == "SetLastError") { m_lastError = p0; return ret(0); }

   // the process, its thread, its modules
   if (name == "GetCurrentProcess") return ret(kInvalidHandle);
   if (name == "GetCurrentProcessId") return ret(0x1000);
   if (name == "GetCurrentThreadId") return ret(0x1004);
   if (name == "IsDebuggerPresent") return ret(0);
   if (name == "IsProcessorFeaturePresent")
      // SSE, SSE2 (and the 64-bit compare-exchange): no more (PF_FASTFAIL:
      // not there, so a failure is a call the host sees)
      return ret(p0 == 6 || p0 == 10 || p0 == 8 || p0 == 2 ? 1 : 0);
   if (name == "GetModuleHandleW")
   {
      if (!p0) return ret(m_moduleHandle);
      std::u16string text;
      if (!ReadWide(*memory, p0, -1, &text, error)) return false;
      std::string narrow;
      for (char16_t c : text) narrow.push_back(static_cast<char>(tolower(c & 0xff)));
      m_lastError = 126;
      return ret(narrow.find("kernel32") == 0 ? kKernel32 : 0);
   }
   if (name == "GetModuleHandleExW")
   {
      // (flags, name or an address in it, where it goes)
      if (p2 && !memory->Write64(p2, (a[0] & 4) ? m_moduleHandle : 0, error)) return false;
      return ret((a[0] & 4) ? 1 : 0);
   }
   if (name == "GetModuleFileNameW")
   {
      const std::string text = m_moduleName + ".dll";
      const uint32_t n = p2 ? (text.size() < p2 ? static_cast<uint32_t>(text.size()) : p2 - 1) : 0;
      for (uint32_t i = 0; i < n; ++i)
         if (!memory->Write16(p1 + i * 2, static_cast<uint8_t>(text[i]), error)) return false;
      if (p2 && !memory->Write16(p1 + n * 2, 0, error)) return false;
      return ret(n);
   }
   if (name == "LoadLibraryExW") { m_lastError = 126; return ret(0); }
   if (name == "GetProcAddress") { m_lastError = 127; return ret(0); }
   if (name == "FreeLibrary") return ret(1);
   if (name == "ExitProcess" || name == "TerminateProcess")
   {
      char text[64];
      snprintf(text, sizeof(text), "the guest ended the process (code %u)",
               name == "ExitProcess" ? p0 : p1);
      return Fail(error, text);
   }

   // its startup: the command line, the environment, the startup info
   if (name == "GetCommandLineA") return ret(m_commandLine);
   if (name == "GetCommandLineW") return ret(m_commandLineW);
   if (name == "GetEnvironmentStringsW") return ret(m_environmentW);
   if (name == "FreeEnvironmentStringsW") return ret(1);
   if (name == "GetStartupInfoW")
      return Zero(memory, p0, 104, error) && memory->Write32(p0, 104, error) && ret(0);

   // TLS and FLS (one thread)
   if (name == "TlsAlloc" || name == "FlsAlloc")
   {
      std::vector<uint64_t> &values = name == "TlsAlloc" ? m_tls : m_fls;
      std::vector<bool> &used = name == "TlsAlloc" ? m_tlsUsed : m_flsUsed;
      for (size_t i = 0; i < used.size(); ++i)
         if (!used[i])
         {
            used[i] = true;
            values[i] = 0;
            return ret(i);
         }
      if (used.size() >= 1088)
         return ret(0xffffffffu);
      used.push_back(true);
      values.push_back(0);
      return ret(used.size() - 1);
   }
   if (name == "TlsFree" || name == "FlsFree")
   {
      std::vector<bool> &used = name == "TlsFree" ? m_tlsUsed : m_flsUsed;
      if (p0 >= used.size() || !used[p0]) return ret(0);
      used[p0] = false;
      return ret(1);
   }
   if (name == "TlsGetValue" || name == "FlsGetValue")
   {
      std::vector<uint64_t> &values = name == "TlsGetValue" ? m_tls : m_fls;
      m_lastError = 0;
      return ret(p0 < values.size() ? values[p0] : 0);
   }
   if (name == "TlsSetValue" || name == "FlsSetValue")
   {
      std::vector<uint64_t> &values = name == "TlsSetValue" ? m_tls : m_fls;
      std::vector<bool> &used = name == "TlsSetValue" ? m_tlsUsed : m_flsUsed;
      if (p0 >= values.size() || !used[p0]) return ret(0);
      values[p0] = a[1];
      return ret(1);
   }

   // the heap: the environment's
   if (name == "GetProcessHeap") return ret(kProcessHeap);
   if (name == "HeapAlloc")
   {
      const uint32_t size = static_cast<uint32_t>(a[2] ? a[2] : 1);
      if (a[2] >> 32) return ret(0);
      const uint32_t at = m_environment->AllocGuest(size, error);
      if (!at) return false;
      if ((p1 & 8) && !Zero(memory, at, size, error)) return false;
      return ret(at);
   }
   if (name == "HeapFree")
      return (!p2 || m_environment->FreeGuest(p2, error)) && ret(1);
   if (name == "HeapReAlloc")
   {
      if (a[3] >> 32) return ret(0);
      const uint32_t old = p2 ? m_environment->GuestSize(p2) : 0;
      const uint32_t at = m_environment->ReallocGuest(p2, static_cast<uint32_t>(a[3]), error);
      if (!at && a[3]) return false;
      if ((p1 & 8) && a[3] > old && !Zero(memory, at + old, static_cast<uint32_t>(a[3]) - old, error))
         return false;
      return ret(at);
   }
   if (name == "HeapSize")
      return ret(p2 ? m_environment->GuestSize(p2) : ~0ull);
   if (name == "VirtualProtect")
      return (!p3 || memory->Write32(p3, 4, error)) && ret(1);

   // time
   if (name == "QueryPerformanceCounter")
   {
      const uint64_t ticks = static_cast<uint64_t>(
         std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
      return memory->Write64(p0, ticks, error) && ret(1);
   }
   if (name == "GetSystemTimeAsFileTime")
   {
      const uint64_t since1601 = 116444736000000000ull + static_cast<uint64_t>(
         std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count()) * 10;
      return memory->Write64(p0, since1601, error) && ret(0);
   }

   // lists (the runtime's type_info names: nothing kept)
   if (name == "InitializeSListHead")
      return Zero(memory, p0, 16, error) && ret(0);
   if (name == "InterlockedFlushSList")
      return Zero(memory, p0, 16, error) && ret(0);

   // code pages, locales, characters: Latin-1, English
   if (name == "GetACP") return ret(1252);
   if (name == "GetOEMCP") return ret(437);
   if (name == "GetConsoleOutputCP") return ret(1252);
   if (name == "IsValidCodePage") return ret(1);
   if (name == "IsValidLocale") return ret(1);
   if (name == "GetUserDefaultLCID") return ret(0x409);
   if (name == "GetLocaleInfoW") { m_lastError = 87; return ret(0); }
   if (name == "EnumSystemLocalesW") return ret(1);
   if (name == "GetCPInfo")
   {
      // CPINFO: the most bytes a character, the default character, lead bytes
      return Zero(memory, p1, 20, error) && memory->Write32(p1, 1, error) &&
             memory->Write8(p1 + 4, '?', error) && ret(1);
   }
   if (name == "MultiByteToWideChar")
   {
      // (code page, flags, bytes, count, characters, room)
      const int32_t count = static_cast<int32_t>(p3);
      std::string bytes;
      if (count < 0)
      {
         for (uint32_t i = 0;; ++i)
         {
            uint8_t c;
            if (!memory->Read8(p2 + i, &c, error)) return false;
            bytes.push_back(static_cast<char>(c));
            if (!c) break;
         }
      }
      else
         for (int32_t i = 0; i < count; ++i)
         {
            uint8_t c;
            if (!memory->Read8(p2 + i, &c, error)) return false;
            bytes.push_back(static_cast<char>(c));
         }
      const uint32_t out = static_cast<uint32_t>(a[4]), room = static_cast<uint32_t>(a[5]);
      if (!room) return ret(bytes.size());
      if (bytes.size() > room) { m_lastError = 122; return ret(0); }
      for (size_t i = 0; i < bytes.size(); ++i)
         if (!memory->Write16(out + static_cast<uint32_t>(i) * 2, static_cast<uint8_t>(bytes[i]), error))
            return false;
      return ret(bytes.size());
   }
   if (name == "WideCharToMultiByte")
   {
      // (code page, flags, characters, count, bytes, room, default, used default)
      std::u16string text;
      const int32_t count = static_cast<int32_t>(p3);
      if (count < 0)
      {
         if (!ReadWide(*memory, p2, -1, &text, error)) return false;
         text.push_back(0);
      }
      else if (!ReadWide(*memory, p2, count, &text, error))
         return false;
      const uint32_t out = static_cast<uint32_t>(a[4]), room = static_cast<uint32_t>(a[5]);
      const uint32_t usedDefault = static_cast<uint32_t>(a[7]);
      bool used = false;
      std::string bytes;
      for (char16_t c : text)
      {
         if (c > 0xff) { used = true; bytes.push_back('?'); }
         else bytes.push_back(static_cast<char>(c));
      }
      if (usedDefault && !memory->Write32(usedDefault, used ? 1 : 0, error)) return false;
      if (!room) return ret(bytes.size());
      if (bytes.size() > room) { m_lastError = 122; return ret(0); }
      return WriteBytes(memory, out, bytes.data(), bytes.size(), error) && ret(bytes.size());
   }
   if (name == "GetStringTypeW")
   {
      // (CT_CTYPE1, characters, count, types)
      std::u16string text;
      const int32_t count = static_cast<int32_t>(p2);
      if (!ReadWide(*memory, p1, count, &text, error)) return false;
      if (count < 0) text.push_back(0);
      for (size_t i = 0; i < text.size(); ++i)
      {
         const unsigned c = text[i];
         uint16_t type = 0;
         if (c < 256)
         {
            if (isupper(c)) type |= 0x001;
            if (islower(c)) type |= 0x002;
            if (isdigit(c)) type |= 0x004;
            if (isspace(c)) type |= 0x008;
            if (ispunct(c)) type |= 0x010;
            if (iscntrl(c)) type |= 0x020;
            if (c == ' ') type |= 0x040;
            if (isxdigit(c)) type |= 0x080;
            if (isalpha(c)) type |= 0x100;
         }
         if (p0 != 1) type = 0;
         if (!memory->Write16(p3 + static_cast<uint32_t>(i) * 2, type, error)) return false;
      }
      return ret(1);
   }
   if (name == "LCMapStringW" || name == "LCMapStringEx")
   {
      // (locale, flags, source, count, destination, room[, ...])
      std::u16string text;
      const int32_t count = static_cast<int32_t>(p3);
      if (!ReadWide(*memory, p2, count, &text, error)) return false;
      if (count < 0) text.push_back(0);
      const uint32_t out = static_cast<uint32_t>(a[4]), room = static_cast<uint32_t>(a[5]);
      if (!room) return ret(text.size());
      if (text.size() > room) { m_lastError = 122; return ret(0); }
      for (size_t i = 0; i < text.size(); ++i)
      {
         char16_t c = text[i];
         if ((p1 & 0x100) && c < 256) c = static_cast<char16_t>(tolower(c));
         if ((p1 & 0x200) && c < 256) c = static_cast<char16_t>(toupper(c));
         if (!memory->Write16(out + static_cast<uint32_t>(i) * 2, c, error)) return false;
      }
      return ret(text.size());
   }

   // files and the console: none
   if (name == "GetStdHandle") return ret(0);
   if (name == "SetStdHandle") return ret(1);
   if (name == "GetFileType") return ret(0);
   if (name == "GetConsoleMode") return ret(0);
   if (name == "CreateFileW" || name == "FindFirstFileExW")
   {
      m_lastError = 2;
      return ret(kInvalidHandle);
   }
   if (name == "FindNextFileW") { m_lastError = 18; return ret(0); }
   if (name == "FindClose" || name == "CloseHandle" || name == "FlushFileBuffers")
      return ret(1);
   if (name == "SetFilePointerEx") { m_lastError = 6; return ret(0); }
   if (name == "WriteFile" || name == "WriteConsoleW")
   {
      if (name == "WriteFile" && getenv("DARK_SCRIPT_DEBUG"))
         for (uint32_t i = 0; i < p2; ++i)
         {
            uint8_t c;
            if (memory->Read8(p1 + i, &c, 0)) fputc(c, stderr);
         }
      return (!p3 || memory->Write32(p3, p2, error)) && ret(1);
   }

   // exceptions: the guest failed (a C++ exception, a security check)
   if (name == "SetUnhandledExceptionFilter") return ret(0);
   if (name == "RtlLookupFunctionEntry") return ret(0);
   if (name == "RtlPcToFileHeader")
      return memory->Write64(p1, m_moduleHandle, error) && ret(m_moduleHandle);
   if (name == "RaiseException")
   {
      char text[96];
      snprintf(text, sizeof(text), "the guest raised exception 0x%08x", p0);
      return Fail(error, text);
   }
   if (name == "RtlCaptureContext" || name == "RtlVirtualUnwind" ||
       name == "RtlUnwindEx" || name == "UnhandledExceptionFilter")
      return Fail(error, "the guest failed (" + name + ")");

   return Fail(error, "unsupported import");
}

// ---- the bridge ----------------------------------------------------------

bool cBridge::Handles(uint64_t address) const
{
   if (address >> 32)
      return false;
   return (m_win64 && m_win64->Handles(address)) ||
          (m_environment && m_environment->Handles(static_cast<uint32_t>(address)));
}

namespace
{

// the engine's printf's arguments (after its format), from x64 varargs (each
// an 8-byte slot) to the 32-bit stack's (an integer or a pointer 4 bytes, a
// double or a 64-bit integer 8)
bool RepackPrintf(const std::string &format, const sState &s, const cMemory &m,
                  std::vector<uint32_t> *out, std::string *error)
{
   unsigned slot = 1;
   auto next = [&](uint64_t *v) { return Arg(s, m, slot++, v, error); };
   for (size_t i = 0; i < format.size(); ++i)
   {
      if (format[i] != '%') continue;
      ++i;
      while (i < format.size() && strchr("-+ #0", format[i])) ++i;
      uint64_t v;
      if (i < format.size() && format[i] == '*')
      {
         if (!next(&v)) return false;
         out->push_back(static_cast<uint32_t>(v));
         ++i;
      }
      while (i < format.size() && isdigit(static_cast<unsigned char>(format[i]))) ++i;
      if (i < format.size() && format[i] == '.')
      {
         ++i;
         if (i < format.size() && format[i] == '*')
         {
            if (!next(&v)) return false;
            out->push_back(static_cast<uint32_t>(v));
            ++i;
         }
         while (i < format.size() && isdigit(static_cast<unsigned char>(format[i]))) ++i;
      }
      bool wide = false;
      while (i < format.size() && strchr("hlLIwjzt", format[i]))
      {
         if (format.compare(i, 3, "I64") == 0) { wide = true; i += 3; continue; }
         if (format.compare(i, 2, "ll") == 0) { wide = true; i += 2; continue; }
         ++i;
      }
      if (i >= format.size()) break;
      const char conv = format[i];
      if (conv == '%') continue;
      if (!next(&v)) return false;
      out->push_back(static_cast<uint32_t>(v));
      if (wide || strchr("eEfFgGaA", conv))
         out->push_back(static_cast<uint32_t>(v >> 32));
      if (out->size() > 200) break;
   }
   return true;
}

} // namespace

bool cBridge::Invoke(uint64_t address, sState *state, cMemory *memory, std::string *error)
{
   if (m_win64 && m_win64->Handles(address))
      return m_win64->Invoke(address, state, memory, error);
   if (!m_environment)
      return Fail(error, "x64 guest called the host with no environment");

   // the 32-bit frame: a return address (0, a stop), then the arguments
   const unsigned kSlots = 24;
   std::vector<uint32_t> slots;
   for (unsigned i = 0; i < kSlots; ++i)
   {
      uint64_t v = 0;
      Arg(*state, *memory, i, &v, 0);
      slots.push_back(static_cast<uint32_t>(v));
   }
   if (address == m_environment->PrintAddress())
   {
      // (the format, then its arguments repacked)
      uint64_t format;
      std::string text;
      if (!Arg(*state, *memory, 0, &format, error)) return false;
      for (uint32_t i = 0; i < 0x10000; ++i)
      {
         uint8_t c;
         if (!memory->Read8(static_cast<uint32_t>(format) + i, &c, error)) return false;
         if (!c) break;
         text.push_back(static_cast<char>(c));
      }
      slots.resize(1);
      if (!RepackPrintf(text, *state, *memory, &slots, error)) return false;
   }
   const uint32_t frameSize = static_cast<uint32_t>(4 + slots.size() * 4);
   // (nested calls: each below the last)
   static unsigned s_depth = 0;
   const uint32_t frame = m_frame - (s_depth + 1) * 0x400;
   if (frameSize > 0x400)
      return Fail(error, "x64 bridge frame too large");
   if (!memory->Write32(frame, 0, error)) return false;
   for (size_t i = 0; i < slots.size(); ++i)
      if (!memory->Write32(frame + 4 + static_cast<uint32_t>(i) * 4, slots[i], error))
         return false;

   osm32::sCpuState frameState;
   frameState.reg[osm32::kEsp] = frame;
   frameState.eip = static_cast<uint32_t>(address);
   osm32::sWideCall call;
   for (unsigned i = 0; i < 4; ++i)
      memcpy(&call.xmm[i], state->xmm[i], 4);
   osm32::sWideCall *const outer = osm32::g_wideCall;
   osm32::g_wideCall = &call;
   ++s_depth;
   const bool invoked = m_environment->Invoke(static_cast<uint32_t>(address), &frameState, memory, error);
   --s_depth;
   osm32::g_wideCall = outer;
   if (!invoked)
      return false;
   if (frameState.eip != 0)
      return Fail(error, "x64 bridge: a host handler continued in the guest");

   // the result
   uint64_t back;
   if (!memory->Read64(static_cast<uint32_t>(state->r[kRsp]), &back, error))
      return false;
   state->r[kRsp] += 8;
   state->rip = back;
   state->r[kRax] = frameState.reg[osm32::kEax];
   if (frameState.x87Depth)
   {
      const float f = static_cast<float>(frameState.x87[0]);
      memset(state->xmm[0], 0, 16);
      memcpy(state->xmm[0], &f, 4);
   }
   return true;
}

} // namespace osm64
