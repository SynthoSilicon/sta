#pragma once
// Timing exceptions (plan §5.4.6, STA-034): which of two exceptions that
// match the same path wins. SDC doesn't define it; this is STA's rule, which
// path tracing (STA-063) applies.

#include <le/extension.hpp>

namespace sta::sdc
{
    /// @brief What decides an exception's priority.
    struct ExceptionShape
    {
        le::StaExceptionKind kind{};
        bool from_pins = false;  ///< -from names pins, ports or cells
        bool to_pins = false;
        bool throughs = false;
        bool from_clocks = false;
        bool to_clocks = false;
        int sequence = 0;
    };

    /// @brief Between kinds: false path 3 > max/min delay 2 > multicycle 1; group_path 0 (orthogonal).
    int kind_priority(le::StaExceptionKind kind);

    /// @brief Within a kind: from-pin 16 + to-pin 8 + through 4 + from-clock 2 + to-clock 1.
    int specificity(const ExceptionShape &shape);

    /// @brief Whether `a` takes precedence over `b` on a path both match: the
    /// higher kind, then the more specific, then the later command.
    bool overrides(const ExceptionShape &a, const ExceptionShape &b);

    /// @brief The shape of a stored exception.
    ExceptionShape shape(const le::Root &root, le::StaExceptionId id);
}
