#include "fileops.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#endif

namespace tagnav::platform {

#ifdef Q_OS_WIN
namespace {

QString nativeOf(const QString& path) {
    return QDir::toNativeSeparators(QDir::cleanPath(path));
}

const wchar_t* wide(const QString& s) {
    return reinterpret_cast<const wchar_t*>(s.utf16());
}

QString pathOf(IShellItem* item) {
    if (!item)
        return QString();
    PWSTR name = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &name)) || !name)
        return QString();
    const QString out = QDir::cleanPath(QDir::fromNativeSeparators(QString::fromWCharArray(name)));
    CoTaskMemFree(name);
    return out;
}

IShellItem* itemFor(const QString& path) {
    IShellItem* item = nullptr;
    if (FAILED(SHCreateItemFromParsingName(wide(nativeOf(path)), nullptr, IID_PPV_ARGS(&item))))
        return nullptr;
    return item;
}

// Collects (old, new) for every item the shell really moved / copied / renamed.
// Lives on the stack for the duration of PerformOperations, so Release never deletes.
class ProgressSink final : public IFileOperationProgressSink {
public:
    QList<QPair<QString, QString>> done;

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv)
            return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(IFileOperationProgressSink)) {
            *ppv = static_cast<IFileOperationProgressSink*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&m_ref)); }
    STDMETHODIMP_(ULONG) Release() override { return static_cast<ULONG>(InterlockedDecrement(&m_ref)); }

    // IFileOperationProgressSink
    STDMETHODIMP StartOperations() override { return S_OK; }
    STDMETHODIMP FinishOperations(HRESULT) override { return S_OK; }
    STDMETHODIMP PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    STDMETHODIMP PostRenameItem(DWORD, IShellItem* item, LPCWSTR, HRESULT hr,
                                IShellItem* created) override {
        record(item, hr, created);
        return S_OK;
    }
    STDMETHODIMP PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    STDMETHODIMP PostMoveItem(DWORD, IShellItem* item, IShellItem*, LPCWSTR, HRESULT hr,
                              IShellItem* created) override {
        record(item, hr, created);
        return S_OK;
    }
    STDMETHODIMP PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    STDMETHODIMP PostCopyItem(DWORD, IShellItem* item, IShellItem*, LPCWSTR, HRESULT hr,
                              IShellItem* created) override {
        record(item, hr, created);
        return S_OK;
    }
    STDMETHODIMP PreDeleteItem(DWORD, IShellItem*) override { return S_OK; }
    STDMETHODIMP PostDeleteItem(DWORD, IShellItem*, HRESULT, IShellItem*) override { return S_OK; }
    STDMETHODIMP PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    STDMETHODIMP PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT,
                             IShellItem*) override {
        return S_OK;
    }
    STDMETHODIMP UpdateProgress(UINT, UINT) override { return S_OK; }
    STDMETHODIMP ResetTimer() override { return S_OK; }
    STDMETHODIMP PauseTimer() override { return S_OK; }
    STDMETHODIMP ResumeTimer() override { return S_OK; }

private:
    void record(IShellItem* item, HRESULT hr, IShellItem* created) {
        // Skipped items ("Skip this file") succeed without creating anything.
        if (FAILED(hr) || !created)
            return;
        const QString from = pathOf(item);
        const QString to = pathOf(created);
        if (!from.isEmpty() && !to.isEmpty() && from != to)  // includes case-only renames
            done.append({from, to});
    }

    LONG m_ref = 1;
};

// Owns one IFileOperation with our progress sink attached (COM set up and torn down).
class ShellOp {
public:
    explicit ShellOp(quintptr parentWindow) {
        const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        m_uninit = SUCCEEDED(init);  // S_FALSE (already initialised) must be balanced too
        const HRESULT hr =
            CoCreateInstance(__uuidof(FileOperation), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&fo));
        if (FAILED(hr) || !fo) {
            fo = nullptr;
            error = QStringLiteral("Windows file operation is not available (0x%1)")
                        .arg(static_cast<quint32>(hr), 8, 16, QLatin1Char('0'));
            return;
        }
        if (parentWindow)
            fo->SetOwnerWindow(reinterpret_cast<HWND>(parentWindow));
        m_advised = SUCCEEDED(fo->Advise(&m_sink, &m_cookie));
    }
    ~ShellOp() {
        if (fo) {
            if (m_advised)
                fo->Unadvise(m_cookie);
            fo->Release();
        }
        if (m_uninit)
            CoUninitialize();
    }
    ShellOp(const ShellOp&) = delete;
    ShellOp& operator=(const ShellOp&) = delete;

    // Runs the queued items and fills done / aborted / error of `res`.
    void perform(int queued, const QStringList& notFound, FileOpResult& res) {
        if (queued > 0) {
            const HRESULT hr = fo->PerformOperations();
            BOOL aborted = FALSE;
            fo->GetAnyOperationsAborted(&aborted);
            res.aborted = aborted || hr == HRESULT_FROM_WIN32(ERROR_CANCELLED);
            if (FAILED(hr) && !res.aborted)
                res.error = QStringLiteral("File operation failed (0x%1)")
                                .arg(static_cast<quint32>(hr), 8, 16, QLatin1Char('0'));
        }
        if (!notFound.isEmpty() && res.error.isEmpty())
            res.error = QStringLiteral("Not found: %1").arg(notFound.join(QStringLiteral(", ")));
        res.done = m_sink.done;
    }

    IFileOperation* fo = nullptr;
    QString error;

private:
    ProgressSink m_sink;
    DWORD m_cookie = 0;
    bool m_advised = false;
    bool m_uninit = false;
};

// Recycle Bin item properties (defined here because older MinGW headers lack them).
const PROPERTYKEY kPkeyFileName = {
    {0x41CF5AE0, 0xF75A, 0x4806, {0xBD, 0x87, 0x59, 0xC7, 0xD9, 0x24, 0x8E, 0xB9}}, 100};
const PROPERTYKEY kPkeyDeletedFrom = {
    {0x9B174B33, 0x40FF, 0x11D2, {0xA2, 0x7E, 0x00, 0xC0, 0x4F, 0xC3, 0x08, 0x71}}, 2};
const PROPERTYKEY kPkeyDateDeleted = {
    {0x9B174B33, 0x40FF, 0x11D2, {0xA2, 0x7E, 0x00, 0xC0, 0x4F, 0xC3, 0x08, 0x71}}, 3};

QString stringProp(IShellItem2* item, const PROPERTYKEY& key) {
    PWSTR s = nullptr;
    if (FAILED(item->GetString(key, &s)) || !s)
        return QString();
    const QString out = QString::fromWCharArray(s);
    CoTaskMemFree(s);
    return out;
}

}  // namespace

FileOpResult fileOperation(FileOp op, const QStringList& sources, const QString& target,
                           quintptr parentWindow) {
    FileOpResult res;
    if (sources.isEmpty())
        return res;
    ShellOp shell(parentWindow);
    if (!shell.fo) {
        res.error = shell.error;
        return res;
    }

    DWORD flags = FOF_ALLOWUNDO | FOF_NOCONFIRMMKDIR;
    if (op == FileOp::Recycle)
        flags |= FOFX_RECYCLEONDELETE;
    else if (op == FileOp::Delete)
        flags = FOF_NOCONFIRMMKDIR;  // no undo = permanent; the shell still asks to confirm
    if (op == FileOp::Copy) {
        // Copy into the item's own folder: make "name - Copy" like Explorer does.
        // (Elsewhere a name clash shows the normal Replace / Skip dialog.)
        const QString destDir = QDir::cleanPath(target);
        for (const QString& src : sources)
            if (QFileInfo(src).absolutePath().compare(destDir, Qt::CaseInsensitive) == 0)
                flags |= FOF_RENAMEONCOLLISION;
    }
    shell.fo->SetOperationFlags(flags);

    IShellItem* dest = nullptr;
    if (op == FileOp::Move || op == FileOp::Copy) {
        dest = itemFor(target);
        if (!dest) {
            res.error = QStringLiteral("Folder not found: %1").arg(nativeOf(target));
            return res;
        }
    }

    int queued = 0;
    QStringList notFound, queuedPaths;
    for (const QString& src : sources) {
        IShellItem* item = itemFor(src);
        if (!item) {
            notFound << nativeOf(src);
            continue;
        }
        queuedPaths << src;
        HRESULT hr = E_FAIL;
        switch (op) {
        case FileOp::Move:
            hr = shell.fo->MoveItem(item, dest, nullptr, nullptr);
            break;
        case FileOp::Copy:
            hr = shell.fo->CopyItem(item, dest, nullptr, nullptr);
            break;
        case FileOp::Rename:
            hr = shell.fo->RenameItem(item, wide(target), nullptr);
            break;
        case FileOp::Recycle:
        case FileOp::Delete:
            hr = shell.fo->DeleteItem(item, nullptr);
            break;
        }
        item->Release();
        if (SUCCEEDED(hr))
            ++queued;
        if (op == FileOp::Rename)
            break;  // one item only
    }

    shell.perform(queued, notFound, res);
    if (dest)
        dest->Release();

    if (op == FileOp::Recycle || op == FileOp::Delete) {
        for (const QString& src : std::as_const(queuedPaths))  // only items that existed
            if (!QFileInfo::exists(src))
                res.deleted << QDir::cleanPath(src);
    }
    return res;
}

FileOpResult moveToPaths(const QList<QPair<QString, QString>>& fromTo, quintptr parentWindow) {
    FileOpResult res;
    if (fromTo.isEmpty())
        return res;
    ShellOp shell(parentWindow);
    if (!shell.fo) {
        res.error = shell.error;
        return res;
    }
    shell.fo->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOCONFIRMMKDIR);

    int queued = 0;
    QStringList notFound;
    for (const auto& m : fromTo) {
        const QFileInfo to(QDir::cleanPath(m.second));
        QDir().mkpath(to.absolutePath());
        IShellItem* item = itemFor(m.first);
        IShellItem* dest = itemFor(to.absolutePath());
        if (item && dest &&
            SUCCEEDED(shell.fo->MoveItem(item, dest, wide(to.fileName()), nullptr)))
            ++queued;
        else
            notFound << nativeOf(m.first);
        if (item)
            item->Release();
        if (dest)
            dest->Release();
    }
    shell.perform(queued, notFound, res);
    return res;
}

FileOpResult restoreFromRecycleBin(const QStringList& originalPaths, quintptr parentWindow) {
    FileOpResult res;
    if (originalPaths.isEmpty())
        return res;
    ShellOp shell(parentWindow);  // also initialises COM for the enumeration below
    if (!shell.fo) {
        res.error = shell.error;
        return res;
    }
    shell.fo->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOCONFIRMMKDIR);

    QHash<QString, QString> wanted;  // lower-case clean path -> clean path
    for (const QString& p : originalPaths)
        wanted.insert(QDir::cleanPath(p).toLower(), QDir::cleanPath(p));

    // Find the newest Recycle Bin entry for each original path.
    struct Found {
        IShellItem* item = nullptr;
        quint64 when = 0;
    };
    QHash<QString, Found> found;
    IShellItem* bin = nullptr;
    IEnumShellItems* items = nullptr;
    if (SUCCEEDED(SHGetKnownFolderItem(FOLDERID_RecycleBinFolder, KF_FLAG_DEFAULT, nullptr,
                                       IID_PPV_ARGS(&bin))) &&
        SUCCEEDED(bin->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&items)))) {
        IShellItem* it = nullptr;
        while (items->Next(1, &it, nullptr) == S_OK) {
            IShellItem2* it2 = nullptr;
            bool keep = false;
            if (SUCCEEDED(it->QueryInterface(IID_PPV_ARGS(&it2)))) {
                const QString from = QDir::fromNativeSeparators(stringProp(it2, kPkeyDeletedFrom));
                const QString name = stringProp(it2, kPkeyFileName);
                const QString key = QDir::cleanPath(from + QLatin1Char('/') + name).toLower();
                FILETIME ft = {};
                it2->GetFileTime(kPkeyDateDeleted, &ft);
                const quint64 when = (quint64(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
                if (!from.isEmpty() && !name.isEmpty() && wanted.contains(key)) {
                    Found& f = found[key];
                    if (!f.item || when > f.when) {
                        if (f.item)
                            f.item->Release();
                        f.item = it;
                        f.when = when;
                        keep = true;
                    }
                }
                it2->Release();
            }
            if (!keep)
                it->Release();
        }
    }
    if (items)
        items->Release();
    if (bin)
        bin->Release();

    int queued = 0;
    QStringList notFound;
    for (auto w = wanted.constBegin(); w != wanted.constEnd(); ++w) {
        const auto f = found.constFind(w.key());
        if (f == found.constEnd()) {
            notFound << nativeOf(w.value());
            continue;
        }
        const QFileInfo to(w.value());
        QDir().mkpath(to.absolutePath());
        IShellItem* dest = itemFor(to.absolutePath());
        if (dest && SUCCEEDED(shell.fo->MoveItem(f->item, dest, wide(to.fileName()), nullptr)))
            ++queued;
        else
            notFound << nativeOf(w.value());
        if (dest)
            dest->Release();
    }
    shell.perform(queued, QStringList(), res);
    for (const Found& f : std::as_const(found))
        f.item->Release();
    if (!notFound.isEmpty() && res.error.isEmpty())
        res.error = QStringLiteral("Not found in the Recycle Bin: %1")
                        .arg(notFound.join(QStringLiteral(", ")));
    return res;
}

bool openWithDialog(const QString& path, quintptr parentWindow) {
    const QString native = nativeOf(path);
    OPENASINFO info = {};
    info.pcszFile = wide(native);
    info.oaifInFlags = OAIF_ALLOW_REGISTRATION | OAIF_EXEC;
    const HRESULT hr = SHOpenWithDialog(reinterpret_cast<HWND>(parentWindow), &info);
    return SUCCEEDED(hr) || hr == HRESULT_FROM_WIN32(ERROR_CANCELLED);
}

QString sendToFolder() {
    PWSTR dir = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_SendTo, 0, nullptr, &dir)) || !dir)
        return QString();
    const QString out = QDir::cleanPath(QDir::fromNativeSeparators(QString::fromWCharArray(dir)));
    CoTaskMemFree(dir);
    return out;
}

bool createShortcut(const QString& lnkPath, const QString& target, const QString& description,
                    QString* err) {
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IShellLinkW* link = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link));
    if (SUCCEEDED(hr)) {
        const QString nativeTarget = nativeOf(target);
        const QString workDir = nativeOf(QFileInfo(target).absolutePath());
        link->SetPath(wide(nativeTarget));
        link->SetWorkingDirectory(wide(workDir));
        link->SetDescription(wide(description));
        link->SetIconLocation(wide(nativeTarget), 0);
        IPersistFile* file = nullptr;
        hr = link->QueryInterface(IID_PPV_ARGS(&file));
        if (SUCCEEDED(hr)) {
            const QString nativeLnk = nativeOf(lnkPath);
            hr = file->Save(wide(nativeLnk), TRUE);
            file->Release();
        }
        link->Release();
    }
    if (SUCCEEDED(init))
        CoUninitialize();
    if (FAILED(hr)) {
        if (err)
            *err = QStringLiteral("Could not create the shortcut (0x%1).")
                       .arg(static_cast<quint32>(hr), 8, 16, QLatin1Char('0'));
        return false;
    }
    return true;
}

void allowOtherToForeground() {
    AllowSetForegroundWindow(ASFW_ANY);
}

#else  // ---------------------------------------------------------------------

namespace {

bool copyRecursively(const QString& from, const QString& to) {
    const QFileInfo fi(from);
    if (!fi.isDir())
        return QFile::copy(from, to);
    if (!QDir().mkpath(to))
        return false;
    const QFileInfoList list = QDir(from).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot);
    for (const QFileInfo& e : list)
        if (!copyRecursively(e.absoluteFilePath(), to + QLatin1Char('/') + e.fileName()))
            return false;
    return true;
}

}  // namespace

FileOpResult fileOperation(FileOp op, const QStringList& sources, const QString& target,
                           quintptr parentWindow) {
    Q_UNUSED(parentWindow);
    FileOpResult res;
    QStringList failed;
    for (const QString& srcIn : sources) {
        const QString src = QDir::cleanPath(srcIn);
        const QFileInfo fi(src);
        if (!fi.exists()) {
            failed << src;
            continue;
        }
        switch (op) {
        case FileOp::Move:
        case FileOp::Copy:
        case FileOp::Rename: {
            const QString to = QDir::cleanPath(
                op == FileOp::Rename ? fi.absolutePath() + QLatin1Char('/') + target
                                     : target + QLatin1Char('/') + fi.fileName());
            if (QFileInfo::exists(to)) {
                failed << src;
                break;
            }
            const bool ok = op == FileOp::Copy ? copyRecursively(src, to) : QFile::rename(src, to);
            if (ok)
                res.done.append({src, to});
            else
                failed << src;
            break;
        }
        case FileOp::Recycle:
        case FileOp::Delete: {
            const bool ok = op == FileOp::Recycle ? QFile::moveToTrash(src)
                            : fi.isDir()          ? QDir(src).removeRecursively()
                                                  : QFile::remove(src);
            if (ok)
                res.deleted << src;
            else
                failed << src;
            break;
        }
        }
        if (op == FileOp::Rename)
            break;
    }
    if (!failed.isEmpty())
        res.error = QStringLiteral("Could not process: %1").arg(failed.join(QStringLiteral(", ")));
    return res;
}

FileOpResult moveToPaths(const QList<QPair<QString, QString>>& fromTo, quintptr parentWindow) {
    Q_UNUSED(parentWindow);
    FileOpResult res;
    QStringList failed;
    for (const auto& m : fromTo) {
        const QString to = QDir::cleanPath(m.second);
        QDir().mkpath(QFileInfo(to).absolutePath());
        if (!QFileInfo::exists(to) && QFile::rename(m.first, to))
            res.done.append({QDir::cleanPath(m.first), to});
        else
            failed << m.first;
    }
    if (!failed.isEmpty())
        res.error = QStringLiteral("Could not process: %1").arg(failed.join(QStringLiteral(", ")));
    return res;
}

FileOpResult restoreFromRecycleBin(const QStringList& originalPaths, quintptr parentWindow) {
    Q_UNUSED(originalPaths);
    Q_UNUSED(parentWindow);
    FileOpResult res;
    res.error = QStringLiteral("Restoring from the trash is only supported on Windows.");
    return res;
}

bool openWithDialog(const QString& path, quintptr parentWindow) {
    Q_UNUSED(path);
    Q_UNUSED(parentWindow);
    return false;
}

QString sendToFolder() {
    return QString();
}

bool createShortcut(const QString& lnkPath, const QString& target, const QString& description,
                    QString* err) {
    Q_UNUSED(lnkPath);
    Q_UNUSED(target);
    Q_UNUSED(description);
    if (err)
        *err = QStringLiteral("Shortcuts are only supported on Windows.");
    return false;
}

void allowOtherToForeground() {}

#endif

}  // namespace tagnav::platform
