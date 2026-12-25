/*
@Copyright Looking Glass Studios, Inc.
1996,1997,1998,1999,2000 Unpublished Work.
*/

// $Header: r:/t2repos/thief2/src/framewrk/resapp.c,v 1.21 2000/02/19 13:16:31 toml Exp $

#include <lg.h>
#include <comtools.h>

#include <config.h>
#include <darklimit.h>
#include <res.h>
#include <aggmemb.h>
#include <appagg.h>

#include <resapp.h>
#include <resagg.h>
#include <resguid.h>
#include <init.h>

// namedres stuff:
#include <storeapi.h>
#include <resapi.h>
#include <respaths.h>
#include <palrstyp.h>
#include <imgrstyp.h>
#include <strrstyp.h>
#include <sndrstyp.h>
#include <fonrstyp.h>
#include <mdlrstyp.h>

#include <mprintf.h>
#include <memall.h>
#include <dbmem.h>   // must be last header! 

ISearchPath *gContextPath = NULL;

//////////////////////////////////////////////////////////////
// INIT FUNC
//

static void register_res_types()
{
   IResMan * pResMan = AppGetObj(IResMan);
   IResType *pResType;

   pResType = MakePaletteResourceType();
   IResMan_RegisterResType(pResMan, pResType);
   SafeRelease(pResType);
   pResType = MakeImageResourceType();
   IResMan_RegisterResType(pResMan, pResType);
   SafeRelease(pResType);
   pResType = MakeStringResourceType(); 
   IResMan_RegisterResType(pResMan, pResType);
   SafeRelease(pResType);
   pResType = MakeSoundResourceType(); 
   IResMan_RegisterResType(pResMan, pResType);
   SafeRelease(pResType);
   pResType = MakeFontResourceType();
   IResMan_RegisterResType(pResMan, pResType);
   SafeRelease(pResType);
   pResType = MakeModelResourceType();
   IResMan_RegisterResType(pResMan, pResType);
   SafeRelease(pResType);   
}


#define LRES_SIZE 256

void InitAppData();

static void ConfigureContextPath(IResMan *pResMan, const char *dataPath)
{
   // Configured NewDark/TFix installs can contribute dozens of mod roots.
   // On Android each one is expanded to an absolute application-data path,
   // so the resulting list readily exceeds the old 1 KiB scratch buffer.
   // Keep this consumer at the same limit as the content/config systems;
   // config_get_raw() does not terminate a truncated value.
   char path[DARK_LIMIT_RUNTIME_SEARCH_PATH_CHARS];
   ISearchPath *newContext = IResMan_NewSearchPath(pResMan, "");

   // New search paths normally inherit the current global context. This path
   // is the global context itself, so keep it rooted rather than chained to
   // the content context it is replacing.
   ISearchPath_SetContext(newContext, NULL);

   // DarkContentConfigure has already expanded this into priority order:
   // uber mods, the active FM, normal mods, then base resources.
   if (config_get_raw("resname_base", path, sizeof(path)))
      ISearchPath_AddPath(newContext, path);

   {
      char install[80] = ".";
      config_get_raw("install_path", install, sizeof(install));
      sprintf(path, "%s\\patch", install);
      ISearchPath_AddPath(newContext, path);
   }

   ISearchPath_AddPath(newContext, ".");
   if (dataPath && dataPath[0])
      ISearchPath_AddPath(newContext, dataPath);

   IResMan_SetGlobalContext(pResMan, newContext);
   IResMan_SetDefaultPath(pResMan, newContext);
   SafeRelease(gContextPath);
   gContextPath = newContext;
}

int g_ResContentGeneration = 0;

void LGAPI ResSysRefreshContentPath(void)
{
   ++g_ResContentGeneration;
   char dataPath[DARK_LIMIT_RUNTIME_SEARCH_PATH_CHARS] = "";
   IResMan *pResMan = AppGetObj(IResMan);
   if (!pResMan)
      return;
   config_get_raw("data_path", dataPath, sizeof(dataPath));
   ConfigureContextPath(pResMan, dataPath);
   IResMan_GlobalRefresh(pResMan);
   SafeRelease(pResMan);
}

// The variants searched for in each folder, in order: the speech's language
// (voice_language: the Remastered's French or German speech, in
// snd/<voice>/French and German beside English) before the game's own
// language, then the install's variant_path, then the folder itself. The
// one search path every other one shares (they hold it, not a copy), so a
// change of voice reaches the sound search at once.
static ISearchPath *gVariantPath = NULL;

static void variant_path_string(char *buf, int size)
{
   char lang[80] = "english", voice[80] = "", extra[80] = "";
   config_get_raw("language", lang, sizeof(lang));
   config_get_raw("voice_language", voice, sizeof(voice));
   config_get_raw("variant_path", extra, sizeof(extra));
   lang[sizeof(lang) - 1] = voice[sizeof(voice) - 1] = extra[sizeof(extra) - 1] = '\0';
   if (voice[0] && stricmp(voice, lang))
      snprintf(buf, size, "%s;%s;%s;.", voice, lang, extra);
   else
      snprintf(buf, size, "%s;%s;.", lang, extra);
}

void LGAPI ResSysSetVoiceLanguage(const char *voice)
{
   char buf[256];
   config_set_string("voice_language", voice && voice[0] ? voice : "");
   if (!gVariantPath)
      return;
   variant_path_string(buf, sizeof(buf));
   ISearchPath_Clear(gVariantPath);
   ISearchPath_AddPath(gVariantPath, buf);
   // (no IResMan_GlobalRefresh: it makes every resource held locked -- the
   // models and textures loaded -- read as missing from then on; the next
   // line spoken is looked for by this path anyway)
}

static STDMETHODIMP InitFunc(IUnknown* goof)
{
   char path[DARK_LIMIT_RUNTIME_SEARCH_PATH_CHARS];
   char dataPath[DARK_LIMIT_RUNTIME_SEARCH_PATH_CHARS] = "";
   int mem;
   IResMan *pResMan;

   // Prep the original resource system:
   ResAddPath(".\\data");
   
   if (config_get_raw("data_path",dataPath,sizeof(dataPath)))
      ResAddPath(dataPath);

   if (config_get_int("mem_cap",&mem))
      ResMemSetCap(mem*1024*1024); // units of megs

   // Then prep the new resource system:
   // (Geez, enough resource subsystems, already...)
   pResMan = AppGetObj(IResMan);

   //
   // Set up the variant path for language 
   if (config_get_raw("language",path,sizeof(path)))
   {
      char buf[256]; 

      variant_path_string(buf, sizeof(buf));
      gVariantPath = IResMan_NewSearchPath(pResMan,buf);
      IResMan_SetDefaultVariants(pResMan,gVariantPath); 
   }

   ConfigureContextPath(pResMan, dataPath);
   register_res_types(); 

   // Prep the statistic reporting, if desired:
   if (config_is_defined("report_resource_stats")) {
      IResStats *pResStats;
      Verify(SUCCEEDED(COMQueryInterface(pResMan,
                                         IID_IResStats,
                                         (void **) &pResStats)));
      IResStats_SetMode(pResStats, kResStatMode_Summary, TRUE);
      IResStats_SetMode(pResStats, kResStatMode_Types, TRUE);
      SafeRelease(pResStats);
   }
   SafeRelease(pResMan);

   InitAppData();

   return kNoError;
}

//////////////////////////////////////////////////////////////
// SHUTDOWN FUNC
//


STDMETHODIMP ShutdownFunc(IUnknown* goof)
{
   SafeRelease(gContextPath);
   SafeRelease(gVariantPath);

   if (config_is_defined("report_resource_stats")) {
      IResMan *pResMan = AppGetObj(IResMan);
      IResStats *pResStats;
      Verify(SUCCEEDED(COMQueryInterface(pResMan,
                                         IID_IResStats,
                                         (void **) &pResStats)));
      IResStats_Dump(pResStats, NULL);
      SafeRelease(pResStats);
      SafeRelease(pResMan);
   }

   return kNoError;
}


static STDMETHODIMP NullFunc(IUnknown* goof)
{
   return kNoError;
}

static void STDMETHODCALLTYPE FinalReleaseFunc(IUnknown* goof)
{
}

//////////////////////////////////////////////////////////////
// ResSysSysCreate()
//
// Called during AppCreateObjects, adds the ResSys system anonymously to the
// app aggregate
//

static struct _init_object
{
   DECLARE_C_COMPLEX_AGGREGATE_CONTROL();
} InitObject; 


extern const GUID UUID_Res;

static sRelativeConstraint ResSysConstraints[] = 
{
   { kConstrainAfter, &UUID_Res},
   { kConstrainAfter, &IID_IResMan},
   { kNullConstraint, }
}; 


void LGAPI ResSysCreate(void)
{
   sAggAddInfo add_info = { NULL, NULL, NULL, NULL, 0, NULL} ; 
   IUnknown* app = AppGetObj(IUnknown);
   INIT_C_COMPLEX_AGGREGATE_CONTROL(InitObject,
               FinalReleaseFunc,    // on final release
               NullFunc,      // connect
               NullFunc,      // post connect   
               InitFunc,   // init
               ShutdownFunc,  // end
               NullFunc);     // disconnect
   add_info.pID = &IID_Res;
   add_info.pszName = "Engine-specific Res"; 
   add_info.pControl = InitObject._pAggregateControl;
   add_info.controlPriority = kPriorityLibrary; 
   add_info.pControlConstraints = ResSysConstraints;
   _AddToAggregate(app,&add_info,1);
   SafeRelease(InitObject._pAggregateControl);
   SafeRelease(app);
}

