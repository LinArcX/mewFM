/**
 * @file main.cpp
 * @brief Application entry point for mewFM.
 *
 * Declares the application state (AppState), all drawing routines, all
 * input handlers, and the GLFW/NanoVG render loop.
 */

#define GLFW_EXPOSE_NATIVE_X11
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#undef None

#define NANOVG_GL2
#include "../third_party/nanovg/nanovg.h"
#include "../third_party/nanovg/nanovg_gl.h"
#include "../third_party/oui-blendish/blendish.h"
#include "FileManager.hpp"
#include "Modal.hpp"
#include "TextInput.hpp"
#include "HurmitFont.hpp"
#include "BlenderIcons.hpp"

#include <algorithm>
#include <fstream>
#include <cctype>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <fcntl.h>

namespace
{
  constexpr float kTabBarHeight = 26.0f;
  constexpr float kToolBarHeight = 40.0f;
  constexpr float kTopBarHeight = kTabBarHeight + kToolBarHeight;
  constexpr float kSidebarWidth = 220.0f;
  //constexpr float kPreviewWidth = 280.0f;
  constexpr float kHeaderHeight = 26.0f;
  constexpr float kStatusBarHeight = 22.0f;
  float g_fontSize  = 16.0f;
  float g_rowHeight = 24.0f;
  int   g_activeFontId = -1;
  constexpr float kPadX         =   8.0f;
  constexpr float kBtnSize      =  28.0f;
  constexpr float kBtnGap       =   4.0f;
  constexpr float kBtnY         = kTabBarHeight + (kToolBarHeight - kBtnSize) * 0.5f;
  constexpr double kDoubleClickTime = 0.4;
  constexpr float kIconSize     = 16.0f;
  constexpr float kIconGap      = 4.0f;
  constexpr float kMinColWidth  = 40.0f;
  constexpr int   kNumCols      = 7;
  constexpr float kMenuWidth      = 220.0f;
  constexpr float kMenuItemHeight =  26.0f;
  constexpr float kMenuPadY       =   4.0f;
  constexpr float kFilterBoxW     = 200.0f;
  constexpr float kFilterBoxH     =  24.0f;

  /**
   * @brief A single clickable entry in the sidebar (a Place or a Bookmark).
   */
  struct Place
  {
    std::string label; ///< Text shown to the user.
    std::string path;  ///< Absolute path that will be opened on click.
    int icon;          ///< Blender icon id used to draw the entry.
  };

  /**
   * @brief A collapsible group of Places shown in the sidebar.
   */
  struct Section
  {
    std::string key;                 ///< Stable identifier used for persistence.
    std::string title;               ///< Header text shown in the sidebar.
    bool collapsed = false;          ///< True when the section is collapsed.
    std::vector<Place> items;        ///< Items contained in this section.
  };

  /**
   * @brief Identifies what action a currently open TextInput dialog belongs to.
   */
  enum class PendingInput
  {
    None,      ///< No text input is pending.
    NewFolder, ///< Creating a new folder.
    NewFile,   ///< Creating a new file.
    Rename,    ///< Renaming the selected entry.
    GoToPath,  ///< Navigating to a user-typed path.
    Filter,    ///< Live filter box.
  };

  /**
   * @brief State of the integrated text editor overlay.
   */
  struct Editor
  {
    bool active = false;                 ///< True while the editor overlay is open.
    std::string path;                    ///< Absolute path of the edited file.
    std::vector<std::string> lines;      ///< File contents split into lines.
    int cursorLine = 0;                  ///< Cursor line (0-based).
    int cursorCol = 0;                   ///< Cursor column (0-based).
    int scrollLine = 0;                  ///< First visible line.
    int visibleLines = 20;               ///< Number of lines currently visible.
    bool dirty = false;                  ///< True when there are unsaved changes.
  };

  /**
   * @brief Distinguishes which context menu is currently open.
   */
  enum class MenuKind
  {
    None,            ///< No context menu is open.
    Row,             ///< Context menu opened on a file/folder row.
    Empty,           ///< Context menu opened on empty space.
    SidebarBookmark, ///< Context menu opened on a sidebar bookmark.
  };

  /**
   * @brief Action selected from a context menu.
   */
  enum class MenuAction
  {
    None,           ///< No action.
    Open,           ///< Open the selected entry.
    EditHere,       ///< Open the entry in the integrated editor.
    Extract,        ///< Extract an archive.
    Restore,        ///< Restore an entry from Trash.
    Copy,           ///< Copy the selection.
    Cut,            ///< Cut the selection.
    Paste,          ///< Paste the clipboard.
    Rename,         ///< Rename the selection.
    Delete,         ///< Move the selection to Trash.
    NewFolder,      ///< Create a new folder.
    NewFile,        ///< Create a new file.
    Refresh,        ///< Reload the current directory.
    EmptyTrash,     ///< Empty the Trash directory.
    Properties,     ///< Show the Properties dialog.
    AddBookmark,    ///< Add the selected folder to Bookmarks.
    RemoveBookmark, ///< Remove the selected folder from Bookmarks.
    ToggleFollowSymlinks, ///< Toggle whether navigating into a symlink follows it.
    OpenWith,       ///< Open the selection with a chosen application.
  };

  /**
   * @brief One entry in a context menu.
   */
  struct MenuItem
  {
    std::string label;                  ///< Text shown to the user.
    MenuAction action;                  ///< Action triggered when the item is clicked.
    bool enabled;                       ///< Statically enabled flag (may be overridden at runtime).
    std::string exec;                   ///< Application command for OpenWith items.
    std::vector<MenuItem> submenu;      ///< Nested submenu items (empty when none).
    std::string desktopId;              ///< Desktop file ID (e.g., "firefox.desktop").
  };

  /**
   * @brief Identifies the action awaiting confirmation from the modal dialog.
   */
  enum class PendingConfirm
  {
    None,         ///< No confirmation is pending.
    DeleteEntry,  ///< Confirming a delete or trash operation.
    RestoreEntry, ///< Confirming a restore over an existing file.
    EmptyTrash,   ///< Confirming an Empty Trash operation.
    EditorClose,  ///< Confirming that unsaved editor changes may be discarded.
    WindowClose,  ///< Confirming that unsaved editor changes may be discarded when closing the window.
    OpenWith,     ///< Choosing an application for the Open With dialog.
  };

  /**
   * @brief Complete browsing state of a single tab.
   *
   * When the active tab changes, the current AppState is copied into the
   * corresponding TabSnapshot, and the new tab's TabSnapshot is copied back
   * into AppState.
   */
  struct TabSnapshot
  {
    FileManager fm;                    ///< FileManager instance owned by this tab.
    int selectedIndex = -1;            ///< Currently focused row index.
    int selectionAnchor = -1;          ///< Anchor used for shift-selection ranges.
    std::vector<int> selectedIndices;  ///< All currently selected row indices.
    float scrollOffset = 0.0f;         ///< Vertical scroll offset of the list.
    std::string lastPath;              ///< Last observed path (used to detect navigation).
    double lastClickTime = 0.0;        ///< Timestamp of the last click (for double-click detection).
    int lastClickIndex = -1;           ///< Row index of the last click.
  };

  /**
   * @brief Colors used to render the file list.
   */
  struct Theme
  {
    NVGcolor bg          = nvgRGBf(0.15f, 0.15f, 0.15f);          ///< Window background color.
    NVGcolor text        = nvgRGBf(0.9f, 0.9f, 0.9f);             ///< Default text color.
    NVGcolor rowSelected = nvgRGBf(0.2f, 0.35f, 0.55f);           ///< Background of selected rows.
    NVGcolor rowHover    = nvgRGBf(0.25f, 0.25f, 0.25f);          ///< Background of hovered rows.
    NVGcolor rowStripe   = nvgRGBAf(1.0f, 1.0f, 1.0f, 0.035f);    ///< Zebra-stripe overlay for even rows.
  };

  /**
   * @brief Transient notification shown at the bottom of the window.
   */
  struct Toast
  {
    std::string message;      ///< Text currently being shown.
    double shownAt = 0.0;     ///< Timestamp (seconds) when the toast appeared.
    double duration = 3.0;    ///< How long the toast stays visible, in seconds.

    /**
     * @brief Starts showing @p msg for the configured duration.
     * @param msg Message to display.
     */
    void show(const std::string& msg)
    {
      message = msg;
      shownAt = glfwGetTime();
    }

    /**
     * @return True while the toast should still be visible.
     */
    bool active() const
    {
      if (message.empty())
      {
        return false;
      }
      return (glfwGetTime() - shownAt) < duration;
    }
  };

  /**
   * @brief Root application state shared by the whole frame.
   *
   * A single AppState instance is allocated on the stack in main() and
   * passed to every drawing and event-handling function.
   */
  struct AppState
  {
    FileManager fm;                                    ///< FileManager of the active tab.
    std::vector<Section> sections;                     ///< Sidebar sections (Places, Bookmarks).
    Modal modal;                                       ///< Active modal dialog.
    TextInput textInput;                               ///< Active text-input dialog.
    PendingInput pendingInput = PendingInput::None;    ///< What the text input is being used for.
    std::string renameOldName;                         ///< Original name for a pending rename.
    PendingConfirm pendingConfirm = PendingConfirm::None; ///< What the modal is confirming.
    bool pendingDeleteIsTrash = true;                  ///< True if the pending delete is a trash, not a permanent delete.
    std::vector<std::string> pendingDeleteNames;       ///< Names to delete / trash on confirmation.
    std::vector<std::string> pendingRestoreNames;      ///< Names to restore on confirmation.
    MenuKind menuKind = MenuKind::None;                ///< Which context menu is currently open.
    float menuX = 0.0f;                                ///< X position of the open context menu.
    float menuY = 0.0f;                                ///< Y position of the open context menu.
    int menuRowIndex = -1;                             ///< Row the context menu was opened on (-1 for empty menu).
    float scrollOffset = 0.0f;                         ///< Vertical scroll offset of the file list.
    int selectedIndex = -1;                            ///< Focused row index.
    int selectionAnchor = -1;                          ///< Anchor for shift-selection.
    std::vector<int> selectedIndices;                  ///< All currently selected row indices.
    std::string lastPath;                              ///< Last observed path (used to reset state on navigation).
    double lastClickTime = 0.0;                        ///< Timestamp of the last click.
    int lastClickIndex = -1;                           ///< Row index of the last click.
    float colWidths[kNumCols] = {260.0f, 90.0f, 110.0f, 100.0f, 110.0f, 160.0f, 160.0f}; ///< Column widths, persisted to disk.
    int dragColumn = -1;                               ///< Column currently being resized (-1 = none).
    int hoveredSep = -1;                               ///< Separator currently hovered (-1 = none).
    float dragStartMouseX = 0.0f;                      ///< Mouse X at the start of a column drag.
    float dragStartWidth = 0.0f;                       ///< Column width at the start of a column drag.
    std::vector<TabSnapshot> tabs;                     ///< All open tabs.
    int activeTab = 0;                                 ///< Index of the active tab.
    float tabScrollOffset = 0.0f;                      ///< Horizontal scroll offset of the tab bar.
    bool tabScrollToActive = true;                     ///< If true, scroll the tab bar to reveal the active tab.
    Theme theme;                                       ///< Colors of the file list.
    Toast toast;                                       ///< Active toast notification.
    bool previewVisible = true;                        ///< True if the preview panel is enabled.
    float previewWidth = 280.0f;                       ///< Width of the preview panel.
    bool draggingPreview = false;                      ///< True when resizing the preview panel.
    int previewImage = -1;                             ///< NanoVG image handle of the previewed image (-1 = none).
    std::string previewPath;                           ///< Path currently being previewed.
    std::string previewText;                           ///< Cached text contents of the previewed file.
    Editor editor;                                     ///< State of the integrated text editor.
    bool sidebarVisible = true;                        ///< True if the sidebar is enabled.
    float sidebarAnim = 1.0f;                          ///< Sidebar slide animation progress (0..1).
    float previewAnim = 1.0f;                          ///< Preview panel slide animation progress (0..1).
    std::string savedFontPath = "Default (Embedded)";  ///< Path to the selected font, or default.
    float sidebarScrollY = 0.0f;                       ///< Vertical scroll offset of the sidebar.
    GLFWwindow* window = nullptr;                      ///< Owning GLFW window (set once at startup).
    GLFWcursor* hresizeCursor = nullptr;               ///< Cursor used for resizing the preview panel.
    std::string menuTargetPath;                        ///< Path of the target for the current context menu.
    bool isDragging = false;                           ///< True when an internal drag operation is active.
    int dragSourceIndex = -1;                          ///< Row index of the dragged item.
    int dragTargetIndex = -1;                          ///< Row index of the hovered target folder.
    float dragRowStartX = 0.0f;                        ///< Mouse X at drag start.
    float dragRowStartY = 0.0f;                        ///< Mouse Y at drag start.
    bool gridView = false;                             ///< True when the file list is shown as a grid.    bool gridView = false;                             ///< True when the file list is shown as a grid.
    bool historyModalVisible = false;                   ///< True when the History dialog is open.
  };

  float g_mouseX = 0.0f;
  float g_mouseY = 0.0f;
  bool  g_mouseClicked = false;
  bool  g_mouseDown = false;
  bool  g_mouseReleased = false;
  float g_scrollY = 0.0f;
  bool  g_navUp = false;
  bool  g_navDown = false;
  bool  g_navEnter = false;
  bool  g_navBack = false;
  bool  g_toggleHidden = false;
  bool  g_newFolder = false;
  bool  g_newFile = false;
  bool  g_rename = false;
  bool  g_delete = false;
  bool  g_forceDelete = false;
  bool  g_copy = false;
  bool  g_cut = false;
  bool  g_paste = false;
  bool  g_selectAll = false;
  bool  g_gotoPath = false;
  bool  g_filter = false;
  bool  g_refresh = false;
  bool  g_togglePreview = false;
  bool  g_toggleSidebar = false;
  bool  g_newTab = false;
  bool  g_closeTab = false;
  bool  g_nextTab = false;
  bool  g_prevTab = false;
  int   g_mouseMods = 0;
  bool  g_rightClicked = false;
  bool  g_sidebarDirty = false;
  std::string g_tooltip;
}

/**
 * @brief Builds the widget theme used by oui-blendish widgets.
 * @return A BNDwidgetTheme populated with the application's dark palette.
 */
static Display* g_xdisplay = nullptr;
static Window g_dragSourceWindow = 0;
static Atom XdndSelection = 0;
static Atom XdndAware = 0;
static Atom XdndEnter = 0;
static Atom XdndPosition = 0;
static Atom XdndStatus = 0;
static Atom XdndLeave = 0;
static Atom XdndDrop = 0;
static Atom XdndFinished = 0;
static Atom XdndActionCopy = 0;
static Atom TextUriList = 0;

static bool g_xdndActive = false;
static std::vector<std::string> g_xdndPaths;
static Window g_xdndTarget = 0;

/**
 * @brief Initializes the X11 Xdnd (drag-and-drop) subsystem.
 *
 * Creates a small hidden source window, interns the required Xdnd and
 * text/uri-list atoms, and caches the X11 display pointer. Safe to call
 * once at startup; becomes a no-op when the GLFW window has no X11
 * display (e.g. when running on a non-X11 backend).
 *
 * @param window GLFW window whose X11 display will be used as the drag source.
 */
static void initXdnd(GLFWwindow* window)
{
  g_xdisplay = glfwGetX11Display();
  if (!g_xdisplay)
  {
    return;
  }

  g_dragSourceWindow = XCreateSimpleWindow(g_xdisplay, DefaultRootWindow(g_xdisplay), -100, -100, 1, 1, 0, 0, 0);
  XSelectInput(g_xdisplay, g_dragSourceWindow, PropertyChangeMask | StructureNotifyMask);

  XdndSelection = XInternAtom(g_xdisplay, "XdndSelection", False);
  XdndAware = XInternAtom(g_xdisplay, "XdndAware", False);
  XdndEnter = XInternAtom(g_xdisplay, "XdndEnter", False);
  XdndPosition = XInternAtom(g_xdisplay, "XdndPosition", False);
  XdndStatus = XInternAtom(g_xdisplay, "XdndStatus", False);
  XdndLeave = XInternAtom(g_xdisplay, "XdndLeave", False);
  XdndDrop = XInternAtom(g_xdisplay, "XdndDrop", False);
  XdndFinished = XInternAtom(g_xdisplay, "XdndFinished", False);
  XdndActionCopy = XInternAtom(g_xdisplay, "XdndActionCopy", False);
  TextUriList = XInternAtom(g_xdisplay, "text/uri-list", False);
}

/**
 * @brief Begins an Xdnd drag from this application to an external target.
 *
 * Takes ownership of the XdndSelection atom and grabs the pointer. Each
 * subsequent pointer motion and button release is processed by
 * processXdndEvents(), which sends XdndEnter, XdndPosition, and XdndDrop
 * to whatever window the pointer is currently over.
 *
 * @param paths Absolute paths of the items being dragged.
 */
static void startXdndDrag(const std::vector<std::string>& paths)
{
  if (!g_xdisplay || paths.empty())
  {
    return;
  }

  g_xdndActive = true;
  g_xdndPaths = paths;
  g_xdndTarget = 0;

  XSetSelectionOwner(g_xdisplay, XdndSelection, g_dragSourceWindow, CurrentTime);
  XGrabPointer(g_xdisplay, DefaultRootWindow(g_xdisplay), False,
               ButtonReleaseMask | PointerMotionMask,
               GrabModeAsync, GrabModeAsync, 0, 0, CurrentTime);
}

/**
 * @brief Finds the Xdnd-aware window under the pointer and sends it
 *        an XdndPosition message.
 *
 * Walks up the X11 window tree from the current pointer window until it
 * finds a window that advertises the XdndAware atom. When the target
 * changes, sends XdndLeave to the previous target and XdndEnter to the
 * new one. Called repeatedly while a drag is in progress.
 */
static void updateXdndDrag()
{
  if (!g_xdndActive || !g_xdisplay)
  {
    return;
  }

  Window root, child;
  int rootX, rootY, winX, winY;
  unsigned int mask;
  XQueryPointer(g_xdisplay, DefaultRootWindow(g_xdisplay), &root, &child, &rootX, &rootY, &winX, &winY, &mask);

  Window target = child;
  while (target != 0 && target != root)
  {
    Atom actualType;
    int actualFormat;
    unsigned long nitems, bytesAfter;
    unsigned char* prop = nullptr;
    if (XGetWindowProperty(g_xdisplay, target, XdndAware, 0, 1, False, XA_ATOM, &actualType, &actualFormat, &nitems, &bytesAfter, &prop) == Success && nitems > 0)
    {
      XFree(prop);
      break;
    }
    XFree(prop);
    Window parent, *children;
    unsigned int nchildren;
    if (!XQueryTree(g_xdisplay, target, &root, &parent, &children, &nchildren))
    {
      break;
    }
    if (children)
    {
      XFree(children);
    }
    if (parent == root)
    {
      break;
    }
    target = parent;
  }

  if (target != g_xdndTarget)
  {
    if (g_xdndTarget != 0)
    {
      XEvent ev = {0};
      ev.xclient.type = ClientMessage;
      ev.xclient.display = g_xdisplay;
      ev.xclient.window = g_xdndTarget;
      ev.xclient.message_type = XdndLeave;
      ev.xclient.format = 32;
      ev.xclient.data.l[0] = g_dragSourceWindow;
      XSendEvent(g_xdisplay, g_xdndTarget, False, NoEventMask, &ev);
    }
    g_xdndTarget = target;
    if (g_xdndTarget != 0)
    {
      XEvent ev = {0};
      ev.xclient.type = ClientMessage;
      ev.xclient.display = g_xdisplay;
      ev.xclient.window = g_xdndTarget;
      ev.xclient.message_type = XdndEnter;
      ev.xclient.format = 32;
      ev.xclient.data.l[0] = g_dragSourceWindow;
      ev.xclient.data.l[1] = 5 << 24;
      ev.xclient.data.l[2] = TextUriList;
      XSendEvent(g_xdisplay, g_xdndTarget, False, NoEventMask, &ev);
    }
  }

  if (g_xdndTarget != 0)
  {
    XEvent ev = {0};
    ev.xclient.type = ClientMessage;
    ev.xclient.display = g_xdisplay;
    ev.xclient.window = g_xdndTarget;
    ev.xclient.message_type = XdndPosition;
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = g_dragSourceWindow;
    ev.xclient.data.l[2] = (rootX << 16) | (rootY & 0xFFFF);
    ev.xclient.data.l[3] = CurrentTime;
    ev.xclient.data.l[4] = XdndActionCopy;
    XSendEvent(g_xdisplay, g_xdndTarget, False, NoEventMask, &ev);
  }
}

/**
 * @brief Completes an Xdnd drag by sending XdndDrop to the current target.
 *
 * Releases the pointer grab and clears the drag state. The target will
 * then request the dragged data through a SelectionRequest, which is
 * handled by processXdndEvents().
 */
static void dropXdndDrag()
{
  if (!g_xdndActive || !g_xdisplay)
  {
    return;
  }

  if (g_xdndTarget != 0)
  {
    XEvent ev = {0};
    ev.xclient.type = ClientMessage;
    ev.xclient.display = g_xdisplay;
    ev.xclient.window = g_xdndTarget;
    ev.xclient.message_type = XdndDrop;
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = g_dragSourceWindow;
    ev.xclient.data.l[2] = CurrentTime;
    XSendEvent(g_xdisplay, g_xdndTarget, False, NoEventMask, &ev);
  }

  XUngrabPointer(g_xdisplay, CurrentTime);
  g_xdndActive = false;
  g_xdndTarget = 0;
  g_xdndPaths.clear();
}

/**
 * @brief Services pending X11 Xdnd events for the current drag.
 *
 * Drains SelectionRequest events from the hidden source window (responding
 * with a text/uri-list payload when asked) and, while a drag is in
 * progress, forwards pointer motion and button-release events from the
 * root window to the Xdnd state machine. Called once per frame from the
 * main loop.
 */
static void processXdndEvents()
{
  if (!g_xdisplay)
  {
    return;
  }

  XEvent ev;
  while (XCheckTypedWindowEvent(g_xdisplay, g_dragSourceWindow, SelectionRequest, &ev))
  {
    XSelectionRequestEvent* req = &ev.xselectionrequest;
    XSelectionEvent notify = {0};
    notify.type = SelectionNotify;
    notify.requestor = req->requestor;
    notify.selection = req->selection;
    notify.target = req->target;
    notify.time = req->time;
    notify.property = 0;

    if (req->target == TextUriList)
    {
      std::string uris;
      for (const auto& p : g_xdndPaths)
      {
        std::string path = p;
        if (path.size() > 0 && path[0] == '/')
        {
          path = "file://" + path;
        }
        uris += path + "\r\n";
      }
      XChangeProperty(g_xdisplay, req->requestor, req->property, TextUriList, 8, PropModeReplace, (const unsigned char*)uris.c_str(), uris.size());
      notify.property = req->property;
    }
    XSendEvent(g_xdisplay, req->requestor, False, NoEventMask, (XEvent*)&notify);
  }

  if (!g_xdndActive)
  {
    return;
  }

  while (XCheckTypedWindowEvent(g_xdisplay, DefaultRootWindow(g_xdisplay), MotionNotify, &ev))
  {
    updateXdndDrag();
  }
  while (XCheckTypedWindowEvent(g_xdisplay, DefaultRootWindow(g_xdisplay), ButtonRelease, &ev))
  {
    dropXdndDrag();
  }
}

static void scanFonts(AppState& app)
{
  if (app.modal.availFonts.size() > 1)
  {
    return;
  }
  std::vector<std::string> dirs = {"/usr/share/fonts", "/usr/local/share/fonts"};
  const char* home = std::getenv("HOME");
  if (home != nullptr)
  {
    dirs.push_back(std::string(home) + "/.fonts");
    dirs.push_back(std::string(home) + "/.local/share/fonts");
  }
  for (const auto& d : dirs)
  {
    std::error_code ec;
    if (!std::filesystem::is_directory(d, ec))
    {
      continue;
    }
    for (const auto& entry : std::filesystem::recursive_directory_iterator(d, ec))
    {
      if (entry.is_regular_file())
      {
        std::string ext = entry.path().extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return std::tolower(c); });
        if (ext == ".ttf" || ext == ".otf")
        {
          app.modal.availFonts.push_back(entry.path().string());
        }
      }
    }
  }
  std::sort(app.modal.availFonts.begin() + 1, app.modal.availFonts.end());
  if (!app.savedFontPath.empty() && app.savedFontPath != "Default (Embedded)")
  {
    for (size_t i = 0; i < app.modal.availFonts.size(); i++)
    {
      if (app.modal.availFonts[i] == app.savedFontPath)
      {
        app.modal.fontIdx = i;
        break;
      }
    }
  }
}

static BNDwidgetTheme makeWidgetTheme()
{
  BNDwidgetTheme w{};
  w.outlineColor = nvgRGBf(0.098f, 0.098f, 0.098f);
  w.itemColor = nvgRGBf(0.098f, 0.098f, 0.098f);
  w.innerColor = nvgRGBf(0.3f, 0.3f, 0.3f);
  w.innerSelectedColor = nvgRGBf(0.4f, 0.4f, 0.4f);
  w.textColor = nvgRGBf(0.9f, 0.9f, 0.9f);
  w.textSelectedColor = nvgRGBf(1.0f, 1.0f, 1.0f);
  w.shadeTop = 100;
  w.shadeDown = 0;
  return w;
}

/**
 * @brief Computes the path of the configuration file.
 * @return "$XDG_CONFIG_HOME/mewFM/config", or "$HOME/.config/mewFM/config".
 */
static std::string configFilePath()
{
  const char* xdg = std::getenv("XDG_CONFIG_HOME");
  std::string base;
  if (xdg != nullptr && xdg[0] != '\0')
  {
    base = xdg;
  }
  else
  {
    const char* home = std::getenv("HOME");
    base = (home != nullptr) ? std::string(home) + "/.config" : ".";
  }
  return base + "/mewFM/config";
}

/**
 * @brief Parses a "r,g,b" triple with values in [0,1] into an NVGcolor.
 * @param s   String to parse.
 * @param out Output color on success.
 * @return True if @p s was a valid triple.
 */
static bool parseThemeColor(const std::string& s, NVGcolor& out)
{
  float v[3] = {0.0f, 0.0f, 0.0f};
  size_t start = 0;
  for (int i = 0; i < 3; i++)
  {
    std::string tok;
    if (i < 2)
    {
      size_t comma = s.find(',', start);
      if (comma == std::string::npos)
      {
        return false;
      }
      tok = s.substr(start, comma - start);
      start = comma + 1;
    }
    else
    {
      tok = s.substr(start);
    }
    char* pEnd = nullptr;
    v[i] = std::strtof(tok.c_str(), &pEnd);
    if (pEnd == tok.c_str() || *pEnd != '\0')
    {
      return false;
    }
    if (v[i] < 0.0f)
    {
      v[i] = 0.0f;
    }
    if (v[i] > 1.0f)
    {
      v[i] = 1.0f;
    }
  }
  out = nvgRGBf(v[0], v[1], v[2]);
  return true;
}

/**
 * @brief Loads persisted settings (columns, theme, path, bookmarks, etc.) into @p app.
 * @param app Application state to populate.
 */
static void loadConfig(AppState& app)
{
  std::ifstream in(configFilePath());
  if (!in)
  {
    return;
  }
  std::string savedPath;
  bool savedHidden = false;
  int savedSortField = -1;
  int savedSortDir = -1;
  std::vector<std::string> savedBookmarks;
  std::string line;
  while (std::getline(in, line))
  {
    size_t eq = line.find('=');
    if (eq == std::string::npos)
    {
      continue;
    }
    std::string key = line.substr(0, eq);
    std::string val = line.substr(eq + 1);
    if (key.size() >= 4 && key.compare(0, 3, "col") == 0 &&
        key[3] >= '0' && key[3] <= '9')
    {
      int idx = std::atoi(key.c_str() + 3);
      if (idx >= 0 && idx < kNumCols)
      {
        float w = static_cast<float>(std::atof(val.c_str()));
        if (w >= kMinColWidth)
        {
          if ((idx == 5 || idx == 6) && w < 160.0f)
          {
            w = 160.0f;
          }
          app.colWidths[idx] = w;
        }
      }
    }
    else if (key == "path")
    {
      savedPath = val;
    }
    else if (key == "hidden")
    {
      savedHidden = (val == "1");
    }
    else if (key == "sortField")
    {
      savedSortField = std::atoi(val.c_str());
    }
    else if (key == "sortDir")
    {
      savedSortDir = std::atoi(val.c_str());
    }
    else if (key == "fontSize")
    {
      float s = static_cast<float>(std::atof(val.c_str()));
      if (s >= 8.0f && s <= 48.0f)
      {
        g_fontSize = s;
      }
    }
    else if (key == "fontPath")
    {
      app.savedFontPath = val;
    }
    else if (key == "theme.bg")
    {
      parseThemeColor(val, app.theme.bg);
    }
    else if (key == "theme.text")
    {
      parseThemeColor(val, app.theme.text);
    }
    else if (key == "theme.rowSelected")
    {
      parseThemeColor(val, app.theme.rowSelected);
    }
    else if (key == "theme.rowHover")
    {
      parseThemeColor(val, app.theme.rowHover);
    }
    else if (key == "theme.rowStripe")
    {
      NVGcolor c;
      if (parseThemeColor(val, c))
      {
        app.theme.rowStripe = nvgRGBAf(c.r, c.g, c.b, 0.035f);
      }
    }
    else if (key == "sidebarVisible")
    {
      app.sidebarVisible = (val != "0");
      app.sidebarAnim = app.sidebarVisible ? 1.0f : 0.0f;
    }
    else if (key == "gridView")
    {
      app.gridView = (val != "0");
    }
    else if (key == "followSymlinks")
    {
      app.fm.setFollowSymlinks(val != "0");
    }
    else if (key == "previewVisible")
    {
      app.previewVisible = (val != "0");
      app.previewAnim = app.previewVisible ? 1.0f : 0.0f;
    }
    else if (key == "previewWidth")
    {
      float v = static_cast<float>(std::atof(val.c_str()));
      if (v >= 150.0f && v <= 2000.0f)
      {
        app.previewWidth = v;
      }
    }
    else if (key.compare(0, 10, "collapsed_") == 0)
    {
      std::string secKey = key.substr(10);
      for (auto& s : app.sections)
      {
        if (s.key == secKey)
        {
          s.collapsed = (val == "1");
        }
      }
    }
    else if (key == "bookmark")
    {
      savedBookmarks.push_back(val);
    }
  }

  for (size_t i = 0; i < savedBookmarks.size(); i++)
  {
    const std::string& path = savedBookmarks[i];
    std::error_code ec;
    if (!std::filesystem::is_directory(path, ec))
    {
      continue;
    }
    for (auto& s : app.sections)
    {
      if (s.key != "bookmarks")
      {
        continue;
      }
      Place p;
      std::filesystem::path fp(path);
      p.label = fp.filename().string();
      if (p.label.empty())
      {
        p.label = path;
      }
      p.path = path;
      p.icon = BND_ICON_FILE_FOLDER;
      s.items.push_back(p);
      break;
    }
  }

  if (savedSortField >= 0 && savedSortField <= 4 && savedSortDir >= 0)
  {
    app.fm.setSort(static_cast<SortField>(savedSortField), savedSortDir == 0);
  }

  if (!app.fm.loadHistory())
  {
    return;
  }
  if (savedHidden)
  {
    app.fm.setShowHidden(true);
  }

  std::error_code ec;
  if (!savedPath.empty() && std::filesystem::is_directory(savedPath, ec))
  {
    app.fm.resetTo(savedPath);
  }
  g_rowHeight = g_fontSize + 10.0f;
}

/**
 * @brief Writes the current settings of @p app to the configuration file.
 * @param app Application state to serialize.
 */
static void saveConfig(const AppState& app)
{
  std::string path = configFilePath();
  std::error_code ec;
  std::filesystem::create_directories(
    std::filesystem::path(path).parent_path(), ec);
  std::ofstream out(path);
  if (!out)
  {
    return;
  }
  for (int i = 0; i < kNumCols; i++)
  {
    out << "col" << i << "=" << app.colWidths[i] << "\n";
  }
  char colorBuf[64];
  std::snprintf(colorBuf, sizeof(colorBuf), "%.3f,%.3f,%.3f",
                app.theme.bg.r, app.theme.bg.g, app.theme.bg.b);
  out << "theme.bg=" << colorBuf << "\n";
  std::snprintf(colorBuf, sizeof(colorBuf), "%.3f,%.3f,%.3f",
                app.theme.text.r, app.theme.text.g, app.theme.text.b);
  out << "theme.text=" << colorBuf << "\n";
  std::snprintf(colorBuf, sizeof(colorBuf), "%.3f,%.3f,%.3f",
                app.theme.rowSelected.r, app.theme.rowSelected.g, app.theme.rowSelected.b);
  out << "theme.rowSelected=" << colorBuf << "\n";
  std::snprintf(colorBuf, sizeof(colorBuf), "%.3f,%.3f,%.3f",
                app.theme.rowHover.r, app.theme.rowHover.g, app.theme.rowHover.b);
  out << "theme.rowHover=" << colorBuf << "\n";
  std::snprintf(colorBuf, sizeof(colorBuf), "%.3f,%.3f,%.3f",
                app.theme.rowStripe.r, app.theme.rowStripe.g, app.theme.rowStripe.b);
  out << "theme.rowStripe=" << colorBuf << "\n";
  out << "path=" << app.fm.currentPath() << "\n";
  out << "hidden=" << (app.fm.showHidden() ? "1" : "0") << "\n";
  out << "fontSize=" << g_fontSize << "\n";
  out << "fontPath=" << app.savedFontPath << "\n";
  out << "sidebarVisible=" << (app.sidebarVisible ? "1" : "0") << "\n";
  out << "gridView=" << (app.gridView ? "1" : "0") << "\n";
  out << "followSymlinks=" << (app.fm.followSymlinks() ? "1" : "0") << "\n";
  out << "previewVisible=" << (app.previewVisible ? "1" : "0") << "\n";
  out << "previewWidth=" << app.previewWidth << "\n";
  out << "sortField=" << static_cast<int>(app.fm.sortField()) << "\n";
  out << "sortDir=" << (app.fm.sortAscending() ? "0" : "1") << "\n";
  if (!app.fm.saveHistory())
  {
    return;
  }
  for (const auto& s : app.sections)
  {
    out << "collapsed_" << s.key << "=" << (s.collapsed ? "1" : "0") << "\n";
    if (s.key == "bookmarks")
    {
      for (const auto& bm : s.items)
      {
        out << "bookmark=" << bm.path << "\n";
      }
    }
  }
}

/**
 * @brief Pushes the current widget theme into the oui-blendish global theme.
 */
static void applyTheme()
{
  BNDwidgetTheme w = makeWidgetTheme();
  BNDtheme t{};
  t.backgroundColor = nvgRGBf(0.2f, 0.2f, 0.2f);
  t.regularTheme = w;
  t.toolTheme = w;
  t.radioTheme = w;
  t.textFieldTheme = w;
  t.optionTheme = w;
  t.choiceTheme = w;
  t.numberFieldTheme = w;
  t.sliderTheme = w;
  t.scrollBarTheme = w;
  t.tooltipTheme = w;
  t.menuTheme = w;
  t.menuItemTheme = w;
  bndSetTheme(t);
}

/**
 * @brief Builds the initial sidebar sections (Places and Bookmarks).
 * @return Vector of Section objects; empty sections are removed.
 */
static std::vector<Section> buildSections()
{
  const char* home = std::getenv("HOME");
  std::string h = (home != nullptr) ? std::string(home) : std::string("/");

  Section places;
  places.key = "places";
  places.title = "Places";
  places.items.push_back({"Root",      "/",               BND_ICON_DISK_DRIVE});
  places.items.push_back({"Home",      h,                BND_ICON_FILE_FOLDER});
  places.items.push_back({"Desktop",   h + "/Desktop",   BND_ICON_FILE_FOLDER});
  places.items.push_back({"Documents", h + "/Documents", BND_ICON_FILE_FOLDER});
  places.items.push_back({"Downloads", h + "/Downloads", BND_ICON_FILE_FOLDER});
  places.items.push_back({"Pictures",  h + "/Pictures",  BND_ICON_FILE_IMAGE});
  places.items.push_back({"Music",     h + "/Music",     BND_ICON_FILE_SOUND});
  places.items.push_back({"Videos",    h + "/Videos",    BND_ICON_FILE_MOVIE});
  std::string trashRoot = FileManager::trashRootDir();
  if (!trashRoot.empty())
  {
    places.items.push_back({"Trash", trashRoot + "/files", BND_ICON_FILE_BACKUP});
  }

  std::vector<Section> all;
  std::error_code ec;
  for (auto& sec : {places})
  {
    Section filtered;
    filtered.key = sec.key;
    filtered.title = sec.title;
    for (const auto& p : sec.items)
    {
      ec.clear();
      if (std::filesystem::is_directory(p.path, ec))
      {
        filtered.items.push_back(p);
      }
    }
    if (!filtered.items.empty())
    {
      all.push_back(filtered);
    }
  }
  Section bookmarks;
  bookmarks.key = "bookmarks";
  bookmarks.title = "Bookmarks";
  all.push_back(bookmarks);

  return all;
}

static std::string getMimeType(const std::string& path);
static std::string getDefaultAppId(const std::string& mimeType);
static bool launchById(const std::string& appId, const std::string& filePath);

/**
 * @brief Opens @p path in the user's preferred application.
 *
 * First attempts to resolve the default application via xdg-mime and
 * launch it directly. Falls back to xdg-open if that fails.
 *
 * @param path Absolute path of the file to open.
 */
static void openWithDefaultApp(const std::string& path)
{
  std::string mime = getMimeType(path);
  if (!mime.empty())
  {
    std::string defaultId = getDefaultAppId(mime);
    if (!defaultId.empty())
    {
      if (launchById(defaultId, path))
      {
        return;
      }
    }
  }

  pid_t pid = fork();
  if (pid == 0)
  {
    execlp("xdg-open", "xdg-open", path.c_str(), static_cast<char*>(nullptr));
    _exit(127);
  }
}

/**
 * @brief Executes @p path directly as a program.
 * @param path Absolute path of an executable file.
 */
static void runExecutable(const std::string& path)
{
  pid_t pid = fork();
  if (pid == 0)
  {
    execl(path.c_str(), path.c_str(), static_cast<char*>(nullptr));
    _exit(127);
  }
}

/**
 * @brief GLFW error callback; prints the error to stderr.
 * @param error       GLFW error code.
 * @param description Human-readable error message.
 */
static void errorCallback(int error, const char* description)
{
  std::cerr << "GLFW Error " << error << ": " << description << std::endl;
}

/**
 * @brief Removes the current selection (cursor..anchor) from @p t.
 * @param t Text input to edit.
 */
static void textInputDeleteSelection(TextInput& t)
{
  if (t.cursor == t.anchor)
  {
    return;
  }
  const size_t start = std::min(t.cursor, t.anchor);
  const size_t end = std::max(t.cursor, t.anchor);
  t.value.erase(start, end - start);
  t.cursor = start;
  t.anchor = start;
}

/**
 * @brief Deletes the character before the cursor in @p t (or the selection).
 * @param t Text input to edit.
 */
static void textInputBackspace(TextInput& t)
{
  if (t.cursor != t.anchor)
  {
    textInputDeleteSelection(t);
    return;
  }
  if (t.cursor == 0 || t.value.empty())
  {
    return;
  }
  t.value.erase(t.cursor - 1, 1);
  t.cursor--;
  t.anchor = t.cursor;
}

/**
 * @brief Deletes the character under the cursor in @p t (or the selection).
 * @param t Text input to edit.
 */
static void textInputDelete(TextInput& t)
{
  if (t.cursor != t.anchor)
  {
    textInputDeleteSelection(t);
    return;
  }
  if (t.cursor >= t.value.size())
  {
    return;
  }
  t.value.erase(t.cursor, 1);
}

/**
 * @brief Inserts a printable ASCII character into @p t at the cursor.
 * @param t         Text input to edit.
 * @param codepoint Unicode codepoint to insert (only 32..126 accepted).
 */
static void textInputInsert(TextInput& t, unsigned int codepoint)
{
  if (codepoint < 32 || codepoint > 126)
  {
    return;
  }
  if (t.cursor != t.anchor)
  {
    textInputDeleteSelection(t);
  }
  if (t.value.size() >= 255)
  {
    return;
  }
  t.value.insert(t.cursor, 1, static_cast<char>(codepoint));
  t.cursor++;
  t.anchor = t.cursor;
}

/**
 * @brief Moves the cursor left by one word. If the cursor is on whitespace,
 *        jumps to the first non-space character of the previous word. If the
 *        cursor is inside a word, jumps to the first non-space character of
 *        that word.
 * @param t               Text input to modify.
 * @param extendSelection True to keep the selection anchor fixed.
 */
static void textInputWordLeft(TextInput& t, bool extendSelection)
{
  if (!extendSelection && t.cursor != t.anchor)
  {
    t.cursor = std::min(t.cursor, t.anchor);
    t.anchor = t.cursor;
    return;
  }
  size_t c = t.cursor;
  const std::string& v = t.value;
  if (c == 0)
  {
    return;
  }
  if (v[c - 1] != ' ')
  {
    while (c > 0 && v[c - 1] != ' ') c--;
  }
  else
  {
    while (c > 0 && v[c - 1] == ' ') c--;
    while (c > 0 && v[c - 1] != ' ') c--;
  }
  t.cursor = c;
  if (!extendSelection)
  {
    t.anchor = c;
  }
}

/**
 * @brief Moves the cursor right by one word. If the cursor is on whitespace,
 *        jumps past the last non-space character of the next word. If the
 *        cursor is inside a word, jumps past the last non-space character of
 *        that word.
 * @param t               Text input to modify.
 * @param extendSelection True to keep the selection anchor fixed.
 */
static void textInputWordRight(TextInput& t, bool extendSelection)
{
  if (!extendSelection && t.cursor != t.anchor)
  {
    t.cursor = std::max(t.cursor, t.anchor);
    t.anchor = t.cursor;
    return;
  }
  size_t c = t.cursor;
  const std::string& v = t.value;
  if (c >= v.size())
  {
    return;
  }
  if (v[c] != ' ')
  {
    while (c < v.size() && v[c] != ' ') c++;
  }
  else
  {
    while (c < v.size() && v[c] == ' ') c++;
    while (c < v.size() && v[c] != ' ') c++;
  }
  t.cursor = c;
  if (!extendSelection)
  {
    t.anchor = c;
  }
}

/**
 * @brief Reads @p path into @p ed, splitting it into lines.
 * @param path File to read.
 * @param ed   Editor state to populate.
 * @return True on success.
 */
static bool loadEditorFile(const std::string& path, Editor& ed)
{
  std::ifstream in(path, std::ios::binary);
  if (!in)
  {
    return false;
  }
  ed.lines.clear();
  std::string line;
  while (std::getline(in, line))
  {
    if (!line.empty() && line.back() == '\r')
    {
      line.pop_back();
    }
    ed.lines.push_back(line);
  }
  if (ed.lines.empty())
  {
    ed.lines.push_back(std::string());
  }
  return true;
}

/**
 * @brief Writes the contents of @p ed back to @p path.
 * @param path Destination file.
 * @param ed   Editor state to persist.
 * @return True on success.
 */
static bool saveEditorFile(const std::string& path, const Editor& ed)
{
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out)
  {
    return false;
  }
  for (size_t i = 0; i < ed.lines.size(); i++)
  {
    out << ed.lines[i];
    if (i + 1 < ed.lines.size())
    {
      out << "\n";
    }
  }
  return out.good();
}

/**
 * @brief Scrolls @p ed so that the cursor line is inside the visible range.
 * @param ed Editor state to adjust.
 */
static void ensureEditorCursorVisible(Editor& ed)
{
  if (ed.visibleLines <= 0)
  {
    return;
  }
  if (ed.cursorLine < ed.scrollLine)
  {
    ed.scrollLine = ed.cursorLine;
  }
  else if (ed.cursorLine >= ed.scrollLine + ed.visibleLines)
  {
    ed.scrollLine = ed.cursorLine - ed.visibleLines + 1;
  }
}

/**
 * @brief Handles a single key press while the text editor overlay is open.
 * @param app Application state.
 * @param key GLFW key code.
 * @param mods Modifier flags.
 */
static void handleEditorKey(AppState& app, int key, int mods)
{
  Editor& ed = app.editor;
  if (ed.lines.empty())
  {
    ed.lines.push_back(std::string());
  }
  if (ed.cursorLine < 0)
  {
    ed.cursorLine = 0;
  }
  if (ed.cursorLine >= static_cast<int>(ed.lines.size()))
  {
    ed.cursorLine = static_cast<int>(ed.lines.size()) - 1;
  }
  std::string& line = ed.lines[static_cast<size_t>(ed.cursorLine)];
  if (ed.cursorCol < 0)
  {
    ed.cursorCol = 0;
  }
  if (ed.cursorCol > static_cast<int>(line.size()))
  {
    ed.cursorCol = static_cast<int>(line.size());
  }

  if ((mods & GLFW_MOD_CONTROL) && key == GLFW_KEY_S)
  {
    if (saveEditorFile(ed.path, ed))
    {
      ed.dirty = false;
      app.toast.show("Saved");
    }
    else
    {
      app.modal.openInfo("Error", "Could not save file.");
    }
    return;
  }
  if ((mods & GLFW_MOD_CONTROL) && key == GLFW_KEY_V)
  {
    const char* clip = (app.window != nullptr)
      ? glfwGetClipboardString(app.window) : nullptr;
    if (clip == nullptr || clip[0] == '\0')
    {
      return;
    }
    std::string raw(clip);
    std::string normalized;
    normalized.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); i++)
    {
      if (raw[i] == '\r')
      {
        if (i + 1 < raw.size() && raw[i + 1] == '\n')
        {
          continue;
        }
        normalized.push_back('\n');
      }
      else
      {
        normalized.push_back(raw[i]);
      }
    }
    std::vector<std::string> parts;
    size_t partStart = 0;
    while (true)
    {
      size_t nl = normalized.find('\n', partStart);
      if (nl == std::string::npos)
      {
        parts.push_back(normalized.substr(partStart));
        break;
      }
      parts.push_back(normalized.substr(partStart, nl - partStart));
      partStart = nl + 1;
    }
    const std::string prefix = line.substr(0, static_cast<size_t>(ed.cursorCol));
    const std::string suffix = line.substr(static_cast<size_t>(ed.cursorCol));
    if (parts.size() == 1)
    {
      line = prefix + parts[0] + suffix;
      ed.cursorCol += static_cast<int>(parts[0].size());
    }
    else
    {
      ed.lines[static_cast<size_t>(ed.cursorLine)] = prefix + parts[0];
      for (size_t i = 1; i + 1 < parts.size(); i++)
      {
        ed.lines.insert(ed.lines.begin() + ed.cursorLine + static_cast<long>(i),
                        parts[i]);
      }
      const std::string& lastPart = parts.back();
      ed.lines.insert(
        ed.lines.begin() + ed.cursorLine + static_cast<long>(parts.size() - 1),
        lastPart + suffix);
      ed.cursorLine += static_cast<int>(parts.size()) - 1;
      ed.cursorCol = static_cast<int>(lastPart.size());
    }
    ed.dirty = true;
    ensureEditorCursorVisible(ed);
    return;
  }
  if (key == GLFW_KEY_ESCAPE)
  {
    if (ed.dirty)
    {
      app.modal.openConfirm("Unsaved Changes", "Save before closing?");
      app.pendingConfirm = PendingConfirm::EditorClose;
    }
    else
    {
      ed.active = false;
      ed.lines.clear();
      ed.path.clear();
    }
    return;
  }
  if (key == GLFW_KEY_BACKSPACE)
  {
    if (ed.cursorCol > 0)
    {
      line.erase(line.begin() + (ed.cursorCol - 1));
      ed.cursorCol--;
      ed.dirty = true;
    }
    else if (ed.cursorLine > 0)
    {
      int prevLen = static_cast<int>(ed.lines[ed.cursorLine - 1].size());
      ed.lines[ed.cursorLine - 1] += line;
      ed.lines.erase(ed.lines.begin() + ed.cursorLine);
      ed.cursorLine--;
      ed.cursorCol = prevLen;
      ed.dirty = true;
    }
    ensureEditorCursorVisible(ed);
    return;
  }
  if (key == GLFW_KEY_DELETE)
  {
    if (ed.cursorCol < static_cast<int>(line.size()))
    {
      line.erase(line.begin() + ed.cursorCol);
      ed.dirty = true;
    }
    else if (ed.cursorLine + 1 < static_cast<int>(ed.lines.size()))
    {
      line += ed.lines[ed.cursorLine + 1];
      ed.lines.erase(ed.lines.begin() + (ed.cursorLine + 1));
      ed.dirty = true;
    }
    return;
  }
  if (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER)
  {
    std::string rest = line.substr(static_cast<size_t>(ed.cursorCol));
    line = line.substr(0, static_cast<size_t>(ed.cursorCol));
    ed.lines.insert(ed.lines.begin() + (ed.cursorLine + 1), rest);
    ed.cursorLine++;
    ed.cursorCol = 0;
    ed.dirty = true;
    ensureEditorCursorVisible(ed);
    return;
  }
  if (key == GLFW_KEY_TAB)
  {
    line.insert(line.begin() + ed.cursorCol, ' ');
    line.insert(line.begin() + ed.cursorCol + 1, ' ');
    ed.cursorCol += 2;
    ed.dirty = true;
    return;
  }
  if (key == GLFW_KEY_LEFT)
  {
    if (ed.cursorCol > 0)
    {
      ed.cursorCol--;
    }
    else if (ed.cursorLine > 0)
    {
      ed.cursorLine--;
      ed.cursorCol = static_cast<int>(ed.lines[static_cast<size_t>(ed.cursorLine)].size());
    }
    ensureEditorCursorVisible(ed);
    return;
  }
  if (key == GLFW_KEY_RIGHT)
  {
    if (ed.cursorCol < static_cast<int>(line.size()))
    {
      ed.cursorCol++;
    }
    else if (ed.cursorLine + 1 < static_cast<int>(ed.lines.size()))
    {
      ed.cursorLine++;
      ed.cursorCol = 0;
    }
    ensureEditorCursorVisible(ed);
    return;
  }
  if (key == GLFW_KEY_UP)
  {
    if (ed.cursorLine > 0)
    {
      ed.cursorLine--;
      int len = static_cast<int>(ed.lines[static_cast<size_t>(ed.cursorLine)].size());
      if (ed.cursorCol > len)
      {
        ed.cursorCol = len;
      }
    }
    ensureEditorCursorVisible(ed);
    return;
  }
  if (key == GLFW_KEY_DOWN)
  {
    if (ed.cursorLine + 1 < static_cast<int>(ed.lines.size()))
    {
      ed.cursorLine++;
      int len = static_cast<int>(ed.lines[static_cast<size_t>(ed.cursorLine)].size());
      if (ed.cursorCol > len)
      {
        ed.cursorCol = len;
      }
    }
    ensureEditorCursorVisible(ed);
    return;
  }
  if (key == GLFW_KEY_HOME)
  {
    ed.cursorCol = 0;
    return;
  }
  if (key == GLFW_KEY_END)
  {
    ed.cursorCol = static_cast<int>(line.size());
    return;
  }
  if (key == GLFW_KEY_PAGE_UP)
  {
    ed.cursorLine -= ed.visibleLines;
    if (ed.cursorLine < 0)
    {
      ed.cursorLine = 0;
    }
    int len = static_cast<int>(ed.lines[static_cast<size_t>(ed.cursorLine)].size());
    if (ed.cursorCol > len)
    {
      ed.cursorCol = len;
    }
    ensureEditorCursorVisible(ed);
    return;
  }
  if (key == GLFW_KEY_PAGE_DOWN)
  {
    ed.cursorLine += ed.visibleLines;
    if (ed.cursorLine >= static_cast<int>(ed.lines.size()))
    {
      ed.cursorLine = static_cast<int>(ed.lines.size()) - 1;
    }
    int len = static_cast<int>(ed.lines[static_cast<size_t>(ed.cursorLine)].size());
    if (ed.cursorCol > len)
    {
      ed.cursorCol = len;
    }
    ensureEditorCursorVisible(ed);
    return;
  }
}

/**
 * @brief GLFW key callback; translates keys into pending actions.
 * @param window   GLFW window handle.
 * @param key      GLFW key code.
 * @param scancode Platform-specific scancode (unused).
 * @param action   GLFW_PRESS, GLFW_RELEASE, or GLFW_REPEAT.
 * @param mods     Modifier flags.
 */
static std::vector<int> getFilteredOpenWithIndices(const Modal& modal);

static void keyCallback(GLFWwindow* window, int key, int scancode, int action, int mods)
{
  (void)scancode;
  AppState* app = static_cast<AppState*>(glfwGetWindowUserPointer(window));
  bool modalActive = (app != nullptr) && app->modal.active;
  bool inputActive = (app != nullptr) && app->textInput.active;
  bool editorActive = (app != nullptr) && app->editor.active;
  if (editorActive && !modalActive)
  {
    if (action != GLFW_PRESS && action != GLFW_REPEAT)
    {
      return;
    }
    handleEditorKey(*app, key, mods);
    return;
  }
  if (key == GLFW_KEY_ESCAPE && action == GLFW_PRESS && app != nullptr &&
      app->menuKind != MenuKind::None)
  {
    app->menuKind = MenuKind::None;
    return;
  }
  if (key == GLFW_KEY_ESCAPE && action == GLFW_PRESS)
  {
    if (inputActive)
    {
      if (app->pendingInput == PendingInput::Filter)
      {
        app->fm.setFilter("");
        app->pendingInput = PendingInput::None;
        app->selectedIndices.clear();
        app->selectedIndex = -1;
        app->selectionAnchor = -1;
        app->scrollOffset = 0.0f;
      }
      app->textInput.close();
      return;
    }
    if (modalActive)
    {
      app->modal.close();
      app->pendingConfirm = PendingConfirm::None;
      return;
    }
    return;
  }
  if (inputActive)
  {
    if (action != GLFW_PRESS && action != GLFW_REPEAT)
    {
      return;
    }
    if ((mods & GLFW_MOD_CONTROL) && key == GLFW_KEY_V)
    {
      const char* clip = glfwGetClipboardString(window);
      if (clip != nullptr)
      {
        for (const char* cp = clip; *cp != '\0'; cp++)
        {
          textInputInsert(app->textInput,
                          static_cast<unsigned int>(static_cast<unsigned char>(*cp)));
        }
      }
    }
    else if ((mods & GLFW_MOD_CONTROL) && key == GLFW_KEY_C)
    {
      const size_t start = std::min(app->textInput.cursor, app->textInput.anchor);
      const size_t end = std::max(app->textInput.cursor, app->textInput.anchor);
      if (start < end)
      {
        std::string selected = app->textInput.value.substr(start, end - start);
        glfwSetClipboardString(window, selected.c_str());
      }
    }
    else if ((mods & GLFW_MOD_CONTROL) && key == GLFW_KEY_X)
    {
      const size_t start = std::min(app->textInput.cursor, app->textInput.anchor);
      const size_t end = std::max(app->textInput.cursor, app->textInput.anchor);
      if (start < end)
      {
        std::string selected = app->textInput.value.substr(start, end - start);
        glfwSetClipboardString(window, selected.c_str());
        textInputDeleteSelection(app->textInput);
      }
    }
    else if ((mods & GLFW_MOD_CONTROL) && (mods & GLFW_MOD_SHIFT) && key == GLFW_KEY_A)
    {
      const std::string& v = app->textInput.value;
      size_t dot = v.find_last_of('.');
      size_t end = (dot == std::string::npos || dot == 0) ? v.size() : dot;
      app->textInput.anchor = 0;
      app->textInput.cursor = end;
    }
    else if ((mods & GLFW_MOD_CONTROL) && key == GLFW_KEY_A)
    {
      app->textInput.anchor = 0;
      app->textInput.cursor = app->textInput.value.size();
    }
    else if (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER)
    {
      app->textInput.result = TextInputResult::Ok;
      app->textInput.active = false;
    }
    else if (key == GLFW_KEY_BACKSPACE) textInputBackspace(app->textInput);
    else if (key == GLFW_KEY_DELETE)    textInputDelete(app->textInput);
    else if (key == GLFW_KEY_LEFT)
    {
      if (mods & GLFW_MOD_CONTROL)
      {
        textInputWordLeft(app->textInput, (mods & GLFW_MOD_SHIFT) != 0);
      }
      else if (mods & GLFW_MOD_SHIFT)
      {
        if (app->textInput.cursor > 0)
        {
          app->textInput.cursor--;
        }
      }
      else if (app->textInput.cursor != app->textInput.anchor)
      {
        app->textInput.cursor = std::min(app->textInput.cursor, app->textInput.anchor);
        app->textInput.anchor = app->textInput.cursor;
      }
      else if (app->textInput.cursor > 0)
      {
        app->textInput.cursor--;
        app->textInput.anchor = app->textInput.cursor;
      }
    }
    else if (key == GLFW_KEY_RIGHT)
    {
      if (mods & GLFW_MOD_CONTROL)
      {
        textInputWordRight(app->textInput, (mods & GLFW_MOD_SHIFT) != 0);
      }
      else if (mods & GLFW_MOD_SHIFT)
      {
        if (app->textInput.cursor < app->textInput.value.size())
        {
          app->textInput.cursor++;
        }
      }
      else if (app->textInput.cursor != app->textInput.anchor)
      {
        app->textInput.cursor = std::max(app->textInput.cursor, app->textInput.anchor);
        app->textInput.anchor = app->textInput.cursor;
      }
      else if (app->textInput.cursor < app->textInput.value.size())
      {
        app->textInput.cursor++;
        app->textInput.anchor = app->textInput.cursor;
      }
    }
    else if (key == GLFW_KEY_HOME)
    {
      if (mods & GLFW_MOD_SHIFT)
      {
        app->textInput.cursor = 0;
      }
      else
      {
        app->textInput.cursor = 0;
        app->textInput.anchor = 0;
      }
    }
    else if (key == GLFW_KEY_END)
    {
      if (mods & GLFW_MOD_SHIFT)
      {
        app->textInput.cursor = app->textInput.value.size();
      }
      else
      {
        app->textInput.cursor = app->textInput.value.size();
        app->textInput.anchor = app->textInput.cursor;
      }
    }
    if (app->pendingInput == PendingInput::Filter)
    {
      app->fm.setFilter(app->textInput.value);
      app->selectedIndices.clear();
      app->selectedIndex = -1;
      app->selectionAnchor = -1;
      app->scrollOffset = 0.0f;
    }
    return;
  }
  if (modalActive)
  {
    if (action != GLFW_PRESS && action != GLFW_REPEAT)
    {
      return;
    }
    if (app->modal.type == ModalType::Confirm)
    {
      if (key == GLFW_KEY_TAB || key == GLFW_KEY_LEFT || key == GLFW_KEY_RIGHT)
      {
        if (app->modal.focus < 0)
        {
          app->modal.focus = 0;
        }
        else
        {
          app->modal.focus = (app->modal.focus == 0) ? 1 : 0;
        }
      }
      else if (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER)
      {
        if (app->modal.focus >= 0)
        {
          app->modal.result = (app->modal.focus == 0) ? ModalResult::No : ModalResult::Yes;
          app->modal.active = false;
        }
      }
    }
    else if (app->modal.type == ModalType::Info || app->modal.type == ModalType::Settings)
    {
      if (app->modal.type == ModalType::Settings && app->modal.settingsDropdown == 0)
      {
        if (key == GLFW_KEY_ESCAPE)
        {
          app->modal.settingsDropdown = -1;
          return;
        }
        if (key == GLFW_KEY_BACKSPACE)
        {
          if (!app->modal.settingsFilter.empty())
          {
            app->modal.settingsFilter.pop_back();
            app->modal.settingsScroll = 0.0f;
            std::string filter = app->modal.settingsFilter;
            std::transform(filter.begin(), filter.end(), filter.begin(), ::tolower);
            int firstMatch = -1;
            for (size_t i = 0; i < app->modal.availFonts.size(); i++)
            {
              std::string name = app->modal.availFonts[i];
              if (name != "Default (Embedded)")
              {
                name = std::filesystem::path(name).filename().string();
              }
              std::string lowerName = name;
              std::transform(lowerName.begin(), lowerName.end(), lowerName.begin(), ::tolower);
              if (filter.empty() || lowerName.find(filter) != std::string::npos)
              {
                firstMatch = static_cast<int>(i);
                break;
              }
            }
            app->modal.settingsSelectedItem = firstMatch;
          }
          return;
        }
        if (key == GLFW_KEY_UP || key == GLFW_KEY_DOWN)
        {
          std::vector<int> filtered;
          std::string filter = app->modal.settingsFilter;
          std::transform(filter.begin(), filter.end(), filter.begin(), ::tolower);
          for (size_t i = 0; i < app->modal.availFonts.size(); i++)
          {
            std::string name = app->modal.availFonts[i];
            if (name != "Default (Embedded)")
            {
              name = std::filesystem::path(name).filename().string();
            }
            std::string lowerName = name;
            std::transform(lowerName.begin(), lowerName.end(), lowerName.begin(), ::tolower);
            if (filter.empty() || lowerName.find(filter) != std::string::npos)
            {
              filtered.push_back(static_cast<int>(i));
            }
          }
          if (!filtered.empty())
          {
            int currentPos = -1;
            for (size_t i = 0; i < filtered.size(); i++)
            {
              if (filtered[i] == app->modal.settingsSelectedItem)
              {
                currentPos = static_cast<int>(i);
                break;
              }
            }
            if (key == GLFW_KEY_UP)
            {
              if (currentPos > 0) app->modal.settingsSelectedItem = filtered[currentPos - 1];
              else if (currentPos == -1) app->modal.settingsSelectedItem = filtered.back();
            }
            else if (key == GLFW_KEY_DOWN)
            {
              if (currentPos >= 0 && currentPos < static_cast<int>(filtered.size()) - 1) app->modal.settingsSelectedItem = filtered[currentPos + 1];
              else if (currentPos == -1) app->modal.settingsSelectedItem = filtered.front();
            }
            if (app->modal.settingsSelectedItem >= 0)
            {
              int newPos = -1;
              for (size_t i = 0; i < filtered.size(); i++)
              {
                if (filtered[i] == app->modal.settingsSelectedItem)
                {
                  newPos = static_cast<int>(i);
                  break;
                }
              }
              if (newPos >= 0)
              {
                float itemH = 24.0f;
                int maxItems = 8;
                float listH = std::min(static_cast<float>(filtered.size()), static_cast<float>(maxItems)) * itemH;
                float maxScroll = static_cast<float>(filtered.size()) * itemH - listH;
                if (maxScroll < 0.0f) maxScroll = 0.0f;
                float itemY = newPos * itemH;
                if (itemY < app->modal.settingsScroll) app->modal.settingsScroll = itemY;
                else if (itemY + itemH > app->modal.settingsScroll + listH) app->modal.settingsScroll = itemY + itemH - listH;
                if (app->modal.settingsScroll < 0.0f) app->modal.settingsScroll = 0.0f;
                if (app->modal.settingsScroll > maxScroll) app->modal.settingsScroll = maxScroll;
              }
            }
          }
          return;
        }
        if (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER)
        {
          if (app->modal.settingsSelectedItem >= 0)
          {
            app->modal.fontIdx = static_cast<size_t>(app->modal.settingsSelectedItem);
            app->modal.applyFontPending = true;
          }
          app->modal.settingsDropdown = -1;
          return;
        }
        return;
      }
      if (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER)
      {
        app->modal.result = ModalResult::Ok;
        app->modal.active = false;
      }
    }
    else if (app->modal.type == ModalType::Properties)
    {
      if (key == GLFW_KEY_TAB || key == GLFW_KEY_LEFT || key == GLFW_KEY_RIGHT)
      {
        app->modal.focus = (app->modal.focus == 0) ? 1 : 0;
      }
      else if (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER)
      {
        app->modal.result = (app->modal.focus == 0) ? ModalResult::No : ModalResult::Ok;
        app->modal.active = false;
      }
    }
    else if (app->modal.type == ModalType::OpenWith)
    {
      if (key == GLFW_KEY_TAB)
      {
        if ((mods & GLFW_MOD_SHIFT) != 0)
        {
          if (app->modal.focus <= 0) app->modal.focus = 2;
          else app->modal.focus--;
        }
        else
        {
          if (app->modal.focus >= 2) app->modal.focus = 0;
          else app->modal.focus++;
        }
        return;
      }
      std::vector<int> filtered = getFilteredOpenWithIndices(app->modal);
      const int count = static_cast<int>(filtered.size());
      if (count > 0)
      {
        int selPos = -1;
        for (int i = 0; i < count; i++)
        {
          if (filtered[i] == app->modal.openWithSelected)
          {
            selPos = i;
            break;
          }
        }
        if (key == GLFW_KEY_UP)
        {
          if (selPos > 0) selPos--;
          else if (selPos == -1) selPos = 0;
          app->modal.openWithSelected = filtered[selPos];
          app->modal.openWithScrollToSelected = true;
        }
        else if (key == GLFW_KEY_DOWN)
        {
          if (selPos >= 0 && selPos + 1 < count) selPos++;
          else if (selPos == -1) selPos = 0;
          app->modal.openWithSelected = filtered[selPos];
          app->modal.openWithScrollToSelected = true;
        }
        else if (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER)
        {
          if (app->modal.focus == 0)
          {
            app->modal.result = ModalResult::No;
            app->modal.active = false;
          }
          else if (app->modal.openWithSelected >= 0)
          {
            app->modal.result = ModalResult::Pick;
            app->modal.active = false;
          }
        }
      }
      if (key == GLFW_KEY_BACKSPACE)
      {
        if (app->modal.focus == 2 && !app->modal.openWithFilter.empty())
        {
          app->modal.openWithFilter.pop_back();
          filtered = getFilteredOpenWithIndices(app->modal);
          app->modal.openWithSelected = filtered.empty() ? -1 : filtered[0];
          app->modal.openWithScroll = 0;
        }
      }
    }
    return;
  }
  if (action != GLFW_PRESS && action != GLFW_REPEAT)
  {
    return;
  }
  if ((mods & GLFW_MOD_CONTROL) && key == GLFW_KEY_H)
  {
    g_toggleHidden = true;
  }

  if ((mods & GLFW_MOD_CONTROL) && (mods & GLFW_MOD_SHIFT) && key == GLFW_KEY_N)
  {
    g_newFolder = true;
  }
  else if ((mods & GLFW_MOD_CONTROL) && key == GLFW_KEY_N)
  {
    g_newFile = true;
  }

  if ((mods & GLFW_MOD_CONTROL) && key == GLFW_KEY_C) g_copy = true;
  if ((mods & GLFW_MOD_CONTROL) && key == GLFW_KEY_X) g_cut = true;
  if ((mods & GLFW_MOD_CONTROL) && key == GLFW_KEY_V) g_paste = true;
  if ((mods & GLFW_MOD_CONTROL) && key == GLFW_KEY_A) g_selectAll = true;

  if (key == GLFW_KEY_UP)    g_navUp = true;
  if (key == GLFW_KEY_DOWN)  g_navDown = true;
  if (key == GLFW_KEY_ENTER) g_navEnter = true;
  if (key == GLFW_KEY_BACKSPACE) g_navBack = true;
  if (key == GLFW_KEY_F2) g_rename = true;
  if (key == GLFW_KEY_DELETE)
  {
    if ((mods & GLFW_MOD_SHIFT) != 0)
    {
      g_forceDelete = true;
    }
    else
    {
      g_delete = true;
    }
  }
  if (key == GLFW_KEY_F5) g_refresh = true;
  if (key == GLFW_KEY_F3) g_togglePreview = true;

  if ((mods & GLFW_MOD_CONTROL) && key == GLFW_KEY_L) g_gotoPath = true;
  if ((mods & GLFW_MOD_CONTROL) && key == GLFW_KEY_F) g_filter = true;
  if ((mods & GLFW_MOD_CONTROL) && key == GLFW_KEY_B) g_toggleSidebar = true;
  if (key == GLFW_KEY_F9) g_toggleSidebar = true;
  if ((mods & GLFW_MOD_CONTROL) && key == GLFW_KEY_T) g_newTab = true;
  if ((mods & GLFW_MOD_CONTROL) && key == GLFW_KEY_W) g_closeTab = true;
  if ((mods & GLFW_MOD_CONTROL) && (mods & GLFW_MOD_SHIFT) && key == GLFW_KEY_TAB) g_prevTab = true;
  else if ((mods & GLFW_MOD_CONTROL) && key == GLFW_KEY_TAB) g_nextTab = true;
}

/**
 * @brief GLFW character callback; inserts a printable character into the active input.
 * @param window    GLFW window handle.
 * @param codepoint Unicode codepoint entered by the user.
 */
static void charCallback(GLFWwindow* window, unsigned int codepoint)
{
  AppState* app = static_cast<AppState*>(glfwGetWindowUserPointer(window));
  if (app == nullptr)
  {
    return;
  }
  if (app->modal.active && app->modal.type == ModalType::Settings && app->modal.settingsDropdown == 0)
  {
    if (codepoint >= 32 && codepoint <= 126)
    {
      app->modal.settingsFilter += static_cast<char>(codepoint);
      app->modal.settingsScroll = 0.0f;
      std::string filter = app->modal.settingsFilter;
      std::transform(filter.begin(), filter.end(), filter.begin(), ::tolower);
      int firstMatch = -1;
      for (size_t i = 0; i < app->modal.availFonts.size(); i++)
      {
        std::string name = app->modal.availFonts[i];
        if (name != "Default (Embedded)")
        {
          name = std::filesystem::path(name).filename().string();
        }
        std::string lowerName = name;
        std::transform(lowerName.begin(), lowerName.end(), lowerName.begin(), ::tolower);
        if (lowerName.find(filter) != std::string::npos)
        {
          firstMatch = static_cast<int>(i);
          break;
        }
      }
      app->modal.settingsSelectedItem = firstMatch;
    }
    return;
  }
  if (app->modal.active && app->modal.type == ModalType::OpenWith)
  {
    app->modal.focus = 2;
    if (codepoint >= 32 && codepoint <= 126)
    {
      app->modal.openWithFilter += static_cast<char>(codepoint);
      std::vector<int> filtered = getFilteredOpenWithIndices(app->modal);
      app->modal.openWithSelected = filtered.empty() ? -1 : filtered[0];
      app->modal.openWithScroll = 0;
    }
    return;
  }
  if (app->editor.active)
  {
    if (codepoint >= 32 && codepoint <= 126)
    {
      Editor& ed = app->editor;
      if (ed.lines.empty())
      {
        ed.lines.push_back(std::string());
      }
      if (ed.cursorLine < 0)
      {
        ed.cursorLine = 0;
      }
      if (ed.cursorLine >= static_cast<int>(ed.lines.size()))
      {
        ed.cursorLine = static_cast<int>(ed.lines.size()) - 1;
      }
      std::string& line = ed.lines[static_cast<size_t>(ed.cursorLine)];
      if (ed.cursorCol < 0)
      {
        ed.cursorCol = 0;
      }
      if (ed.cursorCol > static_cast<int>(line.size()))
      {
        ed.cursorCol = static_cast<int>(line.size());
      }
      line.insert(line.begin() + ed.cursorCol, static_cast<char>(codepoint));
      ed.cursorCol++;
      ed.dirty = true;
    }
    return;
  }
  if (!app->textInput.active)
  {
    return;
  }
  textInputInsert(app->textInput, codepoint);
  if (app->pendingInput == PendingInput::Filter)
  {
    app->fm.setFilter(app->textInput.value);
    app->selectedIndices.clear();
    app->selectedIndex = -1;
    app->selectionAnchor = -1;
    app->scrollOffset = 0.0f;
  }
}

/**
 * @brief GLFW cursor-position callback; caches the latest mouse position.
 * @param window GLFW window handle.
 * @param x      Cursor X in window coordinates.
 * @param y      Cursor Y in window coordinates.
 */
static void cursorPosCallback(GLFWwindow* window, double x, double y)
{
  (void)window;
  g_mouseX = static_cast<float>(x);
  g_mouseY = static_cast<float>(y);
}

/**
 * @brief GLFW mouse-button callback; records clicks for the current frame.
 * @param window GLFW window handle.
 * @param button Mouse button identifier.
 * @param action GLFW_PRESS or GLFW_RELEASE.
 * @param mods   Modifier flags.
 */
static void mouseButtonCallback(GLFWwindow* window, int button, int action, int mods)
{
  (void)window;
  if (button == GLFW_MOUSE_BUTTON_LEFT)
  {
    if (action == GLFW_PRESS)
    {
      g_mouseClicked = true;
      g_mouseDown = true;
      g_mouseMods = mods;
    }
    else if (action == GLFW_RELEASE)
    {
      g_mouseDown = false;
      g_mouseReleased = true;
    }
  }
  else if (button == GLFW_MOUSE_BUTTON_RIGHT && action == GLFW_PRESS)
  {
    g_rightClicked = true;
  }
}

/**
 * @brief GLFW scroll callback; accumulates scroll input for the current frame.
 * @param window GLFW window handle.
 * @param x      Horizontal scroll delta.
 * @param y      Vertical scroll delta.
 */
static void scrollCallback(GLFWwindow* window, double x, double y)
{
  (void)x;
  AppState* app = static_cast<AppState*>(glfwGetWindowUserPointer(window));
  if (app != nullptr && app->modal.active && app->modal.type == ModalType::Settings)
  {
    if (app->modal.settingsDropdown == 0)
    {
      std::vector<int> filtered;
      std::string filter = app->modal.settingsFilter;
      std::transform(filter.begin(), filter.end(), filter.begin(), ::tolower);
      for (size_t i = 0; i < app->modal.availFonts.size(); i++)
      {
        std::string name = app->modal.availFonts[i];
        if (name != "Default (Embedded)")
        {
          name = std::filesystem::path(name).filename().string();
        }
        std::string lowerName = name;
        std::transform(lowerName.begin(), lowerName.end(), lowerName.begin(), ::tolower);
        if (filter.empty() || lowerName.find(filter) != std::string::npos)
        {
          filtered.push_back(static_cast<int>(i));
        }
      }
      app->modal.settingsScroll -= static_cast<float>(y) * 40.0f;
      if (app->modal.settingsScroll < 0.0f)
      {
        app->modal.settingsScroll = 0.0f;
      }
      float itemH = 24.0f;
      int maxItems = 8;
      float listH = std::min(static_cast<float>(filtered.size()), static_cast<float>(maxItems)) * itemH;
      float maxScroll = static_cast<float>(filtered.size()) * itemH - listH;
      if (maxScroll < 0.0f)
      {
        maxScroll = 0.0f;
      }
      if (app->modal.settingsScroll > maxScroll)
      {
        app->modal.settingsScroll = maxScroll;
      }
    }
    return;
  }
  if (app != nullptr && app->modal.active && app->modal.type == ModalType::OpenWith)
  {
    int winW = 0;
    int winH = 0;
    glfwGetWindowSize(window, &winW, &winH);
    const float w = static_cast<float>(winW);
    const float h = static_cast<float>(winH);
    const float owW = 480.0f;
    const float owH = 420.0f;
    const float owX = (w - owW) * 0.5f;
    const float owY = (h - owH) * 0.5f;
    const float listTop = owY + 48.0f;
    const float listH = owH - 48.0f - 56.0f;

    if (g_mouseX >= owX + 8.0f && g_mouseX <= owX + owW - 8.0f &&
        g_mouseY >= listTop && g_mouseY <= listTop + listH)
    {
      app->modal.openWithScroll -= static_cast<int>(y);
      if (app->modal.openWithScroll < 0)
      {
        app->modal.openWithScroll = 0;
      }
      app->modal.openWithScrollToSelected = false;
    }
    return;
  }
  if (app != nullptr && (app->modal.active || app->textInput.active))
  {
    return;
  }
  if (app != nullptr && app->editor.active)
  {
    app->editor.scrollLine -= static_cast<int>(y);
    if (app->editor.scrollLine < 0)
    {
      app->editor.scrollLine = 0;
    }
    int maxScroll = static_cast<int>(app->editor.lines.size()) - app->editor.visibleLines;
    if (maxScroll < 0)
    {
      maxScroll = 0;
    }
    if (app->editor.scrollLine > maxScroll)
    {
      app->editor.scrollLine = maxScroll;
    }
    return;
  }
  if (g_mouseY < kTabBarHeight)
  {
    if (app != nullptr)
    {
      app->tabScrollOffset -= static_cast<float>(y) * 40.0f;
      if (app->tabScrollOffset < 0.0f)
      {
        app->tabScrollOffset = 0.0f;
      }
    }
    return;
  }
  g_scrollY += static_cast<float>(y);
}

/**
 * @brief GLFW window-close callback; asks before discarding unsaved editor changes.
 * @param window GLFW window handle.
 */
static void windowCloseCallback(GLFWwindow* window)
{
  AppState* app = static_cast<AppState*>(glfwGetWindowUserPointer(window));
  if (app == nullptr)
  {
    return;
  }
  if (app->modal.active || app->textInput.active)
  {
    glfwSetWindowShouldClose(window, GLFW_FALSE);
    return;
  }
  if (app->editor.active && app->editor.dirty)
  {
    glfwSetWindowShouldClose(window, GLFW_FALSE);
    app->modal.openConfirm("Unsaved Changes", "Save before closing?");
    app->pendingConfirm = PendingConfirm::WindowClose;
  }
}

/**
 * @brief Parses a .desktop file and extracts its Name= and Exec= entries.
 *
 * Only entries inside the [Desktop Entry] group are considered. Entries
 * with NoDisplay=true or Hidden=true are rejected. Field codes (%f, %F,
 * %u, %U, %i, %c, %k, %%) are stripped from Exec=.
 *
 * @param path   Absolute path of the .desktop file.
 * @param pName  Output: human-readable application name.
 * @param pExec  Output: exec command with field codes removed.
 * @return True when the file yielded a usable (name, exec) pair.
 */
static bool parseDesktopFile(const std::string& path,
                             std::string& pName,
                             std::string& pExec,
                             std::string& outMime)
{
  std::ifstream in(path);
  if (!in)
  {
    return false;
  }
  pName.clear();
  pExec.clear();
  outMime.clear();
  bool inGroup = false;
  bool noDisplay = false;
  bool hidden = false;
  std::string line;
  while (std::getline(in, line))
  {
    if (!line.empty() && line.back() == '\r')
    {
      line.pop_back();
    }
    if (line.size() >= 2 && line[0] == '[' && line.back() == ']')
    {
      inGroup = (line == "[Desktop Entry]");
      continue;
    }
    if (!inGroup)
    {
      continue;
    }
    size_t eq = line.find('=');
    if (eq == std::string::npos)
    {
      continue;
    }
    std::string key = line.substr(0, eq);
    std::string val = line.substr(eq + 1);
    if (key == "Name" && pName.empty())
    {
      pName = val;
    }
    else if (key == "Exec" && pExec.empty())
    {
      pExec = val;
    }
    else if (key == "MimeType")
    {
      outMime = val;
    }
    else if (key == "NoDisplay" && val == "true")
    {
      noDisplay = true;
    }
    else if (key == "Hidden" && val == "true")
    {
      hidden = true;
    }
  }
  if (noDisplay || hidden || pName.empty() || pExec.empty())
  {
    return false;
  }

  std::string cleaned;
  cleaned.reserve(pExec.size());
  for (size_t i = 0; i < pExec.size(); i++)
  {
    if (pExec[i] == '%' && i + 1 < pExec.size())
    {
      const char c = pExec[i + 1];
      if (c == '%')
      {
        cleaned.push_back('%');
        i++;
        continue;
      }
      if (c == 'f' || c == 'F' || c == 'u' || c == 'U' ||
          c == 'i' || c == 'c' || c == 'k')
      {
        i++;
        continue;
      }
    }
    cleaned.push_back(pExec[i]);
  }
  while (!cleaned.empty() && cleaned.back() == ' ')
  {
    cleaned.pop_back();
  }
  if (cleaned.empty())
  {
    return false;
  }
  pExec = cleaned;
  return true;
}

/**
 * @brief Splits a command line into argv tokens on spaces.
 *
 * Supports double-quoted tokens so paths with spaces survive the split.
 *
 * @param s Command line.
 * @return Vector of tokens.
 */
static std::vector<std::string> splitCommand(const std::string& s)
{
  std::vector<std::string> out;
  std::string cur;
  bool inQuote = false;
  for (size_t i = 0; i < s.size(); i++)
  {
    const char c = s[i];
    if (c == '"')
    {
      inQuote = !inQuote;
      continue;
    }
    if (c == ' ' && !inQuote)
    {
      if (!cur.empty())
      {
        out.push_back(cur);
        cur.clear();
      }
      continue;
    }
    cur.push_back(c);
  }
  if (!cur.empty())
  {
    out.push_back(cur);
  }
  return out;
}

/**
 * @brief Determines the MIME type of a file using xdg-mime.
 * @param path Absolute path to the file.
 * @return MIME type string, or empty on failure.
 */
static std::string getMimeType(const std::string& path)
{
  std::string cmd = "xdg-mime query filetype \"" + path + "\" 2>/dev/null";
  FILE* p = popen(cmd.c_str(), "r");
  if (p == nullptr)
  {
    return std::string();
  }
  char buf[256];
  std::string res;
  if (std::fgets(buf, sizeof(buf), p) != nullptr)
  {
    res = buf;
    while (!res.empty() && (res.back() == '\n' || res.back() == '\r'))
    {
      res.pop_back();
    }
  }
  pclose(p);
  return res;
}

/**
 * @brief Queries the default application for a MIME type using xdg-mime.
 * @param mimeType The MIME type (e.g., "image/png").
 * @return The desktop file ID (e.g., "imv.desktop"), or empty on failure.
 */
static std::string getDefaultAppId(const std::string& mimeType)
{
  if (mimeType.empty())
  {
    return std::string();
  }
  std::string cmd = "xdg-mime query default " + mimeType + " 2>/dev/null";
  FILE* p = popen(cmd.c_str(), "r");
  if (p == nullptr)
  {
    return std::string();
  }
  char buf[256];
  std::string res;
  if (std::fgets(buf, sizeof(buf), p) != nullptr)
  {
    res = buf;
    while (!res.empty() && (res.back() == '\n' || res.back() == '\r'))
    {
      res.pop_back();
    }
  }
  pclose(p);
  return res;
}

/**
 * @brief Collects launchable GUI applications from the standard
 *        freedesktop .desktop directories.
 *
 * Scans $XDG_DATA_HOME/applications (or ~/.local/share/applications)
 * and each entry of $XDG_DATA_DIRS/applications. Duplicate desktop-file
 * ids keep the first occurrence. The result is sorted by display name.
 *
 * @param mimeType  If non-empty, only applications that declare support
 *                  for this MIME type (or its superclass) are included.
 * @param defaultId Desktop file ID of the default app (to be sorted first).
 * @return Vector of MenuItem, one per launchable application.
 */
static std::vector<MenuItem> collectOpenWithApps(const std::string& mimeType, const std::string& defaultId)
{
  std::vector<std::string> dirs;
  const char* xdgHome = std::getenv("XDG_DATA_HOME");
  if (xdgHome != nullptr && xdgHome[0] != '\0')
  {
    dirs.push_back(std::string(xdgHome) + "/applications");
  }
  else
  {
    const char* home = std::getenv("HOME");
    if (home != nullptr)
    {
      dirs.push_back(std::string(home) + "/.local/share/applications");
    }
  }
  const char* xdgDirs = std::getenv("XDG_DATA_DIRS");
  std::string dirList = (xdgDirs != nullptr && xdgDirs[0] != '\0')
    ? std::string(xdgDirs)
    : std::string("/usr/local/share:/usr/share");
  size_t start = 0;
  while (start <= dirList.size())
  {
    size_t colon = dirList.find(':', start);
    if (colon == std::string::npos)
    {
      colon = dirList.size();
    }
    std::string d = dirList.substr(start, colon - start);
    if (!d.empty())
    {
      dirs.push_back(d + "/applications");
    }
    if (colon == dirList.size())
    {
      break;
    }
    start = colon + 1;
  }

  std::error_code ec;
  std::vector<std::string> seenIds;
  std::vector<MenuItem> apps;
  for (size_t di = 0; di < dirs.size(); di++)
  {
    if (!std::filesystem::is_directory(dirs[di], ec))
    {
      ec.clear();
      continue;
    }
    std::vector<std::filesystem::path> files;
    for (const auto& entry : std::filesystem::directory_iterator(dirs[di], ec))
    {
      if (ec)
      {
        break;
      }
      if (!entry.is_regular_file())
      {
        continue;
      }
      std::string p = entry.path().string();
      if (p.size() < 8 || p.compare(p.size() - 8, 8, ".desktop") != 0)
      {
        continue;
      }
      files.push_back(entry.path());
    }
    ec.clear();

    for (size_t fi = 0; fi < files.size(); fi++)
    {
      std::string id = files[fi].filename().string();
      bool duplicate = false;
      for (size_t si = 0; si < seenIds.size(); si++)
      {
        if (seenIds[si] == id)
        {
          duplicate = true;
          break;
        }
      }
      if (duplicate)
      {
        continue;
      }
      seenIds.push_back(id);

      std::string appName;
      std::string appExec;
      std::string appMime;
      if (!parseDesktopFile(files[fi].string(), appName, appExec, appMime))
      {
        continue;
      }
      if (!mimeType.empty())
      {
        bool match = false;
        size_t start = 0;
        while (start < appMime.size())
        {
          size_t semi = appMime.find(';', start);
          if (semi == std::string::npos)
          {
            semi = appMime.size();
          }
          std::string m = appMime.substr(start, semi - start);
          if (m == mimeType)
          {
            match = true;
          }
          else if (m == "image/*" && mimeType.rfind("image/", 0) == 0)
          {
            match = true;
          }
          else if (m == "text/*" && mimeType.rfind("text/", 0) == 0)
          {
            match = true;
          }
          else if (m == "audio/*" && mimeType.rfind("audio/", 0) == 0)
          {
            match = true;
          }
          else if (m == "video/*" && mimeType.rfind("video/", 0) == 0)
          {
            match = true;
          }
          else if (m == "application/*" && mimeType.rfind("application/", 0) == 0)
          {
            match = true;
          }
          start = semi + 1;
          if (match)
          {
            break;
          }
        }
        if (!match)
        {
          continue;
        }
      }
      MenuItem item;
      item.label = appName;
      item.action = MenuAction::OpenWith;
      item.enabled = true;
      item.exec = appExec;
      item.desktopId = id;
      apps.push_back(item);
    }
  }

  std::sort(apps.begin(), apps.end(),
    [defaultId](const MenuItem& a, const MenuItem& b)
    {
      if (!defaultId.empty())
      {
        if (a.desktopId == defaultId) return true;
        if (b.desktopId == defaultId) return false;
      }
      std::string la = a.label;
      std::string lb = b.label;
      for (char& c : la) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      for (char& c : lb) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      return la < lb;
    });
  return apps;
}

/**
 * @brief Launches @p execLine with @p filePath appended as the last argument.
 *
 * The command is split into argv tokens and executed via execvp without
 * a shell, so no quoting or glob expansion is performed on the file path.
 *
 * @param execLine Command line from a .desktop Exec= entry.
 * @param filePath Absolute path of the file to open.
 * @return True if fork succeeded.
 */
static bool launchWith(const std::string& execLine, const std::string& filePath)
{
  std::vector<std::string> argv = splitCommand(execLine);
  if (argv.empty())
  {
    return false;
  }
  argv.push_back(filePath);
  pid_t pid = fork();
  if (pid < 0)
  {
    return false;
  }
  if (pid == 0)
  {
    std::vector<char*> cargv;
    for (size_t i = 0; i < argv.size(); i++)
    {
      cargv.push_back(const_cast<char*>(argv[i].c_str()));
    }
    cargv.push_back(nullptr);
    execvp(cargv[0], cargv.data());
    _exit(127);
  }
  return true;
}

/**
 * @brief Launches a specific application (by desktop file ID) with @p filePath.
 * @param appId    Desktop file ID (e.g., "mpv.desktop").
 * @param filePath Absolute path of the file to open.
 * @return True if the application was launched successfully.
 */
static bool launchById(const std::string& appId, const std::string& filePath)
{
  if (appId.empty())
  {
    return false;
  }
  std::vector<std::string> dirs;
  const char* xdgHome = std::getenv("XDG_DATA_HOME");
  if (xdgHome != nullptr && xdgHome[0] != '\0')
  {
    dirs.push_back(std::string(xdgHome) + "/applications");
  }
  else
  {
    const char* home = std::getenv("HOME");
    if (home != nullptr)
    {
      dirs.push_back(std::string(home) + "/.local/share/applications");
    }
  }
  const char* xdgDirs = std::getenv("XDG_DATA_DIRS");
  std::string dirList = (xdgDirs != nullptr && xdgDirs[0] != '\0')
    ? std::string(xdgDirs)
    : std::string("/usr/local/share:/usr/share");
  size_t start = 0;
  while (start <= dirList.size())
  {
    size_t colon = dirList.find(':', start);
    if (colon == std::string::npos)
    {
      colon = dirList.size();
    }
    std::string d = dirList.substr(start, colon - start);
    if (!d.empty())
    {
      dirs.push_back(d + "/applications");
    }
    if (colon == dirList.size())
    {
      break;
    }
    start = colon + 1;
  }

  for (size_t i = 0; i < dirs.size(); i++)
  {
    std::string fullPath = dirs[i] + "/" + appId;
    std::ifstream in(fullPath);
    if (in)
    {
      in.close();
      std::string appName;
      std::string appExec;
      std::string appMime;
      if (parseDesktopFile(fullPath, appName, appExec, appMime))
      {
        return launchWith(appExec, filePath);
      }
    }
  }
  return false;
}

/**
 * @brief Tests whether the point (mx, my) lies inside the axis-aligned rectangle.
 * @param mx Point X.
 * @param my Point Y.
 * @param x  Rectangle X.
 * @param y  Rectangle Y.
 * @param w  Rectangle width.
 * @param h  Rectangle height.
 * @return True if the point is inside [x, x+w) x [y, y+h).
 */
static bool inRect(float mx, float my, float x, float y, float w, float h)
{
  return mx >= x && mx < x + w && my >= y && my < y + h;
}

/**
 * @brief Checks whether row @p idx is part of the current multi-selection.
 * @param app Application state.
 * @param idx Row index.
 * @return True if the row is selected.
 */
static bool isEntrySelected(const AppState& app, int idx)
{
  for (size_t i = 0; i < app.selectedIndices.size(); i++)
  {
    if (app.selectedIndices[i] == idx)
    {
      return true;
    }
  }
  return false;
}

/**
 * @brief Replaces the selection with a single row.
 * @param app Application state.
 * @param idx Row to select (-1 to clear).
 */
static void setSingleSelection(AppState& app, int idx)
{
  app.selectedIndices.clear();
  if (idx >= 0)
  {
    app.selectedIndices.push_back(idx);
  }
  app.selectedIndex = idx;
  app.selectionAnchor = idx;
}

/**
 * @brief Adds or removes @p idx from the current selection (Ctrl+click behavior).
 * @param app Application state.
 * @param idx Row to toggle.
 */
static void toggleSelection(AppState& app, int idx)
{
  if (idx < 0)
  {
    return;
  }
  for (size_t i = 0; i < app.selectedIndices.size(); i++)
  {
    if (app.selectedIndices[i] == idx)
    {
      app.selectedIndices.erase(app.selectedIndices.begin() + static_cast<long>(i));
      app.selectedIndex = idx;
      return;
    }
  }
  app.selectedIndices.push_back(idx);
  app.selectedIndex = idx;
  app.selectionAnchor = idx;
}

/**
 * @brief Selects every row between @p anchor and @p idx (Shift+click behavior).
 * @param app    Application state.
 * @param anchor Selection anchor row.
 * @param idx    Row where the range ends.
 */
static void selectRange(AppState& app, int anchor, int idx)
{
  if (anchor < 0 || idx < 0)
  {
    return;
  }
  int a = anchor;
  int b = idx;
  if (a > b)
  {
    int t = a;
    a = b;
    b = t;
  }
  app.selectedIndices.clear();
  for (int i = a; i <= b; i++)
  {
    app.selectedIndices.push_back(i);
  }
  app.selectedIndex = idx;
}

/**
 * @brief Selects every visible row (Ctrl+A).
 * @param app Application state.
 */
static void selectAllEntries(AppState& app)
{
  app.selectedIndices.clear();
  int n = static_cast<int>(app.fm.entries().size());
  for (int i = 0; i < n; i++)
  {
    app.selectedIndices.push_back(i);
  }
}

/**
 * @brief Clears the selection and its anchor.
 * @param app Application state.
 */
static void clearSelection(AppState& app)
{
  app.selectedIndices.clear();
  app.selectedIndex = -1;
  app.selectionAnchor = -1;
}

/**
 * @brief Copies the active tab's runtime state into its TabSnapshot.
 * @param app Application state.
 */
static void saveActiveIntoTab(AppState& app)
{
  if (app.activeTab < 0 || app.activeTab >= static_cast<int>(app.tabs.size()))
  {
    return;
  }
  TabSnapshot& t = app.tabs[app.activeTab];
  t.fm = app.fm;
  t.selectedIndex = app.selectedIndex;
  t.selectionAnchor = app.selectionAnchor;
  t.selectedIndices = app.selectedIndices;
  t.scrollOffset = app.scrollOffset;
  t.lastPath = app.lastPath;
  t.lastClickTime = app.lastClickTime;
  t.lastClickIndex = app.lastClickIndex;
}

/**
 * @brief Restores AppState from the active tab's TabSnapshot.
 * @param app Application state.
 */
static void loadActiveFromTab(AppState& app)
{
  if (app.activeTab < 0 || app.activeTab >= static_cast<int>(app.tabs.size()))
  {
    return;
  }
  const TabSnapshot& t = app.tabs[app.activeTab];
  app.fm = t.fm;
  app.selectedIndex = t.selectedIndex;
  app.selectionAnchor = t.selectionAnchor;
  app.selectedIndices = t.selectedIndices;
  app.scrollOffset = t.scrollOffset;
  app.lastPath = t.lastPath;
  app.lastClickTime = t.lastClickTime;
  app.lastClickIndex = t.lastClickIndex;
}

/**
 * @brief Switches to the tab at @p newIndex, saving and restoring per-tab state.
 * @param app      Application state.
 * @param newIndex Index of the tab to activate.
 */
static void switchTab(AppState& app, int newIndex)
{
  if (newIndex < 0 || newIndex >= static_cast<int>(app.tabs.size()))
  {
    return;
  }
  if (newIndex == app.activeTab)
  {
    return;
  }
  saveActiveIntoTab(app);
  app.activeTab = newIndex;
  loadActiveFromTab(app);
  app.tabScrollToActive = true;
}

/**
 * @brief Adds a new tab pointing at the current directory and activates it.
 * @param app Application state.
 */
static void createNewTab(AppState& app)
{
  saveActiveIntoTab(app);
  TabSnapshot t;
  t.fm.resetTo(app.fm.currentPath());
  t.lastPath = app.fm.currentPath();
  app.tabs.push_back(t);
  app.activeTab = static_cast<int>(app.tabs.size()) - 1;
  loadActiveFromTab(app);
  app.tabScrollToActive = true;
}

/**
 * @brief Closes the tab at @p index; does nothing when only one tab exists.
 * @param app   Application state.
 * @param index Index of the tab to close.
 */
static void closeTab(AppState& app, int index)
{
  if (app.tabs.size() <= 1)
  {
    app.toast.show("Cannot close the last tab");
    return;
  }
  if (index < 0 || index >= static_cast<int>(app.tabs.size()))
  {
    return;
  }
  if (index == app.activeTab)
  {
    app.tabs.erase(app.tabs.begin() + index);
    if (app.activeTab >= static_cast<int>(app.tabs.size()))
    {
      app.activeTab = static_cast<int>(app.tabs.size()) - 1;
    }
    loadActiveFromTab(app);
    app.tabScrollToActive = true;
    return;
  }
  app.tabs.erase(app.tabs.begin() + index);
  if (app.activeTab > index)
  {
    app.activeTab--;
  }
}

/**
 * @brief Computes the label shown on the tab at @p index.
 * @param app   Application state.
 * @param index Tab index.
 * @return Last path component, or "/" if the path is empty.
 */
static std::string tabLabelFor(const AppState& app, int index)
{
  std::string path;
  if (index == app.activeTab)
  {
    path = app.fm.currentPath();
  }
  else if (index >= 0 && index < static_cast<int>(app.tabs.size()))
  {
    path = app.tabs[index].fm.currentPath();
  }
  if (path.empty())
  {
    return std::string("/");
  }
  std::filesystem::path p(path);
  std::string name = p.filename().string();
  if (name.empty())
  {
    name = path;
  }
  return name;
}

/**
 * @brief Joins a directory and a name with a single '/' separator.
 * @param base Directory part (may be empty).
 * @param name File or directory name.
 * @return Joined path.
 */
static std::string joinPath(const std::string& base, const std::string& name)
{
  if (base.empty())
  {
    return name;
  }
  if (base.back() == '/')
  {
    return base + name;
  }
  return base + "/" + name;
}

/**
 * @brief GLFW drop callback; copies externally dropped files into the
 *        current directory, or into the folder row under the drop cursor.
 * @param window GLFW window handle.
 * @param count  Number of entries in @p paths.
 * @param paths  Array of null-terminated absolute paths.
 */
static void dropCallback(GLFWwindow* window, int count, const char** paths)
{
  AppState* app = static_cast<AppState*>(glfwGetWindowUserPointer(window));
  if (app == nullptr || count <= 0)
  {
    return;
  }
  if (app->editor.active)
  {
    app->toast.show("Close the editor first");
    return;
  }
  if (app->modal.active || app->textInput.active)
  {
    app->toast.show("Close the dialog first");
    return;
  }
  if (app->fm.fileOpProgress().active)
  {
    app->toast.show("Operation in progress");
    return;
  }
  if (app->menuKind != MenuKind::None)
  {
    app->menuKind = MenuKind::None;
  }

  std::vector<std::string> srcPaths;
  srcPaths.reserve(static_cast<size_t>(count));
  for (int i = 0; i < count; i++)
  {
    if (paths[i] != nullptr && paths[i][0] != '\0')
    {
      srcPaths.push_back(paths[i]);
    }
  }
  if (srcPaths.empty())
  {
    return;
  }

  std::string dstDir = app->fm.currentPath();

  int winW = 0;
  int winH = 0;
  glfwGetWindowSize(window, &winW, &winH);
  const float w = static_cast<float>(winW);
  const float h = static_cast<float>(winH);
  const bool previewAllowed = app->previewVisible && !app->editor.active;
  const float previewW = app->previewWidth * (previewAllowed ? app->previewAnim : 0.0f);
  const float sidebarW = kSidebarWidth * app->sidebarAnim;
  const float mainX = sidebarW;
  const float mainY = kTopBarHeight;
  const float mainW = w - sidebarW - previewW;
  const float listTop = mainY + kHeaderHeight;
  const float listH = h - listTop - kStatusBarHeight;

  double mx = 0.0;
  double my = 0.0;
  glfwGetCursorPos(window, &mx, &my);

  if (inRect(static_cast<float>(mx), static_cast<float>(my), mainX, listTop, mainW, listH))
  {
    const int idx = static_cast<int>(
      (static_cast<float>(my) - listTop + app->scrollOffset) / g_rowHeight);
    const int cnt = static_cast<int>(app->fm.entries().size());
    if (idx >= 0 && idx < cnt)
    {
      const Entry& e = app->fm.entries()[idx];
      if (e.isDirectory && !e.isBrokenLink)
      {
        dstDir = joinPath(app->fm.currentPath(), e.name);
      }
    }
  }

  if (!app->fm.startDropCopy(srcPaths, dstDir))
  {
    app->modal.openInfo("Drop failed", "Could not start the copy operation.");
    return;
  }
  app->toast.show("Copying " + std::to_string(srcPaths.size()) +
                  (srcPaths.size() == 1 ? " item" : " items"));
}

/**
 * @brief Chooses a Blender icon id based on the entry type and extension.
 * @param e Directory entry.
 * @return Icon identifier understood by bndIcon().
 */
static int iconForEntry(const Entry& e)
{
  if (e.isDirectory)
  {
    return BND_ICON_FILE_FOLDER;
  }
  std::string ext;
  size_t dot = e.name.find_last_of('.');
  if (dot != std::string::npos && dot + 1 < e.name.size())
  {
    ext = e.name.substr(dot + 1);
    for (char& c : ext)
    {
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
  }
  if (ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "gif" ||
      ext == "bmp" || ext == "webp" || ext == "svg" || ext == "tiff" ||
      ext == "ico")
  {
    return BND_ICON_FILE_IMAGE;
  }
  if (ext == "mp4" || ext == "mkv" || ext == "avi" || ext == "mov" ||
      ext == "webm" || ext == "flv" || ext == "wmv" || ext == "m4v")
  {
    return BND_ICON_FILE_MOVIE;
  }
  if (ext == "mp3" || ext == "wav" || ext == "flac" || ext == "ogg" ||
      ext == "m4a" || ext == "opus" || ext == "aac")
  {
    return BND_ICON_FILE_SOUND;
  }
  if (ext == "txt" || ext == "md" || ext == "log" || ext == "pdf" ||
      ext == "doc" || ext == "docx" || ext == "odt" || ext == "rtf")
  {
    return BND_ICON_FILE_TEXT;
  }
  if (ext == "ttf" || ext == "otf" || ext == "woff" || ext == "woff2")
  {
    return BND_ICON_FILE_FONT;
  }
  if (ext == "sh" || ext == "py" || ext == "cpp" || ext == "cc" ||
      ext == "c" || ext == "h" || ext == "hpp" || ext == "js" ||
      ext == "ts" || ext == "rb" || ext == "rs" || ext == "go" ||
      ext == "java" || ext == "lua" || ext == "pl")
  {
    return BND_ICON_FILE_SCRIPT;
  }
  if (ext == "zip" || ext == "tar" || ext == "gz" || ext == "bz2" ||
      ext == "xz" || ext == "rar" || ext == "7z" || ext == "jar" ||
      ext == "apk" || ext == "deb" || ext == "rpm" || ext == "iso")
  {
    return BND_ICON_FILE_BACKUP;
  }
  if (ext == "o" || ext == "so" || ext == "a" || ext == "out" ||
      ext == "exe" || ext == "dll" || ext == "dylib" || ext == "bin")
  {
    return BND_ICON_DISK_DRIVE;
  }
  return BND_ICON_FILE_BLANK;
}

/**
 * @brief Opens the entry at @p index (navigate, execute, or open-with).
 * @param app   Application state.
 * @param index Row index to open.
 */
/**
 * @brief Checks if a file is an actual executable (ELF binary or shebang script).
 * @param path Absolute path of the file.
 * @return True if the file is a valid executable.
 */
static bool isExecutableFile(const std::string& path)
{
  std::ifstream in(path, std::ios::binary);
  if (!in)
  {
    return false;
  }
  char buf[4];
  in.read(buf, 4);
  if (in.gcount() < 4)
  {
    return false;
  }
  if (static_cast<unsigned char>(buf[0]) == 0x7F && buf[1] == 'E' && buf[2] == 'L' && buf[3] == 'F')
  {
    return true;
  }
  if (buf[0] == '#' && buf[1] == '!')
  {
    return true;
  }
  return false;
}

/**
 * @brief Opens the entry at @p index (navigate, execute, or open-with).
 * @param app   Application state.
 * @param index Row index to open.
 */
static void openEntry(AppState& app, int index)
{
  const auto& entries = app.fm.entries();
  if (index < 0 || index >= static_cast<int>(entries.size()))
  {
    return;
  }
  const Entry e = entries[index];
  std::string full = joinPath(app.fm.currentPath(), e.name);
  if (e.isDirectory)
  {
    if (e.isSymlink && !app.fm.followSymlinks())
    {
      app.toast.show("Symlink (following disabled)");
      return;
    }
    app.fm.setPath(full);
    app.selectedIndex = -1;
    app.scrollOffset = 0.0f;
    return;
  }
  if (e.isExecutable && isExecutableFile(full))
  {
    runExecutable(full);
    return;
  }
  openWithDefaultApp(full);
}

/**
 * @brief Converts a 10-character permission string into permission bits.
 * @param permText Permission string such as "drwxr-xr-x".
 * @return Permission bits, or 0 when @p permText is malformed.
 */
static unsigned int modeFromPermText(const std::string& permText);

/**
 * @brief Adds @p bit to @p mode when @p on is true.
 * @param mode Permission bits to modify.
 * @param bit  Permission bit to add or remove.
 * @param on   True to set the bit, false to clear it.
 * @return The updated permission bits.
 */
static unsigned int toggleModeBit(unsigned int mode, int bit, bool on);

/**
 * @brief Shows a Properties modal describing the entry at @p index.
 * @param app   Application state.
 * @param index Row index to inspect.
 */
static void showProperties(AppState& app, int index)
{
  const auto& entries = app.fm.entries();
  if (index < 0 || index >= static_cast<int>(entries.size()))
  {
    return;
  }
  const Entry& e = entries[index];
  std::string full = joinPath(app.fm.currentPath(), e.name);

  std::string msg;
  msg += "Path: " + full + "\n";
  msg += "Type: " + e.typeText + "\n";
  if (e.isDirectory)
  {
    msg += "Size: " + e.sizeText + "\n";
  }
  else
  {
    msg += "Size: " + e.sizeText + " (" + std::to_string(e.sizeBytes) + " bytes)\n";
  }
  msg += "Owner: " + e.ownerText + "\n";
  msg += std::string("Executable: ") + (e.isExecutable ? "yes" : "no");

  app.modal.openProperties(full, e.name, msg,
                           modeFromPermText(e.permText), e.isDirectory);
}

/**
 * @brief Converts a 10-character permission string into permission bits.
 * @param permText Permission string such as "drwxr-xr-x".
 * @return Permission bits, or 0 when @p permText is malformed.
 */
static unsigned int modeFromPermText(const std::string& permText)
{
  if (permText.size() != 10)
  {
    return 0u;
  }
  const int flags[9] = {S_IRUSR, S_IWUSR, S_IXUSR,
                        S_IRGRP, S_IWGRP, S_IXGRP,
                        S_IROTH, S_IWOTH, S_IXOTH};
  unsigned int mode = 0u;
  for (int i = 0; i < 9; i++)
  {
    const char c = permText[static_cast<size_t>(i) + 1];
    if (c != '-' && c != 'r' && c != 'w' && c != 'x')
    {
      return 0u;
    }
    if (c != '-')
    {
      mode |= static_cast<unsigned int>(flags[i]);
    }
  }
  return mode;
}

/**
 * @brief Adds @p bit to @p mode when @p on is true.
 * @param mode Permission bits to modify.
 * @param bit  Permission bit to add or remove.
 * @param on   True to set the bit, false to clear it.
 * @return The updated permission bits.
 */
static unsigned int toggleModeBit(unsigned int mode, int bit, bool on)
{
  const unsigned int mask = static_cast<unsigned int>(bit);
  if (on)
  {
    return mode | mask;
  }
  return mode & ~mask;
}

/**
 * @brief Draws a 1-pixel separator line using the current NanoVG context.
 * @param vg NanoVG context.
 * @param x1 Start X.
 * @param y1 Start Y.
 * @param x2 End X.
 * @param y2 End Y.
 */
static void drawSeparator(NVGcontext* vg, float x1, float y1, float x2, float y2)
{
  nvgBeginPath(vg);
  nvgMoveTo(vg, x1, y1);
  nvgLineTo(vg, x2, y2);
  nvgStrokeColor(vg, nvgRGBf(0.08f, 0.08f, 0.08f));
  nvgStrokeWidth(vg, 1.0f);
  nvgStroke(vg);
}

static std::string truncateToWidth(NVGcontext* vg, const std::string& text, float maxWidth);

static std::vector<int> getFilteredOpenWithIndices(const Modal& modal)
{
  std::vector<int> res;
  std::string lowerFilter = modal.openWithFilter;
  for (char& c : lowerFilter)
  {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  for (size_t i = 0; i < modal.openWithLabels.size(); i++)
  {
    if (lowerFilter.empty())
    {
      res.push_back(static_cast<int>(i));
    }
    else
    {
      std::string lowerLabel = modal.openWithLabels[i];
      for (char& c : lowerLabel)
      {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      }
      if (lowerLabel.find(lowerFilter) != std::string::npos)
      {
        res.push_back(static_cast<int>(i));
      }
    }
  }
  return res;
}

static constexpr float kModalWidth  = 380.0f;
static constexpr float kModalHeight = 150.0f;
static constexpr float kModalBtnW   =  90.0f;
static constexpr float kModalBtnH   =  28.0f;
static constexpr float kModalBtnGap =  10.0f;

/**
 * @brief Draws a single modal button with optional focus ring.
 * @param vg      NanoVG context.
 * @param x       Button X.
 * @param y       Button Y.
 * @param w       Button width.
 * @param h       Button height.
 * @param label   Text on the button.
 * @param hover   True when the mouse hovers the button.
 * @param focused True when the button has keyboard focus.
 */
static void drawHistoryModal(
  NVGcontext* vg,
  AppState& app,
  float w,
  float h)
{
  if (!app.historyModalVisible)
  {
    return;
  }

  nvgBeginPath(vg);
  nvgRect(vg, 0.0f, 0.0f, w, h);
  nvgFillColor(vg, nvgRGBAf(0.0f, 0.0f, 0.0f, 0.55f));
  nvgFill(vg);

  const float boxW = 720.0f;
  const float boxH = 480.0f;
  const float px = (w - boxW) * 0.5f;
  const float py = (h - boxH) * 0.5f;

  nvgBeginPath(vg);
  nvgRoundedRect(vg, px, py, boxW, boxH, 8.0f);
  nvgFillColor(vg, nvgRGBf(0.20f, 0.20f, 0.20f));
  nvgFill(vg);
  nvgStrokeColor(vg, nvgRGBf(0.30f, 0.30f, 0.30f));
  nvgStrokeWidth(vg, 1.0f);
  nvgStroke(vg);

  nvgFontFaceId(vg, g_activeFontId);
  nvgFontSize(vg, g_fontSize + 1.0f);
  nvgFillColor(vg, nvgRGBf(0.95f, 0.95f, 0.95f));
  nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
  nvgText(vg, px + boxW * 0.5f, py + 34.0f, "History", nullptr);

  const float tableX = px + 20.0f;
  const float tableY = py + 70.0f;
  const float rowH = 22.0f;
  const float padY = 10.0f;
  const float headerH = rowH + padY;
  const float listH = boxH - headerH - padY - 50.0f;
  const float tableW = boxW - 40.0f;

  nvgBeginPath(vg);
  nvgRoundedRect(vg, tableX, tableY, tableW, headerH, 4.0f);
  nvgFillColor(vg, nvgRGBf(0.16f, 0.16f, 0.16f));
  nvgFill(vg);
  nvgStrokeColor(vg, nvgRGBf(0.12f, 0.12f, 0.12f));
  nvgStrokeWidth(vg, 1.0f);
  nvgStroke(vg);

  const float pad = 14.0f;
  const float gap = 10.0f;

  const float wTime = 90.0f;
  const float wAction = 60.0f;
  const float wName = 150.0f;
  const float wFrom = 200.0f;
  const float wTo = 150.0f;
  const float wResult = 60.0f;

  const float colTime = tableX + pad;
  const float colAction = colTime + wTime + gap;
  const float colName = colAction + wAction + gap;
  const float colFrom = colName + wName + gap;
  const float colTo = colFrom + wFrom + gap;
  const float colResult = colTo + wTo + gap;
  const float contentW = colResult + wResult - tableX;

  float maxScroll = contentW - tableW;
  if (maxScroll < 0.0f)
  {
    maxScroll = 0.0f;
  }

  float scrollX = app.fm.historyScrollX();
  if (scrollX > maxScroll)
  {
    scrollX = maxScroll;
  }
  app.fm.setHistoryScrollX(scrollX);

  nvgSave(vg);
  nvgScissor(vg, tableX, tableY, tableW, headerH);

  nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
  nvgFillColor(vg, nvgRGBf(0.75f, 0.75f, 0.75f));

  nvgText(vg, colTime - scrollX, tableY + headerH * 0.5f, truncateToWidth(vg, "Time", wTime).c_str(), nullptr);
  nvgText(vg, colAction - scrollX, tableY + headerH * 0.5f, truncateToWidth(vg, "Action", wAction).c_str(), nullptr);
  nvgText(vg, colName - scrollX, tableY + headerH * 0.5f, truncateToWidth(vg, "Name", wName).c_str(), nullptr);
  nvgText(vg, colFrom - scrollX, tableY + headerH * 0.5f, truncateToWidth(vg, "From", wFrom).c_str(), nullptr);
  nvgText(vg, colTo - scrollX, tableY + headerH * 0.5f, truncateToWidth(vg, "To", wTo).c_str(), nullptr);
  nvgText(vg, colResult - scrollX, tableY + headerH * 0.5f, truncateToWidth(vg, "Result", wResult).c_str(), nullptr);

  nvgRestore(vg);

  const float hbarY = tableY + headerH - 2.0f;
  const float hbarH = 4.0f;
  const float hbarTrackX = tableX;
  const float hbarThumbW = (contentW > tableW) ? (tableW * tableW / contentW) : tableW;
  const float hbarThumbX = (contentW > tableW) ? (hbarTrackX + (tableW - hbarThumbW) * (scrollX / maxScroll)) : hbarTrackX;

  nvgBeginPath(vg);
  nvgRoundedRect(vg, hbarTrackX, hbarY, tableW, hbarH, hbarH * 0.5f);
  nvgFillColor(vg, nvgRGBf(0.18f, 0.18f, 0.18f));
  nvgFill(vg);

  if (hbarThumbW > 0.0f)
  {
    nvgBeginPath(vg);
    nvgRoundedRect(vg, hbarThumbX, hbarY, hbarThumbW, hbarH, hbarH * 0.5f);
    nvgFillColor(vg, nvgRGBf(0.45f, 0.45f, 0.45f));
    nvgFill(vg);
  }

  const auto& hist = app.fm.history();
  if (hist.empty())
  {
    nvgFontSize(vg, g_fontSize - 1.0f);
    nvgFillColor(vg, nvgRGBf(0.55f, 0.55f, 0.55f));
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    nvgText(vg, px + boxW * 0.5f, py + boxH * 0.5f, "No copy/move history.", nullptr);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
  }
  else
  {
    nvgSave(vg);
    nvgScissor(vg, tableX, tableY + headerH, tableW, listH);
    nvgTranslate(vg, -scrollX, 0.0f);
    nvgFontSize(vg, g_fontSize - 1.0f);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

    int maxRows = static_cast<int>(listH / rowH) + 1;
    int lastRow = static_cast<int>(hist.size());
    int startRow = lastRow > maxRows ? lastRow - maxRows : 0;

    for (int i = startRow; i < lastRow; i++)
    {
      const FileOpHistoryEntry& e = hist[static_cast<size_t>(i)];
      float ry = tableY + headerH + static_cast<float>(i - startRow) * rowH;
      float cy = ry + rowH * 0.5f;

      if ((i % 2) == 0)
      {
        nvgFillColor(vg, nvgRGBAf(1.0f, 1.0f, 1.0f, 0.035f));
        nvgBeginPath(vg);
        nvgRect(vg, tableX + scrollX, ry, contentW, rowH);
        nvgFill(vg);
      }

      nvgFillColor(vg, nvgRGBf(0.75f, 0.75f, 0.75f));
      nvgText(vg, colTime, cy, truncateToWidth(vg, e.timestamp, wTime).c_str(), nullptr);

      nvgFillColor(vg, nvgRGBf(0.95f, 0.95f, 0.95f));
      nvgText(vg, colAction, cy, truncateToWidth(vg, e.action, wAction).c_str(), nullptr);
      nvgText(vg, colName, cy, truncateToWidth(vg, e.name, wName).c_str(), nullptr);

      nvgFillColor(vg, nvgRGBf(0.70f, 0.70f, 0.70f));
      nvgText(vg, colFrom, cy, truncateToWidth(vg, e.srcDir, wFrom).c_str(), nullptr);
      nvgText(vg, colTo, cy, truncateToWidth(vg, e.dstDir, wTo).c_str(), nullptr);

      nvgFillColor(vg, e.success ? nvgRGBf(0.45f, 0.80f, 0.45f) : nvgRGBf(0.85f, 0.35f, 0.35f));
      nvgText(vg, colResult, cy, truncateToWidth(vg, e.success ? "OK" : "Failed", wResult).c_str(), nullptr);
      nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    }

    nvgRestore(vg);
  }

  const float tableBottom = tableY + headerH + listH + 6.0f;
  if (inRect(g_mouseX, g_mouseY, tableX, tableY, tableW, tableBottom - tableY))
  {
    float newScroll = app.fm.historyScrollX() + g_scrollY * 40.0f;
    float maxScroll = contentW - tableW;
    if (maxScroll < 0.0f)
    {
      maxScroll = 0.0f;
    }
    if (newScroll < 0.0f)
    {
      newScroll = 0.0f;
    }
    if (newScroll > maxScroll)
    {
      newScroll = maxScroll;
    }
    app.fm.setHistoryScrollX(newScroll);
    g_scrollY = 0.0f;
  }

  const float btnW = 90.0f;
  const float btnH = 28.0f;
  const float btnX = px + (boxW - btnW) * 0.5f;
  const float btnY = py + boxH - btnH - 20.0f;

  const bool closeHover = inRect(g_mouseX, g_mouseY, btnX, btnY, btnW, btnH);
  nvgBeginPath(vg);
  nvgRoundedRect(vg, btnX, btnY, btnW, btnH, 4.0f);
  nvgFillColor(vg, closeHover ? nvgRGBf(0.35f, 0.35f, 0.35f) : nvgRGBf(0.27f, 0.27f, 0.27f));
  nvgFill(vg);
  nvgStrokeColor(vg, nvgRGBf(0.12f, 0.12f, 0.12f));
  nvgStrokeWidth(vg, 1.0f);
  nvgStroke(vg);

  nvgFontFaceId(vg, g_activeFontId);
  nvgFontSize(vg, g_fontSize);
  nvgFillColor(vg, nvgRGBf(0.95f, 0.95f, 0.95f));
  nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
  nvgText(vg, btnX + btnW * 0.5f, btnY + btnH * 0.5f, "Close", nullptr);

  if (closeHover && g_mouseClicked)
  {
    app.historyModalVisible = false;
    g_mouseClicked = false;
  }
}

static void drawModalButton(
  NVGcontext* vg,
  float x,
  float y,
  float w,
  float h,
  const char* label,
  bool hover,
  bool focused = false)
{
  nvgBeginPath(vg);
  nvgRoundedRect(vg, x, y, w, h, 4.0f);
  nvgFillColor(vg, hover ? nvgRGBf(0.35f, 0.35f, 0.35f)
                         : nvgRGBf(0.27f, 0.27f, 0.27f));
  nvgFill(vg);
  nvgStrokeColor(vg, nvgRGBf(0.12f, 0.12f, 0.12f));
  nvgStrokeWidth(vg, 1.0f);
  nvgStroke(vg);

  if (focused)
  {
    nvgBeginPath(vg);
    nvgRoundedRect(vg, x + 1.0f, y + 1.0f, w - 2.0f, h - 2.0f, 3.0f);
    nvgStrokeColor(vg, nvgRGBf(0.55f, 0.65f, 0.85f));
    nvgStrokeWidth(vg, 1.5f);
    nvgStroke(vg);
  }

  nvgFontFaceId(vg, g_activeFontId);
  nvgFontSize(vg, g_fontSize);
  nvgFillColor(vg, nvgRGBf(0.95f, 0.95f, 0.95f));
  nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
  nvgText(vg, x + w * 0.5f, y + h * 0.5f, label, nullptr);
}

/**
 * @brief Draws the currently active modal dialog and updates its result on click.
 * @param vg    NanoVG context.
 * @param modal Modal state to render and mutate.
 * @param w     Window width.
 * @param h     Window height.
 */
static void drawModal(
  NVGcontext* vg,
  AppState& app,
  float w,
  float h)
{
  Modal& modal = app.modal;
  if (!modal.active || modal.type == ModalType::None)
  {
    return;
  }

  if (modal.applyFontPending)
  {
    if (modal.fontIdx == 0)
    {
      int newFont = nvgCreateFontMem(vg, "sans", fontData, fontData_len, 0);
      if (newFont >= 0)
      {
        g_activeFontId = newFont;
        bndSetFont(g_activeFontId);
      }
      app.savedFontPath = "Default (Embedded)";
    }
    else
    {
      int newFont = nvgCreateFont(vg, "sans", modal.availFonts[modal.fontIdx].c_str());
      if (newFont >= 0)
      {
        g_activeFontId = newFont;
        bndSetFont(g_activeFontId);
      }
      app.savedFontPath = modal.availFonts[modal.fontIdx];
    }
    saveConfig(app);
    modal.applyFontPending = false;
  }

  nvgBeginPath(vg);
  nvgRect(vg, 0.0f, 0.0f, w, h);
  nvgFillColor(vg, nvgRGBAf(0.0f, 0.0f, 0.0f, 0.55f));
  nvgFill(vg);

  if (modal.type == ModalType::OpenWith)
  {
    const float owW = 480.0f;
    const float owH = 460.0f;
    const float owX = (w - owW) * 0.5f;
    const float owY = (h - owH) * 0.5f;
    const float listItemH = 26.0f;

    nvgBeginPath(vg);
    nvgRoundedRect(vg, owX, owY, owW, owH, 6.0f);
    nvgFillColor(vg, nvgRGBf(0.22f, 0.22f, 0.22f));
    nvgFill(vg);
    nvgStrokeColor(vg, nvgRGBf(0.4f, 0.4f, 0.4f));
    nvgStrokeWidth(vg, 2.0f);
    nvgStroke(vg);

    nvgFontFaceId(vg, g_activeFontId);
    nvgFontSize(vg, g_fontSize + 1.0f);
    nvgFillColor(vg, nvgRGBf(0.95f, 0.95f, 0.95f));
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    nvgText(vg, owX + owW * 0.5f, owY + 26.0f, "Open With", nullptr);

    const float filterH = 26.0f;
    const float filterX = owX + 8.0f;
    const float filterY = owY + 48.0f;
    const float filterW = owW - 16.0f;
    const float listTop = filterY + filterH + 6.0f;
    const float listH = owH - (listTop - owY) - 56.0f;

    nvgBeginPath(vg);
    nvgRoundedRect(vg, filterX, filterY, filterW, filterH, 3.0f);
    nvgFillColor(vg, nvgRGBf(0.15f, 0.15f, 0.15f));
    nvgFill(vg);
    nvgStrokeColor(vg, modal.focus == 2 ? nvgRGBf(0.55f, 0.65f, 0.85f) : nvgRGBf(0.35f, 0.35f, 0.35f));
    nvgStrokeWidth(vg, modal.focus == 2 ? 1.5f : 1.0f);
    nvgStroke(vg);

    nvgFontSize(vg, g_fontSize - 1.0f);
    nvgFillColor(vg, nvgRGBf(0.9f, 0.9f, 0.9f));
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    if (modal.openWithFilter.empty())
    {
      nvgFillColor(vg, nvgRGBf(0.5f, 0.5f, 0.5f));
      nvgText(vg, filterX + 8.0f, filterY + filterH * 0.5f, "Search...", nullptr);
    }
    else
    {
      std::string shown = truncateToWidth(vg, modal.openWithFilter, filterW - 32.0f);
      nvgText(vg, filterX + 8.0f, filterY + filterH * 0.5f, shown.c_str(), nullptr);

      const float btnSize = 16.0f;
      const float btnX = filterX + filterW - btnSize - 4.0f;
      const float btnY = filterY + (filterH - btnSize) * 0.5f;

      bool btnHover = inRect(g_mouseX, g_mouseY, btnX, btnY, btnSize, btnSize);
      nvgBeginPath(vg);
      nvgRoundedRect(vg, btnX, btnY, btnSize, btnSize, 2.0f);
      nvgFillColor(vg, btnHover ? nvgRGBf(0.4f, 0.4f, 0.4f) : nvgRGBf(0.25f, 0.25f, 0.25f));
      nvgFill(vg);

      nvgFontSize(vg, g_fontSize - 2.0f);
      nvgFillColor(vg, nvgRGBf(0.9f, 0.9f, 0.9f));
      nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
      nvgText(vg, btnX + btnSize * 0.5f, btnY + btnSize * 0.5f, "x", nullptr);

      if (btnHover && g_mouseClicked)
      {
        modal.openWithFilter.clear();
        std::vector<int> filtered = getFilteredOpenWithIndices(modal);
        modal.openWithSelected = filtered.empty() ? -1 : filtered[0];
        modal.openWithScroll = 0;
        g_mouseClicked = false;
      }
    }

    std::vector<int> filtered = getFilteredOpenWithIndices(modal);
    const int filteredCount = static_cast<int>(filtered.size());

    const int visibleItems = static_cast<int>(listH / listItemH);
    int scroll = modal.openWithScroll;
    if (modal.openWithSelected >= 0)
    {
      int selPos = -1;
      for (int i = 0; i < filteredCount; i++)
      {
        if (filtered[i] == modal.openWithSelected)
        {
          selPos = i;
          break;
        }
      }
      if (selPos >= 0)
      {
        if (modal.openWithScrollToCenter)
        {
          scroll = selPos - (visibleItems / 2);
          modal.openWithScrollToCenter = false;
        }
        else if (modal.openWithScrollToSelected)
        {
          if (selPos < scroll)
          {
            scroll = selPos;
          }
          else if (selPos >= scroll + visibleItems)
          {
            scroll = selPos - visibleItems + 1;
          }
        }
      }
    }
    if (scroll < 0)
    {
      scroll = 0;
    }
    if (filteredCount > visibleItems && scroll > filteredCount - visibleItems)
    {
      scroll = filteredCount - visibleItems;
    }
    if (scroll < 0)
    {
      scroll = 0;
    }
    modal.openWithScroll = scroll;

    nvgSave(vg);
    nvgScissor(vg, owX + 4.0f, listTop, owW - 8.0f, listH);
    nvgFontSize(vg, g_fontSize);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    for (int i = scroll; i < filteredCount && i < scroll + visibleItems + 1; i++)
    {
      int originalIdx = filtered[i];
      float iy = listTop + static_cast<float>(i - scroll) * listItemH;
      if (iy + listItemH < listTop || iy > listTop + listH)
      {
        continue;
      }
      bool hover = inRect(g_mouseX, g_mouseY, owX + 8.0f, iy, owW - 16.0f, listItemH);
      bool selected = (originalIdx == modal.openWithSelected);
      if ((i % 2) == 0)
      {
        nvgBeginPath(vg);
        nvgRect(vg, owX + 8.0f, iy, owW - 16.0f, listItemH);
        nvgFillColor(vg, nvgRGBAf(1.0f, 1.0f, 1.0f, 0.04f));
        nvgFill(vg);
      }
      if (selected)
      {
        nvgBeginPath(vg);
        nvgRect(vg, owX + 8.0f, iy, owW - 16.0f, listItemH);
        nvgFillColor(vg, nvgRGBf(0.35f, 0.45f, 0.6f));
        nvgFill(vg);
      }
      else if (hover)
      {
        nvgBeginPath(vg);
        nvgRect(vg, owX + 8.0f, iy, owW - 16.0f, listItemH);
        nvgFillColor(vg, nvgRGBf(0.3f, 0.3f, 0.3f));
        nvgFill(vg);
      }
      std::string shownLabel = truncateToWidth(vg, modal.openWithLabels[static_cast<size_t>(originalIdx)], owW - 16.0f - 80.0f);
      nvgFillColor(vg, nvgRGBf(0.92f, 0.92f, 0.92f));
      nvgText(vg, owX + 16.0f, iy + listItemH * 0.5f, shownLabel.c_str(), nullptr);

      if (originalIdx < static_cast<int>(modal.openWithDesktopIds.size()) && modal.openWithDesktopIds[originalIdx] == modal.openWithDefaultId)
      {
        nvgSave(vg);
        nvgTranslate(vg, owX + owW - 16.0f, iy + listItemH * 0.5f);
        nvgTransform(vg, 1.0f, 0.0f, -0.2f, 1.0f, 0.0f, 0.0f);
        nvgFontSize(vg, g_fontSize - 1.0f);
        nvgFillColor(vg, nvgRGBf(0.4f, 0.7f, 1.0f));
        nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
        nvgText(vg, 0.0f, 0.0f, "(default)", nullptr);
        nvgText(vg, 0.5f, 0.0f, "(default)", nullptr);
        nvgRestore(vg);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
        nvgFontSize(vg, g_fontSize);
      }

      if (hover && g_rightClicked)
      {
        std::string cmd = "xdg-mime default " + modal.openWithDesktopIds[originalIdx] + " " + modal.openWithMime + " 2>/dev/null";
        system(cmd.c_str());
        modal.openWithDefaultId = modal.openWithDesktopIds[originalIdx];
        g_rightClicked = false;
      }

      if (hover && g_mouseClicked)
      {
        modal.openWithSelected = originalIdx;
        modal.openWithScrollToSelected = false;
      }
    }
    nvgRestore(vg);

    float by = owY + owH - 44.0f;
    float total = kModalBtnW * 2.0f + kModalBtnGap;
    float bx = owX + (owW - total) * 0.5f;

    bool hoverCancel = inRect(g_mouseX, g_mouseY, bx, by, kModalBtnW, kModalBtnH);
    drawModalButton(vg, bx, by, kModalBtnW, kModalBtnH, "Cancel", hoverCancel, modal.focus == 0);
    if (hoverCancel)
    {
      modal.focus = 0;
    }
    if (hoverCancel && g_mouseClicked)
    {
      modal.result = ModalResult::No;
      modal.active = false;
    }
    bx += kModalBtnW + kModalBtnGap;

    bool hoverOpen = inRect(g_mouseX, g_mouseY, bx, by, kModalBtnW, kModalBtnH);
    drawModalButton(vg, bx, by, kModalBtnW, kModalBtnH, "Open", hoverOpen, modal.focus == 1);
    if (hoverOpen)
    {
      modal.focus = 1;
    }
    if (hoverOpen && g_mouseClicked && modal.openWithSelected >= 0)
    {
      modal.result = ModalResult::Pick;
      modal.active = false;
    }
    return;
  }

  float boxW = (modal.type == ModalType::Settings) ? 440.0f : kModalWidth;
  float px = (w - boxW) * 0.5f;

  float boxH = (modal.type == ModalType::Settings) ? 380.0f : kModalHeight;
  float messageH = 0.0f;
  if (modal.type == ModalType::Properties)
  {
    boxH += 42.0f + 3.0f * 30.0f + 30.0f;
  }
  else if (modal.type != ModalType::Settings)
  {
    float bounds[4];
    nvgTextBoxBounds(vg, px + 16.0f, 0.0f, boxW - 32.0f, modal.message.c_str(), nullptr, bounds);
    float textH = bounds[3] - bounds[1];
    messageH = textH;
    boxH = 94.0f + textH;
    if (boxH < kModalHeight)
    {
      boxH = kModalHeight;
    }
  }
  float py = (h - boxH) * 0.5f;

  nvgBeginPath(vg);
  nvgRoundedRect(vg, px, py, boxW, boxH, 6.0f);
  nvgFillColor(vg, nvgRGBf(0.22f, 0.22f, 0.22f));
  nvgFill(vg);
  nvgStrokeColor(vg, nvgRGBf(0.1f, 0.1f, 0.1f));
  nvgStrokeWidth(vg, 1.0f);
  nvgStroke(vg);

  nvgFontFaceId(vg, g_activeFontId);
  nvgFontSize(vg, g_fontSize + 1.0f);
  nvgFillColor(vg, nvgRGBf(0.95f, 0.95f, 0.95f));
  nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
  nvgText(vg, px + boxW * 0.5f, py + 26.0f, modal.title.c_str(), nullptr);

  if (modal.type == ModalType::Settings)
  {
    const float labelX = px + 30.0f;
    const float boxX = px + 150.0f;
    const float bW = 220.0f;
    const float bH = 26.0f;

    nvgFontSize(vg, g_fontSize);
    nvgFillColor(vg, nvgRGBf(0.85f, 0.85f, 0.85f));
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

    float fontY = py + 60.0f;
    nvgText(vg, labelX, fontY, "Font:", nullptr);
    nvgBeginPath(vg); nvgRoundedRect(vg, boxX, fontY - bH * 0.5f, bW, bH, 3.0f);
    nvgFillColor(vg, nvgRGBf(0.15f, 0.15f, 0.15f)); nvgFill(vg);
    nvgStrokeColor(vg, nvgRGBf(0.35f, 0.35f, 0.35f)); nvgStroke(vg);
    
    std::string fontLabel = modal.availFonts[modal.fontIdx];
    if (fontLabel != "Default (Embedded)")
    {
      fontLabel = std::filesystem::path(fontLabel).filename().string();
    }
    nvgFillColor(vg, nvgRGBf(0.85f, 0.85f, 0.85f));
    nvgText(vg, boxX + 8.0f, fontY, truncateToWidth(vg, fontLabel, bW - 16.0f).c_str(), nullptr);

    if (inRect(g_mouseX, g_mouseY, boxX, fontY - bH * 0.5f, bW, bH) && g_mouseClicked)
    {
      if (modal.settingsDropdown == 0)
      {
        modal.settingsDropdown = -1;
      }
      else
      {
        modal.settingsDropdown = 0;
        modal.settingsFilter.clear();
        modal.settingsSelectedItem = static_cast<int>(modal.fontIdx);
        float itemH = 24.0f;
        int maxItems = 8;
        float listH = std::min(static_cast<float>(modal.availFonts.size()), static_cast<float>(maxItems)) * itemH;
        float itemY = modal.settingsSelectedItem * itemH;
        if (itemY < modal.settingsScroll) modal.settingsScroll = itemY;
        else if (itemY + itemH > modal.settingsScroll + listH) modal.settingsScroll = itemY + itemH - listH;
        if (modal.settingsScroll < 0.0f) modal.settingsScroll = 0.0f;
      }
      g_mouseClicked = false;
    }

    float sizeY = py + 110.0f;
    nvgFillColor(vg, nvgRGBf(0.85f, 0.85f, 0.85f));
    nvgText(vg, labelX, sizeY, "Font Size:", nullptr);
    nvgBeginPath(vg); nvgRoundedRect(vg, boxX, sizeY - bH * 0.5f, bW, bH, 3.0f);
    nvgFillColor(vg, nvgRGBf(0.15f, 0.15f, 0.15f)); nvgFill(vg);
    nvgStrokeColor(vg, nvgRGBf(0.35f, 0.35f, 0.35f)); nvgStroke(vg);
    
    nvgFillColor(vg, nvgRGBf(0.85f, 0.85f, 0.85f));
    nvgText(vg, boxX + 8.0f, sizeY, modal.availSizes[modal.sizeIdx].c_str(), nullptr);

    if (inRect(g_mouseX, g_mouseY, boxX, sizeY - bH * 0.5f, bW, bH) && g_mouseClicked)
    {
      modal.settingsDropdown = (modal.settingsDropdown == 1) ? -1 : 1;
      g_mouseClicked = false;
    }

    if (modal.settingsDropdown == 0)
    {
      float listY = fontY + bH * 0.5f;
      float itemH = 24.0f;
      float inputH = 24.0f;
      int maxItems = 8;
      
      nvgBeginPath(vg); 
      nvgRoundedRect(vg, boxX, listY, bW, inputH, 3.0f);
      nvgFillColor(vg, nvgRGBf(0.15f, 0.15f, 0.15f)); nvgFill(vg);
      nvgStrokeColor(vg, nvgRGBf(0.55f, 0.65f, 0.85f)); nvgStrokeWidth(vg, 1.5f); nvgStroke(vg);
      
      nvgFontSize(vg, g_fontSize - 2.0f);
      std::string inputText = modal.settingsFilter.empty() ? "Search..." : modal.settingsFilter;
      if (modal.settingsFilter.empty()) nvgFillColor(vg, nvgRGBf(0.5f, 0.5f, 0.5f));
      else nvgFillColor(vg, nvgRGBf(0.85f, 0.85f, 0.85f));
      nvgText(vg, boxX + 8.0f, listY + inputH * 0.5f, truncateToWidth(vg, inputText, bW - 16.0f).c_str(), nullptr);
      
      listY += inputH + 2.0f;
      
      std::vector<int> filtered;
      std::string filter = modal.settingsFilter;
      std::transform(filter.begin(), filter.end(), filter.begin(), ::tolower);
      for (size_t i = 0; i < modal.availFonts.size(); i++)
      {
        std::string name = modal.availFonts[i];
        if (name != "Default (Embedded)")
        {
          name = std::filesystem::path(name).filename().string();
        }
        std::string lowerName = name;
        std::transform(lowerName.begin(), lowerName.end(), lowerName.begin(), ::tolower);
        if (filter.empty() || lowerName.find(filter) != std::string::npos)
        {
          filtered.push_back(static_cast<int>(i));
        }
      }
      
      float listH = std::min(static_cast<float>(filtered.size()), static_cast<float>(maxItems)) * itemH;
      float maxScroll = static_cast<float>(filtered.size()) * itemH - listH;
      if (maxScroll < 0.0f) maxScroll = 0.0f;
      if (modal.settingsScroll > maxScroll) modal.settingsScroll = maxScroll;
      
      nvgBeginPath(vg); nvgRoundedRect(vg, boxX, listY, bW, listH, 3.0f);
      nvgFillColor(vg, nvgRGBf(0.2f, 0.2f, 0.2f)); nvgFill(vg);
      nvgStrokeColor(vg, nvgRGBf(0.35f, 0.35f, 0.35f)); nvgStrokeWidth(vg, 1.0f); nvgStroke(vg);
      
      nvgSave(vg);
      nvgScissor(vg, boxX + 1, listY + 1, bW - 2, listH - 2);
      
      int startIdx = static_cast<int>(modal.settingsScroll / itemH);
      int endIdx = std::min(static_cast<int>(filtered.size()), startIdx + maxItems + 1);
      
      nvgFontSize(vg, g_fontSize);
      for (int i = startIdx; i < endIdx; i++)
      {
        int originalIdx = filtered[i];
        float iy = listY + i * itemH - modal.settingsScroll;
        if (iy + itemH < listY || iy > listY + listH) continue;
        
        bool hover = inRect(g_mouseX, g_mouseY, boxX, iy, bW, itemH);
        bool selected = (originalIdx == modal.settingsSelectedItem);
        
        if (selected)
        {
          nvgBeginPath(vg); nvgRect(vg, boxX + 1, iy, bW - 2, itemH);
          nvgFillColor(vg, nvgRGBf(0.35f, 0.45f, 0.6f)); nvgFill(vg);
        }
        else if (hover)
        {
          nvgBeginPath(vg); nvgRect(vg, boxX + 1, iy, bW - 2, itemH);
          nvgFillColor(vg, nvgRGBf(0.3f, 0.3f, 0.3f)); nvgFill(vg);
        }
        
        if (hover && g_mouseClicked)
        {
          modal.fontIdx = originalIdx;
          modal.settingsDropdown = -1;
          g_mouseClicked = false;
          modal.applyFontPending = true;
        }
        
        nvgFillColor(vg, nvgRGBf(0.85f, 0.85f, 0.85f));
        std::string itemLabel = modal.availFonts[originalIdx];
        if (itemLabel != "Default (Embedded)")
        {
          itemLabel = std::filesystem::path(itemLabel).filename().string();
        }
        nvgText(vg, boxX + 8.0f, iy + itemH * 0.5f, truncateToWidth(vg, itemLabel, bW - 16.0f).c_str(), nullptr);
      }
      nvgRestore(vg);
    }
    else if (modal.settingsDropdown == 1)
    {
      float listY = sizeY + bH * 0.5f;
      float itemH = 24.0f;
      nvgBeginPath(vg); nvgRoundedRect(vg, boxX, listY, bW, modal.availSizes.size() * itemH, 3.0f);
      nvgFillColor(vg, nvgRGBf(0.2f, 0.2f, 0.2f)); nvgFill(vg);
      nvgStrokeColor(vg, nvgRGBf(0.35f, 0.35f, 0.35f)); nvgStroke(vg);
      for (size_t i = 0; i < modal.availSizes.size(); i++)
      {
        float iy = listY + i * itemH;
        if (inRect(g_mouseX, g_mouseY, boxX, iy, bW, itemH))
        {
          nvgBeginPath(vg); nvgRect(vg, boxX + 1, iy, bW - 2, itemH);
          nvgFillColor(vg, nvgRGBf(0.3f, 0.3f, 0.3f)); nvgFill(vg);
          if (g_mouseClicked)
          {
            modal.sizeIdx = i;
            modal.settingsDropdown = -1;
            g_mouseClicked = false;
            g_fontSize = static_cast<float>(std::atof(modal.availSizes[i].c_str()));
            g_rowHeight = g_fontSize + 10.0f;
            saveConfig(app);
          }
        }
        nvgFillColor(vg, nvgRGBf(0.85f, 0.85f, 0.85f));
        nvgText(vg, boxX + 8.0f, iy + itemH * 0.5f, modal.availSizes[i].c_str(), nullptr);
      }
    }
  }
  else
  {
  if (modal.type == ModalType::Properties)
  {
    const int perms[9] = {S_IRUSR, S_IWUSR, S_IXUSR,
                          S_IRGRP, S_IWGRP, S_IXGRP,
                          S_IROTH, S_IWOTH, S_IXOTH};
    const char* scopeNames[3] = {"User", "Group", "Other"};
    const char* bitNames[3] = {"r", "w", "x"};
    const float labelW = 56.0f;
    const float boxW2 = 30.0f;
    const float boxGap = 6.0f;
    const float gridX = px + 24.0f + labelW;
    const float rowH = 30.0f;
    float gy = py + 50.0f + messageH + 16.0f;

    nvgFontSize(vg, g_fontSize);
    nvgFillColor(vg, nvgRGBf(0.85f, 0.85f, 0.85f));
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    nvgText(vg, px + 24.0f, gy + rowH * 0.5f, "Name:", nullptr);
    nvgText(vg, gridX, gy + rowH * 0.5f,
            truncateToWidth(vg, modal.propsName, boxW - 24.0f - labelW - 16.0f).c_str(), nullptr);
    gy += rowH;

    nvgFillColor(vg, nvgRGBf(0.85f, 0.85f, 0.85f));
    nvgText(vg, px + 24.0f, gy + rowH * 0.5f, "Permissions:", nullptr);

    for (int row = 0; row < 3; row++)
    {
      float ry = gy + static_cast<float>(row) * rowH;
      nvgFillColor(vg, nvgRGBf(0.85f, 0.85f, 0.85f));
      nvgText(vg, gridX + boxW2 + boxGap * 2.0f, ry + rowH * 0.5f,
              scopeNames[static_cast<size_t>(row)], nullptr);
      const float boxStartX = gridX + boxW2 * 3.0f + boxGap * 4.0f;
      for (int col = 0; col < 3; col++)
      {
        const int bit = perms[static_cast<size_t>(row * 3 + col)];
        const bool on = (modal.propsMode & static_cast<unsigned int>(bit)) != 0;
        const float bx = boxStartX + static_cast<float>(col) * (boxW2 + boxGap);
        const bool hover = inRect(g_mouseX, g_mouseY, bx, ry, boxW2, rowH);
        if (hover && g_mouseClicked)
        {
          modal.propsMode = toggleModeBit(modal.propsMode, bit, !on);
          modal.propsDirty = true;
          g_mouseClicked = false;
        }
        nvgBeginPath(vg);
        nvgRoundedRect(vg, bx, ry, boxW2, rowH, 3.0f);
        if (on)
        {
          nvgFillColor(vg, nvgRGBf(0.35f, 0.55f, 0.85f));
        }
        else
        {
          nvgFillColor(vg, nvgRGBf(0.15f, 0.15f, 0.15f));
        }
        nvgFill(vg);
        nvgStrokeColor(vg, hover ? nvgRGBf(0.6f, 0.6f, 0.6f) : nvgRGBf(0.35f, 0.35f, 0.35f));
        nvgStrokeWidth(vg, 1.0f);
        nvgStroke(vg);
        nvgFillColor(vg, on ? nvgRGBf(0.97f, 0.97f, 0.97f) : nvgRGBf(0.55f, 0.55f, 0.55f));
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgText(vg, bx + boxW2 * 0.5f, ry + rowH * 0.5f, bitNames[static_cast<size_t>(col)], nullptr);
      }
    }

    gy += 3.0f * rowH;
    char octalBuf[16];
    std::snprintf(octalBuf, sizeof(octalBuf), "%s%04o",
                  modal.propsIsDirectory ? "d" : "-", modal.propsMode & 07777u);
    nvgFillColor(vg, nvgRGBf(0.7f, 0.7f, 0.7f));
    nvgText(vg, gridX, gy + rowH * 0.5f, octalBuf, nullptr);
  }

    nvgFontSize(vg, g_fontSize);
    nvgFillColor(vg, nvgRGBf(0.85f, 0.85f, 0.85f));
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_TOP);
    nvgTextBox(vg, px + 16.0f, py + 50.0f, boxW - 32.0f, modal.message.c_str(), nullptr);
  }

  float by = py + boxH - kModalBtnH - 16.0f;
  ModalResult clicked = ModalResult::None;

  if (modal.type == ModalType::Confirm || modal.type == ModalType::Properties)
  {
    float total = kModalBtnW * 2.0f + kModalBtnGap;
    float bx = px + (boxW - total) * 0.5f;

    bool hoverNo = inRect(g_mouseX, g_mouseY, bx, by, kModalBtnW, kModalBtnH);
    if (hoverNo)
    {
      modal.focus = 0;
    }
    drawModalButton(vg, bx, by, kModalBtnW, kModalBtnH,
                    (modal.type == ModalType::Properties) ? "Cancel" : "No",
                    hoverNo, modal.focus == 0);
    if (hoverNo && g_mouseClicked)
    {
      clicked = ModalResult::No;
    }
    bx += kModalBtnW + kModalBtnGap;

    bool hoverYes = inRect(g_mouseX, g_mouseY, bx, by, kModalBtnW, kModalBtnH);
    if (hoverYes)
    {
      modal.focus = 1;
    }
    drawModalButton(vg, bx, by, kModalBtnW, kModalBtnH,
                    (modal.type == ModalType::Properties) ? "Apply" : "Yes",
                    hoverYes, modal.focus == 1);
    if (hoverYes && g_mouseClicked)
    {
      clicked = ModalResult::Yes;
    }
  }
  else
  {
    float bx = px + (boxW - kModalBtnW) * 0.5f;
    bool hoverOk = inRect(g_mouseX, g_mouseY, bx, by, kModalBtnW, kModalBtnH);
    if (hoverOk)
    {
      modal.focus = 0;
    }
    drawModalButton(vg, bx, by, kModalBtnW, kModalBtnH, "OK", hoverOk, modal.focus == 0);
    if (hoverOk && g_mouseClicked)
    {
      clicked = ModalResult::Ok;
    }
  }

  if (clicked != ModalResult::None)
  {
    modal.result = clicked;
    modal.active = false;
  }
}

static constexpr float kInputWidth  = 520.0f;
static constexpr float kInputHeight = 170.0f;

/**
 * @brief Draws the active text input dialog and updates its result on click.
 * @param vg NanoVG context.
 * @param t  Text input state to render and mutate.
 * @param w  Window width.
 * @param h  Window height.
 */
static void drawTextInput(NVGcontext* vg, TextInput& t, float w, float h)
{
  if (!t.active)
  {
    return;
  }

  nvgBeginPath(vg);
  nvgRect(vg, 0.0f, 0.0f, w, h);
  nvgFillColor(vg, nvgRGBAf(0.0f, 0.0f, 0.0f, 0.55f));
  nvgFill(vg);

  float px = (w - kInputWidth) * 0.5f;
  float py = (h - kInputHeight) * 0.5f;

  nvgBeginPath(vg);
  nvgRoundedRect(vg, px, py, kInputWidth, kInputHeight, 6.0f);
  nvgFillColor(vg, nvgRGBf(0.22f, 0.22f, 0.22f));
  nvgFill(vg);
  nvgStrokeColor(vg, nvgRGBf(0.1f, 0.1f, 0.1f));
  nvgStrokeWidth(vg, 1.0f);
  nvgStroke(vg);

  nvgFontFaceId(vg, g_activeFontId);
  nvgFontSize(vg, g_fontSize + 1.0f);
  nvgFillColor(vg, nvgRGBf(0.95f, 0.95f, 0.95f));
  nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
  nvgText(vg, px + kInputWidth * 0.5f, py + 26.0f, t.label.c_str(), nullptr);

  const float fieldPad = 10.0f;
  float fx = px + fieldPad;
  float fy = py + 50.0f;
  float fw = kInputWidth - fieldPad * 2.0f;
  float fh = 30.0f;

  nvgBeginPath(vg);
  nvgRoundedRect(vg, fx, fy, fw, fh, 3.0f);
  nvgFillColor(vg, nvgRGBf(0.15f, 0.15f, 0.15f));
  nvgFill(vg);
  nvgStrokeColor(vg, nvgRGBf(0.35f, 0.35f, 0.35f));
  nvgStrokeWidth(vg, 1.0f);
  nvgStroke(vg);

  nvgFontSize(vg, g_fontSize);
  nvgFillColor(vg, nvgRGBf(0.95f, 0.95f, 0.95f));
  nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
  const float textPad = 8.0f;
  const float textAreaX = fx + textPad;
  const float textAreaW = fw - textPad * 2.0f;
  float textY = fy + fh * 0.5f;

  float bounds[4];
  std::string upToCursor = t.value.substr(0, t.cursor);
  nvgTextBounds(vg, 0.0f, 0.0f, upToCursor.c_str(), nullptr, bounds);
  const float cursorOff = bounds[2] - bounds[0];
  float scrollX = 0.0f;
  if (cursorOff > textAreaW - 4.0f)
  {
    scrollX = cursorOff - (textAreaW - 4.0f);
  }

  nvgSave(vg);
  nvgScissor(vg, fx + 2.0f, fy + 2.0f, fw - 4.0f, fh - 4.0f);
  const float textX = textAreaX - scrollX;

  const size_t selStart = std::min(t.cursor, t.anchor);
  const size_t selEnd = std::max(t.cursor, t.anchor);
  if (selStart < selEnd)
  {
    std::string beforeSel = t.value.substr(0, selStart);
    nvgTextBounds(vg, 0.0f, 0.0f, beforeSel.c_str(), nullptr, bounds);
    const float selStartX = textX + (bounds[2] - bounds[0]);
    std::string upToSelEnd = t.value.substr(0, selEnd);
    nvgTextBounds(vg, 0.0f, 0.0f, upToSelEnd.c_str(), nullptr, bounds);
    const float selEndX = textX + (bounds[2] - bounds[0]);
    nvgBeginPath(vg);
    nvgRect(vg, selStartX, fy + 4.0f, selEndX - selStartX, fh - 8.0f);
    nvgFillColor(vg, nvgRGBAf(0.35f, 0.55f, 0.85f, 0.6f));
    nvgFill(vg);
  }

  nvgFillColor(vg, nvgRGBf(0.95f, 0.95f, 0.95f));
  nvgText(vg, textX, textY, t.value.c_str(), nullptr);

  const float cursorX = textX + cursorOff;
  nvgBeginPath(vg);
  nvgMoveTo(vg, cursorX, fy + 5.0f);
  nvgLineTo(vg, cursorX, fy + fh - 5.0f);
  nvgStrokeColor(vg, nvgRGBf(0.9f, 0.9f, 0.9f));
  nvgStrokeWidth(vg, 1.5f);
  nvgStroke(vg);
  nvgRestore(vg);

  float by = py + kInputHeight - kModalBtnH - 16.0f;
  float total = kModalBtnW * 2.0f + kModalBtnGap;
  float bx = px + (kInputWidth - total) * 0.5f;

  bool hoverCancel = inRect(g_mouseX, g_mouseY, bx, by, kModalBtnW, kModalBtnH);
  drawModalButton(vg, bx, by, kModalBtnW, kModalBtnH, "Cancel", hoverCancel);
  if (hoverCancel && g_mouseClicked)
  {
    t.result = TextInputResult::Cancel;
    t.active = false;
    return;
  }
  bx += kModalBtnW + kModalBtnGap;

  bool hoverOk = inRect(g_mouseX, g_mouseY, bx, by, kModalBtnW, kModalBtnH);
  drawModalButton(vg, bx, by, kModalBtnW, kModalBtnH, "OK", hoverOk);
  if (hoverOk && g_mouseClicked)
  {
    t.result = TextInputResult::Ok;
    t.active = false;
  }
}

/**
 * @brief Truncates @p text to fit inside @p maxWidth, appending "..." when needed.
 * @param vg       NanoVG context (for text measurement).
 * @param text     Text to truncate.
 * @param maxWidth Maximum allowed width in pixels.
 * @return Possibly-truncated string.
 */
static std::string truncateToWidth(NVGcontext* vg, const std::string& text, float maxWidth);

/**
 * @brief Draws the tab bar, handles tab clicks, close buttons, and the + button.
 * @param vg  NanoVG context.
 * @param app Application state.
 * @param w   Window width.
 */
static void drawTabBar(NVGcontext* vg, AppState& app, float w)
{
  bndBackground(vg, 0.0f, 0.0f, w, kTabBarHeight);

  nvgFontFaceId(vg, g_activeFontId);
  nvgFontSize(vg, g_fontSize - 1.0f);
  nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

  const float tabH = kTabBarHeight - 4.0f;
  const float tabY = 2.0f;
  const float padX = 10.0f;
  const float gap = 2.0f;
  const float closeReserve = 18.0f;
  const float maxTabW = 200.0f;
  const float minTabW = 70.0f;
  const float plusW = 24.0f;
  const float plusGap = 4.0f;

  const int tabCount = static_cast<int>(app.tabs.size());

  std::vector<float> tabWidths;
  tabWidths.reserve(static_cast<size_t>(tabCount));
  float totalW = 0.0f;
  for (int i = 0; i < tabCount; i++)
  {
    std::string label = tabLabelFor(app, i);
    float bounds[4];
    nvgTextBounds(vg, 0.0f, 0.0f, label.c_str(), nullptr, bounds);
    float textW = bounds[2] - bounds[0];
    float tabW = textW + padX * 2.0f + closeReserve;
    if (tabW > maxTabW)
    {
      tabW = maxTabW;
    }
    if (tabW < minTabW)
    {
      tabW = minTabW;
    }
    tabWidths.push_back(tabW);
    totalW += tabW + gap;
  }

  const float barLeft = kPadX;
  const float barRight = w - kPadX - plusW - plusGap;
  const float availW = barRight - barLeft;
  if (availW <= 0.0f)
  {
    return;
  }

  float maxScroll = totalW - availW;
  if (maxScroll < 0.0f)
  {
    maxScroll = 0.0f;
  }
  if (app.tabScrollOffset < 0.0f)
  {
    app.tabScrollOffset = 0.0f;
  }
  if (app.tabScrollOffset > maxScroll)
  {
    app.tabScrollOffset = maxScroll;
  }

  if (app.tabScrollToActive && tabCount > 0)
  {
    float activeX = 0.0f;
    for (int i = 0; i < app.activeTab && i < tabCount; i++)
    {
      activeX += tabWidths[static_cast<size_t>(i)] + gap;
    }
    float activeW = (app.activeTab >= 0 && app.activeTab < tabCount)
      ? tabWidths[static_cast<size_t>(app.activeTab)] : 0.0f;
    if (activeX < app.tabScrollOffset)
    {
      app.tabScrollOffset = activeX;
    }
    if (activeX + activeW > app.tabScrollOffset + availW)
    {
      app.tabScrollOffset = activeX + activeW - availW;
    }
    if (app.tabScrollOffset < 0.0f)
    {
      app.tabScrollOffset = 0.0f;
    }
    if (app.tabScrollOffset > maxScroll)
    {
      app.tabScrollOffset = maxScroll;
    }
    app.tabScrollToActive = false;
  }

  nvgSave(vg);
  nvgScissor(vg, barLeft, 0.0f, availW, kTabBarHeight);

  float x = barLeft - app.tabScrollOffset;
  int closeIndex = -1;
  int switchTo = -1;

  for (int i = 0; i < tabCount; i++)
  {
    float tabW = tabWidths[static_cast<size_t>(i)];
    std::string label = tabLabelFor(app, i);
    float maxTextW = tabW - padX * 2.0f - closeReserve;
    if (maxTextW < 0.0f)
    {
      maxTextW = 0.0f;
    }
    std::string shown = truncateToWidth(vg, label, maxTextW);

    bool active = (i == app.activeTab);
    bool visible = (x + tabW > barLeft) && (x < barRight);
    bool hover = visible && inRect(g_mouseX, g_mouseY, x, tabY, tabW, tabH);
    bool closeHover = false;
    float closeX = x + tabW - closeReserve + 4.0f;
    if (hover)
    {
      closeHover = inRect(g_mouseX, g_mouseY, closeX, tabY + 4.0f, 12.0f, tabH - 8.0f);
    }

    nvgBeginPath(vg);
    nvgRoundedRect(vg, x, tabY, tabW, tabH, 4.0f);
    if (active)
    {
      nvgFillColor(vg, nvgRGBf(0.28f, 0.28f, 0.28f));
    }
    else if (hover)
    {
      nvgFillColor(vg, nvgRGBf(0.22f, 0.22f, 0.22f));
    }
    else
    {
      nvgFillColor(vg, nvgRGBf(0.18f, 0.18f, 0.18f));
    }
    nvgFill(vg);

    nvgFillColor(vg, active ? nvgRGBf(1.0f, 1.0f, 1.0f) : nvgRGBf(0.75f, 0.75f, 0.75f));
    nvgText(vg, x + padX, tabY + tabH * 0.5f, shown.c_str(), nullptr);

    if (tabCount > 1 && hover)
    {
      if (closeHover)
      {
        g_tooltip = "Close Tab (Ctrl+W)";
      }
      nvgFillColor(vg, closeHover ? nvgRGBf(1.0f, 0.4f, 0.4f) : nvgRGBf(0.7f, 0.7f, 0.7f));
      nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
      nvgText(vg, closeX + 6.0f, tabY + tabH * 0.5f, "x", nullptr);
      nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    }

    if (hover && g_mouseClicked)
    {
      if (closeHover && tabCount > 1)
      {
        closeIndex = i;
      }
      else
      {
        switchTo = i;
      }
    }

    x += tabW + gap;
  }

  nvgRestore(vg);

  const float plusX = w - kPadX - plusW;
  bool plusHover = inRect(g_mouseX, g_mouseY, plusX, tabY, plusW, tabH);
  if (plusHover)
  {
    g_tooltip = "New Tab (Ctrl+T)";
  }
  nvgBeginPath(vg);
  nvgRoundedRect(vg, plusX, tabY, plusW, tabH, 4.0f);
  nvgFillColor(vg, plusHover ? nvgRGBf(0.3f, 0.3f, 0.3f) : nvgRGBf(0.2f, 0.2f, 0.2f));
  nvgFill(vg);
  nvgFillColor(vg, nvgRGBf(0.85f, 0.85f, 0.85f));
  nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
  nvgText(vg, plusX + plusW * 0.5f, tabY + tabH * 0.5f, "+", nullptr);
  nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

  bool newTabRequested = (plusHover && g_mouseClicked);

  if (closeIndex >= 0)
  {
    closeTab(app, closeIndex);
  }
  else if (switchTo >= 0)
  {
    switchTab(app, switchTo);
  }
  else if (newTabRequested)
  {
    createNewTab(app);
  }
}

/**
 * @brief Draws the toolbar (sidebar/preview toggles, navigation, breadcrumb, filter box).
 * @param vg  NanoVG context.
 * @param app Application state.
 * @param w   Window width.
 */

static void drawTopBar(NVGcontext* vg, AppState& app, float w)
{
  FileManager& fm = app.fm;
  bndBackground(vg, 0.0f, kTabBarHeight, w, kToolBarHeight);
  float x = kPadX;

  {
    const bool hover = inRect(g_mouseX, g_mouseY, x, kBtnY, kBtnSize, kBtnSize);
    bndToolButton(vg, x, kBtnY, kBtnSize, kBtnSize, BND_CENTER,
                  hover ? BND_HOVER : BND_DEFAULT,
                  BND_ICON_SCRIPT, "");
    if (hover)
    {
      g_tooltip = "Settings";
    }
    if (hover && g_mouseClicked)
    {
      scanFonts(app);
      app.modal.openSettings();
    }
  }
  x += kBtnSize + kBtnGap;

  {
    const bool toggleHover = inRect(g_mouseX, g_mouseY, x, kBtnY, kBtnSize, kBtnSize);
    nvgBeginPath(vg);
    nvgRoundedRect(vg, x, kBtnY, kBtnSize, kBtnSize, 4.0f);
    nvgFillColor(vg, toggleHover ? nvgRGBf(0.30f, 0.30f, 0.30f)
                                 : nvgRGBf(0.20f, 0.20f, 0.20f));
    nvgFill(vg);
    nvgStrokeColor(vg, nvgRGBf(0.10f, 0.10f, 0.10f));
    nvgStrokeWidth(vg, 1.0f);
    nvgStroke(vg);

    const float cx = x + kBtnSize * 0.5f;
    const float cy = kBtnY + kBtnSize * 0.5f;
    const float lw = 14.0f;
    const float lgap = 4.0f;
    nvgBeginPath(vg);
    nvgMoveTo(vg, cx - lw * 0.5f, cy - lgap);
    nvgLineTo(vg, cx + lw * 0.5f, cy - lgap);
    nvgMoveTo(vg, cx - lw * 0.5f, cy);
    nvgLineTo(vg, cx + lw * 0.5f, cy);
    nvgMoveTo(vg, cx - lw * 0.5f, cy + lgap);
    nvgLineTo(vg, cx + lw * 0.5f, cy + lgap);
    nvgStrokeColor(vg, nvgRGBf(0.88f, 0.88f, 0.88f));
    nvgStrokeWidth(vg, 2.0f);
    nvgStroke(vg);

    if (toggleHover)
    {
      g_tooltip = "Toggle Sidebar (Ctrl+B)";
    }
    if (toggleHover && g_mouseClicked)
    {
      app.sidebarVisible = !app.sidebarVisible;
      saveConfig(app);
    }
  }
  x += kBtnSize + kBtnGap;

  {
    const bool toggleHover = inRect(g_mouseX, g_mouseY, x, kBtnY, kBtnSize, kBtnSize);
    nvgBeginPath(vg);
    nvgRoundedRect(vg, x, kBtnY, kBtnSize, kBtnSize, 4.0f);
    nvgFillColor(vg, toggleHover ? nvgRGBf(0.30f, 0.30f, 0.30f)
                                 : nvgRGBf(0.20f, 0.20f, 0.20f));
    nvgFill(vg);
    nvgStrokeColor(vg, nvgRGBf(0.10f, 0.10f, 0.10f));
    nvgStrokeWidth(vg, 1.0f);
    nvgStroke(vg);

    const float cx = x + kBtnSize * 0.5f;
    const float cy = kBtnY + kBtnSize * 0.5f;
    const float rw = 16.0f;
    const float rh = 12.0f;

    nvgBeginPath(vg);
    nvgRect(vg, cx - rw * 0.5f, cy - rh * 0.5f, rw, rh);
    nvgStrokeColor(vg, nvgRGBf(0.88f, 0.88f, 0.88f));
    nvgStrokeWidth(vg, 1.5f);
    nvgStroke(vg);

    nvgBeginPath(vg);
    nvgMoveTo(vg, cx, cy - rh * 0.5f);
    nvgLineTo(vg, cx, cy + rh * 0.5f);
    nvgStroke(vg);

    if (app.previewVisible)
    {
      nvgBeginPath(vg);
      nvgRect(vg, cx, cy - rh * 0.5f, rw * 0.5f, rh);
      nvgFillColor(vg, nvgRGBf(0.88f, 0.88f, 0.88f));
      nvgFill(vg);
    }

    if (toggleHover)
    {
      g_tooltip = "Toggle Preview (F3)";
    }
    if (toggleHover && g_mouseClicked)
    {
      app.previewVisible = !app.previewVisible;
      saveConfig(app);
    }
  }
  x += kBtnSize + kBtnGap;
  {
    const bool toggleHover = inRect(g_mouseX, g_mouseY, x, kBtnY, kBtnSize, kBtnSize);
    nvgBeginPath(vg);
    nvgRoundedRect(vg, x, kBtnY, kBtnSize, kBtnSize, 4.0f);
    nvgFillColor(vg, toggleHover ? nvgRGBf(0.30f, 0.30f, 0.30f)
                                 : nvgRGBf(0.20f, 0.20f, 0.20f));
    nvgFill(vg);
    nvgStrokeColor(vg, nvgRGBf(0.10f, 0.10f, 0.10f));
    nvgStrokeWidth(vg, 1.0f);
    nvgStroke(vg);

    const float cx = x + kBtnSize * 0.5f;
    const float cy = kBtnY + kBtnSize * 0.5f;
    const float cardW = 6.0f;
    const float cardH = 6.0f;
    const float gapW = 2.0f;
    const float gapH = 2.0f;
    const float gridW = cardW * 2.0f + gapW;
    const float gridH = cardH * 2.0f + gapH;
    const float startX = cx - gridW * 0.5f;
    const float startY = cy - gridH * 0.5f;

    nvgBeginPath(vg);
    for (int r = 0; r < 2; r++)
    {
      for (int c = 0; c < 2; c++)
      {
        float tx = startX + c * (cardW + gapW);
        float ty = startY + r * (cardH + gapH);
        nvgRect(vg, tx, ty, cardW, cardH);
      }
    }
    nvgStrokeColor(vg, nvgRGBf(0.88f, 0.88f, 0.88f));
    nvgStrokeWidth(vg, 1.0f);
    nvgStroke(vg);

    if (toggleHover)
    {
      g_tooltip = app.gridView ? "List View" : "Grid View";
    }
    if (toggleHover && g_mouseClicked)
    {
      app.gridView = !app.gridView;
      saveConfig(app);
    }
  }
  x += kBtnSize + kBtnGap;

  bool homeHover = inRect(g_mouseX, g_mouseY, x, kBtnY, kBtnSize, kBtnSize);
  bndToolButton(vg, x, kBtnY, kBtnSize, kBtnSize, BND_CENTER,
                homeHover ? BND_HOVER : BND_DEFAULT,
                BND_ICON_DISK_DRIVE, "");
  if (homeHover)
  {
    g_tooltip = "Home";
  }
  if (homeHover && g_mouseClicked)
  {
    const char* home = std::getenv("HOME");
    if (home != nullptr)
    {
      fm.setPath(home);
    }
  }
  x += kBtnSize + kBtnGap;
  x += 8.0f;

  const int icons[3] = {BND_ICON_TRIA_LEFT, BND_ICON_TRIA_RIGHT, BND_ICON_TRIA_UP};
  const bool enabled[3] = {fm.canGoBack(), fm.canGoForward(), true};
  int action = -1;
  for (int i = 0; i < 3; i++)
  {
    bool hover = inRect(g_mouseX, g_mouseY, x, kBtnY, kBtnSize, kBtnSize);
    BNDwidgetState st = BND_DEFAULT;
    if (enabled[i] && hover)
    {
      st = BND_HOVER;
    }
    bndToolButton(vg, x, kBtnY, kBtnSize, kBtnSize, BND_CENTER, st, icons[i], "");
    if (hover)
    {
      if (i == 0) g_tooltip = "Back";
      else if (i == 1) g_tooltip = "Forward";
      else if (i == 2) g_tooltip = "Up";
    }
    if (enabled[i] && hover && g_mouseClicked)
    {
      action = i;
    }
    x += kBtnSize + kBtnGap;
  }
  x += 8.0f;

  if (action == 0)
  {
    fm.goBack();
  }
  else if (action == 1)
  {
    fm.goForward();
  }
  else if (action == 2)
  {
    fm.goUp();
  }

  std::vector<std::pair<std::string, std::string>> crumbs;
  std::string path = fm.currentPath();
  crumbs.push_back(std::make_pair(std::string("/"), std::string("/")));
  std::string acc;
  size_t i = (!path.empty() && path[0] == '/') ? 1 : 0;
  while (i < path.size())
  {
    size_t j = path.find('/', i);
    if (j == std::string::npos)
    {
      j = path.size();
    }
    std::string seg = path.substr(i, j - i);
    if (!seg.empty())
    {
      acc = acc.empty() ? ("/" + seg) : (acc + "/" + seg);
      crumbs.push_back(std::make_pair(seg, acc));
    }
    i = j + 1;
  }

  nvgFontFaceId(vg, g_activeFontId);
  nvgFontSize(vg, g_fontSize);
  nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
  float cy = kTabBarHeight + kToolBarHeight * 0.5f;

  std::string navTo;
  const float filterBoxX = w - kFilterBoxW - kPadX;
  for (size_t k = 0; k < crumbs.size(); k++)
  {
    const bool isRoot = (k == 0);
    float segW;
    if (isRoot)
    {
      segW = kBtnSize;
    }
    else
    {
      float bounds[4];
      nvgTextBounds(vg, 0.0f, 0.0f, crumbs[k].first.c_str(), nullptr, bounds);
      segW = (bounds[2] - bounds[0]) + 12.0f;
    }
    if (filterBoxX > 0.0f && x + segW > filterBoxX)
    {
      break;
    }
    bool hover = inRect(g_mouseX, g_mouseY, x, kTabBarHeight, segW, kToolBarHeight);
    if (hover)
    {
      nvgBeginPath(vg);
      nvgRoundedRect(vg, x, kBtnY, segW, kBtnSize, 3.0f);
      nvgFillColor(vg, nvgRGBf(0.3f, 0.3f, 0.3f));
      nvgFill(vg);
    }
    if (isRoot)
    {
      bndIcon(vg, x + (segW - kIconSize) * 0.5f, cy - kIconSize * 0.5f,
              BND_ICON_DISK_DRIVE);
    }
    else
    {
      nvgFillColor(vg, nvgRGBf(0.9f, 0.9f, 0.9f));
      nvgText(vg, x + 6.0f, cy, crumbs[k].first.c_str(), nullptr);
    }
    if (hover)
    {
      g_tooltip = "Go to " + crumbs[k].second;
    }
    if (hover && g_mouseClicked)
    {
      navTo = crumbs[k].second;
    }
    x += segW;
    if (k + 1 < crumbs.size())
    {
      nvgFillColor(vg, nvgRGBf(0.5f, 0.5f, 0.5f));
      nvgText(vg, x, cy, "/", nullptr);
      float sb[4];
      nvgTextBounds(vg, 0.0f, 0.0f, "/", nullptr, sb);
      x += (sb[2] - sb[0]) + 4.0f;
    }
  }

  {
    const float historyBtnX = filterBoxX - kBtnSize - kBtnGap;
    const float historyBtnY = kTabBarHeight + (kToolBarHeight - kBtnSize) * 0.5f;
    const bool historyHover = inRect(g_mouseX, g_mouseY, historyBtnX, historyBtnY, kBtnSize, kBtnSize);

    nvgBeginPath(vg);
    nvgRoundedRect(vg, historyBtnX, historyBtnY, kBtnSize, kBtnSize, 4.0f);
    nvgFillColor(vg, historyHover ? nvgRGBf(0.30f, 0.30f, 0.30f) : nvgRGBf(0.20f, 0.20f, 0.20f));
    nvgFill(vg);
    nvgStrokeColor(vg, nvgRGBf(0.10f, 0.10f, 0.10f));
    nvgStrokeWidth(vg, 1.0f);
    nvgStroke(vg);

    const float hx = historyBtnX + kBtnSize * 0.5f;
    const float hy = historyBtnY + kBtnSize * 0.5f;
    const float r = 6.5f;
    nvgBeginPath(vg);
    nvgCircle(vg, hx, hy, r);
    nvgStrokeColor(vg, nvgRGBf(0.88f, 0.88f, 0.88f));
    nvgStrokeWidth(vg, 1.5f);
    nvgStroke(vg);

    nvgBeginPath(vg);
    nvgMoveTo(vg, hx, hy);
    nvgLineTo(vg, hx, hy - 4.5f);
    nvgStrokeColor(vg, nvgRGBf(0.88f, 0.88f, 0.88f));
    nvgStrokeWidth(vg, 1.5f);
    nvgStroke(vg);

    nvgBeginPath(vg);
    nvgMoveTo(vg, hx, hy);
    nvgLineTo(vg, hx + 3.0f, hy + 2.0f);
    nvgStrokeColor(vg, nvgRGBf(0.88f, 0.88f, 0.88f));
    nvgStrokeWidth(vg, 1.5f);
    nvgStroke(vg);

    if (historyHover)
    {
      g_tooltip = "Show History";
    }
    if (historyHover && g_mouseClicked)
    {
      app.historyModalVisible = true;
      g_mouseClicked = false;
    }
  }
  {
    const float filterBoxY = kTabBarHeight + (kToolBarHeight - kFilterBoxH) * 0.5f;
    bool filterHover = inRect(g_mouseX, g_mouseY, filterBoxX, filterBoxY, kFilterBoxW, kFilterBoxH);
    nvgBeginPath(vg);
    nvgRoundedRect(vg, filterBoxX, filterBoxY, kFilterBoxW, kFilterBoxH, 3.0f);
    nvgFillColor(vg, filterHover ? nvgRGBf(0.28f, 0.28f, 0.28f) : nvgRGBf(0.18f, 0.18f, 0.18f));
    nvgFill(vg);
    nvgStrokeColor(vg, nvgRGBf(0.3f, 0.3f, 0.3f));
    nvgStrokeWidth(vg, 1.0f);
    nvgStroke(vg);

    nvgFontFaceId(vg, g_activeFontId);
    nvgFontSize(vg, g_fontSize - 1.0f);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    const std::string& filterText = fm.filter();
    float filterTextY = filterBoxY + kFilterBoxH * 0.5f;
    nvgSave(vg);
    nvgScissor(vg, filterBoxX + 2.0f, filterBoxY, kFilterBoxW - 4.0f, kFilterBoxH);
    if (filterText.empty())
    {
      nvgFillColor(vg, nvgRGBf(0.5f, 0.5f, 0.5f));
      nvgText(vg, filterBoxX + 8.0f, filterTextY, "Filter...", nullptr);
    }
    else
    {
      nvgFillColor(vg, nvgRGBf(0.95f, 0.95f, 0.95f));
      nvgText(vg, filterBoxX + 8.0f, filterTextY, filterText.c_str(), nullptr);
    }
    nvgRestore(vg);

    if (filterHover)
    {
      g_tooltip = "Filter (Ctrl+F)";
    }
    if (filterHover && g_mouseClicked)
    {
      app.textInput.open("Filter", app.fm.filter());
      app.pendingInput = PendingInput::Filter;
    }
  }

  if (!navTo.empty())
  {
    fm.setPath(navTo);
  }
}

/**
 * @brief Draws a small triangular arrow used by sidebar section headers.
 * @param vg           NanoVG context.
 * @param cx           Center X.
 * @param cy           Center Y.
 * @param size         Bounding size in pixels.
 * @param pointingDown True to draw a downward-pointing triangle.
 */
static void drawTriangle(NVGcontext* vg, float cx, float cy, float size, bool pointingDown)
{
  float s = size * 0.5f;
  nvgBeginPath(vg);
  if (pointingDown)
  {
    nvgMoveTo(vg, cx - s, cy - s * 0.6f);
    nvgLineTo(vg, cx + s, cy - s * 0.6f);
    nvgLineTo(vg, cx,     cy + s * 0.6f);
  }
  else
  {
    nvgMoveTo(vg, cx - s * 0.6f, cy - s);
    nvgLineTo(vg, cx - s * 0.6f, cy + s);
    nvgLineTo(vg, cx + s * 0.6f, cy);
  }
  nvgClosePath(vg);
  nvgFillColor(vg, nvgRGBf(0.75f, 0.75f, 0.75f));
  nvgFill(vg);
}

/**
 * @brief Checks if a block device is removable (e.g., a USB drive).
 * @param devPath Absolute path to the device node (e.g., "/dev/sdb1").
 * @return True if the device is removable.
 */
static bool isRemovableDevice(const std::string& devPath)
{
  if (devPath.rfind("/dev/", 0) != 0)
  {
    return false;
  }
  std::string devName = devPath.substr(5);
  std::string baseDev = devName;
  while (!baseDev.empty() && std::isdigit(static_cast<unsigned char>(baseDev.back())))
  {
    baseDev.pop_back();
  }
  if (baseDev.empty())
  {
    return false;
  }
  std::string sysPath = "/sys/block/" + baseDev + "/removable";
  std::ifstream f(sysPath);
  if (f)
  {
    char c = 0;
    f >> c;
    return c == '1';
  }
  return false;
}

/**
 * @brief Polls /proc/mounts and updates the "Devices" sidebar section
 *        with currently mounted removable drives.
 * @param app Application state.
 */
static void updateRemovableDevices(AppState& app)
{
  static double lastCheck = 0.0;
  double now = glfwGetTime();
  if (now - lastCheck < 2.0)
  {
    return;
  }
  lastCheck = now;

  std::vector<Place> devices;
  std::ifstream mounts("/proc/mounts");
  if (mounts)
  {
    std::string line;
    while (std::getline(mounts, line))
    {
      size_t sp1 = line.find(' ');
      if (sp1 == std::string::npos)
      {
        continue;
      }
      size_t sp2 = line.find(' ', sp1 + 1);
      if (sp2 == std::string::npos)
      {
        continue;
      }
      std::string dev = line.substr(0, sp1);
      std::string mountPoint = line.substr(sp1 + 1, sp2 - sp1 - 1);

      if (!isRemovableDevice(dev))
      {
        continue;
      }

      std::string decoded;
      for (size_t i = 0; i < mountPoint.size(); i++)
      {
        if (mountPoint[i] == '\\' && i + 3 < mountPoint.size() &&
            mountPoint[i + 1] >= '0' && mountPoint[i + 1] <= '7' &&
            mountPoint[i + 2] >= '0' && mountPoint[i + 2] <= '7' &&
            mountPoint[i + 3] >= '0' && mountPoint[i + 3] <= '7')
        {
          int val = (mountPoint[i + 1] - '0') * 64 +
                    (mountPoint[i + 2] - '0') * 8 +
                    (mountPoint[i + 3] - '0');
          decoded.push_back(static_cast<char>(val));
          i += 3;
        }
        else
        {
          decoded.push_back(mountPoint[i]);
        }
      }

      std::filesystem::path mp(decoded);
      Place p;
      p.path = decoded;
      p.label = mp.filename().string();
      if (p.label.empty())
      {
        p.label = decoded;
      }
      p.icon = BND_ICON_DISK_DRIVE;
      devices.push_back(p);
    }
  }

  std::sort(devices.begin(), devices.end(),
    [](const Place& a, const Place& b)
    {
      return a.label < b.label;
    });

  Section* pDevices = nullptr;
  for (auto& s : app.sections)
  {
    if (s.key == "devices")
    {
      pDevices = &s;
      break;
    }
  }

  if (pDevices == nullptr && !devices.empty())
  {
    Section s;
    s.key = "devices";
    s.title = "Devices";
    auto it = app.sections.begin();
    while (it != app.sections.end() && it->key != "bookmarks")
    {
      ++it;
    }
    it = app.sections.insert(it, s);
    pDevices = &(*it);
  }

  if (pDevices != nullptr)
  {
    bool changed = pDevices->items.size() != devices.size();
    if (!changed)
    {
      for (size_t i = 0; i < devices.size(); i++)
      {
        if (pDevices->items[i].path != devices[i].path ||
            pDevices->items[i].label != devices[i].label)
        {
          changed = true;
          break;
        }
      }
    }
    if (changed)
    {
      pDevices->items = devices;
    }
  }
}

/**
 * @brief Draws the sidebar (Places and Bookmarks) and handles its clicks and scrolling.
 * @param vg       NanoVG context.
 * @param app      Application state.
 * @param h        Window height.
 * @param visibleW Currently visible width of the sidebar (for the slide animation).
 */
static void drawSidebar(NVGcontext* vg, AppState& app, float h, float visibleW)
{
  if (visibleW < 1.0f)
  {
    return;
  }
  const float shift = visibleW - kSidebarWidth;
  const float savedMouseX = g_mouseX;
  g_mouseX -= shift;

  nvgSave(vg);
  nvgTranslate(vg, shift, 0.0f);
  nvgScissor(vg, -shift, kTopBarHeight, visibleW, h - kTopBarHeight);

  bndBackground(vg, 0.0f, kTopBarHeight, kSidebarWidth, h - kTopBarHeight);

  FileManager& fm = app.fm;
  std::vector<Section>& sections = app.sections;

  const float headerH = 24.0f;
  const float itemH   = 26.0f;
  const float itemGap = 2.0f;
  const float itemX   = 8.0f;
  const float itemW   = kSidebarWidth - 16.0f;
  const float contentTop = kTopBarHeight + 6.0f;
  const float contentBottom = h - 4.0f;
  const float viewH = contentBottom - contentTop;

  float contentH = 0.0f;
  for (const auto& sec : sections)
  {
    if (sec.items.empty())
    {
      continue;
    }
    contentH += headerH + 2.0f;
    if (!sec.collapsed)
    {
      contentH += static_cast<float>(sec.items.size()) * (itemH + itemGap) + 6.0f;
    }
    else
    {
      contentH += 4.0f;
    }
  }
  float maxScroll = contentH - viewH;
  if (maxScroll < 0.0f)
  {
    maxScroll = 0.0f;
  }
  if (app.sidebarScrollY > maxScroll)
  {
    app.sidebarScrollY = maxScroll;
  }

  float y = contentTop - app.sidebarScrollY;
  std::string navTo;

  for (auto& sec : sections)
  {
    if (sec.items.empty())
    {
      continue;
    }

    bool headerHover = inRect(g_mouseX, g_mouseY, itemX, y, itemW, headerH);
    if (headerHover)
    {
      nvgBeginPath(vg);
      nvgRoundedRect(vg, itemX, y, itemW, headerH, 3.0f);
      nvgFillColor(vg, nvgRGBf(0.25f, 0.25f, 0.25f));
      nvgFill(vg);
    }

    const float triSize = 10.0f;
    float triCx = itemX + 6.0f + triSize * 0.5f;
    float triCy = y + headerH * 0.5f;
    drawTriangle(vg, triCx, triCy, triSize, !sec.collapsed);

    nvgFontFaceId(vg, g_activeFontId);
    nvgFontSize(vg, g_fontSize - 1.0f);
    nvgFillColor(vg, nvgRGBf(0.7f, 0.7f, 0.7f));
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    nvgText(vg, itemX + 6.0f + triSize + kIconGap, y + headerH * 0.5f,
            sec.title.c_str(), nullptr);

    if (headerHover && g_mouseClicked)
    {
      sec.collapsed = !sec.collapsed;
      g_sidebarDirty = true;
    }
    y += headerH + 2.0f;

    if (sec.collapsed)
    {
      y += 4.0f;
      continue;
    }

    for (const auto& p : sec.items)
    {
      bool hover   = inRect(g_mouseX, g_mouseY, itemX, y, itemW, itemH);
      bool current = (fm.currentPath() == p.path);
      BNDwidgetState st = BND_DEFAULT;
      if (current) st = BND_ACTIVE;
      else if (hover) st = BND_HOVER;
      nvgFontFaceId(vg, g_activeFontId);
      nvgFontSize(vg, g_fontSize - 1.0f);
      std::string shownLabel = truncateToWidth(vg, p.label, itemW - 40.0f);
      bndToolButton(vg, itemX, y, itemW, itemH, BND_LEFT, st, p.icon, shownLabel.c_str());
      if (hover && g_mouseClicked)
      {
        navTo = p.path;
      }
      y += itemH + itemGap;
    }
    y += 6.0f;
  }

  if (!navTo.empty())
  {
    fm.setPath(navTo);
  }

  if (maxScroll > 1.0f)
  {
    const float trackX = kSidebarWidth - 6.0f;
    const float trackW = 4.0f;
    const float trackY = contentTop;
    const float trackH = viewH;
    nvgBeginPath(vg);
    nvgRoundedRect(vg, trackX, trackY, trackW, trackH, 2.0f);
    nvgFillColor(vg, nvgRGBf(0.18f, 0.18f, 0.18f));
    nvgFill(vg);
    float thumbH = trackH * (viewH / contentH);
    if (thumbH < 20.0f)
    {
      thumbH = 20.0f;
    }
    float thumbY = trackY;
    if (maxScroll > 0.0f)
    {
      thumbY = trackY + (trackH - thumbH) * (app.sidebarScrollY / maxScroll);
    }
    nvgBeginPath(vg);
    nvgRoundedRect(vg, trackX, thumbY, trackW, thumbH, 2.0f);
    nvgFillColor(vg, nvgRGBf(0.45f, 0.45f, 0.45f));
    nvgFill(vg);
  }

  nvgRestore(vg);
  g_mouseX = savedMouseX;
}

/**
 * @brief Computes the X coordinate of the given column in the file list.
 * @param app   Application state (provides column widths).
 * @param listX X origin of the file list.
 * @param col   Column index.
 * @return X coordinate where the column's text begins.
 */
static float columnX(const AppState& app, float listX, int col)
{
  float x = listX + kPadX;
  for (int i = 0; i < col; i++)
  {
    x += app.colWidths[i];
  }
  return x;
}

/**
 * @brief Maps a column index to the corresponding SortField.
 * @param col Column index.
 * @return SortField used when the header of that column is clicked.
 */
static SortField columnSortField(int col)
{
  switch (col)
  {
    case 0: return SortField::Name;
    case 1: return SortField::Size;
    case 2: return SortField::Type;
    case 3: return SortField::Owner;
    case 4: return SortField::Permissions;
    case 5: return SortField::DateCreated;
    default: return SortField::DateModified;
  }
}

/**
 * @brief Returns the header label for a column index.
 * @param col Column index.
 * @return Static string with the column's label.
 */
static const char* columnLabel(int col)
{
  switch (col)
  {
    case 0: return " Name";
    case 1: return " Size";
    case 2: return " Type";
    case 3: return " Owner";
    case 4: return " Permissions";
    case 5: return " Created";
    default: return " Modified";
  }
}

/**
 * @brief Draws the sort direction arrow next to a column header.
 * @param vg        NanoVG context.
 * @param cx        Center X of the arrow.
 * @param cy        Center Y of the arrow.
 * @param ascending True for ascending order, false for descending.
 */
static void drawSortArrow(NVGcontext* vg, float cx, float cy, bool ascending)
{
  float s = 4.0f;
  nvgBeginPath(vg);
  if (ascending)
  {
    nvgMoveTo(vg, cx - s, cy + s * 0.6f);
    nvgLineTo(vg, cx + s, cy + s * 0.6f);
    nvgLineTo(vg, cx,     cy - s * 0.6f);
  }
  else
  {
    nvgMoveTo(vg, cx - s, cy - s * 0.6f);
    nvgLineTo(vg, cx + s, cy - s * 0.6f);
    nvgLineTo(vg, cx,     cy + s * 0.6f);
  }
  nvgClosePath(vg);
  nvgFillColor(vg, nvgRGBf(0.9f, 0.9f, 0.9f));
  nvgFill(vg);
}

/**
 * @brief Draws the file-list header row and handles column resize / sort clicks.
 * @param vg  NanoVG context.
 * @param app Application state.
 * @param x   Header X.
 * @param y   Header Y.
 * @param w   Header width.
 */
static void drawMainHeader(NVGcontext* vg, AppState& app, float x, float y, float w)
{
  bndBackground(vg, x, y, w, kHeaderHeight);

  const float sepTol = 4.0f;

  if (app.dragColumn >= 0)
  {
    if (!g_mouseDown)
    {
      app.dragColumn = -1;
      saveConfig(app);
    }
    else
    {
      float delta = g_mouseX - app.dragStartMouseX;
      float nw = app.dragStartWidth + delta;
      if (nw < kMinColWidth)
      {
        nw = kMinColWidth;
      }
      app.colWidths[app.dragColumn] = nw;
    }
  }

  float seps[6];
  {
    float cx = x + kPadX;
    for (int i = 0; i < 6; i++)
    {
      cx += app.colWidths[i];
      seps[i] = cx;
    }
  }

  int hoverSep = -1;
  if (g_mouseY >= y && g_mouseY < y + kHeaderHeight)
  {
    for (int i = 0; i < 6; i++)
    {
      if (g_mouseX >= seps[i] - sepTol && g_mouseX <= seps[i] + sepTol)
      {
        hoverSep = i;
        break;
      }
    }
  }
  app.hoveredSep = hoverSep;
  if (hoverSep >= 0 && g_mouseClicked && app.dragColumn < 0)
  {
    app.dragColumn = hoverSep;
    app.dragStartMouseX = g_mouseX;
    app.dragStartWidth = app.colWidths[hoverSep];
  }

  if (g_mouseClicked && app.dragColumn < 0 && hoverSep < 0 &&
      g_mouseY >= y && g_mouseY < y + kHeaderHeight)
  {
    float colX = x + kPadX;
    for (int i = 0; i < kNumCols; i++)
    {
      float left = colX;
      colX += app.colWidths[i];
      if (g_mouseX >= left && g_mouseX < colX)
      {
        SortField clickedField = columnSortField(i);
        if (app.fm.sortField() == clickedField)
        {
          app.fm.setSort(clickedField, !app.fm.sortAscending());
        }
        else
        {
          app.fm.setSort(clickedField, true);
        }
        saveConfig(app);
        break;
      }
    }
  }

  nvgFontFaceId(vg, g_activeFontId);
  nvgFontSize(vg, g_fontSize - 1.0f);
  nvgFillColor(vg, nvgRGBf(0.7f, 0.7f, 0.7f));
  nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
  float cy = y + kHeaderHeight * 0.5f;

  for (int i = 0; i < kNumCols; i++)
  {
    float textX = columnX(app, x, i);
    if (i == 0)
    {
      textX += kIconSize + kIconGap;
    }
    nvgText(vg, textX, cy, columnLabel(i), nullptr);
    if (app.fm.sortField() == columnSortField(i))
    {
      float bounds[4];
      nvgTextBounds(vg, 0.0f, 0.0f, columnLabel(i), nullptr, bounds);
      drawSortArrow(vg, textX + (bounds[2] - bounds[0]) + 8.0f, cy, app.fm.sortAscending());
    }
  }

  for (int i = 0; i < 6; i++)
  {
    bool active = (hoverSep == i || app.dragColumn == i);
    nvgBeginPath(vg);
    nvgMoveTo(vg, seps[i], y + 4.0f);
    nvgLineTo(vg, seps[i], y + kHeaderHeight - 4.0f);
    nvgStrokeColor(vg, active ? nvgRGBf(0.7f, 0.7f, 0.7f)
                              : nvgRGBf(0.35f, 0.35f, 0.35f));
    nvgStrokeWidth(vg, 1.0f);
    nvgStroke(vg);
  }
}

/**
 * @brief Truncates @p text to fit inside @p maxWidth, appending "..." when needed.
 * @param vg       NanoVG context (for text measurement).
 * @param text     Text to truncate.
 * @param maxWidth Maximum allowed width in pixels.
 * @return Possibly-truncated string.
 */
static std::string truncateToWidth(NVGcontext* vg, const std::string& text, float maxWidth)
{
  if (maxWidth <= 0.0f)
  {
    return std::string();
  }
  float bounds[4];
  nvgTextBounds(vg, 0.0f, 0.0f, text.c_str(), nullptr, bounds);
  if (bounds[2] - bounds[0] <= maxWidth)
  {
    return text;
  }
  const std::string ellipsis = "...";
  nvgTextBounds(vg, 0.0f, 0.0f, ellipsis.c_str(), nullptr, bounds);
  float ellipsisW = bounds[2] - bounds[0];
  float available = maxWidth - ellipsisW;
  if (available <= 0.0f)
  {
    return ellipsis;
  }
  size_t lo = 0;
  size_t hi = text.size();
  while (lo < hi)
  {
    size_t mid = (lo + hi + 1) / 2;
    std::string sub = text.substr(0, mid);
    nvgTextBounds(vg, 0.0f, 0.0f, sub.c_str(), nullptr, bounds);
    if (bounds[2] - bounds[0] <= available)
    {
      lo = mid;
    }
    else
    {
      hi = mid - 1;
    }
  }
  if (lo == 0)
  {
    return ellipsis;
  }
  return text.substr(0, lo) + ellipsis;
}

/**
 * @brief Returns the lowercase extension (without dot) of @p name, or an empty string.
 * @param name File name.
 * @return Lowercase extension without the leading dot.
 */
static std::string lowercaseExtension(const std::string& name)
{
  size_t dot = name.find_last_of('.');
  if (dot == std::string::npos || dot + 1 >= name.size())
  {
    return std::string();
  }
  std::string ext = name.substr(dot + 1);
  for (char& c : ext)
  {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return ext;
}

/**
 * @brief Tests whether @p ext is a supported image extension.
 * @param ext Lowercase extension without dot.
 * @return True if the extension can be previewed as an image.
 */
static bool isImageExtension(const std::string& ext)
{
  return ext == "png" || ext == "jpg" || ext == "jpeg" ||
         ext == "bmp" || ext == "gif" || ext == "tga"  ||
         ext == "psd" || ext == "hdr" || ext == "pic"  ||
         ext == "pnm";
}

/**
 * @brief Tests whether @p ext is a supported text extension.
 * @param ext Lowercase extension without dot.
 * @return True if the extension can be previewed or edited as text.
 */
static bool isTextExtension(const std::string& ext)
{
  return ext == "txt"  || ext == "md"   || ext == "log"  ||
         ext == "cpp"  || ext == "hpp"  || ext == "h"    ||
         ext == "c"    || ext == "cc"   || ext == "py"   ||
         ext == "sh"   || ext == "json" || ext == "xml"  ||
         ext == "yml"  || ext == "yaml" || ext == "toml" ||
         ext == "ini"  || ext == "cfg"  || ext == "conf" ||
         ext == "ts"   || ext == "js"   || ext == "rs"   ||
         ext == "go"   || ext == "java" || ext == "lua"  ||
         ext == "pl"   || ext == "rb"   || ext == "html" ||
         ext == "css";
}

/**
 * @brief Builds the absolute path of the currently focused entry.
 * @param app Application state.
 * @return Absolute path, or an empty string if nothing is selected.
 */
static std::string currentSelectionPath(const AppState& app)
{
  const auto& entries = app.fm.entries();
  if (app.selectedIndex < 0 || app.selectedIndex >= static_cast<int>(entries.size()))
  {
    return std::string();
  }
  return joinPath(app.fm.currentPath(), entries[app.selectedIndex].name);
}

/**
 * @brief Refreshes the preview panel's cached data based on the current selection.
 * @param app Application state.
 * @param vg  NanoVG context (used for image creation).
 */
static void updatePreview(AppState& app, NVGcontext* vg)
{
  if (app.editor.active)
  {
    if (app.previewImage >= 0)
    {
      nvgDeleteImage(vg, app.previewImage);
      app.previewImage = -1;
    }
    app.previewPath.clear();
    app.previewText.clear();
    return;
  }
  if (!app.previewVisible)
  {
    if (app.previewImage >= 0)
    {
      nvgDeleteImage(vg, app.previewImage);
      app.previewImage = -1;
    }
    app.previewPath.clear();
    app.previewText.clear();
    return;
  }
  std::string path = currentSelectionPath(app);
  if (path == app.previewPath)
  {
    return;
  }
  if (app.previewImage >= 0)
  {
    nvgDeleteImage(vg, app.previewImage);
    app.previewImage = -1;
  }
  app.previewText.clear();
  app.previewPath = path;
  if (path.empty())
  {
    return;
  }

  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec))
  {
    return;
  }
  std::filesystem::path p(path);
  std::string ext = lowercaseExtension(p.filename().string());
  if (isImageExtension(ext))
  {
    int img = nvgCreateImage(vg, path.c_str(), 0);
    if (img >= 0)
    {
      app.previewImage = img;
    }
    return;
  }
  if (!isTextExtension(ext))
  {
    return;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in)
  {
    return;
  }
  const size_t kMaxPreviewBytes = 64 * 1024;
  std::string buf;
  buf.resize(kMaxPreviewBytes);
  in.read(&buf[0], static_cast<std::streamsize>(kMaxPreviewBytes));
  buf.resize(static_cast<size_t>(in.gcount()));
  std::string cleaned;
  cleaned.reserve(buf.size());
  for (size_t i = 0; i < buf.size(); i++)
  {
    if (buf[i] != '\r')
    {
      cleaned.push_back(buf[i]);
    }
  }
  app.previewText = cleaned;
}

/**
 * @brief Draws the preview panel (image thumbnail or text excerpt).
 * @param vg  NanoVG context.
 * @param app Application state.
 * @param x   Panel X.
 * @param y   Panel Y.
 * @param w   Panel width.
 * @param h   Panel height.
 */
static void drawPreviewPanel(
  NVGcontext* vg,
  AppState& app,
  float x,
  float y,
  float w,
  float h)
{
  bndBackground(vg, x, y, w, h);

  const float handleW = 10.0f;
  const bool hoverHandle = inRect(g_mouseX, g_mouseY, x - handleW * 0.5f, y, handleW, h);

  GLFWwindow* curWin = glfwGetCurrentContext();
  if (curWin != nullptr)
  {
    if (hoverHandle || app.draggingPreview)
    {
      if (app.hresizeCursor == nullptr)
      {
        app.hresizeCursor = glfwCreateStandardCursor(GLFW_HRESIZE_CURSOR);
      }
      glfwSetCursor(curWin, app.hresizeCursor);
    }
    else
    {
      glfwSetCursor(curWin, nullptr);
    }
  }

  if (hoverHandle && g_mouseClicked)
  {
    app.draggingPreview = true;
  }
  if (app.draggingPreview)
  {
    if (!g_mouseDown)
    {
      app.draggingPreview = false;
      saveConfig(app);
    }
    else
    {
      float newWidth = (x + w) - g_mouseX;
      if (newWidth < 150.0f) newWidth = 150.0f;
      if (newWidth > x + w - 200.0f) newWidth = x + w - 200.0f;
      app.previewWidth = newWidth;
    }
  }

  if (app.previewAnim > 0.01f)
  {
    nvgBeginPath(vg);
    nvgRect(vg, x, y, 2.0f, h);
    nvgFillColor(vg, (hoverHandle || app.draggingPreview) ? nvgRGBf(0.5f, 0.5f, 0.5f) : nvgRGBf(0.2f, 0.2f, 0.2f));
    nvgFill(vg);
  }

  const float pad = 8.0f;
  const float headerH = 24.0f;

  nvgFontFaceId(vg, g_activeFontId);
  nvgFontSize(vg, g_fontSize - 1.0f);
  nvgFillColor(vg, nvgRGBf(0.7f, 0.7f, 0.7f));
  nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

  std::string title = "Preview";
  if (!app.previewPath.empty())
  {
    std::filesystem::path fp(app.previewPath);
    std::string name = fp.filename().string();
    if (!name.empty())
    {
      title = name;
    }
    else
    {
      title = app.previewPath;
    }
  }
  std::string shownTitle = truncateToWidth(vg, title, w - pad * 2.0f);
  nvgText(vg, x + pad, y + headerH * 0.5f, shownTitle.c_str(), nullptr);

  float contentY = y + headerH + pad;
  float contentH = h - headerH - pad * 2.0f;
  float contentW = w - pad * 2.0f;

  if (app.previewPath.empty())
  {
    nvgFillColor(vg, nvgRGBf(0.5f, 0.5f, 0.5f));
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    nvgText(vg, x + w * 0.5f, y + h * 0.5f, "No selection", nullptr);
    return;
  }

  if (app.previewImage >= 0)
  {
    int iw = 0;
    int ih = 0;
    nvgImageSize(vg, app.previewImage, &iw, &ih);
    if (iw > 0 && ih > 0)
    {
      float sx = contentW / static_cast<float>(iw);
      float sy = contentH / static_cast<float>(ih);
      float scale = sx < sy ? sx : sy;
      float dw = static_cast<float>(iw) * scale;
      float dh = static_cast<float>(ih) * scale;
      float dx = x + (w - dw) * 0.5f;
      float dy = contentY + (contentH - dh) * 0.5f;
      NVGpaint imgPaint = nvgImagePattern(vg, dx, dy, dw, dh, 0.0f, app.previewImage, 1.0f);
      nvgBeginPath(vg);
      nvgRect(vg, dx, dy, dw, dh);
      nvgFillPaint(vg, imgPaint);
      nvgFill(vg);
    }
    return;
  }

  if (!app.previewText.empty())
  {
    nvgSave(vg);
    nvgScissor(vg, x + pad, contentY, contentW, contentH);
    nvgFontSize(vg, g_fontSize - 2.0f);
    nvgFillColor(vg, nvgRGBf(0.85f, 0.85f, 0.85f));
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    float lineH = g_fontSize + 2.0f;
    int maxLines = static_cast<int>(contentH / lineH) + 1;
    int drawn = 0;
    float ty = contentY + lineH * 0.5f;
    size_t start = 0;
    while (start < app.previewText.size() && drawn < maxLines)
    {
      size_t nl = app.previewText.find('\n', start);
      if (nl == std::string::npos)
      {
        nl = app.previewText.size();
      }
      std::string line = app.previewText.substr(start, nl - start);
      std::string shown = truncateToWidth(vg, line, contentW);
      nvgText(vg, x + pad, ty, shown.c_str(), nullptr);
      ty += lineH;
      drawn++;
      start = nl + 1;
    }
    nvgRestore(vg);
    return;
  }

  nvgFillColor(vg, nvgRGBf(0.5f, 0.5f, 0.5f));
  nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
  nvgText(vg, x + w * 0.5f, y + h * 0.5f, "No preview available", nullptr);
}

/**
 * @brief Draws all visible file rows (stripes, selection, icons, and cell text).
 * @param vg  NanoVG context.
 * @param app Application state.
 * @param x   List X.
 * @param y   List Y.
 * @param w   List width.
 * @param h   List height.
 */
/**
 * @brief Draws all visible file entries as a grid.
 * @param vg  NanoVG context.
 * @param app Application state.
 * @param x   Grid X.
 * @param y   Grid Y.
 * @param w   Grid width.
 * @param h   Grid height.
 */
static void drawGridRows(NVGcontext* vg,
                         const AppState& app,
                         float x, float y, float w, float h)
{
  const auto& entries = app.fm.entries();
  const int count = static_cast<int>(entries.size());
  if (count == 0)
  {
    return;
  }

  const float pad = 10.0f;
  const float gap = 8.0f;
  const float cardW = 148.0f;
  const float cardH = 108.0f;

  if (w <= pad * 2.0f)
  {
    return;
  }

  int columns = static_cast<int>((w - pad * 2.0f + gap) / (cardW + gap));
  if (columns < 1)
  {
    columns = 1;
  }

  float innerW = w - pad * 2.0f;
  float gridW = static_cast<float>(columns) * cardW + static_cast<float>(columns - 1) * gap;
  if (gridW > innerW)
  {
    gridW = innerW;
  }
  float startX = x + pad + ((innerW - gridW) * 0.5f);
  float contentH = h - pad * 2.0f;
  int rows = static_cast<int>((contentH + gap) / (cardH + gap));
  if (rows < 1)
  {
    return;
  }

  int firstIndex = static_cast<int>(
    app.scrollOffset / (cardH + gap) * static_cast<float>(columns));
  if (firstIndex < 0)
  {
    firstIndex = 0;
  }
  int lastVisibleIndex = firstIndex + rows * columns - 1;
  if (lastVisibleIndex >= count)
  {
    lastVisibleIndex = count - 1;
  }

  nvgFontFaceId(vg, g_activeFontId);
  nvgFontSize(vg, g_fontSize - 2.0f);
  nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

  for (int i = firstIndex; i <= lastVisibleIndex && i < count; i++)
  {
    int pos = i - firstIndex;
    int col = pos % columns;
    int row = pos / columns;

    float cellX = startX + static_cast<float>(col) * (cardW + gap);
    float cellY = y + pad + static_cast<float>(row) * (cardH + gap);

    if (cellY > y + h)
    {
      break;
    }
    if (cellY + cardH < y)
    {
      continue;
    }

    const Entry& e = entries[static_cast<size_t>(i)];
    bool selected = isEntrySelected(app, i);
    bool hover = inRect(g_mouseX, g_mouseY, cellX, cellY, cardW, cardH);
    bool isTarget = app.isDragging && i == app.dragTargetIndex;
    bool isSource = app.isDragging && selected;

    nvgBeginPath(vg);
    nvgRoundedRect(vg, cellX, cellY, cardW, cardH, 6.0f);
    if (selected)
    {
      nvgFillColor(vg, app.theme.rowSelected);
    }
    else if (isTarget)
    {
      nvgFillColor(vg, nvgRGBAf(0.2f, 0.6f, 0.2f, 0.4f));
    }
    else if (isSource)
    {
      nvgFillColor(vg, nvgRGBAf(0.0f, 0.0f, 0.0f, 0.2f));
    }
    else if (hover)
    {
      nvgFillColor(vg, app.theme.rowHover);
    }
    else
    {
      nvgFillColor(vg, nvgRGBf(0.18f, 0.18f, 0.18f));
    }
    nvgFill(vg);
    nvgStrokeColor(vg, isTarget ? nvgRGBf(0.4f, 0.8f, 0.4f) : nvgRGBf(0.10f, 0.10f, 0.10f));
    nvgStrokeWidth(vg, isTarget ? 1.5f : 1.0f);
    nvgStroke(vg);

    bndIcon(vg, cellX + pad, cellY + pad, iconForEntry(e));

    std::string nameText = truncateToWidth(vg, e.name, cardW - pad * 2.0f);
    std::string typeText = truncateToWidth(vg, e.typeText, cardW - pad * 2.0f);
    std::string sizeText = truncateToWidth(vg, e.sizeText, cardW - pad * 2.0f);

    nvgFillColor(vg, app.theme.text);
    nvgText(vg, cellX + pad, cellY + cardH - 42.0f, nameText.c_str(), nullptr);
    nvgText(vg, cellX + pad, cellY + cardH - 22.0f, sizeText.c_str(), nullptr);
    nvgText(vg, cellX + pad, cellY + cardH - 4.0f, typeText.c_str(), nullptr);
  }
}
static void drawRows(NVGcontext* vg,
                     const AppState& app,
                     float x, float y, float w, float h)
{
  const auto& entries = app.fm.entries();

  nvgFontFaceId(vg, g_activeFontId);
  nvgFontSize(vg, g_fontSize - 1.0f);
  nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

  nvgSave(vg);
  nvgScissor(vg, x, y, w, h);
  for (size_t i = 0; i < entries.size(); i++)
  {
    float rowY = y + static_cast<float>(i) * g_rowHeight - app.scrollOffset;
    if (rowY + g_rowHeight < y)
    {
      continue;
    }
    if (rowY > y + h)
    {
      break;
    }
    if ((i % 2) == 0)
    {
      nvgBeginPath(vg);
      nvgRect(vg, x, rowY, w, g_rowHeight);
      nvgFillColor(vg, app.theme.rowStripe);
      nvgFill(vg);
    }
    bool selected = isEntrySelected(app, static_cast<int>(i));
    bool hover = inRect(g_mouseX, g_mouseY, x, rowY, w, g_rowHeight);
    bool isTarget = (app.isDragging && static_cast<int>(i) == app.dragTargetIndex);
    bool isSource = (app.isDragging && isEntrySelected(app, static_cast<int>(i)));

    if (selected)
    {
      nvgBeginPath(vg);
      nvgRect(vg, x, rowY, w, g_rowHeight);
      nvgFillColor(vg, app.theme.rowSelected);
      nvgFill(vg);
    }
    else if (hover)
    {
      nvgBeginPath(vg);
      nvgRect(vg, x, rowY, w, g_rowHeight);
      nvgFillColor(vg, app.theme.rowHover);
      nvgFill(vg);
    }

    if (isTarget)
    {
      nvgBeginPath(vg);
      nvgRect(vg, x, rowY, w, g_rowHeight);
      nvgFillColor(vg, nvgRGBAf(0.2f, 0.6f, 0.2f, 0.4f));
      nvgFill(vg);
      nvgStrokeColor(vg, nvgRGBf(0.4f, 0.8f, 0.4f));
      nvgStrokeWidth(vg, 1.5f);
      nvgStroke(vg);
    }
    else if (isSource)
    {
      nvgBeginPath(vg);
      nvgRect(vg, x, rowY, w, g_rowHeight);
      nvgFillColor(vg, nvgRGBAf(0.0f, 0.0f, 0.0f, 0.2f));
      nvgFill(vg);
    }
    const Entry& e = entries[i];
    float cy = rowY + g_rowHeight * 0.5f;
    float iconX = columnX(app, x, 0);
    float iconY = cy - kIconSize * 0.5f;
    bndIcon(vg, iconX, iconY, iconForEntry(e));

    const float cellPad = 4.0f;
    std::string nameText = truncateToWidth(vg, e.name,
                          app.colWidths[0] - kIconSize - kIconGap - cellPad);
    std::string sizeText = truncateToWidth(vg, e.sizeText,  app.colWidths[1] - cellPad);
    std::string typeText = truncateToWidth(vg, e.typeText,  app.colWidths[2] - cellPad);
    std::string ownerText = truncateToWidth(vg, e.ownerText, app.colWidths[3] - cellPad);
    std::string createdText = truncateToWidth(vg, e.createdText, app.colWidths[5] - cellPad);
    std::string modifiedText = truncateToWidth(vg, e.modifiedText, app.colWidths[6] - cellPad);

    nvgFillColor(vg, app.theme.text);
    nvgText(vg, iconX + kIconSize + kIconGap, cy, nameText.c_str(), nullptr);
    nvgText(vg, columnX(app, x, 1), cy, sizeText.c_str(), nullptr);
    nvgText(vg, columnX(app, x, 2), cy, typeText.c_str(), nullptr);
    nvgText(vg, columnX(app, x, 3), cy, ownerText.c_str(), nullptr);
    nvgText(vg, columnX(app, x, 4), cy, e.permText.c_str(), nullptr);
    nvgText(vg, columnX(app, x, 5), cy, createdText.c_str(), nullptr);
    nvgText(vg, columnX(app, x, 6), cy, modifiedText.c_str(), nullptr);
  }
  nvgRestore(vg);
}

/**
 * @brief Draws the integrated text editor overlay, including header buttons and cursor.
 * @param vg  NanoVG context.
 * @param app Application state.
 * @param x   Overlay X.
 * @param y   Overlay Y.
 * @param w   Overlay width.
 * @param h   Overlay height.
 */
static void drawEditor(NVGcontext* vg, AppState& app, float x, float y, float w, float h)
{
  Editor& ed = app.editor;

  nvgBeginPath(vg);
  nvgRect(vg, x, y, w, h);
  nvgFillColor(vg, nvgRGBf(0.12f, 0.12f, 0.12f));
  nvgFill(vg);

  if (ed.lines.empty())
  {
    ed.lines.push_back(std::string());
  }

  const float pad = 8.0f;
  const float headerH = 32.0f;
  const float lineH = g_fontSize + 4.0f;
  const float gutterW = 54.0f;

  nvgBeginPath(vg);
  nvgRect(vg, x, y, w, headerH);
  nvgFillColor(vg, nvgRGBf(0.18f, 0.18f, 0.18f));
  nvgFill(vg);

  nvgFontFaceId(vg, g_activeFontId);
  nvgFontSize(vg, g_fontSize - 1.0f);
  nvgFillColor(vg, nvgRGBf(0.9f, 0.9f, 0.9f));
  nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

  std::filesystem::path fp(ed.path);
  std::string label = fp.filename().string();
  if (label.empty())
  {
    label = ed.path;
  }
  if (ed.dirty)
  {
    label += " *";
  }
  float labelMaxW = w - pad * 2.0f - 200.0f;
  if (labelMaxW < 40.0f)
  {
    labelMaxW = 40.0f;
  }
  std::string shownLabel = truncateToWidth(vg, label, labelMaxW);
  nvgText(vg, x + pad, y + headerH * 0.5f, shownLabel.c_str(), nullptr);

  const float btnW = 70.0f;
  const float btnH = 22.0f;
  const float btnGap = 6.0f;
  float btnY = y + (headerH - btnH) * 0.5f;

  float closeX = x + w - pad - btnW;
  bool closeHover = inRect(g_mouseX, g_mouseY, closeX, btnY, btnW, btnH);
  drawModalButton(vg, closeX, btnY, btnW, btnH, "Close", closeHover, false);
  if (closeHover && g_mouseClicked)
  {
    if (ed.dirty)
    {
      app.modal.openConfirm("Unsaved Changes", "Save before closing?");
      app.pendingConfirm = PendingConfirm::EditorClose;
    }
    else
    {
      ed.active = false;
      ed.lines.clear();
      ed.path.clear();
    }
  }

  float saveX = closeX - btnW - btnGap;
  bool saveHover = inRect(g_mouseX, g_mouseY, saveX, btnY, btnW, btnH);
  drawModalButton(vg, saveX, btnY, btnW, btnH, "Save", saveHover, false);
  if (saveHover && g_mouseClicked)
  {
    if (saveEditorFile(ed.path, ed))
    {
      ed.dirty = false;
      app.toast.show("Saved");
    }
    else
    {
      app.modal.openInfo("Error", "Could not save file.");
    }
  }

  float contentY = y + headerH;
  float contentH = h - headerH;

  nvgBeginPath(vg);
  nvgRect(vg, x, contentY, w, contentH);
  nvgFillColor(vg, nvgRGBf(0.12f, 0.12f, 0.12f));
  nvgFill(vg);

  int maxLines = static_cast<int>((contentH - pad * 2.0f) / lineH);
  if (maxLines < 1)
  {
    maxLines = 1;
  }
  ed.visibleLines = maxLines;

  if (ed.cursorLine < ed.scrollLine)
  {
    ed.scrollLine = ed.cursorLine;
  }
  if (ed.cursorLine >= ed.scrollLine + maxLines)
  {
    ed.scrollLine = ed.cursorLine - maxLines + 1;
  }
  if (ed.scrollLine < 0)
  {
    ed.scrollLine = 0;
  }
  int maxScroll = static_cast<int>(ed.lines.size()) - maxLines;
  if (maxScroll < 0)
  {
    maxScroll = 0;
  }
  if (ed.scrollLine > maxScroll)
  {
    ed.scrollLine = maxScroll;
  }

  nvgSave(vg);
  nvgScissor(vg, x, contentY, w, contentH);

  nvgFontSize(vg, g_fontSize - 1.0f);

  for (int i = 0; i < maxLines; i++)
  {
    int lineIdx = ed.scrollLine + i;
    if (lineIdx >= static_cast<int>(ed.lines.size()))
    {
      break;
    }
    float lineY = contentY + pad + static_cast<float>(i) * lineH + lineH * 0.5f;

    char numBuf[16];
    std::snprintf(numBuf, sizeof(numBuf), "%4d", lineIdx + 1);
    nvgFillColor(vg, nvgRGBf(0.45f, 0.45f, 0.45f));
    nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
    nvgText(vg, x + gutterW - 8.0f, lineY, numBuf, nullptr);

    nvgFillColor(vg, nvgRGBf(0.9f, 0.9f, 0.9f));
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    nvgText(vg, x + gutterW, lineY, ed.lines[static_cast<size_t>(lineIdx)].c_str(), nullptr);

    if (lineIdx == ed.cursorLine)
    {
      std::string before = ed.lines[static_cast<size_t>(lineIdx)].substr(
        0, static_cast<size_t>(ed.cursorCol));
      float bounds[4];
      nvgTextBounds(vg, 0.0f, 0.0f, before.c_str(), nullptr, bounds);
      float cx = x + gutterW + (bounds[2] - bounds[0]);

      nvgBeginPath(vg);
      nvgMoveTo(vg, cx, lineY - lineH * 0.4f);
      nvgLineTo(vg, cx, lineY + lineH * 0.4f);
      nvgStrokeColor(vg, nvgRGBf(0.95f, 0.95f, 0.95f));
      nvgStrokeWidth(vg, 1.5f);
      nvgStroke(vg);
    }
  }

  nvgRestore(vg);
}

/**
 * @brief Clears selection and scroll when the current directory changes.
 * @param app Application state.
 */
static void resetOnPathChange(AppState& app)
{
  if (app.fm.currentPath() == app.lastPath)
  {
    return;
  }
  app.lastPath = app.fm.currentPath();
  clearSelection(app);
  app.scrollOffset = 0.0f;
  saveConfig(app);
}

/**
 * @brief Handles a single or double left-click inside the file list.
 * @param app     Application state.
 * @param listX   List X.
 * @param listTop List Y.
 * @param listW   List width.
 * @param listH   List height.
 */
static void handleListClick(AppState& app, float listX, float listTop, float listW, float listH)
{
  if (!g_mouseClicked || !inRect(g_mouseX, g_mouseY, listX, listTop, listW, listH))
  {
    return;
  }
  int idx = static_cast<int>((g_mouseY - listTop + app.scrollOffset) / g_rowHeight);
  int count = static_cast<int>(app.fm.entries().size());
  if (idx < 0 || idx >= count)
  {
    return;
  }

  const bool ctrl = (g_mouseMods & GLFW_MOD_CONTROL) != 0;
  const bool shift = (g_mouseMods & GLFW_MOD_SHIFT) != 0;

  if (ctrl || shift)
  {
    if (shift && app.selectionAnchor >= 0)
    {
      selectRange(app, app.selectionAnchor, idx);
    }
    else if (ctrl)
    {
      toggleSelection(app, idx);
    }
    app.lastClickIndex = -1;
    return;
  }

  double now = glfwGetTime();
  bool isDouble = (idx == app.lastClickIndex) && (now - app.lastClickTime < kDoubleClickTime);
  app.lastClickTime = now;
  app.lastClickIndex = idx;

  if (isDouble)
  {
    openEntry(app, idx);
    app.lastClickIndex = -1;
    return;
  }
  setSingleSelection(app, idx);
  app.dragSourceIndex = idx;
  app.dragRowStartX = g_mouseX;
  app.dragRowStartY = g_mouseY;
  app.isDragging = false;
}

/**
 * @brief Processes pending keyboard-driven actions (navigation, file ops, dialogs).
 * @param app   Application state.
 * @param listH Height of the file list (used to keep the selection visible).
 */
static void handleKeyboardNav(AppState& app, float listH)
{
  int count = static_cast<int>(app.fm.entries().size());
  if (g_navUp && count > 0)
  {
    int newIdx = (app.selectedIndex <= 0) ? 0 : app.selectedIndex - 1;
    setSingleSelection(app, newIdx);
  }
  if (g_navDown && count > 0)
  {
    int newIdx = 0;
    if (app.selectedIndex >= 0 && app.selectedIndex < count - 1)
    {
      newIdx = app.selectedIndex + 1;
    }
    else if (app.selectedIndex >= count - 1)
    {
      newIdx = count - 1;
    }
    setSingleSelection(app, newIdx);
  }
  if (g_navEnter && app.selectedIndex >= 0)
  {
    openEntry(app, app.selectedIndex);
  }
  if (g_navBack)
  {
    app.fm.goUp();
    g_navBack = false;
  }
  if (g_toggleHidden)
  {
    app.fm.setShowHidden(!app.fm.showHidden());
    clearSelection(app);
    app.scrollOffset = 0.0f;
    g_toggleHidden = false;
  }
  if (g_newFolder)
  {
    app.textInput.open("New Folder", "");
    app.pendingInput = PendingInput::NewFolder;
    g_newFolder = false;
  }
  if (g_newFile)
  {
    app.textInput.open("New File", "");
    app.pendingInput = PendingInput::NewFile;
    g_newFile = false;
  }
  if (g_rename)
  {
    const auto& entries = app.fm.entries();
    if (app.selectedIndex >= 0 && app.selectedIndex < static_cast<int>(entries.size()))
    {
      app.renameOldName = entries[app.selectedIndex].name;
      app.textInput.open("Rename", app.renameOldName);
      app.pendingInput = PendingInput::Rename;
    }
    g_rename = false;
  }
  if (g_delete || g_forceDelete)
  {
    const auto& entries = app.fm.entries();
    std::vector<std::string> names;
    if (!app.selectedIndices.empty())
    {
      for (size_t i = 0; i < app.selectedIndices.size(); i++)
      {
        int sel = app.selectedIndices[i];
        if (sel >= 0 && sel < static_cast<int>(entries.size()))
        {
          names.push_back(entries[sel].name);
        }
      }
    }
    else if (app.selectedIndex >= 0 && app.selectedIndex < static_cast<int>(entries.size()))
    {
      names.push_back(entries[app.selectedIndex].name);
    }
    if (!names.empty())
    {
      bool isTrash = !g_forceDelete;
      app.pendingDeleteIsTrash = isTrash;
      const char* verb = isTrash ? "Move to trash" : "Permanently delete";
      std::string msg;
      if (names.size() == 1)
      {
        msg = std::string(verb) + ": \"" + names[0] + "\"?";
      }
      else
      {
        msg = std::string(verb) + " " + std::to_string(names.size()) + " items?";
      }
      app.pendingDeleteNames = names;
      app.modal.openConfirm(isTrash ? "Trash" : "Delete", msg);
      app.pendingConfirm = PendingConfirm::DeleteEntry;
    }
    g_delete = false;
    g_forceDelete = false;
  }

  if (g_copy)
  {
    const auto& entries = app.fm.entries();
    std::vector<std::string> names;
    if (!app.selectedIndices.empty())
    {
      for (size_t i = 0; i < app.selectedIndices.size(); i++)
      {
        int sel = app.selectedIndices[i];
        if (sel >= 0 && sel < static_cast<int>(entries.size()))
        {
          names.push_back(entries[sel].name);
        }
      }
    }
    else if (app.selectedIndex >= 0 && app.selectedIndex < static_cast<int>(entries.size()))
    {
      names.push_back(entries[app.selectedIndex].name);
    }
    if (!names.empty())
    {
      if (!app.fm.copyEntries(names))
      {
        app.modal.openInfo("Error", "Could not copy.");
      }
      else
      {
        app.toast.show("Copied");
      }
    }
    g_copy = false;
  }

  if (g_cut)
  {
    const auto& entries = app.fm.entries();
    std::vector<std::string> names;
    if (!app.selectedIndices.empty())
    {
      for (size_t i = 0; i < app.selectedIndices.size(); i++)
      {
        int sel = app.selectedIndices[i];
        if (sel >= 0 && sel < static_cast<int>(entries.size()))
        {
          names.push_back(entries[sel].name);
        }
      }
    }
    else if (app.selectedIndex >= 0 && app.selectedIndex < static_cast<int>(entries.size()))
    {
      names.push_back(entries[app.selectedIndex].name);
    }
    if (!names.empty())
    {
      if (!app.fm.cutEntries(names))
      {
        app.modal.openInfo("Error", "Could not cut.");
      }
      else
      {
        app.toast.show("Cut");
      }
    }
    g_cut = false;
  }

  if (g_paste)
  {
    if (app.fm.fileOpProgress().active)
    {
      app.toast.show("Operation in progress");
    }
    else if (app.fm.clipboardMode() != ClipboardMode::None)
    {
      if (!app.fm.startPaste())
      {
        app.modal.openInfo("Error", "Cannot paste here: the source and destination are the same folder.");
      }
      else
      {
        app.selectedIndex = -1;
        app.scrollOffset = 0.0f;
      }
    }
    g_paste = false;
  }

  if (g_gotoPath)
  {
    app.textInput.open("Go to Path", app.fm.currentPath());
    app.pendingInput = PendingInput::GoToPath;
    g_gotoPath = false;
  }

  if (g_filter)
  {
    app.textInput.open("Filter", app.fm.filter());
    app.pendingInput = PendingInput::Filter;
    g_filter = false;
  }

  if (g_refresh)
  {
    if (!app.fm.refresh())
    {
      app.modal.openInfo("Error", "Could not refresh.");
      clearSelection(app);
      app.scrollOffset = 0.0f;
    }
    else
    {
      clearSelection(app);
      app.scrollOffset = 0.0f;
    }
    g_refresh = false;
  }

  if (g_togglePreview)
  {
    app.previewVisible = !app.previewVisible;
    saveConfig(app);
    g_togglePreview = false;
  }

  if (g_toggleSidebar)
  {
    app.sidebarVisible = !app.sidebarVisible;
    saveConfig(app);
    g_toggleSidebar = false;
  }

  if (g_selectAll)
  {
    selectAllEntries(app);
    g_selectAll = false;
  }

  if (g_newTab)
  {
    createNewTab(app);
    g_newTab = false;
  }
  if (g_closeTab)
  {
    closeTab(app, app.activeTab);
    g_closeTab = false;
  }
  if (g_nextTab)
  {
    int n = static_cast<int>(app.tabs.size());
    if (n > 1)
    {
      int next = (app.activeTab + 1) % n;
      switchTab(app, next);
    }
    g_nextTab = false;
  }
  if (g_prevTab)
  {
    int n = static_cast<int>(app.tabs.size());
    if (n > 1)
    {
      int prev = (app.activeTab - 1 + n) % n;
      switchTab(app, prev);
    }
    g_prevTab = false;
  }

  g_navUp = false;
  g_navDown = false;
  g_navEnter = false;

  if (app.selectedIndex >= 0)
  {
    float rowTop = static_cast<float>(app.selectedIndex) * g_rowHeight;
    if (rowTop < app.scrollOffset)
    {
      app.scrollOffset = rowTop;
    }
    else if (rowTop + g_rowHeight > app.scrollOffset + listH)
    {
      app.scrollOffset = rowTop + g_rowHeight - listH;
    }
  }
}

static std::string expandTilde(const std::string& p);

/**
 * @brief Acts on the result of the text input dialog (New Folder/File, Rename, GoToPath, Filter).
 * @param app Application state.
 */
static void handleTextInputResult(AppState& app)
{
  if (app.textInput.result == TextInputResult::None)
  {
    return;
  }
  TextInputResult r = app.textInput.result;
  app.textInput.result = TextInputResult::None;

  PendingInput pending = app.pendingInput;
  app.pendingInput = PendingInput::None;

  if (r != TextInputResult::Ok)
  {
    if (pending == PendingInput::Filter)
    {
      app.fm.setFilter("");
      clearSelection(app);
      app.scrollOffset = 0.0f;
    }
    return;
  }
  if (pending == PendingInput::NewFolder)
  {
    if (!app.fm.createDirectory(app.textInput.value))
    {
      app.modal.openInfo("Error", "Could not create folder.");
    }
    else
    {
      app.toast.show("Folder created: " + app.textInput.value);
    }
    app.selectedIndex = -1;
    app.scrollOffset = 0.0f;
  }
  if (pending == PendingInput::NewFile)
  {
    if (!app.fm.createFile(app.textInput.value))
    {
      app.modal.openInfo("Error", "Could not create file.");
    }
    else
    {
      app.toast.show("File created: " + app.textInput.value);
    }
    app.selectedIndex = -1;
    app.scrollOffset = 0.0f;
  }
  if (pending == PendingInput::Rename)
  {
    if (!app.fm.renameEntry(app.renameOldName, app.textInput.value))
    {
      app.modal.openInfo("Error", "Could not rename.");
    }
    else
    {
      app.toast.show("Renamed to " + app.textInput.value);
    }
    app.selectedIndex = -1;
    app.scrollOffset = 0.0f;
  }

  if (pending == PendingInput::GoToPath)
  {
    const std::string expanded = expandTilde(app.textInput.value);
    if (!app.fm.setPath(expanded))
    {
      app.modal.openInfo("Error", "Could not open path.");
    }
  }
}

/**
 * @brief Acts on the result of the modal dialog (confirm delete/restore/empty-trash/editor close).
 * @param app Application state.
 */
static void handleModalResult(AppState& app)
{
  ModalResult r = app.modal.result;
  if (r == ModalResult::None)
  {
    return;
  }
  app.modal.result = ModalResult::None;
  PendingConfirm pending = app.pendingConfirm;
  app.pendingConfirm = PendingConfirm::None;
  if (app.modal.type == ModalType::Properties)
  {
    if (r == ModalResult::Ok && app.modal.propsDirty && !app.modal.propsPath.empty())
    {
      std::filesystem::path p(app.modal.propsPath);
      const std::string baseName = p.filename().string();
      if (!app.fm.setPermissions(baseName, app.modal.propsMode))
      {
        app.modal.openInfo("Error", "Could not change permissions.");
      }
      else
      {
        app.toast.show("Permissions updated");
      }
      clearSelection(app);
      app.scrollOffset = 0.0f;
    }
    app.modal.close();
    return;
  }

  if (pending == PendingConfirm::OpenWith)
  {
    if (r == ModalResult::Pick)
    {
      const int idx = app.modal.openWithSelected;
      if (idx >= 0 && idx < static_cast<int>(app.modal.openWithExecs.size()))
      {
        if (!launchWith(app.modal.openWithExecs[idx], app.modal.openWithPath))
        {
          app.modal.openInfo("Error", "Could not launch application.");
        }
      }
    }
    return;
  }

  if (pending == PendingConfirm::EditorClose || pending == PendingConfirm::WindowClose)
  {
    if (r == ModalResult::Yes)
    {
      if (saveEditorFile(app.editor.path, app.editor))
      {
        app.toast.show("Saved");
      }
      else
      {
        app.modal.openInfo("Error", "Could not save file.");
        return;
      }
    }
    else if (r != ModalResult::No)
    {
      return;
    }
    app.editor.active = false;
    app.editor.lines.clear();
    app.editor.path.clear();
    app.editor.dirty = false;
    if (pending == PendingConfirm::WindowClose && app.window != nullptr)
    {
      glfwSetWindowShouldClose(app.window, GLFW_TRUE);
    }
    return;
  }

  if (pending == PendingConfirm::RestoreEntry)
  {
    if (r == ModalResult::Yes)
    {
      bool anyFailed = false;
      for (size_t i = 0; i < app.pendingRestoreNames.size(); i++)
      {
        if (!app.fm.restoreEntry(app.pendingRestoreNames[i], true))
        {
          anyFailed = true;
        }
      }
      if (anyFailed)
      {
        app.modal.openInfo("Error", "Could not restore some items.");
      }
      else
      {
        app.toast.show("Restored");
      }
      clearSelection(app);
      app.scrollOffset = 0.0f;
    }
    app.pendingRestoreNames.clear();
    return;
  }

  if (pending == PendingConfirm::EmptyTrash)
  {
    if (r == ModalResult::Yes)
    {
      if (!app.fm.emptyTrash())
      {
        app.modal.openInfo("Error", "Could not empty trash.");
      }
      else
      {
        app.toast.show("Trash emptied");
      }
      clearSelection(app);
      app.scrollOffset = 0.0f;
    }
    return;
  }

  if (r != ModalResult::Yes)
  {
    app.pendingDeleteNames.clear();
    return;
  }
  if (pending == PendingConfirm::DeleteEntry)
  {
    bool anyFailed = false;
    const bool isTrash = app.pendingDeleteIsTrash;
    for (size_t i = 0; i < app.pendingDeleteNames.size(); i++)
    {
      const bool ok = isTrash
        ? app.fm.trashEntry(app.pendingDeleteNames[i])
        : app.fm.deleteEntry(app.pendingDeleteNames[i]);
      if (!ok)
      {
        anyFailed = true;
      }
    }
    if (anyFailed)
    {
      app.modal.openInfo("Error", isTrash
        ? "Could not move some items to trash."
        : "Could not delete some items.");
    }
    else
    {
      app.toast.show(isTrash ? "Moved to trash" : "Deleted");
    }
    app.pendingDeleteNames.clear();
    clearSelection(app);
    app.scrollOffset = 0.0f;
  }
}

/**
 * @brief Applies accumulated scroll input to the sidebar or file list.
 * @param app   Application state.
 * @param listH Height of the file list (used to clamp scrolling).
 */
static void applyScroll(AppState& app, float listH)
{
  const float sidebarW = kSidebarWidth * app.sidebarAnim;
  if (app.historyModalVisible)
  {
    return;
  }
  if (sidebarW > 1.0f && g_mouseX >= 0.0f && g_mouseX < sidebarW)
  {
    app.sidebarScrollY -= g_scrollY * 40.0f;
    if (app.sidebarScrollY < 0.0f)
    {
      app.sidebarScrollY = 0.0f;
    }
    g_scrollY = 0.0f;
  }

  const size_t itemCount = app.fm.entries().size();
  float contentH = static_cast<float>(itemCount) * g_rowHeight;
  float maxScroll = contentH - listH;
  if (maxScroll < 0.0f)
  {
    maxScroll = 0.0f;
  }
  app.scrollOffset -= g_scrollY * 40.0f;
  if (app.scrollOffset < 0.0f)
  {
    app.scrollOffset = 0.0f;
  }
  if (app.scrollOffset > maxScroll)
  {
    app.scrollOffset = maxScroll;
  }
  g_scrollY = 0.0f;
}

/**
 * @brief Checks whether @p fullPath is present in the Bookmarks section.
 * @param app      Application state.
 * @param fullPath Absolute path to test.
 * @return True if the path is bookmarked.
 */
static bool isBookmarked(const AppState& app, const std::string& fullPath)
{
  if (fullPath.empty())
  {
    return false;
  }
  for (const auto& s : app.sections)
  {
    if (s.key != "bookmarks")
    {
      continue;
    }
    for (const auto& item : s.items)
    {
      if (item.path == fullPath)
      {
        return true;
      }
    }
  }
  return false;
}

/**
 * @brief Decides whether a context-menu item should be enabled for the current row.
 * @param app    Application state.
 * @param item   Menu item being tested.
 * @param rowIdx Row the menu was opened on (-1 for empty-space menu).
 * @return True if the item can be invoked.
 */
static bool menuItemEnabled(const AppState& app, const MenuItem& item, int rowIdx)
{
  if (!item.enabled)
  {
    return false;
  }
  if (item.action == MenuAction::AddBookmark)
  {
    const auto& entries = app.fm.entries();
    if (rowIdx < 0 || rowIdx >= static_cast<int>(entries.size()))
    {
      return false;
    }
    if (!entries[rowIdx].isDirectory)
    {
      return false;
    }
    std::string full = joinPath(app.fm.currentPath(), entries[rowIdx].name);
    return !isBookmarked(app, full);
  }
  if (item.action == MenuAction::RemoveBookmark)
  {
    if (app.menuKind == MenuKind::SidebarBookmark)
    {
      return !app.menuTargetPath.empty();
    }
    return false;
  }
  if (item.action == MenuAction::OpenWith)
  {
    const auto& entries = app.fm.entries();
    if (rowIdx < 0 || rowIdx >= static_cast<int>(entries.size()))
    {
      return false;
    }
    return !entries[rowIdx].isDirectory;
  }
  if (item.action == MenuAction::EditHere)
  {
    const auto& entries = app.fm.entries();
    if (rowIdx < 0 || rowIdx >= static_cast<int>(entries.size()))
    {
      return false;
    }
    if (entries[rowIdx].isDirectory)
    {
      return false;
    }
    std::string ext = lowercaseExtension(entries[rowIdx].name);
    return isTextExtension(ext);
  }
  if (item.action == MenuAction::Extract)
  {
    const auto& entries = app.fm.entries();
    if (rowIdx < 0 || rowIdx >= static_cast<int>(entries.size()))
    {
      return false;
    }
    if (entries[rowIdx].isDirectory)
    {
      return false;
    }
    return FileManager::isArchive(entries[rowIdx].name);
  }
  return true;
}

/**
 * @brief Checks whether the current directory is the trash's files/ directory.
 * @param app Application state.
 * @return True if browsing the Trash folder.
 */

static bool isInsideTrash(const AppState& app)
{
  std::string root = FileManager::trashRootDir();
  if (root.empty())
  {
    return false;
  }
  return app.fm.currentPath() == (root + "/files");
}

/**
 * @brief Builds the list of items shown in the row context menu.
 * @param app Application state.
 * @return Ordered list of MenuItem for a row context menu.
 */
static std::vector<MenuItem> buildRowMenuItems(const AppState& app)
{
  std::vector<MenuItem> items;
  items.push_back({"Open", MenuAction::Open, true, std::string(), std::vector<MenuItem>()});
  MenuItem openWith;
  openWith.label = "Open With...";
  openWith.action = MenuAction::OpenWith;
  openWith.enabled = true;
  items.push_back(openWith);
  items.push_back({"Add to Bookmarks", MenuAction::AddBookmark, true, std::string(), std::vector<MenuItem>()});
  items.push_back({"Edit Here", MenuAction::EditHere, true, std::string(), std::vector<MenuItem>()});
  items.push_back({"Extract", MenuAction::Extract, true, std::string(), std::vector<MenuItem>()});
  if (isInsideTrash(app))
  {
    items.push_back({"Restore", MenuAction::Restore, true, std::string(), std::vector<MenuItem>()});
  }
  items.push_back({"Copy", MenuAction::Copy, true, std::string(), std::vector<MenuItem>()});
  items.push_back({"Cut", MenuAction::Cut, true, std::string(), std::vector<MenuItem>()});
  items.push_back({"Rename", MenuAction::Rename, true, std::string(), std::vector<MenuItem>()});
  items.push_back({"Delete", MenuAction::Delete, true, std::string(), std::vector<MenuItem>()});
  items.push_back({"Properties", MenuAction::Properties, true, std::string(), std::vector<MenuItem>()});
  return items;
}

/**
 * @brief Builds the list of items shown in the empty-space context menu.
 * @param app Application state.
 * @return Ordered list of MenuItem for the empty-space context menu.
 */
static std::vector<MenuItem> buildEmptyMenuItems(const AppState& app)
{
  std::vector<MenuItem> items;
  items.push_back({"Paste", MenuAction::Paste, true, std::string(), std::vector<MenuItem>()});
  items.push_back({"New Folder", MenuAction::NewFolder, true, std::string(), std::vector<MenuItem>()});
  items.push_back({"New File", MenuAction::NewFile, true, std::string(), std::vector<MenuItem>()});
  if (isInsideTrash(app))
  {
    items.push_back({"Empty Trash", MenuAction::EmptyTrash, true, std::string(), std::vector<MenuItem>()});
  }
  items.push_back({"Toggle Symlink Following", MenuAction::ToggleFollowSymlinks, true, std::string(), std::vector<MenuItem>()});
  items.push_back({"Refresh", MenuAction::Refresh, true, std::string(), std::vector<MenuItem>()});
  return items;
}

/**
 * @brief Returns the appropriate menu items for the given MenuKind.
 * @param app  Application state.
 * @param kind Which context menu is open.
 * @return Vector of MenuItem for that menu.
 */
static std::vector<MenuItem> menuItemsFor(const AppState& app, MenuKind kind)
{
  if (kind == MenuKind::Row)
  {
    return buildRowMenuItems(app);
  }
  if (kind == MenuKind::Empty)
  {
    return buildEmptyMenuItems(app);
  }
  if (kind == MenuKind::SidebarBookmark)
  {
    std::vector<MenuItem> items;
    items.push_back({"Remove from bookmark", MenuAction::RemoveBookmark, true, std::string(), std::vector<MenuItem>()});
    return items;
  }
  return std::vector<MenuItem>();
}

/**
 * @brief Filters the menu items to only include those that are currently enabled.
 * @param app  Application state.
 * @param kind Which context menu is open.
 * @return Vector of enabled MenuItem.
 */
static std::vector<MenuItem> getEnabledMenuItems(const AppState& app, MenuKind kind)
{
  std::vector<MenuItem> rawItems = menuItemsFor(app, kind);
  std::vector<MenuItem> items;
  items.reserve(rawItems.size());
  for (size_t i = 0; i < rawItems.size(); i++)
  {
    if (menuItemEnabled(app, rawItems[i], app.menuRowIndex))
    {
      items.push_back(rawItems[i]);
    }
  }
  return items;
}

/**
 * @brief Returns the action of the menu item currently under the mouse, if any.
 * @param app Application state.
 * @param w   Window width.
 * @param h   Window height.
 * @return Selected MenuAction, or MenuAction::None.
 */
static MenuAction handleMenuClick(const AppState& app, float w, float h)
{
  if (app.menuKind == MenuKind::None)
  {
    return MenuAction::None;
  }
  std::vector<MenuItem> items = getEnabledMenuItems(app, app.menuKind);
  const int count = static_cast<int>(items.size());
  float menuH = kMenuPadY * 2.0f + kMenuItemHeight * static_cast<float>(count);

  float mx = app.menuX;
  float my = app.menuY;
  if (mx + kMenuWidth > w)
  {
    mx = w - kMenuWidth;
  }
  if (my + menuH > h)
  {
    my = h - menuH;
  }

  for (int i = 0; i < count; i++)
  {
    float iy = my + kMenuPadY + static_cast<float>(i) * kMenuItemHeight;
    if (inRect(g_mouseX, g_mouseY, mx, iy, kMenuWidth, kMenuItemHeight))
    {
      if (items[i].submenu.empty())
      {
        return items[i].action;
      }
      float subX = mx + kMenuWidth;
      if (subX + kMenuWidth > w)
      {
        subX = mx - kMenuWidth;
      }
      const int subCount = static_cast<int>(items[i].submenu.size());
      float subH = kMenuPadY * 2.0f + kMenuItemHeight * static_cast<float>(subCount);
      float subY = iy;
      if (subY + subH > h)
      {
        subY = h - subH;
      }
      if (subY < 0.0f)
      {
        subY = 0.0f;
      }
      for (int k = 0; k < subCount; k++)
      {
        float sy = subY + kMenuPadY + static_cast<float>(k) * kMenuItemHeight;
        if (inRect(g_mouseX, g_mouseY, subX, sy, kMenuWidth, kMenuItemHeight))
        {
          return items[i].submenu[k].enabled ? items[i].submenu[k].action : MenuAction::None;
        }
      }
    }
  }
  return MenuAction::None;
}

/**
 * @brief Opens a row or empty-space context menu at the current mouse position.
 * @param app     Application state.
 * @param listX   List X.
 * @param listTop List Y.
 * @param listW   List width.
 * @param listH   List height.
 */
static void openContextMenu(
  AppState& app,
  float listX,
  float listTop,
  float listW,
  float listH,
  float sidebarW)
{
  app.menuX = g_mouseX;
  app.menuY = g_mouseY;
  app.menuRowIndex = -1;
  app.menuTargetPath.clear();
  app.menuKind = MenuKind::None;

  if (sidebarW > 1.0f && g_mouseX >= 0.0f && g_mouseX < sidebarW && g_mouseY >= kTopBarHeight)
  {
    float shift = sidebarW - kSidebarWidth;
    float mx = g_mouseX - shift;

    const float itemX = 8.0f;
    const float itemW = kSidebarWidth - 16.0f;
    const float headerH = 24.0f;
    const float itemH = 26.0f;
    const float itemGap = 2.0f;
    const float contentTop = kTopBarHeight + 6.0f;

    float y = contentTop - app.sidebarScrollY;
    for (const auto& sec : app.sections)
    {
      if (sec.items.empty())
      {
        continue;
      }
      y += headerH + 2.0f;
      if (sec.collapsed)
      {
        y += 4.0f;
        continue;
      }
      for (const auto& p : sec.items)
      {
        bool hover = inRect(mx, g_mouseY, itemX, y, itemW, itemH);
        if (hover && sec.key == "bookmarks")
        {
          app.menuKind = MenuKind::SidebarBookmark;
          app.menuTargetPath = p.path;
          return;
        }
        y += itemH + itemGap;
      }
      y += 6.0f;
    }
    return;
  }

  if (inRect(g_mouseX, g_mouseY, listX, listTop, listW, listH))
  {
    int idx = static_cast<int>((g_mouseY - listTop + app.scrollOffset) / g_rowHeight);
    int count = static_cast<int>(app.fm.entries().size());
    if (idx >= 0 && idx < count)
    {
      if (!isEntrySelected(app, idx))
      {
        setSingleSelection(app, idx);
      }
      else
      {
        app.selectedIndex = idx;
      }
      app.menuKind = MenuKind::Row;
      app.menuRowIndex = idx;
      return;
    }
  }
  app.menuKind = MenuKind::Empty;
}

/**
 * @brief Adds @p fullPath to the Bookmarks section if not already present.
 * @param app      Application state.
 * @param fullPath Absolute path to bookmark.
 */
static void addBookmark(AppState& app, const std::string& fullPath)
{
  if (fullPath.empty())
  {
    return;
  }
  Section* pBookmarks = nullptr;
  for (auto& s : app.sections)
  {
    if (s.key == "bookmarks")
    {
      pBookmarks = &s;
      break;
    }
  }
  if (pBookmarks == nullptr)
  {
    return;
  }
  for (size_t i = 0; i < pBookmarks->items.size(); i++)
  {
    if (pBookmarks->items[i].path == fullPath)
    {
      return;
    }
  }
  Place p;
  std::filesystem::path fp(fullPath);
  p.label = fp.filename().string();
  if (p.label.empty())
  {
    p.label = fullPath;
  }
  p.path = fullPath;
  p.icon = BND_ICON_FILE_FOLDER;
  pBookmarks->items.push_back(p);
}

/**
 * @brief Removes @p fullPath from the Bookmarks section.
 * @param app      Application state.
 * @param fullPath Absolute path to remove.
 */
static void removeBookmark(AppState& app, const std::string& fullPath)
{
  if (fullPath.empty())
  {
    return;
  }
  for (auto& s : app.sections)
  {
    if (s.key != "bookmarks")
    {
      continue;
    }
    for (size_t i = 0; i < s.items.size(); i++)
    {
      if (s.items[i].path == fullPath)
      {
        s.items.erase(s.items.begin() + static_cast<long>(i));
        return;
      }
    }
  }
}

/**
 * @brief Starts a restore of the current selection from Trash, asking on conflicts.
 * @param app Application state.
 */
static void beginRestore(AppState& app)
{
  const auto& entries = app.fm.entries();
  std::vector<std::string> names;
  if (!app.selectedIndices.empty())
  {
    for (size_t i = 0; i < app.selectedIndices.size(); i++)
    {
      int sel = app.selectedIndices[i];
      if (sel >= 0 && sel < static_cast<int>(entries.size()))
      {
        names.push_back(entries[sel].name);
      }
    }
  }
  else if (app.selectedIndex >= 0 && app.selectedIndex < static_cast<int>(entries.size()))
  {
    names.push_back(entries[app.selectedIndex].name);
  }
  if (names.empty())
  {
    return;
  }
  bool anyConflict = false;
  for (size_t i = 0; i < names.size(); i++)
  {
    if (app.fm.isRestoreConflict(names[i]))
    {
      anyConflict = true;
      break;
    }
  }
  if (anyConflict)
  {
    app.pendingRestoreNames = names;
    std::string msg = "Some items already exist at their destinations. Overwrite?";
    if (names.size() == 1)
    {
      msg = "\"" + names[0] + "\" already exists at its destination. Overwrite?";
    }
    app.modal.openConfirm("Restore", msg);
    app.pendingConfirm = PendingConfirm::RestoreEntry;
    return;
  }
  bool anyFailed = false;
  for (size_t i = 0; i < names.size(); i++)
  {
    if (!app.fm.restoreEntry(names[i], false))
    {
      anyFailed = true;
    }
  }
  if (anyFailed)
  {
    app.modal.openInfo("Error", "Could not restore some items.");
  }
  else
  {
    app.toast.show("Restored");
  }
  clearSelection(app);
  app.scrollOffset = 0.0f;
}

/**
 * @brief Opens the entry at @p rowIdx in the integrated text editor.
 * @param app    Application state.
 * @param rowIdx Row index of the file to edit.
 */
static void beginEdit(AppState& app, int rowIdx)
{
  const auto& entries = app.fm.entries();
  if (rowIdx < 0 || rowIdx >= static_cast<int>(entries.size()))
  {
    return;
  }
  if (entries[rowIdx].isDirectory)
  {
    return;
  }
  std::string ext = lowercaseExtension(entries[rowIdx].name);
  if (!isTextExtension(ext))
  {
    return;
  }
  std::string full = joinPath(app.fm.currentPath(), entries[rowIdx].name);
  if (!loadEditorFile(full, app.editor))
  {
    app.modal.openInfo("Error", "Could not open file for editing.");
    return;
  }
  app.editor.active = true;
  app.editor.path = full;
  app.editor.cursorLine = 0;
  app.editor.cursorCol = 0;
  app.editor.scrollLine = 0;
  app.editor.dirty = false;
}

/**
 * @brief Executes the action selected from a context menu.
 * @param app    Application state.
 * @param action Action to perform.
 * @param rowIdx Row the menu was opened on (-1 for empty-space menu).
 */
static void executeMenuAction(AppState& app, MenuAction action, int rowIdx)
{
  switch (action)
  {
    case MenuAction::Open:
      if (rowIdx >= 0)
      {
        openEntry(app, rowIdx);
      }
      break;
    case MenuAction::EditHere:
      beginEdit(app, rowIdx);
      break;
    case MenuAction::Extract:
      if (rowIdx >= 0)
      {
        const auto& entries = app.fm.entries();
        if (rowIdx < static_cast<int>(entries.size()) && !entries[rowIdx].isDirectory)
        {
          if (!app.fm.extractArchive(entries[rowIdx].name))
          {
            app.modal.openInfo("Error", "Could not extract archive.");
          }
          else
          {
            app.toast.show("Extracted");
          }
          clearSelection(app);
          app.scrollOffset = 0.0f;
        }
      }
      break;
    case MenuAction::Restore:
      beginRestore(app);
      break;
    case MenuAction::Copy:      g_copy = true; break;
    case MenuAction::Cut:       g_cut = true; break;
    case MenuAction::Paste:     g_paste = true; break;
    case MenuAction::Rename:    g_rename = true; break;
    case MenuAction::Delete:    g_delete = true; break;
    case MenuAction::Properties:
      if (rowIdx >= 0)
      {
        showProperties(app, rowIdx);
      }
      break;
    case MenuAction::NewFolder: g_newFolder = true; break;
    case MenuAction::NewFile:   g_newFile = true; break;
    case MenuAction::EmptyTrash:
      app.modal.openConfirm("Empty Trash", "Permanently delete all items in Trash?");
      app.pendingConfirm = PendingConfirm::EmptyTrash;
      break;
    case MenuAction::Refresh:
      if (!app.fm.refresh())
      {
        app.modal.openInfo("Error", "Could not refresh.");
        clearSelection(app);
        app.scrollOffset = 0.0f;
      }
      else
      {
        clearSelection(app);
        app.scrollOffset = 0.0f;
      }
      break;
    case MenuAction::AddBookmark:
      if (rowIdx >= 0)
      {
        const auto& entries = app.fm.entries();
        if (rowIdx < static_cast<int>(entries.size()) && entries[rowIdx].isDirectory)
        {
          std::string full = joinPath(app.fm.currentPath(), entries[rowIdx].name);
          addBookmark(app, full);
          saveConfig(app);
        }
      }
      break;
    case MenuAction::RemoveBookmark:
      if (!app.menuTargetPath.empty())
      {
        removeBookmark(app, app.menuTargetPath);
        saveConfig(app);
        app.menuTargetPath.clear();
      }
      break;
    case MenuAction::ToggleFollowSymlinks:
      app.fm.setFollowSymlinks(!app.fm.followSymlinks());
      app.toast.show(app.fm.followSymlinks() ? "Symlink following: on" : "Symlink following: off");
      saveConfig(app);
      break;


    case MenuAction::OpenWith:
      if (rowIdx >= 0)
      {
        const auto& entries = app.fm.entries();
        if (rowIdx < static_cast<int>(entries.size()))
        {
          std::string full = joinPath(app.fm.currentPath(), entries[rowIdx].name);
          std::string mime = getMimeType(full);
          std::string defaultId = getDefaultAppId(mime);
          std::vector<MenuItem> apps = collectOpenWithApps(mime, defaultId);
          if (apps.empty() && !mime.empty())
          {
            apps = collectOpenWithApps("", "");
          }
          std::vector<std::string> labels;
          std::vector<std::string> execs;
          std::vector<std::string> desktopIds;
          labels.reserve(apps.size());
          execs.reserve(apps.size());
          desktopIds.reserve(apps.size());
          for (size_t i = 0; i < apps.size(); i++)
          {
            labels.push_back(apps[i].label);
            execs.push_back(apps[i].exec);
            desktopIds.push_back(apps[i].desktopId);
          }
          app.modal.openOpenWith(full, labels, execs, desktopIds, mime, defaultId);
          app.pendingConfirm = PendingConfirm::OpenWith;
        }
      }
      break;
    default:
      break;
  }
}

/**
 * @brief Draws the currently open context menu, highlighting hovered items.
 * @param vg  NanoVG context.
 * @param app Application state.
 * @param w   Window width.
 * @param h   Window height.
 */
static void drawContextMenu(
  NVGcontext* vg,
  const AppState& app,
  float w,
  float h)
{
  if (app.menuKind == MenuKind::None)
  {
    return;
  }
  std::vector<MenuItem> items = getEnabledMenuItems(app, app.menuKind);
  const int count = static_cast<int>(items.size());
  float menuH = kMenuPadY * 2.0f + kMenuItemHeight * static_cast<float>(count);

  float mx = app.menuX;
  float my = app.menuY;
  if (mx + kMenuWidth > w)
  {
    mx = w - kMenuWidth;
  }
  if (my + menuH > h)
  {
    my = h - menuH;
  }
  if (mx < 0.0f)
  {
    mx = 0.0f;
  }
  if (my < 0.0f)
  {
    my = 0.0f;
  }

  nvgBeginPath(vg);
  nvgRoundedRect(vg, mx, my, kMenuWidth, menuH, 4.0f);
  nvgFillColor(vg, nvgRGBf(0.22f, 0.22f, 0.22f));
  nvgFill(vg);
  nvgStrokeColor(vg, nvgRGBf(0.1f, 0.1f, 0.1f));
  nvgStrokeWidth(vg, 1.0f);
  nvgStroke(vg);

  nvgFontFaceId(vg, g_activeFontId);
  nvgFontSize(vg, g_fontSize);
  nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

  for (int i = 0; i < count; i++)
  {
    float iy = my + kMenuPadY + static_cast<float>(i) * kMenuItemHeight;
    bool hover = inRect(g_mouseX, g_mouseY, mx, iy, kMenuWidth, kMenuItemHeight);
    if (hover)
    {
      nvgBeginPath(vg);
      nvgRect(vg, mx + 1.0f, iy, kMenuWidth - 2.0f, kMenuItemHeight);
      nvgFillColor(vg, nvgRGBf(0.3f, 0.3f, 0.3f));
      nvgFill(vg);
    }
    nvgFillColor(vg, nvgRGBf(0.9f, 0.9f, 0.9f));
    std::string shownLabel = truncateToWidth(vg, items[i].label, kMenuWidth - (items[i].submenu.empty() ? 20.0f : 32.0f));
    nvgText(vg, mx + 10.0f, iy + kMenuItemHeight * 0.5f, shownLabel.c_str(), nullptr);
    if (!items[i].submenu.empty())
    {
      nvgFillColor(vg, nvgRGBf(0.7f, 0.7f, 0.7f));
      nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
      nvgText(vg, mx + kMenuWidth - 10.0f, iy + kMenuItemHeight * 0.5f, ">", nullptr);
      nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    }
  }

  for (int i = 0; i < count; i++)
  {
    if (items[i].submenu.empty())
    {
      continue;
    }
    float iy = my + kMenuPadY + static_cast<float>(i) * kMenuItemHeight;
    if (!inRect(g_mouseX, g_mouseY, mx, iy, kMenuWidth, kMenuItemHeight))
    {
      continue;
    }
    const int subCount = static_cast<int>(items[i].submenu.size());
    float subH = kMenuPadY * 2.0f + kMenuItemHeight * static_cast<float>(subCount);
    float subX = mx + kMenuWidth;
    float subY = iy;
    if (subX + kMenuWidth > w)
    {
      subX = mx - kMenuWidth;
    }
    if (subY + subH > h)
    {
      subY = h - subH;
    }
    if (subX < 0.0f) subX = 0.0f;
    if (subY < 0.0f) subY = 0.0f;

    nvgBeginPath(vg);
    nvgRoundedRect(vg, subX, subY, kMenuWidth, subH, 4.0f);
    nvgFillColor(vg, nvgRGBf(0.22f, 0.22f, 0.22f));
    nvgFill(vg);
    nvgStrokeColor(vg, nvgRGBf(0.1f, 0.1f, 0.1f));
    nvgStrokeWidth(vg, 1.0f);
    nvgStroke(vg);

    for (int k = 0; k < subCount; k++)
    {
      float sy = subY + kMenuPadY + static_cast<float>(k) * kMenuItemHeight;
      bool sHover = inRect(g_mouseX, g_mouseY, subX, sy, kMenuWidth, kMenuItemHeight);
      bool sEnabled = items[i].submenu[k].enabled;
      if (sHover && sEnabled)
      {
        nvgBeginPath(vg);
        nvgRect(vg, subX + 1.0f, sy, kMenuWidth - 2.0f, kMenuItemHeight);
        nvgFillColor(vg, nvgRGBf(0.3f, 0.3f, 0.3f));
        nvgFill(vg);
      }
      nvgFillColor(vg, sEnabled ? nvgRGBf(0.9f, 0.9f, 0.9f)
                                : nvgRGBf(0.5f, 0.5f, 0.5f));
      std::string subLabel = truncateToWidth(vg, items[i].submenu[k].label, kMenuWidth - 20.0f);
      nvgText(vg, subX + 10.0f, sy + kMenuItemHeight * 0.5f, subLabel.c_str(), nullptr);
    }
    break;
  }
}

/**
 * @brief Formats @p bytes as a human-readable string (e.g. "1.2 MB").
 * @param bytes Number of bytes.
 * @return Formatted size string.
 */
static std::string humanSize(unsigned long long bytes)
{
  const char* units[] = {"B", "KB", "MB", "GB", "TB"};
  double value = static_cast<double>(bytes);
  int unit = 0;
  while (value >= 1024.0 && unit < 4)
  {
    value /= 1024.0;
    unit++;
  }
  char buf[32];
  if (unit == 0)
  {
    std::snprintf(buf, sizeof(buf), "%llu %s", bytes, units[unit]);
  }
  else
  {
    std::snprintf(buf, sizeof(buf), "%.1f %s", value, units[unit]);
  }
  return std::string(buf);
}

/**
 * @brief Draws the transient toast notification at the bottom of the window.
 * @param vg  NanoVG context.
 * @param app Application state.
 * @param w   Window width.
 * @param h   Window height.
 */
static void drawToast(NVGcontext* vg, const AppState& app, float w, float h)
{
  if (!app.toast.active())
  {
    return;
  }
  nvgFontFaceId(vg, g_activeFontId);
  nvgFontSize(vg, g_fontSize - 1.0f);
  float bounds[4];
  nvgTextBounds(vg, 0.0f, 0.0f, app.toast.message.c_str(), nullptr, bounds);
  float textW = bounds[2] - bounds[0];
  const float padX = 14.0f;
  const float padY = 8.0f;
  float boxW = textW + padX * 2.0f;
  float boxH = g_fontSize + padY * 2.0f;
  float boxX = (w - boxW) * 0.5f;
  float boxY = h - kStatusBarHeight - boxH - 12.0f;

  nvgBeginPath(vg);
  nvgRoundedRect(vg, boxX, boxY, boxW, boxH, 6.0f);
  nvgFillColor(vg, nvgRGBAf(0.0f, 0.0f, 0.0f, 0.75f));
  nvgFill(vg);
  nvgStrokeColor(vg, nvgRGBAf(1.0f, 1.0f, 1.0f, 0.15f));
  nvgStrokeWidth(vg, 1.0f);
  nvgStroke(vg);

  nvgFillColor(vg, nvgRGBf(0.95f, 0.95f, 0.95f));
  nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
  nvgText(vg, boxX + boxW * 0.5f, boxY + boxH * 0.5f, app.toast.message.c_str(), nullptr);
}

/**
 * @brief Draws the tooltip popup near the mouse cursor.
 * @param vg NanoVG context.
 * @param w  Window width.
 * @param h  Window height.
 */
static void drawTooltip(NVGcontext* vg, float w, float h)
{
  if (g_tooltip.empty())
  {
    return;
  }
  nvgFontFaceId(vg, g_activeFontId);
  nvgFontSize(vg, g_fontSize - 2.0f);
  float bounds[4];
  nvgTextBounds(vg, 0.0f, 0.0f, g_tooltip.c_str(), nullptr, bounds);
  float textW = bounds[2] - bounds[0];
  float textH = bounds[3] - bounds[1];

  const float padX = 8.0f;
  const float padY = 4.0f;
  float boxW = textW + padX * 2.0f;
  float boxH = textH + padY * 2.0f;

  float boxX = g_mouseX + 12.0f;
  float boxY = g_mouseY + 18.0f;

  if (boxX + boxW > w) boxX = w - boxW - 4.0f;
  if (boxY + boxH > h) boxY = h - boxH - 4.0f;
  if (boxX < 0.0f) boxX = 0.0f;
  if (boxY < 0.0f) boxY = 0.0f;

  nvgBeginPath(vg);
  nvgRoundedRect(vg, boxX, boxY, boxW, boxH, 4.0f);
  nvgFillColor(vg, nvgRGBAf(0.1f, 0.1f, 0.1f, 0.9f));
  nvgFill(vg);
  nvgStrokeColor(vg, nvgRGBAf(1.0f, 1.0f, 1.0f, 0.1f));
  nvgStrokeWidth(vg, 1.0f);
  nvgStroke(vg);

  nvgFillColor(vg, nvgRGBf(0.95f, 0.95f, 0.95f));
  nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
  nvgText(vg, boxX + padX, boxY + boxH * 0.5f, g_tooltip.c_str(), nullptr);
}

/**
 * @brief Draws the status bar (counts, filter, progress, free space, pause button).
 * @param vg  NanoVG context.
 * @param app Application state.
 * @param x   Status bar X.
 * @param y   Status bar Y.
 * @param w   Status bar width.
 */
static void drawStatusBar(NVGcontext* vg, AppState& app, float x, float y, float w)
{
  bndBackground(vg, x, y, w, kStatusBarHeight);

  const size_t total = app.fm.entries().size();
  const size_t selCount = app.selectedIndices.size();

  std::string left;
  if (!app.fm.filter().empty())
  {
    left = "Filter \"" + app.fm.filter() + "\": ";
    if (selCount > 0)
    {
      left += std::to_string(selCount) + " of " + std::to_string(total) + " selected";
    }
    else
    {
      left += std::to_string(total) + " matches";
    }
  }
  else if (selCount > 0)
  {
    left = std::to_string(selCount) + " of " + std::to_string(total) + " selected";
  }
  else if (total == 1)
  {
    left = "1 item";
  }
  else
  {
    left = std::to_string(total) + " items";
  }

  nvgFontFaceId(vg, g_activeFontId);
  nvgFontSize(vg, g_fontSize - 2.0f);
  nvgFillColor(vg, nvgRGBf(0.7f, 0.7f, 0.7f));

  const float cy = y + kStatusBarHeight * 0.5f;
  const float textY = cy + 2.5f;
  nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
  nvgText(vg, x + kPadX, textY, left.c_str(), nullptr);

  const FileOpProgress& prog = app.fm.fileOpProgress();
  if (prog.active)
  {
    float lb[4];
    nvgTextBounds(vg, 0.0f, 0.0f, left.c_str(), nullptr, lb);
    float px = x + kPadX + (lb[2] - lb[0]) + 20.0f;

    nvgFillColor(vg, nvgRGBf(0.85f, 0.85f, 0.85f));
    nvgText(vg, px, textY, prog.label.c_str(), nullptr);

    float lb2[4];
    nvgTextBounds(vg, 0.0f, 0.0f, prog.label.c_str(), nullptr, lb2);
    px += (lb2[2] - lb2[0]) + 10.0f;

    if (!prog.src.empty() && !prog.dst.empty())
    {
      std::string route = prog.src + " -> " + prog.dst;
      nvgText(vg, px, textY, route.c_str(), nullptr);
      float lb3[4];
      nvgTextBounds(vg, 0.0f, 0.0f, route.c_str(), nullptr, lb3);
      px += (lb3[2] - lb3[0]) + 10.0f;
    }

    const float barW = 140.0f;
    const float barH = 8.0f;
    const float barY = cy - barH * 0.5f;

    float percent = 0.0f;
    if (prog.totalBytes > 0)
    {
      percent = static_cast<float>(prog.doneBytes) /
                static_cast<float>(prog.totalBytes);
      if (percent > 1.0f)
      {
        percent = 1.0f;
      }
      if (percent < 0.0f)
      {
        percent = 0.0f;
      }
    }

    nvgBeginPath(vg);
    nvgRoundedRect(vg, px, barY, barW, barH, barH * 0.5f);
    nvgFillColor(vg, nvgRGBf(0.18f, 0.18f, 0.18f));
    nvgFill(vg);

    if (percent > 0.0f)
    {
      float fillW = barW * percent;
      if (fillW < barH)
      {
        fillW = barH;
      }
      nvgBeginPath(vg);
      nvgRoundedRect(vg, px, barY, fillW, barH, barH * 0.5f);
      nvgFillColor(vg, nvgRGBf(0.35f, 0.55f, 0.85f));
      nvgFill(vg);
    }

    px += barW + 8.0f;

    char pctBuf[16];
    std::snprintf(pctBuf, sizeof(pctBuf), "%3d%%",
                  static_cast<int>(percent * 100.0f + 0.5f));
    nvgFillColor(vg, nvgRGBf(0.85f, 0.85f, 0.85f));
    nvgText(vg, px, textY, pctBuf, nullptr);

    float pb[4];
    nvgTextBounds(vg, 0.0f, 0.0f, pctBuf, nullptr, pb);
    px += (pb[2] - pb[0]) + 10.0f;

    const float pauseBtnW = 64.0f;
    const float pauseBtnH = 18.0f;
    const float pauseBtnY = cy - pauseBtnH * 0.5f;
    const bool pauseHover = inRect(g_mouseX, g_mouseY, px, pauseBtnY, pauseBtnW, pauseBtnH);
    const bool isPaused = prog.paused;

    nvgBeginPath(vg);
    nvgRoundedRect(vg, px, pauseBtnY, pauseBtnW, pauseBtnH, 3.0f);
    nvgFillColor(vg, pauseHover ? nvgRGBf(0.35f, 0.35f, 0.35f)
                                : nvgRGBf(0.25f, 0.25f, 0.25f));
    nvgFill(vg);
    nvgStrokeColor(vg, nvgRGBf(0.12f, 0.12f, 0.12f));
    nvgStrokeWidth(vg, 1.0f);
    nvgStroke(vg);

    nvgFontSize(vg, g_fontSize - 4.0f);
    nvgFillColor(vg, nvgRGBf(0.9f, 0.9f, 0.9f));
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    nvgText(vg, px + pauseBtnW * 0.5f, cy + 1.5f, isPaused ? "Resume" : "Pause", nullptr);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    nvgFontSize(vg, g_fontSize - 2.0f);

    if (pauseHover && g_mouseClicked)
    {
      app.fm.setFileOpPaused(!isPaused);
    }

    const float stopBtnW = 54.0f;
    const float stopBtnH = 18.0f;
    const float stopBtnY = cy - stopBtnH * 0.5f;
    const bool stopHover = inRect(g_mouseX, g_mouseY, px + pauseBtnW + 4.0f, stopBtnY, stopBtnW, stopBtnH);
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    nvgText(vg, px + pauseBtnW + 4.0f + stopBtnW * 0.5f, stopBtnY + stopBtnH * 0.5f, "Stop", nullptr);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    if (stopHover && g_mouseClicked)
    {
      app.fm.setFileOpCancelled(true);
      g_mouseClicked = false;
    }
  }

  nvgFillColor(vg, nvgRGBf(0.7f, 0.7f, 0.7f));

  struct statvfs st;
  if (statvfs(app.fm.currentPath().c_str(), &st) == 0)
  {
    unsigned long long freeBytes = static_cast<unsigned long long>(st.f_bavail) *
                                   static_cast<unsigned long long>(st.f_frsize);
    std::string right = humanSize(freeBytes) + " free";
    nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
    nvgText(vg, x + w - kPadX, textY, right.c_str(), nullptr);
  }
}

/**
 * @brief Expands a leading "~" in @p p to the user's HOME directory.
 * @param p Path that may start with "~" or "~/".
 * @return Expanded path, or @p p unchanged if it has no leading tilde.
 */
static std::string expandTilde(const std::string& p)
{
  if (p.empty() || p[0] != '~')
  {
    return p;
  }
  const char* home = std::getenv("HOME");
  if (home == nullptr)
  {
    return p;
  }
  if (p.size() == 1)
  {
    return std::string(home);
  }
  if (p[1] == '/')
  {
    return std::string(home) + p.substr(1);
  }
  return p;
}

static int initGlfw(GLFWwindow** window)
{
  glfwSetErrorCallback(errorCallback);
  if (!glfwInit())
  {
    return 1;
  }

  glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 2);
  glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
  glfwWindowHint(GLFW_STENCIL_BITS, 8);
  glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_ANY_PROFILE);
  glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_FALSE);

  *window = glfwCreateWindow(1024, 640, "mewFM", nullptr, nullptr);
  if (!*window)
  {
    glfwTerminate();
    return 1;
  }

  glfwMakeContextCurrent(*window);
  glfwSwapInterval(1);
  glfwSetKeyCallback(*window, keyCallback);
  glfwSetCharCallback(*window, charCallback);
  glfwSetCursorPosCallback(*window, cursorPosCallback);
  glfwSetMouseButtonCallback(*window, mouseButtonCallback);
  glfwSetScrollCallback(*window, scrollCallback);
  glfwSetWindowCloseCallback(*window, windowCloseCallback);
  glfwSetDropCallback(*window, dropCallback);
  return 0;
}

int initNanoVG(NVGcontext** vg)
{
  *vg = nvgCreateGL2(NVG_ANTIALIAS | NVG_STENCIL_STROKES);
  if (!*vg)
  {
    glfwTerminate();
    return 1;
  }

  g_activeFontId = nvgCreateFontMem(*vg, "sans", fontData, fontData_len, 0);
  if (g_activeFontId == -1)
  {
    std::cerr << "Could not load font." << std::endl;
  }
  bndSetFont(g_activeFontId);

  int iconImage = nvgCreateImageMem(*vg, 0, iconData, iconData_len);
  if (iconImage == -1)
  {
    std::cerr << "Could not load icon sheet." << std::endl;
  }
  bndSetIconImage(iconImage);
  return 0;
}

/**
 * @brief Program entry point.
 *
 * Initializes GLFW, NanoVG, the oui-blendish font/icon atlas, loads the
 * persisted configuration, and runs the main render loop.
 *
 * @param argc Argument count.
 * @param argv Argument vector; argv[1] is an optional path to open.
 * @return 0 on clean exit, 1 on initialization failure.
 */
int main(int argc, char** argv)
{
  std::signal(SIGCHLD, SIG_IGN);

  GLFWwindow* window = nullptr;

  if (1 == initGlfw(&window)) {
    return 1;
  }

  NVGcontext* vg = nullptr;
  if (1 == initNanoVG(&vg)) {
    return 1;
  }

  if (window != nullptr && vg != nullptr) {
    applyTheme();
    initXdnd(window);

    AppState app;
    glfwSetWindowUserPointer(window, &app);
    app.window = window;
    app.sections = buildSections();
    app.lastPath = app.fm.currentPath();
    loadConfig(app);
    if (!app.savedFontPath.empty() && app.savedFontPath != "Default (Embedded)")
    {
      int newFont = nvgCreateFont(vg, "sans", app.savedFontPath.c_str());
      if (newFont >= 0)
      {
        g_activeFontId = newFont;
        bndSetFont(g_activeFontId);
      }
    }
    app.tabs.push_back(TabSnapshot());
    saveActiveIntoTab(app);

    if (argc >= 2)
    {
      std::string requested = expandTilde(argv[1]);
      std::error_code ec;
      if (std::filesystem::is_directory(requested, ec))
      {
        app.fm.resetTo(std::filesystem::canonical(requested, ec).string());
        app.lastPath = app.fm.currentPath();
      }
      else if (std::filesystem::is_regular_file(requested, ec))
      {
        std::filesystem::path fp = std::filesystem::canonical(requested, ec);
        app.fm.resetTo(fp.parent_path().string());
        app.lastPath = app.fm.currentPath();
      }
      else
      {
        std::cerr << "mewFM: invalid path: " << argv[1] << std::endl;
      }
    }

    GLFWcursor* resizeCursor = glfwCreateStandardCursor(GLFW_HRESIZE_CURSOR);

    while (!glfwWindowShouldClose(window))
    {
      glfwPollEvents();
      processXdndEvents();
      updateRemovableDevices(app);

      const FileOpStatus opStatus = app.fm.pollFileOp();
      if (opStatus == FileOpStatus::FinishedCopy)
      {
        app.toast.show("Copied");
      }
      else if (opStatus == FileOpStatus::FinishedMove)
      {
        app.toast.show("Moved");
      }
      else if (opStatus == FileOpStatus::Cancelled)
      {
        app.toast.show("File operation cancelled");
      }
      else if (opStatus == FileOpStatus::Failed)
      {
        app.toast.show("File operation failed");
      }

      int winW = 0;
      int winH = 0;
      int fbW = 0;
      int fbH = 0;
      glfwGetWindowSize(window, &winW, &winH);
      glfwGetFramebufferSize(window, &fbW, &fbH);
      float pxRatio = (winW > 0) ? (static_cast<float>(fbW) / static_cast<float>(winW)) : 1.0f;

      float w = static_cast<float>(winW);
      float h = static_cast<float>(winH);

      const bool previewAllowed = app.previewVisible && !app.editor.active;
      const float targetPreview = previewAllowed ? 1.0f : 0.0f;
      if (app.previewAnim < targetPreview)
      {
        app.previewAnim += 0.15f;
        if (app.previewAnim > 1.0f) app.previewAnim = 1.0f;
      }
      else if (app.previewAnim > targetPreview)
      {
        app.previewAnim -= 0.15f;
        if (app.previewAnim < 0.0f) app.previewAnim = 0.0f;
      }
      const float previewW = app.previewWidth * app.previewAnim;

      const float targetSidebar = app.sidebarVisible ? 1.0f : 0.0f;
      if (app.sidebarAnim < targetSidebar)
      {
        app.sidebarAnim += 0.15f;
        if (app.sidebarAnim > 1.0f) app.sidebarAnim = 1.0f;
      }
      else if (app.sidebarAnim > targetSidebar)
      {
        app.sidebarAnim -= 0.15f;
        if (app.sidebarAnim < 0.0f) app.sidebarAnim = 0.0f;
      }
      const float sidebarW = kSidebarWidth * app.sidebarAnim;

      float mainX = sidebarW;
      float mainY = kTopBarHeight;
      float mainW = w - sidebarW - previewW;
      float listTop = mainY + kHeaderHeight;
      float listH = h - listTop - kStatusBarHeight;

      glViewport(0, 0, fbW, fbH);
      glClearColor(app.theme.bg.r, app.theme.bg.g, app.theme.bg.b, 1.0f);
      glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);

      nvgBeginFrame(vg, w, h, pxRatio);

      g_tooltip.clear();

      resetOnPathChange(app);
      applyScroll(app, listH);
      bool popupActive = app.modal.active || app.textInput.active || app.historyModalVisible;
      bool clickBefore = g_mouseClicked;
      if (popupActive)
      {
        g_mouseClicked = false;
      }
      bool hadMenu = (app.menuKind != MenuKind::None);
      if (!popupActive)
      {
        if (g_rightClicked)
        {
          openContextMenu(app, mainX, listTop, mainW, listH, sidebarW);
          g_rightClicked = false;
        }
        else if (hadMenu && g_mouseClicked)
        {
          MenuAction menuAction = handleMenuClick(app, w, h);
          if (menuAction != MenuAction::None)
          {
            executeMenuAction(app, menuAction, app.menuRowIndex);
          }
          app.menuKind = MenuKind::None;
          g_mouseClicked = false;
        }
      }
      if (!popupActive)
      {
        handleListClick(app, mainX, listTop, mainW, listH);
      }
      resetOnPathChange(app);
      if (!popupActive)
      {
        handleKeyboardNav(app, listH);
      }

      if (g_mouseDown && app.dragSourceIndex >= 0 && !popupActive)
      {
        if (!app.isDragging)
        {
          float dx = g_mouseX - app.dragRowStartX;
          float dy = g_mouseY - app.dragRowStartY;
          if (dx * dx + dy * dy > 16.0f)
          {
            app.isDragging = true;
          }
        }
        if (app.isDragging && !glfwGetWindowAttrib(window, GLFW_HOVERED))
        {
          std::vector<std::string> paths;
          const auto& entries = app.fm.entries();
          if (!app.selectedIndices.empty())
          {
            for (int sel : app.selectedIndices)
            {
              if (sel >= 0 && sel < static_cast<int>(entries.size()))
              {
                paths.push_back(joinPath(app.fm.currentPath(), entries[sel].name));
              }
            }
          }
          else if (app.dragSourceIndex >= 0 && app.dragSourceIndex < static_cast<int>(entries.size()))
          {
            paths.push_back(joinPath(app.fm.currentPath(), entries[app.dragSourceIndex].name));
          }
          startXdndDrag(paths);
          app.isDragging = false;
          app.dragSourceIndex = -1;
          app.dragTargetIndex = -1;
        }

        if (app.isDragging)
        {
          int targetIdx = -1;
          if (inRect(g_mouseX, g_mouseY, mainX, listTop, mainW, listH))
          {
            targetIdx = static_cast<int>((g_mouseY - listTop + app.scrollOffset) / g_rowHeight);
          }
          if (targetIdx >= 0 && targetIdx < static_cast<int>(app.fm.entries().size()) && targetIdx != app.dragSourceIndex)
          {
            const auto& entries = app.fm.entries();
            if (entries[targetIdx].isDirectory && !entries[targetIdx].isBrokenLink)
            {
              app.dragTargetIndex = targetIdx;
            }
            else
            {
              app.dragTargetIndex = -1;
            }
          }
          else
          {
            app.dragTargetIndex = -1;
          }
        }
      }

      if (g_mouseReleased && !popupActive)
      {
        if (app.isDragging)
        {
          if (app.dragTargetIndex >= 0)
          {
            const auto& entries = app.fm.entries();
            std::string dstDir = joinPath(app.fm.currentPath(), entries[app.dragTargetIndex].name);
            std::vector<std::string> srcPaths;
            
            if (!app.selectedIndices.empty())
            {
              for (int sel : app.selectedIndices)
              {
                if (sel >= 0 && sel < static_cast<int>(entries.size()))
                {
                  srcPaths.push_back(joinPath(app.fm.currentPath(), entries[sel].name));
                }
              }
            }
            else
            {
              srcPaths.push_back(joinPath(app.fm.currentPath(), entries[app.dragSourceIndex].name));
            }

            bool invalid = false;
            for (const auto& s : srcPaths)
            {
              if (s == dstDir)
              {
                invalid = true;
                break;
              }
            }

            if (!invalid)
            {
              if (!app.fm.startDropMove(srcPaths, dstDir))
              {
                app.modal.openInfo("Move failed", "Could not move the selected items.");
              }
              else
              {
                app.toast.show("Moving...");
                clearSelection(app);
                app.scrollOffset = 0.0f;
              }
            }
          }
          app.isDragging = false;
          app.dragSourceIndex = -1;
          app.dragTargetIndex = -1;
        }
        g_mouseReleased = false;
      }
      handleTextInputResult(app);

      updatePreview(app, vg);

      float saveMouseX = g_mouseX;
      float saveMouseY = g_mouseY;
      if (popupActive)
      {
        g_mouseX = -1.0f;
        g_mouseY = -1.0f;
      }

      drawTabBar(vg, app, w);
      drawTopBar(vg, app, w);
      resetOnPathChange(app);
      drawSidebar(vg, app, h - kStatusBarHeight, sidebarW);
      if (g_sidebarDirty)
      {
        saveConfig(app);
        g_sidebarDirty = false;
      }
      resetOnPathChange(app);
      if (app.editor.active)
      {
        drawEditor(vg, app, mainX, mainY, mainW, h - mainY - kStatusBarHeight);
      }
      else
      {
        drawMainHeader(vg, app, mainX, mainY, mainW);
        if (app.gridView)
        {
          drawGridRows(vg, app, mainX, listTop, mainW, listH);
        }
        else
        {
          drawRows(vg, app, mainX, listTop, mainW, listH);
        }
      }
      if (previewW > 1.0f)
      {
        drawPreviewPanel(vg, app, mainX + mainW, mainY, previewW, h - mainY - kStatusBarHeight);
      }
      drawStatusBar(vg, app, 0.0f, h - kStatusBarHeight, w);
      drawToast(vg, app, w, h);

      if (popupActive)
      {
        g_mouseX = saveMouseX;
        g_mouseY = saveMouseY;
        g_mouseClicked = clickBefore;
        drawModal(vg, app, w, h);
        drawTextInput(vg, app.textInput, w, h);        drawModal(vg, app, w, h);
        drawTextInput(vg, app.textInput, w, h);
        drawHistoryModal(vg, app, w, h);
      }

      handleModalResult(app);

      drawContextMenu(
        vg,
        app,
        w,
        h);

      drawTooltip(vg, w, h);

      bool resizeHover = (app.hoveredSep >= 0) || (app.dragColumn >= 0);
      if (app.modal.active || app.textInput.active)
      {
        resizeHover = false;
      }
      if (app.modal.active)
      {
        resizeHover = false;
      }

      glfwSetCursor(window, resizeHover ? resizeCursor : nullptr);
      drawSeparator(vg, 0.0f, kTabBarHeight, w, kTabBarHeight);
      drawSeparator(vg, 0.0f, kTopBarHeight, w, kTopBarHeight);
      if (sidebarW > 1.0f)
      {
        drawSeparator(vg, sidebarW, kTopBarHeight, sidebarW, h - kStatusBarHeight);
      }
      if (previewW > 1.0f)
      {
        drawSeparator(vg, mainX + mainW, kTopBarHeight, mainX + mainW, h - kStatusBarHeight);
      }
      if (!app.editor.active)
      {
        drawSeparator(vg, mainX, mainY + kHeaderHeight, mainX + mainW, mainY + kHeaderHeight);
      }
      drawSeparator(vg, 0.0f, h - kStatusBarHeight, w, h - kStatusBarHeight);
      nvgEndFrame(vg);

      glfwSwapBuffers(window);

      g_mouseClicked = false;
      g_rightClicked = false;
      g_mouseReleased = false;
    }

    saveConfig(app);
    if (app.previewImage >= 0)
    {
      nvgDeleteImage(vg, app.previewImage);
      app.previewImage = -1;
    }
    nvgDeleteGL2(vg);
    if (resizeCursor != nullptr)
    {
      glfwDestroyCursor(resizeCursor);
    }
    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
  }
}
