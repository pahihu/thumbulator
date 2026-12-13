/* Fenster by Serge Zaitsev (https://github.com/zserge/fenster).
 * Based on the supplied header, adapted for Thumbulator input and display.
 *
 * MIT License
 *
 * Copyright (c) 2022 Serge Zaitsev
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */
#ifndef FENSTER_H
#define FENSTER_H

#if defined(__APPLE__)
#include <CoreGraphics/CoreGraphics.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <stdbool.h>
typedef unsigned long NSUInteger;
typedef long NSInteger;
#elif defined(_WIN32)
#include <windows.h>
#else
#include <X11/XKBlib.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <time.h>
#endif

#include <stdint.h>
#include <stdlib.h>

struct fenster {
  const char *title;
  int width;
  int height;
  uint32_t *buf;
  int keys[256]; /* keys are mostly ASCII, but arrows are 17..20 */
  int mod;       /* mod is 4 bits mask, ctrl=1, shift=2, alt=4, meta=8 */
  int x;
  int y;
  int mouse;
  unsigned int buttons; /* bits 0–2 are left, middle and right */
  unsigned int physical_buttons;
  int ctrl_left_is_middle; /* enable Ctrl+left to middle translation */
  int emulated_middle;    /* latched until the physical left button is up */
  /* Optional press callbacks for text bytes and numbered mouse buttons. */
  void (*on_key)(int key, int x, int y);
  void (*on_button)(int button, int x, int y);
#if defined(__APPLE__)
  id wnd;
  int closed;
#elif defined(_WIN32)
  HWND hwnd;
#else
  Display *dpy;
  Window w;
  GC gc;
  XImage *img;
#endif
};

#ifndef FENSTER_API
#define FENSTER_API extern
#endif
FENSTER_API int fenster_open(struct fenster *f);
FENSTER_API int fenster_loop(struct fenster *f);
FENSTER_API void fenster_close(struct fenster *f);
FENSTER_API void fenster_sleep(int64_t ms);
FENSTER_API int64_t fenster_time(void);
#define fenster_pixel(f, x, y) ((f)->buf[((y) * (f)->width) + (x)])

#ifndef FENSTER_HEADER
static void fenster_update_buttons(struct fenster *f) {
  f->buttons = f->physical_buttons;
  if (f->emulated_middle) f->buttons = (f->buttons & ~1u) | 2u;
  f->mouse = (f->buttons & 1) != 0;
}

static void fenster_button(struct fenster *f, int button, int down, int ctrl) {
  int logical = button;
  if (button >= 1 && button <= 3) {
    unsigned int mask = 1u << (button - 1);
    if (button == 1) {
      if (down && !(f->physical_buttons & 1))
        f->emulated_middle = f->ctrl_left_is_middle && ctrl;
      else if (!down)
        f->emulated_middle = 0;
      if (f->emulated_middle) logical = 2;
    }
    if (down) f->physical_buttons |= mask;
    else f->physical_buttons &= ~mask;
    fenster_update_buttons(f);
  }
  if (down && f->on_button) f->on_button(logical, f->x, f->y);
}

#if defined(__APPLE__)
#define msg(r, o, s) ((r(*)(id, SEL))objc_msgSend)(o, sel_getUid(s))
#define msg1(r, o, s, A, a)                                                    \
  ((r(*)(id, SEL, A))objc_msgSend)(o, sel_getUid(s), a)
#define msg2(r, o, s, A, a, B, b)                                              \
  ((r(*)(id, SEL, A, B))objc_msgSend)(o, sel_getUid(s), a, b)
#define msg3(r, o, s, A, a, B, b, C, c)                                        \
  ((r(*)(id, SEL, A, B, C))objc_msgSend)(o, sel_getUid(s), a, b, c)
#define msg4(r, o, s, A, a, B, b, C, c, D, d)                                  \
  ((r(*)(id, SEL, A, B, C, D))objc_msgSend)(o, sel_getUid(s), a, b, c, d)

#define cls(x) ((id)objc_getClass(x))

extern id const NSDefaultRunLoopMode;
extern id NSApp;

static void fenster_draw_rect(id v, SEL s, CGRect r) {
  (void)r, (void)s;
  struct fenster *f = (struct fenster *)objc_getAssociatedObject(v, "fenster");
  CGContextRef context =
      msg(CGContextRef, msg(id, cls("NSGraphicsContext"), "currentContext"),
          "CGContext");
  CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
  CGDataProviderRef provider = CGDataProviderCreateWithData(
      NULL, f->buf, f->width * f->height * 4, NULL);
  CGImageRef img =
      CGImageCreate(f->width, f->height, 8, 32, f->width * 4, space,
                    kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little,
                    provider, NULL, false, kCGRenderingIntentDefault);
  CGColorSpaceRelease(space);
  CGDataProviderRelease(provider);
  CGContextDrawImage(context, CGRectMake(0, 0, f->width, f->height), img);
  CGImageRelease(img);
}

static BOOL fenster_should_close(id v, SEL s, id w) {
  (void)v, (void)s;
  struct fenster *f = (struct fenster *)objc_getAssociatedObject(w, "fenster");
  f->closed = 1;
  return NO;
}

FENSTER_API int fenster_open(struct fenster *f) {
  id pool = msg(id, cls("NSAutoreleasePool"), "new");
  msg(id, cls("NSApplication"), "sharedApplication");
  msg1(void, NSApp, "setActivationPolicy:", NSInteger, 0);
  f->wnd = msg4(id, msg(id, cls("NSWindow"), "alloc"),
                "initWithContentRect:styleMask:backing:defer:", CGRect,
                CGRectMake(0, 0, f->width, f->height), NSUInteger, 3,
                NSUInteger, 2, BOOL, NO);
  if (!f->wnd) {
    msg(void, pool, "drain");
    return -1;
  }
  msg1(void, f->wnd, "setReleasedWhenClosed:", BOOL, NO);
  msg1(void, f->wnd, "setAcceptsMouseMovedEvents:", BOOL, YES);
  objc_setAssociatedObject(f->wnd, "fenster", (id)f, OBJC_ASSOCIATION_ASSIGN);
  Class windelegate =
      objc_allocateClassPair((Class)cls("NSObject"), "FensterDelegate", 0);
  class_addMethod(windelegate, sel_getUid("windowShouldClose:"),
                  (IMP)fenster_should_close, "c@:@");
  objc_registerClassPair(windelegate);
  msg1(void, f->wnd, "setDelegate:", id,
       msg(id, msg(id, (id)windelegate, "alloc"), "init"));
  Class c = objc_allocateClassPair((Class)cls("NSView"), "FensterView", 0);
  class_addMethod(c, sel_getUid("drawRect:"), (IMP)fenster_draw_rect, "i@:@@");
  objc_registerClassPair(c);

  id v = msg(id, msg(id, (id)c, "alloc"), "init");
  msg1(void, f->wnd, "setContentView:", id, v);
  objc_setAssociatedObject(v, "fenster", (id)f, OBJC_ASSOCIATION_ASSIGN);
  msg(void, v, "release");

  id title = msg1(id, cls("NSString"), "stringWithUTF8String:", const char *,
                  f->title);
  msg1(void, f->wnd, "setTitle:", id, title);
  msg1(void, f->wnd, "makeKeyAndOrderFront:", id, nil);
  msg(void, f->wnd, "center");
  msg1(void, NSApp, "activateIgnoringOtherApps:", BOOL, YES);
  msg(void, pool, "drain");
  return 0;
}

FENSTER_API void fenster_close(struct fenster *f) {
  id delegate = msg(id, f->wnd, "delegate");
  msg1(void, f->wnd, "setDelegate:", id, nil);
  msg(void, f->wnd, "close");
  msg(void, delegate, "release");
  msg(void, f->wnd, "release");
}

// clang-format off
static const uint8_t FENSTER_KEYCODES[128] = {65,83,68,70,72,71,90,88,67,86,0,66,81,87,69,82,89,84,49,50,51,52,54,53,61,57,55,45,56,48,93,79,85,91,73,80,10,76,74,39,75,59,92,44,47,78,77,46,9,32,96,8,0,27,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,26,2,3,127,0,5,0,4,0,20,19,18,17,0};
// clang-format on
FENSTER_API int fenster_loop(struct fenster *f) {
  id pool = msg(id, cls("NSAutoreleasePool"), "new");
  id view = msg(id, f->wnd, "contentView");
  msg1(void, view, "setNeedsDisplay:", BOOL, YES);
  msg(void, view, "displayIfNeeded");
  id until = msg(id, cls("NSDate"), "distantPast");
  id ev;
  while (!f->closed && (ev = msg4(id, NSApp,
          "nextEventMatchingMask:untilDate:inMode:dequeue:", NSUInteger,
          (NSUInteger)-1, id, until, id, NSDefaultRunLoopMode, BOOL, YES))) {
    NSUInteger type = msg(NSUInteger, ev, "type");
    switch (type) {
    case 1: case 2:   /* Left mouse down/up. */
    case 3: case 4:   /* Right mouse down/up. */
    case 25: case 26: /* Other mouse down/up. */
    case 5: case 6: case 7: case 27: { /* Move or drag. */
      CGPoint xy = msg(CGPoint, ev, "locationInWindow");
      f->x = (int)xy.x;
      f->y = f->height - 1 - (int)xy.y;
      if (type == 1 || type == 2 || type == 3 || type == 4 ||
          type == 25 || type == 26) {
        NSUInteger native_button = msg(NSUInteger, ev, "buttonNumber");
        int button = native_button == 0 ? 1 : native_button == 1 ? 3 :
                     native_button == 2 ? 2 : (int)native_button + 1;
        int down = type == 1 || type == 3 || type == 25;
        NSUInteger modifiers = msg(NSUInteger, ev, "modifierFlags");
        fenster_button(f, button, down, (modifiers & (1u << 18)) != 0);
      }
      break;
    }
    case 10: case 11: { /* Key down/up. */
      NSUInteger k = msg(NSUInteger, ev, "keyCode");
      f->keys[k < 127 ? FENSTER_KEYCODES[k] : 0] = type == 10;
      NSUInteger mod = msg(NSUInteger, ev, "modifierFlags") >> 17;
      f->mod = (mod & 0xc) | ((mod & 1) << 1) | ((mod >> 1) & 1);
      if (type == 10 && f->on_key && !(mod & 8)) {
        id chars = msg(id, ev, "characters");
        NSUInteger length = msg(NSUInteger, chars, "length");
        for (NSUInteger i = 0; i < length; ++i) {
          unsigned short key = msg1(unsigned short, chars, "characterAtIndex:", NSUInteger, i);
          if (key == 127 && k == 51) key = 8; /* Backspace. */
          if (key == 0xf728) key = 127; /* Forward Delete. */
          if (key <= 255) f->on_key(key, f->x, f->y);
        }
      }
      if (!(mod & 8)) continue;
      break;
    }
    }
    msg1(void, NSApp, "sendEvent:", id, ev);
  }
  msg(void, pool, "drain");
  return f->closed ? -1 : 0;
}
#elif defined(_WIN32)
// clang-format off
static const uint8_t FENSTER_KEYCODES[] = {0,27,49,50,51,52,53,54,55,56,57,48,45,61,8,9,81,87,69,82,84,89,85,73,79,80,91,93,10,0,65,83,68,70,71,72,74,75,76,59,39,96,0,92,90,88,67,86,66,78,77,44,46,47,0,0,0,32,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,2,17,3,0,20,0,19,0,5,18,4,26,127};
// clang-format on
static LRESULT CALLBACK fenster_wndproc(HWND hwnd, UINT msg, WPARAM wParam,
                                        LPARAM lParam) {
  struct fenster *f = (struct fenster *)GetWindowLongPtr(hwnd, GWLP_USERDATA);
  if (!f) return DefWindowProcA(hwnd, msg, wParam, lParam);
  switch (msg) {
  case WM_PAINT: {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    BITMAPINFO bi = {0};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = f->width;
    bi.bmiHeader.biHeight = -f->height;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    SetDIBitsToDevice(hdc, 0, 0, f->width, f->height, 0, 0, 0, f->height,
                      f->buf, &bi, DIB_RGB_COLORS);
    EndPaint(hwnd, &ps);
  } break;
  case WM_CLOSE:
    DestroyWindow(hwnd);
    break;
  case WM_LBUTTONDOWN:
  case WM_MBUTTONDOWN:
  case WM_RBUTTONDOWN:
  case WM_LBUTTONUP:
  case WM_MBUTTONUP:
  case WM_RBUTTONUP:
  case WM_MOUSEMOVE: {
    f->x = (short)LOWORD(lParam);
    f->y = (short)HIWORD(lParam);
    if (msg == WM_MOUSEMOVE) {
      f->physical_buttons = ((wParam & MK_LBUTTON) ? 1u : 0u) |
                            ((wParam & MK_MBUTTON) ? 2u : 0u) |
                            ((wParam & MK_RBUTTON) ? 4u : 0u);
      if (!(f->physical_buttons & 1)) f->emulated_middle = 0;
      fenster_update_buttons(f);
      break;
    }
    int down = msg == WM_LBUTTONDOWN || msg == WM_MBUTTONDOWN || msg == WM_RBUTTONDOWN;
    int button = msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP ? 1 :
                 msg == WM_MBUTTONDOWN || msg == WM_MBUTTONUP ? 2 : 3;
    fenster_button(f, button, down, (wParam & MK_CONTROL) != 0);
    if (down) {
      SetCapture(hwnd);
    } else if (f->physical_buttons == 0 && GetCapture() == hwnd) {
      ReleaseCapture();
    }
    break;
  }
  case WM_CAPTURECHANGED:
    f->buttons = 0;
    f->mouse = 0;
    f->physical_buttons = 0;
    f->emulated_middle = 0;
    break;
  case WM_MOUSEWHEEL:
    if (f->on_button) {
      POINT point = {(short)LOWORD(lParam), (short)HIWORD(lParam)};
      ScreenToClient(hwnd, &point);
      int delta = (short)HIWORD(wParam);
      int button = delta > 0 ? 4 : 5;
      for (int steps = abs(delta) / WHEEL_DELTA; steps > 0; --steps)
        f->on_button(button, point.x, point.y);
    }
    break;
  case WM_CHAR:
    if (f->on_key && wParam <= 255)
      for (unsigned int repeat = LOWORD(lParam); repeat > 0; --repeat)
        f->on_key((int)wParam, f->x, f->y);
    break;
  case WM_SYSKEYDOWN:
  case WM_SYSKEYUP:
  case WM_KEYDOWN:
  case WM_KEYUP: {
    f->mod = ((GetKeyState(VK_CONTROL) & 0x8000) >> 15) |
             ((GetKeyState(VK_SHIFT) & 0x8000) >> 14) |
             ((GetKeyState(VK_MENU) & 0x8000) >> 13) |
             (((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000) >> 12);
    unsigned int scan = HIWORD(lParam) & 0x1ff;
    if (scan < sizeof(FENSTER_KEYCODES)) f->keys[FENSTER_KEYCODES[scan]] = !((lParam >> 31) & 1);
    if (msg == WM_KEYDOWN && wParam == VK_DELETE && f->on_key)
      f->on_key(127, f->x, f->y);
    if (msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP)
      return DefWindowProcA(hwnd, msg, wParam, lParam);
  } break;
  case WM_DESTROY:
    PostQuitMessage(0);
    break;
  default:
    return DefWindowProcA(hwnd, msg, wParam, lParam);
  }
  return 0;
}

FENSTER_API int fenster_open(struct fenster *f) {
  HINSTANCE hInstance = GetModuleHandleA(NULL);
  WNDCLASSEXA wc = {0};
  const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
  RECT bounds = {0, 0, f->width, f->height};
  if (!AdjustWindowRect(&bounds, style, FALSE)) return -1;
  wc.cbSize = sizeof wc;
  wc.lpfnWndProc = fenster_wndproc;
  wc.hInstance = hInstance;
  wc.hCursor = LoadCursor(NULL, IDC_ARROW);
  wc.lpszClassName = "Fenster";
  if (!RegisterClassExA(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
    return -1;
  f->hwnd = CreateWindowExA(0, wc.lpszClassName, f->title, style,
                            CW_USEDEFAULT, CW_USEDEFAULT,
                            bounds.right - bounds.left, bounds.bottom - bounds.top,
                            NULL, NULL, hInstance, NULL);

  if (f->hwnd == NULL)
    return -1;
  SetWindowLongPtr(f->hwnd, GWLP_USERDATA, (LONG_PTR)f);
  ShowWindow(f->hwnd, SW_NORMAL);
  UpdateWindow(f->hwnd);
  return 0;
}

FENSTER_API void fenster_close(struct fenster *f) {
  MSG msg;
  if (IsWindow(f->hwnd)) DestroyWindow(f->hwnd);
  while (PeekMessage(&msg, NULL, WM_QUIT, WM_QUIT, PM_REMOVE)) {}
}

FENSTER_API int fenster_loop(struct fenster *f) {
  MSG msg;
  while (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE)) {
    if (msg.message == WM_QUIT)
      return -1;
    TranslateMessage(&msg);
    DispatchMessageA(&msg);
  }
  InvalidateRect(f->hwnd, NULL, FALSE);
  UpdateWindow(f->hwnd);
  return 0;
}
#else
// clang-format off
static int FENSTER_KEYCODES[124] = {XK_BackSpace,8,XK_Delete,127,XK_Down,18,XK_End,5,XK_Escape,27,XK_Home,2,XK_Insert,26,XK_Left,20,XK_Page_Down,4,XK_Page_Up,3,XK_Return,10,XK_Right,19,XK_Tab,9,XK_Up,17,XK_apostrophe,39,XK_backslash,92,XK_bracketleft,91,XK_bracketright,93,XK_comma,44,XK_equal,61,XK_grave,96,XK_minus,45,XK_period,46,XK_semicolon,59,XK_slash,47,XK_space,32,XK_a,65,XK_b,66,XK_c,67,XK_d,68,XK_e,69,XK_f,70,XK_g,71,XK_h,72,XK_i,73,XK_j,74,XK_k,75,XK_l,76,XK_m,77,XK_n,78,XK_o,79,XK_p,80,XK_q,81,XK_r,82,XK_s,83,XK_t,84,XK_u,85,XK_v,86,XK_w,87,XK_x,88,XK_y,89,XK_z,90,XK_0,48,XK_1,49,XK_2,50,XK_3,51,XK_4,52,XK_5,53,XK_6,54,XK_7,55,XK_8,56,XK_9,57};
// clang-format on
FENSTER_API int fenster_open(struct fenster *f) {
  f->dpy = XOpenDisplay(NULL);
  if (!f->dpy) return -1;
  int screen = DefaultScreen(f->dpy);
  f->w = XCreateSimpleWindow(f->dpy, RootWindow(f->dpy, screen), 0, 0, f->width,
                             f->height, 0, BlackPixel(f->dpy, screen),
                             WhitePixel(f->dpy, screen));
  f->gc = XCreateGC(f->dpy, f->w, 0, 0);
  XSelectInput(f->dpy, f->w,
               ExposureMask | KeyPressMask | KeyReleaseMask | ButtonPressMask |
                   ButtonReleaseMask | PointerMotionMask);
  Atom wm_delete = XInternAtom(f->dpy, "WM_DELETE_WINDOW", False);
  XSetWMProtocols(f->dpy, f->w, &wm_delete, 1);
  XStoreName(f->dpy, f->w, f->title);
  XMapWindow(f->dpy, f->w);
  XSync(f->dpy, False);
  f->img = XCreateImage(f->dpy, DefaultVisual(f->dpy, screen), DefaultDepth(f->dpy, screen), ZPixmap, 0,
                        (char *)f->buf, f->width, f->height, 32, 0);
  if (!f->img || f->img->bits_per_pixel != 32 ||
      f->img->red_mask != 0xff0000 || f->img->green_mask != 0xff00 ||
      f->img->blue_mask != 0xff) {
    if (f->img) {
      f->img->data = NULL;
      XDestroyImage(f->img);
    }
    XFreeGC(f->dpy, f->gc);
    XCloseDisplay(f->dpy);
    return -1;
  }
  return 0;
}
FENSTER_API void fenster_close(struct fenster *f) {
  f->img->data = NULL;
  XDestroyImage(f->img);
  XFreeGC(f->dpy, f->gc);
  XCloseDisplay(f->dpy);
}
FENSTER_API int fenster_loop(struct fenster *f) {
  XEvent ev;
  f->img->data = (char *)f->buf;
  XPutImage(f->dpy, f->w, f->gc, f->img, 0, 0, 0, 0, f->width, f->height);
  XFlush(f->dpy);
  while (XPending(f->dpy)) {
    XNextEvent(f->dpy, &ev);
    switch (ev.type) {
    case ClientMessage:
      if ((Atom)ev.xclient.data.l[0] == XInternAtom(f->dpy, "WM_DELETE_WINDOW", False)) return -1;
      break;
    case MappingNotify:
      XRefreshKeyboardMapping(&ev.xmapping);
      break;
    case ButtonPress:
    case ButtonRelease:
      f->x = ev.xbutton.x;
      f->y = ev.xbutton.y;
      fenster_button(f, ev.xbutton.button, ev.type == ButtonPress,
                     (ev.xbutton.state & ControlMask) != 0);
      if (!f->ctrl_left_is_middle) f->mouse = (ev.type == ButtonPress);
      break;
    case MotionNotify:
      f->x = ev.xmotion.x, f->y = ev.xmotion.y;
      break;
    case KeyPress:
    case KeyRelease: {
      if (ev.type == KeyPress && f->on_key) {
        char key;
        if (XLookupString(&ev.xkey, &key, 1, NULL, NULL) == 1)
          f->on_key((unsigned char)key, ev.xkey.x, ev.xkey.y);
      }
      int m = ev.xkey.state;
      int k = XkbKeycodeToKeysym(f->dpy, ev.xkey.keycode, 0, 0);
      for (unsigned int i = 0; i < 124; i += 2) {
        if (FENSTER_KEYCODES[i] == k) {
          f->keys[FENSTER_KEYCODES[i + 1]] = (ev.type == KeyPress);
          break;
        }
      }
      f->mod = (!!(m & ControlMask)) | (!!(m & ShiftMask) << 1) |
               (!!(m & Mod1Mask) << 2) | (!!(m & Mod4Mask) << 3);
    } break;
    }
  }
  return 0;
}
#endif

#ifdef _WIN32
FENSTER_API void fenster_sleep(int64_t ms) { Sleep(ms); }
FENSTER_API int64_t fenster_time() {
  LARGE_INTEGER freq, count;
  QueryPerformanceFrequency(&freq);
  QueryPerformanceCounter(&count);
  return (int64_t)(count.QuadPart * 1000.0 / freq.QuadPart);
}
#else
FENSTER_API void fenster_sleep(int64_t ms) {
  struct timespec ts;
  ts.tv_sec = ms / 1000;
  ts.tv_nsec = (ms % 1000) * 1000000;
  nanosleep(&ts, NULL);
}
FENSTER_API int64_t fenster_time(void) {
  struct timespec time;
  clock_gettime(CLOCK_REALTIME, &time);
  return time.tv_sec * 1000 + (time.tv_nsec / 1000000);
}
#endif

#ifdef __cplusplus
class Fenster {
  struct fenster f;
  int64_t now;

public:
  Fenster(const int w, const int h, const char *title)
      : f{.title = title, .width = w, .height = h} {
    this->f.buf = new uint32_t[w * h];
    this->now = fenster_time();
    fenster_open(&this->f);
  }
  ~Fenster() {
    fenster_close(&this->f);
    delete[] this->f.buf;
  }
  bool loop(const int fps) {
    int64_t t = fenster_time();
    if (t - this->now < 1000 / fps) {
      fenster_sleep(t - now);
    }
    this->now = t;
    return fenster_loop(&this->f) == 0;
  }
  inline uint32_t &px(const int x, const int y) {
    return fenster_pixel(&this->f, x, y);
  }
  bool key(int c) { return c >= 0 && c < 128 ? this->f.keys[c] : false; }
  int x() { return this->f.x; }
  int y() { return this->f.y; }
  int mouse() { return this->f.mouse; }
  int mod() { return this->f.mod; }
};
#endif /* __cplusplus */

#endif /* !FENSTER_HEADER */
#endif /* FENSTER_H */
