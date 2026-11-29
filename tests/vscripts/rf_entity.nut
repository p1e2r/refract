// Refract test: entity-scope script for the logic_script "rf_scripted" (original test script).
thinks <- 0;
spawned <- false;
presses <- 0;
lastActivator <- null;

function OnPostSpawn() {
    spawned = true;
    self.ConnectOutput("OnUser1", "OnUser1Fired");
}

function Think() {
    thinks++;           // no return value: called again in 0.1 s
}

function OnUser1Fired() {
    presses++;
    lastActivator = activator;
}

function Hello() {
    ::hello_from <- self.GetName();
}

function BadThink() {
    return undefined_thing + 1;
}
