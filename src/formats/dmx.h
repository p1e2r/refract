#pragma once
// DMX (Source datamodel) reader: binary encodings 1-5 and keyvalues2 text. Clean-room implementation
// written from the public format description; used for .pcf particle files. Every read is bounds-checked:
// malformed or truncated input yields false + an error message, never an out-of-bounds access.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rf::dmx {

enum class AttrType : uint8_t {
    Unknown = 0, Element, Int, Float, Bool, String, Binary, Time, Color, Vec2, Vec3, Vec4, QAngle, Quat, Matrix, ObjectId
};
const char* typeName(AttrType t);

struct Attribute {
    std::string name;
    AttrType type = AttrType::Unknown;
    bool array = false;
    // Storage by kind (one item = `components()` consecutive entries):
    //  Element: ints (element index, -1 = null/external)    Int/Bool: ints    Color: ints (r g b a, 0..255)
    //  Float/Time/Vec*/QAngle/Quat/Matrix: floats            String: strings  Binary/ObjectId: bytes (one item)
    std::vector<int32_t> ints;
    std::vector<float> floats;
    std::vector<std::string> strings;
    std::vector<uint8_t> bytes;
    int components() const;
    size_t count() const;   // number of items (1 for scalars)
};

struct Element {
    std::string type, name;
    uint8_t guid[16] = {};
    std::vector<Attribute> attrs;
    const Attribute* find(const std::string& name) const;   // exact name first, then case-insensitive
};

struct Document {
    std::string encoding;          // "binary" or "keyvalues2"
    int encodingVersion = 0;
    std::string format;            // e.g. "pcf"
    int formatVersion = 0;
    std::vector<Element> elements; // elements[0] is the root
    const Element* root() const { return elements.empty() ? nullptr : &elements[0]; }
    const Element* element(int index) const { return index >= 0 && index < (int)elements.size() ? &elements[index] : nullptr; }

    // Typed lookups on an element (defaults when missing or of another type; ints convert to floats and back).
    int getInt(const Element& e, const std::string& name, int def = 0) const;
    float getFloat(const Element& e, const std::string& name, float def = 0) const;
    bool getBool(const Element& e, const std::string& name, bool def = false) const;
    std::string getString(const Element& e, const std::string& name, const std::string& def = "") const;
    bool getVec(const Element& e, const std::string& name, float* out, int n) const;   // Vec2/3/4, QAngle, Quat, Color/255
    bool getColor(const Element& e, const std::string& name, uint8_t out[4]) const;
    const Element* getElement(const Element& e, const std::string& name) const;
    std::vector<const Element*> getElementArray(const Element& e, const std::string& name) const;   // skips null refs
};

// Parse a DMX file (binary or keyvalues2, detected from the header comment).
bool parse(const uint8_t* data, size_t size, Document& out, std::string& err);

} // namespace rf::dmx
