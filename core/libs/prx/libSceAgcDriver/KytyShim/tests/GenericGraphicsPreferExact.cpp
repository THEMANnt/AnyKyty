#include "prx/libSceAgcDriver/Execution/include/FrameCapture.hpp"

#include <algorithm>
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
#include <sstream>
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
constexpr std::uint64_t VertexIn = GuestBase + 12 * Block;
constexpr std::uint64_t VertexOut = VertexIn + 0x400;
constexpr std::uint64_t PixelIn = VertexIn + 0x800;
constexpr std::uint64_t PixelOut = VertexIn + 0xc00;
constexpr std::uint64_t GuestBytes = 14 * Block;
constexpr std::uint32_t OutBytes = 64;
constexpr std::uint32_t Width = 64;
constexpr std::uint32_t Height = 4;
constexpr std::uint32_t Vertices = 3;
constexpr std::uint32_t SwizzleXyzw = 0xfac;
constexpr std::string_view BuildLine = "[kyty-variant] build stage=";
constexpr std::string_view FirstDraw = "[kyty-startup] first_draw";

constexpr std::array<std::uint32_t, 19> VertexWords{
    0x7e000d05, 0x080200f4, 0x10020300, 0x100202f4, 0x060202f3, 0x060400f3, 0x10040500, 0x060404f3, 0x4c140a82,
    0xe00c2000, 0x8002060a, 0xbf8c3f70, 0xe01c2000, 0x80030605, 0x7e060280, 0x7e0802f2, 0xf80008cf, 0x04030201,
    0xbf810000,
};

constexpr std::array<std::uint32_t, 10> PixelWords{
    0x7e020281, 0xe00c2000, 0x80000201, 0xbf8c3f70, 0x7e0c0280, 0xe01c2000, 0x80010206, 0xf800180f, 0x05040302, 0xbf810000,
};

struct Formats {
    std::uint32_t vertex_in = 0;
    std::uint32_t vertex_in_stride = 0;
    std::uint32_t vertex_in_offset = 0;
    std::uint32_t vertex_out = 0;
    std::uint32_t vertex_out_stride = 0;
    std::uint32_t pixel_in = 0;
    std::uint32_t pixel_in_stride = 0;
    std::uint32_t pixel_out = 0;
    std::uint32_t pixel_out_stride = 0;
};

constexpr Formats SeedFormats{20, 4, 0, 20, 4, 77, 16, 77, 16};
constexpr Formats LiveFormats{62, 8, 0, 62, 8, 64, 8, 64, 8};
constexpr std::array<std::uint32_t, Vertices> SeedVertex{0x11111111, 0x22222222, 0x33333333};
constexpr std::array<std::uint32_t, Vertices * 2> LiveVertex{0x12345678u, 0x9abcdef0u, 0x2468ace0u,
                                                             0x13579bdfu, 0xfedcba98u, 0x76543210u};
constexpr std::array<float, 4> LivePixel{0.25f, -3.0f, 0.5f, -2.0f};

std::uint32_t low(std::uint64_t address) {
    return static_cast<std::uint32_t>(address >> 8u);
}

std::uint32_t high(std::uint64_t address) {
    return static_cast<std::uint32_t>(address >> 40u);
}

std::uint32_t bits(float value) {
    return std::bit_cast<std::uint32_t>(value);
}

std::array<std::uint32_t, 4> buffer(std::uint64_t base, std::uint32_t stride, std::uint32_t records, std::uint32_t format) {
    return {static_cast<std::uint32_t>(base), static_cast<std::uint32_t>((base >> 32u) & 0xffffu) | (stride << 16u), records,
            SwizzleXyzw | (format << 12u) | (1u << 24u)};
}

void append(std::vector<std::uint32_t>& words, std::uint32_t opcode, std::initializer_list<std::uint32_t> payload) {
    words.push_back(0xc0000000u | (static_cast<std::uint32_t>(payload.size() - 1) << 16u) | (opcode << 8u));
    words.insert(words.end(), payload);
}

std::vector<std::uint32_t> drawWords(const Formats& formats, std::uint32_t color_mask = 0xfu) {
    std::vector<std::uint32_t> words;
    const std::pair<std::uint32_t, std::uint32_t> context[]{
        {0x2d5, 0x2000},
        {0x1b3, 0x2}, {0x1b4, 0x2}, {0x1b6, 0}, {0x207, 0}, {0x200, 0x72}, {0x203, 0},
        {0x2dc, 0xaa00}, {0x2f8, 0}, {0x293, 0},
        {0x80, 0}, {0x8d, 0}, {0x83, 0xffff},
        {0x2f9, 0x2d}, {0x313, 0x6000}, {0x30e, 0xffffffff}, {0x30f, 0xffffffff},
        {0x206, 0x43f}, {0x204, 0x80000}, {0x205, 0x240},
        {0x8e, color_mask}, {0x8f, 0xf}, {0x202, 0xcc0010},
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
        {0xc8, low(VertexCode)}, {0xc9, high(VertexCode)}, {0x8b, 8u << 1u},
        {0x008, low(PixelCode)}, {0x009, high(PixelCode)}, {0x00a, 0}, {0x00b, 16u << 1u},
    };
    std::array<std::uint32_t, 8> vertex{};
    const auto vertex_in = buffer(VertexIn + formats.vertex_in_offset, formats.vertex_in_stride, Vertices, formats.vertex_in);
    const auto vertex_out = buffer(VertexOut, formats.vertex_out_stride, Vertices, formats.vertex_out);
    std::copy(vertex_in.begin(), vertex_in.end(), vertex.begin());
    std::copy(vertex_out.begin(), vertex_out.end(), vertex.begin() + 4);
    std::array<std::uint32_t, 16> pixel{};
    const auto pixel_in = buffer(PixelIn, formats.pixel_in_stride, 2, formats.pixel_in);
    const auto pixel_out = buffer(PixelOut, formats.pixel_out_stride, 1, formats.pixel_out);
    std::copy(pixel_in.begin(), pixel_in.end(), pixel.begin());
    std::copy(pixel_out.begin(), pixel_out.end(), pixel.begin() + 4);
    append(words, 0x79, {0x242, 4});
    for (const auto& [offset, value] : context) append(words, 0x69, {offset, value});
    for (const auto& [offset, value] : shader) append(words, 0x76, {offset, value});
    for (std::uint32_t i = 0; i < pixel.size(); ++i) append(words, 0x76, {0x00c + i, pixel[i]});
    for (std::uint32_t i = 0; i < vertex.size(); ++i) append(words, 0x76, {0x08c + i, vertex[i]});
    append(words, 0x2d, {Vertices, 2});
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

void makeCapture(const std::filesystem::path& path, const Formats& formats, bool live,
                 std::uint32_t color_mask = 0xfu) {
    using AgcDriver::FrameCallKind;
    auto memory = std::vector<std::byte>(GuestBytes);
    const auto commands = drawWords(formats, color_mask);
    writeShader(memory, VertexHeader, VertexCode, 2, VertexWords);
    writeShader(memory, PixelHeader, PixelCode, 1, PixelWords);
    write(memory, Commands, std::span(commands));
    std::vector<std::uint32_t> depth((5 * Block) / sizeof(std::uint32_t), bits(0.75f));
    write(memory, Depth, std::span<const std::uint32_t>(depth));
    if (live) {
        write(memory, VertexIn + formats.vertex_in_offset, std::span(LiveVertex));
        const std::array<std::uint32_t, 4> pixel{bits(LivePixel[0]), bits(LivePixel[1]), bits(LivePixel[2]),
                                                 bits(LivePixel[3])};
        write(memory, PixelIn, std::span(pixel));
    } else {
        write(memory, VertexIn, std::span(SeedVertex));
        const std::array<std::uint32_t, 8> pixel{bits(0.25f), bits(-3.0f), bits(4.0f), bits(1.5f),
                                                 bits(0.5f),  bits(-2.0f), bits(8.0f), bits(0.75f)};
        write(memory, PixelIn, std::span(pixel));
    }
    const std::vector<std::byte> pattern(OutBytes, std::byte{0xa5});
    write(memory, VertexOut, std::span(pattern));
    write(memory, PixelOut, std::span(pattern));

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
    emit({.kind = FrameCallKind::Flip, .accepted = 1, .cpuFlip = true, .values = {7, UINT64_MAX, 1, 0}});
    emit({.kind = FrameCallKind::End, .accepted = 2});
    writer.Finish("{\"magic\":\"aps5-frame-capture 1\",\"arena_base\":65536,\"arena_bytes\":1082331693056,"
                  "\"start_boundary\":1,\"frames\":1,\"calls\":2,\"prologue_calls\":4,\"ranges\":1,"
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

struct FrameRow {
    std::uint64_t draws = 0;
    std::uint64_t generic_served = 0;
    std::uint64_t compiles = 0;
    std::uint64_t translations = 0;
};

struct Replay {
    bool completed = false;
    std::string log;
    std::string frame;
    std::string vertex;
    std::string pixel;
    std::vector<FrameRow> frames;
};

std::vector<FrameRow> parseFrames(const std::filesystem::path& jsonl) {
    std::vector<FrameRow> rows;
    std::istringstream lines(readFile(jsonl));
    const std::regex draws_re(R"re("draws"\s*:\s*(\d+))re");
    const std::regex generic_re(R"re("generic_served"\s*:\s*(\d+))re");
    const std::regex compiles_re(R"re("compiles"\s*:\s*(\d+))re");
    const std::regex translations_re(R"re("translations"\s*:\s*(\d+))re");
    for (std::string line; std::getline(lines, line);) {
        if (line.find("\"frame\"") == std::string::npos || line.find("\"partial\"") != std::string::npos) continue;
        std::smatch dm, gm, cm, tm;
        if (!std::regex_search(line, dm, draws_re) || !std::regex_search(line, gm, generic_re) ||
            !std::regex_search(line, cm, compiles_re) || !std::regex_search(line, tm, translations_re)) {
            continue;
        }
        rows.push_back({std::stoull(dm[1].str()), std::stoull(gm[1].str()), std::stoull(cm[1].str()),
                        std::stoull(tm[1].str())});
    }
    return rows;
}

std::string dump(std::uint64_t address, const std::filesystem::path& file) {
    std::ostringstream text;
    text << " --dump 0x" << std::hex << address << std::dec << ':' << OutBytes << ':' << quote(file);
    return text.str();
}

Replay replay(const std::filesystem::path& tool, const std::filesystem::path& root, const char* scenario,
              const char* phase, const Formats& formats, bool live, bool wait_manifest, std::uint32_t repeat,
              std::uint32_t color_mask = 0xfu) {
    const auto directory = root / scenario;
    const auto run = directory / phase;
    std::filesystem::create_directories(directory / "app0" / "sce_sys");
    std::filesystem::create_directories(run);
    {
        std::ofstream param(directory / "app0" / "sce_sys" / "param.json", std::ios::binary | std::ios::trunc);
        param << "{\"titleId\":\"GPRE00001\",\"appVersion\":\"01.00\"}\n";
        if (!param) throw std::runtime_error("could not write synthetic title metadata");
    }
    makeCapture(run / "capture", formats, live, color_mask);
    const auto log = run / "replay.log";
    const auto frames = run / "frames";
    const auto fp = run / "fp";
    setVariable("KYTY_FRAME_PROFILE", fp.string().c_str());
    const auto command = quote(tool) + " " + quote(run / "capture") + " --no-synthesize --repeat " +
                         std::to_string(repeat) + (wait_manifest ? " --wait-manifest" : "") +
                         dump(VertexOut, run / "vertex.bin") + dump(PixelOut, run / "pixel.bin") +
                         " --frames " + quote(frames) + " > " + quote(log) + " 2>&1";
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
    result.frame = readFile(frames / "replay-0.bmp");
    result.vertex = readFile(run / "vertex.bin");
    result.pixel = readFile(run / "pixel.bin");
    result.frames = parseFrames(fp / "frames.jsonl");
    result.completed = status == 0 && !result.frame.empty() && result.vertex.size() == OutBytes && result.pixel.size() == OutBytes;
    return result;
}

template <typename T>
T at(const std::string& bytes, std::size_t offset) {
    T value{};
    if (offset + sizeof(T) <= bytes.size()) std::memcpy(&value, bytes.data() + offset, sizeof(T));
    return value;
}

bool untouchedFrom(const std::string& bytes, std::size_t first) {
    for (std::size_t i = first; i < bytes.size(); ++i)
        if (static_cast<unsigned char>(bytes[i]) != 0xa5u) return false;
    return true;
}

bool seedValues(const Replay& result) {
    for (std::uint32_t i = 0; i < Vertices; ++i)
        if (at<std::uint32_t>(result.vertex, i * 4u) != SeedVertex[Vertices - 1u - i]) return false;
    const std::array<float, 4> pixel{0.5f, -2.0f, 8.0f, 0.75f};
    for (std::uint32_t i = 0; i < pixel.size(); ++i)
        if (at<std::uint32_t>(result.pixel, i * 4u) != bits(pixel[i])) return false;
    return untouchedFrom(result.vertex, Vertices * 4u) && untouchedFrom(result.pixel, 16u);
}

bool liveValues(const Replay& result) {
    for (std::uint32_t i = 0; i < Vertices; ++i) {
        if (at<std::uint32_t>(result.vertex, i * 8u) != LiveVertex[(Vertices - 1u - i) * 2u] ||
            at<std::uint32_t>(result.vertex, i * 8u + 4u) != LiveVertex[(Vertices - 1u - i) * 2u + 1u]) {
            return false;
        }
    }
    return at<std::uint32_t>(result.pixel, 0) == bits(LivePixel[2]) &&
           at<std::uint32_t>(result.pixel, 4) == bits(LivePixel[3]) &&
           untouchedFrom(result.vertex, Vertices * 8u) && untouchedFrom(result.pixel, 8u);
}

std::uint32_t countOf(const std::string& log, std::string_view needle, std::size_t from, std::size_t to) {
    std::uint32_t count = 0;
    for (auto at = log.find(needle, from); at != std::string::npos && at < to; at = log.find(needle, at + 1)) ++count;
    return count;
}

bool numbers(const std::string& log, const std::regex& pattern, std::uint32_t& first, std::uint32_t& second) {
    std::smatch match;
    if (!std::regex_search(log, match, pattern)) return false;
    first = static_cast<std::uint32_t>(std::stoul(match[1].str()));
    second = static_cast<std::uint32_t>(std::stoul(match[2].str()));
    return true;
}

void printTail(const std::string& log) {
    constexpr std::size_t TailBytes = 4000;
    std::cerr << (log.size() > TailBytes ? log.substr(log.size() - TailBytes) : log) << '\n';
}

}

int main(int argc, char** argv) {
    try {
        if (argc != 2) throw std::runtime_error("usage: kyty_shim_generic_graphics_prefer_exact_tests <agc_frame_replay>");
        const auto tool = std::filesystem::absolute(argv[1]);
        const auto root = std::filesystem::temp_directory_path() /
                          ("kyty-generic-graphics-prefer-exact-" +
                           std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(root);
        setVariable("KYTY_FALLBACKS", "0");
        setVariable("KYTY_PIPELINE_MANIFEST", "1");
        setVariable("KYTY_RECORD_PIPELINE_MANIFEST", "0");
        setVariable("KYTY_SHADER_VARIANT_LOG", "1");
        setVariable("KYTY_ASYNC_PIPELINES", "1");
        setVariable("KYTY_GPU_PIPELINE", "1");
        setVariable("KYTY_PIPELINE_STALL_LOG_MS", "0");
        setVariable("ANYPS5_NO_SHADER_CACHE", "0");
        const auto require = [&](bool condition, const char* message, const Replay& result) {
            if (condition) return;
            std::cerr << "prefer exact replay files: " << root << '\n';
            printTail(result.log);
            throw std::runtime_error(message);
        };

        const auto seed = replay(tool, root, "prefer", "seed", SeedFormats, false, false, 1);
        if (!seed.completed) {
            const bool required = std::getenv("ANYPS5_REQUIRE_VULKAN") != nullptr;
            std::cerr << "kyty_shim_generic_graphics_prefer_exact: " << (required ? "FAILED" : "skipped")
                      << ", no usable Vulkan device (the seed replay did not complete)\n";
            printTail(seed.log);
            return required ? 1 : 77;
        }
        require(seedValues(seed), "the seed exact stages must copy the 32-bit formatted buffers", seed);

        const auto cached = replay(tool, root, "prefer", "cached-exact", SeedFormats, false, true, 3);
        const auto cached_first = cached.log.find(FirstDraw);
        require(cached.completed && cached_first != std::string::npos,
                "the cached exact replay must complete", cached);
        require(seedValues(cached) && cached.vertex == seed.vertex && cached.pixel == seed.pixel &&
                    cached.frame == seed.frame,
                "cached exact pipelines must match the seed output", cached);
        std::uint32_t sup_mod = 0, sup_pipe = 0;
        require(numbers(cached.log,
                        std::regex(R"(exact stages served by their generic forms: modules=([0-9]+) pipelines=([0-9]+))"),
                        sup_mod, sup_pipe) &&
                    sup_mod == 0,
                "manifest restore must not supersede cached exact modules", cached);
        require(countOf(cached.log, BuildLine, cached_first, std::string::npos) == 0,
                "cached exact replay must not build stages after first_draw", cached);
        require(!cached.frames.empty() &&
                    std::ranges::all_of(cached.frames, [](const FrameRow& r) { return r.draws >= 1 && r.generic_served == 0; }),
                "cached exact pipelines must be selected over generic forms (generic_served == 0)", cached);

        const auto control = replay(tool, root, "control", "run", LiveFormats, true, false, 1);
        require(control.completed && liveValues(control),
                "the control exact replay must copy the alternate 32-bit formatted buffers", control);

        const auto miss = replay(tool, root, "prefer", "generic-miss", LiveFormats, true, true, 30);
        const auto miss_first = miss.log.find(FirstDraw);
        require(miss.completed && miss_first != std::string::npos && liveValues(miss) &&
                    miss.vertex == control.vertex && miss.pixel == control.pixel && miss.frame == control.frame,
                "generic fallback on exact miss must match exact output", miss);
        require(!miss.frames.empty() && miss.frames.front().generic_served >= 1 &&
                    std::ranges::all_of(miss.frames,
                                        [](const FrameRow& r) {
                                            return r.draws >= 1 && r.compiles == 0 && r.translations == 0;
                                        }),
                "when exact is not cached, the miss draw must be served by generic with zero compiles/translations",
                miss);
        require(countOf(miss.log, BuildLine, miss_first, std::string::npos) == 0,
                "exact miss with generic ready must not translate or build exact stages", miss);

        const auto miss_again = replay(tool, root, "prefer", "no-upgrade", LiveFormats, true, true, 3);
        const auto miss_again_first = miss_again.log.find(FirstDraw);
        require(miss_again.completed && miss_again_first != std::string::npos && liveValues(miss_again) &&
                    miss_again.vertex == control.vertex && miss_again.pixel == control.pixel &&
                    miss_again.frame == control.frame,
                "subsequent generic-miss replay must match exact output", miss_again);
        require(!miss_again.frames.empty() && miss_again.frames.front().generic_served >= 1 &&
                    std::ranges::all_of(miss_again.frames,
                                        [](const FrameRow& r) {
                                            return r.draws >= 1 && r.compiles == 0 && r.translations == 0;
                                        }),
                "subsequent replay must still serve generic because no exact pipeline was compiled on miss",
                miss_again);
        require(countOf(miss_again.log, BuildLine, miss_again_first, std::string::npos) == 0,
                "subsequent replay must not build exact stages", miss_again);

        const auto no_pipe_cache = root / "no-pipe" / "_PipelineCache";
        std::filesystem::create_directories(no_pipe_cache);
        for (const char* name : {"GPRE00001.shaders", "GPRE00001.shaders.idx", "GPRE00001_01.00.kpm", "GPRE00001_01.00.code"}) {
            const auto src = root / "prefer" / "_PipelineCache" / name;
            if (std::filesystem::is_regular_file(src)) {
                std::filesystem::copy_file(src, no_pipe_cache / name, std::filesystem::copy_options::overwrite_existing);
            }
        }

        const auto seed_generic_mask =
            replay(tool, root, "no-pipe", "seed-generic-mask", LiveFormats, true, true, 1, 0x3u);
        require(seed_generic_mask.completed && liveValues(seed_generic_mask) && !seed_generic_mask.frames.empty() &&
                    seed_generic_mask.frames.front().generic_served >= 1,
                "the masked generic seed replay must compile and serve the generic pipeline for color_mask=0x3",
                seed_generic_mask);

        const auto no_pipe =
            replay(tool, root, "no-pipe", "exact-module-no-pipeline", SeedFormats, false, true, 30, 0x3u);
        const auto no_pipe_first = no_pipe.log.find(FirstDraw);
        require(no_pipe.completed && no_pipe_first != std::string::npos,
                "the exact-module-no-pipeline replay must complete", no_pipe);
        require(no_pipe.log.find("[kyty-gpl] graphics pipeline libraries on") != std::string::npos,
                "graphics pipeline libraries must be enabled during exact-module-no-pipeline", no_pipe);
        const bool driver_cache_hit =
            no_pipe.log.find("[kyty-startup] runtime_pipeline kind=graphics route=driver-cache") != std::string::npos;
        require(seedValues(no_pipe) && no_pipe.frame == seed_generic_mask.frame,
                "generic fallback when exact pipeline is missing must match exact output", no_pipe);
        require(!no_pipe.frames.empty() &&
                    std::ranges::all_of(no_pipe.frames,
                                        [driver_cache_hit](const FrameRow& r) {
                                            return r.draws >= 1 && (driver_cache_hit || r.generic_served >= 1) &&
                                                   r.compiles == 0 && r.translations == 0;
                                        }),
                "when exact module is ready but exact pipeline is missing, generic must serve with zero compiles or "
                "translations",
                no_pipe);
        require(countOf(no_pipe.log, BuildLine, 0, std::string::npos) == 0,
                "exact-module-no-pipeline must not build stages anywhere in the session", no_pipe);
        require(countOf(no_pipe.log, "[kyty-defect] graphics-compile", 0, std::string::npos) == 0,
                "exact-module-no-pipeline must not log graphics-compile defects anywhere in the session", no_pipe);
        require(no_pipe.log.find("[kyty-startup] runtime_pipeline kind=graphics route=linked") == std::string::npos,
                "exact-module-no-pipeline must not link a graphics pipeline", no_pipe);
        require(no_pipe.log.find("[kyty-startup] runtime_pipeline kind=graphics route=sync") == std::string::npos,
                "exact-module-no-pipeline must not synchronously compile a graphics pipeline", no_pipe);
        require(no_pipe.log.find("[kyty-startup] runtime_pipeline kind=graphics route=queued") == std::string::npos,
                "exact-module-no-pipeline must not queue a graphics pipeline", no_pipe);
        {
            std::smatch match;
            require(std::regex_search(no_pipe.log, match, std::regex(R"(Shader cache: restored ([0-9]+) modules)")) &&
                        std::stoull(match[1].str()) >= 2,
                    "exact-module-no-pipeline must restore the cached exact modules at startup", no_pipe);
            require(std::regex_search(
                        no_pipe.log, match,
                        std::regex(R"(\[kyty-gpl\] defects: graphics compiles after the first draw: ([0-9]+))")) &&
                        std::stoull(match[1].str()) == 0,
                    "exact-module-no-pipeline must have zero graphics compile defects after the first draw", no_pipe);
            require(std::regex_search(
                        no_pipe.log, match,
                        std::regex(
                            R"(\[kyty-gpl\] libraries built vi [0-9]+ \([^)]*\) fo [0-9]+ \([^)]*\) pr ([0-9]+) \([^)]*\) fs ([0-9]+) \([^)]*\); linked ([0-9]+) \([^)]*\); .*whole in background ([0-9]+))")) &&
                        std::stoull(match[1].str()) == 0 && std::stoull(match[2].str()) == 0 &&
                        std::stoull(match[3].str()) == 0 && std::stoull(match[4].str()) == 0,
                    "exact-module-no-pipeline must not build libraries, link, or queue background whole pipelines",
                    no_pipe);
        }

        if (std::getenv("APS5_REPLAY_KEEP_ARTIFACTS") == nullptr) {
            std::filesystem::remove_all(root);
        } else {
            std::cout << "prefer exact replay files: " << root << '\n';
        }
        std::cout << "kyty_shim_generic_graphics_prefer_exact: ok\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
