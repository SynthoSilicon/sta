// SWIG-facing C functions for SPICE correlation (plan §5.16.7).

#include "engine/engine.hpp"
#include "model/analysis.hpp"
#include "report/spice_correlation.hpp"
#include "results/spice_correlation.hpp"
#include "sta_tcl_common.hpp"
#include "util/tcl_list.hpp"

#include <string>
#include <utility>

namespace
{
    // Runs `command` with its words. It gives a run, whose token is the result.
    int make_run(const char *args, decltype(sta::results::run_spice_correlation) &command)
    {
        le::ext::ExtensionContext ctx = sta::tcl::context();
        const auto words = sta::util::split_tcl_list(args);
        if (!words)
            return sta::tcl::error(ctx, sta::model::describe(words.error()));
        const auto run = command(ctx, *sta::engine(ctx), *words);
        if (!run)
            return sta::tcl::error(ctx, sta::model::describe(run.error()));
        sta::tcl::result(ctx, ctx.read().format_token(*run));
        return 0;
    }
}

int sta_write_spice_decks_cmd(const char *args)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    const auto words = sta::util::split_tcl_list(args);
    if (!words)
        return sta::tcl::error(ctx, sta::model::describe(words.error()));
    if (const auto done = sta::results::write_spice_decks(ctx, *sta::engine(ctx), *words); !done)
        return sta::tcl::error(ctx, sta::model::describe(done.error()));
    return 0;
}

int sta_run_spice_correlation_cmd(const char *args) { return make_run(args, sta::results::run_spice_correlation); }
int sta_run_spice_library_check_cmd(const char *args) { return make_run(args, sta::results::run_spice_library_check); }
int sta_read_spice_correlation_cmd(const char *args) { return make_run(args, sta::results::read_spice_correlation); }

int sta_show_spice_correlation_cmd(const char *args, const char *date)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    const auto words = sta::util::split_tcl_list(args);
    if (!words)
        return sta::tcl::error(ctx, sta::model::describe(words.error()));
    auto text = sta::report::show_spice_correlation(ctx.read(), *words, date);
    if (!text)
        return sta::tcl::error(ctx, sta::model::describe(text.error()));
    sta::tcl::result(ctx, std::move(*text));
    return 0;
}
