#include "recovery.h"

#include <shellapi.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cwchar>
#include <memory>

namespace {
constexpr auto workerOption = L"--display-recovery";
constexpr DWORD packetVersion = 1;
constexpr size_t maxDisplays = 32;
constexpr size_t deviceChars = 32;
constexpr size_t identityChars = 4096;
constexpr DWORD started = 5000;

struct Record {
    wchar_t device[deviceChars];
    wchar_t identity[identityChars];
    unsigned fields;
    Mode mode;
    int scale;
    Placement placement;
};

struct Packet {
    DWORD version;
    size_t count;
    Record displays[maxDisplays];
};

enum Field : unsigned { HasMode = 1, HasScale = 2, HasPlacement = 4 };

struct CloseHandleOnExit {
    void operator()(HANDLE handle) const { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleOnExit>;

struct Unmap {
    void operator()(const Packet* packet) const { UnmapViewOfFile(packet); }
};

Handle inheritable(HANDLE handle, DWORD access, DWORD flags = 0)
{
    HANDLE duplicate{};
    const auto self = GetCurrentProcess();
    if (!DuplicateHandle(self, handle, self, &duplicate, access, TRUE, flags)) return {};
    return Handle(duplicate);
}

template <size_t Capacity>
bool copyField(const std::wstring& value, wchar_t (&output)[Capacity])
{
    if (value.empty() || value.size() >= Capacity) return false;
    std::ranges::copy(value, output);
    output[value.size()] = L'\0';
    return true;
}

template <size_t Capacity>
std::optional<std::wstring> readField(const wchar_t (&field)[Capacity])
{
    const auto end = std::find(std::begin(field), std::end(field), L'\0');
    if (end == std::end(field) || end == std::begin(field)) return std::nullopt;
    return std::wstring(field, end);
}

bool encode(Packet& packet, const std::vector<DisplayChange>& snapshot)
{
    if (snapshot.empty() || snapshot.size() > maxDisplays) return false;
    packet.version = packetVersion;
    packet.count = snapshot.size();
    for (size_t i = 0; i < snapshot.size(); ++i) {
        const auto& display = snapshot[i];
        auto& record = packet.displays[i];
        if (!copyField(display.target.device, record.device) || !copyField(display.target.identity, record.identity))
            return false;
        record.fields = 0;
        if (display.mode) {
            record.fields |= HasMode;
            record.mode = *display.mode;
        }
        if (display.scale) {
            record.fields |= HasScale;
            record.scale = *display.scale;
        }
        if (display.placement) {
            record.fields |= HasPlacement;
            record.placement = *display.placement;
        }
    }
    return true;
}

std::vector<DisplayChange> decode(const Packet& packet)
{
    if (packet.version != packetVersion || packet.count == 0 || packet.count > maxDisplays) return {};
    std::vector<DisplayChange> snapshot;
    snapshot.reserve(packet.count);
    for (size_t i = 0; i < packet.count; ++i) {
        const auto& record = packet.displays[i];
        const auto device = readField(record.device);
        const auto identity = readField(record.identity);
        if (!device || !identity || !record.fields || (record.fields & ~(HasMode | HasScale | HasPlacement))) return {};
        snapshot.push_back({{*device, *identity},
            (record.fields & HasMode) ? std::optional{record.mode} : std::nullopt,
            (record.fields & HasScale) ? std::optional{record.scale} : std::nullopt,
            (record.fields & HasPlacement) ? std::optional{record.placement} : std::nullopt});
    }
    return snapshot;
}

struct Attributes {
    std::vector<std::byte> storage;
    LPPROC_THREAD_ATTRIBUTE_LIST list{};
    ~Attributes() { if (list) DeleteProcThreadAttributeList(list); }

    bool setHandles(std::array<HANDLE, 5>& handles)
    {
        SIZE_T bytes{};
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        if (!bytes) return false;
        storage.resize(bytes);
        auto* buffer = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(buffer, 1, 0, &bytes)) return false;
        list = buffer;
        return UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            handles.data(), sizeof(handles), nullptr, nullptr) != FALSE;
    }
};

Handle launch(std::array<HANDLE, 5>& handles)
{
    Attributes attributes;
    if (!attributes.setHandles(handles)) return {};
    std::wstring module(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    if (!length || length >= module.size()) return {};
    module.resize(length);
    auto command = L"\"" + module + L"\" " + workerOption;
    for (const auto handle : handles) command += L" " + std::to_wstring(reinterpret_cast<ULONG_PTR>(handle));

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = attributes.list;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(module.c_str(), command.data(), nullptr, nullptr, TRUE,
            EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, nullptr, &startup.StartupInfo, &process))
        return {};
    CloseHandle(process.hThread);
    return Handle(process.hProcess);
}

HANDLE parseHandle(const wchar_t* argument)
{
    // Windows handle values are encoded as unsigned decimal tokens.
    ULONG_PTR value{};
    for (const wchar_t* next = argument; *next; ++next) {
        if (*next < L'0' || *next > L'9') return nullptr;
        const auto digit = static_cast<ULONG_PTR>(*next - L'0');
        if (value > (MAXULONG_PTR - digit) / 10) return nullptr;
        value = value * 10 + digit;
    }
    DWORD flags{};
    const auto handle = reinterpret_cast<HANDLE>(value);
    return value && GetHandleInformation(handle, &flags) ? handle : nullptr;
}
}

RecoveryProcess::~RecoveryProcess()
{
    disarm();
}

bool RecoveryProcess::arm(const std::vector<DisplayChange>& snapshot)
{
    if (stop_ || !session_) return false;
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    const Handle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, &inherit, PAGE_READWRITE,
        0, static_cast<DWORD>(sizeof(Packet)), nullptr));
    if (!mapping) return false;
    {
        auto* data = static_cast<Packet*>(MapViewOfFile(mapping.get(), FILE_MAP_WRITE, 0, 0, sizeof(Packet)));
        if (!data) return false;
        const std::unique_ptr<Packet, Unmap> view(data);
        if (!encode(*data, snapshot)) return false;
    }

    Handle stop(CreateEventW(&inherit, TRUE, FALSE, nullptr));
    Handle ready(CreateEventW(&inherit, TRUE, FALSE, nullptr));
    const auto parent = inheritable(GetCurrentProcess(), SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION);
    const auto session = inheritable(session_, 0, DUPLICATE_SAME_ACCESS);
    if (!stop || !ready || !parent || !session) return false;
    std::array handles{mapping.get(), stop.get(), ready.get(), parent.get(), session.get()};
    const auto worker = launch(handles);
    if (!worker) return false;
    const HANDLE wait[]{ready.get(), worker.get()};
    if (WaitForMultipleObjects(2, wait, FALSE, started) != WAIT_OBJECT_0) {
        // No display writes have started. Make a slow worker exit before any attempted recovery.
        SetEvent(stop.get());
        return false;
    }
    stop_ = stop.release();
    return true;
}

void RecoveryProcess::disarm()
{
    if (!stop_) return;
    SetEvent(stop_);
    CloseHandle(stop_);
    stop_ = nullptr;
}

std::optional<int> runRecoveryWorker(DisplayBackend& backend)
{
    int count{};
    const std::unique_ptr<LPWSTR, decltype(&LocalFree)> arguments(CommandLineToArgvW(GetCommandLineW(), &count), &LocalFree);
    if (!arguments || count < 2 || std::wcscmp(arguments.get()[1], workerOption) != 0) return std::nullopt;
    if (count != 7) return 2;
    auto* args = arguments.get();
    const auto mapping = parseHandle(args[2]);
    const auto stop = parseHandle(args[3]);
    const auto ready = parseHandle(args[4]);
    const auto parent = parseHandle(args[5]);
    const auto session = parseHandle(args[6]);
    if (!mapping || !stop || !ready || !parent || !session || !GetProcessId(parent)) return 2;

    const auto* data = static_cast<const Packet*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, sizeof(Packet)));
    if (!data) return 2;
    const std::unique_ptr<const Packet, Unmap> view(data);
    const auto snapshot = decode(*data);
    if (snapshot.empty() || !SetEvent(ready)) return 2;

    // If both are signalled, a completed confirmation or rollback takes precedence.
    // The inherited session handle also blocks a new writer while we restore.
    const HANDLE wait[]{stop, parent};
    switch (WaitForMultipleObjects(2, wait, FALSE, INFINITE)) {
    case WAIT_OBJECT_0: return 0;
    case WAIT_OBJECT_0 + 1: return restoreDisplays(backend, snapshot).empty() ? 0 : 1;
    default: return 2;
    }
}
