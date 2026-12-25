// Medium-tier Sparring Bot (中档陪练):
// - Solid balanced tactics: 0.3s velocity-lead aiming, Fire charging, Ice lobbing,
//   Water Sprayer placement, and basic Melee dash/push — but fixed roster & no Scout relay tower network.
#include "../src/bot_sdk.hpp"
#include "../src/builtin_bots.hpp"

int main() {
    elemwar::ArchetypeBot bot("sparring_medium", elemwar::Roster{{5, 12, 12, 11, 10}}, 0.92f, false);
    return elemwar::run_stdio_bot(bot);
}
