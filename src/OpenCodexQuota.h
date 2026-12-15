#pragma once
#include "Quota.h"
#include "CliProxy.h"
#include <winternl.h>
#include <in6addr.h>
#include <ip2string.h>
#include <fstream>
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "ntdll.lib")

namespace ocx {

struct AccountQuota {
    std::wstring id;
    std::wstring label;
    std::wstring plan;
    Quota quota;
    bool secondaryIsMonthly = false;
    bool hasCredential = true;
    bool needsReauth = false;
};

struct PollResult {
    QueryState state = QueryState::Error;
    std::wstring message;
    std::vector<AccountQuota> accounts;
};

struct ParsedUrl {
    bool secure = false;
    std::wstring host;
    INTERNET_PORT port = 0;
    std::wstring basePath;
};

inline std::optional<ParsedUrl> ParseBaseUrl(const std::wstring& url) {
    for (wchar_t c : url) {
        if (c <= L' ' || (c >= 0x7f && c <= 0x9f)) return {};
    }
    if (url.find_first_of(L"?#\\") != url.npos) return {};
    std::wstring_view rest(url);
    ParsedUrl parsed;
    if (agy::EqualProxyName(rest.substr(0, 8), L"https://")) {
        parsed.secure = true;
        parsed.port = INTERNET_DEFAULT_HTTPS_PORT;
        rest.remove_prefix(8);
    } else if (agy::EqualProxyName(rest.substr(0, 7), L"http://")) {
        parsed.port = INTERNET_DEFAULT_HTTP_PORT;
        rest.remove_prefix(7);
    } else return {};

    const auto slash = rest.find(L'/');
    auto authority = rest.substr(0, slash);
    if (authority.empty() || authority.find(L'@') != authority.npos) return {};
    if (slash != rest.npos) {
        parsed.basePath = rest.substr(slash);
        parsed.basePath.erase(parsed.basePath.find_last_not_of(L'/') + 1);
    }

    size_t hostLength;
    if (authority.front() == L'[') {
        IN6_ADDR address{};
        const wchar_t* end = nullptr;
        if (RtlIpv6StringToAddressW(authority.data() + 1, &end, &address) != 0 || *end != L']') return {};
        hostLength = static_cast<size_t>(end - authority.data()) + 1;
    } else {
        hostLength = authority.substr(0, authority.find(L':')).size();
        if (!hostLength || authority.substr(0, hostLength).find_first_of(L"[]%") != authority.npos) return {};
    }
    parsed.host = authority.substr(0, hostLength);
    authority.remove_prefix(hostLength);
    if (!authority.empty()) {
        if (authority.front() != L':' || authority.size() == 1) return {};
        unsigned port = 0;
        for (wchar_t digit : authority.substr(1)) {
            if (digit < L'0' || digit > L'9') return {};
            port = port * 10 + digit - L'0';
            if (port > 65535) return {};
        }
        if (!port) return {};
        parsed.port = static_cast<INTERNET_PORT>(port);
    }
    return parsed;
}

namespace detail {

inline std::wstring ReadSetting(const std::filesystem::path& configPath, const wchar_t* key) {
    std::error_code ec;
    auto path = std::filesystem::absolute(configPath, ec);
    if (ec) return {};
    wchar_t value[32768];
    const auto count = GetPrivateProfileStringW(L"CodexQuota", key, L"", value,
        static_cast<DWORD>(std::size(value)), path.c_str());
    return std::wstring(value, count);
}

inline bool WriteSetting(const std::filesystem::path& configPath, const wchar_t* key, const std::wstring& value) {
    std::error_code ec;
    auto path = std::filesystem::absolute(configPath, ec);
    return !ec && WritePrivateProfileStringW(L"CodexQuota", key, value.c_str(), path.c_str());
}

inline std::filesystem::path EnvPath(const wchar_t* key) {
    wchar_t value[32768];
    const auto count = GetEnvironmentVariableW(key, value, static_cast<DWORD>(std::size(value)));
    return count && count < std::size(value) ? value : L"";
}

inline std::wstring StringField(const Json& entry, const char* key) {
    auto item = entry.find(key);
    if (item == entry.end() || !item->is_string()) return {};
    const auto& bytes = item->get_ref<const std::string&>();
    if (bytes.empty() || bytes.size() > INT_MAX) return {};
    const int length = static_cast<int>(bytes.size());
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), length, nullptr, 0);
    std::wstring result(count, L'\0');
    if (count) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), length, result.data(), count);
    return result;
}

inline std::wstring Trim(const std::wstring& value) {
    auto whitespace = [](wchar_t c) {
        WORD type = 0;
        return GetStringTypeW(CT_CTYPE1, &c, 1, &type) && (type & C1_SPACE);
    };
    auto first = std::find_if_not(value.begin(), value.end(), whitespace);
    auto last = std::find_if_not(value.rbegin(), value.rend(), whitespace).base();
    return first < last ? std::wstring(first, last) : std::wstring{};
}

inline Window ParseWindow(const Json& quota, const char* percentKey, const char* resetKey) {
    auto percent = quota.find(percentKey);
    if (percent == quota.end() || !percent->is_number()) return {};
    Window window{true, std::clamp(100.0 - percent->get<double>(), 0.0, 100.0), 0};
    auto reset = quota.find(resetKey);
    if (reset != quota.end() && reset->is_number()) {
        auto timestamp = reset->get<double>();
        if (timestamp > 100000000000LL) timestamp /= 1000;
        if (timestamp > 0 && timestamp < 0x1p63) window.reset = static_cast<long long>(timestamp);
    }
    return window;
}

// WinHTTP reports the byte count for asynchronous reads through the callback.
struct Completion : agy::HttpCompletion {
    std::atomic<DWORD> bytes{0};
    static void CALLBACK OnStatus(HINTERNET handle, DWORD_PTR context, DWORD status, void* info, DWORD length) {
        if (!context) return;
        auto& self = *reinterpret_cast<Completion*>(context);
        if (status == WINHTTP_CALLBACK_STATUS_READ_COMPLETE) self.bytes.store(length);
        agy::HttpCallback(handle, reinterpret_cast<DWORD_PTR>(static_cast<agy::HttpCompletion*>(&self)),
            status, info, length);
    }
};

inline PollResult Error(const wchar_t* message) { return {QueryState::Error, message, {}}; }
inline PollResult HttpError(DWORD error) {
    return Error(error == ERROR_WINHTTP_TIMEOUT ? L"TIME" : L"OCX");
}
} // namespace detail

inline bool UseOpenCodex(const std::filesystem::path& configPath) {
    return detail::ReadSetting(configPath, L"CodexSource") == L"1";
}
inline bool SaveUseOpenCodex(const std::filesystem::path& configPath, bool enabled) {
    return detail::WriteSetting(configPath, L"CodexSource", enabled ? L"1" : L"0");
}
inline std::wstring LoadOpenCodexUrl(const std::filesystem::path& configPath) {
    auto url = detail::ReadSetting(configPath, L"OpenCodexUrl");
    return url.empty() ? L"http://127.0.0.1:10100" : url;
}
inline bool SaveOpenCodexUrl(const std::filesystem::path& configPath, const std::wstring& url) {
    return detail::WriteSetting(configPath, L"OpenCodexUrl", url);
}
inline std::wstring LoadSelectedAccountId(const std::filesystem::path& configPath) {
    return detail::ReadSetting(configPath, L"OpenCodexAccount");
}
inline bool SaveSelectedAccountId(const std::filesystem::path& configPath, const std::wstring& accountId) {
    return detail::WriteSetting(configPath, L"OpenCodexAccount", accountId);
}

inline std::string ReadAdminToken() {
    auto home = detail::EnvPath(L"OPENCODEX_HOME");
    if (home.empty()) {
        home = detail::EnvPath(L"USERPROFILE");
        if (home.empty()) return {};
        home /= L".opencodex";
    }
    std::ifstream file(home / L"admin-api-token", std::ios::binary);
    if (!file) return {};
    std::string token;
    char chunk[4096];
    while (file.read(chunk, sizeof(chunk)) || file.gcount()) {
        token.append(chunk, static_cast<size_t>(file.gcount()));
    }
    if (!file.eof() || file.bad()) return {};
    constexpr auto space = " \t\r\n\v\f";
    const auto first = token.find_first_not_of(space);
    if (first == token.npos) return {};
    token = token.substr(first, token.find_last_not_of(space) - first + 1);
    return token.find_first_of("\r\n\0", 0, 3) == token.npos ? token : std::string{};
}

inline PollResult ParseAccountsJson(const std::string& body) {
    if (body.find('\0') != body.npos) return detail::Error(L"DATA");
    auto json = Json::parse(body, nullptr, false);
    auto entries = json.find("accounts");
    if (entries == json.end() || !entries->is_array()) return detail::Error(L"DATA");

    PollResult result{QueryState::Ready, L"", {}};
    for (const auto& entry : *entries) {
        AccountQuota account;
        account.id = detail::StringField(entry, "id");
        if (account.id.empty()) continue;
        auto credential = entry.find("hasCredential");
        account.hasCredential = credential == entry.end() || *credential != false;
        auto reauth = entry.find("needsReauth");
        account.needsReauth = reauth != entry.end() && *reauth == true;
        auto quota = entry.find("quota");
        if (quota != entry.end()) {
            auto& windows = account.quota.windows;
            windows[0] = detail::ParseWindow(*quota, "shortPercent", "shortResetAt");
            windows[1] = detail::ParseWindow(*quota, "weeklyPercent", "weeklyResetAt");
            if (!windows[1].available) {
                windows[1] = detail::ParseWindow(*quota, "monthlyPercent", "monthlyResetAt");
                account.secondaryIsMonthly = windows[1].available;
            }
        }
        if (!account.hasCredential && !account.quota.windows[0].available && !account.quota.windows[1].available) continue;
        account.plan = detail::Trim(detail::StringField(entry, "plan"));
        account.label = detail::Trim(detail::StringField(entry, "label"));
        if (account.label.empty()) account.label = detail::Trim(detail::StringField(entry, "email"));
        if (account.label.empty()) {
            account.label = account.plan.empty() ? account.id : account.plan + L" (" + account.id.substr(0, 8) + L")";
        }
        result.accounts.push_back(std::move(account));
    }
    return result;
}

inline constexpr wchar_t PoolAccountId[] = L"__pool__";
inline bool IsPoolMode(const std::wstring& selectedId) { return selectedId == PoolAccountId; }

struct PoolSummary {
    Quota quota;
    int shortCount = 0;
    int weeklyCount = 0;
    bool secondaryIsMonthly = false;
};

inline PoolSummary SummarizePool(const std::vector<AccountQuota>& accounts, long long now = 0) {
    auto compute = [&](bool skipReauth) {
        PoolSummary summary;
        bool hasRealWeekly = false;
        for (const auto& account : accounts) {
            if (skipReauth && account.needsReauth) continue;
            if (account.quota.windows[1].available && !account.secondaryIsMonthly) {
                hasRealWeekly = true;
                break;
            }
        }
        double shortSum = 0, weeklySum = 0;
        long long shortNextReset = 0, shortFallbackReset = 0;
        long long weeklyNextReset = 0, weeklyFallbackReset = 0;
        auto trackReset = [&](long long reset, long long& nextFuture, long long& fallback) {
            if (reset <= 0) return;
            if (now > 0 && reset > now) {
                if (!nextFuture || reset < nextFuture) nextFuture = reset;
            } else {
                if (!fallback || reset < fallback) fallback = reset;
            }
        };
        for (const auto& account : accounts) {
            if (skipReauth && account.needsReauth) continue;
            const auto& w0 = account.quota.windows[0];
            if (w0.available) {
                shortSum += w0.remaining;
                ++summary.shortCount;
                trackReset(w0.reset, shortNextReset, shortFallbackReset);
            }
            const auto& w1 = account.quota.windows[1];
            if (w1.available && (!hasRealWeekly || !account.secondaryIsMonthly)) {
                weeklySum += w1.remaining;
                ++summary.weeklyCount;
                trackReset(w1.reset, weeklyNextReset, weeklyFallbackReset);
            }
        }
        if (summary.shortCount > 0) {
            summary.quota.windows[0] = {true, std::clamp(shortSum / summary.shortCount, 0.0, 100.0),
                shortNextReset ? shortNextReset : shortFallbackReset};
        }
        if (summary.weeklyCount > 0) {
            summary.secondaryIsMonthly = !hasRealWeekly;
            summary.quota.windows[1] = {true, std::clamp(weeklySum / summary.weeklyCount, 0.0, 100.0),
                weeklyNextReset ? weeklyNextReset : weeklyFallbackReset};
        }
        return summary;
    };
    auto summary = compute(true);
    if (!summary.shortCount && !summary.weeklyCount) summary = compute(false);
    return summary;
}

inline const AccountQuota* SelectAccount(const std::vector<AccountQuota>& accounts, const std::wstring& selectedId) {
    const AccountQuota* preferred = nullptr;
    const AccountQuota* monthly = nullptr;
    for (const auto& account : accounts) {
        if (!selectedId.empty() && account.id == selectedId) return &account;
        const auto& windows = account.quota.windows;
        if (!preferred && (windows[0].available || (windows[1].available && !account.secondaryIsMonthly))) preferred = &account;
        if (!monthly && windows[1].available) monthly = &account;
    }
    if (preferred) return preferred;
    if (monthly) return monthly;
    return accounts.empty() ? nullptr : &accounts.front();
}

inline PollResult FetchAccounts(const std::wstring& baseUrl, bool forceRefresh, HANDLE cancel) {
    const auto deadline = GetTickCount64() + 12000;
    auto url = ParseBaseUrl(baseUrl);
    if (!url) return detail::Error(L"URL");
    agy::Event unusedCancel;
    if (!cancel) cancel = unusedCancel.value;
    if (!cancel || agy::Cancelled(cancel)) return detail::Error(L"OCX");

    std::wstring headers = L"Accept: application/json\r\n";
    const auto token = ReadAdminToken();
    if (!token.empty()) headers += L"Authorization: Bearer " + std::wstring(token.begin(), token.end()) + L"\r\n";
    const auto target = url->basePath + L"/api/codex-auth/accounts" + (forceRefresh ? L"?refresh=1" : L"");

    // The buffers and callback context must outlive the session's unload notification.
    char buffer[16384];
    detail::Completion completion;
    agy::HttpSession session;
    agy::InternetHandle connection, request;
    if (!completion.ready.value || !session.Open(L"CodexQuota")) return detail::Error(L"OCX");
    connection.value = WinHttpConnect(session.value, url->host.c_str(), url->port, 0);
    if (!connection.value) return detail::HttpError(GetLastError());
    request.value = WinHttpOpenRequest(connection.value, L"GET", target.c_str(), nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, url->secure ? WINHTTP_FLAG_SECURE : 0);
    if (!request.value) return detail::HttpError(GetLastError());
    DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    if (!WinHttpSetOption(request.value, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy)) ||
        WinHttpSetStatusCallback(request.value, detail::Completion::OnStatus,
            WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS, 0) == WINHTTP_INVALID_STATUS_CALLBACK) return detail::Error(L"OCX");

    auto wait = [&](BOOL started) -> DWORD {
        if (!started) return GetLastError();
        if (GetTickCount64() >= deadline) return ERROR_WINHTTP_TIMEOUT;
        return completion.Wait(cancel, deadline);
    };
    auto error = wait(WinHttpSendRequest(request.value, headers.c_str(), static_cast<DWORD>(headers.size()),
        WINHTTP_NO_REQUEST_DATA, 0, 0, reinterpret_cast<DWORD_PTR>(&completion)));
    if (error) return detail::HttpError(error);
    error = wait(WinHttpReceiveResponse(request.value, nullptr));
    if (error) return detail::HttpError(error);

    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX)) return detail::HttpError(GetLastError());
    if (status == 401 || status == 403) return detail::Error(L"AUTH");
    if (status != 200) return detail::Error(L"ERR");

    constexpr size_t maxBody = 1024 * 1024;
    std::string body;
    for (;;) {
        error = wait(WinHttpReadData(request.value, buffer, sizeof(buffer), nullptr));
        if (error) return detail::HttpError(error);
        const auto bytes = completion.bytes.load();
        if (!bytes) break;
        if (bytes > maxBody - body.size()) return detail::Error(L"DATA");
        body.append(buffer, bytes);
    }
    return ParseAccountsJson(body);
}

} // namespace ocx
