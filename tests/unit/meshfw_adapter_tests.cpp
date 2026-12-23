// The parts of adapters/meshfw that need no Zephyr: command matching, trial guard, slot B split.
#include "test.h"
#include <helpers/MeshfwTrialGuard.h>
#include <meshfw_layout.h>

TEST(meshfw_commands, "UNIT-MESHFW-001", "fw commands match whole words; the forwarder's fwd is not one") {
    for (const char *c : {"fw", "fw get 1.19.1", "fw load 0 a1", "set fw.lock usb", "get fw.duty"}) CHECK(meshfwIsCommand(c));
    for (const char *c : {"fwd", "fwd add a b", "fwx", "get fwd", "set fwd.x 1", "set fw", "get fw", "f", "", "firmware"}) {
        CHECK(!meshfwIsCommand(c));
    }
}
TEST(meshfw_guard, "UNIT-MESHFW-002", "A trial refuses resets and radio changes without force, and storage loss always") {
    for (const char *c : {"reboot", "clkreboot", "poweroff", "shutdown", "start ota", "start dfu", "rebooting",
                          "tempradio 869.6,62.5,8,5,10", "set radio 869.618,62.5,8,5", "set freq 869.6"}) {
        CHECK(meshfwTrialGuard(c) == MESHFW_NEEDS_FORCE);
    }
    for (const char *c : {"erase", "erase force", "set prv.key 00"}) CHECK(meshfwTrialGuard(c) == MESHFW_NEVER);
    for (const char *c : {"ver", "get radio", "set radio.rxgain on", "set name reboot", "advert", "stop ota", "fw back"}) {
        CHECK(meshfwTrialGuard(c) == MESHFW_ALLOW);
    }
}
TEST(meshfw_force, "UNIT-MESHFW-003", "force is a word at the end of the line and is cut off") {
    char a[] = "reboot force", b[] = "reboot", c[] = "set name reinforce", d[] = " force";
    CHECK(meshfwTakeForce(a) && std::string(a) == "reboot");
    CHECK(!meshfwTakeForce(b) && !meshfwTakeForce(c) && !meshfwTakeForce(d));
    CHECK(std::string(c) == "set name reinforce");
}
TEST(meshfw_split, "UNIT-MESHFW-004", "Image, one page for the loader, room to grow and package always fit slot B") {
    CHECK(meshfw_store_pages(81, 72) == 6 && meshfw_store_pages(81, 78) == 2);
    for (uint32_t image = 0; image < 100; image++) {
        uint32_t store = meshfw_store_pages(81, image);
        CHECK(image >= 80 ? store == 0 : image + 1 + store <= 81);
        CHECK(image >= 80 || 80 - store >= image);
    }
}
