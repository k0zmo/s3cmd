#include "bucket_creation.hpp"

#include <catch2/catch_test_macros.hpp>

#include <stdexcept>
#include <string>

TEST_CASE("bucket creation validates global names and editable region codes", "[unit]")
{
    s3cmd::BucketCreationOptions options{{}, "future-region-1", false, {}};
    for (const auto* name : {"my-bucket", "abc", "bucket.with.dots", "123"})
    {
        CHECK(s3cmd::validate_bucket_name(name, options).empty());
        CHECK(s3cmd::build_bucket_name(name, options) == name);
    }
    CHECK(s3cmd::validate_bucket_name(std::string(63, 'a'), options).empty());
    for (const auto* name : {"", "ab", "Invalid_Name", "-bucket", "bucket-", "two..dots",
                             "192.168.1.1", "xn--bucket", "sthree-bucket", "amzn-s3-demo-bucket",
                             "bucket-s3alias", "bucket--ol-s3", "bucket.mrap", "bucket--x-s3",
                             "bucket--table-s3", "bucket--vector-s3", "bucket-an"})
    {
        INFO(name);
        CHECK_FALSE(s3cmd::validate_bucket_name(name, options).empty());
    }
    CHECK_FALSE(s3cmd::validate_bucket_name(std::string(64, 'a'), options).empty());
    for (const auto* region : {"", "EU-CENTRAL-1", "eu_central_1", "eu-central-1/"})
    {
        options.region = region;
        CHECK_FALSE(s3cmd::validate_bucket_name("my-bucket", options).empty());
    }
}

TEST_CASE("account regional bucket validation uses the complete generated name", "[unit]")
{
    s3cmd::BucketCreationOptions options{{}, "eu-central-1", true, "123456789012"};
    CHECK(s3cmd::build_bucket_name("my-bucket", options) ==
          "my-bucket-123456789012-eu-central-1-an");
    CHECK(s3cmd::validate_bucket_name("my-bucket", options).empty());
    const auto suffix_size = s3cmd::build_bucket_name("", options).size();
    CHECK(s3cmd::validate_bucket_name(std::string(63 - suffix_size, 'a'), options).empty());
    CHECK_FALSE(s3cmd::validate_bucket_name(std::string(64 - suffix_size, 'a'), options).empty());
    CHECK_FALSE(s3cmd::validate_bucket_name("", options).empty());
    for (const auto* account : {"", "123", "12345678901a"})
    {
        options.account_id = account;
        CHECK_FALSE(s3cmd::validate_bucket_name("my-bucket", options).empty());
    }
    options.account_id = "123456789012";
    for (const auto* region : {"me-south-1", "me-central-1"})
    {
        options.region = region;
        CHECK_FALSE(s3cmd::validate_bucket_name("my-bucket", options).empty());
    }
}

TEST_CASE("BucketCreationController tracks lookup errors and retries on region change", "[unit]")
{
    int lookups{};
    s3cmd::BucketCreationController controller("my-bucket", "eu-central-1",
                                               [&](std::string_view region) -> std::string {
                                                   ++lookups;
                                                   if (region == "eu-central-1")
                                                       throw std::runtime_error("STS unavailable");
                                                   return "123456789012";
                                               });

    auto state = controller.update("my-bucket", "eu-central-1", false);
    CHECK(state.valid);
    CHECK_FALSE(controller.needs_account_lookup());

    state = controller.update("my-bucket", "eu-central-1", true);
    CHECK_FALSE(state.valid);
    CHECK(state.preview == "Account ID unavailable");
    REQUIRE(controller.needs_account_lookup());

    controller.lookup_account();
    CHECK(lookups == 1);
    state = controller.update("my-bucket", "eu-central-1", true);
    CHECK(state.error == "STS unavailable");
    CHECK_FALSE(state.valid);

    // Changing the region clears the stale lookup error and allows a retry.
    state = controller.update("my-bucket", "us-west-2", true);
    CHECK(state.error != "STS unavailable");
    REQUIRE(controller.needs_account_lookup());
    controller.lookup_account();
    CHECK(lookups == 2);
    CHECK_FALSE(controller.needs_account_lookup());

    state = controller.update("my-bucket", "us-west-2", true);
    CHECK(state.valid);
    CHECK(state.preview == "my-bucket-123456789012-us-west-2-an");
    CHECK(controller.options().bucket_name == "my-bucket-123456789012-us-west-2-an");
}
