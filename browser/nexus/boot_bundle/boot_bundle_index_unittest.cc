// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/boot_bundle/boot_bundle_index.h"

#include <optional>

#include "testing/gtest/include/gtest/gtest.h"
#include "url/gurl.h"

namespace nexus {
namespace {

constexpr char kIndex[] = R"({
  "format": 1,
  "buildTimeMs": 1758774728561,
  "base": "/v1/",
  "origins": ["https://app.velloc.app", "https://beta.velloc.app"],
  "files": [
    {"path": "index.html", "offset": 0, "size": 10, "type": "text/html"},
    {"path": "assets/main-abc123.js", "offset": 10, "size": 5,
     "type": "text/javascript"}
  ]
})";

constexpr char kIndexWithPhone[] = R"({
  "format": 1,
  "buildTimeMs": 1758774728561,
  "base": "/v1/",
  "origins": ["https://app.velloc.app", "https://beta.velloc.app"],
  "files": [
    {"path": "index.html", "offset": 0, "size": 10, "type": "text/html"},
    {"path": "assets/main-abc123.js", "offset": 10, "size": 5,
     "type": "text/javascript"},
    {"path": "mobile.html", "offset": 15, "size": 3, "type": "text/html"}
  ]
})";

TEST(BootBundleIndexTest, DirectoryUrlMapsToIndexHtml) {
  std::optional<BootBundleIndex> index = BootBundleIndex::Parse(kIndex, 15);
  ASSERT_TRUE(index);
  const BootBundleEntry* entry =
      index->Lookup(GURL("https://app.velloc.app/v1/?channel=beta"));
  ASSERT_TRUE(entry);
  EXPECT_EQ(entry->mime_type, "text/html");
  EXPECT_EQ(entry->size, 10u);
}

TEST(BootBundleIndexTest, ServesEveryListedOrigin) {
  std::optional<BootBundleIndex> index = BootBundleIndex::Parse(kIndex, 15);
  ASSERT_TRUE(index);
  const BootBundleEntry* entry =
      index->Lookup(GURL("https://beta.velloc.app/v1/assets/main-abc123.js"));
  ASSERT_TRUE(entry);
  EXPECT_EQ(entry->offset, 10u);
  EXPECT_EQ(index->build_time().InMillisecondsSinceUnixEpoch(),
            1758774728561);
}

TEST(BootBundleIndexTest, RejectsUrlsOutsideTheBundle) {
  std::optional<BootBundleIndex> index = BootBundleIndex::Parse(kIndex, 15);
  ASSERT_TRUE(index);
  EXPECT_FALSE(index->Lookup(GURL("http://app.velloc.app/v1/")));
  EXPECT_FALSE(index->Lookup(GURL("https://example.com/v1/")));
  EXPECT_FALSE(index->Lookup(GURL("https://app.velloc.app/v2/")));
  EXPECT_FALSE(index->Lookup(GURL("https://app.velloc.app/")));
  EXPECT_FALSE(
      index->Lookup(GURL("https://app.velloc.app/v1/assets/other-1.js")));
  EXPECT_FALSE(index->Lookup(
      GURL("https://app.velloc.app/v1/../v1/assets/missing.js")));
}

TEST(BootBundleIndexTest, BuildEntryMapsToIndexHtml) {
  std::optional<BootBundleIndex> index = BootBundleIndex::Parse(kIndex, 15);
  ASSERT_TRUE(index);
  for (const char* url : {"https://beta.velloc.app/v1/b/20250925T043208561Z/",
                          "https://beta.velloc.app/v1/b/20250925T043208561Z/"
                          "index.html"}) {
    const BootBundleEntry* entry = index->Lookup(GURL(url));
    ASSERT_TRUE(entry) << url;
    EXPECT_EQ(entry->offset, 0u) << url;
  }
  EXPECT_FALSE(index->Lookup(
      GURL("https://beta.velloc.app/v1/b/20250925T043208562Z/")));
  EXPECT_FALSE(index->Lookup(
      GURL("https://beta.velloc.app/v1/b/20250925T043208561Z/other.html")));
  EXPECT_FALSE(index->Lookup(GURL(
      "https://beta.velloc.app/v1/b/20250925T043208561Z/mobile.html/x")));
  EXPECT_FALSE(index->Lookup(GURL(
      "https://beta.velloc.app/v1/b/20250925T043208561Z/assets/main-abc123.js")));
  EXPECT_FALSE(
      index->Lookup(GURL("https://beta.velloc.app/v1/b/20250925T043208561Z")));
}

TEST(BootBundleIndexTest, BuildEntryServesThePhoneEntry) {
  std::optional<BootBundleIndex> index =
      BootBundleIndex::Parse(kIndexWithPhone, 18);
  ASSERT_TRUE(index);
  const BootBundleEntry* entry = index->LookupImmutable(
      GURL("https://beta.velloc.app/v1/b/20250925T043208561Z/mobile.html"));
  ASSERT_TRUE(entry);
  EXPECT_EQ(entry->offset, 15u);
  EXPECT_TRUE(index->Lookup(GURL("https://beta.velloc.app/v1/mobile.html")));
  EXPECT_FALSE(
      index->LookupImmutable(GURL("https://beta.velloc.app/v1/mobile.html")));
  EXPECT_FALSE(index->Lookup(
      GURL("https://beta.velloc.app/v1/b/20250925T043208562Z/mobile.html")));
  // A bundle packed without the phone entry has nothing to answer with.
  std::optional<BootBundleIndex> without = BootBundleIndex::Parse(kIndex, 15);
  ASSERT_TRUE(without);
  EXPECT_FALSE(without->Lookup(
      GURL("https://beta.velloc.app/v1/b/20250925T043208561Z/mobile.html")));
}

TEST(BootBundleIndexTest, OnlyHashedAssetsAndTheEntryAreImmutable) {
  std::optional<BootBundleIndex> index = BootBundleIndex::Parse(kIndex, 15);
  ASSERT_TRUE(index);
  EXPECT_TRUE(index->LookupImmutable(
      GURL("https://beta.velloc.app/v1/b/20250925T043208561Z/")));
  EXPECT_TRUE(index->LookupImmutable(
      GURL("https://beta.velloc.app/v1/assets/main-abc123.js")));
  EXPECT_TRUE(index->Lookup(GURL("https://beta.velloc.app/v1/")));
  EXPECT_FALSE(index->LookupImmutable(GURL("https://beta.velloc.app/v1/")));
  EXPECT_FALSE(
      index->LookupImmutable(GURL("https://beta.velloc.app/v1/index.html")));
}

TEST(BootBundleIndexTest, RejectsABuildTimeWithNoCalendarForm) {
  EXPECT_FALSE(BootBundleIndex::Parse(
      R"({"format":1,"buildTimeMs":1e20,"base":"/v1/",
          "origins":["https://app.velloc.app"],"files":[]})",
      0));
}

TEST(BootBundleIndexTest, RejectsEntriesPastTheDataFile) {
  EXPECT_FALSE(BootBundleIndex::Parse(kIndex, 14));
}

TEST(BootBundleIndexTest, RejectsMalformedIndexes) {
  EXPECT_FALSE(BootBundleIndex::Parse("not json", 15));
  EXPECT_FALSE(BootBundleIndex::Parse(R"({"format": 2})", 15));
  EXPECT_FALSE(BootBundleIndex::Parse(
      R"({"format":1,"buildTimeMs":1,"base":"v1","origins":[],"files":[]})",
      0));
  EXPECT_FALSE(BootBundleIndex::Parse(
      R"({"format":1,"buildTimeMs":1,"base":"/v1/",
          "origins":["http://app.velloc.app"],"files":[]})",
      0));
}

TEST(BootBundleIndexTest, FallbackMatchesTheExactUrlOnly) {
  std::optional<BootBundleIndex> index = BootBundleIndex::Parse(
      R"({"format":1,"buildTimeMs":1,"base":"/v1/",
          "origins":["https://app.velloc.app"],"files":[],
          "fallback":[{"url":"https://plugins.velloc.app/index.json",
                       "offset":0,"size":4,"type":"application/json"}]})",
      4);
  ASSERT_TRUE(index);
  EXPECT_FALSE(index->empty());
  EXPECT_TRUE(
      index->LookupFallback(GURL("https://plugins.velloc.app/index.json")));
  EXPECT_TRUE(
      index->LookupFallback(GURL("https://plugins.velloc.app/index.json#x")));
  EXPECT_FALSE(
      index->LookupFallback(GURL("https://plugins.velloc.app/index.json?a")));
  EXPECT_FALSE(
      index->LookupFallback(GURL("http://plugins.velloc.app/index.json")));
  EXPECT_FALSE(index->LookupFallback(GURL("https://plugins.velloc.app/x")));
  // A fallback entry never answers the cache-first path.
  EXPECT_FALSE(index->Lookup(GURL("https://plugins.velloc.app/index.json")));
}

TEST(BootBundleIndexTest, RejectsABadFallbackEntry) {
  EXPECT_FALSE(BootBundleIndex::Parse(
      R"({"format":1,"buildTimeMs":1,"base":"/v1/","origins":[],"files":[],
          "fallback":[{"url":"http://plugins.velloc.app/index.json",
                       "offset":0,"size":4,"type":"application/json"}]})",
      4));
  EXPECT_FALSE(BootBundleIndex::Parse(
      R"({"format":1,"buildTimeMs":1,"base":"/v1/","origins":[],"files":[],
          "fallback":[{"url":"https://plugins.velloc.app/index.json",
                       "offset":0,"size":5,"type":"application/json"}]})",
      4));
}

TEST(BootBundleIndexTest, EmptyFileListParsesAsEmpty) {
  std::optional<BootBundleIndex> index = BootBundleIndex::Parse(
      R"({"format":1,"buildTimeMs":1,"base":"/v1/",
          "origins":["https://app.velloc.app"],"files":[]})",
      0);
  ASSERT_TRUE(index);
  EXPECT_TRUE(index->empty());
}

}  // namespace
}  // namespace nexus
