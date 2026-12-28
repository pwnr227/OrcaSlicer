#include <catch2/catch_all.hpp>

#include <string>

#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/Utils/FarmPrinter.hpp"

using namespace Slic3r;
using Catch::Matchers::WithinAbs;

TEST_CASE("Farm host addresses", "[Farm]")
{
    CHECK(farm_host_key("http://192.168.1.5:80/") == "192.168.1.5");
    CHECK(farm_host_key("192.168.1.5") == "192.168.1.5");
    CHECK(farm_host_key("Voron.local:7125") == "voron.local:7125");
    CHECK(farm_host_key("https://p:443") == "p");
    CHECK(farm_host_key("  ").empty());
    CHECK(farm_api_url("192.168.1.5:7125") == "http://192.168.1.5:7125");
    CHECK(farm_api_url("https://p/") == "https://p");
    CHECK(farm_api_url("http://[fe80::1]:7125") == "http://[fe80::1]:7125");
    // Mainsail is on the standard web port, not on Moonraker's.
    CHECK(farm_web_url("192.168.1.5:7125", "") == "http://192.168.1.5");
    CHECK(farm_web_url("192.168.1.5:7125", "farm.lan/voron/") == "http://farm.lan/voron");
}

TEST_CASE("Farm printer names drop the nozzle size", "[Farm]")
{
    CHECK(farm_printer_name({ "Xiao Chimchar 0.15 nozzle", "Xiao Chimchar 0.4 nozzle" }) == "Xiao Chimchar");
    CHECK(farm_printer_name({ "CC1 0.4 nozzle - Cosmos AFC", "Elegoo Centauri Carbon 0.4 nozzle - Cosmos",
                              "Elegoo Centauri Carbon 0.8 nozzle - Cosmos AFC" }) == "Elegoo Centauri Carbon");
    CHECK(farm_printer_name({ "My printer" }) == "My printer");
    CHECK(farm_nozzle_text(0.4) == "0.4");
    CHECK(farm_nozzle_text(0.15) == "0.15");
    CHECK(farm_nozzle_text(1.0) == "1.0");
}

TEST_CASE("Farm printers group the presets of one host", "[Farm]")
{
    PresetBundle bundle;
    auto add = [&bundle](const std::string &name, const std::string &host, double nozzle, PrintHostType type = htMoonraker) {
        DynamicPrintConfig config = bundle.printers.default_preset().config;
        config.set_key_value("host_type", new ConfigOptionEnum<PrintHostType>(type));
        config.set_key_value("print_host", new ConfigOptionString(host));
        config.set_key_value("nozzle_diameter", new ConfigOptionFloats{ nozzle });
        bundle.printers.load_preset("", name, config, false).is_visible = true;
    };
    add("Voron 0.6 nozzle", "10.0.0.1:7125", 0.6);
    add("Voron 0.4 nozzle", "http://10.0.0.1:7125/", 0.4);
    add("Ender 0.4 nozzle", "10.0.0.2", 0.4);
    add("Octo 0.4 nozzle", "10.0.0.3", 0.4, htOctoPrint);
    add("No host 0.4 nozzle", "", 0.4);

    const auto printers = collect_farm_printers(bundle);
    REQUIRE(printers.size() == 2);
    CHECK(printers[0].name == "Ender");
    CHECK(printers[1].name == "Voron");
    CHECK(printers[1].api_url == "http://10.0.0.1:7125");
    CHECK(printers[1].web_url == "http://10.0.0.1");
    CHECK(printers[1].nozzles() == std::vector<double>{ 0.4, 0.6 });
    CHECK(printers[1].has_preset("Voron 0.6 nozzle"));
    CHECK_FALSE(printers[1].has_preset("Ender 0.4 nozzle"));
    CHECK_THAT(printers[1].nozzle_of("Voron 0.6 nozzle"), WithinAbs(0.6, 1e-9));
}

TEST_CASE("Farm status from Moonraker", "[Farm]")
{
    // As a Klipper printer answers it.
    const FarmStatus st = parse_farm_status(R"({"result":{"eventtime":1.0,"status":{
        "print_stats":{"filename":"part.gcode","print_duration":6600.0,"state":"printing","message":"",
                       "info":{"total_layer":290,"current_layer":85}},
        "virtual_sdcard":{"progress":0.62},"display_status":{"progress":0.66,"message":""},
        "extruder":{"temperature":210.5,"target":210.0},"heater_bed":{"temperature":60.1,"target":60.0},
        "webhooks":{"state":"ready","state_message":"Printer is ready"}}}})");
    CHECK(st.printing());
    CHECK_FALSE(st.can_start());
    CHECK(st.filename == "part.gcode");
    CHECK(st.layer == 85);
    CHECK(st.total_layers == 290);
    CHECK_THAT(st.progress, WithinAbs(0.66, 1e-9));
    CHECK_THAT(st.nozzle_target, WithinAbs(210., 1e-9));
    CHECK_THAT(st.seconds_left(), WithinAbs(3400., 1.));

    SECTION("nulls, as an idle printer sends") {
        const FarmStatus idle = parse_farm_status(R"({"result":{"status":{"print_stats":{"state":"standby","filename":"",
            "info":{"total_layer":null,"current_layer":null}},"display_status":{"progress":0.0,"message":null}}}})");
        CHECK(idle.can_start());
        CHECK(idle.total_layers == 0);
        CHECK(idle.seconds_left() < 0);
    }
    SECTION("Klipper shut down") {
        const FarmStatus down = parse_farm_status(R"({"result":{"status":{"print_stats":{"state":"standby"},
            "webhooks":{"state":"shutdown","state_message":"MCU shutdown"}}}})");
        CHECK(down.online);
        CHECK(down.state == "error");
        CHECK(down.message == "MCU shutdown");
        CHECK_FALSE(down.can_start());
    }
    SECTION("not Moonraker") {
        CHECK_FALSE(parse_farm_status("<html></html>").online);
        CHECK_FALSE(parse_farm_status("[]").online);
        CHECK_FALSE(parse_farm_status("").online);
    }
}

TEST_CASE("Farm camera address", "[Farm]")
{
    CHECK(parse_farm_camera(R"({"result":{"webcams":[{"enabled":false,"snapshot_url":"/off"},
        {"enabled":true,"snapshot_url":"/webcam/?action=snapshot"}]}})", "http://p") == "http://p/webcam/?action=snapshot");
    CHECK(parse_farm_camera(R"({"result":{"webcams":[{"snapshot_url":"http://p:8080/snapshot"}]}})", "http://p") == "http://p:8080/snapshot");
    CHECK(parse_farm_camera(R"({"result":{"webcams":[]}})", "http://p").empty());
    CHECK(parse_farm_camera("nope", "http://p").empty());
}
