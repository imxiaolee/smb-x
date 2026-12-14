#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <new>
#include <stdint.h>

extern "C" {
void export_free(void *);
size_t export_count(void *);
const wchar_t *export_entry(void *, size_t, bool *, uint64_t *);
void *export_open(void *, size_t);
bool export_read(void *, uint64_t, void *, ULONG);
void export_close(void *);
}

extern "C" int win_pick(wchar_t *path, size_t capacity) {
    IFileOpenDialog *dialog = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
    if (FAILED(hr)) return -1;
    DWORD options = 0;
    hr = dialog->GetOptions(&options);
    if (SUCCEEDED(hr)) hr = dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    if (SUCCEEDED(hr)) hr = dialog->Show(GetActiveWindow());
    int result = hr == HRESULT_FROM_WIN32(ERROR_CANCELLED) ? 0 : -1;
    IShellItem *item = nullptr;
    if (SUCCEEDED(hr) && SUCCEEDED(dialog->GetResult(&item))) {
        PWSTR value = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &value))) {
            size_t length = wcslen(value);
            if (length < capacity) {
                memcpy(path, value, (length + 1) * sizeof(wchar_t));
                result = static_cast<int>(length);
            }
            CoTaskMemFree(value);
        }
        item->Release();
    }
    dialog->Release();
    return result;
}

// COM objects stay in the source apartment. The shell may retain a stream
// after releasing the data object, so each stream owns its own SMB reader.
template<class T, class I> struct Object : I {
    LONG refs = 1;
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG n = InterlockedDecrement(&refs);
        if (!n) {
            T *self = static_cast<T *>(this);
            self->~T();
            CoTaskMemFree(self);
        }
        return n;
    }
    static T *create() {
        void *mem = CoTaskMemAlloc(sizeof(T));
        return mem ? new(mem) T() : nullptr;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != __uuidof(I) &&
            !(iid == IID_ISequentialStream && __uuidof(I) == IID_IStream)) return E_NOINTERFACE;
        *out = static_cast<I *>(this);
        AddRef();
        return S_OK;
    }
};

struct Stream final : Object<Stream, IStream> {
    void *reader = nullptr;
    uint64_t size = 0, pos = 0;
    ~Stream() { if (reader) export_close(reader); }
    HRESULT STDMETHODCALLTYPE Read(void *out, ULONG count, ULONG *read) override {
        if (read) *read = 0;
        if (count && !out) return STG_E_INVALIDPOINTER;
        ULONG n = pos >= size ? 0 : static_cast<ULONG>(size - pos < count ? size - pos : count);
        if (n && !export_read(reader, pos, out, n)) return STG_E_READFAULT;
        pos += n;
        if (read) *read = n;
        return n == count ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER by, DWORD origin, ULARGE_INTEGER *where) override {
        if (origin > STREAM_SEEK_END) return STG_E_INVALIDFUNCTION;
        uint64_t base = origin == STREAM_SEEK_SET ? 0 : origin == STREAM_SEEK_CUR ? pos : size;
        uint64_t next = base + by.QuadPart;
        if (next > INT64_MAX || (by.QuadPart < 0 && next > base)) return STG_E_INVALIDFUNCTION;
        pos = next;
        if (where) where->QuadPart = pos;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Stat(STATSTG *s, DWORD) override {
        if (!s) return E_POINTER;
        *s = {};
        s->type = STGTY_STREAM;
        s->cbSize.QuadPart = size;
        s->grfMode = STGM_READ;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CopyTo(IStream *dest, ULARGE_INTEGER count, ULARGE_INTEGER *read, ULARGE_INTEGER *written) override {
        if (!dest) return E_POINTER;
        if (read) read->QuadPart = 0;
        if (written) written->QuadPart = 0;
        BYTE buffer[32768];
        while (count.QuadPart) {
            ULONG n = 0, sent = 0;
            HRESULT hr = Read(buffer, count.QuadPart < sizeof(buffer) ? (ULONG)count.QuadPart : sizeof(buffer), &n);
            if (FAILED(hr) || !n) return hr;
            if (read) read->QuadPart += n;
            hr = dest->Write(buffer, n, &sent);
            if (written) written->QuadPart += sent;
            if (FAILED(hr)) return hr;
            if (sent != n) return STG_E_WRITEFAULT;
            count.QuadPart -= sent;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Write(const void *,ULONG,ULONG *) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Revert() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER,ULARGE_INTEGER,DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER,ULARGE_INTEGER,DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Clone(IStream **) override { return E_NOTIMPL; }
};

struct Files final : Object<Files, IDataObject> {
    void *data = nullptr;
    CLIPFORMAT names = (CLIPFORMAT)RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW);
    CLIPFORMAT contents = (CLIPFORMAT)RegisterClipboardFormatW(CFSTR_FILECONTENTS);
    ~Files() { if (data) export_free(data); }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC *fmt) override {
        if (!fmt) return E_POINTER;
        if (fmt->dwAspect != DVASPECT_CONTENT) return DV_E_DVASPECT;
        if (fmt->cfFormat == names) return (fmt->tymed & TYMED_HGLOBAL) ? S_OK : DV_E_TYMED;
        if (fmt->cfFormat == contents) return (fmt->tymed & TYMED_ISTREAM) ? S_OK : DV_E_TYMED;
        return DV_E_FORMATETC;
    }
    HRESULT STDMETHODCALLTYPE GetData(FORMATETC *fmt, STGMEDIUM *out) override {
        if (!out) return E_POINTER;
        *out = {};
        HRESULT hr = QueryGetData(fmt);
        if (FAILED(hr)) return hr;
        size_t count = export_count(data);
        if (!count) return E_FAIL;
        if (fmt->cfFormat == contents) {
            if (fmt->lindex < 0 || (size_t)fmt->lindex >= count) return DV_E_LINDEX;
            bool dir;
            uint64_t size;
            export_entry(data, fmt->lindex, &dir, &size);
            if (dir) return DV_E_LINDEX;
            Stream *stream = Stream::create();
            if (!stream) return E_OUTOFMEMORY;
            stream->size = size;
            stream->reader = export_open(data, fmt->lindex);
            if (!stream->reader) { stream->Release(); return STG_E_READFAULT; }
            out->tymed = TYMED_ISTREAM;
            out->pstm = stream;
            return S_OK;
        }
        HGLOBAL mem = GlobalAlloc(GHND, sizeof(FILEGROUPDESCRIPTORW) + (count - 1) * sizeof(FILEDESCRIPTORW));
        if (!mem) return E_OUTOFMEMORY;
        auto *group = static_cast<FILEGROUPDESCRIPTORW *>(GlobalLock(mem));
        if (!group) { GlobalFree(mem); return E_OUTOFMEMORY; }
        group->cItems = (UINT)count;
        for (size_t i = 0; i < count; ++i) {
            auto &fd = group->fgd[i];
            bool dir;
            uint64_t size;
            const wchar_t *path = export_entry(data, i, &dir, &size);
            fd.dwFlags = FD_ATTRIBUTES | FD_PROGRESSUI | (dir ? 0 : FD_FILESIZE);
            fd.dwFileAttributes = dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
            fd.nFileSizeHigh = (DWORD)(size >> 32);
            fd.nFileSizeLow = (DWORD)size;
            memcpy(fd.cFileName, path, (wcslen(path) + 1) * sizeof(wchar_t));
        }
        GlobalUnlock(mem);
        out->tymed = TYMED_HGLOBAL;
        out->hGlobal = mem;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD direction, IEnumFORMATETC **out) override {
        if (direction != DATADIR_GET) return E_NOTIMPL;
        FORMATETC formats[] = {{names,nullptr,DVASPECT_CONTENT,-1,TYMED_HGLOBAL},
                               {contents,nullptr,DVASPECT_CONTENT,-1,TYMED_ISTREAM}};
        return SHCreateStdEnumFmtEtc(2, formats, out);
    }
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC *, STGMEDIUM *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC *,FORMATETC *out) override { if (out) out->ptd=nullptr; return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC *,STGMEDIUM *,BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC *,DWORD,IAdviseSink *,DWORD *) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA **) override { return OLE_E_ADVISENOTSUPPORTED; }
};

struct Source final : Object<Source, IDropSource> {
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL escape, DWORD keys) override {
        if (escape || (keys & MK_RBUTTON)) return DRAGDROP_S_CANCEL;
        return keys & MK_LBUTTON ? S_OK : DRAGDROP_S_DROP;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }
};

extern "C" HRESULT win_drag(void *data) {
    HRESULT hr = OleInitialize(nullptr);
    if (FAILED(hr)) { export_free(data); return hr; }
    Files *files = Files::create();
    Source *source = Source::create();
    if (files) files->data = data;
    else export_free(data);
    if (!files || !source) hr = E_OUTOFMEMORY;
    else if (GetAsyncKeyState(VK_LBUTTON) & 0x8000) {
        DWORD effect = 0;
        hr = DoDragDrop(files, source, DROPEFFECT_COPY, &effect);
    }
    if (files) files->Release();
    if (source) source->Release();
    OleUninitialize();
    return hr;
}
