#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include "OpenCodexQuota.h"
#include <winsock2.h>
#include <chrono>
#include <future>
#include <iostream>
#include <stdexcept>
#pragma comment(lib, "ws2_32.lib")

namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;
using namespace ocx;

void Check(bool passed, int line, const char* expression) {
    if (!passed) throw std::runtime_error("line " + std::to_string(line) + ": " + expression);
}
#define CHECK(expr) Check(!!(expr), __LINE__, #expr)

void TestUrls() {
    auto parsed = ParseBaseUrl(L"http://127.0.0.1:10100/");
    CHECK(parsed && !parsed->secure && parsed->host == L"127.0.0.1" && parsed->port == 10100 && parsed->basePath.empty());
    parsed = ParseBaseUrl(L"HTTPS://localhost/quota/v1/");
    CHECK(parsed && parsed->secure && parsed->host == L"localhost" && parsed->port == 443 && parsed->basePath == L"/quota/v1");
    parsed = ParseBaseUrl(L"http://example.org");
    CHECK(parsed && parsed->port == 80 && parsed->basePath.empty());
    parsed = ParseBaseUrl(L"http://[::1]:65535/base");
    CHECK(parsed && parsed->host == L"[::1]" && parsed->port == 65535 && parsed->basePath == L"/base");
    parsed = ParseBaseUrl(L"https://[2001:db8::1]");
    CHECK(parsed && parsed->secure && parsed->port == 443);
    for (auto url : {L"", L"ftp://localhost", L"http://", L"http:///foo", L"localhost:80",
                     L"http://x:0", L"http://x:65536", L"http://x:12345678901234", L"http://x:", L"http://x:8a",
                     L"http://x/path?a=b", L"http://x/#", L"http://x\n", L"http://x/\x7f", L"http://u:p@x",
                     L"http://[::1", L"http://[oops]", L"http://::1", L"http://[::1]x"}) {
        CHECK(!ParseBaseUrl(url));
    }
    CHECK(!ParseBaseUrl(std::wstring(L"http://x\0y", 10)));
}

const std::string payload = R"({"accounts":[
    {"id":"missing","quota":null,"needsReauth":true},
    {"id":"free-1234567","label":"  ","plan":"free","email":" free@example.org ",
     "quota":{"weeklyPercent":null,"monthlyPercent":1,"monthlyResetAt":1799751642567}},
    {"id":"team-1234567","label":" 团队 🐦 ","plan":"team","email":"team@example.org","hasCredential":true,
     "quota":{"shortPercent":6.25,"shortResetAt":1797181462,"shortWindowSeconds":18000,
              "weeklyPercent":38,"weeklyResetAt":1797655150,"monthlyPercent":1}},
    {"id":"abcdefgh12345","plan":"pro","hasCredential":false,"needsReauth":true,
     "quota":{"shortPercent":110,"shortResetAt":-1,"weeklyPercent":-5,"weeklyResetAt":"invalid"}},
    {"id":"skip","hasCredential":false,"quota":{"weeklyResetAt":1797655150}},
    {"id":""},{"id":null},{"id":5},null,3,{}
]})";

void TestAccounts() {
    auto result = ParseAccountsJson(payload);
    CHECK(result.state == QueryState::Ready && result.message.empty() && result.accounts.size() == 4);
    auto& accounts = result.accounts;
    auto& missing = accounts[0];
    CHECK(missing.id == missing.label && missing.hasCredential && missing.needsReauth);
    CHECK(!missing.quota.windows[0].available && !missing.quota.windows[1].available);
    auto& free = accounts[1];
    CHECK(free.label == L"free@example.org" && free.secondaryIsMonthly && !free.quota.windows[0].available);
    CHECK(free.quota.windows[1].available && free.quota.windows[1].remaining == 99 && free.quota.windows[1].reset == 1799751642);
    auto& team = accounts[2];
    CHECK(team.id == L"team-1234567" && team.plan == L"team" && team.label == L"团队 🐦" && !team.secondaryIsMonthly);
    CHECK(team.hasCredential && !team.needsReauth && team.quota.windows[0].available && team.quota.windows[1].available);
    CHECK(team.quota.windows[0].remaining == 93.75 && team.quota.windows[0].reset == 1797181462);
    CHECK(team.quota.windows[1].remaining == 62 && team.quota.windows[1].reset == 1797655150);
    auto& cached = accounts[3];
    CHECK(!cached.hasCredential && cached.needsReauth && cached.label == L"pro (abcdefgh)");
    CHECK(cached.quota.windows[0].remaining == 0 && cached.quota.windows[1].remaining == 100);
    CHECK(cached.quota.windows[0].reset == 0 && cached.quota.windows[1].reset == 0);

    CHECK(SelectAccount(accounts, L"missing") == &missing);
    CHECK(SelectAccount(accounts, L"free-1234567") == &free);
    CHECK(SelectAccount(accounts, L"MISSING") == &team);
    CHECK(SelectAccount(accounts, L"") == &team);
    CHECK(SelectAccount(accounts, L"nonexistent") == &team);
    accounts.resize(2);
    CHECK(SelectAccount(accounts, L"") == &accounts[1]);
    accounts.resize(1);
    CHECK(SelectAccount(accounts, L"") == &accounts[0]);
    CHECK(!SelectAccount({}, L"id"));
    result = ParseAccountsJson(R"({"accounts":[]})");
    CHECK(result.state == QueryState::Ready && result.accounts.empty() && result.message.empty());
    for (auto body : {"{", "{}", "null", "[]", R"({"accounts":{}})", R"({"accounts":[]}bad)"}) {
        result = ParseAccountsJson(body);
        CHECK(result.state == QueryState::Error && result.message == L"DATA" && result.accounts.empty());
    }
}

struct TempDirectory {
    fs::path path;
    TempDirectory() {
        path = fs::temp_directory_path() / (L"OpenCodexQuotaTests-" + std::to_wstring(GetCurrentProcessId())
            + L"-" + std::to_wstring(GetTickCount64()));
        CHECK(fs::create_directory(path));
    }
    ~TempDirectory() { std::error_code ec; fs::remove_all(path, ec); }
};

void WriteFileBytes(const fs::path& path, const std::string& bytes) {
    std::ofstream file(path, std::ios::binary);
    file << bytes;
    file.close();
    CHECK(file.good());
}

void TestSettings(const fs::path& directory) {
    const auto previousDirectory = fs::current_path();
    fs::current_path(directory.parent_path());
    const auto ini = fs::relative(directory / L"settings.ini");
    CHECK(!UseOpenCodex(ini) && LoadOpenCodexUrl(ini) == L"http://127.0.0.1:10100" && LoadSelectedAccountId(ini).empty());
    CHECK(SaveUseOpenCodex(ini, true) && UseOpenCodex(ini));
    CHECK(SaveOpenCodexUrl(ini, L"https://test/base") && LoadOpenCodexUrl(ini) == L"https://test/base");
    CHECK(SaveSelectedAccountId(ini, L"account-42") && LoadSelectedAccountId(ini) == L"account-42");
    CHECK(SaveUseOpenCodex(ini, false) && !UseOpenCodex(ini));
    CHECK(SaveOpenCodexUrl(ini, L"") && LoadOpenCodexUrl(ini) == L"http://127.0.0.1:10100");
    CHECK(SaveSelectedAccountId(ini, L"") && LoadSelectedAccountId(ini).empty());
    fs::current_path(previousDirectory);

    CHECK(SetEnvironmentVariableW(L"USERPROFILE", directory.c_str()));
    SetEnvironmentVariableW(L"OPENCODEX_HOME", nullptr);
    CHECK(fs::create_directory(directory / L".opencodex"));
    WriteFileBytes(directory / L".opencodex/admin-api-token", "fallback");
    CHECK(ReadAdminToken() == "fallback");
    CHECK(SetEnvironmentVariableW(L"OPENCODEX_HOME", directory.c_str()));
    CHECK(ReadAdminToken().empty());
    const auto token = directory / L"admin-api-token";
    for (auto invalid : {std::string("abc\nInjected"), std::string("abc\rInjected"), std::string("ab\0cd", 5), std::string(" \t\r\n")}) {
        WriteFileBytes(token, invalid);
        CHECK(ReadAdminToken().empty());
    }
    WriteFileBytes(token, "\t Unit-Test-Token \r\n");
    CHECK(ReadAdminToken() == "Unit-Test-Token");
}

struct Socket {
    SOCKET value;
    explicit Socket(SOCKET socket) : value(socket) { CHECK(value != INVALID_SOCKET); }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    ~Socket() { closesocket(value); }
};

struct Server {
    Socket listener{socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
    std::wstring url;
    Server() {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(bind(listener.value, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
        CHECK(listen(listener.value, 1) == 0);
        int size = sizeof(address);
        CHECK(getsockname(listener.value, reinterpret_cast<sockaddr*>(&address), &size) == 0);
        url = L"http://127.0.0.1:" + std::to_wstring(ntohs(address.sin_port)) + L"/base/";
    }
    Socket Accept() {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(listener.value, &readable);
        timeval timeout{4, 0};
        CHECK(select(0, &readable, nullptr, nullptr, &timeout) == 1);
        return Socket(accept(listener.value, nullptr, nullptr));
    }
};

std::string ReadHeaders(SOCKET peer) {
    DWORD timeout = 4000;
    CHECK(setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout)) == 0);
    std::string headers;
    while (headers.find("\r\n\r\n") == headers.npos) {
        char buffer[2048];
        int count = recv(peer, buffer, sizeof(buffer), 0);
        CHECK(count > 0 && headers.size() < 32768);
        headers.append(buffer, count);
    }
    return headers;
}

void SendAll(SOCKET peer, const std::string& response) {
    size_t offset = 0;
    while (offset < response.size()) {
        int count = send(peer, response.data() + offset, static_cast<int>(response.size() - offset), 0);
        CHECK(count > 0);
        offset += count;
    }
}

PollResult Response(const std::string& status, const std::string& body, bool refresh = false, bool bearer = true) {
    Server server;
    auto client = std::async(std::launch::async, [&] { return FetchAccounts(server.url, refresh, nullptr); });
    auto peer = server.Accept();
    auto headers = ReadHeaders(peer.value);
    std::string path = "/base/api/codex-auth/accounts";
    if (refresh) path += "?refresh=1";
    CHECK(headers.find("GET " + path + " HTTP/1.1\r\n") == 0);
    auto lower = headers;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    CHECK(lower.find("\r\naccept: application/json\r\n") != lower.npos);
    const auto auth = lower.find("\r\nauthorization: ");
    if (bearer) {
        CHECK(auth != lower.npos);
        const auto value = auth + std::string_view("\r\nauthorization: ").size();
        CHECK(headers.substr(value, headers.find("\r\n", value) - value) == "Bearer Unit-Test-Token");
    } else CHECK(auth == lower.npos);
    SendAll(peer.value, "HTTP/1.1 " + status + "\r\nContent-Length: " + std::to_string(body.size())
        + "\r\nConnection: close\r\n\r\n" + body);
    return client.get();
}

void TestPending(bool cancelRequest) {
    Server server;
    agy::Event cancel;
    CHECK(cancel.value);
    auto client = std::async(std::launch::async, [&] { return FetchAccounts(server.url, false, cancel.value); });
    auto peer = server.Accept();
    ReadHeaders(peer.value);
    // Send a partial body so cancellation/timeout occurs during a pending read.
    SendAll(peer.value, "HTTP/1.1 200 OK\r\nContent-Length: 200\r\n\r\n{");
    if (cancelRequest) CHECK(SetEvent(cancel.value));
    CHECK(client.wait_for(cancelRequest ? 3s : 15s) == std::future_status::ready);
    auto result = client.get();
    CHECK(result.state == QueryState::Error && result.message == (cancelRequest ? L"OCX" : L"TIME") && result.accounts.empty());
}

void TestHttp(const fs::path& directory) {
    auto result = Response("200 OK", payload, true);
    CHECK(result.state == QueryState::Ready && result.accounts.size() == 4);
    CHECK(result.accounts[2].quota.windows[1].remaining == 62);
    CHECK(Response("401 Unauthorized", "").message == L"AUTH");
    CHECK(Response("403 Forbidden", "").message == L"AUTH");
    CHECK(Response("500 Internal Server Error", "").message == L"ERR");
    CHECK(Response("302 Found\r\nLocation: /redirected", "").message == L"ERR");
    CHECK(Response("200 OK", "malformed").message == L"DATA");
    CHECK(FetchAccounts(L"invalid", false, nullptr).message == L"URL");
    CHECK(fs::remove(directory / L"admin-api-token"));
    std::string fullBody = payload;
    fullBody.resize(1024 * 1024, ' ');
    CHECK(Response("200 OK", fullBody, false, false).state == QueryState::Ready);
    CHECK(Response("200 OK", fullBody + " ", false, false).message == L"DATA");
    TestPending(true);
    TestPending(false);
}
void TestPoolAverage() {
    CHECK(IsPoolMode(PoolAccountId) && !IsPoolMode(L"") && !IsPoolMode(L"__main__"));
    std::vector<AccountQuota> accounts;
    AccountQuota freeAcc{L"__main__", L"free", L"free", {}, true, true, false};
    freeAcc.quota.windows[1] = {true, 96.0, 2000};
    AccountQuota teamAcc{L"team-1", L"team", L"team", {}, false, true, false};
    teamAcc.quota.windows[0] = {true, 99.0, 1500};
    teamAcc.quota.windows[1] = {true, 13.0, 3000};
    AccountQuota plusAcc{L"plus-1", L"plus", L"plus", {}, false, true, false};
    plusAcc.quota.windows[0] = {true, 45.0, 1200};
    plusAcc.quota.windows[1] = {true, 91.0, 2500};
    AccountQuota expiredAcc{L"reauth-1", L"bad", L"plus", {}, false, true, true};
    expiredAcc.quota.windows[0] = {true, 0.0, 1100};
    expiredAcc.quota.windows[1] = {true, 0.0, 1100};
    accounts = {freeAcc, teamAcc, plusAcc, expiredAcc};

    // Real weekly accounts average (13 + 91) / 2 = 52, ignoring free monthly and needsReauth.
    auto summary = SummarizePool(accounts, 1000);
    CHECK(summary.shortCount == 2 && summary.weeklyCount == 2 && !summary.secondaryIsMonthly);
    CHECK(summary.quota.windows[0].available && summary.quota.windows[0].remaining == 72.0 && summary.quota.windows[0].reset == 1200);
    CHECK(summary.quota.windows[1].available && summary.quota.windows[1].remaining == 52.0 && summary.quota.windows[1].reset == 2500);

    // Monthly-only pool falls back to monthly average.
    auto monthlyOnly = SummarizePool({freeAcc}, 1000);
    CHECK(monthlyOnly.shortCount == 0 && monthlyOnly.weeklyCount == 1 && monthlyOnly.secondaryIsMonthly);
    CHECK(!monthlyOnly.quota.windows[0].available && monthlyOnly.quota.windows[1].remaining == 96.0);

    auto empty = SummarizePool({}, 1000);
    CHECK(empty.shortCount == 0 && empty.weeklyCount == 0);
}
} // namespace

int main() {
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data)) return 1;
    try {
        TempDirectory directory;
        TestUrls();
        TestAccounts();
        TestPoolAverage();
        TestSettings(directory.path);
        TestHttp(directory.path);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        WSACleanup();
        return 1;
    }
    WSACleanup();
    std::cout << "OpenCodex quota tests passed\n";
}
