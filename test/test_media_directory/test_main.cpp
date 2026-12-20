#include "../../include/media_directory_policy.h"
#include <unity.h>
#include <cstring>

namespace {
struct FakeFile {
    bool present;
    bool directory;
    unsigned *closes;
    explicit operator bool() const { return present; }
    bool isDirectory() const { return directory; }
    void close() { ++*closes; }
};

struct FakeFilesystem {
    bool present = false;
    bool directory = false;
    bool mkdir_succeeds = true;
    bool open_succeeds = true;
    unsigned creates = 0;
    unsigned opens = 0;
    unsigned closes = 0;
    bool exists(const char *path) {
        TEST_ASSERT_EQUAL_STRING("/videos", path);
        return present;
    }
    bool mkdir(const char *path) {
        TEST_ASSERT_EQUAL_STRING("/videos", path);
        ++creates;
        if (!mkdir_succeeds) return false;
        present = directory = true;
        return true;
    }
    FakeFile open(const char *path) {
        TEST_ASSERT_EQUAL_STRING("/videos", path);
        ++opens;
        return {present && open_succeeds, directory, &closes};
    }
};

void test_empty_card_creates_only_the_media_directory() {
    FakeFilesystem fs;
    TEST_ASSERT_TRUE(ensure_media_directory(fs, "/videos"));
    TEST_ASSERT_EQUAL_UINT(1, fs.creates);
    TEST_ASSERT_EQUAL_UINT(1, fs.opens);
    TEST_ASSERT_EQUAL_UINT(1, fs.closes);
}

void test_existing_directory_is_not_modified() {
    FakeFilesystem fs;
    fs.present = fs.directory = true;
    TEST_ASSERT_TRUE(ensure_media_directory(fs, "/videos"));
    TEST_ASSERT_EQUAL_UINT(0, fs.creates);
    TEST_ASSERT_EQUAL_UINT(1, fs.closes);
}

void test_conflicting_file_is_preserved_and_rejected() {
    FakeFilesystem fs;
    fs.present = true;
    TEST_ASSERT_FALSE(ensure_media_directory(fs, "/videos"));
    TEST_ASSERT_TRUE(fs.present);
    TEST_ASSERT_FALSE(fs.directory);
    TEST_ASSERT_EQUAL_UINT(0, fs.creates);
    TEST_ASSERT_EQUAL_UINT(1, fs.closes);
}

void test_failed_directory_creation_returns_unavailable() {
    FakeFilesystem fs;
    fs.mkdir_succeeds = false;
    TEST_ASSERT_FALSE(ensure_media_directory(fs, "/videos"));
    TEST_ASSERT_EQUAL_UINT(1, fs.creates);
    TEST_ASSERT_EQUAL_UINT(0, fs.opens);
}

void test_created_directory_is_verified_and_closed() {
    FakeFilesystem fs;
    fs.open_succeeds = false;
    TEST_ASSERT_FALSE(ensure_media_directory(fs, "/videos"));
    TEST_ASSERT_EQUAL_UINT(1, fs.creates);
    TEST_ASSERT_EQUAL_UINT(1, fs.opens);
    TEST_ASSERT_EQUAL_UINT(1, fs.closes);
}
}

void setUp() {}
void tearDown() {}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_empty_card_creates_only_the_media_directory);
    RUN_TEST(test_existing_directory_is_not_modified);
    RUN_TEST(test_conflicting_file_is_preserved_and_rejected);
    RUN_TEST(test_failed_directory_creation_returns_unavailable);
    RUN_TEST(test_created_directory_is_verified_and_closed);
    return UNITY_END();
}
