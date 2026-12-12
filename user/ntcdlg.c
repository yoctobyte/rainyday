/* ntcdlg (ticket 0122): the common dialogs as programs call them, under NOT with Rainyday's patched ReactOS DLLs:
   each asks the host desktop first (\\.\NotHost; rulswtest's not-ppm answers with its "choose" lines once this
   prints "ntcdlg: asking N"). 1: SHBrowseForFolderW, its first folder from the callback (BFFM_SETSELECTION),
   chosen; 2: the same, cancelled; 3: IFileOpenDialog (filters, its folder set); 4: IFileSaveDialog (a default
   extension: added); 5: IFileOpenDialog with FOS_PICKFOLDERS. */
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <stdio.h>

static int CALLBACK first_folder(HWND h, UINT msg, LPARAM lp, LPARAM data)
{
    (void)lp;
    if (msg == BFFM_INITIALIZED)
        SendMessageW(h, BFFM_SETSELECTIONW, TRUE, data);
    return 0;
}

static void asking(int n)
{
    printf("ntcdlg: asking %d\n", n);
    fflush(stdout);
}

static void folder(int n)
{
    WCHAR name[MAX_PATH] = L"-", path[MAX_PATH] = L"";
    BROWSEINFOW bi = { 0 };
    bi.pszDisplayName = name;
    bi.lpszTitle = L"Pick a folder";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    bi.lpfn = first_folder;
    bi.lParam = (LPARAM)L"C:\\ReactOS";
    asking(n);
    LPITEMIDLIST p = SHBrowseForFolderW(&bi);
    if (!p) {
        printf("ntcdlg: %d none\n", n);
        return;
    }
    SHGetPathFromIDListW(p, path);
    printf("ntcdlg: %d folder %ls name %ls\n", n, path, name);
    CoTaskMemFree(p);
}

static void item(int n, int save, int folders)
{
    IFileDialog *d = 0;
    HRESULT hr = CoCreateInstance(save ? &CLSID_FileSaveDialog : &CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_IFileDialog, (void **)&d);
    if (FAILED(hr)) {
        printf("ntcdlg: %d no dialog %08lx\n", n, (unsigned long)hr);
        return;
    }
    static const COMDLG_FILTERSPEC f[] = { { L"Registry", L"*.reg" }, { L"All", L"*.*" } };
    FILEOPENDIALOGOPTIONS o = 0;
    d->lpVtbl->GetOptions(d, &o);
    if (folders)
        d->lpVtbl->SetOptions(d, o | FOS_PICKFOLDERS);
    else
        d->lpVtbl->SetFileTypes(d, 2, f);
    d->lpVtbl->SetTitle(d, save ? L"Save it" : folders ? L"A folder" : L"Open it");
    if (save) {
        d->lpVtbl->SetDefaultExtension(d, L"reg");
        d->lpVtbl->SetFileName(d, L"new");
    }
    IShellItem *start = 0;
    if (SUCCEEDED(SHCreateItemFromParsingName(L"C:\\ReactOS", NULL, &IID_IShellItem, (void **)&start))) {
        d->lpVtbl->SetFolder(d, start);
        start->lpVtbl->Release(start);
    }
    asking(n);
    hr = d->lpVtbl->Show(d, NULL);
    IShellItem *r = 0;
    WCHAR *path = 0;
    if (hr == S_OK && SUCCEEDED(d->lpVtbl->GetResult(d, &r)) &&
        SUCCEEDED(r->lpVtbl->GetDisplayName(r, SIGDN_FILESYSPATH, &path)))
        printf("ntcdlg: %d result %ls\n", n, path);
    else
        printf("ntcdlg: %d show %08lx\n", n, (unsigned long)hr);
    CoTaskMemFree(path);
    if (r)
        r->lpVtbl->Release(r);
    d->lpVtbl->Release(d);
}

int main(void)
{
    CoInitialize(NULL);
    folder(1);
    folder(2);
    item(3, 0, 0);
    item(4, 1, 0);
    item(5, 0, 1);
    printf("ntcdlg: done\n");
    fflush(stdout);
    return 0;
}
