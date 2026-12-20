#include <unity.h>
#include "file_catalog.h"

void test_avi_extension_is_case_insensitive() {
    TEST_ASSERT_TRUE(file_catalog_is_avi("clip.avi"));
    TEST_ASSERT_TRUE(file_catalog_is_avi("/videos/CLIP.AVI"));
    TEST_ASSERT_TRUE(file_catalog_is_avi("mixed.AvI"));
    TEST_ASSERT_FALSE(file_catalog_is_avi("clip.mjpeg"));
    TEST_ASSERT_FALSE(file_catalog_is_avi("clip.avi.bak"));
}

void test_hidden_avi_files_are_rejected() {
    TEST_ASSERT_FALSE(file_catalog_is_avi("/videos/._spring.avi"));
    TEST_ASSERT_TRUE(file_catalog_is_avi("/videos/spring.avi"));
    TEST_ASSERT_FALSE(file_catalog_is_avi("._spring.avi"));
    TEST_ASSERT_FALSE(file_catalog_is_avi("/videos/.hidden.avi"));
}

void test_dotted_names_and_uppercase_extension_are_accepted() {
    TEST_ASSERT_TRUE(file_catalog_is_avi("/videos/my.movie.avi"));
    TEST_ASSERT_TRUE(file_catalog_is_avi("/videos/spring.AVI"));
}

void test_jpeg_extensions_are_typed_and_case_insensitive() {
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(MediaType::IMAGE),
        static_cast<int>(file_catalog_media_type("/videos/photo.jpg")));
    TEST_ASSERT_TRUE(file_catalog_is_image("portrait.JPEG"));
    TEST_ASSERT_TRUE(file_catalog_is_supported("scan.JpG"));
    TEST_ASSERT_FALSE(file_catalog_is_avi("photo.jpg"));
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(MediaType::UNSUPPORTED),
        static_cast<int>(file_catalog_media_type("photo.png")));
}

void test_hidden_and_extension_only_images_are_rejected() {
    TEST_ASSERT_FALSE(file_catalog_is_supported("/videos/.hidden.jpg"));
    TEST_ASSERT_FALSE(file_catalog_is_supported("/videos/._photo.jpeg"));
    TEST_ASSERT_FALSE(file_catalog_is_supported(".jpg"));
    TEST_ASSERT_FALSE(file_catalog_is_supported(".jpeg"));
}

void test_filter_sorts_and_caps() {
    const std::vector<std::string> input = {
        "/videos/zeta.AVI", "/videos/readme.txt", "/videos/Alpha.avi",
        "/videos/beta.AvI", "/videos/gamma.avi", "/videos/Delta.jpg"};
    const auto result = file_catalog_filter_sort(input, 4);
    TEST_ASSERT_EQUAL_UINT32(4, result.size());
    TEST_ASSERT_EQUAL_STRING("/videos/Alpha.avi", result[0].c_str());
    TEST_ASSERT_EQUAL_STRING("/videos/beta.AvI", result[1].c_str());
    TEST_ASSERT_EQUAL_STRING("/videos/Delta.jpg", result[2].c_str());
    TEST_ASSERT_EQUAL_STRING("/videos/gamma.avi", result[3].c_str());
}

void test_page_count() {
    FileCatalog catalog;
    catalog.setEntriesForTest({"1.avi", "2.avi", "3.avi", "4.avi",
                               "5.avi", "6.avi", "7.avi"});
    TEST_ASSERT_EQUAL_UINT32(2, catalog.pageCount(6));
}

void test_catalog_can_reverse_sort_order() {
    FileCatalog catalog;
    catalog.setEntriesForTest({"Alpha.avi", "beta.avi", "zeta.avi"});
    catalog.setSortDescending(true);
    TEST_ASSERT_EQUAL_STRING("zeta.avi", catalog.at(0).c_str());
    TEST_ASSERT_EQUAL_STRING("beta.avi", catalog.at(1).c_str());
    TEST_ASSERT_EQUAL_STRING("Alpha.avi", catalog.at(2).c_str());
    catalog.setSortDescending(false);
    TEST_ASSERT_EQUAL_STRING("Alpha.avi", catalog.at(0).c_str());
}

int main(int, char **) {
    UNITY_BEGIN();
    RUN_TEST(test_avi_extension_is_case_insensitive);
    RUN_TEST(test_hidden_avi_files_are_rejected);
    RUN_TEST(test_dotted_names_and_uppercase_extension_are_accepted);
    RUN_TEST(test_jpeg_extensions_are_typed_and_case_insensitive);
    RUN_TEST(test_hidden_and_extension_only_images_are_rejected);
    RUN_TEST(test_filter_sorts_and_caps);
    RUN_TEST(test_page_count);
    RUN_TEST(test_catalog_can_reverse_sort_order);
    return UNITY_END();
}
