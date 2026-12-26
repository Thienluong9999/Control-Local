#include "daemon/fps_etw.hpp"
#include "daemon/fps_metrics.hpp"
#include "common/win_utils.hpp"

#include <cstddef>
#include <cstring>
#include <cwchar>
#include <vector>

namespace cl {

namespace {

constexpr GUID kDxgiProviderGuid = {
    0xCA11C036, 0x0102, 0x4A2D, {0xA6, 0xAD, 0xF0, 0x3C, 0xFE, 0xD5, 0xD3, 0xC9}
};
constexpr GUID kD3D9ProviderGuid = {
    0x783ACA0A, 0x790E, 0x4D7F, {0x84, 0x51, 0xAA, 0x85, 0x05, 0x11, 0xC6, 0xB9}
};
constexpr GUID kDxgKrnlProviderGuid = {
    0x802EC45A, 0x1E99, 0x4B83, {0x99, 0x20, 0x87, 0xC9, 0x82, 0x77, 0xBA, 0x9D}
};

constexpr ULONGLONG kDxgiKeyword = 0x2;
constexpr ULONGLONG kD3D9Keyword = 0x2;
constexpr ULONGLONG kDxgKrnlKeyword = 0x1;
constexpr ULONGLONG kDxgKrnlPresentAllKeyword = 0x08000001ULL;

constexpr USHORT kDxgiPresentStartId = 42;
constexpr USHORT kDxgiFlipPresentId = 55;
constexpr USHORT kD3D9PresentStartId = 1;
constexpr USHORT kDxgKrnlPresentId = 184;
constexpr ULONG kDxgiPresentTestFlag = 0x1u;

struct SessionPropertiesBuffer {
    EVENT_TRACE_PROPERTIES props;
    wchar_t session_name[64];
};

void init_session_properties(SessionPropertiesBuffer& buf) {
    std::memset(&buf, 0, sizeof(buf));
    buf.props.Wnode.BufferSize = sizeof(buf);
    buf.props.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    buf.props.Wnode.ClientContext = 1; // QPC clock resolution
    buf.props.Wnode.Guid = kFpsEtwSessionGuid;
    buf.props.LogFileMode = EVENT_TRACE_REAL_TIME_MODE;
    buf.props.BufferSize = 64;
    buf.props.MinimumBuffers = 4;
    buf.props.MaximumBuffers = 16;
    buf.props.FlushTimer = 1;
    buf.props.LoggerNameOffset = static_cast<ULONG>(offsetof(SessionPropertiesBuffer, session_name));
    std::wcscpy(buf.session_name, kFpsEtwSessionName);
}

bool grant_current_user_etw_realtime_acl() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;

    DWORD len = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &len);
    if (len == 0) {
        CloseHandle(token);
        return false;
    }

    std::vector<BYTE> user_buf(len);
    bool ok = false;
    if (GetTokenInformation(token, TokenUser, user_buf.data(), len, &len)) {
        auto* tu = reinterpret_cast<TOKEN_USER*>(user_buf.data());
        constexpr ULONG kRights = WMIGUID_QUERY | TRACELOG_ACCESS_REALTIME | TRACELOG_REGISTER_GUIDS;
        ULONG status = EventAccessControl(
            const_cast<LPGUID>(&kFpsEtwSessionGuid),
            EventSecurityAddDACL,
            tu->User.Sid,
            kRights,
            TRUE);
        ok = (status == ERROR_SUCCESS);
    }
    CloseHandle(token);
    return ok;
}

template <size_t N>
ULONG enable_provider_filtered(TRACEHANDLE session_handle,
                               const GUID& provider_guid,
                               ULONGLONG keyword_any,
                               ULONGLONG keyword_all,
                               const USHORT (&event_ids)[N]) {
    constexpr size_t kFilterSize = FIELD_OFFSET(EVENT_FILTER_EVENT_ID, Events) + N * sizeof(USHORT);
    alignas(EVENT_FILTER_EVENT_ID) unsigned char filter_buf[kFilterSize]{};
    auto* filter = reinterpret_cast<EVENT_FILTER_EVENT_ID*>(filter_buf);
    filter->FilterIn = TRUE;
    filter->Reserved = 0;
    filter->Count = static_cast<USHORT>(N);
    for (size_t i = 0; i < N; ++i) {
        filter->Events[i] = event_ids[i];
    }

    EVENT_FILTER_DESCRIPTOR desc{};
    desc.Ptr = reinterpret_cast<ULONGLONG>(filter);
    desc.Size = static_cast<ULONG>(kFilterSize);
    desc.Type = EVENT_FILTER_TYPE_EVENT_ID;

    ENABLE_TRACE_PARAMETERS params{};
    params.Version = ENABLE_TRACE_PARAMETERS_VERSION_2;
    params.EnableFilterDesc = &desc;
    params.FilterDescCount = 1;

    ULONG st = EnableTraceEx2(
        session_handle,
        &provider_guid,
        EVENT_CONTROL_CODE_ENABLE_PROVIDER,
        TRACE_LEVEL_INFORMATION,
        keyword_any,
        keyword_all,
        0,
        &params);
    if (st != ERROR_SUCCESS) {
        // Fallback to keyword-only filter if a Windows build rejects Event ID filters on a kernel provider.
        st = EnableTraceEx2(
            session_handle,
            &provider_guid,
            EVENT_CONTROL_CODE_ENABLE_PROVIDER,
            TRACE_LEVEL_INFORMATION,
            keyword_any,
            keyword_all,
            0,
            nullptr);
    }
    return st;
}

} // namespace

bool stop_fps_etw_session_if_running() {
    SessionPropertiesBuffer buf{};
    init_session_properties(buf);
    ULONG err = ControlTraceW(0, kFpsEtwSessionName, &buf.props, EVENT_TRACE_CONTROL_STOP);
    return err == ERROR_SUCCESS || err == ERROR_WMI_INSTANCE_NOT_FOUND;
}

bool start_fps_etw_session_kernel(bool grant_user_realtime_acl, unsigned long* out_err) {
    if (out_err) *out_err = ERROR_SUCCESS;
    stop_fps_etw_session_if_running();

    if (grant_user_realtime_acl) {
        grant_current_user_etw_realtime_acl();
    }

    SessionPropertiesBuffer buf{};
    init_session_properties(buf);
    TRACEHANDLE session_handle = 0;
    ULONG err = StartTraceW(&session_handle, kFpsEtwSessionName, &buf.props);
    if (err != ERROR_SUCCESS) {
        if (out_err) *out_err = err;
        return false;
    }

    constexpr USHORT kDxgiIds[] = {kDxgiPresentStartId, kDxgiFlipPresentId};
    constexpr USHORT kD3D9Ids[] = {kD3D9PresentStartId};
    constexpr USHORT kDxgKrnlIds[] = {kDxgKrnlPresentId};

    ULONG err_dxgi = enable_provider_filtered(session_handle, kDxgiProviderGuid, kDxgiKeyword, 0, kDxgiIds);
    ULONG err_d3d9 = enable_provider_filtered(session_handle, kD3D9ProviderGuid, kD3D9Keyword, 0, kD3D9Ids);
    ULONG err_dxgk = enable_provider_filtered(session_handle, kDxgKrnlProviderGuid,
                                              kDxgKrnlPresentAllKeyword, kDxgKrnlPresentAllKeyword, kDxgKrnlIds);

    if (err_dxgi != ERROR_SUCCESS && err_d3d9 != ERROR_SUCCESS && err_dxgk != ERROR_SUCCESS) {
        ControlTraceW(session_handle, kFpsEtwSessionName, &buf.props, EVENT_TRACE_CONTROL_STOP);
        if (out_err) *out_err = err_dxgi;
        return false;
    }
    return true;
}

FpsEtwMonitor::FpsEtwMonitor(FpsMetricsEngine* engine) : engine_(engine) {
    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    qpc_freq_ = freq.QuadPart;
}

FpsEtwMonitor::~FpsEtwMonitor() {
    stop();
}

void WINAPI FpsEtwMonitor::event_record_callback(PEVENT_RECORD record) {
    if (!record || !record->UserContext) return;
    static_cast<FpsEtwMonitor*>(record->UserContext)->handle_record(record);
}

void FpsEtwMonitor::handle_record(PEVENT_RECORD record) {
    if (!engine_ || qpc_freq_ <= 0) return;
    const GUID& provider = record->EventHeader.ProviderId;
    const USHORT event_id = record->EventHeader.EventDescriptor.Id;
    FpsSourceKind source{};

    if (IsEqualGUID(provider, kDxgiProviderGuid)) {
        if (event_id == kDxgiPresentStartId) {
            // Skip DXGI_PRESENT_TEST probes; SwapChain pointer is 4B for 32-bit WoW64 games, 8B for 64-bit.
            const size_t ptr_size = (record->EventHeader.Flags & EVENT_HEADER_FLAG_32_BIT_HEADER) ? 4u : 8u;
            if (record->UserData && record->UserDataLength >= ptr_size + sizeof(uint32_t)) {
                uint32_t flags = 0;
                std::memcpy(&flags, static_cast<const uint8_t*>(record->UserData) + ptr_size, sizeof(flags));
                if ((flags & kDxgiPresentTestFlag) != 0) return;
            }
            source = FpsSourceKind::Dxgi;
        } else if (event_id == kDxgiFlipPresentId) {
            source = FpsSourceKind::Dxgi;
        } else {
            return;
        }
    } else if (IsEqualGUID(provider, kD3D9ProviderGuid)) {
        if (event_id != kD3D9PresentStartId) return;
        source = FpsSourceKind::D3D9;
    } else if (IsEqualGUID(provider, kDxgKrnlProviderGuid)) {
        if (event_id != kDxgKrnlPresentId) return;
        source = FpsSourceKind::DxgKrnl;
    } else {
        return;
    }

    int64_t qpc_ticks = record->EventHeader.TimeStamp.QuadPart;
    engine_->on_present(record->EventHeader.ProcessId, source, qpc_ticks, qpc_freq_, win::now_epoch_ms());
}

bool FpsEtwMonitor::start(ElevatedStartFn elev_start, ElevatedStopFn elev_stop) {
    std::lock_guard<std::mutex> lk(lifecycle_mtx_);
    if (running_.load()) return true;
    needs_permission_.store(false);

    unsigned long err = ERROR_SUCCESS;
    bool ok = start_fps_etw_session_kernel(false, &err);
    bool used_elev = false;

    if (!ok && err == ERROR_ACCESS_DENIED && elev_start) {
        if (elev_start()) {
            ok = true;
            used_elev = true;
        }
    }

    if (!ok) {
        if (err == ERROR_ACCESS_DENIED) needs_permission_.store(true);
        return false;
    }

    EVENT_TRACE_LOGFILEW logfile{};
    logfile.LoggerName = const_cast<LPWSTR>(kFpsEtwSessionName);
    logfile.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
    logfile.EventRecordCallback = &FpsEtwMonitor::event_record_callback;
    logfile.Context = this;

    TRACEHANDLE handle = OpenTraceW(&logfile);
    if (handle == INVALID_PROCESSTRACE_HANDLE) {
        DWORD open_err = GetLastError();
        if (open_err == ERROR_ACCESS_DENIED) needs_permission_.store(true);
        if (!stop_fps_etw_session_if_running() && used_elev && elev_stop) {
            elev_stop();
        }
        return false;
    }

    trace_handle_ = handle;
    elev_stop_ = std::move(elev_stop);
    used_elevated_ = used_elev;
    running_.store(true);

    worker_ = std::thread([this, handle]() {
        TRACEHANDLE h = handle;
        ProcessTrace(&h, 1, nullptr, nullptr);
        running_.store(false);
    });
    return true;
}

void FpsEtwMonitor::stop() {
    TRACEHANDLE handle = INVALID_PROCESSTRACE_HANDLE;
    std::thread worker;
    ElevatedStopFn elev_stop;
    bool used_elev = false;

    {
        std::lock_guard<std::mutex> lk(lifecycle_mtx_);
        handle = trace_handle_;
        trace_handle_ = INVALID_PROCESSTRACE_HANDLE;
        worker = std::move(worker_);
        elev_stop = std::move(elev_stop_);
        used_elev = used_elevated_;
        used_elevated_ = false;
    }

    if (handle != INVALID_PROCESSTRACE_HANDLE) {
        CloseTrace(handle);
    }
    if (worker.joinable()) {
        worker.join();
    }
    running_.store(false);

    if (handle != INVALID_PROCESSTRACE_HANDLE || used_elev) {
        if (!stop_fps_etw_session_if_running() && used_elev && elev_stop) {
            elev_stop();
        }
    }
}

bool FpsEtwMonitor::is_running() const {
    return running_.load();
}

bool FpsEtwMonitor::needs_permission() const {
    return needs_permission_.load();
}

} // namespace cl
