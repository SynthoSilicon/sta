#pragma once
// sta's error value: returned in std::expected, never thrown across module
// boundaries.

#include <expected>
#include <string>
#include <utility>

namespace sta
{
    struct Error
    {
        /// @brief The message id, such as `STA-SDC-012` (docs/MESSAGES.md).
        std::string id;
        std::string text;
    };

    template <class T>
    using Result = std::expected<T, Error>;

    /// @brief `return fail("STA-LNK-001", "...")` from a function returning Result<T>.
    inline std::unexpected<Error> fail(std::string id, std::string text)
    {
        return std::unexpected(Error{std::move(id), std::move(text)});
    }
}
