#pragma pack(push, 8)
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <unistd.h>
#pragma pack(pop)

#include <aggmemb.h>
#include <appagg.h>
#include <appapi.h>
#include <platform_services.h>
#if defined(__MINGW32__)
#include <win_host.h>
#endif

void AppOnExit();   // libsrc/appcore/appcore.cpp

class cUnixApplication : public IApplication
{
   DECLARE_SIMPLE_AGGREGATION(cUnixApplication);
public:
   cUnixApplication(IUnknown *outer, const char *name, const char *defaultPath)
      : m_caption(name ? name : "Dark Engine"), m_defaultPath(defaultPath ? defaultPath : ".")
   {
      char path[4096];
      if (PlatformGetExecutableDirectory(path, sizeof(path)) && path[0])
         m_fullName = std::string(path) + "/thief-runner";
      else m_fullName = "thief-runner";
      std::string::size_type slash = m_fullName.rfind('/');
      m_path = slash == std::string::npos ? "." : m_fullName.substr(0, slash);
      INIT_AGGREGATION_1(outer, IID_IApplication, this, kPriorityReserved, nullptr);
   }
   ~cUnixApplication() { for (auto *sink : m_sinks) if (sink) sink->Release(); }

   HRESULT QueryQuit() override
   {
      for (auto *sink : m_sinks) if (sink->OnQueryQuit() != S_OK) return S_FALSE;
      Quit(); return S_OK;
   }
   void Quit() override
   {
      const uint32 t0 = PlatformMilliseconds();
      for (auto *sink : m_sinks) sink->OnQuit();
      // Shut the engine down while every library is still intact; the
      // atexit copy of this handler then has nothing left to do.
      AppOnExit();
      std::fprintf(stderr, "Quit: the engine shut down in %.2f s\n", (PlatformMilliseconds() - t0) / 1000.0);
      // (a campaign chosen in the menus: this process, started again with it)
      PlatformRelaunchPending();
#if defined(__APPLE__) || defined(_WIN32)
      // (Windows: as on the Mac -- exit()'s order of the libraries' own
      // teardowns (the Vulkan driver's, NGX's) held the closing app, its
      // last picture on screen, for ten seconds and more)
      // Nothing of ours is left to tear down, and the system frameworks the
      // ray tracer loads (MetalFX, MPSGraph) abort in their own static
      // destructors when a library's globals are destroyed in exit()'s order.
      std::fflush(nullptr);
#if defined(__MINGW32__)
      // (not even the libraries' own goodbyes: ExitProcess, under _exit,
      // still runs every DLL's detach -- the graphics driver's held the
      // closing window seconds)
      dark_win_terminate();
#endif
      _exit(0);
#else
      std::exit(0);
#endif
   }
   void Abort(const char *reason) override
   {
      PlatformShowError(m_caption.c_str(), reason ? reason : "Dark Engine aborted");
      for (auto *sink : m_sinks) sink->OnCriticalError(1);
      std::exit(1);
   }
   void SetCaption(const char *text) override { m_caption = text ? text : ""; }
   const char *GetCaption() override { return m_caption.c_str(); }
   void SetDefaultFilePath(const char *path) override { m_defaultPath = path ? path : "."; }
   const char *GetDefaultFilePath() override { return m_defaultPath.c_str(); }
   const char *GetFullName() override { return m_fullName.c_str(); }
   const char *GetPath() override { return m_path.c_str(); }
   int MessageBox(const char *message, const char *caption, int) override
   {
      PlatformShowError(caption ? caption : m_caption.c_str(), message);
      return 0;
   }
   HRESULT Advise(IAppAdviseSink *sink, DWORD *cookie) override
   {
      if (!sink || !cookie) return E_INVALIDARG;
      sink->AddRef(); m_sinks.push_back(sink); *cookie = static_cast<DWORD>(m_sinks.size()); return S_OK;
   }
   HRESULT Unadvise(DWORD cookie) override
   {
      if (!cookie || cookie > m_sinks.size() || !m_sinks[cookie - 1]) return E_INVALIDARG;
      m_sinks[cookie - 1]->Release(); m_sinks[cookie - 1] = nullptr; return S_OK;
   }
   void AppCommand(unsigned command) override
   {
      for (auto *sink : m_sinks) if (sink && sink->GetVersion() >= kVerAppAdvise_CommandSupport) sink->OnCommand(command);
   }
private:
   std::string m_caption, m_defaultPath, m_fullName, m_path;
   std::vector<IAppAdviseSink *> m_sinks;
};
IMPLEMENT_SIMPLE_AGGREGATION_SELF_DELETE(cUnixApplication);

extern "C" tResult LGAPI _GenericApplicationCreate(REFIID, IApplication **,
   IUnknown *outer, int, const char *[], const char *name, const char *defaultPath)
{
   USE_EXTENDED_START_UP();
   return new cUnixApplication(outer, name, defaultPath) ? S_OK : E_FAIL;
}
