#pragma once
// The worst setup slack after each timing update, and where it is.

#include <sta/error.hpp>

#include <le/extension.hpp>

#include <string>
#include <vector>

namespace slack_history
{
    struct Endpoint
    {
        std::string pin;
        double slack = 0; // seconds
    };

    /// @brief From now on keeps the worst slack of every update of sta's. Once is enough.
    sta::Result<void> start(le::ext::ExtensionContext &ctx);
    /// @brief Those kept so far, in seconds, oldest first.
    std::vector<double> history(le::ext::ExtensionContext &ctx);
    /// @brief Brings timing up to date and gives the `count` endpoints with the least slack.
    sta::Result<std::vector<Endpoint>> worst(le::ext::ExtensionContext &ctx, std::size_t count);
}
