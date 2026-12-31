// Unit tests of the ui module, built into the engine's mealkit_tests (engine repo builds only; docs/ENGINE_MODULES.md "Tests").
//   mealkit_tests --only ui
#include <limits>
#include <atomic>

#include "mealkit/core/SystemRegistry.h"
#include "mealkit/core/Composition.h"
#include "mealkit/core/DetMath.h"
#include "mealkit/core/Hash.h"
#include "mealkit/core/Log.h"
#include "mealkit/core/Memory.h"
#include "mealkit/core/Random.h"
#if MEALKIT_TEST_FRONT // front end (bug reports, audio): not in the Linux/macOS headless build
#include "mealkit/platform/ProcessPool.h"
#include <chrono>
#include <thread>
#endif
#include "mealkit/core/Zip.h"
#include "mealkit/jobs/Jobs.h"
#include "mealkit/core/Clock.h"
#include "mealkit/platform/Socket.h"
#include "mealkit/core/Reflect.h"
#include "mealkit/core/TextFormat.h"
#include "mealkit/platform/Image.h"
#include "mealkit/platform/Input.h"
#include "mealkit/platform/Pack.h"
#include "mealkit/platform/Paths.h"
#if MEALKIT_TEST_UI
#include "mealkit/ui/Document.h"
#include "mealkit/live/Server.h"
#include "mealkit/ui/Ui.h"
#include "mealkit/render/Renderer.h" // render::Viewport for layout
#endif

#include "TestRegistry.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

using namespace mealkit;

namespace {

#if MEALKIT_TEST_UI
MEALKIT_STRUCT(TestRowVm) {
    MEALKIT_FIELD(u32, value, 0, "값");
};

MEALKIT_VIEWMODEL(TestUiVm) {
    MEALKIT_FIELD(bool, sound, false, "소리");
    MEALKIT_FIELD(bool, showExtra, false, "더 보기");
    MEALKIT_FIELD(f32, volume, 0.5f, "볼륨");
    MEALKIT_LIST(TestRowVm, rows, 4, "줄");
};

TEST_CASE(ui, ui_layout) {
    const std::string oldRoot = projectRoot();
    const std::string dir = executableDirectory() + "/test_ui";
    createDirectories(dir + "/assets/ui");
    TEST_CHECK(writeTextFile(dir + "/assets/ui/theme.ui", "color panel #10203040\nnumber pad 20\n"));
    TEST_CHECK(writeTextFile(dir + "/assets/ui/menu.ui",
                             "board menu 1000 500\n"
                             "  navigation\n"
                             "  frame bar\n"
                             "    pos 0 0\n"
                             "    size 1000 100\n"
                             "    constraints leftright top\n"
                             "    layout row\n"
                             "    padding $pad\n"
                             "    gap 10\n"
                             "    align center\n"
                             "    fill $panel\n"
                             "    frame a\n      size 100 40\n    end\n"
                             "    frame grow\n      size fill 20\n    end\n"
                             "    frame b\n      size 50 60\n      toggle sound\n    end\n"
                             "  end\n"
                             "  frame corner\n    pos 900 450\n    size 100 50\n    constraints right bottom\n  end\n"
                             "  frame middle\n    pos 450 225\n    size 100 50\n    constraints center center\n  end\n"
                             "  frame list\n"
                             "    pos 0 200\n    size 300 hug\n    layout column\n    gap 5\n    list rows\n"
                             "    frame item\n      size 300 30\n    end\n"
                             "    frame previewOnly\n      size 300 30\n    end\n"
                             "  end\n"
                             "  frame extra\n    pos 0 400\n    size 10 10\n    visible showExtra\n  end\n"
                             "end\n"));
    TEST_CHECK(writeTextFile(dir + "/assets/ui/bad.ui", "board bad 100 100\n  frame x\n    size 10 nope\n  wobble\n  end\nend\n"));
    setProjectRoot(dir);

    ui::System sys;
    sys.init(nullptr, nullptr);
    TestUiVm vm;
    vm.rowsCount = 3;
    const ui::ScreenId menu = sys.open("ui/menu.ui");
    sys.bind(menu, vm);
    sys.layout({0, 0, 2000, 500}); // twice the width of the 1000×500 board → scale 1, the board stretches horizontally
    auto box = [&](const char* name) {
        for (const ui::NodeBox& b : sys.boxes(menu))
            if (b.name == name) return b;
        return ui::NodeBox{};
    };
    const ui::NodeBox bar = box("bar"), a = box("a"), grow = box("grow"), b = box("b");
    TEST_CHECK(bar.w == 2000 && bar.h == 100);                  // leftright: attached to both sides and stretched
    TEST_CHECK(a.x == 20 && a.y == 30 && a.w == 100);             // margin 20, centered (100 - 40) / 2
    TEST_CHECK(grow.x == 130 && grow.w == 2000 - 40 - 100 - 50 - 20 && grow.y == 40); // fill = remaining space
    TEST_CHECK(b.x == 2000 - 20 - 50 && b.y == 20);
    TEST_CHECK(box("corner").x == 1900 && box("corner").y == 450); // attached to the bottom right
    TEST_CHECK(box("middle").x == 950 && box("middle").y == 225);  // relative to the center
    u32 items = 0;
    for (const ui::NodeBox& n : sys.boxes(menu)) items += n.name == "item" ? 1u : 0u;
    TEST_CHECK(items == 3 && box("list").h == 3 * 30 + 2 * 5 && box("previewOnly").name.empty()); // the list has as many as the count, the example child is dropped
    TEST_CHECK(!box("extra").visible);
    vm.showExtra = true;
    vm.rowsCount = 4;
    sys.layout({0, 0, 2000, 500});
    TEST_CHECK(box("extra").visible && box("list").h == 4 * 30 + 3 * 5);

    TEST_CHECK(sys.press(menu, "b") && vm.sound); // toggles write their own field and fire an action
    TEST_CHECK(sys.actions().size() == 1 && sys.actions()[0].name == "changed" && sys.actions()[0].field == "sound");
    TEST_CHECK(sys.info(menu).errors.empty() && sys.info(menu).nodes == 1 + 4 + 2 + 1 + 4 + 1);

    // Grid: fixed/fr/auto/% tracks, cell spans, auto placement, in-cell alignment, content-fitted size
    TEST_CHECK(writeTextFile(dir + "/assets/ui/grid.ui",
                             "board grid 1000 500\n"
                             "  frame g\n    pos 0 0\n    size 1000 400\n    layout grid\n"
                             "    columns 100 1fr 2fr 10%\n    rows auto 1fr\n    gap 10 20\n    padding 10\n"
                             "    frame a\n      id p-a\n      size fill fill\n      cell 1 1\n    end\n"
                             "    frame tall\n      size 30 60\n      cell 1 2\n      justifySelf center\n    end\n"
                             "    frame wide\n      size fill 20\n      cell 2 2 1 2\n      alignSelf end\n    end\n"
                             "    frame autoPlaced\n      size 5 5\n    end\n"
                             "  end\n"
                             "  frame hug\n    pos 0 450\n    size hug hug\n    layout grid\n    columns auto auto\n    rows auto\n    gap 4\n"
                             "    frame x\n      size 40 10\n    end\n    frame y\n      size 60 30\n    end\n"
                             "  end\n"
                             "end\n"));
    const ui::ScreenId gridScreen = sys.open("ui/grid.ui");
    sys.layout({0, 0, 1000, 500});
    auto gbox = [&](const char* name) {
        for (const ui::NodeBox& b : sys.boxes(gridScreen))
            if (b.name == name) return b;
        return ui::NodeBox{};
    };
    // Inner 980×380, columns: 100, 10% = 98, remaining 980 - 100 - 98 - 60 = 722 → 1fr 240.67, 2fr 481.33. Rows: auto = 60 (tall), 1fr = 380 - 60 - 10 = 310
    const ui::NodeBox ga = gbox("a"), tall = gbox("tall"), wide = gbox("wide"), autoPlaced = gbox("autoPlaced");
    TEST_CHECK(sys.info(gridScreen).errors.empty());
    TEST_CHECK(ga.id == "p-a" && ga.x == 10 && ga.y == 10 && ga.w == 100 && ga.h == 60);
    TEST_CHECK(std::fabs(tall.x - (10 + 100 + 20 + (722.0f / 3.0f - 30) * 0.5f)) < 0.01f && tall.y == 10);
    TEST_CHECK(std::fabs(wide.w - (722.0f + 20)) < 0.01f && wide.y == 10 + 60 + 10 + 310 - 20); // two columns + gap between, bottom aligned
    TEST_CHECK(std::fabs(autoPlaced.x - (10 + 100 + 20 + 722.0f / 3.0f + 20)) < 0.01f && autoPlaced.y == 10); // first empty cell (row 1 column 3)
    TEST_CHECK(gbox("hug").w == 40 + 4 + 60 && gbox("hug").h == 30 && gbox("y").x == 44);

    const ui::ScreenId bad = sys.open("ui/bad.ui");
    const ui::ScreenInfo info = sys.info(bad);
    TEST_CHECK(info.errors.size() == 2 && info.errors[0].find("(3)") != std::string::npos && info.errors[1].find("(4)") != std::string::npos);
    // A list replaces the frame's widget, so scroll and list on one frame would never scroll: the parser says so
    TEST_CHECK(writeTextFile(dir + "/assets/ui/scrolllist.ui", "board s 100 100\n  frame x\n    scroll\n    list rows\n  end\nend\n"));
    const ui::ScreenInfo scrollList = sys.info(sys.open("ui/scrolllist.ui"));
    TEST_CHECK(scrollList.errors.size() == 1 && scrollList.errors[0].find("child frame") != std::string::npos);
    // The wheel scrolls a scroll area on a screen whose panel blocks the mouse (the settings screen shape)
    TEST_CHECK(writeTextFile(dir + "/assets/ui/scroller.ui",
                             "board sc 1000 500\n"
                             "  frame panel\n    pos 0 0\n    size 1000 500\n    fill #101010FF\n    layout column\n"
                             "    frame area\n      size 300 100\n      layout column\n      scroll\n"
                             "      frame items\n        size fill hug\n        layout column\n        gap 5\n        list rows\n"
                             "        frame item\n          size 300 30\n        end\n"
                             "      end\n"
                             "    end\n"
                             "  end\n"
                             "end\n"));
    sys.closeAll(); // screens above (the menu's filled bar) would take the mouse
    const ui::ScreenId scroller = sys.open("ui/scroller.ui");
    TestUiVm scrollVm;
    scrollVm.rowsCount = 4; // 4 × 30 + 3 × 5 = 135 in a 100 tall area
    sys.bind(scroller, scrollVm);
    sys.layout({0, 0, 1000, 500});
    auto itemsY = [&] {
        for (const ui::NodeBox& b : sys.boxes(scroller))
            if (b.name == "items") return b.y;
        return -1.0f;
    };
    TEST_CHECK(sys.info(scroller).errors.empty() && itemsY() == 0.0f);
    Input wheelInput;
    wheelInput.setMousePosition(50, 50);
    wheelInput.addWheel(-1.0f); // one notch down
    ui::FrameInput frame;
    frame.input = &wheelInput;
    sys.update(frame, {0, 0, 1000, 500}, 0.016);
    sys.layout({0, 0, 1000, 500});
    TEST_CHECK(itemsY() == -35.0f); // scrolled to the end (135 - 100), not past it
    setProjectRoot(oldRoot);
}
#endif

#if MEALKIT_TEST_UI
// What the window reports reaches "at dpi" and "at device" lines, and every finger presses a widget of its own
TEST_CASE(ui, ui_device_and_fingers) {
    const std::string oldRoot = projectRoot();
    const std::string dir = executableDirectory() + "/test_ui_device";
    createDirectories(dir + "/assets/ui");
    TEST_CHECK(writeTextFile(dir + "/assets/ui/touch.ui",
                             "board touch 1000 500\n  frame left\n    size 100 100\n    button left.press\n    at device phone size 200 100\n    at dpi >= 300 at width < 400 size 200 150\n  end\n"
                             "  frame right\n    pos 800 0\n    size 100 100\n    button right.press\n  end\nend\n"));
    setProjectRoot(dir);
    {
        ui::System sys;
        sys.init(nullptr, nullptr);
        const ui::ScreenId screen = sys.open("ui/touch.ui");
        TestUiVm vm; // a screen shows once it has a view model
        sys.bind(screen, vm);
        const auto left = [&] {
            for (const ui::NodeBox& b : sys.boxes(screen))
                if (b.name == "left") return b;
            return ui::NodeBox{};
        };
        Input input;
        const auto frame = [&] {
            ui::FrameInput in;
            in.input = &input;
            sys.update(in, {0, 0, 1000, 500}, 1.0 / 60.0);
            sys.layout({0, 0, 1000, 500});
        };
        frame();
        TEST_CHECK(sys.info(screen).errors.empty() && left().w == 100.0f && left().h == 100.0f);
        input.setDisplay(160.0f, DeviceKind::Phone);
        frame();
        TEST_CHECK(left().w == 200.0f && left().h == 100.0f);
        input.setDisplay(400.0f, DeviceKind::Phone); // 1000 pixels are 240 at 96 dpi
        frame();
        TEST_CHECK(left().h == 150.0f);
        sys.setDisplay(96.0f, mkui::DeviceClass::Headset); // the game knows better
        frame();
        TEST_CHECK(left().w == 100.0f);

        input.setTouch(true);
        input.setMousePosition(50, 50);
        input.setMouse(MouseButton::Left, true);
        input.setFinger(7, 850, 50);
        input.setFinger(9, 500, 400);
        frame();
        TEST_CHECK(sys.wantsFinger(7) && !sys.wantsFinger(9));
        input.beginFrame();
        input.setMouse(MouseButton::Left, false);
        input.liftFinger(7);
        input.liftFinger(9);
        bool l = false, r = false;
        const auto collect = [&] {
            for (const ui::Action& a : sys.actions()) l |= a.name == "left.press", r |= a.name == "right.press";
        };
        collect(); // the press may come when they go down or when they let go
        frame();
        collect();
        TEST_CHECK(l && r && !sys.wantsFinger(7));
    }
    setProjectRoot(oldRoot);
}

// Editor "Make component": a frame moved into ui/components/<name>.ui + use lays out exactly as before (in a layout and free)
TEST_CASE(ui, ui_extract_component) {
    const std::string oldRoot = projectRoot();
    const std::string dir = executableDirectory() + "/test_ui_component";
    createDirectories(dir + "/assets/ui/components");
    const std::string screen = "board s 800 400\n"
                               "  frame bar\n    pos 0 0\n    size 800 100\n    layout row\n    gap 10\n    padding 10\n"
                               "    frame button\n      # the look\n      size hug 60\n      layout row\n      padding 8 16\n      fill #334455\n"
                               "      radius 6\n      button play\n      text label\n        content Play\n        fontSize 24\n      end\n    end\n"
                               "    frame grow\n      size fill 20\n    end\n"
                               "  end\n"
                               "  frame corner\n    pos 600 300\n    size 200 100\n    constraints right bottom\n    fill #FF0000\n"
                               "    frame dot\n      pos 10 10\n      size 20 20\n    end\n  end\n"
                               "end\n";
    TEST_CHECK(writeTextFile(dir + "/assets/ui/s.ui", screen));
    setProjectRoot(dir);
    auto layoutBoxes = [](const std::string& file) {
        ui::System sys;
        sys.init(nullptr, nullptr);
        const ui::ScreenId id = sys.open(file);
        sys.layout({0, 0, 1600, 800});
        return sys.boxes(id);
    };
    const std::vector<ui::NodeBox> before = layoutBoxes("ui/s.ui");

    ui::Source source;
    TEST_CHECK(ui::parseSource(screen, source));
    ui::Source a, b;
    TEST_CHECK(!ui::extractComponent(source, {}, "x", "ui/components/x.ui", 1, 1, a));      // the board
    TEST_CHECK(!ui::extractComponent(source, {0, 0, 0}, "x", "ui/components/x.ui", 1, 1, a)); // a text
    const ui::NodeBox* button = nullptr;
    for (const ui::NodeBox& box : before)
        if (box.name == "button") button = &box;
    TEST_CHECK(button && ui::extractComponent(source, {0, 0}, "big_button", "ui/components/big_button.ui", static_cast<i32>(button->w + 0.5f),
                                              static_cast<i32>(button->h + 0.5f), a));
    TEST_CHECK(ui::extractComponent(source, {1}, "panel", "ui/components/panel.ui", 200, 100, b));
    const ui::SourceNode* use = ui::findNode(source, {0, 0});
    std::string v;
    TEST_CHECK(use && use->kind == "use" && use->name == "button" && use->args == "ui/components/big_button.ui" && use->children.empty());
    TEST_CHECK(ui::getProperty(*use, "size", v) && v == "hug 60" && !ui::getProperty(*use, "fill", v));
    TEST_CHECK(ui::findNode(a, {})->name == "big_button" && ui::getProperty(*ui::findNode(a, {}), "button", v) && v == "play");
    TEST_CHECK(ui::findNode(a, {0}) && ui::findNode(a, {0})->name == "label");
    TEST_CHECK(ui::getProperty(*ui::findNode(source, {1}), "constraints", v) && !ui::getProperty(*ui::findNode(b, {}), "constraints", v));
    TEST_CHECK(writeTextFile(dir + "/assets/ui/components/big_button.ui", ui::writeSource(a)));
    TEST_CHECK(writeTextFile(dir + "/assets/ui/components/panel.ui", ui::writeSource(b)));
    TEST_CHECK(writeTextFile(dir + "/assets/ui/s2.ui", ui::writeSource(source)));
    ui::Source reread;
    TEST_CHECK(ui::parseSource(ui::writeSource(a), reread) && ui::writeSource(reread) == ui::writeSource(a));

    const std::vector<ui::NodeBox> after = layoutBoxes("ui/s2.ui");
    TEST_CHECK(after.size() == before.size());
    for (size_t i = 0; i < before.size() && i < after.size(); ++i) {
        const bool same = before[i].name == after[i].name && std::fabs(before[i].x - after[i].x) < 0.01f && std::fabs(before[i].y - after[i].y) < 0.01f &&
                          std::fabs(before[i].w - after[i].w) < 0.01f && std::fabs(before[i].h - after[i].h) < 0.01f;
        if (!same)
            std::printf("  %s %.1f %.1f %.1f %.1f -> %s %.1f %.1f %.1f %.1f\n", before[i].name.c_str(), before[i].x, before[i].y, before[i].w, before[i].h,
                        after[i].name.c_str(), after[i].x, after[i].y, after[i].w, after[i].h);
        TEST_CHECK(same);
    }
    setProjectRoot(oldRoot);
}
#endif

#if MEALKIT_TEST_UI

// Editor drafts: a smaller document set before the next layout must not leave boxes pointing past it (the add + delete crash)
TEST_CASE(ui, ui_draft_before_layout) {
    const std::string oldRoot = projectRoot();
    const std::string dir = executableDirectory() + "/test_ui_draft";
    createDirectories(dir + "/assets/ui");
    TEST_CHECK(writeTextFile(dir + "/assets/ui/d.ui", "board d 100 100\n  frame a\n    size 10 10\n  end\n  frame b\n    size 10 10\n  end\nend\n"));
    setProjectRoot(dir);
    ui::System sys;
    sys.init(nullptr, nullptr);
    const ui::ScreenId s = sys.open("ui/d.ui");
    sys.layout({0, 0, 100, 100});
    TEST_CHECK(sys.boxes(s).size() == 3);
    const std::string smaller = "board d 100 100\nend\n";
    sys.setDraft(s, &smaller);
    TEST_CHECK(sys.boxes(s).empty() && sys.info(s).focus.empty()); // nothing laid out for the new document yet
    sys.layout({0, 0, 100, 100});
    TEST_CHECK(sys.boxes(s).size() == 1);
    setProjectRoot(oldRoot);
}
#endif

#if MEALKIT_TEST_UI

// A tool's unsaved texts over the live connection: a screen, a component in it and the theme, and back to the files
TEST_CASE(ui, ui_unsaved_files) {
    const std::string oldRoot = projectRoot();
    const std::string dir = executableDirectory() + "/test_ui_unsaved";
    createDirectories(dir + "/assets/ui/components");
    const std::string screen = "board d 100 100\n  use part ui/components/c.ui\n  end\nend\n", component = "board c 10 10\n  frame a\n    size 10 10\n  end\nend\n";
    TEST_CHECK(writeTextFile(dir + "/assets/ui/d.ui", screen) && writeTextFile(dir + "/assets/ui/components/c.ui", component));
    setProjectRoot(dir);
    {
        ui::System sys;
        sys.init(nullptr, nullptr);
        live::Server server;
        live::ServerConfig c;
        c.kind = "game";
        c.token = "t";
        TEST_CHECK(server.start(c));
        ui::System* playing = nullptr;
        ui::addLiveService(server, [&playing] { return playing; });
        const auto post = [&](const std::string& path, const std::string& text) { return server.handle("POST", "/t/assets/preview?session=s&path=" + path, "", text); };
        const ui::ScreenId s = sys.open("ui/d.ui");
        const auto nodes = [&] { return sys.layout({0, 0, 100, 100}), sys.boxes(s).size(); };
        const size_t saved = nodes();
        TEST_CHECK(post("ui%2Fd.ui", screen).status == 503); // the editor isn't playing
        playing = &sys;
        TEST_CHECK(post("ui%2Fcomponents%2Fc.ui", "board c 10 10\n  frame a\n    size 10 10\n  end\n  frame b\n    size 5 5\n  end\nend\n").status == 200 && nodes() == saved + 1);
        TEST_CHECK(post("ui%2Fd.ui", "board d 100 100\n  frame z\n    size 1 1\n  end\nend\n").status == 200 && nodes() == 2);
        const live::Response bad = post("ui%2Fd.ui", "board d 100 100\n  nonsense here\nend\n");
        TEST_CHECK(bad.status == 400 && bad.body.find("d.ui") != std::string::npos && nodes() == 2);
        TEST_CHECK(post("ui%2Ftheme.ui", "nonsense\n").status == 400 && post("ui%2Ftheme.ui", "color ink #ffffff\n").status == 200);
        TEST_CHECK(post("ui%2Fd.ui", "").status == 200 && nodes() == saved + 1);
        TEST_CHECK(post("ui%2Fcomponents%2Fc.ui", "").status == 200 && nodes() == saved);
    }
    setProjectRoot(oldRoot);
}
#endif

#if MEALKIT_TEST_UI

// Editor preview inputs: focus moves like the ui.* actions and is reported by name
TEST_CASE(ui, ui_preview_focus) {
    const std::string oldRoot = projectRoot();
    const std::string dir = executableDirectory() + "/test_ui_focus";
    createDirectories(dir + "/assets/ui");
    TEST_CHECK(writeTextFile(dir + "/assets/ui/f.ui", "board f 100 100\n  navigation\n  firstFocus a\n"
                                                     "  frame a\n    pos 0 0\n    size 100 20\n    button x\n  end\n"
                                                     "  frame b\n    pos 0 50\n    size 100 20\n    button y\n  end\nend\n"));
    setProjectRoot(dir);
    {
        ui::System sys;
        sys.init(nullptr, nullptr);
        const ui::ScreenId s = sys.open("ui/f.ui");
        sys.layout({0, 0, 100, 100});
        TEST_CHECK(sys.info(s).focus.empty());
        sys.moveFocus(s, 1); // nothing focused: the first focus
        TEST_CHECK(sys.info(s).focus == "a");
        sys.moveFocus(s, 1);
        TEST_CHECK(sys.info(s).focus == "b");
        sys.moveFocus(s, 0);
        TEST_CHECK(sys.info(s).focus == "a");
    }
    setProjectRoot(oldRoot);
}
#endif

#if MEALKIT_TEST_UI

// Editable .ui source (editor [UI] panel): every .ui in the repo writes back unchanged, edits touch only their lines
TEST_CASE(ui, ui_image_field) {
    // "src {field}" binds the image path to a view model string; a plain path stays fixed; the last src line wins
    ui::Document doc;
    TEST_CHECK(ui::parseDocument("board b 100 100\n"
                                 "  image a\n    src {portrait}\n  end\n"
                                 "  image b\n    src ui/icon.png\n  end\n"
                                 "  image c\n    src {x}\n    src ui/icon.png\n  end\nend\n",
                                 "ui/test.ui", doc));
    TEST_CHECK(doc.nodes.size() == 4);
    TEST_CHECK(doc.nodes[1].imageField == "portrait" && doc.nodes[1].image.empty());
    TEST_CHECK(doc.nodes[2].image == "ui/icon.png" && doc.nodes[2].imageField.empty());
    TEST_CHECK(doc.nodes[3].image == "ui/icon.png" && doc.nodes[3].imageField.empty());

    // flip mirrors an image; scaleField scales a box by a number field
    ui::Document flipped;
    TEST_CHECK(ui::parseDocument("board b 100 100\n  image a\n    src ui/icon.png\n    flip horizontal\n    scaleField zoom\n  end\nend\n",
                                 "ui/test.ui", flipped));
    TEST_CHECK(flipped.nodes.size() == 2 && flipped.nodes[1].flipX && !flipped.nodes[1].flipY && flipped.nodes[1].scaleField == "zoom");
    // offsetField moves a box by two number fields, opacityField fades it, brightness (also per state) whitens or darkens an image
    ui::Document moved;
    TEST_CHECK(ui::parseDocument("board b 100 100\n  image a\n    src ui/icon.png\n    offsetField dx dy\n    opacityField fade\n"
                                 "    brightnessField flash\n    brightness -0.2\n    on hover brightness 0.15\n  end\nend\n",
                                 "ui/test.ui", moved));
    TEST_CHECK(moved.nodes.size() == 2 && moved.nodes[1].offsetXField == "dx" && moved.nodes[1].offsetYField == "dy");
    TEST_CHECK(moved.nodes[1].opacityField == "fade" && moved.nodes[1].brightnessField == "flash");
    TEST_CHECK(moved.nodes[1].visual.brightness == -0.2f && moved.nodes[1].states.size() == 1);
    // fontSizeField takes a text node's size from a number field
    ui::Document sized;
    TEST_CHECK(ui::parseDocument("board b 100 100\n  text t\n    content hi\n    fontSizeField px\n  end\nend\n", "ui/test.ui", sized));
    TEST_CHECK(sized.nodes.size() == 2 && sized.nodes[1].fontSizeField == "px");
    ui::Document bad;
    TEST_CHECK(!ui::parseDocument("board b 100 100\n  image a\n    flip sideways\n  end\nend\n", "ui/test.ui", bad));
}
#endif

#if MEALKIT_TEST_UI

// A mod's picture (platform/Paths.h setAssetOverlays) is drawn at the size of the one it replaces, whatever its own
TEST_CASE(ui, ui_replaced_image) {
    const std::string oldRoot = projectRoot(), dir = executableDirectory() + "/test_ui_replaced";
    const std::vector<std::string> oldOverlays = assetOverlays();
    for (const char* folder : {"/assets/ui", "/assets/textures", "/mod/textures"}) createDirectories(dir + folder);
    const auto picture = [&](const std::string& name, u32 w, u32 h) {
        Image image;
        image.width = w, image.height = h;
        image.rgba.assign(static_cast<size_t>(w) * h * 4, 200);
        TEST_CHECK(savePng(dir + name, image));
    };
    picture("/assets/textures/p.png", 40, 30);
    picture("/mod/textures/p.png", 333, 250);
    picture("/mod/textures/new.png", 50, 20);
    TEST_CHECK(writeTextFile(dir + "/assets/ui/r.ui", "board r 400 400\n  image p\n    size hug hug\n    src textures/p.png\n  end\n"
                                                     "  image n\n    size hug hug\n    src textures/new.png\n  end\nend\n"));
    setProjectRoot(dir);
    setAssetOverlays({dir + "/mod"});
    {
        ui::System sys;
        sys.init(nullptr, nullptr);
        const ui::ScreenId s = sys.open("ui/r.ui");
        sys.layout({0, 0, 400, 400});
        TEST_CHECK(sys.info(s).errors.empty());
        for (const ui::NodeBox& b : sys.boxes(s)) {
            if (b.name == "p") TEST_CHECK(b.w == 40.0f && b.h == 30.0f);
            if (b.name == "n") TEST_CHECK(b.w == 50.0f && b.h == 20.0f);
        }
        TEST_CHECK(sys.boxes(s).size() >= 2);
    }
    { // In the background the places have those sizes before a picture is there, and closing the system waits for the jobs
        ui::System sys;
        sys.init(nullptr, nullptr);
        sys.setImageStreaming(true);
        sys.preload("ui/r.ui");
        TEST_CHECK(sys.imagesLoading() == 2);
        const ui::ScreenId s = sys.open("ui/r.ui");
        sys.layout({0, 0, 400, 400});
        TEST_CHECK(sys.imagesLoading() == 2); // the same two, not again
        for (const ui::NodeBox& b : sys.boxes(s)) {
            if (b.name == "p") TEST_CHECK(b.w == 40.0f && b.h == 30.0f);
            if (b.name == "n") TEST_CHECK(b.w == 50.0f && b.h == 20.0f);
        }
    }
    setAssetOverlays(oldOverlays);
    setProjectRoot(oldRoot);
}
#endif

#if MEALKIT_TEST_UI

TEST_CASE(ui, ui_source) {
    const std::string engine = std::string(MEALKIT_ENGINE_DIR);
    const std::string data = engine + "/engine/tests/data";
    std::vector<std::string> dirs = {engine + "/templates/empty/assets/ui", data + "/assets/ui", data + "/modules/cooldown/assets/ui"};
    // Samples are fetched by tools/sample.ps1 and may be missing: scan the ones present, the copies in tests/data always
    for (const std::string& sample : listDirectories(engine + "/samples")) {
        dirs.push_back(engine + "/samples/" + sample + "/assets/ui");
        for (const std::string& module : listDirectories(engine + "/samples/" + sample + "/modules"))
            dirs.push_back(engine + "/samples/" + sample + "/modules/" + module + "/assets/ui");
    }
    u32 files = 0;
    for (const std::string& dir : dirs)
        for (const std::string& name : listFiles(dir, ".ui")) {
            if (name == "theme.ui") continue; // theme format, no board
            std::string text;
            TEST_CHECK(readTextFile(dir + "/" + name, text));
            std::string lf;
            for (char c : text)
                if (c != '\r') lf += c;
            ui::Source source;
            std::string error;
            const bool ok = ui::parseSource(lf, source, &error);
            if (!ok || ui::writeSource(source) != lf) std::printf("  %s/%s: %s\n", dir.c_str(), name.c_str(), ok ? "writes back differently" : error.c_str());
            TEST_CHECK(ok && ui::writeSource(source) == lf);
            ++files;
        }
    TEST_CHECK(files >= (listDirectories(engine + "/samples").empty() ? 5u : 20u));

    // Sample screens with components: Document nodes map back to source nodes (a use subtree to the use node)
    // menu.ui comes with the sandbox's screens source module (its own assets/, not the sample's)
    const std::pair<const char*, std::string> screens[] = {{"ui/hud.ui", data + "/assets/ui/hud.ui"},
                                                           {"ui/menu.ui", data + "/assets/ui/menu.ui"},
                                                           {"ui/settings.ui", data + "/assets/ui/settings.ui"}};
    for (const auto& [screen, file] : screens) {
        std::string text;
        TEST_CHECK(readTextFile(file, text));
        ui::Source source;
        TEST_CHECK(ui::parseSource(text, source));
        ui::Document doc;
        ui::parseDocument(text, screen, doc);
        const std::vector<ui::SourcePath> map = ui::mapDocumentNodes(source, doc);
        TEST_CHECK(map.size() == doc.nodes.size() && !map.empty() && map[0].empty());
        for (size_t i = 0; i < map.size(); ++i) {
            const ui::SourceNode* n = ui::findNode(source, map[i]);
            TEST_CHECK(n && (n->kind == "use" || n->name == doc.nodes[i].name));
        }
    }

    const std::string text = "# header comment\n@format ui 1\nboard b 100 100\n  navigation\n  frame a\n    # about a\n    pos 1 2\n"
                             "    fill $panel\n    on hover fill #FFFFFF\n    text t\n      key x\n    end\n  end\n"
                             "  frame c\n  end\nend\n";
    ui::Source s;
    TEST_CHECK(ui::parseSource(text, s) && ui::writeSource(s) == text && !s.exported);
    ui::SourceNode* a = ui::findNode(s, {0});
    TEST_CHECK(a && a->name == "a" && ui::findNode(s, {0, 0})->name == "t" && !ui::findNode(s, {2}));
    std::string v;
    TEST_CHECK(ui::getProperty(*a, "fill", v) && v == "$panel" && ui::getProperty(*a, "on hover fill", v) && v == "#FFFFFF");
    ui::setProperty(*a, "pos", "10 20");          // replaced in place
    ui::setProperty(*a, "radius", "$radius");     // added after the last property, before the child
    ui::setProperty(*ui::findNode(s, {1}), "size", "50 hug"); // node without properties
    TEST_CHECK(ui::removeProperty(*a, "on hover fill") && !ui::removeProperty(*a, "on hover fill"));
    TEST_CHECK(ui::writeSource(s) == "# header comment\n@format ui 1\nboard b 100 100\n  navigation\n  frame a\n    # about a\n"
                                     "    pos 10 20\n    fill $panel\n    radius $radius\n    text t\n      key x\n    end\n  end\n"
                                     "  frame c\n    size 50 hug\n  end\nend\n");

    // Tree edits: add, move into another node and back between siblings, remove; the board can't move or go
    ui::SourceNode img;
    img.kind = "image";
    img.name = "icon";
    img.items.push_back({"src ui/icon.png", -1});
    TEST_CHECK((ui::addNode(s, {}, 1, img) == ui::SourcePath{1}) && ui::findNode(s, {2})->name == "c");
    ui::SourcePath moved;
    TEST_CHECK(ui::moveNode(s, {0, 0}, {2}, 0, &moved) && (moved == ui::SourcePath{2, 0})); // t from a into c
    TEST_CHECK(ui::findNode(s, {2, 0}) && ui::findNode(s, {2, 0})->name == "t" && ui::findNode(s, {0})->children.empty());
    TEST_CHECK(ui::moveNode(s, {2}, {}, 0, &moved) && (moved == ui::SourcePath{0}) && ui::findNode(s, {1})->name == "a");
    TEST_CHECK(!ui::moveNode(s, {0}, {0, 0}, 0) && !ui::moveNode(s, {}, {0}, 0) && !ui::removeNode(s, {}));
    TEST_CHECK(ui::removeNode(s, {2}) && !ui::findNode(s, {2}));
    TEST_CHECK(ui::writeSource(s) == "# header comment\n@format ui 1\nboard b 100 100\n  navigation\n  frame c\n    size 50 hug\n"
                                     "    text t\n      key x\n    end\n  end\n  frame a\n    # about a\n    pos 10 20\n    fill $panel\n"
                                     "    radius $radius\n  end\nend\n");
    ui::Document doc;
    ui::parseDocument(ui::writeSource(s), "ui/edited.ui", doc); // no theme here, so $radius is an error; the nodes are read anyway
    TEST_CHECK(doc.nodes.size() == 4 && doc.nodes[1].name == "c" && doc.nodes[2].name == "t" && doc.nodes[3].name == "a");

    // Clipboard text, unique names, wrapping
    const std::string clip = ui::writeNodeText(*ui::findNode(s, {0}));
    TEST_CHECK(clip == "frame c\n  size 50 hug\n  text t\n    key x\n  end\nend\n");
    ui::SourceNode pasted;
    TEST_CHECK(ui::parseNodeText(clip, pasted) && pasted.name == "c" && pasted.children.size() == 1);
    TEST_CHECK(!ui::parseNodeText("pos 1 2\n", pasted) && !ui::parseNodeText(clip + clip, pasted) && !ui::parseNodeText("frame a\n", pasted));
    TEST_CHECK(ui::uniqueName(s, "c") == "c2" && ui::uniqueName(s, "t") == "t2" && ui::uniqueName(s, "new") == "new");
    ui::SourceNode group;
    group.kind = "frame";
    group.name = "group";
    ui::SourcePath wrapped;
    TEST_CHECK(ui::wrapNode(s, {1}, group, &wrapped) && (wrapped == ui::SourcePath{1}));
    TEST_CHECK(ui::findNode(s, {1})->name == "group" && ui::findNode(s, {1, 0})->name == "a" && !ui::wrapNode(s, {}, group));

    ui::Source bad;
    std::string error;
    TEST_CHECK(!ui::parseSource("board b 1 1\n  frame a\nend\n", bad, &error) && error.find("missing end") != std::string::npos);
    TEST_CHECK(!ui::parseSource("frame a\nend\n", bad, &error) && !ui::parseSource("board b 1 1\nend\nend\n", bad, &error));
}

MEALKIT_VIEWMODEL(TestTypingVm) {
    MEALKIT_FIELD(std::string, name, {}, "Name");
    MEALKIT_FIELD(std::string, note, {}, "Note");
};

// Input::presses to the text input: caret, selection, words, undo, Tab, and a whole new value (Android's dialog)
TEST_CASE(ui, ui_text_keys) {
    const std::string oldRoot = projectRoot();
    const std::string dir = executableDirectory() + "/test_ui_typing";
    createDirectories(dir + "/assets/ui");
    TEST_CHECK(writeTextFile(dir + "/assets/ui/typing.ui",
                             "board typing 1000 500\n  navigation\n"
                             "  text name\n    size 400 50\n    textInput name ok\n  end\n"
                             "  text note\n    pos 0 100\n    size 400 50\n    textInput note ok\n  end\nend\n"));
    setProjectRoot(dir);
    {
        const render::Viewport viewport{0, 0, 1000, 500};
        TestTypingVm vm;
        Input in;
        ui::System sys;
        sys.init(nullptr, nullptr);
        const ui::ScreenId screen = sys.open("ui/typing.ui");
        sys.bind(screen, vm);
        sys.layout(viewport);
        TEST_CHECK(sys.info(screen).errors.empty());
        const auto frame = [&](auto&& keys) {
            in.beginFrame();
            keys();
            sys.update({&in, nullptr}, viewport, 0.02);
        };
        const auto type = [&](const char* text) {
            for (; *text; ++text) in.addText(static_cast<u32>(*text));
        };
        const auto press = [&](u8 vk) {
            in.setKey(vk, true);
            in.setKey(vk, false);
        };
        TEST_CHECK(sys.focusText(screen, "name"));
        frame([&] { type("one two"); });
        TEST_CHECK(vm.name == "one two");
        frame([&] { press(key::Home), press(key::Delete); });
        TEST_CHECK(vm.name == "ne two");
        frame([&] { type("O"); }); // at the caret, not at the end
        TEST_CHECK(vm.name == "One two");
        frame([&] { in.setKey(key::Shift, true), press(key::End), in.setKey(key::Shift, false); });
        frame([&] { type("K"); }); // over the selection
        TEST_CHECK(vm.name == "OK");
#if !defined(__APPLE__) // Cmd and Option there
        frame([&] { in.setKey(key::Control, true), press('Z'), in.setKey(key::Control, false); });
        TEST_CHECK(vm.name == "One two");
        frame([&] { press(key::End); });
        frame([&] { in.setKey(key::Control, true), press(key::Backspace), in.setKey(key::Control, false); });
        TEST_CHECK(vm.name == "One ");
#endif
        frame([&] { // the caret at the start, as after a tap there
            press(key::Home);
        });
        frame([&] {
            in.setTextReplaces();
            for (size_t i = 0; i < vm.name.size(); ++i) in.addText(8);
            type("new");
        });
        TEST_CHECK(vm.name == "new");
        frame([&] { press(key::Tab); });
        if (!sys.editingText()) sys.focusText(screen, "note"); // Tab only moves the focus
        frame([&] { type("b"); });
        TEST_CHECK(vm.name == "new" && vm.note == "b");
        in.beginFrame();
        TEST_CHECK(in.presses().empty() && !in.textReplaces());
    }
    setProjectRoot(oldRoot);
}

// "sound" lines: the node's own over the theme's, given once (the frontend plays them), and stand-in texts
TEST_CASE(ui, ui_sounds) {
    const std::string oldRoot = projectRoot();
    const std::string dir = executableDirectory() + "/test_ui_sounds";
    createDirectories(dir + "/assets/ui");
    TEST_CHECK(writeTextFile(dir + "/assets/ui/theme.ui", "@format ui 1\nsound press ui_click\n"));
    TEST_CHECK(writeTextFile(dir + "/assets/ui/menu.ui",
                             "@format ui 1\nboard menu 1000 500\n  navigation\n"
                             "  frame play\n    size 100 50\n    button play\n  end\n"
                             "  frame quit\n    pos 0 100\n    size 100 50\n    button quit\n    sound press ui_back\n  end\nend\n"));
    setProjectRoot(dir);
    {
        const render::Viewport viewport{0, 0, 1000, 500};
        Input in;
        ui::System sys;
        sys.init(nullptr, nullptr);
        const ui::ScreenId screen = sys.open("ui/menu.ui");
        sys.layout(viewport);
        TEST_CHECK(sys.info(screen).errors.empty());
        const auto pressed = [&](const char* node) {
            sys.press(screen, node);
            in.beginFrame();
            sys.update({&in, nullptr}, viewport, 0.02);
            return sys.sounds().size() == 1 ? sys.sounds()[0].event : std::string();
        };
        TEST_CHECK(pressed("play") == "ui_click");
        TEST_CHECK(pressed("quit") == "ui_back");
        in.beginFrame();
        sys.update({&in, nullptr}, viewport, 0.02);
        TEST_CHECK(sys.sounds().empty());
        sys.setPseudoText(true);
        TEST_CHECK(sys.pseudoText());
    }
    setProjectRoot(oldRoot);
}
#endif

} // namespace
