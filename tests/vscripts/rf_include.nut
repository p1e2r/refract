// Refract test: included into another scope (original test script).
included_value <- 42;
slow <- 0;

function SlowThink() {
    slow++;
    return 0.5;         // next think in half a second
}
