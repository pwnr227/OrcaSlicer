#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

#include "libslic3r/Config.hpp"
#include "libslic3r/PlatePresetOverride.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"

using namespace Slic3r;

namespace {

const Pointfs project_bed { { 0., 0. }, { 256., 0. }, { 256., 256. }, { 0., 256. } };
const Pointfs other_bed   { { 0., 0. }, { 180., 0. }, { 180., 180. }, { 0., 180. } };

// A bundle whose selected printer has `project_bed`, plus an unselected "Other Printer" with
// `other_bed`, a printer with two extruders and a process preset with a 0.12 mm layer height.
struct Fixture
{
    PresetBundle bundle;

    Fixture()
    {
        DynamicPrintConfig &project_printer = bundle.printers.get_edited_preset().config;
        project_printer.set_key_value("printable_area", new ConfigOptionPoints(project_bed));
        project_printer.set_key_value("printable_height", new ConfigOptionFloat(250.));
        project_printer.set_key_value("machine_start_gcode", new ConfigOptionString("; project start"));

        DynamicPrintConfig other = bundle.printers.default_preset().config;
        other.set_key_value("printable_area", new ConfigOptionPoints(other_bed));
        other.set_key_value("printable_height", new ConfigOptionFloat(180.));
        other.set_key_value("machine_start_gcode", new ConfigOptionString("; other start"));
        bundle.printers.load_preset(std::string(), "Other Printer", other, false);

        DynamicPrintConfig dual = bundle.printers.default_preset().config;
        dual.set_key_value("nozzle_diameter", new ConfigOptionFloats({ 0.4, 0.4 }));
        bundle.printers.load_preset(std::string(), "Dual Printer", dual, false);

        DynamicPrintConfig fine = bundle.prints.default_preset().config;
        fine.set_key_value("layer_height", new ConfigOptionFloat(0.12));
        bundle.prints.load_preset(std::string(), "Fine Process", fine, false);

        bundle.prints.get_edited_preset().config.set_key_value("layer_height", new ConfigOptionFloat(0.2));
        bundle.filaments.get_edited_preset().config.set_key_value("filament_type", new ConfigOptionStrings({ "PETG" }));
    }
};

} // namespace

TEST_CASE("A plate printer replaces the printer settings and keeps the others", "[PlatePresetOverride]")
{
    Fixture            f;
    DynamicPrintConfig config = f.bundle.full_config();
    const std::vector<std::string> colours = config.option<ConfigOptionStrings>("filament_colour")->values;

    const PlatePresetOverride override_ { "Other Printer", {} };
    REQUIRE(apply_plate_preset_override(f.bundle, override_, config) == PlatePresetOverrideStatus::Ok);

    CHECK(config.option<ConfigOptionPoints>("printable_area")->values == other_bed);
    CHECK(config.opt_float("printable_height") == 180.);
    CHECK(config.opt_string("machine_start_gcode") == "; other start");
    CHECK(config.opt_string("printer_settings_id") == "Other Printer");
    // The process, the filaments and the project settings stay the project's.
    CHECK(config.opt_float("layer_height") == 0.2);
    CHECK(config.option<ConfigOptionStrings>("filament_type")->values == std::vector<std::string>{ "PETG" });
    CHECK(config.option<ConfigOptionStrings>("filament_colour")->values == colours);
}

TEST_CASE("A plate process replaces the process settings only", "[PlatePresetOverride]")
{
    Fixture            f;
    DynamicPrintConfig config = f.bundle.full_config();

    const PlatePresetOverride override_ { {}, "Fine Process" };
    REQUIRE(apply_plate_preset_override(f.bundle, override_, config) == PlatePresetOverrideStatus::Ok);

    CHECK(config.opt_float("layer_height") == 0.12);
    CHECK(config.opt_string("print_settings_id") == "Fine Process");
    CHECK(config.option<ConfigOptionPoints>("printable_area")->values == project_bed);
    CHECK(config.opt_string("machine_start_gcode") == "; project start");
}

TEST_CASE("A plate without presets of its own leaves the project config alone", "[PlatePresetOverride]")
{
    Fixture                  f;
    const DynamicPrintConfig project = f.bundle.full_config();
    DynamicPrintConfig       config  = project;

    CHECK(apply_plate_preset_override(f.bundle, PlatePresetOverride {}, config) == PlatePresetOverrideStatus::None);
    CHECK(config == project);
    CHECK(plate_preset_override_error(PlatePresetOverrideStatus::None, PlatePresetOverride {}).empty());
}

TEST_CASE("A plate preset that cannot be applied leaves the project config alone and is reported", "[PlatePresetOverride]")
{
    Fixture                  f;
    const DynamicPrintConfig project = f.bundle.full_config();

    struct Case
    {
        PlatePresetOverride       override_;
        PlatePresetOverrideStatus status;
        std::string               named;
    };
    const std::vector<Case> cases {
        { { "Missing Printer", {} }, PlatePresetOverrideStatus::PrinterNotFound, "Missing Printer" },
        { { {}, "Missing Process" }, PlatePresetOverrideStatus::ProcessNotFound, "Missing Process" },
        { { "Dual Printer", {} }, PlatePresetOverrideStatus::ExtruderCountMismatch, "Dual Printer" },
        // A missing process is reported even when the printer resolves.
        { { "Other Printer", "Missing Process" }, PlatePresetOverrideStatus::ProcessNotFound, "Missing Process" },
    };
    for (const Case &c : cases) {
        DYNAMIC_SECTION(c.named)
        {
            DynamicPrintConfig config = project;
            CHECK(apply_plate_preset_override(f.bundle, c.override_, config) == c.status);
            CHECK(config == project);
            CHECK(plate_preset_override_error(c.status, c.override_).find(c.named) != std::string::npos);
        }
    }
}

TEST_CASE("A printer model outside the BBL bundle is not a BBL printer", "[PlatePresetOverride]")
{
    PresetBundle bundle;
    CHECK_FALSE(is_bbl_printer_model(bundle, ""));
    CHECK_FALSE(is_bbl_printer_model(bundle, "Acme One"));
}

namespace {

void add_printer(PresetBundle &bundle, const std::string &name, const std::string &host, const std::string &key = {})
{
    DynamicPrintConfig config = bundle.printers.default_preset().config;
    config.set_key_value("host_type", new ConfigOptionEnum<PrintHostType>(htMoonraker));
    config.set_key_value("print_host", new ConfigOptionString(host));
    config.set_key_value("printhost_apikey", new ConfigOptionString(key));
    bundle.printers.load_preset(std::string(), name, config, false);
}

// The project is for the Voron, as if it were selected in the sidebar.
struct SendFixture
{
    PresetBundle bundle;

    SendFixture()
    {
        add_printer(bundle, "Voron 0.4", "192.168.1.10");
        add_printer(bundle, "Voron 0.6", "192.168.1.10");
        add_printer(bundle, "Centauri", "192.168.1.20");
        add_printer(bundle, "No Address", "");
        bundle.printers.select_preset_by_name("Voron 0.4", true);
    }
};

} // namespace

TEST_CASE("A plate is sent to its own printer", "[PlatePresetOverride]")
{
    SendFixture f;

    const PlateSendTarget own = find_plate_send_target(f.bundle, { { "Centauri", {} } });
    REQUIRE(own.status == PlateSendStatus::Ok);
    CHECK(own.printer->config.opt_string("print_host") == "192.168.1.20");
    CHECK_FALSE(own.project_machine);

    const PlateSendTarget project = find_plate_send_target(f.bundle, { {} });
    REQUIRE(project.status == PlateSendStatus::Ok);
    CHECK(project.printer->config.opt_string("print_host") == "192.168.1.10");
    CHECK(project.project_machine);
    CHECK(plate_send_error(project).empty());
}

TEST_CASE("Plates for different printers are not sent together", "[PlatePresetOverride]")
{
    SendFixture f;
    CHECK(find_plate_send_target(f.bundle, { {}, { "Centauri", {} } }).status == PlateSendStatus::DifferentPrinters);
    CHECK(find_plate_send_target(f.bundle, { { "Centauri", {} }, {} }).status == PlateSendStatus::DifferentPrinters);

    // Another nozzle size of the same machine.
    const PlateSendTarget nozzles = find_plate_send_target(f.bundle, { {}, { "Voron 0.6", {} } });
    CHECK(nozzles.status == PlateSendStatus::Ok);
    CHECK(nozzles.project_machine);
}

TEST_CASE("One address with different keys is not one machine", "[PlatePresetOverride]")
{
    SendFixture f;
    add_printer(f.bundle, "Shared A", "https://farm.example", "a");
    add_printer(f.bundle, "Shared B", "https://farm.example", "b");
    CHECK(find_plate_send_target(f.bundle, { { "Shared A", {} }, { "Shared B", {} } }).status == PlateSendStatus::DifferentPrinters);
}

TEST_CASE("A plate without a usable printer connection is not sent", "[PlatePresetOverride]")
{
    SendFixture f;

    const PlateSendTarget missing = find_plate_send_target(f.bundle, { { "Missing Printer", {} } });
    CHECK(missing.status == PlateSendStatus::PrinterNotFound);
    CHECK(missing.printer == nullptr);
    CHECK(plate_send_error(missing).find("Missing Printer") != std::string::npos);

    const PlateSendTarget no_address = find_plate_send_target(f.bundle, { { "No Address", {} } });
    CHECK(no_address.status == PlateSendStatus::NoConnection);
    CHECK(plate_send_error(no_address).find("No Address") != std::string::npos);
}

TEST_CASE("Plates for another machine than the project's are recognised", "[PlatePresetOverride]")
{
    SendFixture f;
    CHECK_FALSE(uses_other_machines(f.bundle, {}));
    CHECK_FALSE(uses_other_machines(f.bundle, { {}, { "Voron 0.4", {} }, { "Voron 0.6", {} } }));
    CHECK(uses_other_machines(f.bundle, { {}, { "Centauri", {} } }));
    CHECK(uses_other_machines(f.bundle, { { "Missing Printer", {} } }));
}

TEST_CASE("Process edits of a plate replace its process settings only", "[PlatePresetOverride]")
{
    Fixture            f;
    DynamicPrintConfig edits;
    edits.set_key_value("wall_loops", new ConfigOptionInt(7));
    // Not a process setting, so it must not reach the printer's.
    edits.set_key_value("machine_start_gcode", new ConfigOptionString("; edit"));

    DynamicPrintConfig        config = f.bundle.full_config();
    const PlatePresetOverride override_ { "Other Printer", "Fine Process" };
    REQUIRE(apply_plate_preset_override(f.bundle, override_, config, &edits) == PlatePresetOverrideStatus::Ok);
    CHECK(config.opt_int("wall_loops") == 7);
    CHECK(config.opt_float("layer_height") == 0.12);
    CHECK(config.opt_string("machine_start_gcode") == "; other start");
}

TEST_CASE("An edit of one entry of a process setting keeps the other entries", "[PlatePresetOverride]")
{
    const double       nil = ConfigOptionFloatsNullable::nil_value();
    DynamicPrintConfig config;
    config.set_key_value("outer_wall_speed", new ConfigOptionFloatsNullable({ 100., 200. }));
    DynamicPrintConfig edits;
    edits.set_key_value("outer_wall_speed", new ConfigOptionFloatsNullable({ nil, 50. }));

    apply_process_edits(config, edits);
    CHECK(config.option<ConfigOptionFloatsNullable>("outer_wall_speed")->values == std::vector<double>{ 100., 50. });
}

TEST_CASE("Process edits survive being stored as text", "[PlatePresetOverride]")
{
    DynamicPrintConfig edits;
    CHECK(store_process_edits(edits).empty());
    CHECK(load_process_edits({}).empty());

    edits.set_key_value("wall_loops", new ConfigOptionInt(7));
    edits.set_key_value("outer_wall_speed", new ConfigOptionFloatsNullable({ ConfigOptionFloatsNullable::nil_value(), 50. }));
    edits.set_key_value("filename_format", new ConfigOptionString("a \"b\"\n{layer_height}.gcode"));
    const DynamicPrintConfig loaded = load_process_edits(store_process_edits(edits));
    CHECK(loaded.keys() == edits.keys());
    CHECK(store_process_edits(loaded) == store_process_edits(edits));
    CHECK(loaded.opt_string("filename_format") == edits.opt_string("filename_format"));

    // Written by another version, or damaged.
    CHECK(load_process_edits("{\"no_such_setting\":\"1\",\"printable_height\":\"9\",\"wall_loops\":\"3\"}").keys() == std::vector<std::string>{ "wall_loops" });
    CHECK(load_process_edits("{broken").empty());
}

TEST_CASE("The process a plate starts from is its own, or the project's with unsaved edits", "[PlatePresetOverride]")
{
    Fixture f;
    CHECK(plate_process_base(f.bundle, {}) == nullptr);
    CHECK(plate_process_base(f.bundle, { {}, "Gone" }) == nullptr);

    const Preset *own = plate_process_base(f.bundle, { "Other Printer", "Fine Process" });
    REQUIRE(own != nullptr);
    CHECK(own->name == "Fine Process");

    const Preset *project = plate_process_base(f.bundle, { "Other Printer", {} });
    REQUIRE(project != nullptr);
    CHECK(project->config.opt_float("layer_height") == 0.2);
}
