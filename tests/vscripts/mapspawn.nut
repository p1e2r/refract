// Refract test: global script run at every map spawn (original test script, not from any game).
::mapspawn_ran <- true;
::spawn_count <- ("spawn_count" in getroottable()) ? ::spawn_count + 1 : 1;
