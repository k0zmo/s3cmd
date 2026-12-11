#pragma once

#include "core.hpp"

#include <aws/core/auth/AWSCredentialsProvider.h>
#include <aws/s3/S3Client.h>

#include <memory>
#include <shared_mutex>
#include <string>
#include <string_view>

namespace s3cmd {

struct ClientEntry
{
    std::shared_ptr<Aws::Auth::AWSCredentialsProvider> credentials;
    std::shared_ptr<Aws::S3::S3Client> client;
    bool uses_sso{};
};

// AwsLease has two jobs:
// 1. Verify the SDK is initialized.
// 2. Hold a shared lifecycle lock for the entire AWS operation.
// Multiple operations can hold it concurrently, but shutdown() needs the
// exclusive lock. This way shutdown() will wait for any outstanding S3 operation
// without a need to keep track of them.
class AwsLease
{
public:
    AwsLease();
    AwsLease(const AwsLease&) = delete;
    AwsLease& operator=(const AwsLease&) = delete;

private:
    std::shared_lock<std::shared_mutex> lock_;
};

// Suppresses AWS SDK logging on the current thread while generating presigned URLs.
class QuietSigning
{
public:
    QuietSigning() noexcept;
    ~QuietSigning() noexcept;
    QuietSigning(const QuietSigning&) = delete;
    QuietSigning& operator=(const QuietSigning&) = delete;
};

void initialize_session();
void shutdown_session(void (*on_reset)());

std::shared_ptr<ClientEntry> get_client_entry(const RemotePath& path,
                                              std::string_view region_override = {});
std::shared_ptr<Aws::S3::S3Client> get_client(const RemotePath& path,
                                              std::string_view region_override = {});

std::string default_profile_region(const std::string& profile);
std::string lookup_account_id(const std::string& profile, std::string_view region);

} // namespace s3cmd
