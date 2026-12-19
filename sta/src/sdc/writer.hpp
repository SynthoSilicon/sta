#pragma once
// sta_write_sdc (plan §5.4.7, STA-036): a mode's constraint objects as
// canonical SDC 2.2, in `sequence` order, so that reading the file back
// makes the same objects.

#include <le/extension.hpp>

#include <functional>
#include <string>

namespace sta::sdc
{
    /// @brief An object's LE token (`pin:u1/A`) in an occurrence: a view's format_token.
    using TokenFn = std::function<std::string(const le::ObjectId &, const le::Occurrence &)>;

    /// @brief The SDC text of `mode`: `set sdc_version 2.2`, `set_units` in the
    /// mode's units, then one command per constraint object, objects named in
    /// full from the top with `/` and values in the mode's units.
    std::string write_sdc(const le::Root &root, le::StaModeId mode, const TokenFn &token);

    /// @brief A view's format_token as a TokenFn.
    template <typename View>
    TokenFn tokens_of(const View &view)
    {
        return [&view](const le::ObjectId &id, const le::Occurrence &occurrence) { return view.format_token(id, occurrence); };
    }
}
