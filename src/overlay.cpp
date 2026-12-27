#include "overlay.hpp"
#include "qrcodegen.hpp"
#include <algorithm>
#include <sstream>
#ifndef __APPLE__
#ifdef _WIN32
#include "net.hpp"
#include <windows.h>
#else
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xrandr.h>
#endif
#endif
namespace lbx {
QrImage qrImage(const std::string &value) {
    auto qr = qrcodegen::QrCode::encodeText(value.c_str(), qrcodegen::QrCode::Ecc::MEDIUM);
    QrImage image;
    image.size = qr.getSize();
    image.cells.resize(size_t(image.size * image.size));
    for (int y = 0; y < image.size; y++)
        for (int x = 0; x < image.size; x++)
            image.cells[size_t(y * image.size + x)] = qr.getModule(x, y);
    return image;
}
std::string qrSvg(const std::string &value) {
    auto image = qrImage(value);
    int side = image.size + 8;
    std::ostringstream out;
    out << "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 " << side << ' ' << side
        << "\"><rect width=\"100%\" height=\"100%\" fill=\"white\"/><path fill=\"black\" d=\"";
    for (int y = 0; y < image.size; y++)
        for (int x = 0; x < image.size; x++)
            if (image.cells[size_t(y * image.size + x)])
                out << 'M' << x + 4 << ',' << y + 4 << "h1v1h-1z";
    return out.str() + "\"/></svg>";
}
#ifndef __APPLE__
struct QrOverlay::Impl {
    std::string id, dismissed, code, url, corner;
    QrImage image;
    bool shown = false;
    int width = 248, height = 300;
#ifdef _WIN32
    HWND window = nullptr;
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM first, LPARAM second) {
        auto self = reinterpret_cast<Impl *>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            self = static_cast<Impl *>(reinterpret_cast<CREATESTRUCTW *>(second)->lpCreateParams);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (self && message == WM_PAINT) {
            PAINTSTRUCT paint{};
            HDC dc = BeginPaint(window, &paint);
            self->draw(dc);
            EndPaint(window, &paint);
            return 0;
        }
        if (self && ((message == WM_LBUTTONUP && LOWORD(second) > self->width - 42 && HIWORD(second) < 40) ||
                     message == WM_CLOSE)) {
            self->dismissed = self->id;
            ShowWindow(window, SW_HIDE);
            self->shown = false;
            return 0;
        }
        return DefWindowProcW(window, message, first, second);
    }
    Impl() {
        WNDCLASSW type{};
        type.lpfnWndProc = procedure;
        type.hInstance = GetModuleHandleW(nullptr);
        type.lpszClassName = L"LocalBoxPortableQR";
        type.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        RegisterClassW(&type);
        window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, type.lpszClassName,
                                 L"LocalBox", WS_POPUP, 0, 0, width, height, nullptr, nullptr, type.hInstance,
                                 this);
    }
    ~Impl() {
        if (window)
            DestroyWindow(window);
    }
    void draw(HDC dc) {
        RECT area{0, 0, width, height};
        auto background = CreateSolidBrush(RGB(16, 20, 27));
        FillRect(dc, &area, background);
        DeleteObject(background);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(240, 242, 246));
        auto font =
            CreateFontW(22, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                        CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        auto old = SelectObject(dc, font);
        TextOutA(dc, 14, 9, code.c_str(), static_cast<int>(code.size()));
        TextOutW(dc, width - 28, 8, L"×", 1);
        SelectObject(dc, old);
        DeleteObject(font);
        RECT paper{14, 44, width - 14, height - 30};
        FillRect(dc, &paper, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
        int scale = std::min((paper.right - paper.left) / (image.size + 8),
                             (paper.bottom - paper.top) / (image.size + 8));
        int left = (width - (image.size + 8) * scale) / 2,
            top = 44 + (paper.bottom - paper.top - (image.size + 8) * scale) / 2;
        for (int y = 0; y < image.size; y++)
            for (int x = 0; x < image.size; x++)
                if (image.cells[size_t(y * image.size + x)]) {
                    RECT pixel{left + (x + 4) * scale, top + (y + 4) * scale, left + (x + 5) * scale,
                               top + (y + 5) * scale};
                    FillRect(dc, &pixel, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
                }
        SetTextColor(dc, RGB(180, 190, 205));
        TextOutA(dc, 14, height - 23, "LocalBox", 8);
    }
    bool available() const {
        return window != nullptr;
    }
    void position() {
        RECT area{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
        int x = corner.find("right") != std::string::npos ? area.right - width - 18 : area.left + 18;
        int y = corner.find("bottom") != std::string::npos ? area.bottom - height - 18 : area.top + 18;
        SetWindowPos(window, HWND_TOPMOST, x, y, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    void hide() {
        ShowWindow(window, SW_HIDE);
    }
    void redraw() {
        InvalidateRect(window, nullptr, TRUE);
    }
    void pump() {
        MSG message{};
        while (PeekMessageW(&message, window, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
#else
    Display *display = nullptr;
    Window window = 0;
    GC gc{};
    bool hasMonitorInfo = false;
    Impl() {
        display = XOpenDisplay(nullptr);
        if (!display)
            return;
        int major = 0, minor = 0;
        hasMonitorInfo = XRRQueryVersion(display, &major, &minor) && (major > 1 || (major == 1 && minor >= 5));
        auto screen = DefaultScreen(display);
        XSetWindowAttributes attributes{};
        attributes.override_redirect = True;
        attributes.background_pixel = 0x10141b;
        window = XCreateWindow(display, RootWindow(display, screen), 0, 0, width, height, 0, CopyFromParent,
                               InputOutput, CopyFromParent, CWOverrideRedirect | CWBackPixel, &attributes);
        XSelectInput(display, window, ExposureMask | ButtonPressMask | StructureNotifyMask);
        XStoreName(display, window, "LocalBox QR");
        auto atom = XInternAtom(display, "_NET_WM_STATE", False);
        Atom above = XInternAtom(display, "_NET_WM_STATE_ABOVE", False);
        XChangeProperty(display, window, atom, XA_ATOM, 32, PropModeReplace,
                        reinterpret_cast<unsigned char *>(&above), 1);
        gc = XCreateGC(display, window, 0, nullptr);
    }
    ~Impl() {
        if (display) {
            XFreeGC(display, gc);
            XDestroyWindow(display, window);
            XCloseDisplay(display);
        }
    }
    bool available() const {
        return display != nullptr;
    }
    void position() {
        auto screen = DefaultScreen(display);
        int left = 0, top = 0;
        int screenWidth = DisplayWidth(display, screen), screenHeight = DisplayHeight(display, screen);
        if (hasMonitorInfo) {
            int count = 0;
            auto monitors = XRRGetMonitors(display, RootWindow(display, screen), True, &count);
            const XRRMonitorInfo *selected = nullptr;
            for (int i = 0; i < count; ++i) {
                const auto &monitor = monitors[i];
                if (monitor.width > 0 && monitor.height > 0 && (!selected || monitor.primary))
                    selected = &monitor;
            }
            if (selected) {
                left = selected->x;
                top = selected->y;
                screenWidth = selected->width;
                screenHeight = selected->height;
            }
            if (monitors)
                XRRFreeMonitors(monitors);
        }
        const int smallestPanel = image.size + 8 + 28;
        width = std::min(screenWidth, std::max(smallestPanel, std::min(248, screenHeight / 2 - 52)));
        height = std::min(screenHeight, width + 52);
        const int x = corner.find("right") != std::string::npos ? screenWidth - width - 18 : 18;
        const int y = corner.find("bottom") != std::string::npos ? screenHeight - height - 48 : 36;
        XMoveResizeWindow(display, window, left + std::clamp(x, 0, screenWidth - width),
                          top + std::clamp(y, 0, screenHeight - height), width, height);
        XMapRaised(display, window);
        XFlush(display);
    }
    void hide() {
        XUnmapWindow(display, window);
        XFlush(display);
    }
    void redraw() {
        XSetForeground(display, gc, 0x10141b);
        XFillRectangle(display, window, gc, 0, 0, width, height);
        XSetForeground(display, gc, 0xf0f2f6);
        XDrawString(display, window, gc, 14, 26, code.c_str(), static_cast<int>(code.size()));
        XDrawString(display, window, gc, width - 25, 26, "x", 1);
        int scale = std::min((width - 28) / (image.size + 8), (height - 74) / (image.size + 8));
        if (scale > 0) {
            XSetForeground(display, gc, 0xffffff);
            XFillRectangle(display, window, gc, 14, 44, width - 28, height - 74);
            int left = (width - (image.size + 8) * scale) / 2,
                top = 44 + ((height - 74) - (image.size + 8) * scale) / 2;
            XSetForeground(display, gc, 0x000000);
            for (int y = 0; y < image.size; y++)
                for (int x = 0; x < image.size; x++)
                    if (image.cells[size_t(y * image.size + x)])
                        XFillRectangle(display, window, gc, left + (x + 4) * scale, top + (y + 4) * scale,
                                       scale, scale);
        }
        XSetForeground(display, gc, 0xb4becd);
        XDrawString(display, window, gc, 14, height - 12, "LocalBox", 8);
        XFlush(display);
    }
    void pump() {
        while (XPending(display)) {
            XEvent event{};
            XNextEvent(display, &event);
            if (event.type == Expose && shown)
                redraw();
            if (event.type == ButtonPress && event.xbutton.x > width - 42 && event.xbutton.y < 40) {
                dismissed = id;
                hide();
                shown = false;
            }
        }
    }
#endif
};
QrOverlay::QrOverlay() : impl_(std::make_unique<Impl>()) {}
QrOverlay::~QrOverlay() = default;
bool QrOverlay::available() const {
    return impl_->available();
}
void QrOverlay::update(const std::string &id, const std::string &code, const std::string &url,
                       const std::string &corner, bool visible) {
    if (!available())
        return;
    if (!visible || id.empty() || id == impl_->dismissed) {
        if (impl_->shown)
            impl_->hide();
        impl_->shown = false;
        return;
    }
    if (impl_->id != id || impl_->url != url) {
        impl_->id = id;
        impl_->code = code;
        impl_->url = url;
        impl_->image = qrImage(url);
    }
    impl_->corner = corner;
    impl_->shown = true;
    impl_->position();
    impl_->redraw();
}
void QrOverlay::pump() {
    if (available())
        impl_->pump();
}
#endif
} // namespace lbx
