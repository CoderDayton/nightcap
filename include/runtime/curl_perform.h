#ifndef MOCKTAIL_RUNTIME_CURL_PERFORM_H_
#define MOCKTAIL_RUNTIME_CURL_PERFORM_H_

#include <curl/curl.h>

#include <atomic>

namespace mocktail::runtime {

// curl_easy_perform that ends with CURLE_ABORTED_BY_CALLBACK soon after cancel
// is set. curl's own progress callback does not run while connecting.
CURLcode PerformCurl(CURL* curl, const std::atomic<bool>* cancel);

}  // namespace mocktail::runtime

#endif  // MOCKTAIL_RUNTIME_CURL_PERFORM_H_
