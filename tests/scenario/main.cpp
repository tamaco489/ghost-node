#include <curl/curl.h>
#include <gtest/gtest.h>

#include <iostream>

int main(int argc, char** argv) {
  // スレッドを作る前に、1 回だけ呼ぶ
  // DOC: https://curl.se/libcurl/c/threadsafe.html
  if (const CURLcode code = curl_global_init(CURL_GLOBAL_DEFAULT);
      code != CURLE_OK) {
    std::cerr << "curl_global_init: " << curl_easy_strerror(code) << '\n';
    return 1;
  }
  ::testing::InitGoogleTest(&argc, argv);
  const int result = RUN_ALL_TESTS();
  curl_global_cleanup();
  return result;
}
