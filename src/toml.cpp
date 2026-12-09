#include "toml.hpp"
#include "utils.hpp"

#include <toml++/toml.hpp>

#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>

namespace s3cmd {

std::optional<toml::table> read_document(const std::filesystem::path& file_path)
{
    try
    {
        std::ifstream input{file_path};
        if (input)
            return toml::parse(input);
    }
    catch (const toml::parse_error&)
    {
    }
    return std::nullopt;
}

bool write_document(const toml::table& document, const std::filesystem::path& file_path)
{
    std::ostringstream buffer;
    buffer << document;
    if (!buffer)
        return false;
    return write_file_atomically(file_path, buffer.str());
}

} // namespace s3cmd
