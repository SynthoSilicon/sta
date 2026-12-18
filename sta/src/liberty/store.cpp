#include "liberty/store.hpp"

#include <format>
#include <set>

namespace sta::liberty
{
    std::vector<Result<BuildResult>> build_files(util::Executor &executor, const std::vector<std::string> &paths,
                                                 const BuildOptions &options)
    {
        std::vector<Result<BuildResult>> results(paths.size(), fail("STA-LIB-003", "not built"));
        executor.parallel_for(paths.size(), 1,
                              [&](std::size_t begin, std::size_t end)
                              {
                                  for (std::size_t i = begin; i < end; ++i)
                                      results[i] = build_file(paths[i], options);
                              });
        return results;
    }

    std::expected<LoadResult, std::vector<Error>> load_libraries(le::ext::WriteView &view, std::vector<Result<BuildResult>> builds,
                                                                 const std::vector<std::string> &paths)
    {
        std::vector<Error> errors;
        std::set<std::string> names;
        for (std::size_t i = 0; i < builds.size(); ++i)
        {
            if (!builds[i])
            {
                errors.push_back(builds[i].error());
                continue;
            }
            const BuildResult &built = *builds[i];
            errors.insert(errors.end(), built.errors.begin(), built.errors.end());
            if (built.libraries.empty())
                errors.push_back(Error{"STA-LIB-012", std::format("{}: has no library group", i < paths.size() ? paths[i] : "")});
            for (const LibraryBuild &library : built.libraries)
                if (!names.insert(library.data.name).second)
                    errors.push_back(Error{"STA-LIB-011", std::format("library {} is read twice", library.data.name)});
        }
        if (!errors.empty())
            return std::unexpected(std::move(errors));

        LoadResult result;
        const le::Root &root = view.root();
        std::vector<std::string> in_order;
        for (const auto &built : builds)
            for (const LibraryBuild &library : built->libraries)
                in_order.push_back(library.data.name);
        for (const std::string &name : in_order)
        {
            const le::StaLibraryId old = root.get_sta_library_by_name(name);
            if (!root.get_sta_library(old))
                continue;
            if (!view.delete_sta_library(old))
                return std::unexpected(std::vector<Error>{{"STA-LIB-013", std::format("library {} couldn't be deleted", name)}});
            result.replaced.push_back(name);
        }
        for (auto &built : builds)
            for (LibraryBuild &library : built->libraries)
            {
                auto id = create_library(view, std::move(library));
                if (!id)
                {
                    // Libraries aren't undoable: remove those this call made.
                    for (le::StaLibraryId made : result.libraries)
                        (void)view.delete_sta_library(made);
                    return std::unexpected(std::vector<Error>{id.error()});
                }
                result.libraries.push_back(*id);
            }
        return result;
    }
}
