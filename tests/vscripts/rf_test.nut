// Refract integration test for the synthetic map rf_test_chamber (original test script).
// Run inside rf_relay's scope:  vscript EntFire("rf_relay", "RunScriptFile", "rf_test")
printl("RFTEST loaded in the scope of " + self.GetName() + " on " + GetMapName());

::rf_pressed <- 0;
::rf_thinks <- 0;

local door = Entities.FindByName(null, "rf_door");
local button = Entities.FindByName(null, "rf_button");
local cube = Entities.FindByClassname(null, "prop_weighted_cube");
local player = GetPlayer();
printl("RFTEST find door=" + (door != null) + " class=" + door.GetClassname() + " button=" + (button != null)
       + " cube=" + (cube != null) + " player=" + (player != null && player.IsPlayer()));
printl("RFTEST cube origin " + cube.GetOrigin().ToKVString() + " player origin " + player.GetOrigin().ToKVString());

// ConnectOutput: the callback runs in the button's scope with activator/caller set
button.ValidateScriptScope();
button.GetScriptScope().OnPressedCallback <- function() {
    ::rf_pressed++;
    printl("RFTEST button pressed by " + activator + " (caller " + caller.GetName() + ")");
}
button.ConnectOutput("OnPressed", "OnPressedCallback");

// think function on the relay
function RelayThink() {
    ::rf_thinks++;
    return 0.25;
}
AddThinkToEnt(self, "RelayThink");

// open the door through the I/O system
EntFire("rf_door", "Open", "", 0.0, null);
ScriptPrintMessageCenterAll("Refract VScript test running");
