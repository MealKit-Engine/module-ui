#pragma once

#include "mealkit/render/Fwd.h"
#include "mealkit/core/Math.h"
#include "mealkit/core/Reflect.h"
#include "mealkit/core/Types.h"

#include "mkui/Ui.h"

#include <functional>
#include <string>
#include <vector>

namespace mealkit {
class Input;
namespace live {
class Server;
} // namespace live
namespace loc {
class Strings;
}
namespace input {
class Actions;
}
} // namespace mealkit

// Game screen UI (ROADMAP stage 1 "Game screen UI", docs/CODING_MODEL.md "How to build game UI" / "Connecting game code and UI").
// Glue over the mkui runtime (engine/libs/mkui, no engine headers): it reads assets through findAsset, string tables, Reflect view models,
// input actions, and draws mkui's quads with render::Renderer.
//   Screen = one assets/ui/*.ui (mkui/Document.h). The engine lays it out in retained mode and draws it in one 2D pass after 3D.
//   The connection to game code is only a one-way view model + actions:
//     MEALKIT_VIEWMODEL(HudVm) { MEALKIT_FIELD(u32, score, 0, "Score"); };
//     m_hud = ctx.ui.open("ui/hud.ui");  ctx.ui.bind(m_hud, m_hudVm);   // once
//     fillHud(world, m_hudVm);                                          // every frame: state → view model
//     for (const ui::Action& a : ctx.ui.actions()) onUiAction(a);       // actions fired by buttons/input widgets
//   UI doesn't modify simulation state. Only input widgets (toggles/sliders/selects) write values to their own view model fields and fire actions.
//   Coordinates are logical units of the board (reference 1920×1080), scale = min(width/board width, height/board height) × UI scale.
//   Rereads when files (.ui, theme, fonts, images) change. Controls are the mouse plus input actions ui.up/down/left/right/confirm/back (keyboard/gamepad),
//   and ui.pick if the project has it (picks a "drag" node up that is a button too). "<action:jump>" in a text shows the player's binding for the device in use
//   (theme lines "prompt pad.A <picture or text>", "prompt touch.A <text>" for on-screen controls say how), and "Jump (<action:jump>)" is "Jump" when it has none there.
//   Text input (textInput) writes keyboard-typed text (Input::text) into a string field and fires an action on Enter (the game doesn't receive the keyboard while typing).
//   It has a caret, a selection, the clipboard and undo; Tab goes to the next widget. Optional actions: ui.pick, ui.stick (an Axis2, for
//   "radialPick" wheels). Numbers, dates and plurals in texts ("{gold:n}") follow the string table's language.
namespace mealkit::ui {

using ScreenId = mkui::ScreenId;
using mkui::kNoScreen;
using Action = mkui::Action;
using SoundCue = mkui::SoundCue;
using ScreenInfo = mkui::ScreenInfo; // used by the preview panel and checks
using NodeBox = mkui::NodeBox;
using TagOptions = mkui::TagOptions; // drawAt: distance scaling and fading, staying at the screen's edge

struct FrameInput {
    const Input* input = nullptr;          // mouse (no mouse if absent)
    const input::Actions* actions = nullptr; // ui.* actions (no keyboard/gamepad controls if absent)
    bool mouseAllowed = true, keyboardAllowed = true;
};

class System {
public:
    System();
    ~System();
    System(const System&) = delete;
    System& operator=(const System&) = delete;

    // Renderer (where to upload atlases; layout only if absent), string table (text keys)
    void init(render::Renderer* renderer, const loc::Strings* strings);

    // Pictures load on the job workers and are uploaded within budgetMs a frame (mkui/Ui.h has the rules: a picture that isn't there yet leaves its place
    // empty, one that is on the screen never goes away for another). The game exe turns it on (project setting uiImageStreaming), the editor doesn't.
    // preload: ahead of their use, all that a .ui file names or one picture, for a loading screen that waits until imagesLoading() is 0
    void setImageStreaming(bool on, f32 budgetMs = 2.0f);
    void preload(const std::string& uiPath);
    void preloadImage(const std::string& assetPath);
    u32 imagesLoading() const;
    // A picture the game makes, drawn where a screen says "src live:<name>" or a bound field holds that: a video's frame, a portrait, a minimap.
    // Straight alpha RGBA8, width * height * 4 bytes (copied). Give it again for each new frame; 0 x 0 takes it away. Main thread
    void setPicture(const std::string& name, u32 width, u32 height, const u8* rgba);

    // Open/close screens. Screens with a larger layer draw on top and receive input first
    ScreenId open(const std::string& uiPath, i32 layer = 0);
    // Template for world-space UI (one name tag): not drawn as a screen, only via drawAt, receives no input
    ScreenId openWorld(const std::string& uiPath);
    void close(ScreenId screen);
    bool isOpen(ScreenId screen) const;
    void closeAll();
    // Bind a view model (MEALKIT_VIEWMODEL value, must live while the screen is open). Input widgets write values into it
    void bind(ScreenId screen, reflect::View viewModel);
    template <class Vm>
    void bind(ScreenId screen, Vm& viewModel) {
        bind(screen, reflect::View{&reflect::typeOf<Vm>(), &viewModel});
    }
    void setScale(f32 uiScale); // UI scale from settings (default 1)
    f32 scale() const;
    // Accessibility (the player's settings): letters alone larger (0.5 to 3), animations that move or repeat stop, the theme's "variant contrast"
    // lines, and a voice that reads the focused widget, new values and "live" texts (platform/Speech.h)
    void setTextScale(f32 scale);
    void setReducedMotion(bool on);
    void setHighContrast(bool on);
    void setScreenReader(bool on);
    void setSpeechRate(f32 rate); // 0.5 to 3 times the usual speed
    // Something the voice should say that no widget shows, or not for long ("Mina joined"). Nothing while the screen reader is off.
    // now: cuts off what is being said
    void say(const std::string& text, bool now = false);
    // Pixels a notch or system bars cover at the edges, and the share of the screen a TV may cut on each side (0 to 0.2): "safeArea"
    // nodes keep out of both. The game sets them (the platform layer doesn't ask the device yet)
    void setSafeArea(f32 top, f32 right, f32 bottom, f32 left);
    void setSafeMargin(f32 share);
    // The on-screen controls a finger can use now, by their gamepad names ("A", "LeftStick"); empty: none. While there are some, "<action:jump>"
    // in a text shows "touch.A" and not the key or the gamepad's button. game::TouchControls says so
    void setTouchControls(std::vector<std::string> names);
    // What "at dpi", "at width", "at height" and "at device" lines look at. Without this call it is what the window reports (Input::dpi, Input::device);
    // a game in a headset or on a television it knows of says so here
    void setDisplay(f32 dpi, mkui::DeviceClass device);

    // The engine every frame: input → state/actions (before game update). viewport is the screen area (pixels) to draw UI in
    void update(const FrameInput& in, const render::Viewport& viewport, f64 dt);
    // Several players on this PC (at most 4): the first has the mouse, the keyboard and what they type, the others only their ui.* actions.
    // A screen given to nobody listens to all of them; Action::player says who pressed
    void update(const FrameInput* players, u32 count, const render::Viewport& viewport, f64 dt);
    // This screen is one player's (local index, -1: everyone's) and is laid out in a part of the window (nullptr: all of it): a HUD per view
    void setPlayer(ScreenId screen, i32 localPlayer, const render::Viewport* part = nullptr);
    // Actions fired this frame (until the next update)
    const std::vector<Action>& actions() const;
    // Sound events of this frame, from "sound press|focus|change|open|close|refuse <event>" lines in the .ui and the theme. The frontend plays them
    const std::vector<SoundCue>& sounds() const;
    // The mouse is over the UI / a widget has focus (the game doesn't receive that input)
    bool wantsMouse() const;
    bool wantsFinger(u32 id) const; // one of Input::fingers is on a widget
    bool wantsKeyboard() const;
    bool wantsKeyboard(u32 localPlayer) const; // a screen has this player's keys or gamepad; the others play on
    // A screen would use this player's confirm, even before it shows a focus (a dialogue line): the frontend keeps the keys of
    // ui.confirm from the game's other actions
    bool takesConfirm(u32 localPlayer = 0) const;
    // The text input being typed in: its text and character limit (false when none). The frontend hands it to the window,
    // which on a device with no keyboard (Android) asks for the text in a dialog
    bool editingText(std::string& value, u32& maxLength) const;

    // World-space UI (name tags, damage numbers): draws one template screen at a 3D position this frame (the game, in buildFrame).
    // The engine passes that frame's camera via setCamera after buildFrame, and render moves it to the screen position
    void setCamera(const Mat4& viewProj);
    // Split screen: every view's camera and part of the window. The engine says whose tags follow (setTagView) before it asks the game for that view
    void setCamera(u32 view, const Mat4& viewProj, const render::Viewport& part);
    void setTagView(u32 view);
    void drawAt(ScreenId templateScreen, Vec3 worldPosition, reflect::View viewModel, bool clampToEdges = false);
    template <class Vm>
    void drawAt(ScreenId templateScreen, Vec3 worldPosition, const Vm& viewModel, bool clampToEdges = false) {
        drawAt(templateScreen, worldPosition, reflect::View{&reflect::typeOf<Vm>(), &viewModel}, clampToEdges);
    }
    void drawAt(ScreenId templateScreen, Vec3 worldPosition, reflect::View viewModel, const TagOptions& options);
    template <class Vm>
    void drawAt(ScreenId templateScreen, Vec3 worldPosition, const Vm& viewModel, const TagOptions& options) {
        drawAt(templateScreen, worldPosition, reflect::View{&reflect::typeOf<Vm>(), &viewModel}, options);
    }

    // Shows a screen for some seconds, one after the other when several are asked for ("Saved", "Achievement"). The view model has to live as long
    void toast(const std::string& uiPath, f64 seconds, reflect::View viewModel = {}, i32 layer = 1000);
    template <class Vm>
    void toast(const std::string& uiPath, f64 seconds, Vm& viewModel, i32 layer = 1000) {
        toast(uiPath, seconds, reflect::View{&reflect::typeOf<Vm>(), &viewModel}, layer);
    }

    // Scrolls the areas around a node until it is in view ("name#k": the k-th of a list). false when the screen has no such node
    bool scrollTo(ScreenId screen, const std::string& nodeName, bool smooth = true);

    // The mkui runtime itself, for what has no name here: popups, state machines, "local" values, players sharing a
    // display, the access tree, frame statistics (mkui/Ui.h). update() and render() stay this class's.
    // Not for code that also has to run in the editor on Windows: mealkit.dll exports only this class, not mkui's functions (LNK2019)
    // The renderer draws no world panels (mkui drawPanel) yet
    mkui::System& runtime();

    // Lays out and draws (after 3D, before debug UI). Inside a renderer frame
    void render(render::Renderer& renderer);

    // Lays out only without drawing (tests, layout comparison checks). render uses the same layout
    void layout(const render::Viewport& viewport);

    // Diagnostics (editor [UI] panel, layout comparison checks)
    ScreenInfo info(ScreenId screen) const;
    // A window pixel (input().mouseX/Y) as a point of the screen's board (reference units, top left of the board = 0), as laid out
    // last frame: a free OS pointer for a screen that draws its own cursor (minigames). Unknown or closed screen: the pixel as is
    Vec2 screenToBoard(ScreenId screen, f32 pixelX, f32 pixelY) const;
    std::vector<NodeBox> boxes(ScreenId screen) const;
    void setDraft(ScreenId screen, const std::string* text); // editor: unsaved .ui text instead of the file (nullptr = the file)
    // A tool's unsaved text of a file under assets/ui (a screen, a component, the theme), read instead of the file until it is null.
    // false: it has more mistakes than the file, and what was shown stays
    bool previewFile(const std::string& assetPath, const std::string* text, std::string& error);
    void setPreviewState(ScreenId screen, i32 node, mkui::State state); // editor: a Document node shows this state (node < 0: none)
    void moveFocus(ScreenId screen, int direction); // editor: one ui.* move (0 up, 1 down, 2 left, 3 right)
    void setFocusVisible(bool always); // preview: always show the focus indicator
    void hideFor(u32 frames);          // the next render() calls draw nothing: a picture of the game without its UI (live ui/hide)
    void setSolo(ScreenId screen);     // draws this screen alone (photo mode's panel); kNoScreen = all again
    u32 quadCount() const;             // rectangle count of the last render
    // Editor preview: string table text lengthened by about 40%, accented and bracketed ("[Sett~ ~~]" style) to find text that won't fit
    // translations (pseudo-localization). Rereads the open screens
    void setPseudoText(bool on);
    bool pseudoText() const;
    std::vector<ScreenId> screens() const;          // open screens (editor: the game's screens while playing)
    reflect::View viewModel(ScreenId screen) const; // the view model bound to a screen (empty if none)
    // For widget interaction tests: as if pressed, by node name (automated tests/preview)
    bool press(ScreenId screen, const std::string& nodeName);
    // Finds and presses a widget with this name from the top of the open screens (automated tests --ui-press)
    bool pressAny(const std::string& nodeName);
    // Starts typing in a text input field (chat key etc.). false if that node isn't a text input
    bool focusText(ScreenId screen, const std::string& nodeName);
    // Typing in some screen (the game doesn't receive the keyboard)
    bool editingText() const;

private:
    struct Impl;
    Impl* m;
};

// Live connection ui/ (MkUI Designer takes a running game's real view-model values): GET ui/screens lists open screens with the
// bound view model type, GET ui/values?screen=ui/menu.ui gives that screen's view model as "path value" pairs (reflect::toText).
// POST ui/hide (frames=60) keeps the UI off the screen that long. Unsaved .ui texts come through
// assets/preview (live/Server.h addPreview). system() may return nullptr (editor not playing: 503)
void addLiveService(live::Server& server, std::function<System*()> system);

} // namespace mealkit::ui
