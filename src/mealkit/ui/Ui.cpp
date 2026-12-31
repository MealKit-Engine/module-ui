#include "mealkit/ui/Ui.h"

#include "mealkit/core/Log.h"
#include "mealkit/input/Actions.h"
#include "mealkit/jobs/Jobs.h"
#include "mealkit/live/Server.h"
#include "mealkit/loc/Strings.h"
#include "mealkit/platform/Input.h"
#include "mealkit/platform/Paths.h"
#include "mealkit/platform/Speech.h"
#include "mealkit/platform/Window.h"
#include "mealkit/render/Renderer.h"
#include "mealkit/render/Sprites.h"
#include "mealkit/ui/Document.h"

#include "stb_image.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace mealkit::ui {
namespace {

// The size a PNG had before the browser cook halved it (game/Cook.h): chunk "mkSz" before IDAT, big-endian u32 width and height.
// false without one
bool originalSize(const std::string& png, u32& width, u32& height) {
    const auto be32 = [&](size_t at) {
        return static_cast<u32>(static_cast<u8>(png[at])) << 24 | static_cast<u32>(static_cast<u8>(png[at + 1])) << 16 |
               static_cast<u32>(static_cast<u8>(png[at + 2])) << 8 | static_cast<u32>(static_cast<u8>(png[at + 3]));
    };
    for (size_t at = 8; at + 12 <= png.size();) {
        const u32 length = be32(at);
        if (png.compare(at + 4, 4, "IDAT") == 0 || at + 12 + static_cast<size_t>(length) > png.size()) return false;
        if (length == 8 && png.compare(at + 4, 4, "mkSz") == 0) {
            const u32 w = be32(at + 8), h = be32(at + 12);
            if (!w || !h || w > 16384 || h > 16384) return false;
            width = w;
            height = h;
            return true;
        }
        at += 12 + static_cast<size_t>(length);
    }
    return false;
}

// Bilinear resize of straight-alpha RGBA, colour weighted by alpha so transparent pixels don't darken edges. Below half the size
// it goes there by halves, so that every pixel counts
std::vector<u8> resize(const u8* src, u32 sw, u32 sh, u32 dw, u32 dh) {
    if (sw > dw * 2 || sh > dh * 2) {
        const u32 hw = sw > dw * 2 ? (sw + 1) / 2 : sw, hh = sh > dh * 2 ? (sh + 1) / 2 : sh;
        const std::vector<u8> half = resize(src, sw, sh, hw, hh);
        return resize(half.data(), hw, hh, dw, dh);
    }
    std::vector<u8> out(static_cast<size_t>(dw) * dh * 4);
    for (u32 y = 0; y < dh; ++y) {
        const float fy = std::clamp((static_cast<float>(y) + 0.5f) * sh / dh - 0.5f, 0.0f, static_cast<float>(sh - 1));
        const u32 y0 = static_cast<u32>(fy), y1 = std::min(y0 + 1, sh - 1);
        const float ty = fy - static_cast<float>(y0);
        for (u32 x = 0; x < dw; ++x) {
            const float fx = std::clamp((static_cast<float>(x) + 0.5f) * sw / dw - 0.5f, 0.0f, static_cast<float>(sw - 1));
            const u32 x0 = static_cast<u32>(fx), x1 = std::min(x0 + 1, sw - 1);
            const float tx = fx - static_cast<float>(x0);
            const u8* p[4] = {&src[(static_cast<size_t>(y0) * sw + x0) * 4], &src[(static_cast<size_t>(y0) * sw + x1) * 4],
                              &src[(static_cast<size_t>(y1) * sw + x0) * 4], &src[(static_cast<size_t>(y1) * sw + x1) * 4]};
            const float w[4] = {(1 - tx) * (1 - ty), tx * (1 - ty), (1 - tx) * ty, tx * ty};
            float a = 0, c[3] = {};
            for (int k = 0; k < 4; ++k) {
                const float wa = w[k] * p[k][3];
                a += wa;
                for (int i = 0; i < 3; ++i) c[i] += wa * p[k][i];
            }
            u8* q = &out[(static_cast<size_t>(y) * dw + x) * 4];
            for (int i = 0; i < 3; ++i) q[i] = static_cast<u8>(a > 0 ? std::min(255.0f, c[i] / a + 0.5f) : 0);
            q[3] = static_cast<u8>(std::min(255.0f, a + 0.5f));
        }
    }
    return out;
}

static_assert(sizeof(mkui::Quad) == sizeof(render::UiQuad) && offsetof(mkui::Quad, rect) == offsetof(render::UiQuad, rect) &&
                  offsetof(mkui::Quad, clip) == offsetof(render::UiQuad, clip) && offsetof(mkui::Quad, uv) == offsetof(render::UiQuad, uv) &&
                  offsetof(mkui::Quad, color0) == offsetof(render::UiQuad, color0) &&
                  offsetof(mkui::Quad, flags) == offsetof(render::UiQuad, flags) &&
                  offsetof(mkui::Quad, sdfScale) == offsetof(render::UiQuad, sdfScale),
              "mkui::Quad must match render::UiQuad (drawn as is)");
static_assert(mkui::kQuadShape == render::kUiShape && mkui::kQuadImage == render::kUiImage && mkui::kQuadGlyph == render::kUiGlyph &&
              mkui::kQuadShadow == render::kUiShadow && mkui::kQuadLinear == render::kUiLinear && mkui::kQuadRadial == render::kUiRadial);
static_assert(mkui::kQuadInvert == render::kUiInvert && mkui::kQuadAdd == render::kUiAdd && mkui::kQuadMultiply == render::kUiMultiply &&
              mkui::kQuadScreen == render::kUiScreen);
static_assert(mkui::kQuadBackdrop == render::kUiBackdrop && mkui::kQuadLayer == render::kUiLayer && mkui::kQuadLayerEnd == render::kUiLayerEnd);
static_assert(mkui::kAtlasSize == render::kUiAtlasSize);
static_assert(static_cast<u8>(mkui::DeviceClass::Desktop) == static_cast<u8>(DeviceKind::Desktop) && static_cast<u8>(mkui::DeviceClass::Phone) == static_cast<u8>(DeviceKind::Phone) &&
              static_cast<u8>(mkui::DeviceClass::Tablet) == static_cast<u8>(DeviceKind::Tablet) && static_cast<u8>(mkui::DeviceClass::Handheld) == static_cast<u8>(DeviceKind::Handheld) &&
              static_cast<u8>(mkui::DeviceClass::Tv) == static_cast<u8>(DeviceKind::Tv) && static_cast<u8>(mkui::DeviceClass::Headset) == static_cast<u8>(DeviceKind::Headset));
static_assert(mkui::rgba(1, 2, 3, 4) == render::rgba(1, 2, 3, 4));

// The renderer has one pair of UI atlases, but each System packs its own glyphs from the corner. Only the System in use may
// write them (the editor's [UI] preview, then a play session, then the preview again): the next one rebakes when it takes over.
u64 g_atlasUser = 0;
u32 g_atlasPages[2] = {1, 1}; // written to so far: glyphs, images
u64 g_nextAtlasUser = 1;

// Pseudo-localization (editor preview): ASCII letters become accented look-alikes, {fields} and <n> span tags stay, about 40% more
// characters at the end, and brackets show where the text was cut
void pseudoize(const std::string& in, std::string& out) {
    // UTF-8 escapes (sources are read in the system code page): a b c d e f g h i j k l m n o p q r s t u v w x y z look-alikes
    static const char* const kLower[26] = {"\xC3\xA5", "\xC6\x80", "\xC3\xA7", "\xC3\xB0", "\xC3\xA9", "\xC6\x92", "\xC4\x9D", "\xC4\xA5", "\xC3\xAE",
                                           "\xC4\xB5", "\xC4\xB7", "\xC4\xBC", "m",        "\xC3\xB1", "\xC3\xB6", "\xC3\xBE", "q",        "\xC5\x95",
                                           "\xC5\xA1", "\xC5\xA3", "\xC3\xBB", "v",        "\xC5\xB5", "x",        "\xC3\xBD", "\xC5\xBE"};
    static const char* const kUpper[26] = {"\xC3\x85", "B",        "\xC3\x87", "\xC3\x90", "\xC3\x89", "F",        "\xC4\x9C", "\xC4\xA4", "\xC3\x8E",
                                           "\xC4\xB4", "\xC4\xB6", "\xC4\xBB", "M",        "\xC3\x91", "\xC3\x96", "\xC3\x9E", "Q",        "\xC5\x94",
                                           "\xC5\xA0", "\xC5\xA2", "\xC3\x9B", "V",        "\xC5\xB4", "X",        "\xC3\x9D", "\xC5\xBD"};
    out.clear();
    out += '[';
    u32 letters = 0;
    int depth = 0; // inside {field} or <tag>
    for (size_t i = 0; i < in.size(); ++i) {
        const char c = in[i];
        if (c == '{' || c == '<') ++depth;
        if (depth == 0 && c >= 'a' && c <= 'z') out += kLower[c - 'a'];
        else if (depth == 0 && c >= 'A' && c <= 'Z') out += kUpper[c - 'A'];
        else out += c;
        if (c == '}' || c == '>') depth = depth > 0 ? depth - 1 : 0;
        if (depth == 0 && (static_cast<unsigned char>(c) & 0xC0) != 0x80 && c != ' ') ++letters; // code points, not bytes
    }
    out += ' ';
    for (u32 i = 0, n = (letters * 2 + 4) / 5; i < n; ++i) out += '~';
    out += ']';
}

// Assets, logs, strings and atlases for the runtime
struct EngineHost final : mkui::Host {
    render::Renderer* renderer = nullptr;
    const loc::Strings* strings = nullptr;
    const input::Actions* actions = nullptr; // from the last update: "<action:name>" shows the player's own bindings
    u64 atlasUser = g_nextAtlasUser++;

    // Of the file read last: the picture it replaces (platform/Paths.h replacedAssetFile), at whose size decodeImage gives it
    std::string replaced;

    // Texts a tool hasn't saved yet (live connection assets/preview), read instead of the files
    std::map<std::string, std::string> unsaved;

    bool readFile(const std::string& assetPath, std::string& out) override {
        if (const auto own = unsaved.find(assetPath); own != unsaved.end()) {
            replaced.clear();
            out = own->second;
            return true;
        }
        const std::string path = findAssetFile(assetPath);
        replaced = replacedAssetFile(assetPath);
        return !path.empty() && readTextFile(path, out);
    }
    u64 fileTime(const std::string& assetPath) override {
        const std::string path = findAssetFile(assetPath);
        return path.empty() ? 0 : fileWriteTime(path);
    }
    std::vector<std::string> listFiles(const std::string& assetFolder, const char* extension) override {
        const std::string dir = findAsset("assets/" + assetFolder);
        return dir.empty() ? std::vector<std::string>{} : mealkit::listFiles(dir, extension);
    }
    void log(mkui::LogLevel level, const std::string& message) override {
        if (level == mkui::LogLevel::Warn) MEALKIT_WARN("%s", message.c_str());
        else MEALKIT_INFO("%s", message.c_str());
    }
    bool pseudo = false;
    std::string pseudoText;
    const std::string& text(const std::string& key) override {
        const std::string& t = strings ? strings->get(key) : key;
        if (!pseudo) return t;
        pseudoize(t, pseudoText);
        return pseudoText;
    }
    bool actionInputs(const std::string& action, std::string& inputs) override {
        static constexpr const char* kKinds[] = {"Button", "Axis", "Axis2", "Delta", "Delta2"}; // input::ActionKind
        if (!actions) return true; // a frontend without input: nothing bound
        const i32 index = actionIndex(*actions, action);
        if (index < 0) return false;
        const input::Action& a = actions->binding(static_cast<u32>(index));
        inputs = mkui::bindingInputs(kKinds[static_cast<size_t>(a.kind)], a.keys, a.mouse, a.pad, actions->lastDevice() == input::Device::Gamepad);
        return true;
    }
    static i32 actionIndex(const input::Actions& actions, std::string_view name) {
        for (u32 i = 0; i < actions.count(); ++i)
            if (actions.id(i) == name) return static_cast<i32>(i);
        return -1;
    }
    bool clipboard(std::string& text) override { return clipboardText(text); }
    void setClipboard(const std::string& text) override { setClipboardText(text); }
    bool decodeImage(const std::string& bytes, u32& width, u32& height, std::vector<u8>& rgba) override { return decodeFor(replaced, bytes, width, height, rgba); }
    // Any thread. before: the file of the picture this one replaces, or nothing
    static bool decodeFor(const std::string& before, const std::string& bytes, u32& width, u32& height, std::vector<u8>& rgba) {
        if (!decodeOwn(bytes, width, height, rgba)) return false;
        u32 rw = 0, rh = 0;
        if (!before.empty() && sizeOf(before, rw, rh) && (rw != width || rh != height)) {
            rgba = resize(rgba.data(), width, height, rw, rh);
            width = rw;
            height = rh;
        }
        return true;
    }
    static bool sizeOf(const std::string& file, u32& width, u32& height) {
        constexpr size_t kHeader = 4096; // the cook writes the original size right after a PNG's first chunk
        std::string start;
        return !file.empty() && readFileStart(file, kHeader, start) && render::pictureSize(start, width, height);
    }

    // Pictures that load beside the game. A pool of its own share, so that it is there until the last of them is over
    std::deque<jobs::Task> tasks;
    bool pool = false;
    bool runJob(std::function<void()> job) override {
        if (!pool) jobs::acquire();
        pool = true;
        std::erase_if(tasks, [](const jobs::Task& t) { return t.isReady(); });
        if (jobs::workerCount() == 0) return false; // the browser: one at a time, in render()
        tasks.push_back(jobs::run(std::move(job)));
        return true;
    }
    ~EngineHost() override {
        tasks.clear(); // waits for them
        if (pool) jobs::release();
    }
    bool loadImage(const std::string& assetPath, u32& width, u32& height, std::vector<u8>& rgba) override {
        const std::string path = findAssetFile(assetPath);
        std::string bytes;
        return !path.empty() && readTextFile(path, bytes) && decodeFor(replacedAssetFile(assetPath), bytes, width, height, rgba);
    }
    bool imageSize(const std::string& assetPath, u32& width, u32& height) override {
        const std::string before = replacedAssetFile(assetPath);
        return sizeOf(before.empty() ? findAssetFile(assetPath) : before, width, height);
    }
    static bool decodeOwn(const std::string& bytes, u32& width, u32& height, std::vector<u8>& rgba) {
        // A picture the cook packed for sprites (compressedSprites) that the UI shows as well
        if (render::isCompressedSpriteFile(bytes)) return render::compressedSpritePixels(bytes, width, height, rgba);
        int w = 0, h = 0, channels = 0;
        u8* pixels = stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(bytes.data()), static_cast<int>(bytes.size()), &w, &h, &channels, 4);
        if (!pixels) return false;
        width = static_cast<u32>(w);
        height = static_cast<u32>(h);
        // A picture the browser cook halved goes back to its own size: UI layout and the atlas use the pixel size
        if (u32 ow = 0, oh = 0; originalSize(bytes, ow, oh) && (ow != width || oh != height)) {
            rgba = resize(pixels, width, height, ow, oh);
            width = ow;
            height = oh;
        } else rgba.assign(pixels, pixels + static_cast<size_t>(width) * height * 4);
        stbi_image_free(pixels);
        return true;
    }
    u32 atlasPages(mkui::AtlasKind) override { return renderer ? renderer->uiAtlasPages() : 1; }
    bool drawsLayers() override { return true; }
    void uploadAtlas(mkui::AtlasKind atlas, u32 x, u32 y, u32 w, u32 h, const u8* pixels) override {
        if (!renderer || atlasUser != g_atlasUser) return;
        u32& pages = g_atlasPages[atlas == mkui::AtlasKind::Glyphs ? 0 : 1];
        pages = std::max(pages, x / mkui::kAtlasSize + 1); // page p comes with p atlas widths added to x
        renderer->updateUiAtlas(atlas == mkui::AtlasKind::Glyphs ? render::UiAtlas::Glyphs : render::UiAtlas::Images, x, y, w, h, pixels);
    }
};

mkui::ValueKind kindOf(reflect::Kind k) {
    switch (k) {
    case reflect::Kind::Bool: return mkui::ValueKind::Bool;
    case reflect::Kind::Int: return mkui::ValueKind::Int;
    case reflect::Kind::UInt: return mkui::ValueKind::UInt;
    case reflect::Kind::Float: return mkui::ValueKind::Float;
    case reflect::Kind::Ticks: return mkui::ValueKind::Ticks;
    case reflect::Kind::Color: return mkui::ValueKind::Color;
    case reflect::Kind::String: return mkui::ValueKind::String;
    case reflect::Kind::Array: return mkui::ValueKind::Array;
    case reflect::Kind::Struct: return mkui::ValueKind::Struct;
    default: return mkui::ValueKind::Other;
    }
}

// View models are Reflect types (MEALKIT_VIEWMODEL): Model::type is a reflect::TypeInfo
struct ReflectBinder final : mkui::Binder {
    bool resolve(const mkui::Model& model, const std::string& path, mkui::Value& out) const override {
        const reflect::ValueInfo* v = nullptr;
        void* data = nullptr;
        if (!reflect::resolvePath(*static_cast<const reflect::TypeInfo*>(model.type), model.data, path, v, data)) return false;
        out = {};
        out.kind = kindOf(v->kind);
        out.size = v->size;
        out.data = data;
        out.info = v;
        if (!v->enumNames.empty()) out.enumNames = &v->enumNames;
        out.ticksPerSecond = static_cast<f64>(reflect::tickRate());
        if (v->kind == reflect::Kind::Array && v->element) {
            out.count = v->count;
            out.elementSize = v->element->size;
            out.elementKind = kindOf(v->element->kind);
            out.elementType = v->element->type;
        }
        return true;
    }
    const char* typeName(const mkui::Model& model) const override { return static_cast<const reflect::TypeInfo*>(model.type)->name; }
    void format(const mkui::Value& value, std::string& out) const override {
        out += reflect::formatScalar(*static_cast<const reflect::ValueInfo*>(value.info), value.data);
    }
};

EngineHost& engineHost() { // document reading outside ui::System (no renderer or strings)
    static EngineHost host;
    return host;
}

// Minutes the computer's clock is ahead of UTC, now
i32 clockOffsetMinutes() {
    const std::time_t now = std::time(nullptr);
    const std::tm* utc = std::gmtime(&now);
    if (!utc) return 0;
    std::tm t = *utc;
    t.tm_isdst = -1; // as local time: what it is off by is the offset
    const std::time_t back = std::mktime(&t);
    return back == static_cast<std::time_t>(-1) ? 0 : static_cast<i32>((now - back) / 60);
}

// The keys of this frame that edit text, in order. Backspace alone comes as Input::backspaces
void textKeysOf(const Input& input, std::vector<mkui::TextKey>& out) {
    using Kind = mkui::TextKey::Kind;
    out.clear();
    for (const KeyPress& p : input.presses()) {
        const auto add = [&](Kind kind) { out.push_back({kind, p.shift, p.word}); };
        switch (p.vk) {
        case key::Left: add(Kind::Left); break;
        case key::Right: add(Kind::Right); break;
        case key::Up: add(Kind::Up); break;
        case key::Down: add(Kind::Down); break;
        case key::Home: add(Kind::Home); break;
        case key::End: add(Kind::End); break;
        case key::Delete: add(Kind::Delete); break;
        case key::Backspace:
            if (p.word) add(Kind::Backspace);
            break;
        case 'A':
            if (p.command) add(Kind::SelectAll);
            break;
        case 'C':
            if (p.command) add(Kind::Copy);
            break;
        case 'X':
            if (p.command) add(Kind::Cut);
            break;
        case 'V':
            if (p.command) add(Kind::Paste);
            break;
        case 'Z':
            if (p.command) add(p.shift ? Kind::Redo : Kind::Undo);
            break;
        case 'Y':
            if (p.command) add(Kind::Redo);
            break;
        default: break;
        }
    }
}

// Whether the game uses Tab itself (a scoreboard): then it moves the focus only out of a text input
bool bindsTab(const input::Actions& actions) {
    for (u32 i = 0; i < actions.count(); ++i) {
        const std::string& keys = actions.binding(i).keys;
        for (size_t at = keys.find("Tab"); at != std::string::npos; at = keys.find("Tab", at + 3)) {
            const auto letter = [&](size_t k) { return k < keys.size() && std::isalnum(static_cast<unsigned char>(keys[k])); };
            if ((at == 0 || !letter(at - 1)) && !letter(at + 3)) return true;
        }
    }
    return false;
}

mkui::Model model(reflect::View v) { return {v.type, const_cast<void*>(v.data)}; }

} // namespace

bool loadTheme(Theme& out, std::vector<std::string>* errors) { return mkui::loadTheme(out, engineHost(), errors); }
bool loadDocument(const std::string& assetPath, Document& out, const Theme* theme) {
    return mkui::loadDocument(assetPath, out, engineHost(), theme);
}
bool parseDocument(const std::string& text, const std::string& assetPath, Document& out, const Theme* theme) {
    return mkui::parseDocument(text, assetPath, out, engineHost(), theme);
}

struct System::Impl {
    EngineHost host;
    ReflectBinder binder;
    mkui::System ui{host, binder};
    f32 safe[4] = {}; // setSafeArea
    std::string language;                // of the locale set last
    std::vector<mkui::TextKey> textKeys; // keeps its capacity
    bool reads = false;                  // setScreenReader
    u32 hiddenFrames = 0;                // hideFor
    f32 dpi = 96.0f;                     // the window's, or setDisplay
    mkui::DeviceClass device = mkui::DeviceClass::Desktop;
    bool displaySet = false;
    std::vector<mkui::FrameInput::Finger> fingers;

    void followLanguage() {
        if (!host.strings || host.strings->language() == language) return;
        language = host.strings->language();
        mkui::Locale locale = mkui::localeOf(language);
        locale.offsetMinutes = clockOffsetMinutes();
        ui.setMirrored(locale.rightToLeft);
        ui.setLocale(locale);
    }

    mkui::Viewport viewportOf(const render::Viewport& v) const { return {v.x, v.y, v.width, v.height, {safe[0], safe[1], safe[2], safe[3]}, dpi, device}; }

    void takeAtlas() {
        if (!host.renderer || host.atlasUser == g_atlasUser) return;
        clearAtlases(*host.renderer);
        g_atlasUser = host.atlasUser;
        ui.reload();
    }

    // The packer leaves gaps between entries and linear filtering reads them: leftovers from the previous user would show as specks around text
    static void clearAtlases(render::Renderer& renderer) {
        if (g_atlasUser == 0) return; // nothing written yet
        const std::vector<u8> zeros(static_cast<size_t>(render::kUiAtlasSize) * render::kUiAtlasSize * 4);
        const u32 most = renderer.uiAtlasPages(); // the renderer may be another one than before
        for (u32 page = 0; page < std::min(g_atlasPages[0], most); ++page)
            renderer.updateUiAtlas(render::UiAtlas::Glyphs, page * render::kUiAtlasSize, 0, render::kUiAtlasSize, render::kUiAtlasSize, zeros.data());
        for (u32 page = 0; page < std::min(g_atlasPages[1], most); ++page)
            renderer.updateUiAtlas(render::UiAtlas::Images, page * render::kUiAtlasSize, 0, render::kUiAtlasSize, render::kUiAtlasSize, zeros.data());
    }
};

System::System() : m(new Impl()) {}
System::~System() { delete m; }

void System::init(render::Renderer* renderer, const loc::Strings* strings) {
    m->host.renderer = renderer;
    m->host.strings = strings;
    if (renderer) {
        Impl::clearAtlases(*renderer);
        g_atlasUser = m->host.atlasUser;
    }
    m->ui.reload();
}

void System::setImageStreaming(bool on, f32 budgetMs) { m->ui.setImageStreaming(on, budgetMs); }
void System::preloadImage(const std::string& assetPath) { m->ui.preloadImage(assetPath); }
void System::preload(const std::string& uiPath) { m->ui.preload(uiPath); }
u32 System::imagesLoading() const { return m->ui.imagesLoading(); }
ScreenId System::open(const std::string& uiPath, i32 layer) { return m->ui.open(uiPath, layer); }
ScreenId System::openWorld(const std::string& uiPath) { return m->ui.openWorld(uiPath); }
void System::close(ScreenId screen) { m->ui.close(screen); }
bool System::isOpen(ScreenId screen) const { return m->ui.isOpen(screen); }
void System::closeAll() { m->ui.closeAll(); }
void System::bind(ScreenId screen, reflect::View viewModel) { m->ui.bind(screen, model(viewModel)); }
void System::setScale(f32 uiScale) { m->ui.setScale(uiScale); }
f32 System::scale() const { return m->ui.scale(); }
void System::setTextScale(f32 scale) { m->ui.setTextScale(scale); }
void System::setReducedMotion(bool on) { m->ui.setReducedMotion(on); }
void System::setHighContrast(bool on) { m->ui.setHighContrast(on); }
void System::setScreenReader(bool on) {
    if (m->reads && !on) stopSpeaking();
    m->reads = on;
    m->ui.setScreenReader(on);
}
void System::setSpeechRate(f32 rate) { mealkit::setSpeechRate(rate); }
void System::say(const std::string& text, bool now) { m->ui.say(text, now); }
mkui::System& System::runtime() { return m->ui; }
void System::toast(const std::string& uiPath, f64 seconds, reflect::View viewModel, i32 layer) { m->ui.toast(uiPath, seconds, model(viewModel), layer); }
void System::setSafeArea(f32 top, f32 right, f32 bottom, f32 left) { m->safe[0] = top, m->safe[1] = right, m->safe[2] = bottom, m->safe[3] = left; }
void System::setDisplay(f32 dpi, mkui::DeviceClass device) { m->dpi = dpi, m->device = device, m->displaySet = true; }
void System::setSafeMargin(f32 share) { m->ui.setSafeMargin(share); }

// Moves and presses of ui.* actions
static void navigationOf(const input::Actions& a, mkui::FrameInput& f) {
    f.navigation = true;
    f.up = a.pressed("ui.up");
    f.down = a.pressed("ui.down");
    f.left = a.pressed("ui.left");
    f.right = a.pressed("ui.right");
    f.confirm = a.pressed("ui.confirm");
    f.back = a.pressed("ui.back");
    f.holdUp = a.down("ui.up");
    f.holdDown = a.down("ui.down");
    f.holdLeft = a.down("ui.left");
    f.holdRight = a.down("ui.right");
    if (EngineHost::actionIndex(a, "ui.pick") >= 0) f.pick = a.pressed("ui.pick"); // optional: ui.confirm picks up what isn't a button too
    if (EngineHost::actionIndex(a, "ui.stick") >= 0) { // optional
        const Vec2 stick = a.axis2("ui.stick");
        f.stickX = stick.x;
        f.stickY = -stick.y; // y is down on the screen
    }
}

void System::update(const FrameInput& in, const render::Viewport& viewport, f64 dt) { update(&in, 1, viewport, dt); }

void System::update(const FrameInput* players, u32 count, const render::Viewport& viewport, f64 dt) {
    static const FrameInput kNobody;
    if (!players || count == 0) players = &kNobody, count = 1;
    const FrameInput& in = players[0];
    constexpr u32 kMaxPlayers = 4;
    count = std::min(count, kMaxPlayers);
    mkui::FrameInput all[kMaxPlayers];
    m->takeAtlas();
    m->followLanguage();
    m->host.actions = in.actions;
    mkui::FrameInput& f = all[0];
    const Input* input = in.input;
    if (input && !m->displaySet) m->dpi = input->dpi(), m->device = static_cast<mkui::DeviceClass>(input->device());
    if (input && in.mouseAllowed) {
        f.mouse = true;
        f.mouseX = input->mouseX();
        f.mouseY = input->mouseY();
        f.mouseDown = input->mouseDown(MouseButton::Left);
        f.mousePressed = input->mousePressed(MouseButton::Left);
        f.mouseMoved = input->mouseMoved();
        f.wheel = input->wheelDelta();
        f.touch = input->touch();
        f.altPressed = input->mousePressed(MouseButton::Right);
        m->fingers.clear();
        for (const Finger& finger : input->fingers()) m->fingers.push_back({finger.id, finger.x, finger.y});
        f.fingers = m->fingers.data();
        f.fingerCount = static_cast<u32>(m->fingers.size());
    }
    if (input && in.keyboardAllowed) {
        f.typing = true;
        f.text = &input->text();
        f.backspaces = input->backspaces();
        f.enter = input->keyPressed(key::Enter);
        f.escape = input->keyPressed(key::Escape);
        f.shift = input->keyDown(key::Shift);
        textKeysOf(*input, m->textKeys);
        f.textKeys = m->textKeys.data();
        f.textKeyCount = static_cast<u32>(m->textKeys.size());
        for (const KeyPress& p : input->presses())
            if (p.vk == key::Tab && !p.command && !input->keyDown(key::Alt) && (m->ui.editingText() || !in.actions || !bindsTab(*in.actions)))
                f.tab = p.shift ? -1 : 1;
    }
    for (u32 p = 0; p < count; ++p)
        if (players[p].actions && players[p].keyboardAllowed) navigationOf(*players[p].actions, all[p]);
    if (f.typing && input->textReplaces() && m->ui.editingText()) { // a whole new value: one backspace takes the old one out
        static constexpr mkui::TextKey kAll{mkui::TextKey::Kind::SelectAll, false, false};
        mkui::FrameInput select;
        select.typing = true;
        select.textKeys = &kAll;
        select.textKeyCount = 1;
        m->ui.update(select, m->viewportOf(viewport), 0.0);
        f.backspaces = 1;
    }
    m->ui.update(all, count, m->viewportOf(viewport), dt);
    if (m->reads)
        for (const mkui::Announcement& said : m->ui.announcements()) speak(said.text, said.now, m->language);
}

const std::vector<Action>& System::actions() const { return m->ui.actions(); }
bool System::wantsMouse() const { return m->ui.wantsMouse(); }
bool System::wantsFinger(u32 id) const { return m->ui.wantsFinger(id); }
bool System::wantsKeyboard() const { return m->ui.wantsKeyboard(); }
bool System::wantsKeyboard(u32 localPlayer) const { return m->ui.wantsKeyboard(localPlayer); }
bool System::editingText(std::string& value, u32& maxLength) const { return m->ui.editingText(value, maxLength); }

void System::setCamera(const Mat4& viewProj) { m->ui.setCamera(&viewProj.m[0][0]); }
void System::setCamera(u32 view, const Mat4& viewProj, const render::Viewport& part) {
    const mkui::Viewport p = m->viewportOf(part);
    m->ui.setCamera(view, &viewProj.m[0][0], &p);
}
void System::setTagView(u32 view) { m->ui.setTagView(view); }
void System::setPlayer(ScreenId screen, i32 localPlayer, const render::Viewport* part) {
    if (!part) return m->ui.setPlayer(screen, localPlayer);
    const mkui::Viewport p = m->viewportOf(*part);
    m->ui.setPlayer(screen, localPlayer, &p);
}
void System::drawAt(ScreenId templateScreen, Vec3 p, reflect::View viewModel, bool clampToEdges) {
    m->ui.drawAt(templateScreen, p.x, p.y, p.z, model(viewModel), clampToEdges);
}
void System::drawAt(ScreenId templateScreen, Vec3 p, reflect::View viewModel, const TagOptions& options) {
    m->ui.drawAt(templateScreen, p.x, p.y, p.z, model(viewModel), options);
}

void System::render(render::Renderer& renderer) {
    const std::vector<mkui::Quad>& quads = m->ui.render();
    if (m->hiddenFrames && m->hiddenFrames--) return;
    renderer.drawUi(reinterpret_cast<const render::UiQuad*>(quads.data()), static_cast<u32>(quads.size()));
}

void System::layout(const render::Viewport& viewport) {
    m->takeAtlas();
    m->ui.layout(m->viewportOf(viewport));
}

ScreenInfo System::info(ScreenId screen) const { return m->ui.info(screen); }
Vec2 System::screenToBoard(ScreenId screen, f32 pixelX, f32 pixelY) const {
    const ScreenInfo i = m->ui.info(screen);
    if (!(i.scale > 0.0f)) return {pixelX, pixelY};
    return {(pixelX - i.originX) / i.scale, (pixelY - i.originY) / i.scale};
}
std::vector<NodeBox> System::boxes(ScreenId screen) const { return m->ui.boxes(screen); }
void System::setDraft(ScreenId screen, const std::string* text) { m->ui.setDraft(screen, text); }
void System::setPreviewState(ScreenId screen, i32 node, mkui::State state) { m->ui.setPreviewState(screen, node, state); }
void System::moveFocus(ScreenId screen, int direction) { m->ui.moveFocus(screen, direction); }
void System::setFocusVisible(bool always) { m->ui.setFocusVisible(always); }
void System::hideFor(u32 frames) { m->hiddenFrames = frames; }
void System::setSolo(ScreenId screen) { m->ui.setSolo(screen); }
u32 System::quadCount() const { return m->ui.quadCount(); }
void System::setPseudoText(bool on) {
    if (m->host.pseudo == on) return;
    m->host.pseudo = on;
    m->ui.reload();
}
bool System::pseudoText() const { return m->host.pseudo; }
std::vector<ScreenId> System::screens() const { return m->ui.screens(); }
reflect::View System::viewModel(ScreenId screen) const {
    const mkui::Model vm = m->ui.model(screen);
    return vm ? reflect::View{static_cast<const reflect::TypeInfo*>(vm.type), vm.data} : reflect::View{};
}
bool System::press(ScreenId screen, const std::string& nodeName) { return m->ui.press(screen, nodeName); }
bool System::pressAny(const std::string& nodeName) { return m->ui.pressAny(nodeName); }
bool System::focusText(ScreenId screen, const std::string& nodeName) { return m->ui.focusText(screen, nodeName); }
bool System::editingText() const { return m->ui.editingText(); }

bool System::previewFile(const std::string& assetPath, const std::string* text, std::string& error) {
    std::map<std::string, std::string>& unsaved = m->host.unsaved;
    const auto shown = unsaved.find(assetPath);
    if (text ? shown != unsaved.end() && shown->second == *text : shown == unsaved.end()) return true;
    if (text) {
        // What a file on disk gets wrong already doesn't stop an edit of it: only more mistakes than that do
        const auto mistakes = [&](const std::string& of) {
            std::vector<std::string> errors;
            mkui::Theme theme;
            if (assetPath == mkui::kThemeFile) {
                const std::map<std::string, std::string> before = unsaved;
                unsaved[assetPath] = of; // what the host reads
                mkui::loadTheme(theme, m->host, &errors);
                unsaved = before;
                return errors;
            }
            mkui::loadTheme(theme, m->host);
            mkui::Document document;
            mkui::parseDocument(of, assetPath, document, m->host, &theme);
            return document.errors;
        };
        if (const std::vector<std::string> now = mistakes(*text); !now.empty()) {
            std::string saved;
            const std::string path = findAssetFile(assetPath);
            if (path.empty() || !readTextFile(path, saved) || now.size() > mistakes(saved).size()) {
                error = now.front();
                return false;
            }
        }
        unsaved[assetPath] = *text;
    } else unsaved.erase(assetPath);
    m->ui.reloadTheme(); // the theme and every open screen: a component may be in any of them
    return true;
}

// ---------------------------------------------------------------- Live connection ui/

void addLiveService(live::Server& server, std::function<System*()> system) {
    live::Service s;
    s.name = "ui";
    s.handle = [system](const live::Request& req) {
        live::Response r;
        System* ui = system ? system() : nullptr;
        if (!ui) {
            r.status = 503;
            r.body = "{\"ok\":false,\"error\":\"no game UI (not playing)\"}";
            return r;
        }
        if (req.method == "GET" && req.path == "screens") {
            std::string out = "{\"ok\":true,\"screens\":[";
            bool first = true;
            for (ScreenId id : ui->screens()) {
                const reflect::View vm = ui->viewModel(id);
                out += std::string(first ? "" : ",") + "{\"path\":" + live::jsonString(ui->info(id).path) +
                       ",\"model\":" + live::jsonString(vm.type ? vm.type->name : "") + "}";
                first = false;
            }
            r.body = out + "]}";
            return r;
        }
        if (req.method == "GET" && req.path == "values") {
            const std::string path = live::formValue(req.query, "screen");
            for (ScreenId id : ui->screens()) {
                const reflect::View vm = ui->viewModel(id);
                if (ui->info(id).path != path || !vm.type) continue;
                reflect::TextFields fields;
                reflect::toText(*vm.type, vm.data, fields);
                std::string out = "{\"ok\":true,\"model\":" + live::jsonString(vm.type->name) + ",\"values\":[";
                for (size_t i = 0; i < fields.size(); ++i)
                    out += std::string(i ? "," : "") + "[" + live::jsonString(fields[i].first) + "," + live::jsonString(fields[i].second) + "]";
                r.body = out + "]}";
                return r;
            }
            r.status = 404;
            r.body = "{\"ok\":false,\"error\":" + live::jsonString("no open screen " + path + " with a view model") + "}";
            return r;
        }
        if (req.method == "POST" && req.path == "hide") {
            ui->hideFor(static_cast<u32>(std::clamp(std::atoi(live::formValue(req.body, "frames").c_str()), 0, 600)));
            r.body = "{\"ok\":true}";
            return r;
        }
        r.status = 404;
        r.body = "{\"ok\":false,\"error\":\"unknown ui/ request\"}";
        return r;
    };
    server.addService(std::move(s));
    server.addPreview({".ui", [system](const std::string& path, const std::string* text, std::string& error) {
        System* ui = system ? system() : nullptr;
        if (ui) return ui->previewFile(path, text, error) ? 200 : 400;
        error = "no game UI (not playing)";
        return text ? 503 : 200;
    }});
}

} // namespace mealkit::ui
