#include "aws_session.hpp"
#include "core.hpp"
#include "fsplugin.h"
#include "listing.hpp"
#include "log.hpp"
#include "platform.hpp"
#include "resume.hpp"
#include "s3.hpp"
#include "sso.hpp"
#include "utils.hpp"

#include <aws/core/AmazonWebServiceRequest.h>
#include <aws/core/http/HttpRequest.h>
#include <aws/core/http/HttpResponse.h>
#include <aws/core/utils/memory/AWSMemory.h>
#include <aws/core/utils/memory/stl/AWSAllocator.h>
#include <aws/s3/S3Client.h>
#include <aws/s3/model/CopyObjectRequest.h>
#include <aws/s3/model/DeleteObjectRequest.h>
#include <aws/s3/model/GetObjectRequest.h>
#include <aws/s3/model/HeadObjectRequest.h>
#include <aws/s3/model/PutObjectRequest.h>

#include <fmt/format.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <future>
#include <ios>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

using namespace std::chrono_literals;

namespace s3cmd {

namespace {

constexpr std::uint64_t max_single_part_size = 5ULL * 1024 * 1024 * 1024;

class ActiveDownload
{
public:
    explicit ActiveDownload(const std::filesystem::path& local)
        : path_(std::filesystem::absolute(local).lexically_normal())
    {
        std::scoped_lock lock(active_downloads_mutex_);
        acquired_ = active_downloads_.insert(path_).second;
    }

    ~ActiveDownload()
    {
        if (acquired_)
        {
            std::scoped_lock lock(active_downloads_mutex_);
            active_downloads_.erase(path_);
        }
    }

    ActiveDownload(const ActiveDownload&) = delete;
    ActiveDownload& operator=(const ActiveDownload&) = delete;

    explicit operator bool() const noexcept { return acquired_; }

    struct DownloadPathLess
    {
        bool operator()(const std::filesystem::path& lhs,
                        const std::filesystem::path& rhs) const
        {
#ifdef _WIN32
            return caseicmp(utf16_string(lhs.c_str()), utf16_string(rhs.c_str())) < 0;
#else
            return lhs < rhs;
#endif
        }
    };

private:
    static std::mutex active_downloads_mutex_;
    static std::set<std::filesystem::path, DownloadPathLess> active_downloads_;

    std::filesystem::path path_;
    bool acquired_{};
};

std::mutex ActiveDownload::active_downloads_mutex_;
std::set<std::filesystem::path, ActiveDownload::DownloadPathLess>
    ActiveDownload::active_downloads_;

// Reserve 100 for a completed transfer, including when a resumed file is already full size.
int transfer_percent(std::uint64_t transferred, std::uint64_t total)
{
    return total == 0 ? 0
                      : std::min(99, static_cast<int>(std::min(transferred, total) * 100 / total));
}

// Keep tracks of SDK callbacks that run on AWS SDK worker thread(s)
class TransferProgress
{
public:
    // Constructor for Get request
    TransferProgress(const char16_t* source, const char16_t* target,
                     Aws::S3::Model::GetObjectRequest& request, std::uint64_t transferred = 0,
                     std::uint64_t total = 0, bool resume = false)
        : TransferProgress{source, target, total, request, transferred}
    {
        request.SetHeadersReceivedEventHandler(
            [this, resume](const Aws::Http::HttpRequest*, Aws::Http::HttpResponse* response) {
                const bool response_error = static_cast<int>(response->GetResponseCode()) >= 300;
                response_error_ = response_error;
                // Trust a 206 range body. Add validation of Content-Range if endpoints prove unreliable.
                invalid_range_ = resume && !response_error &&
                                 response->GetResponseCode() !=
                                     Aws::Http::HttpResponseCode::PARTIAL_CONTENT;
            });
        request.SetDataReceivedEventHandler([this](const Aws::Http::HttpRequest*,
                                                   Aws::Http::HttpResponse*,
                                                   long long bytes) { add(bytes); });
    }

    // Constructor for Put request
    TransferProgress(const char16_t* source, const char16_t* target,
                     Aws::S3::Model::PutObjectRequest& request)
        : TransferProgress{source, target, static_cast<std::uint64_t>(request.GetContentLength()),
                           request}
    {
        request.SetDataSentEventHandler(
            [this](const Aws::Http::HttpRequest*, long long bytes) { add(bytes); });
    }

    TransferProgress(const char16_t* source, const char16_t* target,
                     Aws::S3::Model::HeadObjectRequest& request)
        : TransferProgress{source, target, 0, request}
    {
    }

    bool is_canceled() const { return canceled_.load(); }
    bool has_response_error() const { return response_error_.load(); }
    bool has_invalid_range() const { return invalid_range_.load(); }

    template <typename Outcome>
    Outcome wait(std::future<Outcome> future)
    {
        try
        {
            while (future.wait_for(100ms) != std::future_status::ready)
            {
                // Pause is implemented by plugin host blocking progress callback.
                std::scoped_lock lock(pause_mutex_);
                if (!canceled_ && report_progress(source_, target_, percent_.load()))
                    canceled_ = true;
            }
        }
        catch (...)
        {
            canceled_ = true;
            // Drain the worker before unwinding - callbacks we set up captured `this`
            future.wait();
            throw;
        }
        return future.get();
    }

private:
    // Common constructor for both Get and Put requests
    template <typename Request>
    TransferProgress(const char16_t* source, const char16_t* target, std::uint64_t total,
                     Request& request, std::uint64_t transferred = 0)
        : source_{source},
          target_{target},
          total_{total},
          initial_transferred_{transferred},
          transferred_{transferred},
          percent_{transfer_percent(transferred, total)}
    {
        request.SetRequestRetryHandler([this](const Aws::AmazonWebServiceRequest&) {
            std::scoped_lock lock(pause_mutex_);
            transferred_ = initial_transferred_;
            response_error_ = false;
            invalid_range_ = false;
        });
        request.SetContinueRequestHandler(
            [this](const Aws::Http::HttpRequest*) {
                std::scoped_lock lock(pause_mutex_);
                return !canceled_.load() && !invalid_range_.load();
            });
    }

    // TC is notified about new value of progress in `wait` function
    // This is to guarantee we don't call plugin host on different thread that he called us
    void add(long long bytes)
    {
        std::scoped_lock lock(pause_mutex_);
        if (bytes > 0)
            transferred_ += static_cast<std::uint64_t>(bytes);
        const auto next = transfer_percent(transferred_, total_);
        if (next > percent_)
            percent_ = next;
    }

    const char16_t* source_;
    const char16_t* target_;
    std::uint64_t total_{};
    const std::uint64_t initial_transferred_{};
    std::uint64_t transferred_{};
    std::atomic<int> percent_{};
    std::mutex pause_mutex_;
    std::atomic<bool> canceled_{};
    std::atomic<bool> response_error_{};
    std::atomic<bool> invalid_range_{};
};

Aws::S3::Model::HeadObjectRequest head_object_request(const RemotePath& path)
{
    log_operation("HeadObject", path);
    Aws::S3::Model::HeadObjectRequest request;
    request.SetBucket(path.bucket);
    request.SetKey(path.key);
    return request;
}

// Checks whether an object at `path` exists
bool remote_exists(Aws::S3::S3Client& client, const RemotePath& path)
{
    const auto outcome = client.HeadObject(head_object_request(path));
    if (outcome.IsSuccess())
        return true;
    if (outcome.GetError().GetResponseCode() == Aws::Http::HttpResponseCode::NOT_FOUND)
        return false;
    log_aws_error("HeadObject", outcome.GetError());
    throw std::runtime_error(outcome.GetError().GetMessage());
}

} // namespace

int get_file(const char16_t* remote_name, const char16_t* local_name, int copy_flags,
             const RemoteInfoStruct* info)
try
{
    const auto local = std::filesystem::path(local_name);
    const ActiveDownload active_download{local};
    if (!active_download)
    {
        log_error("GetObject", "A download to this destination is already active");
        return FS_FILE_WRITEERROR;
    }

    const auto remote = to_utf8(remote_name);
    ResumeFile resume_file{local, remote};

    const auto download = resume_file.download_path();
    const auto resume = (copy_flags & FS_COPYFLAGS_RESUME) != 0;
    const auto listed_size = info ? static_cast<std::uint64_t>(info->SizeLow) |
                                        (static_cast<std::uint64_t>(info->SizeHigh) << 32)
                                  : 0;
    const auto expected_size = info ? std::optional{listed_size} : std::nullopt;

    try
    {
        // FIXME: We have the TOCTOU behavior here
        const auto local_exists = std::filesystem::exists(local);
        const auto download_exists = std::filesystem::exists(download);
        if (!resume && ((copy_flags & FS_COPYFLAGS_OVERWRITE) == 0) &&
            (local_exists || download_exists))
        {
            if (download_exists)
            {
                std::error_code ec;
                if (resume_file.resume_state(expected_size, ec))
                    return FS_FILE_EXISTSRESUMEALLOWED;
                if (ec)
                    return FS_FILE_WRITEERROR;
            }
            return FS_FILE_EXISTS;
        }
    }
    catch (const std::filesystem::filesystem_error&)
    {
        return FS_FILE_WRITEERROR;
    }

    std::uint64_t offset{};
    std::optional<ResumeFile::ResumeState> resume_state;
    if (resume)
    {
        std::error_code ec;
        resume_state = resume_file.resume_state(expected_size, ec);
        if (ec)
            return FS_FILE_WRITEERROR;
        if (!resume_state)
            return FS_FILE_NOTSUPPORTED;
        offset = resume_state->offset;
    }
    const auto progress_size = resume ? resume_state->record.size : listed_size;
    if (report_progress(remote_name, local_name, transfer_percent(offset, progress_size)))
        return FS_FILE_USERABORT;

    const auto path = RemotePath::make(remote_name);
    if (path.profile.empty() || path.bucket.empty() || path.key.empty())
        return FS_FILE_NOTFOUND;

    log_operation("GetObject", path);

    if (!resume)
    {
        if (!resume_file.erase_resume_record())
            return FS_FILE_WRITEERROR;
        std::error_code ec;
        std::filesystem::remove(download, ec);
        if (ec)
            return FS_FILE_WRITEERROR;
    }

    std::string listed_etag;
    if (!resume && info && listed_size != 0)
    {
        if (const auto metadata = cached_object_metadata(path))
            listed_etag = metadata->etag;
    }
    if (!listed_etag.empty() && !resume_file.write_resume_record({listed_etag, listed_size}))
        return FS_FILE_WRITEERROR;

    std::uint64_t remote_size{};
    {
        AwsLease lease;
        auto client = get_client(path);

        {
            Aws::S3::Model::GetObjectRequest request;
            request.SetBucket(path.bucket);
            request.SetKey(path.key);
            if (resume)
            {
                const auto range = fmt::format("bytes={}-", offset);
                request.SetRange(range);
                request.SetIfMatch(resume_state->record.etag);
            }
            request.SetResponseStreamFactory([download, offset] {
                auto stream = Aws::New<std::fstream>("s3cmd");
                if (offset == 0)
                {
                    stream->open(download, std::ios::out | std::ios::binary | std::ios::trunc);
                }
                else
                {
                    std::error_code ec;
                    std::filesystem::resize_file(download, offset, ec);
                    if (!ec)
                    {
                        stream->open(download, std::ios::in | std::ios::out | std::ios::binary);
                        stream->seekp(static_cast<std::streamoff>(offset));
                    }
                }
                return stream;
            });

            TransferProgress progress{remote_name, local_name, request, offset,
                                      resume ? resume_state->record.size : listed_size, resume};
            const auto outcome = progress.wait(client->GetObjectCallable(request));
            if (progress.has_invalid_range())
            {
                // Some HTTP backends write the body before honoring cancellation.
                // Flush a successful response before restoring the original prefix.
                if (outcome.IsSuccess())
                    outcome.GetResult().GetBody().flush();
                std::error_code ec;
                std::filesystem::resize_file(download, offset, ec);
                if (ec)
                    return FS_FILE_WRITEERROR;
                return FS_FILE_READERROR;
            }
            if (!outcome.IsSuccess())
            {
                // Error bodies use the same stream; only retain bytes from object responses.
                // Use the received status even if cancellation masks it in the SDK error.
                if (progress.has_response_error())
                {
                    std::error_code ec;
                    std::filesystem::resize_file(download, offset, ec);
                    if (ec)
                        return FS_FILE_WRITEERROR;
                    if (!resume && !resume_file.erase_resume_record())
                        return FS_FILE_WRITEERROR;
                }
                if (progress.is_canceled())
                    return FS_FILE_USERABORT;
                log_aws_error("GetObject", outcome.GetError());
                if (resume && outcome.GetError().GetResponseCode() ==
                                  Aws::Http::HttpResponseCode::PRECONDITION_FAILED)
                {
                    resume_file.erase_resume_record();
                    return FS_FILE_NOTSUPPORTED;
                }
                if (resume && outcome.GetError().GetResponseCode() ==
                                  Aws::Http::HttpResponseCode::REQUESTED_RANGE_NOT_SATISFIABLE)
                    return FS_FILE_NOTSUPPORTED;
                return outcome.GetError().GetResponseCode() ==
                               Aws::Http::HttpResponseCode::NOT_FOUND
                           ? FS_FILE_NOTFOUND
                           : FS_FILE_READERROR;
            }
            if (progress.is_canceled())
            {
                return FS_FILE_USERABORT;
            }
            remote_size = resume ? resume_state->record.size
                                 : static_cast<std::uint64_t>(outcome.GetResult().GetContentLength());
        }
    }

    // Finalize the download operation
    if (!resume_file.finish_download(remote_size,
                                     resume || (copy_flags & FS_COPYFLAGS_OVERWRITE) != 0))
        return FS_FILE_WRITEERROR;

    // Remove the source (remote) file if it's move operation rather than copy
    if ((copy_flags & FS_COPYFLAGS_MOVE) != 0 && !delete_file(remote_name))
        return FS_FILE_WRITEERROR;

    report_progress(remote_name, local_name, 100);
    return FS_FILE_OK;
}
catch (const SsoLoginCancelled&)
{
    return FS_FILE_USERABORT;
}
catch (const std::exception& error)
{
    log_unexpected("FsGetFileW", error);
    return FS_FILE_READERROR;
}

int put_file(const char16_t* local_name, const char16_t* remote_name, int copy_flags)
try
{
    if ((copy_flags & FS_COPYFLAGS_RESUME) != 0)
        return FS_FILE_NOTSUPPORTED;

    std::error_code ec;
    const auto size = std::filesystem::file_size(local_name, ec);
    if (ec)
        return FS_FILE_READERROR;
    // FIXME: single-part upload stops at S3's 5 GiB limit
    if (size > max_single_part_size)
        return FS_FILE_NOTSUPPORTED;
    if (report_progress(local_name, remote_name, 0))
        return FS_FILE_USERABORT;

    const auto path = RemotePath::make(remote_name);
    if (path.profile.empty() || path.bucket.empty() || path.key.empty())
        return FS_FILE_WRITEERROR;

    const bool overwrite = (copy_flags & FS_COPYFLAGS_OVERWRITE) != 0;
    {
        AwsLease lease;
        auto client = get_client(path);

        if (!overwrite)
        {
            auto request = head_object_request(path);
            TransferProgress progress{local_name, remote_name, request};
            const auto outcome = progress.wait(client->HeadObjectCallable(request));
            if (progress.is_canceled())
                return FS_FILE_USERABORT;
            if (outcome.IsSuccess())
                return FS_FILE_EXISTS;
        }

        auto body = Aws::MakeShared<std::fstream>("s3cmd", std::filesystem::path(local_name),
                                                  std::ios::in | std::ios::binary);
        if (!body->is_open())
            return FS_FILE_READERROR;

        Aws::S3::Model::PutObjectRequest request;
        request.SetBucket(path.bucket);
        request.SetKey(path.key);
        request.SetBody(body);
        request.SetContentLength(static_cast<long long>(size));
        if (const auto content_type = guess_content_type(path.key); !content_type.empty())
            request.SetContentType(Aws::String{content_type.data(), content_type.size()});
        // Keep the upload conditional even if HEAD failed or the destination changed afterward.
        if (!overwrite)
            request.SetIfNoneMatch("*");

        log_operation("PutObject", path);
        TransferProgress progress{local_name, remote_name, request};
        const auto outcome = progress.wait(client->PutObjectCallable(request));
        if (!outcome.IsSuccess())
        {
            if (progress.is_canceled())
                return FS_FILE_USERABORT;
            log_aws_error("PutObject", outcome.GetError());
            return outcome.GetError().GetResponseCode() ==
                           Aws::Http::HttpResponseCode::PRECONDITION_FAILED
                       ? FS_FILE_EXISTS
                       : FS_FILE_WRITEERROR;
        }
        if (progress.is_canceled())
            return FS_FILE_USERABORT;
    }

    if ((copy_flags & FS_COPYFLAGS_MOVE) != 0)
    {
        log_local_operation("DeleteLocalFile", local_name);
        std::filesystem::remove(local_name, ec);
        if (ec)
        {
            log_error("Delete local source", fmt::format("error {}", ec.value()));
            return FS_FILE_READERROR;
        }
    }

    report_progress(local_name, remote_name, 100);
    return FS_FILE_OK;
}
catch (const SsoLoginCancelled&)
{
    return FS_FILE_USERABORT;
}
catch (const std::exception& error)
{
    log_unexpected("FsPutFileW", error);
    return FS_FILE_WRITEERROR;
}

int rename_or_move(const char16_t* old_name, const char16_t* new_name, bool move, bool overwrite,
                   const RemoteInfoStruct* info)
try
{
    if (info && info->SizeHigh == 0xFFFFFFFF)
        return FS_FILE_NOTSUPPORTED;
    const auto size = info ? (static_cast<std::uint64_t>(info->SizeHigh) << 32) | info->SizeLow : 0;
    // FIXME: CopyObject is limited to 5 GiB and only reports 0%/100%; use
    // multipart copy when larger objects or intermediate progress are needed.
    if (size > max_single_part_size)
        return FS_FILE_NOTSUPPORTED;
    if (report_progress(old_name, new_name, 0))
        return FS_FILE_USERABORT;

    const auto source = RemotePath::make(old_name);
    const auto target = RemotePath::make(new_name);
    if (source.profile.empty() || source.bucket.empty() || source.key.empty() ||
        target.profile.empty() || target.bucket.empty() || target.key.empty())
        return FS_FILE_NOTFOUND;

    const auto copy_operation =
        fmt::format("CopyObject source={}/{}/{}", source.profile, source.bucket, source.key);
    log_operation(copy_operation, target);

    AwsLease lease;
    auto target_client = get_client(target);
    if (!overwrite && remote_exists(*target_client, target))
        return FS_FILE_EXISTS;

    Aws::S3::Model::CopyObjectRequest copy;
    copy.SetBucket(target.bucket);
    copy.SetKey(target.key);
    copy.SetCopySource(fmt::format("{}/{}", source.bucket, source.key));
    const auto copy_outcome = target_client->CopyObject(copy);
    if (!copy_outcome.IsSuccess())
    {
        log_aws_error("CopyObject", copy_outcome.GetError());
        return copy_outcome.GetError().GetResponseCode() == Aws::Http::HttpResponseCode::NOT_FOUND
                   ? FS_FILE_NOTFOUND
                   : FS_FILE_WRITEERROR;
    }

    if (move)
    {
        auto source_client = get_client(source);
        log_operation("DeleteObject", source);
        Aws::S3::Model::DeleteObjectRequest remove;
        remove.SetBucket(source.bucket);
        remove.SetKey(source.key);
        const auto delete_outcome = source_client->DeleteObject(remove);
        if (!delete_outcome.IsSuccess())
        {
            log_aws_error("DeleteObject", delete_outcome.GetError());
            return FS_FILE_WRITEERROR;
        }
    }

    report_progress(old_name, new_name, 100);
    return FS_FILE_OK;
}
catch (const SsoLoginCancelled&)
{
    return FS_FILE_USERABORT;
}
catch (const std::exception& error)
{
    log_unexpected("FsRenMovFileW", error);
    return FS_FILE_WRITEERROR;
}

} // namespace s3cmd
