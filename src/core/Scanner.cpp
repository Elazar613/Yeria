#include "core/Scanner.h"

#include <QCoreApplication>
#include <QFile>

#include <algorithm>
#include <vector>

#ifdef Q_OS_WIN
#include <objbase.h>
#include <oleauto.h>
#include <windows.h>
#endif

namespace yeria::scanner {

static QString tr(const char* s) { return QCoreApplication::translate("yeria::scanner", s); }

#ifdef Q_OS_WIN
namespace {

// a small IDispatch caller for the WIA automation objects
struct Disp {
    IDispatch* p = nullptr;
    Disp() = default;
    explicit Disp(IDispatch* d) : p(d) {}
    Disp(const Disp&) = delete;
    Disp& operator=(const Disp&) = delete;
    Disp(Disp&& o) noexcept : p(o.p) { o.p = nullptr; }
    Disp& operator=(Disp&& o) noexcept {
        std::swap(p, o.p);
        return *this;
    }
    ~Disp() {
        if (p) p->Release();
    }
    // args are given first to last (IDispatch wants them reversed)
    HRESULT call(const wchar_t* name, WORD flags, std::initializer_list<VARIANT> args, VARIANT* result, EXCEPINFO* ex = nullptr) {
        if (!p) return E_POINTER;
        DISPID id;
        LPOLESTR n = const_cast<LPOLESTR>(name);
        HRESULT hr = p->GetIDsOfNames(IID_NULL, &n, 1, LOCALE_USER_DEFAULT, &id);
        if (FAILED(hr)) return hr;
        std::vector<VARIANT> rev(args.begin(), args.end());
        std::reverse(rev.begin(), rev.end());
        DISPPARAMS dp{rev.empty() ? nullptr : rev.data(), nullptr, UINT(rev.size()), 0};
        UINT argErr = 0;
        return p->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, flags, &dp, result, ex, &argErr);
    }
};

VARIANT vInt(long v) {
    VARIANT x;
    VariantInit(&x);
    x.vt = VT_I4;
    x.lVal = v;
    return x;
}
VARIANT vBool(bool v) {
    VARIANT x;
    VariantInit(&x);
    x.vt = VT_BOOL;
    x.boolVal = v ? VARIANT_TRUE : VARIANT_FALSE;
    return x;
}
VARIANT vStr(const QString& s) {
    VARIANT x;
    VariantInit(&x);
    x.vt = VT_BSTR;
    x.bstrVal = SysAllocString(reinterpret_cast<const wchar_t*>(s.utf16()));
    return x;
}

QString message(HRESULT hr, const EXCEPINFO& ex) {
    // an automation call reports the WIA error inside its exception
    if (hr == DISP_E_EXCEPTION && ex.scode) hr = ex.scode;
    switch (quint32(hr)) {
    case 0x80210015: return tr("No scanner was found. Check that the scanner is switched on and connected to this computer.");
    case 0x80210006: return tr("The scanner is busy. Wait a moment and try again.");
    case 0x80210003: return tr("There is no paper in the document feeder.");
    case 0x80210002: return tr("The paper is stuck in the scanner.");
    case 0x80210005: return tr("The scanner is off or not connected.");
    case 0x80210016: return tr("The scanner cover is open.");
    case 0x8021000A: return tr("The scanner cannot be reached. Check the cable or the network.");
    default: break;
    }
    QString detail = ex.bstrDescription ? QString::fromWCharArray(ex.bstrDescription) : QString();
    if (detail.isEmpty()) detail = QStringLiteral("0x%1").arg(quint32(hr), 8, 16, QLatin1Char('0'));
    return tr("The scanner could not scan (%1).").arg(detail);
}

QString g_deviceId;  // the scanner chosen the first time, for the next pages

}  // namespace

Outcome scanPage(const QString& imagePath, QString* error) {
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    struct Uninit {
        bool on;
        ~Uninit() {
            if (on) CoUninitialize();
        }
    } uninit{SUCCEEDED(init)};
    auto fail = [&](const QString& m) {
        if (error) *error = m;
        return Outcome::Failed;
    };
    CLSID clsid;
    if (FAILED(CLSIDFromProgID(L"WIA.CommonDialog", &clsid))) return fail(tr("Scanning is not available on this computer (Windows Image Acquisition is missing)."));
    IDispatch* raw = nullptr;
    if (FAILED(CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_IDispatch, reinterpret_cast<void**>(&raw))))
        return fail(tr("Scanning is not available on this computer (Windows Image Acquisition is missing)."));
    Disp dialog(raw);

    // the scanner: chosen once (Windows asks only when there are several)
    if (g_deviceId.isEmpty()) {
        VARIANT dev;
        VariantInit(&dev);
        EXCEPINFO ex{};
        // ShowSelectDevice(DeviceType = Scanner, AlwaysSelectDevice = false, CancelError = false)
        const HRESULT hr = dialog.call(L"ShowSelectDevice", DISPATCH_METHOD, {vInt(1), vBool(false), vBool(false)}, &dev, &ex);
        if (FAILED(hr)) return fail(message(hr, ex));
        if (dev.vt != VT_DISPATCH || !dev.pdispVal) {
            VariantClear(&dev);
            return Outcome::Cancelled;
        }
        Disp device(dev.pdispVal);  // takes the reference
        VARIANT id;
        VariantInit(&id);
        if (SUCCEEDED(device.call(L"DeviceID", DISPATCH_PROPERTYGET, {}, &id)) && id.vt == VT_BSTR) g_deviceId = QString::fromWCharArray(id.bstrVal);
        VariantClear(&id);
    }

    // the device and its first item (the flatbed or the feeder)
    CLSID mgrId;
    IDispatch* mgrRaw = nullptr;
    if (FAILED(CLSIDFromProgID(L"WIA.DeviceManager", &mgrId)) ||
        FAILED(CoCreateInstance(mgrId, nullptr, CLSCTX_INPROC_SERVER, IID_IDispatch, reinterpret_cast<void**>(&mgrRaw))))
        return fail(tr("Scanning is not available on this computer (Windows Image Acquisition is missing)."));
    Disp manager(mgrRaw);
    VARIANT infos;
    VariantInit(&infos);
    Disp device;
    if (SUCCEEDED(manager.call(L"DeviceInfos", DISPATCH_PROPERTYGET, {}, &infos)) && infos.vt == VT_DISPATCH) {
        Disp list(infos.pdispVal);
        VARIANT count;
        VariantInit(&count);
        list.call(L"Count", DISPATCH_PROPERTYGET, {}, &count);
        for (long i = 1; i <= count.lVal && !device.p; ++i) {
            VARIANT info;
            VariantInit(&info);
            VARIANT index = vInt(i);
            if (FAILED(list.call(L"Item", DISPATCH_METHOD | DISPATCH_PROPERTYGET, {index}, &info)) || info.vt != VT_DISPATCH) continue;
            Disp di(info.pdispVal);
            VARIANT id;
            VariantInit(&id);
            di.call(L"DeviceID", DISPATCH_PROPERTYGET, {}, &id);
            const bool match = id.vt == VT_BSTR && QString::fromWCharArray(id.bstrVal) == g_deviceId;
            VariantClear(&id);
            if (!match) continue;
            VARIANT d;
            VariantInit(&d);
            EXCEPINFO ex{};
            const HRESULT hr = di.call(L"Connect", DISPATCH_METHOD, {}, &d, &ex);
            if (FAILED(hr)) {
                g_deviceId.clear();
                return fail(message(hr, ex));
            }
            if (d.vt == VT_DISPATCH) device = Disp(d.pdispVal);
        }
    }
    if (!device.p) {
        g_deviceId.clear();
        return fail(message(HRESULT(0x80210015), EXCEPINFO{}));
    }

    // the scan window of Windows: picture type, preview, Scan
    VARIANT items;
    VariantInit(&items);
    EXCEPINFO ex{};
    // ShowSelectItems(Device, Intent = colour, Bias = best quality, SingleSelect, UseCommonUI, CancelError)
    VARIANT devArg;
    VariantInit(&devArg);
    devArg.vt = VT_DISPATCH;
    devArg.pdispVal = device.p;
    HRESULT hr = dialog.call(L"ShowSelectItems", DISPATCH_METHOD, {devArg, vInt(1), vInt(131072), vBool(true), vBool(true), vBool(false)}, &items, &ex);
    if (FAILED(hr)) return fail(message(hr, ex));
    if (items.vt != VT_DISPATCH || !items.pdispVal) {
        VariantClear(&items);
        return Outcome::Cancelled;
    }
    Disp itemList(items.pdispVal);
    VARIANT count;
    VariantInit(&count);
    itemList.call(L"Count", DISPATCH_PROPERTYGET, {}, &count);
    if (count.lVal < 1) return Outcome::Cancelled;
    VARIANT itemV;
    VariantInit(&itemV);
    if (FAILED(itemList.call(L"Item", DISPATCH_METHOD | DISPATCH_PROPERTYGET, {vInt(1)}, &itemV)) || itemV.vt != VT_DISPATCH) return Outcome::Cancelled;
    Disp item(itemV.pdispVal);

    // ShowTransfer(Item, FormatID = PNG, CancelError): the progress window while the page is scanned
    VARIANT image;
    VariantInit(&image);
    VARIANT itemArg;
    VariantInit(&itemArg);
    itemArg.vt = VT_DISPATCH;
    itemArg.pdispVal = item.p;
    VARIANT fmt = vStr(QStringLiteral("{B96B3CAF-0728-11D3-9D7B-0000F81EF32E}"));
    ex = EXCEPINFO{};
    hr = dialog.call(L"ShowTransfer", DISPATCH_METHOD, {itemArg, fmt, vBool(false)}, &image, &ex);
    VariantClear(&fmt);
    if (FAILED(hr)) return fail(message(hr, ex));
    if (image.vt != VT_DISPATCH || !image.pdispVal) {
        VariantClear(&image);
        return Outcome::Cancelled;
    }
    Disp file(image.pdispVal);
    QFile::remove(imagePath);
    VARIANT path = vStr(imagePath);
    VARIANT ignored;
    VariantInit(&ignored);
    ex = EXCEPINFO{};
    hr = file.call(L"SaveFile", DISPATCH_METHOD, {path}, &ignored, &ex);
    VariantClear(&path);
    if (FAILED(hr)) return fail(message(hr, ex));
    return Outcome::Scanned;
}

#else
Outcome scanPage(const QString&, QString* error) {
    if (error) *error = tr("Scanning is available on Windows only.");
    return Outcome::Failed;
}
#endif

}  // namespace yeria::scanner
