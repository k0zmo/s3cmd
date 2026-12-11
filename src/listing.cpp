#include "listing.hpp"
#include "aws_session.hpp"
#include "config.hpp"
#include "core.hpp"
#include "fsplugin.h"
#include "log.hpp"
#include "object_metadata.hpp"
#include "platform.hpp"
#include "s3.hpp"
#include "sso.hpp"
#include "utils.hpp"

#include <aws/core/auth/AWSCredentialsProvider.h>
#include <aws/core/config/ConfigAndCredentialsCacheManager.h>
#include <aws/core/http/HttpResponse.h>
#include <aws/core/utils/DateTime.h>
#include <aws/s3/S3Client.h>
#include <aws/s3/model/ListBucketsRequest.h>
#include <aws/s3/model/ListObjectsV2Request.h>
#include <aws/s3/model/ObjectStorageClass.h>

#ifdef _WIN32
#  include <Windows.h> // SetLastError
#endif

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <exception>
#include <iterator>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace s3cmd {

namespace {

// TC recursively lists directories before calling FsRemoveDir.
thread_local bool suppress_delete_listing{};

std::mutex object_metadata_mutex;
ObjectMetadataCache object_metadata;

class FindState
{
public:
    explicit FindState(const RemotePath& path)
    {
        // Path is at "profile level", just list all the detected profiles
        if (path.profile.empty())
        {
            list_profiles();
        }
        // Path is at "bucket level", list all the buckets, discovered - if user has access, or registered otherwise
        else if (path.bucket.empty())
        {
            list_buckets(path);
        }
        else
        {
            list_objects(path);
        }
    }

    // Behaves as *input_iterator++
    bool dereference_move_next(WfxFindData* data)
    {
        if (next_ >= entries_.size())
            return false;
        entries_[next_++].copy(data);
        return true;
    }

private:
    struct FindEntry
    {
        std::u16string name;
        std::uint64_t size{};
        FILETIME modified{};
        bool directory{};

        void copy(WfxFindData* data) const
        {
            *data = {};
            data->dwFileAttributes = directory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
            data->ftLastWriteTime = modified;
            data->nFileSizeLow = static_cast<DWORD>(size);
            data->nFileSizeHigh = static_cast<DWORD>(size >> 32);
            std::copy(name.begin(), name.end(), data->cFileName);
            data->cFileName[name.size()] = u'\0';
        }
    };

    static bool valid_entry_name(const std::u16string& name)
    {
        return !name.empty()              &&
            name != u"."                  &&
            name != u".."                 &&
            name.find(u'\\') == name.npos &&
            // cFileName has MAX_PATH slots, including the terminating null
            // This only limits displayed entry name, not the complete S3 key/path
            name.size() < MAX_PATH;
    }

    bool append_entry(std::string_view name, bool directory, std::uint64_t size = 0,
                      FILETIME modified = {})
    {
        auto wide_name = to_utf16(name);
        if (!valid_entry_name(wide_name))
            return false;
        entries_.push_back({std::move(wide_name), size, modified, directory});
        return true;
    }

    static FILETIME to_file_time(const Aws::Utils::DateTime& value)
    {
        constexpr std::int64_t windows_epoch_offset_ms = 11'644'473'600'000;
        const auto ticks =
            static_cast<std::uint64_t>(value.Millis() + windows_epoch_offset_ms) * 10'000;
        return {static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)};
    }

    void list_profiles()
    {
        AwsLease lease;
        std::set<std::string> profiles{"default"};
        const auto selected = Aws::Auth::GetConfigProfileName();
        profiles.emplace(selected);
        for (const auto& [name, ignored] : Aws::Config::GetCachedConfigProfiles())
            profiles.emplace(name);
        for (const auto& [name, ignored] : Aws::Config::GetCachedCredentialsProfiles())
            profiles.emplace(name);

        for (const auto& profile : profiles)
            append_entry(profile, /*directory=*/true);
    }

    void list_buckets(const RemotePath& path)
    {
        AwsLease lease;
        BucketMap buckets;
        bool discovered{};
        // Force us-east-1 region because global endpoint returns the original bucket creation time
        // whereas regional replicas return their last metadata replication time in the CreationDate
        // field.
        auto client = get_client(path, "us-east-1");
        Aws::S3::Model::ListBucketsRequest request;
        request.SetMaxBuckets(10'000);
        log_operation("ListBuckets", path);
        ProfileConfig pc{path.profile};
        for (;;)
        {
            const auto outcome = client->ListBuckets(request);
            if (!outcome.IsSuccess())
            {
                buckets = pc.registered_buckets();
                if (outcome.GetError().GetResponseCode() != Aws::Http::HttpResponseCode::FORBIDDEN)
                    log_aws_error("ListBuckets", outcome.GetError());
                break;
            }

            discovered = true;
            const auto& result = outcome.GetResult();
            for (const auto& bucket : result.GetBuckets())
            {
                buckets[bucket.GetName()] = {bucket.GetBucketRegion(),
                                             to_file_time(bucket.GetCreationDate())};
            }

            if (result.GetContinuationToken().empty())
                break;
            request.SetContinuationToken(result.GetContinuationToken());
        }

        // We either want to list discovered buckets, or registered, never both
        pc.set_discovered_buckets(discovered ? buckets : BucketMap{});

        if (!discovered)
        {
            append_entry(to_utf8(add_existing_bucket_entry), /*directory=*/false);

            auto* host = current_host();
            if (buckets.empty() && host && host->is_notify_message_box_available() &&
                pc.take_bucket_registration_hint())
            {
                host->notify_message_box(
                    PluginHost::message_box_type::msg_ok, u"Register S3 bucket",
                    u"Cannot list buckets for AWS profile '{}'.\n\n"
                    u"Open '{}' in this profile and enter the bucket name. "
                    u"The plugin finds its region or asks you to enter it.\n\n"
                    u"This registers the bucket locally. It does not create a bucket in AWS.",
                    to_utf16(path.profile), add_existing_bucket_entry);
            }
        }

        for (const auto& [name, bucket] : buckets)
            append_entry(name, /*directory=*/true, 0, bucket.created);
    }

    void list_objects(const RemotePath& path)
    {
        const auto prefix = path.directory_prefix();
        auto region = ProfileConfig(path.profile).bucket_region(path.bucket);
        // Might happen if we skip bucket listing - i.e. jump straight into bucket listing
        if (region.empty())
            region = discover_bucket_region(path.profile, path.bucket);

        AwsLease lease;
        auto client = get_client(path, region);
        Aws::S3::Model::ListObjectsV2Request request;
        request.SetBucket(path.bucket);
        request.SetDelimiter("/");
        request.SetPrefix(prefix);
        log_operation("ListObjectsV2", {path.profile, path.bucket, prefix});
        ObjectMetadataMap metadata;

        for (;;)
        {
            const auto outcome = client->ListObjectsV2(request);
            if (!outcome.IsSuccess())
            {
                log_aws_error("ListObjectsV2", outcome.GetError());
                throw std::runtime_error(outcome.GetError().GetMessage());
            }

            const auto& result = outcome.GetResult();
            for (const auto& common_prefix : result.GetCommonPrefixes())
            {
                const auto& value = common_prefix.GetPrefix();
                if (value.size() <= prefix.size() + 1)
                    continue;
                auto prefix_name = std::string_view{value}.substr(prefix.size());
                prefix_name.remove_suffix(1); // Remove the trailing '/'
                append_entry(prefix_name, /*directory=*/true);
            }

            for (const auto& object : result.GetContents())
            {
                const auto& key = object.GetKey();
                if (key == prefix || key.size() <= prefix.size())
                {
                    continue;
                }

                // Strip prefix from the object_name
                const auto object_name = std::string_view{key}.substr(prefix.size());
                if (append_entry(object_name, /*directory=*/false,
                                 static_cast<std::uint64_t>(object.GetSize()),
                                 to_file_time(object.GetLastModified())))
                {
                    metadata[std::string{object_name}] = {
                        object.GetStorageClass(), object.GetETag(),
                        static_cast<std::uint64_t>(object.GetSize()), object.GetLastModified()};
                }
            }

            if (!result.GetIsTruncated())
                break;
            request.SetContinuationToken(result.GetNextContinuationToken());
        }

        // Update metadata for this directory
        std::scoped_lock lock(object_metadata_mutex);
        object_metadata.add({path.profile, path.bucket, prefix}, std::move(metadata));
    }

    std::vector<FindEntry> entries_; // Immutable after ctor has finished
    std::size_t next_{};
};

} // namespace

std::optional<ObjectMetadata> cached_object_metadata(const RemotePath& path)
{
    if (path.profile.empty() || path.bucket.empty() || path.key.empty())
        return std::nullopt;

    const std::string_view key{path.key};
    const auto separator = key.rfind('/');
    const auto name_start = separator == std::string_view::npos ? 0 : separator + 1;
    std::scoped_lock lock(object_metadata_mutex);
    if (const auto* found =
            object_metadata.find(MetadataDirectory<std::string_view>{path.profile, path.bucket,
                                                                     key.substr(0, name_start)},
                                 key.substr(name_start)))
    {
        return *found;
    }
    return std::nullopt;
}

void clear_object_metadata()
{
    std::scoped_lock metadata_lock(object_metadata_mutex);
    object_metadata.clear();
}

bool is_delete_listing_suppressed() noexcept
{
    return suppress_delete_listing;
}

HANDLE find_first(const char16_t* path, WfxFindData* find_data)
{
    if (suppress_delete_listing)
    {
        SetLastError(ERROR_NO_MORE_FILES);
        return INVALID_HANDLE_VALUE;
    }

    try
    {
        auto state = std::make_unique<FindState>(RemotePath::make(path));
        if (!state->dereference_move_next(find_data))
        {
            SetLastError(ERROR_NO_MORE_FILES);
            return INVALID_HANDLE_VALUE;
        }
        return state.release();
    }
    catch (const SsoLoginCancelled& error)
    {
        log_unexpected("FsFindFirstW", error);
        SetLastError(ERROR_CANCELLED);
        return INVALID_HANDLE_VALUE;
    }
    catch (const SsoLoginFailed& error)
    {
        log_unexpected("FsFindFirstW", error);
        SetLastError(ERROR_LOGON_FAILURE);
        return INVALID_HANDLE_VALUE;
    }
    catch (const std::exception& error)
    {
        log_unexpected("FsFindFirstW", error);
        SetLastError(ERROR_PATH_NOT_FOUND);
        return INVALID_HANDLE_VALUE;
    }
}

bool find_next(HANDLE handle, WfxFindData* find_data)
{
    if (!handle || handle == INVALID_HANDLE_VALUE)
        return false;
    return static_cast<FindState*>(handle)->dereference_move_next(find_data);
}

int find_close(HANDLE handle)
{
    if (handle != INVALID_HANDLE_VALUE)
        delete static_cast<FindState*>(handle);
    return 0;
}

void status_info(const char16_t* remote_directory, int start_end, int operation)
{
    if (operation != FS_STATUS_OP_DELETE)
        return;

    if (start_end == FS_STATUS_END)
    {
        suppress_delete_listing = false;
        return;
    }

    const auto path = RemotePathView::make(remote_directory);
    suppress_delete_listing = path.bucket.empty();
}

int content_get_supported_field(int field_index, char* field_name, char* units, int max_length)
{
    constexpr std::string_view fields[]{"Region", "Storage class", "ETag"};
    if (field_index < 0 || field_index >= static_cast<int>(std::size(fields)))
        return ft_nomorefields;
    if (!field_name || !units || max_length <= 0)
        return ft_nomorefields;

    const auto name = fields[field_index];
    const auto length = std::min(name.size(), static_cast<std::size_t>(max_length - 1));
    std::memcpy(field_name, name.data(), length);
    field_name[length] = '\0';
    units[0] = '\0';
    return ft_string;
}

int content_get_value(const char16_t* file_name, int field_index, void* field_value, int max_length)
try
{
    if (field_index < 0 || field_index >= 3)
        return ft_nosuchfield;
    if (!file_name || !field_value || max_length < static_cast<int>(sizeof(char16_t)))
        return ft_fileerror;

    const auto copy_value = [&](std::string_view value) {
        if (value.empty())
            return ft_fieldempty;
        const auto wide = to_utf16(value);
        auto* output = static_cast<char16_t*>(field_value);
        const auto capacity = static_cast<std::size_t>(max_length) / sizeof(char16_t);
        const auto length = std::min(wide.size(), capacity - 1);
        std::copy_n(wide.data(), length, output);
        output[length] = u'\0';
        return ft_stringw;
    };

    const auto path = RemotePath::make(file_name);

    if (field_index == 0) // Region
    {
        if (path.profile.empty() || path.bucket.empty())
            return ft_fieldempty; // No region at profile level
        // Get region from a cached config
        return copy_value(ProfileConfig(path.profile).bucket_region(path.bucket));
    }
    // Keys fields
    else
    {
        const auto found = cached_object_metadata(path);

        // Both TC and Double Commander can request these fields again after a
        // column-layout change, even without relisting. If metadata was already
        // evicted, return empty until the next listing. We deliberately avoid
        // refetching for this uncommon case as this complicates matter.
        if (!found)
            return ft_fieldempty;

        switch (field_index)
        {
        case 1: // Storage class
            return copy_value(
                Aws::S3::Model::ObjectStorageClassMapper::GetNameForObjectStorageClass(
                    found->storage_class));
        case 2: // Etag
        {
            std::string_view etag{found->etag};
            if (etag.size() > 2 && etag.starts_with('"') && etag.ends_with('"'))
                return copy_value(etag.substr(1, etag.size() - 2));
            return copy_value(etag);
        }
        }
    }

    // Unreachable
    return ft_nosuchfield;
}
catch (const std::exception& error)
{
    log_unexpected("FsContentGetValueW", error);
    return ft_fileerror;
}

} // namespace s3cmd
