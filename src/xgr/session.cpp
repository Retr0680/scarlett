#include "scarlett/xgr/session.hpp"
#include <cstring>
#include <cstdio>

namespace scarlett::xgr {

static std::atomic<uint64_t> g_NextSessionId{0x10000001ABC00001ULL};

HRESULT __stdcall HLE_XGameSessionCreate(
    const char* templateName,
    const char* sessionName,
    XboxGameSessionHandle* session) noexcept {
    
    if (!session || !templateName || !sessionName) return E_INVALIDARG;

    auto* obj = new XboxGameSessionObject();
    std::strncpy(obj->session_template_name, templateName, 63);
    std::strncpy(obj->session_name, sessionName, 63);
    obj->session_id = g_NextSessionId.fetch_add(1, std::memory_order_relaxed);

    *session = obj;

    std::fprintf(stdout, "[XGAMESESSION] Created Game Session '%s' with Template '%s' (ID: 0x%llX)\n",
                 sessionName, templateName, static_cast<unsigned long long>(obj->session_id));
    
    return S_OK;
}

void __stdcall HLE_XGameSessionCloseHandle(XboxGameSessionHandle session) noexcept {
    if (!session) return;
    if (session->ref_count.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        delete session;
    }
}

HRESULT __stdcall HLE_XGameSessionGetId(XboxGameSessionHandle session, uint64_t* sessionId) noexcept {
    if (!session || !sessionId) return E_INVALIDARG;
    *sessionId = session->session_id;
    return S_OK;
}

}