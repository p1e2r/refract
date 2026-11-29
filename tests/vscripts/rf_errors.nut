// Refract test: runtime error on a known line (original test script).
local a = 1;
function Broken() {
    return a + missing_variable;
}
Broken();
