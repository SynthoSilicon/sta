// The documents name everything there is: every class and field of the schema and every
// computed property in OBJECTS.md, every option in COMMANDS.md, and every message id of
// the sources in MESSAGES.md. tests/tcl/docs_test.tcl does the commands.

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "generated/database/schema_version.hpp"

namespace
{
    const std::filesystem::path root = std::filesystem::path(STA_TEST_DATA_DIR).parent_path().parent_path();

    std::string read(const std::filesystem::path &path)
    {
        std::ifstream in(path);
        EXPECT_TRUE(in) << path;
        std::stringstream out;
        out << in.rdbuf();
        return out.str();
    }

    std::set<std::string> found(const std::string &text, const char *pattern, int group = 0)
    {
        std::set<std::string> out;
        const std::regex regex(pattern);
        for (std::sregex_iterator i(text.begin(), text.end(), regex), end; i != end; ++i)
            out.insert((*i)[group].str());
        return out;
    }

    struct Class
    {
        std::string name;
        std::vector<std::string> fields;
    };
    // Those of sta's schema but its enums, and without the lists of children: they are
    // the children's own classes.
    std::vector<Class> classes()
    {
        std::string json;
        for (const le::schema_info::ExtensionSchema &schema : le::schema_info::kExtensions)
            if (std::string_view(schema.name) == "sta")
                json = schema.descriptor_json;
        std::vector<Class> out;
        bool taken = false;
        const std::regex named(R"re(\{"name": ?"(\w+)", ?"kind": ?"(\w+)")re");
        for (std::sregex_iterator i(json.begin(), json.end(), named), end; i != end; ++i)
        {
            const std::string name = (*i)[1], kind = (*i)[2];
            if (name.starts_with("Sta"))
            {
                if ((taken = kind != "enum"))
                    out.push_back({name, {}});
            }
            else if (taken && kind != "child" && kind != "parent")
                out.back().fields.push_back(name);
        }
        return out;
    }
}

TEST(Docs, EveryClassAndField)
{
    const std::string objects = read(root / "docs" / "OBJECTS.md");
    const std::string options = read(root / "docs" / "COMMANDS.md");
    // By section, so that a field counts where its class is.
    std::vector<std::string> sections;
    for (std::size_t at = 0; at < objects.size();)
    {
        const std::size_t next = std::min({objects.find("\n## ", at + 1), objects.find("\n### ", at + 1), objects.size()});
        sections.push_back(objects.substr(at, next - at));
        at = next;
    }
    const std::vector<Class> all = classes();
    EXPECT_GT(all.size(), 50u);
    for (const Class &klass : all)
    {
        std::string about;
        for (const std::string &section : sections)
            if (section.contains("`" + klass.name + "`") || section.contains("### " + klass.name))
                about += section;
        EXPECT_FALSE(about.empty()) << klass.name << " isn't in OBJECTS.md";
        for (const std::string &field : klass.fields)
        {
            // Every constraint has these, and an option is in COMMANDS.md.
            const bool elsewhere = field == "source" || field == "sequence" || (klass.name == "StaAnalysis" && options.contains("`" + field + "`"));
            // `slew_...` stands for the fields that begin so.
            const std::string family = "`" + field.substr(0, field.find('_')) + "_...`";
            EXPECT_TRUE(elsewhere || about.contains("`" + field + "`") || about.contains(family)) << klass.name << "." << field << " isn't in OBJECTS.md";
        }
    }
}

TEST(Docs, EveryComputedProperty)
{
    const std::string objects = read(root / "docs" / "OBJECTS.md");
    const auto properties = found(read(root / "src" / "results" / "properties.cpp"), R"re("(sta_[a-z_]+)")re", 1);
    EXPECT_GT(properties.size(), 20u);
    for (const std::string &property : properties)
        EXPECT_TRUE(objects.contains("`" + property + "`")) << property << " isn't in OBJECTS.md";
}

TEST(Docs, EveryMessage)
{
    const char *const id = R"re(STA-[A-Z]{2,3}-\d{3})re";
    const auto documented = found(read(root / "docs" / "MESSAGES.md"), R"re(\n\| `?(STA-[A-Z]{2,3}-\d{3}))re", 1);
    std::set<std::string> given;
    for (const char *directory : {"src", "tcl"})
        for (const auto &file : std::filesystem::recursive_directory_iterator(root / directory))
            if (file.is_regular_file())
                given.merge(found(read(file.path()), id));
    EXPECT_GT(given.size(), 100u);
    for (const std::string &message : given)
        EXPECT_TRUE(documented.contains(message)) << message << " isn't in MESSAGES.md";
    for (const std::string &message : documented)
        EXPECT_TRUE(given.contains(message)) << message << " is in MESSAGES.md, and nothing gives it";
}
