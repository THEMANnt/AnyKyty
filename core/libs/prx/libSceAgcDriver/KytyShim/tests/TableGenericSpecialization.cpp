#include "prx/libSceAgcDriver/Execution/include/FrameCapture.hpp"

#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <regex>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

constexpr std::uint64_t GuestBase = 0x200800000;
constexpr std::uint64_t Block = 0x10000;
constexpr std::uint64_t VertexHeader = GuestBase + 0x100;
constexpr std::uint64_t PixelHeader = GuestBase + 0x300;
constexpr std::uint64_t VertexCode = GuestBase + 0x800;
constexpr std::uint64_t PixelCode = GuestBase + 0x900;
constexpr std::uint64_t Commands = GuestBase + 0x1000;
constexpr std::uint64_t Depth = GuestBase + Block;
constexpr std::uint64_t Color = GuestBase + 6 * Block;
constexpr std::uint64_t Records = GuestBase + 12 * Block;
constexpr std::uint64_t Textures = GuestBase + 13 * Block;
constexpr std::uint64_t Indices = Textures + 0x8000;
constexpr std::uint64_t GuestBytes = 14 * Block;
constexpr std::uint32_t Width = 64;
constexpr std::uint32_t Height = 4;
constexpr std::uint32_t RecordBytes = 16;
constexpr std::uint32_t RecordCount = 4;
constexpr std::uint32_t Format32x4Float = 77;
constexpr std::uint32_t Format8888 = 56;
constexpr std::uint32_t TextureTexels = 16;
constexpr std::uint32_t SwizzleXyzw = 0xfac;
constexpr std::uint32_t EndProgram = 0xbf810000;
constexpr std::string_view BuildLine = "[kyty-variant] build stage=";
constexpr std::string_view FirstDraw = "[kyty-startup] first_draw";

constexpr std::array<std::uint32_t, 8> VertexWords{
    0xe00c2000u, 0x80020100u, 0xbf8c3f70u, 0xf80008cfu, 0x04030201u, EndProgram, EndProgram, EndProgram,
};

constexpr std::array<std::uint32_t, 16> PixelWords{
    0x7e0402f0, 0x7e0602f0, 0xf0800f08, 0x00610402, 0xbf8c3f70, 0xf800180f, 0x07060504, EndProgram,
    EndProgram, EndProgram, EndProgram, EndProgram, EndProgram, EndProgram, EndProgram, EndProgram,
};

constexpr std::uint32_t IndexCount = 3;
constexpr std::uint32_t DrawsPerFrame = 64;
constexpr std::uint32_t ControlFrames = 2;
constexpr std::uint32_t TableFrames = 1200;
constexpr std::uint32_t SwizzleDrawsPerFrame = 4;
constexpr std::uint32_t SwizzleTableFrames = 16;

std::uint32_t low(std::uint64_t address) {
    return static_cast<std::uint32_t>(address >> 8u);
}

std::uint32_t high(std::uint64_t address) {
    return static_cast<std::uint32_t>(address >> 40u);
}

std::uint32_t bits(float value) {
    return std::bit_cast<std::uint32_t>(value);
}

std::array<std::uint32_t, 8> tsharp(std::uint64_t address) {
    const auto base = address >> 8u;
    return {static_cast<std::uint32_t>(base),
            static_cast<std::uint32_t>((base >> 32u) & 0xffu) | (Format8888 << 20u) | (3u << 30u),
            TextureTexels - 1u, SwizzleXyzw | (9u << 28u), 0u, 0u, 0u, 0u};
}

constexpr std::array<std::uint32_t, 4> SamplerWords{0x12u, 0x1000u, 0u, 0u};

void append(std::vector<std::uint32_t>& words, std::uint32_t opcode, std::initializer_list<std::uint32_t> payload) {
    words.push_back(0xc0000000u | (static_cast<std::uint32_t>(payload.size() - 1) << 16u) | (opcode << 8u));
    words.insert(words.end(), payload);
}

std::vector<std::uint32_t> drawWords(std::uint32_t draws, bool swizzle) {
    std::vector<std::uint32_t> words;
    const std::pair<std::uint32_t, std::uint32_t> context[]{
        {0x2d5, 0x2000},
        {0x1b3, 0x2}, {0x1b4, 0x2}, {0x1b6, 0}, {0x207, 0}, {0x200, 0x72}, {0x203, 0},
        {0x2dc, 0xaa00}, {0x2f8, 0}, {0x293, 0},
        {0x80, 0}, {0x8d, 0}, {0x83, 0xffff},
        {0x2f9, 0x2d}, {0x313, 0x6000}, {0x30e, 0xffffffff}, {0x30f, 0xffffffff},
        {0x206, 0x43f}, {0x204, 0x80000}, {0x205, 0x240},
        {0x8e, 0xf}, {0x8f, 0xf}, {0x202, 0xcc0010},
        {0x1c4, 0}, {0x1c5, 9}, {0x1c3, 4}, {0x31c, 0x28628},
        {0x31b, 0}, {0x31d, 0}, {0x3b0, ((Width - 1u) << 14u) | (Height - 1u)},
        {0x3b8, 0x906c000}, {0x1e0, 0},
        {0xc, 0}, {0xd, (Height << 16u) | Width},
        {0x81, 0x80000000}, {0x82, (Height << 16u) | Width},
        {0x90, 0x80000000}, {0x91, (Height << 16u) | Width},
        {0x94, 0x80000000}, {0x95, (Height << 16u) | Width},
        {0x10f, bits(Width / 2.0f)}, {0x110, bits(Width / 2.0f)},
        {0x111, bits(-(Height / 2.0f))}, {0x112, bits(Height / 2.0f)},
        {0x113, bits(0.5f)}, {0x114, bits(0.25f)},
        {0xb4, 0}, {0xb5, bits(1.0f)},
        {0x2fe, 0}, {0x302, 0}, {0x306, 0}, {0x30a, 0},
        {0x318, low(Color)}, {0x390, high(Color)}, {0x292, 2},
        {0x000, 0}, {0x002, 0}, {0x007, ((Height - 1u) << 16u) | (Width - 1u)},
        {0x008, 0}, {0x009, bits(1.0f)}, {0x00a, 0}, {0x00b, 0},
        {0x010, 3}, {0x011, 0},
        {0x012, low(Depth)}, {0x014, low(Depth)}, {0x01a, high(Depth)}, {0x01c, high(Depth)},
        {0x013, 0}, {0x015, 0}, {0x01b, 0}, {0x01d, 0},
    };
    const std::pair<std::uint32_t, std::uint32_t> shader[]{
        {0xc8, low(VertexCode)}, {0xc9, high(VertexCode)}, {0x8b, 4u << 1u}, {0x8c, 0},
        {0x008, low(PixelCode)}, {0x009, high(PixelCode)}, {0x00a, 0}, {0x00b, 16u << 1u},
    };
    std::array<std::uint32_t, 4> vertex_user{
        static_cast<std::uint32_t>(Records),
        static_cast<std::uint32_t>((Records >> 32u) & 0xffffu) | (RecordBytes << 16u) | (swizzle ? (1u << 31u) : 0u),
        RecordCount,
        SwizzleXyzw | (Format32x4Float << 12u) | (swizzle ? (1u << 21u) : 0u) | (1u << 24u),
    };
    append(words, 0x79, {0x242, 4u});
    for (const auto& [offset, value] : context) append(words, 0x69, {offset, value});
    for (const auto& [offset, value] : shader) append(words, 0x76, {offset, value});
    for (std::uint32_t i = 0; i < vertex_user.size(); ++i) append(words, 0x76, {0x08c + i, vertex_user[i]});
    for (std::uint32_t i = 0; i < SamplerWords.size(); ++i) append(words, 0x76, {0x00c + 12 + i, SamplerWords[i]});
    append(words, 0x2a, {0});
    for (std::uint32_t draw = 0; draw < draws; ++draw) {
        const auto image = tsharp(Textures + (draw % 2u) * 0x100u);
        for (std::uint32_t i = 0; i < image.size(); ++i) append(words, 0x76, {0x00c + 4 + i, image[i]});
        append(words, 0x27, {IndexCount, static_cast<std::uint32_t>(Indices), static_cast<std::uint32_t>(Indices >> 32u),
                             IndexCount, 0});
    }
    return words;
}

template <typename T, std::size_t Extent>
void write(std::span<std::byte> memory, std::uint64_t address, std::span<const T, Extent> items) {
    const auto offset = address - GuestBase;
    if (offset > memory.size() || items.size_bytes() > memory.size() - offset) {
        throw std::runtime_error("fixture memory write past the guest mapping");
    }
    std::memcpy(memory.data() + offset, items.data(), items.size_bytes());
}

void writeShader(std::span<std::byte> memory, std::uint64_t address, std::uint64_t code, std::uint8_t type,
                 std::span<const std::uint32_t> words) {
    struct Header {
        Shader shader{};
        ShaderUserData user{};
        std::array<ShaderRegister, 4> registers{};
    };
    Header header{};
    header.shader.file_header = 0x34333231;
    header.shader.version = 0x18;
    header.shader.header_size = sizeof(Header);
    header.shader.shader_size = static_cast<std::uint32_t>(words.size_bytes());
    header.shader.code = reinterpret_cast<const void*>(code);
    header.shader.type = type;
    header.shader.user_data = reinterpret_cast<ShaderUserData*>(address + offsetof(Header, user));
    if (type == 1) {
        header.registers = {{{0x008, low(code)}, {0x009, high(code)}, {0x00b, 16u << 1u}, {0x00a, 0}}};
        header.shader.sh_registers = reinterpret_cast<ShaderRegister*>(address + offsetof(Header, registers));
        header.shader.num_sh_registers = static_cast<std::uint8_t>(header.registers.size());
    }
    write(memory, address, std::span<const Header>(&header, 1));
    write(memory, code, words);
}

void makeCapture(const std::filesystem::path& path, std::uint32_t draws, bool swizzle) {
    using AgcDriver::FrameCallKind;
    auto memory = std::vector<std::byte>(GuestBytes);
    const auto commands = drawWords(draws, swizzle);
    writeShader(memory, VertexHeader, VertexCode, 2, VertexWords);
    writeShader(memory, PixelHeader, PixelCode, 1, PixelWords);
    write(memory, Commands, std::span(commands));
    std::vector<std::uint32_t> depth((5 * Block) / sizeof(std::uint32_t), bits(0.75f));
    write(memory, Depth, std::span<const std::uint32_t>(depth));
    std::array<std::uint32_t, RecordCount * RecordBytes / sizeof(std::uint32_t)> records{};
    const std::array<std::array<float, 4>, 3> vertices{{
        {-1.0f, -1.0f, 0.0f, 1.0f},
        {3.0f, -1.0f, 0.0f, 1.0f},
        {-1.0f, 3.0f, 0.0f, 1.0f},
    }};
    for (std::uint32_t v = 0; v < 3u; ++v) {
        for (std::uint32_t c = 0; c < 4u; ++c) {
            const std::uint32_t dword_index = swizzle ? (c * 4u + v) : (v * 4u + c);
            records[dword_index] = bits(vertices[v][c]);
        }
    }
    write(memory, Records, std::span<const std::uint32_t>(records));
    for (std::uint32_t i = 0; i < 2u; ++i) {
        std::vector<std::uint32_t> texels(TextureTexels);
        for (std::uint32_t texel = 0; texel < TextureTexels; ++texel) {
            texels[texel] = 0xff000000u | ((0x9e3779b9u * (texel + 1u + i * 97u)) & 0x00ffffffu);
        }
        write(memory, Textures + i * 0x100u, std::span<const std::uint32_t>(texels));
    }
    const std::array<std::uint16_t, IndexCount> indices{0, 1, 2};
    write(memory, Indices, std::span<const std::uint16_t>(indices));

    AgcDriver::FrameCaptureWriter writer(path);
    writer.WriteRange(GuestBase, memory.size(), AgcDriver::FrameRangeKind::Watched, 0, 7);
    const auto snapshot = writer.WriteSnapshot(GuestBase, memory);
    std::uint64_t ordinal = 0;
    const auto emit = [&](AgcDriver::FrameCall call) {
        call.ordinal = ++ordinal;
        call.timeNs = ordinal * 1000u;
        call.thread = 1;
        writer.WriteCall(call);
    };
    emit({.kind = FrameCallKind::RegisterShader, .address = VertexHeader});
    emit({.kind = FrameCallKind::RegisterShader, .address = PixelHeader});
    emit({.kind = FrameCallKind::RegisterVideoOutput, .values = {7}});
    emit({.kind = FrameCallKind::DisplayBuffer, .address = Color,
          .values = {0, 0x8000000022000000ull, Width, Height, 0, 0, 0, 0, 0}});
    emit({.kind = FrameCallKind::FrameStart, .values = {1}});
    emit({.kind = FrameCallKind::Submit, .address = Commands, .size = commands.size()});
    emit({.kind = FrameCallKind::Suspend});
    emit({.kind = FrameCallKind::Flip, .accepted = 1, .cpuFlip = true, .values = {7, UINT64_MAX, 1, 0}});
    emit({.kind = FrameCallKind::End, .accepted = 2});
    writer.Finish("{\"magic\":\"aps5-frame-capture 1\",\"arena_base\":65536,\"arena_bytes\":1082331693056,"
                  "\"start_boundary\":1,\"frames\":1,\"calls\":3,\"prologue_calls\":4,\"ranges\":1,"
                  "\"snapshot_bytes\":" + std::to_string(snapshot) +
                  ",\"unreadable_bytes\":0,\"host_only_sample_bytes\":0,\"warnings\":[]}\n");
}

std::string readFile(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

std::string quote(const std::filesystem::path& path) {
    return "\"" + path.string() + "\"";
}

void setVariable(const char* name, const char* value) {
#if defined(_WIN32)
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

struct Replay {
    bool completed = false;
    std::string log;
    std::string frame;
};

Replay replay(const std::filesystem::path& tool, const std::filesystem::path& directory, const char* phase,
              const char* mode, std::uint32_t draws, std::uint32_t frames, bool swizzle, bool wait_manifest) {
    const auto run = directory / phase;
    std::filesystem::create_directories(directory / "app0" / "sce_sys");
    std::filesystem::create_directories(run);
    {
        std::ofstream param(directory / "app0" / "sce_sys" / "param.json", std::ios::binary | std::ios::trunc);
        param << "{\"titleId\":\"GTGS00001\",\"appVersion\":\"01.00\"}\n";
        if (!param) throw std::runtime_error("could not write synthetic title metadata");
    }
    makeCapture(run / "capture", draws, swizzle);
    setVariable("KYTY_TABLE_XPR", mode);
    const auto log = run / "replay.log";
    const auto images = run / "frames";
    const auto command = quote(tool) + " " + quote(run / "capture") + " --strict --no-synthesize --repeat " +
                         std::to_string(frames) + (wait_manifest ? " --wait-manifest" : "") + " --frames " +
                         quote(images) + " > " + quote(log) + " 2>&1";
    const auto previous = std::filesystem::current_path();
    std::filesystem::current_path(directory);
    std::fflush(nullptr);
#ifdef _WIN32
    const int status = std::system(('"' + command + '"').c_str());
#else
    const int status = std::system(command.c_str());
#endif
    std::filesystem::current_path(previous);
    Replay result;
    result.log = readFile(log);
    std::filesystem::path last;
    long                  last_index = -1;
    if (std::filesystem::is_directory(images)) {
        const std::regex name(R"(replay-(\d+)\.bmp)");
        for (const auto& entry : std::filesystem::directory_iterator(images)) {
            std::smatch match;
            const auto  file = entry.path().filename().string();
            if (std::regex_match(file, match, name) && std::stol(match[1].str()) > last_index) {
                last_index = std::stol(match[1].str());
                last       = entry.path();
            }
        }
    }
    if (!last.empty()) result.frame = readFile(last);
    result.completed = status == 0 && !result.frame.empty();
    return result;
}

void printTail(const std::string& log) {
    constexpr std::size_t TailBytes = 4000;
    std::cerr << (log.size() > TailBytes ? log.substr(log.size() - TailBytes) : log) << '\n';
}

std::uint64_t tableDraws(const std::string& log) {
    const std::regex summary(R"(drawn by the table (\d+))");
    std::uint64_t drawn = 0;
    for (auto match = std::sregex_iterator(log.begin(), log.end(), summary); match != std::sregex_iterator(); ++match) {
        drawn += std::stoull((*match)[1].str());
    }
    return drawn;
}

bool genericStageBuiltBeforeDraw(const std::string& log, std::string_view stage) {
    const auto first_draw = log.find(FirstDraw);
    if (first_draw == std::string::npos) return false;
    const std::string wanted = std::string(BuildLine) + std::string(stage) + " ";
    for (auto at = log.find(wanted); at != std::string::npos && at < first_draw; at = log.find(wanted, at + 1u)) {
        const auto end = log.find('\n', at);
        const auto line = log.substr(at, end == std::string::npos ? std::string::npos : end - at);
        if (line.find("47465847") != std::string::npos && line.find(" table=false") != std::string::npos) return true;
    }
    return false;
}

}

int main(int argc, char** argv) {
    try {
        if (argc != 2) throw std::runtime_error("usage: kyty_shim_table_generic_specialization_tests <agc_frame_replay>");
        const auto tool = std::filesystem::absolute(argv[1]);
        const auto root = std::filesystem::temp_directory_path() /
                          ("kyty-table-generic-spec-" +
                           std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        setVariable("KYTY_PIPELINE_MANIFEST", "1");
        setVariable("KYTY_RECORD_PIPELINE_MANIFEST", "1");
        setVariable("KYTY_SHADER_VARIANT_LOG", "2");
        setVariable("KYTY_ASYNC_PIPELINES", "0");
        setVariable("KYTY_GPU_PIPELINE", "0");
        setVariable("KYTY_PIPELINE_STALL_LOG_MS", "0");
        setVariable("ANYPS5_NO_SHADER_CACHE", "1");
        const auto require = [&](bool condition, const char* message, const Replay& result) {
            if (condition) return;
            std::cerr << "table generic specialization replay files: " << root << '\n';
            printTail(result.log);
            throw std::runtime_error(message);
        };
        const auto seed = replay(tool, root, "seed", "0", DrawsPerFrame, 1, false, false);
        if (!seed.completed) {
            const bool required = std::getenv("ANYPS5_REQUIRE_VULKAN") != nullptr;
            std::cerr << "skipped, no usable Vulkan device" << '\n';
            printTail(seed.log);
            return required ? 1 : 77;
        }
        require(std::filesystem::is_regular_file(root / "_PipelineCache" / "GTGS00001_01.00.kpm"),
                "the seed replay must record the pipeline manifest", seed);

        const auto control = replay(tool, root, "control", "0", DrawsPerFrame, ControlFrames, false, true);
        require(control.completed, "the generic control replay must complete", control);
        require(genericStageBuiltBeforeDraw(control.log, "VS") && genericStageBuiltBeforeDraw(control.log, "PS"),
                "the control replay must build generic VS and PS stages before first_draw", control);
        require(tableDraws(control.log) == 0, "the control replay must not draw through the table", control);

        const auto table = replay(tool, root, "table", "2", DrawsPerFrame, TableFrames, false, true);
        require(table.completed && table.frame == control.frame,
                "generic stages drawn through table mode must match the normal path frame", table);
        require(genericStageBuiltBeforeDraw(table.log, "VS") && genericStageBuiltBeforeDraw(table.log, "PS"),
                "the table replay must serve the draw from generic VS and PS stages", table);
        const auto drawn = tableDraws(table.log);
        require(drawn != 0, "plain generic VS and PS draws must be served by table mode", table);
        require(table.log.find("an aliased, indirect, swizzled or ADD_TID buffer") == std::string::npos,
                "plain generic buffers must not be refused by table mode", table);
        require(table.log.find("an indirect image or one of dynamic mip levels") == std::string::npos,
                "direct generic images must not be refused by table mode", table);
        require(table.log.find("image set refused") == std::string::npos,
                "table mode must bind the pixel set of generic PS draws", table);

        const auto swizzle_control =
            replay(tool, root, "swizzle-control", "0", SwizzleDrawsPerFrame, ControlFrames, true, true);
        require(swizzle_control.completed, "the swizzled control replay must complete", swizzle_control);
        const auto swizzle_table =
            replay(tool, root, "swizzle-table", "2", SwizzleDrawsPerFrame, SwizzleTableFrames, true, true);
        require(swizzle_table.completed && swizzle_table.frame == swizzle_control.frame,
                "the swizzled fallback replay must match the normal path frame", swizzle_table);
        require(tableDraws(swizzle_table.log) == 0,
                "swizzled live buffer descriptors must still be refused by table mode", swizzle_table);
        require(swizzle_table.log.find("refused: program refused (vertex): an aliased, indirect, swizzled or ADD_TID buffer") !=
                    std::string::npos,
                "swizzled live buffer descriptors must still report the vertex refusal", swizzle_table);

        std::cout << "table draws " << drawn << '\n';
        if (std::getenv("APS5_REPLAY_KEEP_ARTIFACTS") == nullptr) {
            std::filesystem::remove_all(root);
        } else {
            std::cout << "table generic specialization replay files: " << root << '\n';
        }
        std::cout << "kyty_shim_table_generic_specialization: ok\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
