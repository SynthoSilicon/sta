#pragma once
// Shared by the SWIG-facing C functions (tcl/sta_tcl_*.cpp): the console
// session's context and somewhere to keep returned strings and the last
// error, per session (never in statics, AGENTS.md "State").

#include <le/extension_tcl.hpp>

#include <string>

namespace sta::tcl
{
    struct Buffers
    {
        std::string result;      // a returned const char * points here
        std::string last_error;  // read with sta_last_error_cmd()
        std::string output;      // sta_take_output_cmd()'s, apart from result
    };

    inline le::ext::ExtensionContext context() { return le::ext::ExtensionContext(le::ext::tcl_session(), "sta"); }

    /// @brief Keeps `text` for the caller and returns it as a C string.
    inline const char *result(le::ext::ExtensionContext &ctx, std::string text)
    {
        Buffers &buffers = ctx.data<Buffers>();
        buffers.result = std::move(text);
        return buffers.result.c_str();
    }

    /// @brief Records an error for sta_last_error_cmd() and returns status 1.
    inline int error(le::ext::ExtensionContext &ctx, std::string text)
    {
        ctx.data<Buffers>().last_error = std::move(text);
        return 1;
    }
}
