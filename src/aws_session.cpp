#include "aws_session.hpp"
#include "config.hpp"
#include "creds.hpp"
#include "log.hpp"
#include "prereq.hpp"
#include "resume.hpp"
#include "s3.hpp"
#include "sso.hpp"
#include "utils.hpp"

#include <aws/core/Aws.h>
#include <aws/core/client/ClientConfiguration.h>
#include <aws/core/config/ConfigAndCredentialsCacheManager.h>
#include <aws/core/internal/AWSHttpResourceClient.h>
#include <aws/core/utils/logging/FormattedLogSystem.h>
#include <aws/core/utils/logging/LogLevel.h>
#include <aws/core/utils/memory/AWSMemory.h>
#include <aws/core/utils/memory/stl/AWSAllocator.h>
#include <aws/core/utils/memory/stl/AWSString.h>
#include <aws/s3/S3ClientConfiguration.h>
#include <aws/s3/model/BucketLocationConstraint.h>
#include <aws/s3/model/GetBucketLocationRequest.h>
#include <aws/sts/STSClient.h>
#include <aws/sts/model/GetCallerIdentityRequest.h>

#include <fmt/format.h>

#include <cassert>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace s3cmd {

namespace {

std::shared_mutex aws_lifecycle_mtx;
Aws::SDKOptions aws_options;
std::thread::id aws_init_thread_id{};
bool aws_initialized{};
bool imds_enabled{};

thread_local bool suppress_presign_logging{};

std::mutex client_mutex;
using ClientKey = std::pair<std::string, std::string>; // (profile, region)
std::map<ClientKey, std::shared_ptr<ClientEntry>> clients;
std::mutex sso_login_mutex;

// Factory function for creating a new S3Client.
// Credentials (whether SSO token has expired) are checked later.
std::shared_ptr<ClientEntry> make_client(const Aws::S3::S3ClientConfiguration& configuration,
                                         const RemotePath& path)
{
    auto credentials_configuration = configuration;
    credentials_configuration.credentialProviderConfig.profile = path.profile;
    credentials_configuration.credentialProviderConfig.region = configuration.region;
    auto credentials = Aws::MakeShared<CredentialsProviderChain>("s3cmd", credentials_configuration);

    const auto profile = Aws::Config::GetCachedConfigProfile(path.profile);
    const bool uses_sso = profile.IsSsoSessionSet() || !profile.GetSsoStartUrl().empty();
    return std::make_shared<ClientEntry>(
        credentials,
        Aws::MakeShared<Aws::S3::S3Client>(/*allocationTag*/ "s3cmd", credentials, nullptr,
                                           configuration),
        uses_sso);
}

} // namespace

AwsLease::AwsLease() : lock_(aws_lifecycle_mtx)
{
    if (!aws_initialized)
        throw std::runtime_error("AWS SDK is not initialized");
}

QuietSigning::QuietSigning() noexcept
{
    suppress_presign_logging = true;
}

QuietSigning::~QuietSigning() noexcept
{
    suppress_presign_logging = false;
}

void initialize_session()
{
    std::unique_lock lock(aws_lifecycle_mtx);
    if (!aws_initialized)
    {
        class AwsLogSystem final : public Aws::Utils::Logging::FormattedLogSystem
        {
        public:
            using FormattedLogSystem::FormattedLogSystem;
            void Flush() override {}

            static Aws::Utils::Logging::LogLevel parse_log_level(std::string_view value)
            {
                using enum Aws::Utils::Logging::LogLevel;
                if (value == "Off")   return Off;
                if (value == "Fatal") return Fatal;
                if (value == "Error") return Error;
                if (value == "Warn")  return Warn;
                if (value == "Debug") return Debug;
                if (value == "Trace") return Trace;
                return Info;
            }

        private:
            void ProcessFormattedStatement(Aws::String&& statement) override
            {
                if (suppress_presign_logging)
                    return;
                statement.pop_back(); // FormattedLogSystem always appends a newline
                s3cmd::log("{}", statement);
            }
        };

        aws_options.loggingOptions.logLevel = AwsLogSystem::parse_log_level(aws_log_level());
        imds_enabled = is_imds_enabled();
        aws_options.loggingOptions.logger_create_fn = [] {
            return Aws::MakeShared<AwsLogSystem>("s3cmd", aws_options.loggingOptions.logLevel);
        };
        Aws::InitAPI(aws_options);
        if (!imds_enabled)
        {
            // SDK SSO token and container providers construct default configurations internally.
            // Configure their shared metadata client before any providers or worker threads exist.
            Aws::Internal::CleanupEC2MetadataClient();
            Aws::Client::ClientConfiguration::CredentialProviderConfiguration config{};
            config.imdsConfig.disableImds = true;
            Aws::Internal::InitEC2MetadataClient(config);
        }
        aws_init_thread_id = std::this_thread::get_id();
        aws_initialized = true;
        prune_resume_records();
    }
    else
    {
        assert(aws_init_thread_id == std::this_thread::get_id());
    }
}

void shutdown_session(void (*on_reset)())
{
    log("[s3cmd] Shutdown called");

    std::unique_lock lock(aws_lifecycle_mtx);
    if (on_reset)
        on_reset();
    if (!aws_initialized)
        return;

    const auto same_thread = aws_init_thread_id == std::this_thread::get_id();
    assert(same_thread);
    if (!same_thread)
        return;

    {
        std::scoped_lock clients_lock(client_mutex);
        clients.clear();
    }
    Aws::ShutdownAPI(aws_options);
    aws_initialized = false;
    aws_init_thread_id = std::thread::id{};
}

std::shared_ptr<ClientEntry> get_client_entry(const RemotePath& path,
                                              std::string_view region_override)
{
    Aws::S3::S3ClientConfiguration configuration(path.profile.c_str(), !imds_enabled);
    // S3 region redirects can omit Location. Keep their status and headers visible to the SDK.
    configuration.followRedirects = Aws::Client::FollowRedirectsPolicy::NEVER;
    configuration.enableHttpClientTrace =
        aws_options.loggingOptions.logLevel == Aws::Utils::Logging::LogLevel::Trace;
    if (!region_override.empty())
    {
        configuration.region = region_override;
    }
    else if (!path.bucket.empty())
    {
        // Get region for the client from the 'active' bucket's region
        const auto region = ProfileConfig(path.profile).bucket_region(path.bucket);
        if (!region.empty())
            configuration.region = region;
    }

    // Clients are cached and keyed by (profile, region)
    const ClientKey key{path.profile, configuration.region};

    auto entry = [&] {
        std::scoped_lock lock(client_mutex);
        if (const auto found = clients.find(key); found != clients.end())
            return found->second;
        return std::shared_ptr<ClientEntry>{};
    }();

    if (!entry)
    {
        auto candidate = make_client(configuration, path);

        std::scoped_lock lock(client_mutex);
        entry = clients.try_emplace(key, std::move(candidate)).first->second;
    }

    if (entry->uses_sso && entry->credentials->GetAWSCredentials().IsExpiredOrEmpty())
    {
        std::scoped_lock login_lock(sso_login_mutex);

        // Use a fresh provider to pick up a token cached by another client or AWS CLI.
        entry = make_client(configuration, path);
        if (entry->credentials->GetAWSCredentials().IsExpiredOrEmpty())
        {
            const auto profile = Aws::Config::GetCachedConfigProfile(path.profile);
            if (!profile.IsSsoSessionSet())
            {
                const auto message = fmt::format(
                    "AWS SSO profile '{}' uses legacy configuration. Built-in login needs a "
                    "sso_session entry that points to an [sso-session] section.\n\n"
                    "To update this profile, run:\naws configure sso --profile \"{}\"\n"
                    "When prompted, enter an SSO session name. Then retry the operation.\n\n"
                    "To keep the legacy configuration, sign in with AWS CLI instead:\n"
                    "aws sso login --profile \"{}\"\nThen retry the operation.",
                    path.profile, path.profile, path.profile);
                auto* host = current_host();
                assert(host);
                host->notify_message_box(PluginHost::message_box_type::msg_ok, title,
                                         to_utf16(message).c_str());
                throw SsoLoginFailed(message);
            }
            auto* host = current_host();
            assert(host);
            perform_sso_login(*host, profile, prefer_sso_device_code());

            entry = make_client(configuration, path);
            if (entry->credentials->GetAWSCredentials().IsExpiredOrEmpty())
            {
                throw SsoLoginFailed(fmt::format(
                    "AWS SSO login for profile '{}' did not produce credentials", path.profile));
            }
        }
        std::scoped_lock lock(client_mutex);
        clients.insert_or_assign(key, entry);
    }
    return entry;
}

std::shared_ptr<Aws::S3::S3Client> get_client(const RemotePath& path,
                                              std::string_view region_override)
{
    return get_client_entry(path, region_override)->client;
}

std::string default_profile_region(const std::string& profile)
{
    AwsLease lease;
    return Aws::S3::S3ClientConfiguration{profile.c_str(), !imds_enabled}.region;
}

std::string lookup_account_id(const std::string& profile, std::string_view region)
{
    AwsLease lease;
    const auto entry = get_client_entry({profile, {}, {}}, region);
    Aws::STS::STSClientConfiguration configuration(profile.c_str(), !imds_enabled);
    configuration.region = region;
    configuration.enableHttpClientTrace =
        aws_options.loggingOptions.logLevel == Aws::Utils::Logging::LogLevel::Trace;
    Aws::STS::STSClient client(entry->credentials, nullptr, configuration);
    const auto outcome = client.GetCallerIdentity(Aws::STS::Model::GetCallerIdentityRequest{});
    if (!outcome.IsSuccess())
    {
        throw std::runtime_error(fmt::format("Cannot obtain the AWS account ID: {}",
                                             outcome.GetError().GetMessage()));
    }
    const auto account = outcome.GetResult().GetAccount();
    if (account.size() != 12 || account.find_first_not_of("0123456789") != account.npos)
        throw std::runtime_error("AWS returned an invalid account ID.");
    return account;
}

std::string discover_bucket_region(const std::string& profile, const std::string& bucket)
{
    AwsLease lease;
    auto client = get_client({profile, {}, {}});
    Aws::S3::Model::GetBucketLocationRequest request;
    request.SetBucket(bucket);
    log("[s3cmd] operation=GetBucketLocation profile={} bucket={}", profile, bucket);
    const auto outcome = client->GetBucketLocation(request);
    if (!outcome.IsSuccess())
        return {};

    const auto location = outcome.GetResult().GetLocationConstraint();
    std::string region;
    if (location == Aws::S3::Model::BucketLocationConstraint::NOT_SET)
        region = "us-east-1";
    else if (location == Aws::S3::Model::BucketLocationConstraint::EU)
        region = "eu-west-1";
    else
        region = Aws::S3::Model::BucketLocationConstraintMapper::
            GetNameForBucketLocationConstraint(location);
    ProfileConfig(profile).cache_bucket_region(bucket, region);
    return region;
}

} // namespace s3cmd
