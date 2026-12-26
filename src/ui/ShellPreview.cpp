#include "ShellPreview.h"

#include <QDir>
#include <QFileInfo>
#include <QResizeEvent>

#include <iterator>
#include <string>

#ifdef Q_OS_WIN
#include <windows.h>
#include <objbase.h>
#include <propsys.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#endif

namespace tagnav {

#ifdef Q_OS_WIN

namespace {

// Shell extension key of preview handlers (IPreviewHandler).
const wchar_t kPreviewHandlerKey[] = L"{8895b1c6-b41f-4c1c-a562-0d564250836f}";

bool handlerFor(const QString& path, CLSID* clsid) {
    const QString suffix = QFileInfo(path).suffix();
    if (suffix.isEmpty())
        return false;
    const std::wstring ext = (QStringLiteral(".") + suffix).toStdWString();
    wchar_t buf[64] = {};
    DWORD len = static_cast<DWORD>(std::size(buf));
    if (FAILED(AssocQueryStringW(ASSOCF_INIT_DEFAULTTOSTAR, ASSOCSTR_SHELLEXTENSION, ext.c_str(),
                                 kPreviewHandlerKey, buf, &len)))
        return false;
    return SUCCEEDED(CLSIDFromString(buf, clsid));
}

// Hands the file to the handler. Handlers support one or more of three ways;
// a stream opened with "deny none" sharing is tried first, so the file is not
// locked against renames or deletes while it is shown.
HRESULT initialize(IPreviewHandler* h, const std::wstring& path, int method) {
    HRESULT hr = E_NOINTERFACE;
    switch (method) {
    case 0: {
        IInitializeWithStream* init = nullptr;
        if (FAILED(h->QueryInterface(IID_PPV_ARGS(&init))))
            return E_NOINTERFACE;
        IStream* stream = nullptr;
        hr = SHCreateStreamOnFileEx(path.c_str(), STGM_READ | STGM_SHARE_DENY_NONE, FILE_ATTRIBUTE_NORMAL,
                                    FALSE, nullptr, &stream);
        if (SUCCEEDED(hr)) {
            hr = init->Initialize(stream, STGM_READ);
            stream->Release();
        }
        init->Release();
        break;
    }
    case 1: {
        IInitializeWithItem* init = nullptr;
        if (FAILED(h->QueryInterface(IID_PPV_ARGS(&init))))
            return E_NOINTERFACE;
        IShellItem* item = nullptr;
        hr = SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item));
        if (SUCCEEDED(hr)) {
            hr = init->Initialize(item, STGM_READ);
            item->Release();
        }
        init->Release();
        break;
    }
    case 2: {
        IInitializeWithFile* init = nullptr;
        if (FAILED(h->QueryInterface(IID_PPV_ARGS(&init))))
            return E_NOINTERFACE;
        hr = init->Initialize(path.c_str(), STGM_READ);
        init->Release();
        break;
    }
    }
    return hr;
}

RECT clientRect(const QWidget* w) {
    const qreal dpr = w->devicePixelRatioF();
    RECT rc;
    rc.left = 0;
    rc.top = 0;
    rc.right = static_cast<LONG>(w->width() * dpr);
    rc.bottom = static_cast<LONG>(w->height() * dpr);
    return rc;
}

}  // namespace

ShellPreview::ShellPreview(QWidget* parent) : QWidget(parent) {
    setAttribute(Qt::WA_NativeWindow);  // the handler needs a window of its own to draw into
    setAttribute(Qt::WA_DontCreateNativeAncestors);
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    m_comInit = SUCCEEDED(hr);  // S_FALSE (already initialised) must be balanced too
}

ShellPreview::~ShellPreview() {
    unload();
    if (m_comInit)
        CoUninitialize();
}

bool ShellPreview::available(const QString& path) {
    CLSID clsid;
    return handlerFor(path, &clsid);
}

bool ShellPreview::open(const QString& pathIn, QString* err) {
    unload();
    CLSID clsid;
    if (!handlerFor(pathIn, &clsid)) {
        if (err)
            *err = tr("No preview program is installed for this file type.");
        return false;
    }
    const std::wstring path = QDir::toNativeSeparators(pathIn).toStdWString();
    HRESULT hr = E_FAIL;
    IPreviewHandler* handler = nullptr;
    for (int method = 0; method < 3 && !handler; ++method) {
        // Out of process first (Windows' preview host): a crashing handler cannot
        // take this program down. Some handlers only work in process.
        IPreviewHandler* h = nullptr;
        hr = CoCreateInstance(clsid, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&h));
        if (FAILED(hr))
            hr = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&h));
        if (FAILED(hr))
            break;  // cannot be created at all
        hr = initialize(h, path, method);
        if (SUCCEEDED(hr))
            handler = h;
        else
            h->Release();
    }
    if (!handler) {
        if (err)
            *err = tr("The preview program could not open the file (0x%1).")
                       .arg(static_cast<quint32>(hr), 8, 16, QLatin1Char('0'));
        return false;
    }
    const RECT rc = clientRect(this);
    hr = handler->SetWindow(reinterpret_cast<HWND>(winId()), &rc);
    if (SUCCEEDED(hr))
        hr = handler->DoPreview();
    if (FAILED(hr)) {
        handler->Unload();
        handler->Release();
        if (err)
            *err = tr("The preview program could not show the file (0x%1).")
                       .arg(static_cast<quint32>(hr), 8, 16, QLatin1Char('0'));
        return false;
    }
    m_handler = handler;
    m_path = pathIn;
    return true;
}

void ShellPreview::unload() {
    if (auto* h = static_cast<IPreviewHandler*>(m_handler)) {
        m_handler = nullptr;
        h->Unload();
        h->Release();
    }
    m_path.clear();
}

void ShellPreview::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (auto* h = static_cast<IPreviewHandler*>(m_handler)) {
        const RECT rc = clientRect(this);
        h->SetRect(&rc);
    }
}

#else  // not Windows: no shell preview handlers

ShellPreview::ShellPreview(QWidget* parent) : QWidget(parent) {}
ShellPreview::~ShellPreview() = default;
bool ShellPreview::available(const QString&) { return false; }
bool ShellPreview::open(const QString&, QString* err) {
    if (err)
        *err = tr("Document previews are only available on Windows.");
    return false;
}
void ShellPreview::unload() { m_path.clear(); }
void ShellPreview::resizeEvent(QResizeEvent* event) { QWidget::resizeEvent(event); }

#endif

}  // namespace tagnav
