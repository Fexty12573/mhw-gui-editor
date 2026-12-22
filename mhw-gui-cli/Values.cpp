#include "pch.h"
#include "Values.h"
#include "Json.h"

#include <stdexcept>

namespace cli {

bool parse_bool(const std::string& text, const std::string& context) {
    if (text == "true" || text == "1") return true;
    if (text == "false" || text == "0") return false;
    throw std::runtime_error(context + ": '" + text + "' is not a boolean (true / false)");
}

s64 parse_integer(const std::string& text, const GUIInitParam& param, const std::string& context) {
    // Enum params take the name of the value as well
    if (param.Type == ParamType::INIT_INT || param.Type == ParamType::INIT_INT32) {
        auto candidate = param;
        for (u32 value = 0; value < 64; ++value) {
            candidate.Value32 = value;
            const auto name = init_param_enum_name(candidate);
            if (name && text == name) {
                return value;
            }
        }
    }

    try {
        size_t used = 0;
        const auto value = std::stoll(text, &used, 0);
        if (used == text.size() && value >= INT32_MIN && value <= UINT32_MAX) {
            return value;
        }
    } catch (const std::exception&) {
    }

    throw std::runtime_error(context + ": '" + text + "' is not a 32 bit integer" +
        (init_param_enum_name(param) ? " or a value name of " + param.Name : std::string{}));
}

float parse_float(const std::string& text, const std::string& context) {
    try {
        size_t used = 0;
        const auto value = std::stof(text, &used);
        if (used == text.size()) {
            return value;
        }
    } catch (const std::exception&) {
    }

    throw std::runtime_error(context + ": '" + text + "' is not a number");
}

std::vector<float> parse_floats(const std::string& text, const std::string& context) {
    std::vector<float> numbers;
    size_t start = 0;
    while (start <= text.size()) {
        const auto comma = text.find(',', start);
        numbers.push_back(parse_float(text.substr(start, comma == std::string::npos ? comma : comma - start), context));
        if (comma == std::string::npos) {
            break;
        }

        start = comma + 1;
    }

    return numbers;
}

void assign_init_param(GUIInitParam& param, const std::string& text, const std::string& context) {
    switch (param.Type) {
    case ParamType::BOOL: {
        const bool value = parse_bool(text, context);
        param.ValueVector = {};
        param.Value8 = value ? 1 : 0;
        break;
    }
    case ParamType::INIT_BOOL: {
        const bool value = parse_bool(text, context);
        param.ValueVector = {};
        param.Value32 = value ? 1 : 0;
        break;
    }
    case ParamType::FLOAT:
    case ParamType::ANIMEVENT:
        param.ValueVector = {};
        param.ValueFloat = parse_float(text, context);
        break;
    case ParamType::VECTOR: {
        const auto numbers = parse_floats(text, context);
        if (numbers.size() != 4) {
            throw std::runtime_error(context + ": a vector needs 4 comma separated numbers, e.g. 255,255,255,255");
        }

        param.ValueVector = { numbers[0], numbers[1], numbers[2], numbers[3] };
        if (param.IsColorParam) {
            param.ValueVector /= 255.0f; // the editor keeps colors as 0..1 and multiplies when saving
        }

        break;
    }
    case ParamType::STRING:
        param.ValueString = text;
        break;
    case ParamType::UNKNOWN:
        throw std::runtime_error(context + ": the type of this param is unknown, it can't be modified");
    default:
        // INT, INIT_INT, INIT_INT32 and the references (TEXTURE, SEQUENCE, ...)
        param.ValueVector = {};
        param.Value32 = static_cast<u32>(parse_integer(text, param, context));
        break;
    }
}

} // namespace cli
