#pragma once

#include "core.hpp"
#include "object_metadata.hpp"

#include <optional>
#include <string_view>

namespace s3cmd {

inline constexpr std::u16string_view add_existing_bucket_entry = u"_Add existing bucket_";

std::optional<ObjectMetadata> cached_object_metadata(const RemotePath& path);
void clear_object_metadata();
bool is_delete_listing_suppressed() noexcept;

} // namespace s3cmd
