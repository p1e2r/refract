#pragma once
// KeyValues text format (VMT, gameinfo.txt, soundscripts, BSP entity lump uses a simpler
// variant parsed separately). Clean-room implementation.
#include <string>
#include <vector>
#include <memory>

namespace rf {

struct KV {
    std::string key;            // original case
    std::string value;          // empty if this is a block
    std::vector<KV> children;   // block children, in file order
    bool isBlock = false;

    // Case-insensitive lookups. Return nullptr / def if not found.
    const KV* find(const std::string& k) const;
    std::string get(const std::string& k, const std::string& def = "") const;
    float getFloat(const std::string& k, float def = 0) const;
    int getInt(const std::string& k, int def = 0) const;
};

// Parses a KeyValues document. Supports: quoted and unquoted tokens, // comments,
// { } nesting, escape sequences \" \\ \n \t inside quotes, conditional tags like
// [$X360] / [!$PS3] after a value or block key (entries whose condition is for
// consoles ($X360, $PS3, $GAMECONSOLE, $OSX-negated etc.) are dropped; treat $WIN32/$WINDOWS/$PC as true,
// $X360/$PS3/$GAMECONSOLE as false, $OSX/$POSIX/$LINUX as false, '!' negates),
// "#include"/"#base" lines are ignored. Never throws; tolerant of garbage.
// Returns a root KV with isBlock=true whose children are the top-level entries.
KV parseKeyValues(const std::string& text);

} // namespace rf
