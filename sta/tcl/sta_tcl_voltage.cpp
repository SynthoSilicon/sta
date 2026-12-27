// SWIG-facing C functions for voltage models (plan §5.11.6).

#include "engine/engine.hpp"
#include "model/analysis.hpp"
#include "results/voltage_models.hpp"
#include "sta_tcl_common.hpp"
#include "util/tcl_list.hpp"

#include <array>
#include <string>
#include <vector>

namespace
{
    // Gives `command` the words of `args`, and Tcl the text it makes.
    template <typename Command>
    int run(const char *args, Command command)
    {
        le::ext::ExtensionContext ctx = sta::tcl::context();
        const auto words = sta::util::split_tcl_list(args);
        if (!words)
            return sta::tcl::error(ctx, sta::model::describe(words.error()));
        auto text = command(ctx, *words);
        if (!text)
            return sta::tcl::error(ctx, sta::model::describe(text.error()));
        sta::tcl::result(ctx, std::move(*text));
        return 0;
    }
}

// Its result is a list: the model's token and the report.
int sta_analyze_voltage_scaling_cmd(const char *args)
{
    return run(args,
               [](le::ext::ExtensionContext &ctx, const std::vector<std::string> &words) -> sta::Result<std::string>
               {
                   const auto done = sta::results::analyze_voltage_scaling(ctx, *sta::engine(ctx), words);
                   if (!done)
                       return std::unexpected(done.error());
                   return sta::util::join_tcl_list(std::array<std::string, 2>{done->token, done->text});
               });
}

int sta_set_voltage_model_cmd(const char *args)
{
    return run(args, [](le::ext::ExtensionContext &ctx, const std::vector<std::string> &words) { return sta::results::set_voltage_model(ctx, *sta::engine(ctx), words); });
}

int sta_write_voltage_models_cmd(const char *args, const char *date)
{
    return run(args, [&](le::ext::ExtensionContext &ctx, const std::vector<std::string> &words) { return sta::results::write_voltage_models(ctx, words, date); });
}

int sta_show_voltage_models_cmd(const char *args)
{
    return run(args, [](le::ext::ExtensionContext &ctx, const std::vector<std::string> &words) { return sta::results::show_voltage_models(ctx, *sta::engine(ctx), words); });
}
