// Where Project Key's windows go (Panel.cpp draws them). On X11 they are
// override-redirect windows placed at the caret (X11Screen.cpp). On Wayland the
// compositor places them at the caret itself, as input method popups
// (WaylandScreen.cpp); on GNOME, which has none, a GNOME Shell extension shows
// them (GnomeScreen.cpp).
#pragma once

#include <cairo.h>
#include <fcitx-utils/event.h>
#include <fcitx-utils/rect.h>
#include <fcitx/inputcontext.h>

#include <algorithm>
#include <utility>
#include <functional>
#include <memory>
#include <string>

namespace fcitx {
class Instance;
}

namespace ProjectKey {

// The windows' corners (platforms/windows/Sources/Common/Layout.h), which a blur follows.
constexpr float kWindowRadius = 8;

// In pixels, from where Screen::caret says.
struct Frame {
  int x = 0, y = 0, width = 0, height = 0;

  // All rows share the parent origin, even when the surface is padded above
  // the caret or the compositor has shifted the popup away from an edge.
  Frame inSurface(const Frame& parent, int surfaceHeight) const {
    int top = parent.y < 0 ? surfaceHeight + parent.y : parent.y;
    return {std::max(0, parent.x), top + y - parent.y, width, height};
  }

  Frame adjacent(bool above, int gap, int w, int h) const {
    return {x, above ? y - gap - h : y + height + gap, w, h};
  }
};

class Window {
 public:
  virtual ~Window() = default;
  virtual void place(const Frame& frame) = 0;
  // Shows the window at ic's caret, with what it paints next.
  virtual void map(fcitx::InputContext& ic) = 0;
  virtual void unmap() = 0;
  // Blurs what is behind the window's rounded rectangle.
  virtual void setBlur(bool on) = 0;
  // Fades the whole window, blur included, where the desktop can: then it paints at full
  // strength. False where the alpha it paints with has to do it.
  virtual bool setOpacity(float) { return false; }
  // A context covering the window from the frame's origin; nullptr when it
  // cannot be painted now, in which case it calls exposed once it can.
  virtual cairo_t* beginPaint() = 0;
  virtual void endPaint(cairo_t* cr) = 0;
  // The compositor put the window above the caret, as the screen ends below it.
  virtual bool above() const { return false; }

  // A left button press, in local and screen coordinates; optional (used for drag handles).
  std::function<void(int x, int y, int rootX, int rootY)> pressed;
  // Pointer movement in screen coordinates while dragging; optional.
  std::function<void(int rootX, int rootY)> dragged;
  // A left click, in pixels from the frame's origin; set before the window is mapped.
  std::function<void(int x, int y)> clicked;
  // The pointer over it, likewise; (-1, -1) as it leaves.
  std::function<void(int x, int y)> moved;
  // The wheel over it: notches, down positive.
  std::function<void(int notches)> scrolled;
  // Shown only once the app has told its caret, not at the corner of its window.
  bool needsCaret = true;
  int minimumSurfaceWidth = 0, minimumSurfaceHeight = 0;  // Wayland only: transparent room beyond the frame
  Frame frame;
  // The parent draws the row. Only its rounded backdrop belongs to this window.
  Window* backdropParent = nullptr;
  virtual bool commitBackdrop(float) { return false; }
  // Some compositors move only the last IM popup when the app lays out preedit.
  virtual void afterPreedit(std::function<void()>) {}

  Frame proofFrame, hintFrame;

  // padHeight: with minimumSurfaceHeight, room that only helps a window told its side (above()).
  std::pair<int, int> surfaceExtent(bool padHeight = true) const {
    int left = std::min(0, frame.x), top = std::min(0, frame.y);
    int width = std::max(1, std::max(0, frame.x + frame.width) - left);
    int height = std::max(1, std::max(0, frame.y + frame.height) - top);
    for (const Frame& row : {proofFrame, hintFrame}) {
      if (!row.height) continue;
      width = std::max(width, row.x + row.width - left);
      height = std::max(height, row.y < 0 ? -row.y : row.y + row.height);
    }
    width = std::max(width, minimumSurfaceWidth);
    if (padHeight) height = std::max(height, minimumSurfaceHeight);
    return {width, height};
  }
  bool mapped = false;
  bool blurred = false;
  float cornerRadius = kWindowRadius;  // logical radius before display scaling, for the blur mask
};

class Screen {
 public:
  virtual ~Screen() = default;
  // Whether a window can go at ic's caret.
  virtual bool reaches(const fcitx::InputContext& ic) const = 0;
  // exposed: the window needs painting again; moved: placing again (above() changed).
  virtual std::unique_ptr<Window> createWindow(std::function<void()> exposed, std::function<void()> moved) = 0;
  // What frames are measured from, given the caret in the context's coordinates:
  // the screen's origin on X11, the caret on Wayland, where the compositor finds it.
  virtual fcitx::Rect caret(const fcitx::InputContext& ic, const fcitx::Rect& anchor) const = 0;
  // The area windows stay within, in the same coordinates.
  virtual int width() const = 0;
  virtual int height() const = 0;
  virtual float scale() const = 0;
  // Whether the compositor moves popups across the caret itself (Wayland),
  // rather than Panel placing windows in screen coordinates.
  virtual bool compositorPlaces() const { return false; }
  // Whether this backend delivers press/drag events and can freely reposition the panel window (X11).
  virtual bool canDrag() const { return false; }
  // Flushes buffered window-placement requests to the display server without repainting.
  virtual void flush() {}
  // Whether an app here may tell an old caret as it takes the focus: Chromium on X11 tells
  // where its caret is only with a key, and its toolkit repeats the last one until then.
  virtual bool repeatsOldCaret() const { return false; }
  // Subsurfaces need their parent mapped first and committed last. Independent
  // blur popups need the opposite order to stay behind the candidate content.
  virtual bool synchronizedBackdrops(const fcitx::InputContext&) const { return false; }
  // Whether a window's corners and alpha show through.
  virtual bool composited() = 0;
  // Whether the compositor blurs behind a window that asks.
  virtual bool blurs() = 0;
  // Handles what the display sent, so a window shows at once.
  virtual void sync() {}
  // Why no window shows yet, for the install check; empty when they can.
  virtual std::string problem() const { return {}; }
};

std::unique_ptr<Screen> OpenX11Screen(fcitx::EventLoop& loop);
std::unique_ptr<Screen> OpenWaylandScreen(fcitx::Instance* instance);
std::unique_ptr<Screen> OpenGnomeScreen(fcitx::Instance* instance);

}  // namespace ProjectKey
