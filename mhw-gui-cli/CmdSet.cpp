#include "pch.h"
#include "Commands.h"
#include "Json.h"

#include "BinaryWriter.h"

#include <algorithm>
#include <fstream>
#include <span>

#include <process.h>

namespace cli {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// set
// ---------------------------------------------------------------------------------------------------------------------

// Identical values share one key value entry unless --no-dedupe is given. The result is closer to the size of the original files
// than with one entry per reference (what the editor's AllowMultipleReferences = false does).
Settings get_save_settings(const argparse::ArgumentParser& command) {
    auto settings = get_settings(command);
    const bool dedupe = !command.get<bool>("--no-dedupe");

    settings.AllowMultipleKV8References = dedupe;
    settings.AllowMultipleKV32References = dedupe;
    settings.AllowMultipleKV128References = dedupe;
    return settings;
}


// "object:12.PosX=100"
struct Assignment {
    std::string Text;
    std::string Kind;   // object, instance, objseq
    u32 Index = 0;
    std::string Param;
    std::string Value;
};

Assignment parse_assignment(const std::string& text) {
    const auto fail = [&text]() {
        return std::runtime_error("Invalid assignment '" + text + "', expected <object|instance|objseq>:<index>.<param>=<value>, "
            "e.g. object:12.PosX=100");
    };

    const auto colon = text.find(':');
    const auto dot = colon == std::string::npos ? std::string::npos : text.find('.', colon);
    const auto equals = dot == std::string::npos ? std::string::npos : text.find('=', dot);
    if (equals == std::string::npos) {
        throw fail();
    }

    Assignment result;
    result.Text = text;
    result.Kind = text.substr(0, colon);
    result.Param = text.substr(dot + 1, equals - dot - 1);
    result.Value = text.substr(equals + 1);

    const auto index = text.substr(colon + 1, dot - colon - 1);
    if (index.empty() || !std::ranges::all_of(index, [](unsigned char c) { return std::isdigit(c) != 0; }) || result.Param.empty()) {
        throw fail();
    }

    result.Index = static_cast<u32>(std::stoul(index));

    if (result.Kind != "object" && result.Kind != "instance" && result.Kind != "objseq") {
        throw fail();
    }

    return result;
}

template<class T>
std::span<GUIInitParam> params_of(GUIFile& file, const std::vector<T>& table, const Assignment& a) {
    if (a.Index >= table.size()) {
        throw std::runtime_error(a.Text + ": there are only " + std::to_string(table.size()) + " " + a.Kind + " entries");
    }

    const auto& thing = table[a.Index];
    if (static_cast<size_t>(thing.InitParamIndex) + thing.InitParamNum > file.init_params().size()) {
        throw std::runtime_error(a.Text + ": the init params of this entry are out of range (corrupt file?)");
    }

    return file.get_init_params(thing);
}

bool parse_bool(const std::string& text, const Assignment& a) {
    if (text == "true" || text == "1") return true;
    if (text == "false" || text == "0") return false;
    throw std::runtime_error(a.Text + ": '" + text + "' is not a boolean (true / false)");
}

s64 parse_integer(const std::string& text, const GUIInitParam& param, const Assignment& a) {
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

    throw std::runtime_error(a.Text + ": '" + text + "' is not a 32 bit integer" +
        (init_param_enum_name(param) ? " or a value name of " + param.Name : std::string{}));
}

float parse_float(const std::string& text, const Assignment& a) {
    try {
        size_t used = 0;
        const auto value = std::stof(text, &used);
        if (used == text.size()) {
            return value;
        }
    } catch (const std::exception&) {
    }

    throw std::runtime_error(a.Text + ": '" + text + "' is not a number");
}

// Sets the value of an init param. Vectors are 4 comma separated numbers, colors are 0-255 like in dump.
void assign_value(GUIInitParam& param, const Assignment& a) {
    const auto& text = a.Value;

    switch (param.Type) {
    case ParamType::BOOL: {
        const bool value = parse_bool(text, a);
        param.ValueVector = {};
        param.Value8 = value ? 1 : 0;
        break;
    }
    case ParamType::INIT_BOOL: {
        const bool value = parse_bool(text, a);
        param.ValueVector = {};
        param.Value32 = value ? 1 : 0;
        break;
    }
    case ParamType::FLOAT:
    case ParamType::ANIMEVENT:
        param.ValueVector = {};
        param.ValueFloat = parse_float(text, a);
        break;
    case ParamType::VECTOR: {
        std::vector<float> numbers;
        size_t start = 0;
        while (start <= text.size()) {
            const auto comma = text.find(',', start);
            numbers.push_back(parse_float(text.substr(start, comma == std::string::npos ? comma : comma - start), a));
            if (comma == std::string::npos) {
                break;
            }

            start = comma + 1;
        }

        if (numbers.size() != 4) {
            throw std::runtime_error(a.Text + ": a vector needs 4 comma separated numbers, e.g. 255,255,255,255");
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
        throw std::runtime_error(a.Text + ": the type of this param is unknown, it can't be modified");
    default:
        // INT, INIT_INT, INIT_INT32 and the references (TEXTURE, SEQUENCE, ...)
        param.ValueVector = {};
        param.Value32 = static_cast<u32>(parse_integer(text, param, a));
        break;
    }
}

int run_set(const argparse::ArgumentParser& command) {
    const auto input = std::filesystem::path(command.get<std::string>("file"));
    const auto settings = get_save_settings(command);

    const bool dry_run = command.get<bool>("--dry-run");
    const bool in_place = command.get<bool>("--in-place");
    if (!dry_run && !in_place && !command.is_used("--output")) {
        throw std::runtime_error("Say where to write the result: --output <file>, --in-place or --dry-run");
    }

    const auto file = load_gui_file(input);

    json changes = json::array();
    for (const auto& text : command.get<std::vector<std::string>>("assignments")) {
        const auto a = parse_assignment(text);

        std::span<GUIInitParam> params;
        if (a.Kind == "object") {
            params = params_of(*file, file->objects(), a);
        } else if (a.Kind == "instance") {
            params = params_of(*file, file->instances(), a);
        } else {
            params = params_of(*file, file->object_sequences(), a);
        }

        const auto it = std::ranges::find_if(params, [&](const GUIInitParam& p) { return p.Name == a.Param; });
        if (it == params.end()) {
            std::string names;
            for (const auto& p : params) {
                names += (names.empty() ? "" : ", ") + p.Name;
            }

            throw std::runtime_error(a.Text + ": " + a.Kind + " " + std::to_string(a.Index) + " has no init param '" + a.Param +
                "' (adding params is not supported). It has: " + names);
        }

        const auto old_value = init_param_value_to_json(*it);
        assign_value(*it, a);

        changes.push_back({
            { "target", a.Kind + ":" + std::to_string(a.Index) },
            { "param", a.Param },
            { "type", enum_to_string(it->Type) },
            { "old", old_value },
            { "new", init_param_value_to_json(*it) },
        });
    }

    json result = { { "changes", std::move(changes) } };

    if (!dry_run) {
        const auto output = in_place ? input : std::filesystem::path(command.get<std::string>("--output"));
        if (const auto parent = output.parent_path(); !parent.empty()) {
            std::filesystem::create_directories(parent);
        }

        {
            BinaryWriter writer(output);
            file->save_to(writer, settings);
        }

        result["output"] = std::filesystem::absolute(output).generic_string();
    }

    print_json(result, command.get<bool>("--compact"));
    return 0;
}

// ---------------------------------------------------------------------------------------------------------------------
// roundtrip
// ---------------------------------------------------------------------------------------------------------------------

std::vector<char> read_bytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

json dump_everything(const GUIFile& file, const Settings& settings) {
    DumpOptions options;
    options.Sections.insert(DUMP_SECTIONS.begin(), DUMP_SECTIONS.end());

    auto result = dump_file(file, options, settings);
    result["header"].erase("revisionTime"); // the writer stamps the time of saving
    return result;
}

int run_roundtrip(const argparse::ArgumentParser& command) {
    const auto input = std::filesystem::path(command.get<std::string>("file"));
    const auto settings = get_save_settings(command);

    const auto file = load_gui_file(input);

    const bool keep = command.is_used("--output");
    const auto output = keep
        ? std::filesystem::path(command.get<std::string>("--output"))
        : std::filesystem::temp_directory_path() / ("mhw-gui-cli-roundtrip-" + std::to_string(_getpid()) + ".gui");

    {
        BinaryWriter writer(output);
        file->save_to(writer, settings);
    }

    struct Cleanup {
        std::filesystem::path Path;
        bool Keep;
        ~Cleanup() {
            if (!Keep) {
                std::error_code ignored;
                std::filesystem::remove(Path, ignored);
            }
        }
    } cleanup{ output, keep };

    const auto reloaded = load_gui_file(output);

    // Same content after writing and reading again?
    const auto before = dump_everything(*file, settings);
    const auto after = dump_everything(*reloaded, settings);
    const bool same_content = before == after;

    json differences = json::array();
    if (!same_content) {
        for (const auto& op : json::diff(before, after)) {
            if (differences.size() >= 20) {
                break;
            }

            differences.push_back(op);
        }
    }

    // Same bytes?
    const auto original_bytes = read_bytes(input);
    const auto written_bytes = read_bytes(output);

    size_t different_bytes = 0;
    std::optional<size_t> first_difference;
    bool only_revision_time = true;
    for (size_t i = 0; i < std::max(original_bytes.size(), written_bytes.size()); ++i) {
        const bool equal = i < original_bytes.size() && i < written_bytes.size() && original_bytes[i] == written_bytes[i];
        if (!equal) {
            ++different_bytes;
            first_difference = first_difference.value_or(i);
            only_revision_time &= !file->is_mhgu() && i >= 16 && i < 24; // MHW: time_t revisionDate at 0x10
        }
    }

    json result = {
        { "format", format_name(*file) },
        { "originalSize", original_bytes.size() },
        { "writtenSize", written_bytes.size() },
        { "identicalBytes", different_bytes == 0 },
        { "identicalExceptRevisionTime", different_bytes != 0 && only_revision_time },
        { "differentBytes", different_bytes },
        { "firstDifferentByte", first_difference ? json(*first_difference) : json(nullptr) },
        { "sameContentAfterReload", same_content },
    };

    if (!differences.empty()) {
        result["contentDifferences"] = std::move(differences); // JSON patch, original -> reloaded
    }

    if (keep) {
        result["output"] = std::filesystem::absolute(output).generic_string();
    }

    print_json(result, command.get<bool>("--compact"));
    return same_content ? 0 : 3;
}

} // namespace

Command make_set_command() {
    auto parser = std::make_unique<argparse::ArgumentParser>("set");
    parser->add_description(
        "Changes init params of objects, instances or object sequences and saves the file.\n"
        "An assignment is <object|instance|objseq>:<index>.<param>=<value>, for example\n"
        "  object:12.PosX=100   object:12.VertexColor=255,128,0,255   object:12.BlendState=Add   instance:0.Visible=false\n"
        "Floats and integers are plain numbers (integers can be hex, references like Texture use -1 for none), booleans are "
        "true / false, vectors are 4 comma separated numbers (colors 0-255), enums take their number or name. Only existing "
        "params can be changed. Indices come from the tree / dump commands.");
    parser->add_argument("file").help("The .gui file");
    parser->add_argument("assignments").help("What to change").nargs(argparse::nargs_pattern::at_least_one);
    parser->add_argument("-o", "--output").metavar("GUI").help("Where to save the modified file");
    parser->add_argument("--in-place").help("Overwrite the input file").flag();
    parser->add_argument("--dry-run").help("Only print what would change").flag();
    parser->add_argument("--no-dedupe").help("Write one key value entry per reference instead of sharing identical values").flag();
    add_resource_arguments(*parser);
    add_output_arguments(*parser);

    return { std::move(parser), run_set };
}

Command make_roundtrip_command() {
    auto parser = std::make_unique<argparse::ArgumentParser>("roundtrip");
    parser->add_description(
        "Loads a .gui file, saves it again, loads the result and compares: the bytes (the writer doesn't reproduce every file "
        "byte for byte) and the parsed content. Exit code 3 if the content differs, i.e. saving would lose or change something. "
        "Use it to check that the editor's writer handles a file before relying on the set command.");
    parser->add_argument("file").help("The .gui file");
    parser->add_argument("-o", "--output").metavar("GUI").help("Keep the written file here");
    parser->add_argument("--no-dedupe").help("Write one key value entry per reference instead of sharing identical values").flag();
    add_resource_arguments(*parser);
    add_output_arguments(*parser);

    return { std::move(parser), run_roundtrip };
}

} // namespace cli
