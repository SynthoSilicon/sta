#pragma once
// STA's error value (plan §4.1): returned in std::expected, never thrown
// across module boundaries.

#include <expected>
#include <string>
#include <utility>

namespace sta
{
    struct Error
    {
        /// @brief The message id (`STA-SDC-012`, plan §4.5).
        std::string id;
        std::string text;
    };

    template <class T>
    using Result = std::expected<T, Error>;

    /// @brief `return fail("STA-LIB-001", "...")` from a function returning Result<T>.
    inline std::unexpected<Error> fail(std::string id, std::string text)
    {
        return std::unexpected(Error{std::move(id), std::move(text)});
    }
}
