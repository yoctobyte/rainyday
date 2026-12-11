/* ntcomsrv: an out-of-process COM server activated under NOT (ticket 0099). Run plainly it is the client: it
   registers itself as the LocalServer32 of a class, asks COM for an object of that class (CLSCTX_LOCAL_SERVER),
   and calls IPersist::GetClassID through the proxy. COM starts it again with -Embedding: the server, which
   registers its class factory (with rpcss) and answers with a CLSID carrying its own process id: the call
   crossed into another process. */
#define COBJMACROS
#include <windows.h>
#include <objbase.h>
#include <stdio.h>

static const CLSID clsid = { 0x6e6f7400, 0x0099, 0x4c4f, { 0x43, 0x41, 0x4c, 0x53, 0x52, 0x56, 0x52, 0x31 } };
static HANDLE done_ev;
static LONG objs;

/* the object: IPersist (its proxy is ole32's own) */
static HRESULT WINAPI p_qi(IPersist *me, REFIID iid, void **out)
{
    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IPersist)) {
        *out = me;
        IPersist_AddRef(me);
        return S_OK;
    }
    *out = 0;
    return E_NOINTERFACE;
}
static ULONG WINAPI p_addref(IPersist *me) { (void)me; return InterlockedIncrement(&objs); }
static ULONG WINAPI p_release(IPersist *me)
{
    (void)me;
    LONG n = InterlockedDecrement(&objs);
    if (!n)
        SetEvent(done_ev);
    return n;
}
static HRESULT WINAPI p_classid(IPersist *me, CLSID *id)
{
    (void)me;
    *id = clsid;
    id->Data1 = GetCurrentProcessId();
    return S_OK;
}
static IPersistVtbl pvt = { p_qi, p_addref, p_release, p_classid };
static IPersist obj = { &pvt };

/* its class factory */
static HRESULT WINAPI f_qi(IClassFactory *me, REFIID iid, void **out)
{
    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IClassFactory)) {
        *out = me;
        return S_OK;
    }
    *out = 0;
    return E_NOINTERFACE;
}
static ULONG WINAPI f_addref(IClassFactory *me) { (void)me; return 2; }
static ULONG WINAPI f_release(IClassFactory *me) { (void)me; return 1; }
static HRESULT WINAPI f_create(IClassFactory *me, IUnknown *outer, REFIID iid, void **out)
{
    (void)me;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    printf("ntcomsrv server: an object made\n");
    fflush(stdout);
    return IPersist_QueryInterface(&obj, iid, out);
}
static HRESULT WINAPI f_lock(IClassFactory *me, BOOL lock) { (void)me; (void)lock; return S_OK; }
static IClassFactoryVtbl fvt = { f_qi, f_addref, f_release, f_create, f_lock };
static IClassFactory factory = { &fvt };

static int server(void)
{
    DWORD cookie;
    done_ev = CreateEventW(0, TRUE, FALSE, 0);
    CoInitializeEx(0, COINIT_MULTITHREADED);
    HRESULT hr = CoRegisterClassObject(&clsid, (IUnknown *)&factory, CLSCTX_LOCAL_SERVER, REGCLS_MULTIPLEUSE, &cookie);
    printf("ntcomsrv server: process %lu, class registered %#lx\n", GetCurrentProcessId(), hr);
    fflush(stdout);
    if (SUCCEEDED(hr)) {
        WaitForSingleObject(done_ev, 60000);     /* (the client's last release) */
        CoRevokeClassObject(cookie);
    }
    CoUninitialize();
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && (!lstrcmpiA(argv[1], "-Embedding") || !lstrcmpiA(argv[1], "/Embedding")))
        return server();
    WCHAR self[MAX_PATH], key[128];
    GetModuleFileNameW(0, self, MAX_PATH);
    wsprintfW(key, L"Software\\Classes\\CLSID\\{6e6f7400-0099-4c4f-4341-4c5352565231}\\LocalServer32");
    HKEY k;
    LONG r = RegCreateKeyExW(HKEY_LOCAL_MACHINE, key, 0, 0, 0, KEY_WRITE, 0, &k, 0);
    if (!r) {
        r = RegSetValueExW(k, 0, 0, REG_SZ, (BYTE *)self, (lstrlenW(self) + 1) * 2);
        RegCloseKey(k);
    }
    printf("ntcomsrv: registered %ld\n", r);
    CoInitializeEx(0, COINIT_MULTITHREADED);
    IPersist *p = 0;
    HRESULT hr = CoCreateInstance(&clsid, 0, CLSCTX_LOCAL_SERVER, &IID_IPersist, (void **)&p);
    printf("ntcomsrv: CoCreateInstance %#lx\n", hr);
    if (SUCCEEDED(hr)) {
        CLSID got;
        hr = IPersist_GetClassID(p, &got);
        DWORD theirs = got.Data1;
        got.Data1 = clsid.Data1;
        printf("ntcomsrv: GetClassID %#lx, from process %lu (mine %lu)\n", hr, theirs, GetCurrentProcessId());
        if (SUCCEEDED(hr) && IsEqualCLSID(&got, &clsid) && theirs != GetCurrentProcessId())
            printf("ntcomsrv: a local server's object called in its own process\n");
        IPersist_Release(p);
    }
    CoUninitialize();
    printf("ntcomsrv: done\n");
    return 0;
}
