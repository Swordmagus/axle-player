#pragma once

#include "directshow_bitmap_subtitles.h"
#include "ffi_guard.h"
#include "win32_handle.h"
#include <dshow.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <cwchar>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace media::text_subtitles {
// LAV's textual subtitle media types. DVD subpictures use its video decoder.
inline constexpr GUID subtitleType{0xe487eb08,0x6b26,0x4be9,{0x9d,0xd3,0x99,0x34,0x34,0xd3,0x13,0xfd}};
inline constexpr GUID utf8Type{0x87c0b230,0x03a8,0x4fdf,{0x80,0x10,0xb2,0x7a,0x58,0x48,0x20,0x0d}};
inline constexpr GUID ssaType{0x3020560f,0x255a,0x4ddc,{0x80,0x6e,0x6c,0x5c,0xc6,0xdc,0xd7,0x0a}};
inline constexpr GUID assType{0x326444f7,0x686f,0x47ff,{0xa4,0xb2,0xc8,0xc9,0x63,0x07,0xb4,0xc2}};
inline constexpr GUID webVttType{0xc886d215,0xf485,0x40bb,{0x8d,0xb6,0xfa,0xdb,0xc6,0x19,0xa4,0x5d}};

inline bool accepts(const AM_MEDIA_TYPE& type) {
    if (type.majortype == MEDIATYPE_Text) return true;
    if (type.majortype != subtitleType) return false;
    return type.subtype == utf8Type || type.subtype == ssaType ||
           type.subtype == assType || type.subtype == webVttType ||
           bitmap_subtitles::supports(type.subtype);
}

struct Cue {
    double begin{}, end{};
    std::wstring text;
    std::uint64_t serial{};
};

// Hard cap enforced before any Win32 int length cast (BUG-004).
inline constexpr std::size_t maxSubtitleBytes = 4u * 1024u * 1024u;

// Strips BiDi override/embedding/isolate/mark controls (U+202A-U+202E,
// U+2066-U+2069, U+200E-U+200F) and C0/DEL control characters except
// horizontal tab, carriage return, and line feed (BUG-026).
inline constexpr bool isUnsafeSubtitleChar(wchar_t ch) noexcept {
    const auto cp = static_cast<unsigned>(ch);
    if (cp < 0x20u) return cp != 0x09u && cp != 0x0Au && cp != 0x0Du;
    if (cp == 0x7Fu) return true;
    if (cp == 0x200Eu || cp == 0x200Fu) return true;
    if (cp >= 0x202Au && cp <= 0x202Eu) return true;
    if (cp >= 0x2066u && cp <= 0x2069u) return true;
    return false;
}

inline std::wstring sanitize(std::wstring_view input) {
    std::wstring clean;
    clean.reserve(input.size());
    for (wchar_t ch : input) {
        if (!isUnsafeSubtitleChar(ch)) clean.push_back(ch);
    }
    return clean;
}

inline std::wstring decode(std::string_view bytes) {
    if (bytes.empty() || bytes.size() > maxSubtitleBytes) return {};
    if (bytes.size() >= 2 &&
        (bytes.starts_with("\xff\xfe") || bytes.starts_with("\xfe\xff"))) {
        const bool little = bytes.front() == static_cast<char>(0xff);
        std::wstring text;
        text.reserve((bytes.size() - 2) / 2);
        for (size_t i = 2; i + 1 < bytes.size(); i += 2) {
            const auto a = static_cast<unsigned char>(bytes[i]);
            const auto b = static_cast<unsigned char>(bytes[i + 1]);
            const auto unit = static_cast<wchar_t>(little ? (a | (b << 8)) : (b | (a << 8)));
            if (!isUnsafeSubtitleChar(unit)) text.push_back(unit);
        }
        return text;
    }
    if (bytes.starts_with("\xef\xbb\xbf")) bytes.remove_prefix(3);
    if (bytes.empty()) return {};
    // Safe: bytes.size() <= maxSubtitleBytes (4 MiB) << INT_MAX.
    const int size = static_cast<int>(bytes.size());
    int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), size, nullptr, 0);
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (length <= 0) {
        // Avoid locale-dependent CP_ACP smuggling (BUG-026): fall back to
        // replacement-character UTF-8 decoding and sanitize all control/BiDi codes.
        flags = 0;
        length = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), size, nullptr, 0);
    }
    if (length <= 0) return {};
    std::wstring text(static_cast<size_t>(length), L'\0');
    if (MultiByteToWideChar(CP_UTF8, flags, bytes.data(), size, text.data(), length) != length) return {};
    return sanitize(text);
}

inline std::wstring_view trim(std::wstring_view text) {
    const auto first = text.find_first_not_of(L" \t\r\n");
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(L" \t\r\n") - first + 1);
}

inline std::wstring plain(std::wstring_view text, bool ass) {
    std::wstring result;
    result.reserve(std::min<size_t>(text.size(), 4096));
    for (size_t i = 0; i < text.size() && result.size() < 4096; ++i) {
        const auto character = text[i];
        if (character == L'\r' || character == L'\0' || isUnsafeSubtitleChar(character)) continue;
        if (ass && character == L'\\' && i + 1 < text.size()) {
            const auto following = text[i + 1];
            if (following == L'N' || following == L'n' || following == L'h') {
                result += following == L'h' ? L' ' : L'\n';
                ++i;
                continue;
            }
        }
        if (character == L'<' || (ass && character == L'{')) {
            const auto end = text.find(character == L'<' ? L'>' : L'}', i + 1);
            if (end != text.npos) { i = end; continue; }
        }
        result += character;
    }
    return std::wstring(trim(result));
}

inline std::wstring_view afterFields(std::wstring_view value, unsigned count, wchar_t separator) {
    for (unsigned i = 0; i < count; ++i) {
        const auto next = value.find(separator);
        if (next == value.npos) return {};
        value.remove_prefix(next + 1);
    }
    return value;
}

inline std::optional<double> timestamp(std::wstring_view value) {
    value = trim(value);
    value = value.substr(0, value.find_first_of(L" \t"));
    if (value.empty() || value.size() > 16) return {};
    unsigned count = 0, component = 0, digits = 0, fraction = 0, fractionBase = 1;
    double time = 0;
    bool decimal = false;
    for (const auto ch : value) {
        if (ch >= L'0' && ch <= L'9') {
            if (++digits > 5) return {};
            if (decimal) {
                fraction = fraction * 10 + static_cast<unsigned>(ch - L'0');
                fractionBase *= 10;
            } else component = component * 10 + static_cast<unsigned>(ch - L'0');
        } else if (ch == L':' && digits && !decimal && count < 2) {
            if (component >= 60 && count != 0) return {};
            time = time * 60 + component;
            component = digits = 0;
            ++count;
        } else if ((ch == L'.' || ch == L',') && digits && !decimal) {
            decimal = true;
            digits = 0;
        } else return {};
    }
    if (!digits || !count || component >= 60) return {};
    return time * 60 + component + static_cast<double>(fraction) / fractionBase;
}

inline std::vector<Cue> readFile(const std::filesystem::path& path) {
    auto extension = path.extension().wstring();
    std::ranges::transform(extension, extension.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    const bool ass = extension == L".ass" || extension == L".ssa";
    if (!ass && extension != L".srt" && extension != L".vtt") return {};
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    if (size <= 0 || static_cast<std::uint64_t>(size) > maxSubtitleBytes) return {};
    std::string bytes(static_cast<size_t>(size), '\0');
    file.seekg(0);
    if (!file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) return {};
    auto input = decode(bytes);
    std::wstring_view remaining(input);
    const auto nextLine = [&]() {
        const auto end = remaining.find(L'\n');
        const auto line = trim(remaining.substr(0, end));
        remaining.remove_prefix(end == remaining.npos ? remaining.size() : end + 1);
        return line;
    };
    std::vector<Cue> cues;
    while (!remaining.empty() && cues.size() < 50000) {
        auto line = nextLine();
        std::optional<double> begin, end;
        std::wstring text;
        if (ass && line.starts_with(L"Dialogue:")) {
            // Layer/Marked, Start, End, Style, Name, margins, effect, text.
            const auto timing = afterFields(line, 1, L',');
            const auto stop = afterFields(timing, 1, L',');
            begin = timestamp(timing.substr(0, timing.find(L',')));
            end = timestamp(stop.substr(0, stop.find(L',')));
            text = plain(afterFields(line, 9, L','), true);
        } else if (!ass) {
            const auto separator = line.find(L"-->");
            if (separator == line.npos) continue;
            begin = timestamp(line.substr(0, separator));
            end = timestamp(line.substr(separator + 3));
            while (!remaining.empty()) {
                line = nextLine();
                if (line.empty()) break;
                if (text.size() < 4096) {
                    if (!text.empty()) text += L'\n';
                    text += line;
                }
            }
            text = plain(text, false);
        }
        if (begin && end && *begin < *end && !text.empty())
            cues.push_back({*begin, *end, std::move(text)});
    }
    std::stable_sort(cues.begin(), cues.end(), [](const Cue& a, const Cue& b) { return a.begin < b.begin; });
    return cues;
}

class Timeline {
    mutable std::mutex mutex_;
    std::vector<Cue> streaming_;
    struct QueuedDisplay {
        double begin, end;
        std::shared_ptr<const bitmap_subtitles::IndexedPicture> picture;
    };
    std::deque<QueuedDisplay> bitmaps_;
    // Preserve the previous 48 MiB worth of BGRA pixels and 256 events,
    // including clears. Indexed storage needs 12 MiB for the same pixels,
    // plus at most 32 one-KiB palettes per picture.
    static constexpr std::size_t maxQueuedPixels = 12u * 1024u * 1024u;
    std::size_t bitmapPixels_{};
    bool retired_{};
    std::vector<Cue> external_;
    std::wstring externalLabel_;
    int selected_{-1};
    double segmentStart_{}, delay_{};
    // Zero denotes no visible text. A newly opened timeline never inherits an
    // earlier cue's identity, even when positions and track IDs are identical.
    inline static std::atomic<std::uint64_t> nextSerial_{1};

    void clearStreaming() {
        streaming_.clear();
        bitmaps_.clear();
        bitmapPixels_ = 0;
    }

  public:
    static constexpr int externalId = -2;

    // A graph teardown may block inside a filter. Release queued subtitle data
    // first, without invalidating pictures already borrowed by another reader.
    // Ignore any last delivery arriving while the graph drains.
    void retire() {
        std::lock_guard lock(mutex_);
        retired_ = true;
        selected_ = -1;
        clearStreaming();
        std::vector<Cue>().swap(streaming_);
        std::vector<Cue>().swap(external_);
        externalLabel_.clear();
    }
    void flush() {
        std::lock_guard lock(mutex_);
        clearStreaming();
    }
    void segment(double start) {
        std::lock_guard lock(mutex_);
        clearStreaming();
        segmentStart_ = start;
    }
    void receive(double begin, double end, std::wstring text) {
        std::lock_guard lock(mutex_);
        if (retired_) return;
        if (streaming_.size() >= 4096) streaming_.erase(streaming_.begin(), streaming_.begin() + 1024);
        streaming_.push_back({begin + segmentStart_, std::max(end, begin + 0.02) + segmentStart_,
                              std::move(text), nextSerial_.fetch_add(1, std::memory_order_relaxed)});
    }
    void receive(bitmap_subtitles::Display bitmap) {
        static std::atomic<std::uint64_t> nextSerial{1};
        std::lock_guard lock(mutex_);
        if (retired_) return;
        const auto incoming = bitmap.picture ? bitmap.picture->pixels() : 0;
        if (incoming > maxQueuedPixels) return;
        while (!bitmaps_.empty() &&
               (bitmaps_.size() >= 256 || bitmapPixels_ > maxQueuedPixels - incoming)) {
            if (const auto& picture = bitmaps_.front().picture) bitmapPixels_ -= picture->pixels();
            bitmaps_.pop_front();
        }
        if (bitmap.picture) bitmap.picture->header.serial = nextSerial.fetch_add(1, std::memory_order_relaxed);
        bitmap.begin += segmentStart_;
        bitmap.end += segmentStart_;
        bitmaps_.push_back({bitmap.begin, bitmap.end, std::move(bitmap.picture)});
        bitmapPixels_ += incoming;
    }

    std::shared_ptr<const bitmap_subtitles::Picture> bitmapAt(double position, std::uint64_t current = 0) const {
        std::shared_ptr<const bitmap_subtitles::IndexedPicture> visible;
        {
            std::lock_guard lock(mutex_);
            if (selected_ < 0) return {};
            position -= delay_;
            for (auto it = bitmaps_.rbegin(); it != bitmaps_.rend(); ++it) {
                if (it->begin > position) continue;
                if (position < it->end) visible = it->picture;
                break;
            }
        }
        if (!visible) return {};
        // The unchanged-serial bridge path only reads metadata. Alias the
        // retained header without allocating or copying any pixels.
        if (current == visible->header.serial)
            return {visible, &visible->header};
        return visible->expand();
    }
    bool external(const std::filesystem::path& path) {
        auto cues = readFile(path);
        if (cues.empty()) return false;
        auto first = nextSerial_.fetch_add(cues.size(), std::memory_order_relaxed);
        for (auto& cue : cues) cue.serial = first++;
        std::lock_guard lock(mutex_);
        if (retired_) return false;
        external_ = std::move(cues);
        externalLabel_ = path.filename().wstring();
        selected_ = externalId;
        return true;
    }
    std::pair<int, std::wstring> selection() const {
        std::lock_guard lock(mutex_);
        return {selected_, externalLabel_};
    }
    void select(int id) {
        std::lock_guard lock(mutex_);
        if (!retired_) selected_ = id;
    }
    void delay(double seconds) {
        std::lock_guard lock(mutex_);
        delay_ = seconds;
    }
  private:
    const Cue* visibleCue(double position) const {
        if (selected_ == -1) return nullptr;
        const auto& cues = selected_ == externalId ? external_ : streaming_;
        position -= delay_;
        const auto start = selected_ == externalId
            ? std::make_reverse_iterator(std::upper_bound(cues.begin(), cues.end(), position,
                  [](double time, const Cue& cue) { return time < cue.begin; }))
            : cues.rbegin();
        for (auto it = start; it != cues.rend(); ++it)
            if (it->begin <= position && position < it->end) return &*it;
        return nullptr;
    }
  public:
    std::wstring at(double position) const {
        std::lock_guard lock(mutex_);
        const auto cue = visibleCue(position);
        return cue ? cue->text : std::wstring{};
    }
    std::optional<std::wstring> update(double position, std::uint64_t& serial) const {
        std::lock_guard lock(mutex_);
        const auto cue = visibleCue(position);
        const auto revision = cue ? cue->serial : 0;
        if (serial == revision) return std::nullopt;
        auto text = cue ? cue->text : std::wstring{};
        serial = revision;
        return text;
    }
};

class OnePin final : public IEnumPins {
    std::atomic<ULONG> refs_{1};
    win32::ComPtr<IPin> pin_;
    bool consumed_;

  public:
    explicit OnePin(IPin* pin, bool consumed = false) : pin_(win32::ComPtr<IPin>::copyFrom(pin)), consumed_(consumed) {}
    ~OnePin() = default;
    STDMETHODIMP QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (id != IID_IUnknown && id != IID_IEnumPins) return E_NOINTERFACE;
        *out = this;
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    STDMETHODIMP_(ULONG) Release() override {
        const auto refs = --refs_;
        if (!refs) delete this;
        return refs;
    }
    STDMETHODIMP Next(ULONG count, IPin** out, ULONG* fetched) override {
        if (fetched) *fetched = 0;
        if (!out || (!fetched && count != 1)) return E_POINTER;
        if (!count) return S_OK;
        if (consumed_ || !pin_) return S_FALSE;
        *out = pin_.get();
        pin_->AddRef();
        consumed_ = true;
        if (fetched) *fetched = 1;
        return count == 1 ? S_OK : S_FALSE;
    }
    STDMETHODIMP Skip(ULONG count) override {
        if (!count) return S_OK;
        if (consumed_) return S_FALSE;
        consumed_ = true;
        return count == 1 ? S_OK : S_FALSE;
    }
    STDMETHODIMP Reset() override { consumed_ = false; return S_OK; }
    STDMETHODIMP Clone(IEnumPins** out) override {
        if (!out) return E_POINTER;
        *out = new (std::nothrow) OnePin(pin_.get(), consumed_);
        return *out ? S_OK : E_OUTOFMEMORY;
    }
};

class Sink final : public IBaseFilter, public IPin, public IMemInputPin {
    std::atomic<ULONG> refs_{1};
    std::atomic<FILTER_STATE> state_{State_Stopped};
    std::atomic<bool> flushing_{};
    std::shared_ptr<Timeline> timeline_;
    win32::ComPtr<IPin> upstream_;
    IFilterGraph* graph_{};
    win32::ComPtr<IReferenceClock> clock_;
    AM_MEDIA_TYPE type_{};
    GUID sampleType_{};
    std::mutex decoderMutex_;
    bitmap_subtitles::Decoder decoder_;

    static void releaseType(AM_MEDIA_TYPE& type) {
        CoTaskMemFree(type.pbFormat);
        if (type.pUnk) type.pUnk->Release();
        type = {};
    }
    static HRESULT copyType(AM_MEDIA_TYPE& target, const AM_MEDIA_TYPE& type) {
        target = type;
        target.pbFormat = nullptr;
        if (type.cbFormat) {
            if (!type.pbFormat) { target = {}; return E_INVALIDARG; }
            target.pbFormat = static_cast<BYTE*>(CoTaskMemAlloc(type.cbFormat));
            if (!target.pbFormat) { target = {}; return E_OUTOFMEMORY; }
            std::memcpy(target.pbFormat, type.pbFormat, type.cbFormat);
        }
        if (target.pUnk) target.pUnk->AddRef();
        return S_OK;
    }

  public:
    Sink(std::shared_ptr<Timeline> timeline, const std::filesystem::path& lavRuntime)
        : timeline_(std::move(timeline)), decoder_(lavRuntime) {}
    ~Sink() {
        releaseType(type_);
    }
    STDMETHODIMP QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (id == IID_IUnknown || id == IID_IBaseFilter || id == IID_IMediaFilter || id == IID_IPersist)
            *out = static_cast<IBaseFilter*>(this);
        else if (id == IID_IPin) *out = static_cast<IPin*>(this);
        else if (id == IID_IMemInputPin) *out = static_cast<IMemInputPin*>(this);
        if (!*out) return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    STDMETHODIMP_(ULONG) Release() override {
        const auto refs = --refs_;
        if (!refs) delete this;
        return refs;
    }
    STDMETHODIMP GetClassID(CLSID* id) override {
        if (!id) return E_POINTER;
        *id = GUID_NULL;
        return S_OK;
    }
    STDMETHODIMP Stop() override { state_ = State_Stopped; return S_OK; }
    STDMETHODIMP Pause() override { state_ = State_Paused; return S_OK; }
    STDMETHODIMP Run(REFERENCE_TIME) override { state_ = State_Running; return S_OK; }
    STDMETHODIMP GetState(DWORD, FILTER_STATE* state) override {
        if (!state) return E_POINTER;
        *state = state_;
        return S_OK;
    }
    STDMETHODIMP SetSyncSource(IReferenceClock* clock) override {
        clock_.copyAssign(clock);
        return S_OK;
    }
    STDMETHODIMP GetSyncSource(IReferenceClock** clock) override {
        if (!clock) return E_POINTER;
        *clock = clock_.get();
        if (*clock) (*clock)->AddRef();
        return S_OK;
    }
    STDMETHODIMP EnumPins(IEnumPins** out) override {
        if (!out) return E_POINTER;
        *out = new (std::nothrow) OnePin(this);
        return *out ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHODIMP FindPin(LPCWSTR name, IPin** out) override {
        if (!name || !out) return E_POINTER;
        *out = nullptr;
        if (std::wstring_view(name) != L"Input") return VFW_E_NOT_FOUND;
        *out = this;
        AddRef();
        return S_OK;
    }
    STDMETHODIMP QueryFilterInfo(FILTER_INFO* info) override {
        if (!info) return E_POINTER;
        wcscpy_s(info->achName, std::size(info->achName), L"Media Player text subtitles");
        info->pGraph = graph_;
        if (graph_) graph_->AddRef();
        return S_OK;
    }
    STDMETHODIMP JoinFilterGraph(IFilterGraph* graph, LPCWSTR) override { graph_ = graph; return S_OK; }
    STDMETHODIMP QueryVendorInfo(LPWSTR*) override { return E_NOTIMPL; }
    STDMETHODIMP Connect(IPin*, const AM_MEDIA_TYPE*) override { return VFW_E_INVALID_DIRECTION; }
    STDMETHODIMP ReceiveConnection(IPin* upstream, const AM_MEDIA_TYPE* type) override {
        if (!upstream || !type) return E_POINTER;
        if (upstream_) return VFW_E_ALREADY_CONNECTED;
        if (!accepts(*type)) return VFW_E_TYPE_NOT_ACCEPTED;
        std::lock_guard lock(decoderMutex_);
        const HRESULT connectHr = ffi::guardHResult("text_subtitles::Sink::ReceiveConnection", [&]() -> HRESULT {
            return decoder_.connect(*type) ? S_OK : VFW_E_TYPE_NOT_ACCEPTED;
        });
        if (FAILED(connectHr)) return connectHr;
        const auto result = copyType(type_, *type);
        if (FAILED(result)) {
            decoder_.reset();
            return result;
        }
        upstream_.copyAssign(upstream);
        sampleType_ = type->subtype;
        return S_OK;
    }
    STDMETHODIMP Disconnect() override {
        if (!upstream_) return S_FALSE;
        std::lock_guard lock(decoderMutex_);
        upstream_.reset();
        releaseType(type_);
        decoder_.reset();
        timeline_->flush();
        return S_OK;
    }
    STDMETHODIMP ConnectedTo(IPin** out) override {
        if (!out) return E_POINTER;
        *out = upstream_.get();
        if (!upstream_) return VFW_E_NOT_CONNECTED;
        upstream_->AddRef();
        return S_OK;
    }
    STDMETHODIMP ConnectionMediaType(AM_MEDIA_TYPE* out) override {
        if (!out) return E_POINTER;
        *out = {};
        return upstream_ ? copyType(*out, type_) : VFW_E_NOT_CONNECTED;
    }
    STDMETHODIMP QueryPinInfo(PIN_INFO* out) override {
        if (!out) return E_POINTER;
        out->pFilter = this;
        AddRef();
        out->dir = PINDIR_INPUT;
        wcscpy_s(out->achName, std::size(out->achName), L"Input");
        return S_OK;
    }
    STDMETHODIMP QueryDirection(PIN_DIRECTION* direction) override {
        if (!direction) return E_POINTER;
        *direction = PINDIR_INPUT;
        return S_OK;
    }
    STDMETHODIMP QueryId(LPWSTR* out) override {
        if (!out) return E_POINTER;
        constexpr wchar_t name[] = L"Input";
        *out = static_cast<wchar_t*>(CoTaskMemAlloc(sizeof(name)));
        if (!*out) return E_OUTOFMEMORY;
        std::memcpy(*out, name, sizeof(name));
        return S_OK;
    }
    STDMETHODIMP QueryAccept(const AM_MEDIA_TYPE* type) override { return type && accepts(*type) ? S_OK : S_FALSE; }
    STDMETHODIMP EnumMediaTypes(IEnumMediaTypes**) override { return E_NOTIMPL; }
    STDMETHODIMP QueryInternalConnections(IPin**, ULONG*) override { return E_NOTIMPL; }
    STDMETHODIMP EndOfStream() override { return S_OK; }
    STDMETHODIMP BeginFlush() override {
        flushing_ = true;
        std::lock_guard lock(decoderMutex_);
        decoder_.flush();
        timeline_->flush();
        return S_OK;
    }
    STDMETHODIMP EndFlush() override { flushing_ = false; return S_OK; }
    STDMETHODIMP NewSegment(REFERENCE_TIME start, REFERENCE_TIME, double) override {
        std::lock_guard lock(decoderMutex_);
        timeline_->segment(start / 1e7);
        return S_OK;
    }
    STDMETHODIMP GetAllocator(IMemAllocator** allocator) override {
        if (!allocator) return E_POINTER;
        return CoCreateInstance(CLSID_MemoryAllocator, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IMemAllocator, reinterpret_cast<void**>(allocator));
    }
    STDMETHODIMP NotifyAllocator(IMemAllocator*, BOOL) override { return S_OK; }
    STDMETHODIMP GetAllocatorRequirements(ALLOCATOR_PROPERTIES*) override { return E_NOTIMPL; }
    STDMETHODIMP Receive(IMediaSample* sample) override {
        if (!sample) return E_POINTER;
        return ffi::guardHResult("text_subtitles::Sink::Receive", [&]() -> HRESULT {
            std::lock_guard lock(decoderMutex_);
            if (flushing_ || state_ == State_Stopped) return S_FALSE;
            AM_MEDIA_TYPE* changed = nullptr;
            if (sample->GetMediaType(&changed) == S_OK && changed) {
                std::unique_ptr<AM_MEDIA_TYPE, void(*)(AM_MEDIA_TYPE*)> owned(changed, [](AM_MEDIA_TYPE* type) {
                    releaseType(*type);
                    CoTaskMemFree(type);
                });
                if (!accepts(*changed)) return VFW_E_TYPE_NOT_ACCEPTED;
                const bool formatChanged = sampleType_ != changed->subtype;
                const bool reconnect = formatChanged || bitmap_subtitles::supports(changed->subtype);
                if (reconnect && !decoder_.connect(*changed)) return VFW_E_TYPE_NOT_ACCEPTED;
                sampleType_ = changed->subtype;
                if (reconnect) timeline_->flush();
            }
            REFERENCE_TIME begin{}, end{};
            BYTE* data = nullptr;
            const auto length = sample->GetActualDataLength();
            if (length <= 0 || length > sample->GetSize() || FAILED(sample->GetTime(&begin, &end)) ||
                FAILED(sample->GetPointer(&data)) || !data) return S_OK;
            if (bitmap_subtitles::supports(sampleType_)) {
                if (auto bitmap = decoder_.receive(data, length, begin, end); bitmap && !flushing_)
                    timeline_->receive(std::move(*bitmap));
                return S_OK;
            }
            if (length > 65536) return S_OK;
            auto decoded = decode(std::string_view(reinterpret_cast<const char*>(data), static_cast<size_t>(length)));
            const bool ass = sampleType_ == assType || sampleType_ == ssaType;
            std::wstring_view payload(decoded);
            if (ass) payload = afterFields(payload, 8, L',');
            else if (sampleType_ == webVttType) payload = afterFields(payload, 2, L'\n');
            auto text = plain(payload, ass);
            if (!text.empty() && !flushing_) timeline_->receive(begin / 1e7, end / 1e7, std::move(text));
            return S_OK;
        });
    }
    STDMETHODIMP ReceiveMultiple(IMediaSample** samples, LONG count, LONG* received) override {
        if (!samples || !received) return E_POINTER;
        for (*received = 0; *received < count; ++*received) {
            const auto result = Receive(samples[*received]);
            if (result != S_OK) return result;
        }
        return S_OK;
    }
    STDMETHODIMP ReceiveCanBlock() override { return S_FALSE; }
};
}
