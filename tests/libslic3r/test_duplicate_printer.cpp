#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/catch_message.hpp>

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>

#include <algorithm>
#include <string>
#include <vector>

#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"

#include "test_utils.hpp"

using namespace Slic3r;

namespace {

namespace fs = boost::filesystem;

// A built-in printer with a 0.4 and a 0.6 nozzle, one process for each, and an empty user folder.
struct DuplicateFixture
{
    ScopedTemporaryDir tmp{"orca-duplicate-printer"};
    std::string        previous{data_dir()};
    PresetBundle       bundle;
    std::string        error;

    DuplicateFixture()
    {
        set_data_dir(tmp.path().string());
        fs::create_directories(tmp.path() / PRESET_USER_DIR);
        bundle.load_user_presets(DEFAULT_USER_FOLDER_NAME, ForwardCompatibilitySubstitutionRule::Disable);
        add_printer("Stock 0.4 nozzle", "0.4", 0.4, 0.8, "Fine @Stock 0.4");
        add_printer("Stock 0.6 nozzle", "0.6", 0.6, 1.2, "Coarse @Stock 0.6");
        add_process("Fine @Stock 0.4", "Stock 0.4 nozzle", 0.2);
        add_process("Coarse @Stock 0.6", "Stock 0.6 nozzle", 0.3);
    }
    ~DuplicateFixture() { set_data_dir(previous); }

    void make_system(PresetCollection &collection, const std::string &name)
    {
        for (Preset &preset : collection)
            if (preset.name == name) {
                preset.is_system   = true;
                preset.is_external = false;
            }
    }

    void add_printer(const std::string &name, const std::string &variant, double nozzle, double retraction, const std::string &process)
    {
        DynamicPrintConfig config(bundle.printers.default_preset().config);
        config.option<ConfigOptionString>("printer_model", true)->value         = "Stock";
        config.option<ConfigOptionString>("printer_variant", true)->value       = variant;
        config.option<ConfigOptionString>("default_print_profile", true)->value = process;
        config.option<ConfigOptionString>("machine_start_gcode", true)->value   = "STOCK_START";
        config.option<ConfigOptionFloats>("nozzle_diameter", true)->values      = {nozzle};
        config.set_deserialize_strict("retraction_length", std::to_string(retraction));
        bundle.printers.load_preset(std::string(), name, config, false);
        make_system(bundle.printers, name);
    }

    void add_process(const std::string &name, const std::string &printer, double layer_height)
    {
        DynamicPrintConfig config(bundle.prints.default_preset().config);
        config.option<ConfigOptionStrings>("compatible_printers", true)->values = {printer};
        config.option<ConfigOptionFloat>("layer_height", true)->value           = layer_height;
        bundle.prints.load_preset(std::string(), name, config, false);
        make_system(bundle.prints, name);
    }

    // The user's own version of the 0.4 nozzle printer.
    void add_user_printer(const std::string &name, const std::string &inherits)
    {
        DynamicPrintConfig config(bundle.printers.find_preset("Stock 0.4 nozzle")->config);
        config.option<ConfigOptionString>("inherits", true)->value            = inherits;
        config.option<ConfigOptionString>("machine_start_gcode", true)->value = "MY_START";
        config.set_deserialize_strict("retraction_length", "0.5");
        Preset &preset     = bundle.printers.load_preset(std::string(), name, config, false);
        preset.is_external = false;
    }

    const DynamicPrintConfig &printer(const std::string &name)
    {
        const Preset *preset = bundle.printers.find_preset(name);
        REQUIRE(preset != nullptr);
        return preset->config;
    }
};

} // namespace

TEST_CASE_METHOD(DuplicateFixture, "A duplicated printer keeps nozzle switching inside the copy", "[Preset][DuplicatePrinter]")
{
    REQUIRE(bundle.duplicate_printer("Stock 0.4 nozzle", "Mine", error) == "Mine 0.4 nozzle");
    bundle.printers.select_preset_by_name("Mine 0.4 nozzle", true);

    const Preset *other = bundle.get_similar_printer_preset({}, "0.6");
    REQUIRE(other != nullptr);
    CHECK(other->name == "Mine 0.6 nozzle");
    CHECK(bundle.printers.diameters_of_selected_printer() == std::vector<std::string>{"0.4", "0.6"});
    CHECK(printer("Mine 0.6 nozzle").opt_string("default_print_profile") == "Coarse @Mine 0.6 nozzle");
}

TEST_CASE_METHOD(DuplicateFixture, "Saving the shared printer changes every nozzle size of the copy", "[Preset][DuplicatePrinter]")
{
    REQUIRE_FALSE(bundle.duplicate_printer("Stock 0.4 nozzle", "Mine", error).empty());
    bundle.printers.select_preset_by_name("Mine - All nozzles", true);
    bundle.printers.get_edited_preset().config.option<ConfigOptionString>("machine_end_gcode", true)->value = "SHARED_END";
    bundle.printers.save_current_preset("Mine - All nozzles");

    CHECK(printer("Mine 0.4 nozzle").opt_string("machine_end_gcode") == "SHARED_END");
    CHECK(printer("Mine 0.6 nozzle").opt_string("machine_end_gcode") == "SHARED_END");
    CHECK(printer("Stock 0.6 nozzle").opt_string("machine_end_gcode") != "SHARED_END");
    CHECK(printer("Mine 0.6 nozzle").opt_serialize("nozzle_diameter") == "0.6");
}

TEST_CASE_METHOD(DuplicateFixture, "The user's changes reach every nozzle size except where the vendor tunes per nozzle",
                 "[Preset][DuplicatePrinter]")
{
    // An imported profile names the built-in model without inheriting from it.
    const bool imported = GENERATE(false, true);
    CAPTURE(imported);
    add_user_printer("Custom", imported ? "" : "Stock 0.4 nozzle");
    REQUIRE(bundle.duplicate_printer("Custom", "Mine", error) == "Mine 0.4 nozzle");

    CHECK(printer("Mine 0.4 nozzle").opt_string("machine_start_gcode") == "MY_START");
    CHECK(printer("Mine 0.6 nozzle").opt_string("machine_start_gcode") == "MY_START");
    CHECK(printer("Mine 0.4 nozzle").opt_serialize("retraction_length") == "0.5");
    CHECK(printer("Mine 0.6 nozzle").opt_serialize("retraction_length") == "1.2");
}

TEST_CASE_METHOD(DuplicateFixture, "A duplicated printer loads from disk with the same settings", "[Preset][DuplicatePrinter]")
{
    REQUIRE_FALSE(bundle.duplicate_printer("Stock 0.4 nozzle", "Mine", error).empty());

    PresetBundle reloaded;
    reloaded.load_user_presets(DEFAULT_USER_FOLDER_NAME, ForwardCompatibilitySubstitutionRule::Disable);
    for (const std::string name : {"Mine - All nozzles", "Mine 0.4 nozzle", "Mine 0.6 nozzle"}) {
        CAPTURE(name);
        const Preset *preset = reloaded.printers.find_preset(name);
        REQUIRE(preset != nullptr);
        CHECK(preset->config.opt_string("machine_start_gcode") == "STOCK_START");
        CHECK(preset->config.opt_serialize("retraction_length") == printer(name).opt_serialize("retraction_length"));
    }
    const Preset *process = reloaded.prints.find_preset("Coarse @Mine 0.6 nozzle");
    REQUIRE(process != nullptr);
    CHECK(process->config.option<ConfigOptionStrings>("compatible_printers")->values == std::vector<std::string>{"Mine 0.6 nozzle"});
}

TEST_CASE_METHOD(DuplicateFixture, "A name that is already used is refused without writing presets", "[Preset][DuplicatePrinter]")
{
    REQUIRE_FALSE(bundle.duplicate_printer("Stock 0.4 nozzle", "Mine", error).empty());
    const size_t before = bundle.printers.size();

    CHECK(bundle.duplicate_printer("Mine 0.4 nozzle", "mine", error).empty());
    CHECK_FALSE(error.empty());
    CHECK(bundle.printers.size() == before);
}
