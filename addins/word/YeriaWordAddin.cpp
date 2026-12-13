// Yeria for Word - a COM add-in that puts a "Yeria" tab on Word's ribbon.
//
//   * Open as PDF in Yeria   - the document becomes a PDF and opens in Yeria
//   * Sign as PDF            - the same, with Yeria's signing tool ready
//   * Save as Markdown       - a .md file next to the document
//   * Open Yeria
//
// Plain Win32/COM, no dependencies: it loads fast and works with 64-bit or 32-bit Word
// (build it for the same bitness as Office). Yeria installs it per user, without
// administrator rights, from Tools > Install the Word add-in. The DLL lives next to
// yeria.exe and yeria-cli.exe, which it starts.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <oleauto.h>
#include <shellapi.h>
#include <shlobj.h>

#include <atomic>
#include <string>
#include <vector>

namespace {

HINSTANCE g_module = nullptr;
std::atomic<long> g_objects{0}, g_locks{0};

// {01FA2BB8-15A1-4501-A2CF-29B765BB9085}
const CLSID CLSID_YeriaWordAddin = {0x01fa2bb8, 0x15a1, 0x4501, {0xa2, 0xcf, 0x29, 0xb7, 0x65, 0xbb, 0x90, 0x85}};
const IID IID_IDTExtensibility2 = {0xB65AD801, 0xABAF, 0x11D0, {0xBB, 0x8B, 0x00, 0xA0, 0xC9, 0x0F, 0x27, 0x44}};
const IID IID_IRibbonExtensibility = {0x000C0396, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

// Office's add-in interfaces (from MSADDNDR.DLL and MSO.DLL), declared by hand.
struct IDTExtensibility2 : IDispatch {
    virtual HRESULT STDMETHODCALLTYPE OnConnection(IDispatch* application, int connectMode, IDispatch* addInInst, SAFEARRAY** custom) = 0;
    virtual HRESULT STDMETHODCALLTYPE OnDisconnection(int removeMode, SAFEARRAY** custom) = 0;
    virtual HRESULT STDMETHODCALLTYPE OnAddInsUpdate(SAFEARRAY** custom) = 0;
    virtual HRESULT STDMETHODCALLTYPE OnStartupComplete(SAFEARRAY** custom) = 0;
    virtual HRESULT STDMETHODCALLTYPE OnBeginShutdown(SAFEARRAY** custom) = 0;
};
struct IRibbonExtensibility : IDispatch {
    virtual HRESULT STDMETHODCALLTYPE GetCustomUI(BSTR ribbonId, BSTR* ribbonXml) = 0;
};

// ---------------------------------------------------------------- small helpers
std::wstring moduleDir() {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(g_module, buf, DWORD(std::size(buf)));
    std::wstring p(buf, n);
    return p.substr(0, p.find_last_of(L"\\/"));
}

std::wstring language() {
    // the language chosen in Yeria (portable copy first, then the user's settings)
    std::wstring ini = moduleDir() + L"\\yeria.ini";
    if (GetFileAttributesW((moduleDir() + L"\\portable").c_str()) == INVALID_FILE_ATTRIBUTES) {
        wchar_t appData[MAX_PATH];
        if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, appData))) ini = std::wstring(appData) + L"\\Yeria\\Yeria\\yeria.ini";
    }
    wchar_t lang[16] = L"he";
    GetPrivateProfileStringW(L"ui", L"language", L"he", lang, DWORD(std::size(lang)), ini.c_str());
    return lang;
}

struct Texts {
    const wchar_t *tab, *group, *pdf, *pdfTip, *sign, *signTip, *md, *mdTip, *open, *openTip;
    const wchar_t *noDoc, *failed, *mdSaved, *exists, *noYeria;
};

const Texts& texts() {
    static const Texts he{L"\u05D9\u05E8\u05D9\u05E2\u05D4",  // יריעה
                          L"PDF",
                          L"\u05E4\u05EA\u05D9\u05D7\u05D4 \u05DB-PDF \u05D1\u05D9\u05E8\u05D9\u05E2\u05D4",
                          L"\u05D4\u05DE\u05E1\u05DE\u05DA \u05D9\u05D4\u05E4\u05D5\u05DA \u05DC-PDF \u05D5\u05D9\u05D9\u05E4\u05EA\u05D7 \u05D1\u05D9\u05E8\u05D9\u05E2\u05D4 \u05DC\u05E2\u05E8\u05D9\u05DB\u05D4, \u05D7\u05EA\u05D9\u05DE\u05D4 \u05D0\u05D5 \u05E9\u05DE\u05D9\u05E8\u05D4.",
                          L"\u05D7\u05EA\u05D9\u05DE\u05D4 \u05DB-PDF",
                          L"\u05D4\u05DE\u05E1\u05DE\u05DA \u05D9\u05D4\u05E4\u05D5\u05DA \u05DC-PDF \u05D5\u05D9\u05D9\u05E4\u05EA\u05D7 \u05D1\u05D9\u05E8\u05D9\u05E2\u05D4 \u05E2\u05DD \u05DB\u05DC\u05D9 \u05D4\u05D7\u05EA\u05D9\u05DE\u05D4 \u05DE\u05D5\u05DB\u05DF.",
                          L"\u05E9\u05DE\u05D9\u05E8\u05D4 \u05DB-Markdown",
                          L"\u05E9\u05D5\u05DE\u05E8 \u05E7\u05D5\u05D1\u05E5 Markdown (.md) \u05DC\u05D9\u05D3 \u05D4\u05DE\u05E1\u05DE\u05DA.",
                          L"\u05E4\u05EA\u05D9\u05D7\u05EA \u05D9\u05E8\u05D9\u05E2\u05D4",
                          L"\u05E4\u05D5\u05EA\u05D7 \u05D0\u05EA \u05D9\u05E8\u05D9\u05E2\u05D4.",
                          L"\u05D0\u05D9\u05DF \u05DE\u05E1\u05DE\u05DA \u05E4\u05EA\u05D5\u05D7.",
                          L"\u05D4\u05E4\u05E2\u05D5\u05DC\u05D4 \u05E0\u05DB\u05E9\u05DC\u05D4.",
                          L"\u05E0\u05E9\u05DE\u05E8:\n%s\n\n\u05DC\u05E4\u05EA\u05D5\u05D7 \u05D0\u05EA \u05D4\u05EA\u05D9\u05E7\u05D9\u05D9\u05D4?",
                          L"\u05D4\u05E7\u05D5\u05D1\u05E5 \u05DB\u05D1\u05E8 \u05E7\u05D9\u05D9\u05DD:\n%s\n\n\u05DC\u05D4\u05D7\u05DC\u05D9\u05E3 \u05D0\u05D5\u05EA\u05D5?",
                          L"\u05D9\u05E8\u05D9\u05E2\u05D4 \u05DC\u05D0 \u05E0\u05DE\u05E6\u05D0\u05D4 \u05DC\u05D9\u05D3 \u05D4\u05EA\u05D5\u05E1\u05E3. \u05DB\u05D3\u05D0\u05D9 \u05DC\u05D4\u05EA\u05E7\u05D9\u05DF \u05D0\u05EA \u05D4\u05EA\u05D5\u05E1\u05E3 \u05DE\u05D7\u05D3\u05E9 \u05DE\u05EA\u05D5\u05DA \u05D9\u05E8\u05D9\u05E2\u05D4."};
    static const Texts ru{L"Yeria", L"PDF", L"\u041E\u0442\u043A\u0440\u044B\u0442\u044C \u043A\u0430\u043A PDF \u0432 Yeria",
                          L"\u0414\u043E\u043A\u0443\u043C\u0435\u043D\u0442 \u0441\u0442\u0430\u043D\u0435\u0442 PDF \u0438 \u043E\u0442\u043A\u0440\u043E\u0435\u0442\u0441\u044F \u0432 Yeria.",
                          L"\u041F\u043E\u0434\u043F\u0438\u0441\u0430\u0442\u044C \u043A\u0430\u043A PDF",
                          L"\u0414\u043E\u043A\u0443\u043C\u0435\u043D\u0442 \u0441\u0442\u0430\u043D\u0435\u0442 PDF \u0438 \u043E\u0442\u043A\u0440\u043E\u0435\u0442\u0441\u044F \u0432 Yeria \u0441 \u0438\u043D\u0441\u0442\u0440\u0443\u043C\u0435\u043D\u0442\u043E\u043C \u043F\u043E\u0434\u043F\u0438\u0441\u0438.",
                          L"\u0421\u043E\u0445\u0440\u0430\u043D\u0438\u0442\u044C \u043A\u0430\u043A Markdown",
                          L"\u0421\u043E\u0445\u0440\u0430\u043D\u044F\u0435\u0442 \u0444\u0430\u0439\u043B Markdown (.md) \u0440\u044F\u0434\u043E\u043C \u0441 \u0434\u043E\u043A\u0443\u043C\u0435\u043D\u0442\u043E\u043C.",
                          L"\u041E\u0442\u043A\u0440\u044B\u0442\u044C Yeria", L"\u0417\u0430\u043F\u0443\u0441\u043A\u0430\u0435\u0442 Yeria.",
                          L"\u041D\u0435\u0442 \u043E\u0442\u043A\u0440\u044B\u0442\u043E\u0433\u043E \u0434\u043E\u043A\u0443\u043C\u0435\u043D\u0442\u0430.",
                          L"\u041D\u0435 \u0443\u0434\u0430\u043B\u043E\u0441\u044C \u0432\u044B\u043F\u043E\u043B\u043D\u0438\u0442\u044C \u0434\u0435\u0439\u0441\u0442\u0432\u0438\u0435.",
                          L"\u0421\u043E\u0445\u0440\u0430\u043D\u0435\u043D\u043E:\n%s\n\n\u041E\u0442\u043A\u0440\u044B\u0442\u044C \u043F\u0430\u043F\u043A\u0443?",
                          L"\u0424\u0430\u0439\u043B \u0443\u0436\u0435 \u0441\u0443\u0449\u0435\u0441\u0442\u0432\u0443\u0435\u0442:\n%s\n\n\u0417\u0430\u043C\u0435\u043D\u0438\u0442\u044C \u0435\u0433\u043E?",
                          L"Yeria \u043D\u0435 \u043D\u0430\u0439\u0434\u0435\u043D\u0430. \u041F\u0435\u0440\u0435\u0443\u0441\u0442\u0430\u043D\u043E\u0432\u0438\u0442\u0435 \u043D\u0430\u0434\u0441\u0442\u0440\u043E\u0439\u043A\u0443 \u0438\u0437 Yeria."};
    static const Texts en{L"Yeria", L"PDF", L"Open as PDF in Yeria", L"The document becomes a PDF and opens in Yeria to edit, sign or save.",
                          L"Sign as PDF", L"The document becomes a PDF and opens in Yeria with the signing tool ready.",
                          L"Save as Markdown", L"Saves a Markdown (.md) file next to the document.", L"Open Yeria", L"Starts Yeria.",
                          L"There is no open document.", L"The action failed.", L"Saved:\n%s\n\nOpen the folder?",
                          L"The file already exists:\n%s\n\nReplace it?", L"Yeria was not found next to the add-in. Reinstall the add-in from Yeria."};
    static const std::wstring lang = language();
    return lang == L"he" ? he : lang == L"ru" ? ru : en;
}

std::wstring xmlEscape(const wchar_t* s) {
    std::wstring out;
    for (; *s; ++s) {
        switch (*s) {
        case L'&': out += L"&amp;"; break;
        case L'<': out += L"&lt;"; break;
        case L'>': out += L"&gt;"; break;
        case L'"': out += L"&quot;"; break;
        default: out += *s;
        }
    }
    return out;
}

// Late-bound call: obj.name(args...). Arguments are given in natural order.
HRESULT call(IDispatch* obj, const wchar_t* name, WORD flags, VARIANT* result, std::vector<VARIANT> args = {}) {
    if (!obj) return E_POINTER;
    DISPID id;
    LPOLESTR n = const_cast<LPOLESTR>(name);
    HRESULT hr = obj->GetIDsOfNames(IID_NULL, &n, 1, LOCALE_USER_DEFAULT, &id);
    if (FAILED(hr)) return hr;
    std::vector<VARIANT> rev(args.rbegin(), args.rend());
    DISPPARAMS dp{rev.empty() ? nullptr : rev.data(), nullptr, UINT(rev.size()), 0};
    DISPID put = DISPID_PROPERTYPUT;
    if (flags & DISPATCH_PROPERTYPUT) {
        dp.rgdispidNamedArgs = &put;
        dp.cNamedArgs = 1;
    }
    if (result) VariantInit(result);
    return obj->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, flags, &dp, result, nullptr, nullptr);
}

VARIANT vBstr(const std::wstring& s) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BSTR;
    v.bstrVal = SysAllocStringLen(s.data(), UINT(s.size()));
    return v;
}
VARIANT vInt(int i) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_I4;
    v.lVal = i;
    return v;
}
VARIANT vBool(bool b) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BOOL;
    v.boolVal = b ? VARIANT_TRUE : VARIANT_FALSE;
    return v;
}
void clear(std::vector<VARIANT>& vs) {
    for (auto& v : vs) VariantClear(&v);
}

std::wstring getString(IDispatch* obj, const wchar_t* prop) {
    VARIANT r;
    if (FAILED(call(obj, prop, DISPATCH_PROPERTYGET, &r)) || r.vt != VT_BSTR) {
        VariantClear(&r);
        return {};
    }
    std::wstring s(r.bstrVal, SysStringLen(r.bstrVal));
    VariantClear(&r);
    return s;
}

IDispatch* getObject(IDispatch* obj, const wchar_t* prop) {
    VARIANT r;
    if (FAILED(call(obj, prop, DISPATCH_PROPERTYGET, &r)) || r.vt != VT_DISPATCH) {
        VariantClear(&r);
        return nullptr;
    }
    return r.pdispVal;  // caller releases
}

bool exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

std::wstring safeName(std::wstring s) {
    for (auto& c : s)
        if (wcschr(L"\\/:*?\"<>|", c)) c = L'_';
    return s.empty() ? L"document" : s;
}

std::wstring baseName(const std::wstring& name) {
    const size_t dot = name.find_last_of(L'.');
    return dot == std::wstring::npos ? name : name.substr(0, dot);
}

std::wstring tempFolder() {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring dir = std::wstring(tmp) + L"Yeria-import";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

std::wstring quoted(const std::wstring& s) { return L"\"" + s + L"\""; }

bool runAndWait(const std::wstring& exe, const std::wstring& args, DWORD timeoutMs) {
    std::wstring cmd = quoted(exe) + L" " + args;
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return false;
    const bool done = WaitForSingleObject(pi.hProcess, timeoutMs) == WAIT_OBJECT_0;
    DWORD code = 1;
    if (done) GetExitCodeProcess(pi.hProcess, &code);
    else TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return done && code == 0;
}

void message(const wchar_t* text, UINT flags = MB_ICONWARNING) {
    MessageBoxW(GetForegroundWindow(), text, L"Yeria", flags | MB_OK | (language() == L"he" ? MB_RTLREADING | MB_RIGHT : 0));
}

int ask(const std::wstring& text) {
    return MessageBoxW(GetForegroundWindow(), text.c_str(), L"Yeria",
                       MB_YESNO | MB_ICONQUESTION | (language() == L"he" ? MB_RTLREADING | MB_RIGHT : 0));
}

std::wstring format(const wchar_t* fmt, const std::wstring& arg) {
    std::wstring out;
    for (const wchar_t* p = fmt; *p; ++p) {
        if (p[0] == L'%' && p[1] == L's') {
            out += arg;
            ++p;
        } else {
            out += *p;
        }
    }
    return out;
}

// ---------------------------------------------------------------- the add-in object
enum : DISPID { kOpenAsPdf = 100, kSignAsPdf, kSaveMarkdown, kOpenYeria };

class AddIn final : public IDTExtensibility2, public IRibbonExtensibility {
public:
    AddIn() { ++g_objects; }
    ~AddIn() {
        if (m_app) m_app->Release();
        --g_objects;
    }

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDispatch || riid == IID_IDTExtensibility2)
            *ppv = static_cast<IDTExtensibility2*>(this);
        else if (riid == IID_IRibbonExtensibility)
            *ppv = static_cast<IRibbonExtensibility*>(this);
        else {
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ULONG(++m_refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        const long n = --m_refs;
        if (n == 0) delete this;
        return ULONG(n);
    }

    // IDispatch: only the ribbon callbacks are late-bound
    HRESULT STDMETHODCALLTYPE GetTypeInfoCount(UINT* n) override {
        *n = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTypeInfo(UINT, LCID, ITypeInfo**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetIDsOfNames(REFIID, LPOLESTR* names, UINT count, LCID, DISPID* ids) override {
        static const struct {
            const wchar_t* name;
            DISPID id;
        } map[] = {{L"OnOpenAsPdf", kOpenAsPdf}, {L"OnSignAsPdf", kSignAsPdf}, {L"OnSaveMarkdown", kSaveMarkdown}, {L"OnOpenYeria", kOpenYeria}};
        HRESULT hr = S_OK;
        for (UINT i = 0; i < count; ++i) {
            ids[i] = DISPID_UNKNOWN;
            for (const auto& m : map)
                if (_wcsicmp(names[i], m.name) == 0) ids[i] = m.id;
            if (ids[i] == DISPID_UNKNOWN) hr = DISP_E_UNKNOWNNAME;
        }
        return hr;
    }
    HRESULT STDMETHODCALLTYPE Invoke(DISPID id, REFIID, LCID, WORD, DISPPARAMS*, VARIANT* result, EXCEPINFO*, UINT*) override {
        if (result) VariantInit(result);
        switch (id) {
        case kOpenAsPdf: openAsPdf(false); return S_OK;
        case kSignAsPdf: openAsPdf(true); return S_OK;
        case kSaveMarkdown: saveMarkdown(); return S_OK;
        case kOpenYeria: launchYeria(L""); return S_OK;
        default: return DISP_E_MEMBERNOTFOUND;
        }
    }

    // IDTExtensibility2
    HRESULT STDMETHODCALLTYPE OnConnection(IDispatch* app, int, IDispatch*, SAFEARRAY**) override {
        if (m_app) m_app->Release();
        m_app = app;
        if (m_app) m_app->AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDisconnection(int, SAFEARRAY**) override {
        if (m_app) m_app->Release();
        m_app = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnAddInsUpdate(SAFEARRAY**) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnStartupComplete(SAFEARRAY**) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnBeginShutdown(SAFEARRAY**) override { return S_OK; }

    // IRibbonExtensibility
    HRESULT STDMETHODCALLTYPE GetCustomUI(BSTR, BSTR* xml) override {
        const Texts& t = texts();
        auto button = [](const wchar_t* id, const wchar_t* label, const wchar_t* tip, const wchar_t* image, const wchar_t* action) {
            return std::wstring(L"<button id=\"") + id + L"\" size=\"large\" label=\"" + xmlEscape(label) + L"\" screentip=\"" + xmlEscape(label) +
                   L"\" supertip=\"" + xmlEscape(tip) + L"\" imageMso=\"" + image + L"\" onAction=\"" + action + L"\"/>";
        };
        std::wstring ui = L"<customUI xmlns=\"http://schemas.microsoft.com/office/2009/07/customui\"><ribbon><tabs>"
                          L"<tab id=\"YeriaTab\" label=\"" + xmlEscape(t.tab) + L"\" keytip=\"Y\"><group id=\"YeriaGroup\" label=\"" + xmlEscape(t.group) + L"\">" +
                          button(L"YeriaPdf", t.pdf, t.pdfTip, L"FileSaveAsPdfOrXps", L"OnOpenAsPdf") +
                          button(L"YeriaSign", t.sign, t.signTip, L"SignatureLineInsert", L"OnSignAsPdf") +
                          button(L"YeriaMd", t.md, t.mdTip, L"FileSaveAs", L"OnSaveMarkdown") +
                          button(L"YeriaOpen", t.open, t.openTip, L"FileOpen", L"OnOpenYeria") +
                          L"</group></tab></tabs></ribbon></customUI>";
        *xml = SysAllocStringLen(ui.data(), UINT(ui.size()));
        return S_OK;
    }

private:
    IDispatch* activeDocument() {
        IDispatch* d = getObject(m_app, L"ActiveDocument");
        if (!d) message(texts().noDoc, MB_ICONINFORMATION);
        return d;
    }

    bool launchYeria(const std::wstring& args) {
        const std::wstring exe = moduleDir() + L"\\yeria.exe";
        if (!exists(exe)) {
            message(texts().noYeria);
            return false;
        }
        AllowSetForegroundWindow(ASFW_ANY);  // so Yeria comes to the front
        return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", exe.c_str(), args.c_str(), nullptr, SW_SHOWNORMAL)) > 32;
    }

    void openAsPdf(bool sign) {
        IDispatch* doc = activeDocument();
        if (!doc) return;
        const std::wstring name = baseName(getString(doc, L"Name"));
        const std::wstring pdf = tempFolder() + L"\\" + safeName(name) + L"-" + std::to_wstring(GetTickCount64()) + L".pdf";
        // ExportAsFixedFormat(OutputFileName, ExportFormat=PDF, OpenAfterExport, OptimizeFor=print, Range=all, From, To,
        //                     Item=content, IncludeDocProps, KeepIRM, CreateBookmarks=headings, DocStructureTags)
        std::vector<VARIANT> args{vBstr(pdf), vInt(17), vBool(false), vInt(0), vInt(0), vInt(1), vInt(1), vInt(0), vBool(true), vBool(true), vInt(1), vBool(true)};
        HCURSOR old = SetCursor(LoadCursor(nullptr, IDC_WAIT));
        const HRESULT hr = call(doc, L"ExportAsFixedFormat", DISPATCH_METHOD, nullptr, args);
        SetCursor(old);
        clear(args);
        doc->Release();
        if (FAILED(hr) || !exists(pdf)) {
            message(texts().failed);
            return;
        }
        std::wstring a = L"--import " + quoted(pdf) + L" --name " + quoted(name);
        if (sign) a += L" --sign";
        launchYeria(a);
    }

    void saveMarkdown() {
        IDispatch* doc = activeDocument();
        if (!doc) return;
        const std::wstring name = baseName(getString(doc, L"Name"));
        std::wstring folder = getString(doc, L"Path");
        if (folder.empty() || folder.find(L"://") != std::wstring::npos) {  // new, or stored in the cloud
            wchar_t docs[MAX_PATH];
            folder = SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, 0, docs)) ? docs : tempFolder();
        }
        const std::wstring md = folder + L"\\" + safeName(name) + L".md";
        if (exists(md) && ask(format(texts().exists, md)) != IDYES) {
            doc->Release();
            return;
        }
        // the current content (also unsaved changes) as a .docx, converted by yeria-cli
        const std::wstring tmp = tempFolder() + L"\\" + std::to_wstring(GetTickCount64()) + L".docx";
        IDispatch* content = getObject(doc, L"Content");
        std::vector<VARIANT> args{vBstr(tmp), vInt(16)};  // wdFormatDocumentDefault
        HCURSOR old = SetCursor(LoadCursor(nullptr, IDC_WAIT));
        HRESULT hr = content ? call(content, L"ExportFragment", DISPATCH_METHOD, nullptr, args) : E_FAIL;
        clear(args);
        if (content) content->Release();
        doc->Release();
        bool ok = SUCCEEDED(hr) && exists(tmp);
        if (ok) {
            const std::wstring cli = moduleDir() + L"\\yeria-cli.exe";
            ok = exists(cli) && runAndWait(cli, L"convert_to_markdown --path " + quoted(tmp) + L" --output " + quoted(md) + L" --overwrite true", 120000);
        }
        SetCursor(old);
        DeleteFileW(tmp.c_str());
        if (!ok || !exists(md)) {
            message(texts().failed);
            return;
        }
        if (ask(format(texts().mdSaved, md)) == IDYES)
            ShellExecuteW(nullptr, L"open", L"explorer.exe", (L"/select," + quoted(md)).c_str(), nullptr, SW_SHOWNORMAL);
    }

    std::atomic<long> m_refs{1};
    IDispatch* m_app = nullptr;
};

class Factory final : public IClassFactory {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = this;
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
        if (outer) return CLASS_E_NOAGGREGATION;
        AddIn* a = new (std::nothrow) AddIn;
        if (!a) return E_OUTOFMEMORY;
        HRESULT hr = a->QueryInterface(riid, ppv);
        a->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override {
        lock ? ++g_locks : --g_locks;
        return S_OK;
    }
};
Factory g_factory;

}  // namespace

extern "C" BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = h;
        DisableThreadLibraryCalls(h);
    }
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void** ppv) {
    if (clsid != CLSID_YeriaWordAddin) return CLASS_E_CLASSNOTAVAILABLE;
    return g_factory.QueryInterface(riid, ppv);
}

STDAPI DllCanUnloadNow() { return g_objects == 0 && g_locks == 0 ? S_OK : S_FALSE; }
