// Refract test: per-map script for the unit-test "map" rf_unit (original test script).
::map_script_ran <- ("mapspawn_ran" in getroottable()) ? "after mapspawn" : "before mapspawn";
