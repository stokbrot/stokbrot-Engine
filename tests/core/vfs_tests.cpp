#include "stok/core/vfs.hpp"

#include <doctest/doctest.h>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;

bool contains(const std::string &text, const std::string &part) {
    return text.find(part) != std::string::npos;
}

// A fresh, empty folder per test case; `folder("a")` makes a subfolder.
struct Sandbox {
    fs::path root;
    explicit Sandbox(const std::string &name) : root(fs::temp_directory_path() / "stok_tests" / "vfs" / name) {
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root);
    }
    fs::path folder(const std::string &name) const {
        fs::create_directories(root / name);
        return root / name;
    }
    void file(const std::string &relative, const std::string &content) const {
        fs::create_directories((root / relative).parent_path());
        std::ofstream(root / relative, std::ios::binary) << content;
    }
};

std::string readDisk(const fs::path &path) {
    std::ifstream file(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(file), {});
}

} // namespace

TEST_CASE("Vfs: valid virtual paths parse into scheme and relative path") {
    struct Case {
        const char *text;
        const char *scheme;
        const char *relative;
    };
    const Case cases[] = {
        {"engine://config/engine.cfg", "engine", "config/engine.cfg"},
        {"project://scenes/main.scene", "project", "scenes/main.scene"},
        {"user://user.cfg", "user", "user.cfg"},
        {"cache://a/b/c/d.stok", "cache", "a/b/c/d.stok"},
        {"engine://", "engine", ""},        // the root
        {"engine://config/", "engine", "config"}, // a directory
        {"user://Größe ü.txt", "user", "Größe ü.txt"}, // UTF-8 and spaces inside a name are fine
        {"user://a b/c-d_e.f.g", "user", "a b/c-d_e.f.g"},
    };
    for (const auto &c : cases) {
        CAPTURE(c.text);
        std::string error;
        const auto path = stok::parseVfsPath(c.text, &error);
        REQUIRE_MESSAGE(path.has_value(), error);
        CHECK(path->scheme == c.scheme);
        CHECK(path->relative == c.relative);
    }
}

TEST_CASE("Vfs: escape attempts and malformed paths are rejected with a reason") {
    struct Case {
        const char *text;
        const char *reason;
    };
    const Case cases[] = {
        {"engine://../x", "'..' is not allowed"},
        {"engine://a/../../x", "'..' is not allowed"},
        {"engine://a/..", "'..' is not allowed"},
        {"engine://..", "'..' is not allowed"},
        {"engine://a/../b", "'..' is not allowed"}, // even if it would stay inside
        {"engine://./a", "'.' is not allowed"},
        {"engine://a/./b", "'.' is not allowed"},
        {"engine:///abs/path", "leading slash"},
        {"engine:///", "leading slash"},
        {"engine://C:/Windows/notepad.exe", "':' is not allowed"},
        {"engine://c:\\x", "':' is not allowed"},
        {"engine://a\\b", "backslash"},
        {"engine://..\\x", "backslash"},
        {"engine://\\\\server\\share\\x", "backslash"},
        {"engine://a//b", "empty path segment"},
        {"engine://a//", "empty path segment"},
        {"engine://file.txt:stream", "':' is not allowed"}, // NTFS alternate data stream
        {"engine://nul", "reserved Windows device name"},
        {"engine://NUL.txt", "reserved Windows device name"},
        {"engine://dir/con", "reserved Windows device name"},
        {"engine://COM1", "reserved Windows device name"},
        {"engine://lpt9.log", "reserved Windows device name"},
        {"engine://a.", "must not end with"},       // Windows would open "a"
        {"engine://dir./file", "must not end with"},
        {"engine://a ", "must not end with"},
        {"engine://bad?name", "'?' is not allowed"},
        {"engine://bad*name", "'*' is not allowed"},
        {"engine://bad|name", "'|' is not allowed"},
        {"engine://tab\there", "control characters"},
        {"nosuch://x", "unknown scheme 'nosuch'"},
        {"ENGINE://x", "unknown scheme 'ENGINE'"}, // schemes are lowercase
        {"engine:/x", "expected scheme://path"},
        {"engine:x", "expected scheme://path"},
        {"config/engine.cfg", "expected scheme://path"},
        {"C:/Windows/x", "expected scheme://path"},
        {"", "expected scheme://path"},
    };
    for (const auto &c : cases) {
        CAPTURE(c.text);
        std::string error;
        CHECK_FALSE(stok::parseVfsPath(c.text, &error).has_value());
        CHECK(contains(error, c.reason));
        CHECK(contains(error, "invalid virtual path"));
    }
    CHECK_FALSE(stok::parseVfsPath("engine://../x", nullptr).has_value()); // the error pointer is optional
}

TEST_CASE("Vfs: mounting validates the scheme and the folder") {
    Sandbox sandbox("mount_rules");
    stok::Vfs vfs;
    std::string error;

    CHECK_FALSE(vfs.mountFolder("nosuch", sandbox.folder("a"), 0, false, &error));
    CHECK(contains(error, "unknown scheme 'nosuch'"));

    CHECK_FALSE(vfs.mountFolder("engine", sandbox.root / "missing", 0, false, &error)); // read-only: must exist
    CHECK(contains(error, "not a folder"));
    CHECK_FALSE(fs::exists(sandbox.root / "missing"));

    sandbox.file("a_file.txt", "x");
    CHECK_FALSE(vfs.mountFolder("engine", sandbox.root / "a_file.txt", 0, false, &error));

    CHECK(vfs.mountFolder("user", sandbox.root / "created_on_demand", 0, true, &error)); // writable: created
    CHECK(fs::is_directory(sandbox.root / "created_on_demand"));

    CHECK(vfs.mountFolder("engine", sandbox.folder("a"), 0, false, &error));
    CHECK_FALSE(vfs.mountFolder("engine", sandbox.root / "a", 5, false, &error)); // same folder twice
    CHECK(contains(error, "already mounted"));
    CHECK(vfs.mountFolder("engine", sandbox.root / "a" / ".." / "a", 5, false, &error) == false); // same folder, other spelling
    CHECK(vfs.mountFolder("project", sandbox.root / "a", 0, false, &error)); // same folder under another scheme is fine

    CHECK(vfs.isMounted("engine"));
    CHECK_FALSE(vfs.isMounted("cache"));
    CHECK(vfs.unmountFolder("engine", sandbox.root / "a"));
    CHECK_FALSE(vfs.unmountFolder("engine", sandbox.root / "a")); // already gone
    CHECK_FALSE(vfs.isMounted("engine"));
}

TEST_CASE("Vfs: reads find files, and unmounted or missing things say so") {
    Sandbox sandbox("reads");
    sandbox.file("assets/config/engine.cfg", "hello cfg");
    sandbox.file("assets/dir/nested/file.bin", "nested");
    stok::Vfs vfs;
    REQUIRE(vfs.mountFolder("engine", sandbox.root / "assets", 0, false, nullptr));

    std::string error;
    CHECK(vfs.readText("engine://config/engine.cfg", &error) == "hello cfg");
    CHECK(vfs.readText("engine://dir/nested/file.bin", &error) == "nested");
    CHECK(vfs.exists("engine://config/engine.cfg"));
    CHECK(vfs.exists("engine://dir/nested")); // directories exist too
    CHECK(vfs.exists("engine://"));

    CHECK_FALSE(vfs.readText("engine://config/missing.cfg", &error).has_value());
    CHECK(contains(error, "not found: engine://config/missing.cfg"));
    CHECK_FALSE(vfs.exists("engine://config/missing.cfg"));

    CHECK_FALSE(vfs.readText("engine://dir", &error).has_value());
    CHECK(contains(error, "is a directory"));

    CHECK_FALSE(vfs.readText("project://x", &error).has_value()); // nothing mounted for project://
    CHECK(contains(error, "nothing is mounted for project://"));

    CHECK_FALSE(vfs.readText("engine://../secret", &error).has_value());
    CHECK(contains(error, "'..' is not allowed"));
    CHECK_FALSE(vfs.exists("engine://../secret"));
    CHECK_FALSE(vfs.readText("not a virtual path", nullptr).has_value());
}

TEST_CASE("Vfs: the same relative path under different schemes is a different file") {
    Sandbox sandbox("schemes");
    sandbox.file("e/x.txt", "from engine");
    sandbox.file("p/x.txt", "from project");
    stok::Vfs vfs;
    REQUIRE(vfs.mountFolder("engine", sandbox.root / "e", 0, false, nullptr));
    REQUIRE(vfs.mountFolder("project", sandbox.root / "p", 0, false, nullptr));
    CHECK(vfs.readText("engine://x.txt", nullptr) == "from engine");
    CHECK(vfs.readText("project://x.txt", nullptr) == "from project");
}

TEST_CASE("Vfs: higher priority wins, equal priority prefers the later mount, unmounting reveals the rest") {
    Sandbox sandbox("precedence");
    sandbox.file("low/a.txt", "low");
    sandbox.file("low/only_low.txt", "only low");
    sandbox.file("high/a.txt", "high");
    sandbox.file("tie1/b.txt", "tie1");
    sandbox.file("tie2/b.txt", "tie2");
    stok::Vfs vfs;

    // mounted high first on purpose: priority, not mount order, decides
    REQUIRE(vfs.mountFolder("engine", sandbox.root / "high", 10, false, nullptr));
    REQUIRE(vfs.mountFolder("engine", sandbox.root / "low", 1, false, nullptr));
    CHECK(vfs.readText("engine://a.txt", nullptr) == "high");
    CHECK(vfs.readText("engine://only_low.txt", nullptr) == "only low"); // falls through

    REQUIRE(vfs.mountFolder("engine", sandbox.root / "tie1", 5, false, nullptr));
    REQUIRE(vfs.mountFolder("engine", sandbox.root / "tie2", 5, false, nullptr));
    CHECK(vfs.readText("engine://b.txt", nullptr) == "tie2"); // mounted last

    CHECK(vfs.unmountFolder("engine", sandbox.root / "high"));
    CHECK(vfs.readText("engine://a.txt", nullptr) == "low");
    CHECK(vfs.unmountFolder("engine", sandbox.root / "tie2"));
    CHECK(vfs.readText("engine://b.txt", nullptr) == "tie1");
}

TEST_CASE("Vfs: writes need a writable mount and go to the highest-priority one") {
    Sandbox sandbox("writes");
    sandbox.file("ro/existing.txt", "read-only content");
    stok::Vfs vfs;
    REQUIRE(vfs.mountFolder("engine", sandbox.root / "ro", 0, false, nullptr));

    std::string error;
    CHECK_FALSE(vfs.writeFile("engine://new.txt", "x", &error));
    CHECK(contains(error, "no writable mount"));
    CHECK_FALSE(vfs.writeFile("engine://existing.txt", "overwrite", &error)); // even for an existing file
    CHECK(readDisk(sandbox.root / "ro" / "existing.txt") == "read-only content");
    CHECK_FALSE(vfs.writeFile("project://x.txt", "x", &error));
    CHECK(contains(error, "nothing is mounted"));

    REQUIRE(vfs.mountFolder("user", sandbox.root / "w_low", 1, true, nullptr));
    REQUIRE(vfs.mountFolder("user", sandbox.root / "w_high", 9, true, nullptr));
    CHECK(vfs.writeFile("user://settings/a/b/c.txt", "created with folders", &error));
    CHECK(readDisk(sandbox.root / "w_high" / "settings" / "a" / "b" / "c.txt") == "created with folders");
    CHECK_FALSE(fs::exists(sandbox.root / "w_low" / "settings"));
    CHECK(vfs.readText("user://settings/a/b/c.txt", nullptr) == "created with folders");

    CHECK(vfs.writeFile("user://settings/a/b/c.txt", "replaced", &error)); // overwrite
    CHECK(vfs.readText("user://settings/a/b/c.txt", nullptr) == "replaced");
    CHECK(vfs.writeFile("user://empty.txt", "", &error));
    CHECK(vfs.readText("user://empty.txt", nullptr) == "");

    // no temp file is left behind
    for (const auto &entry : fs::recursive_directory_iterator(sandbox.root / "w_high")) {
        CHECK(entry.path().extension() != ".tmp");
    }

    CHECK_FALSE(vfs.writeFile("user://", "x", &error)); // a mount root is not a file
    CHECK(contains(error, "mount root"));
    CHECK_FALSE(vfs.writeFile("user://settings", "x", &error)); // a directory
    CHECK(contains(error, "is a directory"));
    CHECK_FALSE(vfs.writeFile("user://../outside.txt", "x", &error));
    CHECK(contains(error, "'..' is not allowed"));
    CHECK_FALSE(fs::exists(sandbox.root / "outside.txt"));
    CHECK_FALSE(fs::exists(sandbox.root / "w_high" / ".." / "outside.txt"));
}

TEST_CASE("Vfs: Windows device names cannot be opened or created through a virtual path") {
    Sandbox sandbox("devices");
    stok::Vfs vfs;
    REQUIRE(vfs.mountFolder("user", sandbox.root / "u", 0, true, nullptr));
    for (const char *path : {"user://nul", "user://NUL", "user://dir/aux.txt", "user://con", "user://com3", "user://lpt1"}) {
        CAPTURE(path);
        std::string error;
        CHECK_FALSE(vfs.writeFile(path, "x", &error));
        CHECK(contains(error, "reserved Windows device name"));
        CHECK_FALSE(vfs.exists(path)); // must not even touch the file system
        CHECK_FALSE(vfs.readFile(path, nullptr).has_value());
    }
}

TEST_CASE("Vfs: binary data survives a write and read unchanged") {
    Sandbox sandbox("binary");
    stok::Vfs vfs;
    REQUIRE(vfs.mountFolder("cache", sandbox.root / "c", 0, true, nullptr));
    std::string data;
    for (int i = 0; i < 4096; ++i) {
        data += static_cast<char>(i % 256); // every byte value, including 0, 10, 13, 26
    }
    REQUIRE(vfs.writeFile("cache://blob.bin", data, nullptr));
    const auto bytes = vfs.readFile("cache://blob.bin", nullptr);
    REQUIRE(bytes.has_value());
    REQUIRE(bytes->size() == data.size());
    CHECK(std::equal(bytes->begin(), bytes->end(), data.begin(), [](uint8_t a, char b) { return a == static_cast<uint8_t>(b); }));
    CHECK(vfs.readText("cache://blob.bin", nullptr) == data);
}

TEST_CASE("Vfs: UTF-8 names round-trip") {
    Sandbox sandbox("utf8");
    stok::Vfs vfs;
    REQUIRE(vfs.mountFolder("user", sandbox.root / "u", 0, true, nullptr));
    const std::string name = "Gr\xC3\xB6\xC3\x9F" "e \xC3\xBC.txt"; // "Größe ü.txt" in UTF-8
    std::string error;
    REQUIRE_MESSAGE(vfs.writeFile("user://" + name, "unicode", &error), error);
    CHECK(vfs.readText("user://" + name, nullptr) == "unicode");
    CHECK(fs::exists(sandbox.root / "u" / fs::path(std::u8string(reinterpret_cast<const char8_t *>(name.data()), name.size()))));

    const auto listing = vfs.listDirectory("user://", &error);
    REQUIRE(listing.has_value());
    REQUIRE(listing->size() == 1);
    CHECK((*listing)[0].name == name);
}

TEST_CASE("Vfs: listing merges the mounts of a scheme, sorted, higher priority first") {
    Sandbox sandbox("listing");
    sandbox.file("a/shared.txt", "a");
    sandbox.file("a/only_a.txt", "a");
    sandbox.file("a/sub/inner.txt", "a");
    sandbox.file("b/shared.txt", "b");
    sandbox.file("b/only_b.txt", "b");
    sandbox.file("b/sub/other.txt", "b");
    stok::Vfs vfs;
    REQUIRE(vfs.mountFolder("engine", sandbox.root / "a", 1, false, nullptr));
    REQUIRE(vfs.mountFolder("engine", sandbox.root / "b", 2, false, nullptr));

    std::string error;
    auto root = vfs.listDirectory("engine://", &error);
    REQUIRE_MESSAGE(root.has_value(), error);
    REQUIRE(root->size() == 4);
    CHECK((*root)[0].name == "only_a.txt");
    CHECK((*root)[1].name == "only_b.txt");
    CHECK((*root)[2].name == "shared.txt");
    CHECK((*root)[3].name == "sub");
    CHECK((*root)[3].isDirectory);
    CHECK_FALSE((*root)[0].isDirectory);

    auto sub = vfs.listDirectory("engine://sub/", &error); // trailing slash is fine
    REQUIRE(sub.has_value());
    REQUIRE(sub->size() == 2);
    CHECK((*sub)[0].name == "inner.txt");
    CHECK((*sub)[1].name == "other.txt");

    CHECK_FALSE(vfs.listDirectory("engine://nope", &error).has_value());
    CHECK(contains(error, "not a directory"));
    CHECK_FALSE(vfs.listDirectory("engine://shared.txt", &error).has_value()); // a file
    CHECK_FALSE(vfs.listDirectory("engine://../", &error).has_value());
    CHECK_FALSE(vfs.listDirectory("user://", &error).has_value());
    CHECK(contains(error, "nothing is mounted"));
}

TEST_CASE("Vfs: resolveToDisk gives the real path for tools, for reading and writing") {
    Sandbox sandbox("resolve");
    sandbox.file("e/config/engine.cfg", "x");
    stok::Vfs vfs;
    REQUIRE(vfs.mountFolder("engine", sandbox.root / "e", 0, false, nullptr));
    REQUIRE(vfs.mountFolder("user", sandbox.root / "u", 0, true, nullptr));
    const fs::path engineRoot = fs::canonical(sandbox.root / "e");
    const fs::path userRoot = fs::canonical(sandbox.root / "u");

    std::string error;
    CHECK(vfs.resolveToDisk("engine://config/engine.cfg", false, &error) == engineRoot / "config" / "engine.cfg");
    CHECK_FALSE(vfs.resolveToDisk("engine://config/nope.cfg", false, &error).has_value()); // must exist to read
    CHECK(vfs.resolveToDisk("user://logs/run.log", true, &error) == userRoot / "logs" / "run.log"); // need not exist
    CHECK_FALSE(fs::exists(userRoot / "logs")); // resolving creates nothing
    CHECK_FALSE(vfs.resolveToDisk("engine://x.txt", true, &error).has_value()); // no writable mount
    CHECK(contains(error, "no writable mount"));
    CHECK_FALSE(vfs.resolveToDisk("user://../x", true, &error).has_value());
    CHECK(vfs.resolveToDisk("user://", true, &error) == userRoot);
}

TEST_CASE("Vfs: a link inside a mount that leads outside it is refused") {
    Sandbox sandbox("links");
    sandbox.file("outside/secret.txt", "TOP SECRET");
    fs::create_directories(sandbox.root / "mount");

    // symlink needs a privilege on Windows; a junction does not, so fall back to one
    const fs::path link = sandbox.root / "mount" / "escape";
    std::error_code ec;
    fs::create_directory_symlink(sandbox.root / "outside", link, ec);
    if (ec) {
        const std::string command = "mklink /J \"" + link.string() + "\" \"" + (sandbox.root / "outside").string() + "\" > nul 2>&1";
        std::system(command.c_str());
    }
    if (!fs::exists(link)) {
        MESSAGE("could not create a symlink or junction here; the link-escape check was skipped");
        return;
    }

    stok::Vfs vfs;
    REQUIRE(vfs.mountFolder("user", sandbox.root / "mount", 0, true, nullptr));
    std::string error;
    CHECK_FALSE(vfs.readText("user://escape/secret.txt", &error).has_value());
    CHECK_FALSE(vfs.exists("user://escape/secret.txt"));
    CHECK_FALSE(vfs.writeFile("user://escape/planted.txt", "x", &error));
    CHECK(contains(error, "leads outside"));
    CHECK_FALSE(fs::exists(sandbox.root / "outside" / "planted.txt"));
    CHECK_FALSE(vfs.resolveToDisk("user://escape/secret.txt", true, &error).has_value());
    CHECK_FALSE(vfs.listDirectory("user://escape", &error).has_value());

    // ordinary files next to the link still work
    CHECK(vfs.writeFile("user://fine.txt", "ok", &error));
    CHECK(vfs.readText("user://fine.txt", nullptr) == "ok");
}

TEST_CASE("Vfs: statistics count reads, writes, bytes, misses and failures") {
    Sandbox sandbox("stats");
    stok::Vfs vfs;
    REQUIRE(vfs.mountFolder("user", sandbox.root / "u", 0, true, nullptr));
    CHECK(vfs.stats().reads == 0);

    vfs.writeFile("user://a.txt", "12345", nullptr);
    vfs.writeFile("user://b.txt", "123", nullptr);
    vfs.readFile("user://a.txt", nullptr);
    vfs.readFile("user://a.txt", nullptr);
    vfs.readFile("user://missing.txt", nullptr); // a miss: nothing there, not an error by itself
    vfs.exists("user://also_missing.txt");       // another miss
    vfs.writeFile("user://../x", "x", nullptr);  // a failure: invalid path
    vfs.readFile("project://x", nullptr);        // a failure: nothing mounted

    const stok::VfsStats stats = vfs.stats();
    CHECK(stats.writes == 2);
    CHECK(stats.bytesWritten == 8);
    CHECK(stats.reads == 2);
    CHECK(stats.bytesRead == 10);
    CHECK(stats.misses == 2);
    CHECK(stats.failures == 2);
}

TEST_CASE("Vfs: concurrent readers and writers do not corrupt each other") {
    Sandbox sandbox("threads");
    sandbox.file("e/shared.txt", "constant");
    stok::Vfs vfs;
    REQUIRE(vfs.mountFolder("engine", sandbox.root / "e", 0, false, nullptr));
    REQUIRE(vfs.mountFolder("user", sandbox.root / "u", 0, true, nullptr));

    std::atomic<int> bad{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&, t] {
            for (int i = 0; i < 100; ++i) {
                if (vfs.readText("engine://shared.txt", nullptr) != "constant") {
                    ++bad;
                }
                const std::string path = "user://t" + std::to_string(t) + "/f.txt";
                const std::string content = "thread " + std::to_string(t) + " round " + std::to_string(i);
                if (!vfs.writeFile(path, content, nullptr) || vfs.readText(path, nullptr) != content) {
                    ++bad;
                }
            }
        });
    }
    for (auto &thread : threads) {
        thread.join();
    }
    CHECK(bad == 0);
    CHECK(vfs.stats().writes == 400);
}
