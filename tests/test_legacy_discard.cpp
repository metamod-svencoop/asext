#include <extdll.h>
#include <meta_api.h>
#include <angelscript.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "bridge/asext_bridge.h"
#include "std_string.h"
#include "serverdef.h"

plugin_info_t  Plugin_info{};
mutil_funcs_t* gpMetaUtilFuncs = nullptr;

namespace
{

CASModule g_outerModule;
CASModule g_innerModule;
int       g_scriptStorage;
int       g_mockAddress;
// The detour uses the script module only as an opaque identity.
asIScriptModule* g_scriptModule = reinterpret_cast<asIScriptModule*>(&g_scriptStorage);
int              g_notifications;
bool             g_caughtNestedAbort;

struct FrameAbort
{};

void Check(bool condition, const char* message)
{
    if (!condition)
    {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(EXIT_FAILURE);
    }
}

void SC_SERVER_DECL InvalidateOriginal(CASModule* module SC_SERVER_DUMMYARG_NOCOMMA)
{
    if (module == &g_innerModule)
        throw FrameAbort{};

    try
    {
        NewCASModule_Invalidate(&g_innerModule SC_SERVER_PASS_DUMMYARG2);
    }
    catch (const FrameAbort&)
    {
        g_caughtNestedAbort = true;
    }
    NewasCModule_Discard(g_scriptModule SC_SERVER_PASS_DUMMYARG2);
}

void SC_SERVER_DECL DiscardOriginal(asIScriptModule* /*module*/ SC_SERVER_DUMMYARG_NOCOMMA) {}

meta_gamesymbol_status_t Resolve(void*, const char* name, meta_gamesymbol_kind_t, void** address)
{
    *address = &g_mockAddress;
    if (std::strcmp(name, CASModule_Invalidate_GameSymbol) == 0)
        *address = reinterpret_cast<void*>(&InvalidateOriginal);
    else if (std::strcmp(name, asCModule_Discard_GameSymbol) == 0)
        *address = reinterpret_cast<void*>(&DiscardOriginal);
    return META_GAMESYMBOL_OK;
}

hook_t* Install(void* target, void*, void** original, bool)
{
    *original = target;
    return reinterpret_cast<hook_t*>(&g_mockAddress);
}

qboolean Uninstall(hook_t*) { return TRUE; }

void OnDiscard(CASModule* module, asIScriptModule* scriptModule, void*) noexcept
{
    Check(module == &g_outerModule && scriptModule == g_scriptModule,
          "discard is attributed to the outer module after the inner invalidation throws");
    ++g_notifications;
}

} // namespace

int main()
{
    SC_SERVER_DUMMYVAR
    mutil_funcs_t utilities{};
    utilities.pfnResolveGameSymbol = Resolve;
    utilities.pfnInlineHook        = Install;
    utilities.pfnUnHook            = Uninstall;
    gpMetaUtilFuncs                = &utilities;

    auto session = asext_bridge::AcquireLegacyAngelScriptExt(nullptr, &g_mockAddress);
    Check(session.moduleHost != nullptr, "acquire legacy module host");
    Check(session.moduleHost->RegisterModuleDiscardCallback(&OnDiscard, nullptr) != goldsrcext::kInvalidHookHandle,
          "register discard callback");

    NewCASModule_Invalidate(&g_outerModule SC_SERVER_PASS_DUMMYARG2);
    Check(g_caughtNestedAbort, "the nested exception propagates to the outer original");
    Check(g_notifications == 1, "dispatch the outer discard exactly once");

    bool caught = false;
    try
    {
        NewCASModule_Invalidate(&g_innerModule SC_SERVER_PASS_DUMMYARG2);
    }
    catch (const FrameAbort&)
    {
        caught = true;
    }
    Check(caught, "the top-level exception propagates to the caller");
    NewasCModule_Discard(g_scriptModule SC_SERVER_PASS_DUMMYARG2);
    Check(g_notifications == 1, "unrelated discard after top-level unwind has no module");

    asext_bridge::ReleaseLegacyAngelScriptExt(session);
    return EXIT_SUCCESS;
}
