/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "editor_view.h"

#include "imgui.h"
#include "imgui_impl_opengl3.h"

#include "pluginterfaces/gui/iplugview.h"

#include <GL/gl.h>
#include <GL/glx.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

#include <algorithm>
#include <chrono>
#include <cstring>

namespace slate_editor {
namespace {

constexpr Steinberg::Linux::TimerInterval kRedrawIntervalMs = 16;
constexpr float kClearColor[4] = {
    static_cast<float>((kEditorBackgroundRgb >> 16) & 0xFFu) / 255.0f,
    static_cast<float>((kEditorBackgroundRgb >> 8) & 0xFFu) / 255.0f,
    static_cast<float>(kEditorBackgroundRgb & 0xFFu) / 255.0f,
    1.0f};

ImGuiKey translate_keysym(KeySym sym) {
    switch (sym) {
    case XK_Tab: return ImGuiKey_Tab;
    case XK_Left: return ImGuiKey_LeftArrow;
    case XK_Right: return ImGuiKey_RightArrow;
    case XK_Up: return ImGuiKey_UpArrow;
    case XK_Down: return ImGuiKey_DownArrow;
    case XK_Page_Up: return ImGuiKey_PageUp;
    case XK_Page_Down: return ImGuiKey_PageDown;
    case XK_Home: return ImGuiKey_Home;
    case XK_End: return ImGuiKey_End;
    case XK_Insert: return ImGuiKey_Insert;
    case XK_Delete: return ImGuiKey_Delete;
    case XK_BackSpace: return ImGuiKey_Backspace;
    case XK_space: return ImGuiKey_Space;
    case XK_Return: return ImGuiKey_Enter;
    case XK_Escape: return ImGuiKey_Escape;
    default: return ImGuiKey_None;
    }
}

} // namespace

struct EditorView::Impl {
    class RunLoopHandler final : public Steinberg::Linux::ITimerHandler, public Steinberg::Linux::IEventHandler {
    public:
        explicit RunLoopHandler(Impl& owner) : owner_(owner) {}

        Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID iid, void** obj) override {
            if (Steinberg::FUnknownPrivate::iidEqual(iid, Steinberg::Linux::ITimerHandler::iid) ||
                Steinberg::FUnknownPrivate::iidEqual(iid, Steinberg::FUnknown::iid)) {
                *obj = static_cast<Steinberg::Linux::ITimerHandler*>(this);
                return Steinberg::kResultOk;
            }
            if (Steinberg::FUnknownPrivate::iidEqual(iid, Steinberg::Linux::IEventHandler::iid)) {
                *obj = static_cast<Steinberg::Linux::IEventHandler*>(this);
                return Steinberg::kResultOk;
            }
            *obj = nullptr;
            return Steinberg::kNoInterface;
        }
        Steinberg::uint32 PLUGIN_API addRef() override { return 1; }
        Steinberg::uint32 PLUGIN_API release() override { return 1; }

        void PLUGIN_API onTimer() override { owner_.tick(); }
        void PLUGIN_API onFDIsSet(Steinberg::Linux::FileDescriptor) override { owner_.pump_events(); }

    private:
        Impl& owner_;
    };

    ConnectionOwner& owner;
    const std::function<void()> on_snapshot;
    EditorUi ui;
    RunLoopHandler handler;

    Display* display{nullptr};
    Window window{0};
    Colormap colormap{0};
    GLXContext gl_context{nullptr};
    ImGuiContext* imgui{nullptr};
    Steinberg::Linux::IRunLoop* run_loop{nullptr};

    int width{kEditorDefaultWidth};
    int height{kEditorDefaultHeight};
    std::chrono::steady_clock::time_point last_frame{};
    DeviceSnapshot snapshot{};
    uint64_t seen_version{0};
    bool rendering{false};
    std::shared_ptr<void> viewer;

    Impl(ConnectionOwner& connection, const CatalogModel& catalog, DawRestoreSource daw)
        : owner(connection), on_snapshot(daw.on_sync_vst_params),
          ui(catalog, [&connection](UiCommand command) { connection.enqueue_ui(std::move(command)); }, std::move(daw)),
          handler(*this) {}

    ~Impl() { close(); }

    bool open(Window parent, const Steinberg::ViewRect& rect, Steinberg::IPlugFrame* frame) {
        display = XOpenDisplay(nullptr);
        if (!display) return false;

        int attribs[] = {GLX_RGBA, GLX_DOUBLEBUFFER, GLX_DEPTH_SIZE, 16, None};
        XVisualInfo* vi = glXChooseVisual(display, DefaultScreen(display), attribs);
        if (!vi) {
            close();
            return false;
        }

        width = std::max<int>(rect.getWidth(), kEditorMinWidth);
        height = std::max<int>(rect.getHeight(), kEditorMinHeight);

        colormap = XCreateColormap(display, parent, vi->visual, AllocNone);
        XSetWindowAttributes swa{};
        swa.colormap = colormap;
        swa.event_mask = ExposureMask | StructureNotifyMask | PointerMotionMask |
                         ButtonPressMask | ButtonReleaseMask | KeyPressMask | KeyReleaseMask;
        window = XCreateWindow(display, parent, 0, 0, static_cast<unsigned>(width), static_cast<unsigned>(height),
                               0, vi->depth, InputOutput, vi->visual, CWColormap | CWEventMask, &swa);
        gl_context = glXCreateContext(display, vi, nullptr, GL_TRUE);
        XFree(vi);
        if (!window || !gl_context) {
            close();
            return false;
        }

        XMapWindow(display, window);
        XFlush(display);

        if (!glXMakeCurrent(display, window, gl_context)) {
            close();
            return false;
        }

        imgui = ImGui::CreateContext();
        ImGui::SetCurrentContext(imgui);
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
        apply_editor_theme(ImGui::GetStyle());

        if (!ImGui_ImplOpenGL3_Init("#version 130")) {
            close();
            return false;
        }
        glXMakeCurrent(display, None, nullptr);

        last_frame = std::chrono::steady_clock::now();

        if (frame) {
            void* iface = nullptr;
            if (frame->queryInterface(Steinberg::Linux::IRunLoop::iid, &iface) == Steinberg::kResultOk && iface) {
                run_loop = static_cast<Steinberg::Linux::IRunLoop*>(iface);
                run_loop->registerTimer(&handler, kRedrawIntervalMs);
                run_loop->registerEventHandler(&handler, ConnectionNumber(display));
            }
        }
        render();
        viewer = owner.watch();
        return true;
    }

    void close() {
        viewer.reset();
        if (run_loop) {
            run_loop->unregisterTimer(&handler);
            run_loop->unregisterEventHandler(&handler);
            run_loop->release();
            run_loop = nullptr;
        }
        if (imgui) {
            if (display && window && gl_context && glXMakeCurrent(display, window, gl_context)) {
                ImGui::SetCurrentContext(imgui);
                ImGui_ImplOpenGL3_Shutdown();
                glXMakeCurrent(display, None, nullptr);
            }
            ImGui::DestroyContext(imgui);
            imgui = nullptr;
        }
        if (display) {
            if (gl_context) {
                glXDestroyContext(display, gl_context);
                gl_context = nullptr;
            }
            if (window) {
                XDestroyWindow(display, window);
                window = 0;
            }
            if (colormap) {
                XFreeColormap(display, colormap);
                colormap = 0;
            }
            XCloseDisplay(display);
            display = nullptr;
        }
    }

    void resize(int new_w, int new_h) {
        width = std::max(new_w, 1);
        height = std::max(new_h, 1);
        if (display && window) {
            XResizeWindow(display, window, static_cast<unsigned>(width), static_cast<unsigned>(height));
            XFlush(display);
        }
    }

    void pump_events() {
        if (!display || !imgui) return;
        ImGui::SetCurrentContext(imgui);
        ImGuiIO& io = ImGui::GetIO();
        while (XPending(display) > 0) {
            XEvent ev{};
            XNextEvent(display, &ev);
            switch (ev.type) {
            case MotionNotify:
                io.AddMousePosEvent(static_cast<float>(ev.xmotion.x), static_cast<float>(ev.xmotion.y));
                break;
            case ButtonPress:
            case ButtonRelease: {
                const bool down = ev.type == ButtonPress;
                if (ev.xbutton.button == Button1) io.AddMouseButtonEvent(0, down);
                else if (ev.xbutton.button == Button3) io.AddMouseButtonEvent(1, down);
                else if (ev.xbutton.button == Button2) io.AddMouseButtonEvent(2, down);
                else if (down && ev.xbutton.button == Button4) io.AddMouseWheelEvent(0.0f, 1.0f);
                else if (down && ev.xbutton.button == Button5) io.AddMouseWheelEvent(0.0f, -1.0f);
                break;
            }
            case KeyPress:
            case KeyRelease: {
                const bool down = ev.type == KeyPress;
                char text[16]{};
                KeySym sym = NoSymbol;
                const int len = XLookupString(&ev.xkey, text, static_cast<int>(sizeof(text) - 1), &sym, nullptr);
                const ImGuiKey key = translate_keysym(sym);
                if (key != ImGuiKey_None) io.AddKeyEvent(key, down);
                if (down && len > 0) io.AddInputCharactersUTF8(text);
                break;
            }
            case ConfigureNotify:
                width = std::max(ev.xconfigure.width, 1);
                height = std::max(ev.xconfigure.height, 1);
                break;
            default:
                break;
            }
        }
    }

    void tick() {
        pump_events();
        render();
    }

    void render() {
        if (!display || !window || !gl_context || !imgui || rendering) return;
        rendering = true;
        if (const uint64_t version = owner.snapshot_version(); version != seen_version) {
            snapshot = owner.snapshot();
            seen_version = version;
            if (on_snapshot) on_snapshot();
        }
        if (glXMakeCurrent(display, window, gl_context)) {
            ImGui::SetCurrentContext(imgui);
            ImGuiIO& io = ImGui::GetIO();
            const auto now = std::chrono::steady_clock::now();
            const float dt = std::chrono::duration<float>(now - last_frame).count();
            last_frame = now;
            io.DeltaTime = dt > 0.0f ? std::min(dt, 0.1f) : (1.0f / 60.0f);
            io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));

            ImGui_ImplOpenGL3_NewFrame();
            ImGui::NewFrame();
            ui.draw(snapshot);
            ImGui::Render();

            glViewport(0, 0, width, height);
            glClearColor(kClearColor[0], kClearColor[1], kClearColor[2], kClearColor[3]);
            glClear(GL_COLOR_BUFFER_BIT);
            ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
            glXSwapBuffers(display, window);
            glXMakeCurrent(display, None, nullptr);
        }
        rendering = false;
    }
};

EditorView::EditorView(ConnectionOwner& owner, const CatalogModel& catalog, DawRestoreSource daw_source)
    : CPluginView(nullptr), impl_(std::make_unique<Impl>(owner, catalog, std::move(daw_source))) {
    setRect(Steinberg::ViewRect(0, 0, kEditorDefaultWidth, kEditorDefaultHeight));
}

EditorView::~EditorView() = default;

Steinberg::tresult PLUGIN_API EditorView::isPlatformTypeSupported(Steinberg::FIDString type) {
    return (type && std::strcmp(type, Steinberg::kPlatformTypeX11EmbedWindowID) == 0)
        ? Steinberg::kResultTrue : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API EditorView::attached(void* parent, Steinberg::FIDString type) {
    if (isPlatformTypeSupported(type) != Steinberg::kResultTrue || !parent)
        return Steinberg::kResultFalse;
    const Window parent_window = static_cast<Window>(reinterpret_cast<uintptr_t>(parent));
    if (!impl_->open(parent_window, getRect(), plugFrame))
        return Steinberg::kResultFalse;
    return CPluginView::attached(parent, type);
}

Steinberg::tresult PLUGIN_API EditorView::removed() {
    impl_->close();
    return CPluginView::removed();
}

Steinberg::tresult PLUGIN_API EditorView::onSize(Steinberg::ViewRect* new_size) {
    if (!new_size) return Steinberg::kInvalidArgument;
    const auto result = CPluginView::onSize(new_size);
    impl_->resize(new_size->getWidth(), new_size->getHeight());
    return result;
}

Steinberg::tresult PLUGIN_API EditorView::checkSizeConstraint(Steinberg::ViewRect* proposed) {
    if (!proposed) return Steinberg::kInvalidArgument;
    proposed->right = std::max<Steinberg::int32>(proposed->right, proposed->left + kEditorMinWidth);
    proposed->bottom = std::max<Steinberg::int32>(proposed->bottom, proposed->top + kEditorMinHeight);
    return Steinberg::kResultTrue;
}

} // namespace slate_editor
