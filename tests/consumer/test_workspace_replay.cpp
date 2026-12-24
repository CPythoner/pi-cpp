#include <pi/coding-agent/tools.hpp>
#include <doctest/doctest.h>

#include <chrono>
#include <fstream>
#include <iterator>
#include <variant>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
namespace fs = std::filesystem;
using namespace pi;
using namespace pi::coding_agent;
using Error = agent::AgentToolError;
using Json = nlohmann::json;

struct Files {
    const fs::path base =
        fs::temp_directory_path() /
        ("picpp-replay-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const fs::path root = base / "work";
    Files() {
        if (!fs::create_directory(base)) throw std::runtime_error("temp directory exists");
        fs::create_directory(root);
        put(root / "version", "v1\r\n");
    }
    ~Files() {
        std::error_code ignored;
#ifdef _WIN32
        SetFileAttributesW((root / L"version").c_str(), FILE_ATTRIBUTE_NORMAL);
        RemoveDirectoryW((root / L"junction").c_str());
#endif
        fs::remove_all(base, ignored);
    }
    static void put(const fs::path& path, const std::string& data) {
        std::ofstream out(path, std::ios::binary);
        out.exceptions(std::ios::failbit | std::ios::badbit);
        out << data;
    }
    static std::string get(const fs::path& path) {
        std::ifstream in(path, std::ios::binary);
        if (!in) throw std::runtime_error("missing fixture");
        return {std::istreambuf_iterator<char>(in), {}};
    }
};

TEST_CASE("approval replay: identical call id and arguments cannot reuse a decision") {
    Files files;
    const auto path = files.root / "version";
    enum class Mode { Deny, Cancel, Stale, Approve };
    Mode mode = Mode::Deny;
    const agent::AgentToolCallContext call{
        "replay-id", "write", {{"path", "version"}, {"content", "v2\r\n"}}};
    int prompts = 0;
    ai::CancellationToken cancel;
    auto writer =
        createWriteTool(files.root, [&](const FileChange& change, const ai::CancellationToken& signal) {
            ++prompts;
            CHECK(change.call.toolCallId == call.toolCallId);
            CHECK(change.call.args == call.args);
            CHECK_FALSE(signal.requested());
            if (mode == Mode::Cancel) cancel.request();
            if (mode == Mode::Stale) Files::put(path, "external\r\n");
            return mode != Mode::Deny;
        });
    CHECK_THROWS_AS(writer->execute(call, {}, {}), Error);
    CHECK(Files::get(path) == "v1\r\n");
    mode = Mode::Cancel;
    CHECK_THROWS_AS(writer->execute(call, cancel, {}), Error);
    CHECK(Files::get(path) == "v1\r\n");
    mode = Mode::Stale;
    CHECK_THROWS_AS(writer->execute(call, {}, {}), Error);
    CHECK(Files::get(path) == "external\r\n");
    Files::put(path, "v1\r\n");
    mode = Mode::Approve;
    writer->execute(call, {}, {});
    CHECK(Files::get(path) == "v2\r\n");
    mode = Mode::Deny;
    Files::put(path, "v1\r\n");
    CHECK_THROWS_AS(writer->execute(call, {}, {}), Error);
    CHECK(Files::get(path) == "v1\r\n");
    CHECK(prompts == 5);
    CHECK(std::distance(fs::directory_iterator(files.root), fs::directory_iterator{}) == 1);
}

#ifdef _WIN32
void createJunction(const fs::path& base) {
    wchar_t sys[MAX_PATH]{};
    const auto length = GetSystemDirectoryW(sys, MAX_PATH);
    REQUIRE(length > 0);
    REQUIRE(length < MAX_PATH);
    const auto cmd = fs::path(sys) / L"cmd.exe";
    // Fixed relative operands, inside this test's new directory only.
    wchar_t args[] = L"cmd.exe /d /c mklink /J work\\junction outside";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    REQUIRE(CreateProcessW(cmd.c_str(), args, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                           base.c_str(), &startup, &info) != 0);
    CloseHandle(info.hThread);
    auto wait = WaitForSingleObject(info.hProcess, 5000);
    if (wait == WAIT_TIMEOUT) TerminateProcess(info.hProcess, 1);
    DWORD code = 1;
    GetExitCodeProcess(info.hProcess, &code);
    CloseHandle(info.hProcess);
    REQUIRE(wait == WAIT_OBJECT_0);
    REQUIRE(code == 0);
}

TEST_CASE("Windows rejects a real NTFS junction before approving mutations") {
    Files files;
    const auto outside = files.base / "outside";
    fs::create_directory(outside);
    Files::put(outside / "data", "outside");
    createJunction(files.base);
    REQUIRE(fs::equivalent(files.root / "junction" / "data", outside / "data"));
    int prompts = 0;
    auto approve = [&](const auto&, const auto&) {
        ++prompts;
        return true;
    };
    auto read = createReadTool(files.root);
    auto write = createWriteTool(files.root, approve);
    auto edit = createEditTool(files.root, approve);
    const agent::AgentToolCallContext r{"r", "read", {{"path", "junction/data"}}};
    const agent::AgentToolCallContext w{
        "w", "write", {{"path", "junction/new"}, {"content", "unexpected"}}};
    const agent::AgentToolCallContext e{
        "e", "edit", {{"path", "junction/data"}, {"oldText", "outside"}, {"newText", "changed"}}};
    CHECK_THROWS_AS(read->execute(r, {}, {}), Error);
    CHECK_THROWS_AS(write->execute(w, {}, {}), Error);
    CHECK_THROWS_AS(edit->execute(e, {}, {}), Error);
    CHECK(prompts == 0);
    CHECK_FALSE(fs::exists(outside / "new"));
    CHECK(Files::get(outside / "data") == "outside");
}

TEST_CASE("Windows detects a read-only target and stale file attributes") {
    Files files;
    const auto name = files.root / "version";
    int prompts = 0;
    auto write = createWriteTool(files.root, [&](const auto&, const auto&) {
        ++prompts;
        if (!SetFileAttributesW(name.c_str(), FILE_ATTRIBUTE_READONLY))
            throw std::runtime_error("attributes");
        return true;
    });
    const agent::AgentToolCallContext call{"w", "write", {{"path", "version"}, {"content", "v2"}}};
    CHECK_THROWS_AS(write->execute(call, {}, {}), Error);
    CHECK_THROWS_AS(write->execute(call, {}, {}), Error);
    CHECK(prompts == 1);
    CHECK(Files::get(name) == "v1\r\n");
    CHECK((GetFileAttributesW(name.c_str()) & FILE_ATTRIBUTE_READONLY) != 0);
}
#endif
} // namespace
