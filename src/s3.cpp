#include "s3.hpp"
#include "aws_session.hpp"
#include "config.hpp"
#include "core.hpp"
#include "fsplugin.h"
#include "listing.hpp"
#include "log.hpp"
#include "prereq.hpp"
#include "properties.hpp"
#include "utils.hpp"

#ifdef _WIN32
#  include "win32/bucket_creation_dialog.hpp"
#  include "win32/properties_dialog.hpp"
#else
#  include "doublecmd/bucket_creation_dialog.hpp"
#  include "doublecmd/properties_dialog.hpp"
#endif

#include <aws/core/http/HttpRequest.h>
#include <aws/core/http/HttpResponse.h>
#include <aws/core/utils/DateTime.h>
#include <aws/core/utils/memory/AWSMemory.h>
#include <aws/core/utils/memory/stl/AWSStringStream.h>
#include <aws/s3/S3Client.h>
#include <aws/s3/model/BucketLocationConstraint.h>
#include <aws/s3/model/CreateBucketConfiguration.h>
#include <aws/s3/model/CreateBucketRequest.h>
#include <aws/s3/model/DeleteBucketRequest.h>
#include <aws/s3/model/DeleteObjectRequest.h>
#include <aws/s3/model/GetBucketTaggingRequest.h>
#include <aws/s3/model/GetObjectTaggingRequest.h>
#include <aws/s3/model/HeadBucketRequest.h>
#include <aws/s3/model/HeadObjectRequest.h>
#include <aws/s3/model/ListObjectsV2Request.h>
#include <aws/s3/model/ObjectStorageClass.h>
#include <aws/s3/model/PutObjectRequest.h>

#include <fmt/xchar.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <exception>
#include <iterator>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace s3cmd {

namespace {

bool register_existing_bucket(const RemotePath& path)
{
    const ProfileConfig profile(path.profile);
    if (profile.has_discovered_buckets() || profile.registered_buckets().contains(path.bucket))
        return false;

    auto region = discover_bucket_region(path.profile, path.bucket);
    if (region.empty())
    {
        region = default_profile_region(path.profile);
        auto* host = current_host();
        if (host && host->is_notify_message_box_available())
        {
            auto value = to_utf16(region);
            value.resize(64);
            if (!host->notify_message_box_result(
                    PluginHost::message_box_type::other, u"Register S3 bucket",
                    fmt::format(u"Region for AWS profile '{}':", to_utf16(path.profile)).c_str(),
                    value))
            {
                return false;
            }
            region = to_utf8(value.data());
        }
        if (region.empty())
            return false;
    }
    log_operation("RegisterBucket", path);
    return profile.register_bucket(path.bucket, region);
}

void load_head_metadata(Aws::S3::S3Client& client, const RemotePath& path,
                        S3Properties& properties, const std::atomic<bool>& cancelled)
{
    Aws::S3::Model::HeadObjectRequest request;
    request.SetBucket(path.bucket);
    request.SetKey(path.key);
    request.SetChecksumMode(Aws::S3::Model::ChecksumMode::ENABLED);
    request.SetContinueRequestHandler(
        [&cancelled](const Aws::Http::HttpRequest*) { return !cancelled.load(); });
    log_operation("HeadObject", path);

    const auto outcome = client.HeadObject(request);
    if (!outcome.IsSuccess())
        return;

    const auto& result = outcome.GetResult();
    auto append = [&](std::string_view label, std::string_view value) {
        if (!value.empty())
            properties.details += fmt::format("\r\n{}: {}", label, value);
    };

    // HTTP & delivery headers
    append("Content-Type", result.GetContentType());
    append("Content-Encoding", result.GetContentEncoding());
    append("Content-Disposition", result.GetContentDisposition());
    append("Cache-Control", result.GetCacheControl());
    append("Content-Language", result.GetContentLanguage());
    append("Expires", result.GetExpiresString());
    append("Website redirect", result.GetWebsiteRedirectLocation());

    // Encryption
    if (result.GetServerSideEncryption() != Aws::S3::Model::ServerSideEncryption::NOT_SET)
    {
        append("Encryption",
               Aws::S3::Model::ServerSideEncryptionMapper::GetNameForServerSideEncryption(
                   result.GetServerSideEncryption()));
    }
    append("KMS key", result.GetSSEKMSKeyId());
    if (result.GetBucketKeyEnabled())
        append("Bucket key", "enabled");
    append("SSE-C algorithm", result.GetSSECustomerAlgorithm());

    // Checksums
    const std::string checksum_suffix =
        result.GetChecksumType() != Aws::S3::Model::ChecksumType::NOT_SET
            ? fmt::format(" ({})",
                          Aws::S3::Model::ChecksumTypeMapper::GetNameForChecksumType(
                              result.GetChecksumType()))
            : std::string{};
    auto append_checksum = [&](std::string_view algorithm, const Aws::String& value) {
        if (!value.empty())
        {
            properties.details +=
                fmt::format("\r\nChecksum ({}): {}{}", algorithm, value, checksum_suffix);
        }
    };
    append_checksum("CRC32", result.GetChecksumCRC32());
    append_checksum("CRC32C", result.GetChecksumCRC32C());
    append_checksum("CRC64NVME", result.GetChecksumCRC64NVME());
    append_checksum("SHA1", result.GetChecksumSHA1());
    append_checksum("SHA256", result.GetChecksumSHA256());

    // Versioning, archival & lifecycle
    append("Version ID", result.GetVersionId());
    append("Restore", result.GetRestore());
    if (result.GetArchiveStatus() != Aws::S3::Model::ArchiveStatus::NOT_SET)
    {
        append("Archive status", Aws::S3::Model::ArchiveStatusMapper::GetNameForArchiveStatus(
                                     result.GetArchiveStatus()));
    }
    append("Expiration", result.GetExpiration());

    // Replication & object lock
    if (result.GetReplicationStatus() != Aws::S3::Model::ReplicationStatus::NOT_SET)
    {
        append("Replication", Aws::S3::Model::ReplicationStatusMapper::GetNameForReplicationStatus(
                                  result.GetReplicationStatus()));
    }
    if (result.GetObjectLockMode() != Aws::S3::Model::ObjectLockMode::NOT_SET)
    {
        std::string lock = Aws::S3::Model::ObjectLockModeMapper::GetNameForObjectLockMode(
            result.GetObjectLockMode());
        if (result.GetObjectLockRetainUntilDate().Millis() != 0)
        {
            lock += fmt::format(
                " until {}",
                result.GetObjectLockRetainUntilDate().ToGmtString(Aws::Utils::DateFormat::ISO_8601));
        }
        append("Object lock", lock);
    }
    if (result.GetObjectLockLegalHoldStatus() != Aws::S3::Model::ObjectLockLegalHoldStatus::NOT_SET)
    {
        append("Legal hold",
               Aws::S3::Model::ObjectLockLegalHoldStatusMapper::GetNameForObjectLockLegalHoldStatus(
                   result.GetObjectLockLegalHoldStatus()));
    }

    // Custom user metadata (x-amz-meta-*)
    for (const auto& [key, value] : result.GetMetadata())
        properties.details += fmt::format("\r\nMetadata {}: {}", key, value);
}

S3Properties load_tags(Aws::S3::S3Client& client, const RemotePath& path, S3Properties properties,
                       const std::atomic<bool>& cancelled)
{
    const auto continue_request = [&cancelled](const Aws::Http::HttpRequest*) {
        return !cancelled.load();
    };
    const auto read_tags = [&properties](const auto& outcome) {
        if (outcome.IsSuccess())
        {
            for (const auto& tag : outcome.GetResult().GetTagSet())
                properties.tags.emplace_back(tag.GetKey(), tag.GetValue());
            properties.tag_status = properties.tags.empty() ? "No tags." : "";
        }
        else if (outcome.GetError().GetExceptionName() == "NoSuchTagSet")
        {
            properties.tag_status = "No tags.";
        }
        else
        {
            properties.tag_status =
                fmt::format("Tags unavailable: {}", outcome.GetError().GetMessage());
        }
    };
    if (properties.kind == PropertiesKind::bucket)
    {
        Aws::S3::Model::GetBucketTaggingRequest request;
        request.SetBucket(path.bucket);
        request.SetContinueRequestHandler(continue_request);
        read_tags(client.GetBucketTagging(request));
    }
    else
    {
        Aws::S3::Model::GetObjectTaggingRequest request;
        request.SetBucket(path.bucket);
        request.SetKey(path.key);
        request.SetContinueRequestHandler(continue_request);
        read_tags(client.GetObjectTagging(request));
    }
    return properties;
}

bool show_properties(HWND owner, const char16_t* remote_name)
{
    std::optional<AwsLease> lease;
    const auto path = RemotePath::make(remote_name);
    const auto cached = cached_object_metadata(path);
    // Fill initial properties
    S3Properties properties;
    properties.kind = path.key.empty() ? PropertiesKind::bucket
                      : !cached        ? PropertiesKind::prefix
                                       : PropertiesKind::object;
    const auto key = properties.kind == PropertiesKind::prefix ? path.directory_prefix() : path.key;
    properties.address = fmt::format("s3://{}/{}", path.bucket, key);
    const ProfileConfig profile_config(path.profile);
    const bool registered_bucket = properties.kind == PropertiesKind::bucket &&
                                   !profile_config.has_discovered_buckets() &&
                                   profile_config.registered_buckets().contains(path.bucket);
    properties.region = profile_config.bucket_region(path.bucket);
    if (properties.kind == PropertiesKind::prefix)
    {
        properties.details = "Folder (S3 prefix)";
        properties.tag_status.clear();
    }
    else if (properties.kind == PropertiesKind::object)
    {
        const auto storage = Aws::S3::Model::ObjectStorageClassMapper::GetNameForObjectStorageClass(
            cached->storage_class);
        properties.details = fmt::format(
            "Size: {} bytes\r\nModified: {}\r\nStorage class: {}\r\nETag: {}", cached->size,
            cached->modified.ToGmtString(Aws::Utils::DateFormat::ISO_8601), storage, cached->etag);
    }
    else
    {
        properties.details = registered_bucket ? "S3 bucket (locally registered)" : "S3 bucket";
    }

    bool unregistered{};
    PropertiesDialog::UnregisterFn unregister;
    if (registered_bucket)
    {
        unregister = [&] {
            if (!ProfileConfig(path.profile).unregister_bucket(path.bucket))
                throw std::runtime_error("Cannot remove the local bucket registration.");
            unregistered = true;
        };
    }

    std::shared_ptr<ClientEntry> entry;
    PropertiesDialog dialog(
        std::move(properties),
        // Prepare
        [&](S3Properties& props) {
            if (props.kind == PropertiesKind::prefix)
                return;
            if (props.region.empty())
                props.region = discover_bucket_region(path.profile, path.bucket);
            lease.emplace();
            entry = get_client_entry(path, props.region);
        },
        // Load
        [&](S3Properties props, const std::atomic<bool>& cancelled) {
            if (props.kind == PropertiesKind::prefix || cancelled)
                return props;
            if (props.kind == PropertiesKind::object)
                load_head_metadata(*entry->client, path, props, cancelled);
            if (cancelled)
                return props;
            return load_tags(*entry->client, path, std::move(props), cancelled);
        },
        // Presign
        [&](unsigned seconds) {
            // The SDK logs signing material at Debug/Trace. Suppress it only on this thread.
            QuietSigning quiet;
            if (entry->credentials->GetAWSCredentials().IsEmpty())
            {
                throw std::runtime_error(
                    "AWS credentials unavailable. Sign in and reopen Properties.");
            }
            const auto url = entry->client->GeneratePresignedUrl(
                path.bucket, path.key, Aws::Http::HttpMethod::HTTP_GET, seconds);
            if (url.empty())
                throw std::runtime_error("Cannot generate a download link.");
            return url;
        },
        std::move(unregister));
    dialog.show(owner);
    return unregistered;
}

} // namespace

void reset_config()
{
    reset_runtime_config();
    clear_object_metadata();
}

int initialize(int number, tProgressProcW progress, tLogProcW log, tRequestProcW request)
{
    s3cmd::log("[s3cmd] Initialize called, plugin={}", number);
    initialize_session();
    set_current_host(number, progress, log, request);
    return 0;
}

void shutdown()
{
    shutdown_session(reset_config);
}

int execute_file(char16_t* remote_name, const char16_t* verb, HWND owner)
try
{
    if (!remote_name || !verb)
        return FS_EXEC_ERROR;

    if (caseicmp(verb, u"open") == 0)
    {
        const auto path = RemotePathView::make(remote_name);
        if (!path.profile.empty() && path.bucket == add_existing_bucket_entry && path.key.empty())
        {
            auto* host = current_host();
            if (!host || !host->is_notify_message_box_available())
                return FS_EXEC_ERROR;

            std::u16string name(64, u'\0');
            if (!host->notify_message_box_result(PluginHost::message_box_type::other,
                                                 u"Add existing bucket",
                                                 u"Existing S3 bucket name:", name))
            {
                return FS_EXEC_ERROR;
            }

            const std::u16string_view bucket(name.c_str());
            if (bucket.empty() || bucket == u"." || bucket == u".." ||
                bucket.find_first_of(u"\\/") != bucket.npos)
            {
                return FS_EXEC_ERROR;
            }

            if (!register_existing_bucket({to_utf8(path.profile), to_utf8(bucket), {}}))
                return FS_EXEC_ERROR;

            // FS_EXEC_OK does not refresh after "open". Redirect to the profile listing.
            remote_name[path.profile.data() + path.profile.size() - remote_name] = u'\0';
            return FS_EXEC_SYMLINK;
        }
        if (path.profile.empty() || path.bucket.empty() || path.key.empty())
            return FS_EXEC_OK;
        return FS_EXEC_YOURSELF;
    }
    else if (caseicmp(verb, u"properties") == 0)
    {
        const auto path = RemotePathView::make(remote_name);
        if (!path.profile.empty() && !path.bucket.empty() &&
            !(path.bucket == add_existing_bucket_entry && path.key.empty()))
        {
            if (show_properties(owner, remote_name))
            {
#ifdef _WIN32
                if (owner)
                {
                    // Hack for total commander to refresh the list view
                    wchar_t class_name[32]{};
                    if (GetClassNameW(owner, class_name, static_cast<int>(std::size(class_name))) > 0 &&
                        std::wstring_view{class_name} == L"TTOTAL_CMD")
                    {
                        // Total Commander's internal message for invoking any built-in cm_* command
                        constexpr UINT wm_tc_command = WM_USER + 51;
                        // "cm_RereadSource=540;Reread source" from TOTALCMD.INC file
                        constexpr WPARAM cm_reread_source = 540;
                        PostMessageW(owner, wm_tc_command, cm_reread_source, 0);
                        return FS_EXEC_OK;
                    }
                }
#endif
                remote_name[path.profile.data() + path.profile.size() - remote_name] = u'\0';
                return FS_EXEC_SYMLINK;
            }
        }
        return FS_EXEC_OK;
    }
    else if (ncaseicmp(verb, u"quote ", 6) == 0 ||
             ncaseicmp(verb, u"chmod ", 6) == 0 || ncaseicmp(verb, u"mode ", 5) == 0)
    {
        return FS_EXEC_YOURSELF;
    }
    else
    {
        log("Unknown verb to execute file: {} for file: {}", to_utf8(verb), to_utf8(remote_name));
    }
    return FS_EXEC_ERROR;
}
catch (const std::exception& error)
{
    log_unexpected("FsExecuteFileW", error);
    return FS_EXEC_ERROR;
}

bool delete_file(const char16_t* remote_name)
try
{
    const auto path = RemotePath::make(remote_name);
    if (is_delete_listing_suppressed() || path.profile.empty() || path.bucket.empty() ||
        path.key.empty())
    {
        return false;
    }

    log_operation("DeleteObject", path);

    AwsLease lease;
    auto client = get_client(path);
    Aws::S3::Model::DeleteObjectRequest request;
    request.SetBucket(path.bucket);
    request.SetKey(path.key);
    const auto outcome = client->DeleteObject(request);
    if (!outcome.IsSuccess())
        log_aws_error("DeleteObject", outcome.GetError());
    return outcome.IsSuccess();
}
catch (const std::exception& error)
{
    log_unexpected("FsDeleteFileW", error);
    return false;
}

bool make_directory(const char16_t* remote_name)
try
{
    const auto path = RemotePath::make(remote_name);
    if (path.profile.empty() || path.bucket.empty())
        return false;

    if (path.key.empty())
    {
        // Create a new bucket
        const auto region = default_profile_region(path.profile);
        BucketCreationDialog dialog(path.bucket, region, [&](std::string_view lookup_region) {
            return lookup_account_id(path.profile, lookup_region);
        });

        const auto options = dialog.show();
        if (!options)
            return false;

        try
        {
            const RemotePath new_path{path.profile, options->bucket_name, {}}; // used only for logging
            const ProfileConfig profile(path.profile);
            if (!profile.bucket_region(options->bucket_name).empty())
                return false;
            log_operation("CreateBucket", new_path);
            AwsLease lease;
            auto client = get_client({path.profile, {}, {}}, options->region);
            if (!options->account_regional && options->region == "us-east-1")
            {
                // S3 has a legacy exception: in us-east-1, calling CreateBucket for a bucket you
                // already own can return success and reset its ACLs, instead of reporting that it
                // exists.
                Aws::S3::Model::HeadBucketRequest head;
                head.SetBucket(options->bucket_name);
                log_operation("HeadBucket", new_path);
                const auto existing = client->HeadBucket(head);
                if (existing.IsSuccess() ||
                    existing.GetError().GetResponseCode() == Aws::Http::HttpResponseCode::MOVED_PERMANENTLY)
                {
                    log_error("CreateBucket", "Bucket already exists");
                    return false;
                }
                if (existing.GetError().GetResponseCode() != Aws::Http::HttpResponseCode::NOT_FOUND)
                {
                    log_aws_error("HeadBucket before creation", existing.GetError());
                    return false;
                }
            }
            // Account regional creation always rejects an existing bucket, including in us-east-1.
            Aws::S3::Model::CreateBucketRequest request;
            request.SetBucket(options->bucket_name);
            if (options->account_regional)
                request.SetAdditionalCustomHeaderValue("x-amz-bucket-namespace", "account-regional");
            if (options->region != "us-east-1")
            {
                Aws::S3::Model::CreateBucketConfiguration location;
                location.SetLocationConstraint(
                    Aws::S3::Model::BucketLocationConstraintMapper::GetBucketLocationConstraintForName(options->region));
                request.SetCreateBucketConfiguration(std::move(location));
            }
            const auto outcome = client->CreateBucket(request);
            if (!outcome.IsSuccess())
            {
                log_aws_error("CreateBucket", outcome.GetError());
                return false;
            }
            if (!profile.register_bucket(options->bucket_name, options->region))
            {
                log_error("CreateBucket", "Bucket was created in AWS, but local registration could not be saved");
                return false;
            }
            return true;
        }
        catch (const std::exception& error)
        {
            log_unexpected("CreateBucket", error);
            return false;
        }
    }
    else
    {
        // Create a S3 "marker" (directory)
        const RemotePath marker{path.profile, path.bucket, path.directory_prefix()};
        log_operation("PutObject", marker);

        AwsLease lease;
        auto client = get_client(path);
        Aws::S3::Model::PutObjectRequest request;
        request.SetBucket(path.bucket);
        request.SetKey(path.directory_prefix());
        request.SetBody(Aws::MakeShared<Aws::StringStream>("s3cmd"));
        request.SetContentLength(0);
        const auto outcome = client->PutObject(request);
        if (!outcome.IsSuccess())
            log_aws_error("PutObject directory marker", outcome.GetError());
        return outcome.IsSuccess();
    }
}
catch (const std::exception& error)
{
    log_unexpected("FsMkDirW", error);
    return false;
}

bool remove_directory(const char16_t* remote_name)
try
{
    const auto path = RemotePath::make(remote_name);
    if (path.profile.empty() || path.bucket.empty())
        return false;

    if (path.key.empty())
    {
        log_operation("DeleteBucket", path);

        // S3 refuses nonempty buckets, including object versions and delete markers.
        AwsLease lease;
        auto client = get_client(path);
        Aws::S3::Model::DeleteBucketRequest request;
        request.SetBucket(path.bucket);
        const auto outcome = client->DeleteBucket(request);
        if (!outcome.IsSuccess())
        {
            log_aws_error("DeleteBucket", outcome.GetError());
            return false;
        }
        if (!ProfileConfig(path.profile).forget_bucket(path.bucket))
        {
            log_error("DeleteBucket", "Bucket was deleted in AWS, but local registration could not be removed");
            return false;
        }
        return true;
    }

    if (is_delete_listing_suppressed())
        return false;

    const auto prefix = path.directory_prefix();

    AwsLease lease;
    auto client = get_client(path);
    Aws::S3::Model::ListObjectsV2Request list;
    list.SetBucket(path.bucket);
    list.SetPrefix(prefix);
    list.SetMaxKeys(2);
    log_operation("ListObjectsV2", {path.profile, path.bucket, prefix});
    const auto listed = client->ListObjectsV2(list);
    if (!listed.IsSuccess())
    {
        log_aws_error("ListObjectsV2", listed.GetError());
        return false;
    }

    bool marker_exists = false;
    for (const auto& object : listed.GetResult().GetContents())
    {
        if (object.GetKey() != prefix)
            return false;
        marker_exists = true;
    }
    if (!marker_exists)
        return true;

    const RemotePath marker{path.profile, path.bucket, prefix};
    log_operation("DeleteObject", marker);

    Aws::S3::Model::DeleteObjectRequest remove;
    remove.SetBucket(path.bucket);
    remove.SetKey(prefix);
    const auto removed = client->DeleteObject(remove);
    if (!removed.IsSuccess())
        log_aws_error("DeleteObject directory marker", removed.GetError());
    return removed.IsSuccess();
}
catch (const std::exception& error)
{
    log_unexpected("FsRemoveDirW", error);
    return false;
}

void get_default_root_name(char* name, int max_length)
{
    if (!name || max_length <= 0)
        return;
    const auto length = std::min(plugin_name.size(), static_cast<std::size_t>(max_length - 1));
    std::memcpy(name, plugin_name.data(), length);
    name[length] = '\0';
}

} // namespace s3cmd
